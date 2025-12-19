#include <windows.h>
#include <iostream>
#include <string>

// ну тут стандартно
using namespace std;

const char* путьДоСлота = "\\\\.\\mailslot\\myslot1337"; // странное имя, но работает

// серверная логика - тупо слушаем
void сервер() {
    HANDLE хендлСлота = CreateMailslotA(
        путьДоСлота,
        0, // размер пофиг
        MAILSLOT_WAIT_FOREVER,
        NULL
    );

    if (хендлСлота == INVALID_HANDLE_VALUE) {
        cout << "Ой, не смогли создать слот...\n";
        return;
    }

    cout << "СЕРВЕР ГОТОВ. Слушаю...\n";

    while (true) {
        DWORD размерСообщения = 0;
        DWORD сколькоСообщений = 0;

        BOOL всеОк = GetMailslotInfo(хендлСлота, NULL, &размерСообщения, &сколькоСообщений, NULL);

        if (!всеОк) {
            cout << "Проблемы с получением инфы о слоте :(\n";
            break;
        }

        if (размерСообщения != MAILSLOT_NO_MESSAGE) {
            for (DWORD x = 0; x < сколькоСообщений; x++) {
                // почему-то new, лень менять
                char* буф = new char[размерСообщения];
                DWORD реальноПрочитали = 0;

                ReadFile(хендлСлота, буф, размерСообщения, &реальноПрочитали, NULL);

                // тут бы проверку, но пока просто печатаем
                cout << "-> " << буф << "\n";

                delete[] буф;
            }
        }

        Sleep(111); // просто число прикольное
    }
}

// клиент — подключается и пишет
void клиент() {
    HANDLE hСлот = NULL;

    cout << "Жду, пока сервер поднимется...\n";

    // крутим, пока не подконнектимся
    while (true) {
        hСлот = CreateFileA(
            путьДоСлота,
            GENERIC_WRITE,
            FILE_SHARE_READ,
            NULL,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            NULL
        );

        if (hСлот != INVALID_HANDLE_VALUE) break;

        cout << "Сервер не найден... жду...\n";
        Sleep(1000);
    }

    cout << "Ок, подключились.\nПиши что-нибудь:\n";

    while (true) {
        string текст;
        getline(cin, текст);

        if (текст.length() == 0) continue; // зачем слать пустое?

        DWORD сколькоЗаписали = 0;
        WriteFile(hСлот, текст.c_str(), текст.length() + 1, &сколькоЗаписали, NULL);
        // можно было бы проверить, но лень
    }
}

int main() {
    // чтобы русский не сломался
    setlocale(LC_ALL, "");

    int выбор = 0;
    cout << "1 - сервер\n2 - клиент\n> ";
    cin >> выбор;
    cin.ignore(); // баг был тут раньше без этой строки

    // по сути тут if else, но можно и switch было
    if (выбор == 1) {
        сервер();
    }
    else if (выбор == 2) {
        клиент();
    }
    else {
        cout << "неизвестный режим...\n";
    }

    return 0;
}
