
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

static void PrintLastError(const wchar_t* where) {
    DWORD e = GetLastError();
    wchar_t msg[512];
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, e, 0, msg, (DWORD)(sizeof(msg) / sizeof(msg[0])), NULL);
    fwprintf(stderr, L"[ERROR] %s: (%lu) %s\n", where, e, msg);
}

struct QpcTimer { LARGE_INTEGER f, t0; };
static void TimerInit(QpcTimer* t) { QueryPerformanceFrequency(&t->f); }
static void TimerStart(QpcTimer* t) { QueryPerformanceCounter(&t->t0); }
static double TimerStopSec(QpcTimer* t) {
    LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
    return (double)(t1.QuadPart - t->t0.QuadPart) / (double)t->f.QuadPart;
}

static void PrintSpeed(ULONGLONG bytes, double sec) {
    double mib = (double)bytes / (1024.0 * 1024.0);
    double mibps = (sec > 0.0) ? (mib / sec) : 0.0;
    wprintf(L"  Time: %.3f s | Speed: %.2f MiB/s\n", sec, mibps);
}

static BOOL GetFileSize64(HANDLE h, ULONGLONG* outSize) {
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz)) return FALSE;
    *outSize = (ULONGLONG)sz.QuadPart;
    return TRUE;
}

static BOOL SetFileSize64(HANDLE h, ULONGLONG size) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)size;
    if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN)) return FALSE;
    if (!SetEndOfFile(h)) return FALSE;
    return TRUE;
}

static __forceinline void XorTransform(uint8_t* p, DWORD n, uint8_t key) {
    for (DWORD i = 0; i < n; i++) p[i] ^= key;
}
static __forceinline ULONGLONG ChecksumAdd(const uint8_t* p, DWORD n) {
    ULONGLONG s = 0;
    for (DWORD i = 0; i < n; i++) s += p[i];
    return s;
}

static void PauseIfDebugger() {
    // чтобы консоль не схлопнулась после F5
    if (IsDebuggerPresent()) {
        wprintf(L"\n[Enter чтобы выйти]\n");
        fflush(stdout);
        (void)getwchar();
    }
}

static int ModeGen(const wchar_t* path, ULONGLONG sizeMB) {
    // генерим большой файл, чтобы было что мерить
    ULONGLONG sizeBytes = sizeMB * 1024ULL * 1024ULL;
    wprintf(L"[GEN] %s (%llu MiB)\n", path, sizeMB);

    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(gen)"); return 1; }

    if (!SetFileSize64(h, sizeBytes)) { PrintLastError(L"SetFileSize64(gen)"); CloseHandle(h); return 1; }

    const DWORD BUF = 4 * 1024 * 1024;
    uint8_t* buf = (uint8_t*)VirtualAlloc(NULL, BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { PrintLastError(L"VirtualAlloc"); CloseHandle(h); return 1; }

    // тупо псевдорандом
    uint32_t x = 0x12345678u;
    ULONGLONG writtenTotal = 0;

    LARGE_INTEGER zero; zero.QuadPart = 0;
    SetFilePointerEx(h, zero, NULL, FILE_BEGIN);

    QpcTimer tm; TimerInit(&tm); TimerStart(&tm);

    while (writtenTotal < sizeBytes) {
        DWORD chunk = (DWORD)((sizeBytes - writtenTotal) > BUF ? BUF : (sizeBytes - writtenTotal));
        for (DWORD i = 0; i < chunk; i++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            buf[i] = (uint8_t)(x & 0xFF);
        }
        DWORD w = 0;
        if (!WriteFile(h, buf, chunk, &w, NULL) || w != chunk) {
            PrintLastError(L"WriteFile(gen)");
            VirtualFree(buf, 0, MEM_RELEASE);
            CloseHandle(h);
            return 1;
        }
        writtenTotal += w;
    }

    FlushFileBuffers(h);
    double sec = TimerStopSec(&tm);

    VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(h);

    wprintf(L"[GEN] Done.\n");
    PrintSpeed(sizeBytes, sec);
    return 0;
}

static int ModeSync(const wchar_t* inPath, const wchar_t* outPath) {
    // классика: ReadFile -> обработка -> WriteFile
    wprintf(L"[SYNC] %s -> %s\n", inPath, outPath);

    HANDLE hin = CreateFileW(inPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hin == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(in sync)"); return 1; }

    ULONGLONG size = 0;
    if (!GetFileSize64(hin, &size)) { PrintLastError(L"GetFileSizeEx"); CloseHandle(hin); return 1; }

    HANDLE hout = CreateFileW(outPath, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hout == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(out sync)"); CloseHandle(hin); return 1; }

    if (!SetFileSize64(hout, size)) { PrintLastError(L"SetFileSize64(out sync)"); CloseHandle(hout); CloseHandle(hin); return 1; }

    const DWORD BUF = 4 * 1024 * 1024;
    uint8_t* buf = (uint8_t*)VirtualAlloc(NULL, BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { PrintLastError(L"VirtualAlloc"); CloseHandle(hout); CloseHandle(hin); return 1; }

    ULONGLONG checksum = 0;
    ULONGLONG total = 0;

    QpcTimer tm; TimerInit(&tm); TimerStart(&tm);

    for (;;) {
        DWORD r = 0;
        if (!ReadFile(hin, buf, BUF, &r, NULL)) {
            PrintLastError(L"ReadFile(sync)");
            VirtualFree(buf, 0, MEM_RELEASE);
            CloseHandle(hout); CloseHandle(hin);
            return 1;
        }
        if (r == 0) break;

        // "обработка": checksum + XOR
        checksum += ChecksumAdd(buf, r);
        XorTransform(buf, r, 0xAA);

        DWORD w = 0;
        if (!WriteFile(hout, buf, r, &w, NULL) || w != r) {
            PrintLastError(L"WriteFile(sync)");
            VirtualFree(buf, 0, MEM_RELEASE);
            CloseHandle(hout); CloseHandle(hin);
            return 1;
        }
        total += r;
    }

    FlushFileBuffers(hout);
    double sec = TimerStopSec(&tm);

    VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(hout);
    CloseHandle(hin);

    wprintf(L"  Bytes: %llu | checksum(before XOR): %llu\n", total, checksum);
    PrintSpeed(total, sec);
    return 0;
}


typedef struct ASYNC_REQ {
    OVERLAPPED ovR;
    OVERLAPPED ovW;
    HANDLE evR;
    HANDLE evW;
    uint8_t* buf;
    DWORD bufSize;
    ULONGLONG offset;
    DWORD planned;
    int stage; // 0 free, 1 reading, 2 writing
} ASYNC_REQ;

static void SetOvOffset(OVERLAPPED* ov, ULONGLONG off) {
    ov->Offset = (DWORD)(off & 0xFFFFFFFFULL);
    ov->OffsetHigh = (DWORD)((off >> 32) & 0xFFFFFFFFULL);
}

static int ModeAsync(const wchar_t* inPath, const wchar_t* outPath, int depth) {
    // overlapped: одновременно держим несколько чтений/записей
    if (depth <= 0) depth = 8;
    if (depth > 64) depth = 64;

    wprintf(L"[ASYNC] depth=%d | %s -> %s\n", depth, inPath, outPath);

    HANDLE hin = CreateFileW(inPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    if (hin == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(in async)"); return 1; }

    ULONGLONG size = 0;
    if (!GetFileSize64(hin, &size)) { PrintLastError(L"GetFileSizeEx"); CloseHandle(hin); return 1; }

    HANDLE hout = CreateFileW(outPath, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, NULL);
    if (hout == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(out async)"); CloseHandle(hin); return 1; }

    if (!SetFileSize64(hout, size)) { PrintLastError(L"SetFileSize64(out async)"); CloseHandle(hout); CloseHandle(hin); return 1; }

    const DWORD BUF = 1 * 1024 * 1024;
    ASYNC_REQ* req = (ASYNC_REQ*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(ASYNC_REQ) * depth);
    if (!req) { PrintLastError(L"HeapAlloc"); CloseHandle(hout); CloseHandle(hin); return 1; }

    for (int i = 0; i < depth; i++) {
        req[i].evR = CreateEventW(NULL, TRUE, FALSE, NULL);
        req[i].evW = CreateEventW(NULL, TRUE, FALSE, NULL);
        req[i].buf = (uint8_t*)VirtualAlloc(NULL, BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        req[i].bufSize = BUF;
        req[i].stage = 0;
        if (!req[i].evR || !req[i].evW || !req[i].buf) {
            PrintLastError(L"alloc/events");
            for (int j = 0; j <= i; j++) {
                if (req[j].buf) VirtualFree(req[j].buf, 0, MEM_RELEASE);
                if (req[j].evR) CloseHandle(req[j].evR);
                if (req[j].evW) CloseHandle(req[j].evW);
            }
            HeapFree(GetProcessHeap(), 0, req);
            CloseHandle(hout); CloseHandle(hin);
            return 1;
        }
    }

    ULONGLONG nextOff = 0, doneBytes = 0, checksum = 0;

    auto IssueRead = [&](ASYNC_REQ* r) -> BOOL {
        if (nextOff >= size) return FALSE;
        r->offset = nextOff;
        r->planned = (DWORD)((size - nextOff) > r->bufSize ? r->bufSize : (size - nextOff));
        nextOff += r->planned;

        ZeroMemory(&r->ovR, sizeof(OVERLAPPED));
        r->ovR.hEvent = r->evR;
        SetOvOffset(&r->ovR, r->offset);
        ResetEvent(r->evR);

        DWORD got = 0;
        BOOL ok = ReadFile(hin, r->buf, r->planned, &got, &r->ovR);
        if (!ok) {
            DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) { SetLastError(e); PrintLastError(L"ReadFile(async)"); return FALSE; }
        }
        r->stage = 1;
        return TRUE;
        };

    auto IssueWrite = [&](ASYNC_REQ* r, DWORD bytesRead) -> BOOL {
        checksum += ChecksumAdd(r->buf, bytesRead);
        XorTransform(r->buf, bytesRead, 0xAA);

        ZeroMemory(&r->ovW, sizeof(OVERLAPPED));
        r->ovW.hEvent = r->evW;
        SetOvOffset(&r->ovW, r->offset);
        ResetEvent(r->evW);

        DWORD wrote = 0;
        BOOL ok = WriteFile(hout, r->buf, bytesRead, &wrote, &r->ovW);
        if (!ok) {
            DWORD e = GetLastError();
            if (e != ERROR_IO_PENDING) { SetLastError(e); PrintLastError(L"WriteFile(async)"); return FALSE; }
        }
        r->stage = 2;
        return TRUE;
        };

    int inflight = 0;
    for (int i = 0; i < depth; i++) {
        if (IssueRead(&req[i])) inflight++;
        else break;
    }

    QpcTimer tm; TimerInit(&tm); TimerStart(&tm);

    while (inflight > 0) {
        HANDLE events[64];
        int idx[64];
        DWORD n = 0;

        for (int i = 0; i < depth; i++) {
            if (req[i].stage == 1) { events[n] = req[i].evR; idx[n] = i; n++; }
            else if (req[i].stage == 2) { events[n] = req[i].evW; idx[n] = i; n++; }
        }
        if (n == 0) break;

        DWORD w = WaitForMultipleObjects(n, events, FALSE, INFINITE);
        if (w == WAIT_FAILED) { PrintLastError(L"WaitForMultipleObjects"); break; }

        DWORD which = w - WAIT_OBJECT_0;
        if (which >= n) break;

        ASYNC_REQ* r = &req[idx[which]];

        if (r->stage == 1) {
            DWORD got = 0;
            if (!GetOverlappedResult(hin, &r->ovR, &got, FALSE)) { PrintLastError(L"GetOverlappedResult(Read)"); break; }
            ResetEvent(r->evR);

            if (got == 0) { r->stage = 0; inflight--; continue; }
            if (!IssueWrite(r, got)) break;
        }
        else if (r->stage == 2) {
            DWORD wrote = 0;
            if (!GetOverlappedResult(hout, &r->ovW, &wrote, FALSE)) { PrintLastError(L"GetOverlappedResult(Write)"); break; }
            ResetEvent(r->evW);

            doneBytes += wrote;
            r->stage = 0;
            if (!IssueRead(r)) inflight--;
        }
    }

    FlushFileBuffers(hout);
    double sec = TimerStopSec(&tm);

    wprintf(L"  Bytes: %llu | checksum(before XOR): %llu\n", doneBytes, checksum);
    PrintSpeed(doneBytes, sec);

    for (int i = 0; i < depth; i++) {
        if (req[i].buf) VirtualFree(req[i].buf, 0, MEM_RELEASE);
        if (req[i].evR) CloseHandle(req[i].evR);
        if (req[i].evW) CloseHandle(req[i].evW);
    }
    HeapFree(GetProcessHeap(), 0, req);
    CloseHandle(hout);
    CloseHandle(hin);
    return 0;
}

typedef struct MAP_WORK {
    HANDLE hMapIn;
    HANDLE hMapOut;
    ULONGLONG begin, end;
    DWORD gran;
    int unsafe; // 1 = checksum общий и без защиты (специально)
    ULONGLONG localChecksum;
} MAP_WORK;

static volatile ULONGLONG g_unsafeChecksum = 0;

static DWORD WINAPI MapThreadProc(LPVOID p) {
    MAP_WORK* a = (MAP_WORK*)p;
    const uint8_t key = 0xAA;

    // каждый поток пашет свой кусок файла
    ULONGLONG pos = a->begin;
    while (pos < a->end) {
        ULONGLONG viewOff = (pos / a->gran) * a->gran; // оффсет кратно granularity
        ULONGLONG delta = pos - viewOff;

        ULONGLONG want = 64ULL * 1024ULL * 1024ULL;   // окно 64 MiB
        if (viewOff + want > a->end) want = a->end - viewOff;
        if (want < delta + 1) want = delta + 1;

        SIZE_T viewSize = (SIZE_T)want;

        void* inView = MapViewOfFile(a->hMapIn, FILE_MAP_READ,
            (DWORD)((viewOff >> 32) & 0xFFFFFFFFULL),
            (DWORD)(viewOff & 0xFFFFFFFFULL),
            viewSize);
        if (!inView) { PrintLastError(L"MapViewOfFile(in)"); return 1; }

        void* outView = MapViewOfFile(a->hMapOut, FILE_MAP_WRITE,
            (DWORD)((viewOff >> 32) & 0xFFFFFFFFULL),
            (DWORD)(viewOff & 0xFFFFFFFFULL),
            viewSize);
        if (!outView) { PrintLastError(L"MapViewOfFile(out)"); UnmapViewOfFile(inView); return 1; }

        uint8_t* pin = (uint8_t*)inView + (SIZE_T)delta;
        uint8_t* pout = (uint8_t*)outView + (SIZE_T)delta;

        ULONGLONG maxInView = (ULONGLONG)viewSize - delta;
        ULONGLONG toDo = (a->end - pos) < maxInView ? (a->end - pos) : maxInView;

        if (a->unsafe) {
            // без синхры, чисто чтобы показать коллизии
            for (ULONGLONG i = 0; i < toDo; i++) {
                uint8_t v = pin[i];
                g_unsafeChecksum += v; // race
                pout[i] = (uint8_t)(v ^ key);
            }
        }
        else {
            ULONGLONG s = 0;
            for (ULONGLONG i = 0; i < toDo; i++) {
                uint8_t v = pin[i];
                s += v;
                pout[i] = (uint8_t)(v ^ key);
            }
            a->localChecksum += s;
        }

        UnmapViewOfFile(outView);
        UnmapViewOfFile(inView);

        pos += toDo;
    }
    return 0;
}

static int ModeMap(const wchar_t* inPath, const wchar_t* outPath, int threads, int unsafe) {
    wprintf(L"[MAP] threads=%d unsafe=%d | %s -> %s\n", threads, unsafe, inPath, outPath);
    if (threads <= 0) threads = 1;
    if (threads > 64) threads = 64;

    HANDLE hin = CreateFileW(inPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hin == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(in map)"); return 1; }

    ULONGLONG size = 0;
    if (!GetFileSize64(hin, &size)) { PrintLastError(L"GetFileSizeEx"); CloseHandle(hin); return 1; }

    HANDLE hout = CreateFileW(outPath, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hout == INVALID_HANDLE_VALUE) { PrintLastError(L"CreateFileW(out map)"); CloseHandle(hin); return 1; }

    if (!SetFileSize64(hout, size)) { PrintLastError(L"SetFileSize64(out map)"); CloseHandle(hout); CloseHandle(hin); return 1; }

    HANDLE hMapIn = CreateFileMappingW(hin, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!hMapIn) { PrintLastError(L"CreateFileMapping(in)"); CloseHandle(hout); CloseHandle(hin); return 1; }

    HANDLE hMapOut = CreateFileMappingW(hout, NULL, PAGE_READWRITE, 0, 0, NULL);
    if (!hMapOut) { PrintLastError(L"CreateFileMapping(out)"); CloseHandle(hMapIn); CloseHandle(hout); CloseHandle(hin); return 1; }

    SYSTEM_INFO si; GetSystemInfo(&si);
    DWORD gran = si.dwAllocationGranularity;

    g_unsafeChecksum = 0;

    HANDLE* th = (HANDLE*)HeapAlloc(GetProcessHeap(), 0, sizeof(HANDLE) * threads);
    MAP_WORK* work = (MAP_WORK*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(MAP_WORK) * threads);
    if (!th || !work) {
        PrintLastError(L"HeapAlloc(map)");
        if (th) HeapFree(GetProcessHeap(), 0, th);
        if (work) HeapFree(GetProcessHeap(), 0, work);
        CloseHandle(hMapOut); CloseHandle(hMapIn);
        CloseHandle(hout); CloseHandle(hin);
        return 1;
    }

    // режем файл на куски по потокам
    ULONGLONG chunk = (size + (ULONGLONG)threads - 1) / (ULONGLONG)threads;

    QpcTimer tm; TimerInit(&tm); TimerStart(&tm);

    for (int i = 0; i < threads; i++) {
        ULONGLONG b = (ULONGLONG)i * chunk;
        ULONGLONG e = b + chunk;
        if (e > size) e = size;

        work[i].hMapIn = hMapIn;
        work[i].hMapOut = hMapOut;
        work[i].begin = b;
        work[i].end = e;
        work[i].gran = gran;
        work[i].unsafe = unsafe ? 1 : 0;
        work[i].localChecksum = 0;

        th[i] = CreateThread(NULL, 0, MapThreadProc, &work[i], 0, NULL);
        if (!th[i]) {
            PrintLastError(L"CreateThread");
            threads = i;
            break;
        }
    }

    if (threads > 0) {
        WaitForMultipleObjects((DWORD)threads, th, TRUE, INFINITE);
        for (int i = 0; i < threads; i++) CloseHandle(th[i]);
    }

    double sec = TimerStopSec(&tm);
    FlushFileBuffers(hout);

    ULONGLONG checksum = 0;
    if (unsafe) checksum = g_unsafeChecksum;
    else for (int i = 0; i < threads; i++) checksum += work[i].localChecksum;

    wprintf(L"  Bytes: %llu | checksum(before XOR): %llu\n", size, checksum);
    PrintSpeed(size, sec);
    if (unsafe) wprintf(L"  NOTE: unsafe=1 => checksum может плясать, потому что race.\n");

    HeapFree(GetProcessHeap(), 0, th);
    HeapFree(GetProcessHeap(), 0, work);

    CloseHandle(hMapOut);
    CloseHandle(hMapIn);
    CloseHandle(hout);
    CloseHandle(hin);
    return 0;
}

static void Usage() {
    wprintf(L"Usage:\n");
    wprintf(L"  lab_winapi_io.exe gen  <file> <sizeMB>\n");
    wprintf(L"  lab_winapi_io.exe sync <in> <out>\n");
    wprintf(L"  lab_winapi_io.exe async <in> <out> [depth]\n");
    wprintf(L"  lab_winapi_io.exe map  <in> <out> [threads] [unsafe0or1]\n");
    wprintf(L"  (без аргументов -> демо)\n");
}

static int RunDefaultDemo() {
    const ULONGLONG kDefaultMB = 256;
    const wchar_t* in = L"input.bin";
    const wchar_t* o1 = L"out_sync.bin";
    const wchar_t* o2 = L"out_async.bin";
    const wchar_t* o3 = L"out_map.bin";
    const wchar_t* o4 = L"out_map_unsafe.bin";

    SYSTEM_INFO si; GetSystemInfo(&si);
    int threads = (int)si.dwNumberOfProcessors;
    if (threads < 1) threads = 1;
    if (threads > 64) threads = 64;

    wprintf(L"[DEMO] Запуск без аргументов -> делаю всё сам.\n");
    if (ModeGen(in, kDefaultMB) != 0) return 1;

    wprintf(L"\n");
    if (ModeSync(in, o1) != 0) return 1;

    wprintf(L"\n");
    if (ModeAsync(in, o2, 8) != 0) return 1;

    wprintf(L"\n");
    if (ModeMap(in, o3, threads, 0) != 0) return 1;

    wprintf(L"\n");
    if (ModeMap(in, o4, threads, 1) != 0) return 1;

    wprintf(L"\n[DEMO] Готово. Файлы рядом с exe.\n");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    int rc = 0;

    if (argc < 2) {
        rc = RunDefaultDemo();
        PauseIfDebugger();
        return rc;
    }

    if (wcscmp(argv[1], L"gen") == 0) {
        if (argc < 4) { Usage(); PauseIfDebugger(); return 1; }
        ULONGLONG mb = _wtoi64(argv[3]);
        if (mb == 0) mb = 256;
        rc = ModeGen(argv[2], mb);
        PauseIfDebugger();
        return rc;
    }
    if (wcscmp(argv[1], L"sync") == 0) {
        if (argc < 4) { Usage(); PauseIfDebugger(); return 1; }
        rc = ModeSync(argv[2], argv[3]);
        PauseIfDebugger();
        return rc;
    }
    if (wcscmp(argv[1], L"async") == 0) {
        if (argc < 4) { Usage(); PauseIfDebugger(); return 1; }
        int depth = (argc >= 5) ? _wtoi(argv[4]) : 8;
        rc = ModeAsync(argv[2], argv[3], depth);
        PauseIfDebugger();
        return rc;
    }
    if (wcscmp(argv[1], L"map") == 0) {
        if (argc < 4) { Usage(); PauseIfDebugger(); return 1; }
        int threads = (argc >= 5) ? _wtoi(argv[4]) : 4;
        int unsafe = (argc >= 6) ? _wtoi(argv[5]) : 0;
        rc = ModeMap(argv[2], argv[3], threads, unsafe);
        PauseIfDebugger();
        return rc;
    }

    Usage();
    PauseIfDebugger();
    return 1;
}
