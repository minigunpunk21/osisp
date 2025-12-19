#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace std::chrono;

static inline string trim(string s) {
    auto f = [](int c) { return !std::isspace((unsigned char)c); };
    s.erase(s.begin(), find_if(s.begin(), s.end(), f));
    s.erase(find_if(s.rbegin(), s.rend(), f).base(), s.end());
    return s;
}
static vector<string> split(const string& s, char sep) {
    vector<string> out;
    string cur;
    cur.reserve(s.size());
    bool inQ = false;
    for (char c : s) {
        if (c == '"') {
            inQ = !inQ;
            cur.push_back(c);
            continue;
        }
        if (!inQ && c == sep) {
            out.push_back(trim(cur));
            cur.clear();
        }
        else
            cur.push_back(c);
    }
    out.push_back(trim(cur));
    return out;
}
static wstring utf8_to_utf16(const string& s) {
    if (s.empty()) return L"";

    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (len <= 0) {
        int lenA = MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), nullptr, 0);
        wstring w(lenA, L'\0');
        if (lenA > 0) MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), &w[0], lenA);
        return w;
    }

    wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], len);
    return w;
}
static string now_str() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char b[64];
    sprintf(b, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

static DWORD map_priority_class(const string& p) {
    string s = p;
    transform(s.begin(), s.end(), s.begin(), ::tolower);
    if (s == "idle") return IDLE_PRIORITY_CLASS;
    if (s == "below") return BELOW_NORMAL_PRIORITY_CLASS;
    if (s == "normal") return NORMAL_PRIORITY_CLASS;
    if (s == "above") return ABOVE_NORMAL_PRIORITY_CLASS;
    if (s == "high") return HIGH_PRIORITY_CLASS;
    if (s == "realtime") return REALTIME_PRIORITY_CLASS;
    return NORMAL_PRIORITY_CLASS;
}

struct CronField {
    int lo, hi;
    vector<bool> allow;
    bool isStar = false;
};
static bool parse_num(const string& t, int& v) {
    if (t.empty()) return false;
    char* e = nullptr;
    long long x = strtoll(t.c_str(), &e, 10);
    if (*e != '\0' || x < INT_MIN || x > INT_MAX) return false;
    v = (int)x;
    return true;
}
static bool apply_token(CronField& f, const string& tok) {
    string t = tok;
    if (t == "*") {
        for (int v = f.lo; v <= f.hi; ++v) f.allow[v] = true;
        f.isStar = true;
        return true;
    }
    int step = 1;
    size_t slash = t.find('/');
    string left = t, right;
    if (slash != string::npos) {
        left = t.substr(0, slash);
        right = t.substr(slash + 1);
        left = trim(left);
        right = trim(right);
        if (right.empty()) return false;
        if (!parse_num(right, step) || step <= 0) return false;
    }
    int L = f.lo, R = f.hi;
    if (left != "*") {
        size_t dash = left.find('-');
        if (dash == string::npos) {
            if (!parse_num(left, L)) return false;
            R = L;
        }
        else {
            string a = left.substr(0, dash), b = left.substr(dash + 1);
            a = trim(a);
            b = trim(b);
            if (!parse_num(a, L) || !parse_num(b, R)) return false;
            if (L > R) swap(L, R);
        }
    }
    L = max(L, f.lo);
    R = min(R, f.hi);
    if (L > R) return false;
    for (int v = L; v <= R; v += step) f.allow[v] = true;
    return true;
}
static bool parse_field(CronField& f, const string& expr, int lo, int hi) {
    f.lo = lo;
    f.hi = hi;
    f.allow.assign(hi + 1, false);
    f.isStar = false;
    auto parts = split(expr, ',');
    bool ok = false;
    for (auto& p : parts) {
        string q = trim(p);
        if (q.empty()) return false;
        ok |= apply_token(f, q);
    }
    return ok;
}

struct CronSpec {
    CronField min, hour, dom, mon, dow;
};
static bool parse_cron(const string& s, CronSpec& out) {
    auto t = split(s, ' ');
    vector<string> a;
    for (auto& x : t)
        if (!x.empty()) a.push_back(x);
    if (a.size() != 5) return false;
    return parse_field(out.min, a[0], 0, 59) && parse_field(out.hour, a[1], 0, 23) && parse_field(out.dom, a[2], 1, 31) && parse_field(out.mon, a[3], 1, 12) && parse_field(out.dow, a[4], 0, 6);
}
static system_clock::time_point round_up_to_next_min(system_clock::time_point tp) {
    auto s = time_point_cast<seconds>(tp);
    auto t = s.time_since_epoch().count();
    t = ((t / 60) + 1) * 60;
    return system_clock::time_point(seconds(t));
}
static bool match(const CronSpec& c, const std::tm& lt) {
    int minute = lt.tm_min, hour = lt.tm_hour, mday = lt.tm_mday, mon = lt.tm_mon + 1, wday = lt.tm_wday;
    if (!c.min.allow[minute]) return false;
    if (!c.hour.allow[hour]) return false;
    if (!c.mon.allow[mon]) return false;
    bool dm = c.dom.allow[mday], dw = c.dow.allow[wday];
    if (!c.dom.isStar && !c.dow.isStar) {
        if (!(dm || dw)) return false;
    }
    else {
        if (!dm) return false;
        if (!dw) return false;
    }
    return true;
}
static system_clock::time_point next_time(const CronSpec& c, system_clock::time_point now) {
    auto tp = round_up_to_next_min(now);
    for (int i = 0; i < 400 * 24 * 60; ++i) {
        time_t tt = system_clock::to_time_t(tp);
        std::tm lt{};
        localtime_s(&lt, &tt);
        if (match(c, lt)) return tp;
        tp += minutes(1);
    }
    return now + minutes(1);
}

struct Task {
    string name, exe, args, priority, workdir;
    CronSpec cron;
    int timeoutSec = 0;
    bool hidden = false;
    system_clock::time_point nextRun = system_clock::time_point::min();
};
static bool parse_bool01(const string& s, bool& v) {
    if (s == "0") {
        v = false;
        return true;
    }
    if (s == "1") {
        v = true;
        return true;
    }
    return false;
}

static bool load_schedule(const wstring& wpath, vector<Task>& out, string& err) {
    out.clear();
    err.clear();
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Не удалось открыть schedule.txt";
        return false;
    }
    DWORD size = GetFileSize(h, nullptr);
    vector<char> buf(size);
    DWORD rd = 0;
    ReadFile(h, buf.data(), size, &rd, nullptr);
    CloseHandle(h);
    string content(buf.begin(), buf.begin() + rd);
    stringstream ss(content);
    string line;
    int lineno = 0;
    while (getline(ss, line)) {
        ++lineno;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        auto parts = split(line, '|');
        if (parts.size() < 8) {
            err = "Строка " + to_string(lineno) + ": ожидалось 8 полей через '|'";
            return false;
        }
        Task t;
        t.name = parts[0];
        t.exe = parts[1];
        t.args = parts[2];
        string cronExpr = parts[3];
        if (!cronExpr.empty() && cronExpr.front() == '"' && cronExpr.back() == '"' && cronExpr.size() >= 2) cronExpr = cronExpr.substr(1, cronExpr.size() - 2);
        if (!parse_cron(cronExpr, t.cron)) {
            err = "Строка " + to_string(lineno) + ": невалидная cron-маска: " + cronExpr;
            return false;
        }
        t.priority = parts[4];
        int v = 0;
        if (!parts[5].empty()) {
            char* e = nullptr;
            long long x = strtoll(parts[5].c_str(), &e, 10);
            if (*e != '\0' || x < 0 || x > 24 * 3600LL) {
                err = "Строка " + to_string(lineno) + ": некорректный timeoutSec";
                return false;
            }
            v = (int)x;
        }
        t.timeoutSec = v;
        t.workdir = parts[6];
        if (!parse_bool01(parts[7], t.hidden)) {
            err = "Строка " + to_string(lineno) + ": hidden должен быть 0/1";
            return false;
        }
        out.push_back(std::move(t));
    }
    return true;
}
static bool file_time(const wstring& wpath, ULONGLONG& lastWrite) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) return false;
    ULARGE_INTEGER ui;
    ui.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    ui.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    lastWrite = ui.QuadPart;
    return true;
}

static void run_process_detached(Task task) {
    cout << "[" << now_str() << "] " << task.name << " -> запуск: " << task.exe << " " << task.args << "\n";
    wstring wexe = utf8_to_utf16(task.exe), wargs = utf8_to_utf16(task.args);
    wstring wcmd = L"\"" + wexe + L"\"";
    if (!wargs.empty()) {
        wcmd += L" ";
        wcmd += wargs;
    }
    vector<wchar_t> cmdBuf(wcmd.begin(), wcmd.end());
    cmdBuf.push_back(L'\0');
    LPWSTR cmdLine = cmdBuf.data();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (task.hidden) {
        si.dwFlags |= STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
    }
    PROCESS_INFORMATION pi{};
    DWORD createFlags = 0;
    wstring wcwd;
    LPCWSTR cwd = nullptr;
    if (!task.workdir.empty()) {
        wcwd = utf8_to_utf16(task.workdir);
        cwd = wcwd.c_str();
    }
    BOOL ok = CreateProcessW(wexe.c_str(), cmdLine, nullptr, nullptr, FALSE, createFlags, nullptr, cwd, &si, &pi);
    if (!ok) {
        DWORD ec = GetLastError();
        cout << "[" << now_str() << "] " << task.name << " -> ошибка CreateProcess: " << ec << "\n";
        return;
    }
    DWORD cls = map_priority_class(task.priority);
    if (!SetPriorityClass(pi.hProcess, cls)) cout << "[" << now_str() << "] " << task.name << " -> предупреждение: не удалось установить приоритет\n";
    DWORD waitMs = (task.timeoutSec > 0) ? (task.timeoutSec * 1000u) : INFINITE;
    DWORD wr = WaitForSingleObject(pi.hProcess, waitMs);
    if (wr == WAIT_TIMEOUT) {
        cout << "[" << now_str() << "] " << task.name << " -> таймаут, завершаем процесс\n";
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD exitCode = 0;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    cout << "[" << now_str() << "] " << task.name << " -> завершён, код: " << exitCode << "\n";
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    ios::sync_with_stdio(false);
    cout << "MiniCron (C++/Windows). Конфиг: schedule.txt. Ctrl+C для выхода.\n";
    const wstring schedPath = L"schedule.txt";
    vector<Task> tasks;
    string loadErr;
    if (!load_schedule(schedPath, tasks, loadErr)) {
        cout << "Ошибка загрузки: " << loadErr << "\n";
        cout << "Создайте schedule.txt и перезапустите.\n";
        return 1;
    }
    auto now = system_clock::now();
    for (auto& t : tasks) t.nextRun = next_time(t.cron, now);
    ULONGLONG lastWrite = 0;
    file_time(schedPath, lastWrite);
    while (true) {
        auto nowtp = system_clock::now();
        ULONGLONG curWrite = lastWrite;
        if (file_time(schedPath, curWrite) && curWrite != lastWrite) {
            cout << "[" << now_str() << "] Обнаружено изменение schedule.txt — перезагрузка…\n";
            vector<Task> nt;
            string er;
            if (load_schedule(schedPath, nt, er)) {
                tasks.swap(nt);
                nowtp = system_clock::now();
                for (auto& t : tasks) t.nextRun = next_time(t.cron, nowtp);
                lastWrite = curWrite;
                cout << "[" << now_str() << "] Загружено задач: " << tasks.size() << "\n";
            }
            else {
                cout << "[" << now_str() << "] Ошибка перезагрузки: " << er << "\n";
                lastWrite = curWrite;
            }
        }
        nowtp = system_clock::now();
        for (auto& t : tasks) {
            if (t.nextRun != system_clock::time_point::min() && t.nextRun <= nowtp) {
                Task c = t;
                std::thread(run_process_detached, c).detach();
                t.nextRun = next_time(t.cron, nowtp);
            }
        }
        system_clock::time_point soonest = system_clock::time_point::max();
        for (auto& t : tasks)
            if (t.nextRun < soonest) soonest = t.nextRun;
        auto wakeAt = std::min(soonest, nowtp + seconds(1));
        if (wakeAt > nowtp) {
            auto ms = duration_cast<milliseconds>(wakeAt - nowtp).count();
            if (ms > 0) Sleep((DWORD)ms);
        }
        else
            Sleep(100);
    }
    return 0;
}
