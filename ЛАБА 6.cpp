#include <windows.h>
#include <string>
#include <vector>
#include <iostream>
#include <sstream>
#include <strsafe.h>

#pragma comment(lib, "advapi32.lib")

static std::wstring FormatLastError(DWORD err = GetLastError()) {
    wchar_t* buf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD n = FormatMessageW(flags, nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        (LPWSTR)&buf, 0, nullptr);
    std::wstring s = (n && buf) ? buf : L"(no error text)";
    if (buf) LocalFree(buf);

    wchar_t tmp[64];
    StringCchPrintfW(tmp, 64, L" (err=%lu)", err);
    s += tmp;
    return s;
}

static const wchar_t* EventTypeName(WORD t) {
    switch (t) {
    case EVENTLOG_INFORMATION_TYPE: return L"INFORMATION";
    case EVENTLOG_WARNING_TYPE:     return L"WARNING";
    case EVENTLOG_ERROR_TYPE:       return L"ERROR";
    default:                        return L"(OTHER)";
    }
}

// Пишем в существующий источник (без регистрации). Возвращаем, какой source реально сработал.
static bool WriteEventViaSource(const wchar_t* source, WORD type, DWORD eventIdLowWord,
    const std::wstring& text, std::wstring& errOut) {
    HANDLE h = RegisterEventSourceW(nullptr, source);
    if (!h) {
        errOut = L"RegisterEventSource('" + std::wstring(source) + L"') failed: " + FormatLastError();
        return false;
    }

    LPCWSTR strings[1] = { text.c_str() };
    BOOL ok = ReportEventW(
        h,
        type,                 // INFO/WARN/ERROR
        0,                    // category
        eventIdLowWord,        // EventID (для демо достаточно low word)
        nullptr,              // user SID
        1,                    // num strings
        0,                    // data size
        strings,
        nullptr
    );

    DWORD e = ok ? 0 : GetLastError();
    DeregisterEventSource(h);

    if (!ok) {
        errOut = L"ReportEvent('" + std::wstring(source) + L"') failed: " + FormatLastError(e);
        return false;
    }
    return true;
}

static bool WriteEvent(WORD type, DWORD eventIdLowWord, const std::wstring& text,
    std::wstring& usedSource, std::wstring& errOut) {
    usedSource = L"EventCreate";
    if (WriteEventViaSource(usedSource.c_str(), type, eventIdLowWord, text, errOut))
        return true;

    // fallback
    std::wstring err2;
    usedSource = L"EventLog";
    if (WriteEventViaSource(usedSource.c_str(), type, eventIdLowWord, text, err2))
        return true;

    errOut += L"\n" + err2;
    return false;
}

// Время из EVENTLOGRECORD
static std::wstring TimeFromEventRecord(const EVENTLOGRECORD* rec) {
    ULONGLONG seconds = rec->TimeGenerated;
    ULONGLONG ll = (seconds * 10000000ULL) + 116444736000000000ULL; // Unix->FILETIME
    FILETIME ft{ (DWORD)(ll & 0xFFFFFFFFULL), (DWORD)(ll >> 32) };

    SYSTEMTIME stUTC{}, stLocal{};
    FileTimeToSystemTime(&ft, &stUTC);
    SystemTimeToTzSpecificLocalTime(nullptr, &stUTC, &stLocal);

    wchar_t buf[64];
    StringCchPrintfW(buf, 64, L"%04u-%02u-%02u %02u:%02u:%02u",
        stLocal.wYear, stLocal.wMonth, stLocal.wDay,
        stLocal.wHour, stLocal.wMinute, stLocal.wSecond);
    return buf;
}

// Читаем последние записи и ищем нашу по (Source + EventID low word). Печатаем строки “как есть”.
static bool ReadBackLastMatching(const std::wstring& wantedSource, DWORD wantedEventIdLowWord,
    std::wstring& outText, std::wstring& errOut) {
    HANDLE h = OpenEventLogW(nullptr, L"Application");
    if (!h) {
        errOut = L"OpenEventLog(Application) failed: " + FormatLastError();
        return false;
    }

    DWORD flags = EVENTLOG_BACKWARDS_READ | EVENTLOG_SEQUENTIAL_READ;
    std::vector<BYTE> buffer(64 * 1024);
    DWORD bytesRead = 0, minNeeded = 0;

    int scanned = 0;
    const int kMaxScan = 800; // побольше, чтобы почти всегда нашли

    while (scanned < kMaxScan) {
        BOOL ok = ReadEventLogW(h, flags, 0, buffer.data(), (DWORD)buffer.size(), &bytesRead, &minNeeded);
        if (!ok) {
            DWORD e = GetLastError();
            if (e == ERROR_INSUFFICIENT_BUFFER) { buffer.resize(minNeeded + 1024); continue; }
            if (e == ERROR_HANDLE_EOF) break;
            errOut = L"ReadEventLog failed: " + FormatLastError(e);
            CloseEventLog(h);
            return false;
        }

        BYTE* p = buffer.data();
        BYTE* end = p + bytesRead;

        while (p < end && scanned < kMaxScan) {
            EVENTLOGRECORD* rec = (EVENTLOGRECORD*)p;
            scanned++;

            const wchar_t* source = (const wchar_t*)(p + sizeof(EVENTLOGRECORD));
            DWORD eventIdLow = (rec->EventID & 0xFFFF);

            if (source && _wcsicmp(source, wantedSource.c_str()) == 0 && eventIdLow == wantedEventIdLowWord) {
                std::wstringstream ss;
                ss << L"\n===== ПРОЧИТАНО ИЗ ЖУРНАЛА (как есть) =====\n";
                ss << L"Time:   " << TimeFromEventRecord(rec) << L"\n";
                ss << L"Source: " << source << L"\n";
                ss << L"Type:   " << EventTypeName(rec->EventType) << L"\n";
                ss << L"EventID(low): " << eventIdLow << L"\n";
                ss << L"NumStrings: " << rec->NumStrings << L"\n";

                if (rec->NumStrings > 0 && rec->StringOffset > 0) {
                    ss << L"\nStrings:\n";
                    const wchar_t* s = (const wchar_t*)(p + rec->StringOffset);
                    for (DWORD i = 0; i < rec->NumStrings; i++) {
                        ss << L"  [" << i << L"] " << s << L"\n";
                        s += wcslen(s) + 1;
                    }
                }
                else {
                    ss << L"\n(В событии нет строк)\n";
                }

                ss << L"==========================================\n";
                outText = ss.str();
                CloseEventLog(h);
                return true;
            }

            p += rec->Length;
        }
    }

    CloseEventLog(h);
    errOut = L"Не нашёл событие при обратном чтении (сканировал последние ~800 записей).";
    return false;
}

static int LabDemo() {
    std::wcout << L"ЛАБА: запись событий в Windows Logs -> Application (без регистрации своих типов)\n";
    std::wcout << L"Источник: EventCreate (fallback EventLog)\n\n";

    struct Item { WORD type; DWORD id; std::wstring msg; };
    std::vector<Item> events = {
        { EVENTLOG_WARNING_TYPE,     2002, L"WARNING: некритичная проблема (пример: файл не найден, используем значения по умолчанию)." },
        { EVENTLOG_ERROR_TYPE,       2003, L"ERROR: критическая ошибка (пример: операция не выполнена)." },
    };

    for (const auto& e : events) {
        std::wstring usedSource, err;
        bool ok = WriteEvent(e.type, e.id, e.msg, usedSource, err);

        std::wcout << L"[WRITE] " << EventTypeName(e.type)
            << L" ID=" << e.id
            << L" Source=" << usedSource
            << L" -> " << (ok ? L"OK" : L"FAIL") << L"\n";

        if (!ok) {
            std::wcout << L"  " << err << L"\n";
            std::wcout << L"\nПодсказка: если err=5 (Access is denied) — запусти VS от администратора.\n";
            return 1;
        }

        std::wstring back, rerr;
        if (ReadBackLastMatching(usedSource, e.id, back, rerr)) {
            std::wcout << back;
        }
        else {
            std::wcout << L"[READBACK] не получилось прочитать: " << rerr << L"\n\n";
        }
    }

    std::wcout << L"\nГде смотреть вручную: Event Viewer -> Windows Logs -> Application\n";
    std::wcout << L"Фильтр: Source = EventCreate (или EventLog), Event ID = 2000..2004\n";
    return 0;
}

int wmain() {
    return LabDemo();
}
