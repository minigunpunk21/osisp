#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iomanip>
#include <string>
#include <vector>

// Да, здесь мы явно привязываем структуру к 1‑байтовой упаковке
#pragma pack(push, 1)
struct PacketHeader {
    uint64_t id;
    uint64_t checksum;
    uint32_t dataSize;
};
#pragma pack(pop)

// Показать ошибку и умереть
void boom(const char* where) {
    DWORD err = GetLastError();
    LPVOID buf = nullptr;

    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPSTR)&buf, 0, nullptr
    );

    std::cerr << "Ошибка в: " << where << " (код " << err << ")\n"
        << (buf ? (char*)buf : "") << std::endl;

    if (buf) LocalFree(buf);
    std::exit(1);
}

// Примитивная 64‑битная хеш‑функция (FNV‑1a-ish)
uint64_t simpleHash64(const void* data, size_t len, uint64_t seed = 1469598103934665603ull) {
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

// Наполняет байты псевдо‑рандомом, тут такой трюк
void fillBuffer(std::vector<uint8_t>& buf, uint64_t msgId) {
    uint64_t x = msgId * 0x9e3779b97f4a7c15ull + 0xD1B54A32D192ED03ull;
    for (size_t i = 0; i < buf.size(); ++i) {
        x ^= (x >> 12);
        x ^= (x << 25);
        x ^= (x >> 27);
        buf[i] = static_cast<uint8_t>(x & 0xFF);
    }
}

// Пытаемся записать всё, что дали
void writeAll(HANDLE h, const void* data, size_t sz) {
    if (!h) boom("writeAll: empty handle");
    const uint8_t* ptr = (const uint8_t*)data;
    size_t done = 0;

    while (done < sz) {
        DWORD wrote = 0;
        if (!WriteFile(h, ptr + done, (DWORD)(sz - done), &wrote, nullptr)) {
            boom("WriteFile");
        }
        if (wrote == 0) boom("WriteFile wrote 0");
        done += wrote;
    }
}

// Пытаемся прочитать всё, что нужно
void readAll(HANDLE h, void* data, size_t sz) {
    if (!h) boom("readAll: empty handle");
    uint8_t* ptr = (uint8_t*)data;
    size_t done = 0;

    while (done < sz) {
        DWORD read = 0;
        if (!ReadFile(h, ptr + done, (DWORD)(sz - done), &read, nullptr)) {
            boom("ReadFile");
        }
        if (read == 0) boom("ReadFile got 0");
        done += read;
    }
}

// Получить путь до нашего EXE (для запуска копий себя)
std::string getThisExePath() {
    char buffer[MAX_PATH];
    DWORD len = GetModuleFileNameA(nullptr, buffer, MAX_PATH);
    if (len == 0 || len == MAX_PATH) boom("GetModuleFileNameA");
    return std::string(buffer, buffer + len);
}

uint64_t parseU64(const char* s) { return strtoull(s, nullptr, 10); }
uint32_t parseU32(const char* s) { return strtoul(s, nullptr, 10); }

// Запустить процесс и вернуть его PROCESS_INFORMATION
PROCESS_INFORMATION spawn(const std::string& cmd) {
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};

    std::vector<char> tmp(cmd.begin(), cmd.end());
    tmp.push_back('\0');

    if (!CreateProcessA(nullptr, tmp.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        boom("CreateProcessA");
    }
    if (pi.hThread) CloseHandle(pi.hThread);
    return pi;
}

// Печатаем результаты после обмена
void showResults(uint64_t totalMsgs, uint32_t msgSize, double elapsed) {
    double totalBytes = double(totalMsgs) * msgSize;
    double mib = totalBytes / (1024.0 * 1024.0);
    double speed = elapsed > 0 ? mib / elapsed : 0;

    std::cout << "\n=== ИТОГИ ===\n"
        << "Всего: " << totalMsgs << " сообщений\n"
        << "Размер: " << msgSize << " байт каждое\n"
        << "Время: " << std::fixed << std::setprecision(6) << elapsed << " сек\n"
        << "Скорость: " << std::fixed << std::setprecision(2) << speed << " MiB/sec\n"
        << "Хеши и порядок проверены OK\n";
}

// Код потребителя: принимает через Named Pipe
int consumerRoutine(const std::string& pipeName,
    const std::string& startEvt,
    const std::string& readyEvt,
    uint64_t expectedMsgs,
    uint32_t expectedSize) {
    std::string fullName = "\\\\.\\pipe\\" + pipeName;

    HANDLE hStart = OpenEventA(SYNCHRONIZE, FALSE, startEvt.c_str());
    if (!hStart) boom("OpenEventA start (consumer)");

    HANDLE hReady = OpenEventA(EVENT_MODIFY_STATE, FALSE, readyEvt.c_str());
    if (!hReady) boom("OpenEventA ready (consumer)");

    HANDLE hPipe = CreateNamedPipeA(
        fullName.c_str(),
        PIPE_ACCESS_INBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 0, 0, 0, nullptr);

    if (hPipe == INVALID_HANDLE_VALUE) boom("CreateNamedPipeA");

    SetEvent(hReady);
    WaitForSingleObject(hStart, INFINITE);

    if (!ConnectNamedPipe(hPipe, nullptr)) {
        if (GetLastError() != ERROR_PIPE_CONNECTED) boom("ConnectNamedPipe");
    }

    LARGE_INTEGER freq{}, start{}, end{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);

    std::vector<uint8_t> buffer(expectedSize);
    bool gotFirst = false;
    uint64_t lastId = 0;

    while (true) {
        PacketHeader hdr{};
        readAll(hPipe, &hdr, sizeof(hdr));

        if (hdr.id == UINT64_MAX) break;

        if (hdr.dataSize != expectedSize) {
            std::cerr << "Wrong size: " << hdr.dataSize << " expected " << expectedSize << "\n";
            return 2;
        }

        readAll(hPipe, buffer.data(), buffer.size());

        uint64_t realHash = simpleHash64(buffer.data(), buffer.size());
        if (realHash != hdr.checksum) {
            std::cerr << "Bad hash for id=" << hdr.id << "\n";
            return 3;
        }

        if (gotFirst) {
            if (hdr.id != lastId + 1) {
                std::cerr << "Order broken: " << hdr.id << " after " << lastId << "\n";
                return 4;
            }
        }
        else {
            gotFirst = true;
        }
        lastId = hdr.id;
    }

    QueryPerformanceCounter(&end);
    double elapsed = (end.QuadPart - start.QuadPart) / double(freq.QuadPart);

    if (!gotFirst) {
        std::cerr << "No messages received\n";
        return 6;
    }
    if (lastId + 1 != expectedMsgs) {
        std::cerr << "Count mismatch: " << (lastId + 1) << " instead of " << expectedMsgs << "\n";
        return 5;
    }

    showResults(expectedMsgs, expectedSize, elapsed);
    return 0;
}

// Производитель: шлёт сообщения
int producerRoutine(const std::string& pipeName,
    const std::string& startEvt,
    uint64_t totalToSend,
    uint32_t messageSize) {
    std::string fullName = "\\\\.\\pipe\\" + pipeName;

    HANDLE hStart = OpenEventA(SYNCHRONIZE, FALSE, startEvt.c_str());
    if (!hStart) boom("OpenEventA start (producer)");

    WaitForSingleObject(hStart, INFINITE);

    HANDLE hPipe = INVALID_HANDLE_VALUE;
    while (true) {
        hPipe = CreateFileA(fullName.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (hPipe != INVALID_HANDLE_VALUE) break;

        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PIPE_BUSY) {
            WaitNamedPipeA(fullName.c_str(), 50);
            Sleep(1);
            continue;
        }
        boom("CreateFileA (producer)");
    }

    std::vector<uint8_t> buffer(messageSize);

    for (uint64_t i = 0; i < totalToSend; ++i) {
        fillBuffer(buffer, i);
        PacketHeader pkt{};
        pkt.id = i;
        pkt.dataSize = messageSize;
        pkt.checksum = simpleHash64(buffer.data(), buffer.size());

        writeAll(hPipe, &pkt, sizeof(pkt));
        writeAll(hPipe, buffer.data(), buffer.size());
    }

    PacketHeader endPkt{};
    endPkt.id = UINT64_MAX;
    writeAll(hPipe, &endPkt, sizeof(endPkt));

    FlushFileBuffers(hPipe);
    CloseHandle(hPipe);
    CloseHandle(hStart);
    return 0;
}

int main(int argc, char** argv) {
    // Если вызывают как consumer/producer
    if (argc >= 2) {
        std::string mode = argv[1];
        if (mode == "consumer") {
            if (argc != 7) return 100;
            return consumerRoutine(argv[2], argv[3], argv[4],
                parseU64(argv[5]), parseU32(argv[6]));
        }
        else if (mode == "producer") {
            if (argc != 6) return 101;
            return producerRoutine(argv[2], argv[3],
                parseU64(argv[4]), parseU32(argv[5]));
        }
    }

    // Основной процесс
    uint64_t countMsgs = 200000;
    uint32_t sizeMsg = 256;
    if (argc == 3) {
        countMsgs = parseU64(argv[1]);
        sizeMsg = parseU32(argv[2]);
    }
    else if (argc != 1) {
        std::cerr << "Usage: " << argv[0] << " <N> <S>\n";
        return 1;
    }

    if (countMsgs == 0 || sizeMsg == 0) {
        std::cerr << "Both values must be positive\n";
        return 2;
    }

    DWORD pid = GetCurrentProcessId();
    std::string pipeName = "MY_PIPE_" + std::to_string(pid);
    std::string evtStart = "Local\\GO_" + std::to_string(pid);
    std::string evtReady = "Local\\RDY_" + std::to_string(pid);

    HANDLE hEvtStart = CreateEventA(nullptr, TRUE, FALSE, evtStart.c_str());
    HANDLE hEvtRdy = CreateEventA(nullptr, TRUE, FALSE, evtReady.c_str());
    if (!hEvtStart || !hEvtRdy) boom("CreateEventA main");

    std::string selfPath = getThisExePath();

    std::string consCmd = "\"" + selfPath + "\" consumer " + pipeName + " " + evtStart + " " + evtReady + " "
        + std::to_string(countMsgs) + " " + std::to_string(sizeMsg);
    PROCESS_INFORMATION piC = spawn(consCmd);

    WaitForSingleObject(hEvtRdy, INFINITE);

    std::string prodCmd = "\"" + selfPath + "\" producer " + pipeName + " " + evtStart + " "
        + std::to_string(countMsgs) + " " + std::to_string(sizeMsg);
    PROCESS_INFORMATION piP = spawn(prodCmd);

    SetEvent(hEvtStart);

    HANDLE all[] = { piC.hProcess, piP.hProcess };
    WaitForMultipleObjects(2, all, TRUE, INFINITE);

    DWORD codeC = 0, codeP = 0;
    GetExitCodeProcess(piC.hProcess, &codeC);
    GetExitCodeProcess(piP.hProcess, &codeP);

    CloseHandle(piC.hProcess);
    CloseHandle(piP.hProcess);
    CloseHandle(hEvtStart);
    CloseHandle(hEvtRdy);

    if (codeP) {
        std::cerr << "Producer error: " << codeP << "\n";
        return (int)codeP;
    }
    if (codeC) {
        std::cerr << "Consumer error: " << codeC << "\n";
        return (int)codeC;
    }

    return 0;
}
