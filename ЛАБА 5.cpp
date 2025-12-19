#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <cstdio>
#include <cstdlib>
#include <vector>
#include <string>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

// Показываем ошибку и сразу выходим — классика
static void showFatalError(const char* message) {
    std::fprintf(stderr, "[ERROR] %s (GetLastError=%lu, WSA=%d)\n",
        message, static_cast<unsigned long>(GetLastError()), WSAGetLastError());
    std::exit(1);
}

// RAII для старта/завершения WSA — меньше шансов забыть WSACleanup
struct WsaSession {
    WsaSession() {
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            showFatalError("WSAStartup failed");
        }
    }
    ~WsaSession() {
        WSACleanup();
    }
};

// Перевод IP-адреса из DWORD в читаемую строку
static std::string ipToString(DWORD ip_net_order) {
    in_addr ipAddr{};
    ipAddr.S_un.S_addr = ip_net_order;

    char str[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &ipAddr, str, sizeof(str))) {
        return "?";
    }
    return str;
}

// Название TCP-состояния
static const char* tcpStateToString(DWORD state) {
    switch (state) {
    case MIB_TCP_STATE_CLOSED:     return "CLOSED";
    case MIB_TCP_STATE_LISTEN:     return "LISTEN";
    case MIB_TCP_STATE_SYN_SENT:   return "SYN_SENT";
    case MIB_TCP_STATE_SYN_RCVD:   return "SYN_RCVD";
    case MIB_TCP_STATE_ESTAB:      return "ESTABLISHED";
    case MIB_TCP_STATE_FIN_WAIT1:  return "FIN_WAIT1";
    case MIB_TCP_STATE_FIN_WAIT2:  return "FIN_WAIT2";
    case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE_WAIT";
    case MIB_TCP_STATE_CLOSING:    return "CLOSING";
    case MIB_TCP_STATE_LAST_ACK:   return "LAST_ACK";
    case MIB_TCP_STATE_TIME_WAIT:  return "TIME_WAIT";
    case MIB_TCP_STATE_DELETE_TCB: return "DELETE_TCB";
    default: return "UNKNOWN";
    }
}

// TCP-таблица: выводим все IPv4 соединения
static void printTcpTable() {
    DWORD bufSize = 0;

    DWORD result = GetExtendedTcpTable(nullptr, &bufSize, TRUE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER && result != NO_ERROR) {
        showFatalError("GetExtendedTcpTable (size query)");
    }

    std::vector<unsigned char> buffer(bufSize);
    result = GetExtendedTcpTable(buffer.data(), &bufSize, TRUE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
    if (result != NO_ERROR) {
        showFatalError("GetExtendedTcpTable (data fetch)");
    }

    auto* table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buffer.data());

    std::printf("=== TCP (IPv4) Connections ===\n");
    std::printf("%-22s %-22s %-13s %-6s\n", "LOCAL", "REMOTE", "STATE", "PID");

    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& row = table->table[i];

        std::string localIP = ipToString(row.dwLocalAddr);
        std::string remoteIP = ipToString(row.dwRemoteAddr);

        unsigned short localPort = ntohs(static_cast<u_short>(row.dwLocalPort));
        unsigned short remotePort = ntohs(static_cast<u_short>(row.dwRemotePort));

        char localStr[64]{}, remoteStr[64]{};
        std::snprintf(localStr, sizeof(localStr), "%s:%u", localIP.c_str(), localPort);
        std::snprintf(remoteStr, sizeof(remoteStr), "%s:%u", remoteIP.c_str(), remotePort);

        std::printf("%-22s %-22s %-13s %-6lu\n",
            localStr, remoteStr, tcpStateToString(row.dwState), static_cast<unsigned long>(row.dwOwningPid));
    }
}

// UDP-таблица: список всех локальных UDP сокетов
static void printUdpTable() {
    DWORD bufSize = 0;
    DWORD result = GetExtendedUdpTable(nullptr, &bufSize, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    if (result != ERROR_INSUFFICIENT_BUFFER && result != NO_ERROR) {
        showFatalError("GetExtendedUdpTable (size query)");
    }

    std::vector<unsigned char> buffer(bufSize);
    result = GetExtendedUdpTable(buffer.data(), &bufSize, TRUE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    if (result != NO_ERROR) {
        showFatalError("GetExtendedUdpTable (data fetch)");
    }

    auto* table = reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(buffer.data());

    std::printf("\n=== UDP (IPv4) Sockets ===\n");
    std::printf("%-22s %-6s\n", "LOCAL", "PID");

    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        const auto& row = table->table[i];

        std::string localIP = ipToString(row.dwLocalAddr);
        unsigned short port = ntohs(static_cast<u_short>(row.dwLocalPort));

        char addrStr[64]{};
        std::snprintf(addrStr, sizeof(addrStr), "%s:%u", localIP.c_str(), port);

        std::printf("%-22s %-6lu\n", addrStr, static_cast<unsigned long>(row.dwOwningPid));
    }
}

int main() {
    WsaSession wsaSession;

    std::puts("Simple netstat clone using WinAPI (TCP/UDP over IPv4)");
    std::puts("Run as Administrator for full process info.\n");

    printTcpTable();
    printUdpTable();

    std::puts("\nPress Enter to exit...");
    getchar();

    return 0;
}
