#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <commctrl.h>
#include <richedit.h>
#include <string>
#include <atomic>
#include <vector>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <random>
#include <ctime>
#include <mutex>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "advapi32.lib")

using namespace std;
// ============================================================================
// ИДЕНТИФИКАТОРЫ ЭЛЕМЕНТОВ ИНТЕРФЕЙСА
// ============================================================================
#define IDC_COMBO_PORT       101
#define IDC_COMBO_STOPBITS   102
#define IDC_STATIC_STATUS    103
#define IDC_RICH_STATUS      104
#define IDC_EDIT_INPUT       105
#define IDC_EDIT_OUTPUT      106
#define IDC_CHECK_ERROR      107
#define IDC_CHECK_CSMA       108

// Идентификаторы элементов отладочного окна
#define IDC_DEBUG_EDIT       301
#define IDC_DEBUG_BTN_CLEAR  302
#define IDC_DEBUG_STATIC     303

#define IDT_STATUS_TIMER     201

// ============================================================================
// РАСЧЁТ ДЛИНЫ ПОЛЯ FCS И ПАРАМЕТРЫ КОДИРОВАНИЯ (ЛР №3, ВАРИАНТ 3)
// 1. Максимальная длина поля данных: L_data = 279 байт => k = 279 * 8 = 2232 бита.
// 2. Условие исправления одиночных ошибок (неравенство Хэмминга):
//        2^r >= k + r + 1  =>  2^r >= 2233 + r.
//    При r = 11: 2048 < 2244 (недостаточно).
//    При r = 12: 4096 >= 2245 (выполняется).
//    Минимальная длина проверочной части: r = 12 бит (n = 2232 + 12 = 2244 бита).
// 3. Округление до байтов: L_FCS = ceil(12 / 8) = 2 байта.
// 4. Примитивный образующий полином степени 12: G(x) = x^12 + x^6 + x^4 + x + 1.
// ============================================================================
constexpr size_t FRAME_TOTAL_LEN = 300;
constexpr size_t FLAG_BYTES_LEN = 8;
constexpr size_t DATA_BYTES_LEN = 279;
constexpr size_t FCS_BYTES_LEN = 2;
constexpr size_t RESERVED_BYTES_LEN = 9;
constexpr size_t BODY_BYTES_LEN = 1 + 1 + DATA_BYTES_LEN + FCS_BYTES_LEN + RESERVED_BYTES_LEN; // 292 байта

constexpr size_t CYCLIC_K_BITS = DATA_BYTES_LEN * 8;          // 2232 бита
constexpr size_t CYCLIC_R_BITS = 12;                          // 12 бит
constexpr size_t CYCLIC_N_BITS = CYCLIC_K_BITS + CYCLIC_R_BITS; // 2244 бита
constexpr int    ERROR_PROBABILITY = 30;                          // Вероятность одиночной ошибки: 30%

// Коэффициенты образующего полинома G(x) = x^12 + x^6 + x^4 + x + 1
const uint8_t g_generatorPoly[CYCLIC_R_BITS + 1] = {
    1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 1
};

// ============================================================================
// ПАРАМЕТРЫ АЛГОРИТМА ДОСТУПА CSMA/CD И ПАКЕТНОГО РЕЖИМА (ЛР №4, ВАРИАНТ 3)
// 1. Вероятность занятости канала (Carrier Sense): 30%.
// 2. Вероятность коллизии (Collision Detection): 20%.
// 3. Область действия коллизии: в отношении кадра целиком.
// 4. Дополнение (Вариант 3): Пакетный режим (Burst Mode, до 3 кадров подряд
//    за один захват моноканала) и поздняя коллизия (возникает при передаче
//    2-го или 3-го кадра в составе пакета после начала передачи).
// 5. Формула случайной задержки (Exponential Backoff):
//        k = min(n, 10), r = rand(0, 2^k - 1), Delay = r * SlotTime.
// ============================================================================
constexpr int   CSMA_BUSY_PROBABILITY = 30; // Вероятность занятости канала (30%)
constexpr int   CSMA_COLLISION_PROB = 20; // Вероятность коллизии (20%)
constexpr int   CSMA_MAX_RETRIES = 16; // Предельное число попыток передачи
constexpr DWORD CSMA_SLOT_TIME_MS = 20; // Длительность слота времени (мс)
constexpr int   BURST_LIMIT_FRAMES = 3;  // Максимальное число кадров в пакете (Burst Mode)

// Структура кадра фиксированной длины 300 байт
#pragma pack(push, 1)
struct DataFrame {
    char    flag[FLAG_BYTES_LEN];          // Флаг начала кадра ("450501-3")
    uint8_t timestamp;                          // Время формирования кадра  узла (1 байт)
    uint8_t packetType;                    // Тип пакета (1 байт)
    uint8_t data[DATA_BYTES_LEN];          // Поле данных + Padding (279 байт)
    uint8_t fcs[FCS_BYTES_LEN];            // Поле FCS (2 байта, 12 бит CRC)
    uint8_t reserved[RESERVED_BYTES_LEN];  // Зарезервированные байты (9 байт)
};
#pragma pack(pop)

static_assert(sizeof(DataFrame) == FRAME_TOTAL_LEN, "Размер кадра должен быть строго 300 байт");

// Подготовленный кадр для пакетной отправки (Burst Mode)
struct PreparedFrame {
     vector<uint8_t> rawBody;
     vector<uint8_t> stuffedBody;
     vector<uint8_t> transmittedBody;
     vector<bool>    rawMask;
     vector<bool>    stuffedMask;
     vector<bool>    errorMask;
    size_t               chunkLen = 0;
    uint8_t              fcs0 = 0;
    uint8_t              fcs1 = 0;
    bool                 hadBitError = false;
    size_t               errByteIdx = 0;
    int                  errBitIdx = 0;
};

// ============================================================================
// ГЛОБАЛЬНЫЕ ПЕРЕМЕННЫЕ И ДЕСКРИПТОРЫ ОКОН
// ============================================================================
HWND hWndMain = NULL;
HWND hGroupControl = NULL;
HWND hGroupStatus = NULL;
HWND hGroupInput = NULL;
HWND hGroupOutput = NULL;

HWND hComboPort = NULL;
HWND hComboStopBits = NULL;
HWND hCheckError = NULL;
HWND hCheckCsma = NULL;
HWND hStaticHint = NULL;
HWND hStaticStatus = NULL;
HWND hRichStatus = NULL;
HWND hEditInput = NULL;
HWND hEditOutput = NULL;
WNDPROC origEditProc = NULL;

// Дескрипторы отладочного окна
HWND hWndDebug = NULL;
HWND hDebugEdit = NULL;
HWND hDebugBtnClear = NULL;
HWND hDebugStatic = NULL;

HANDLE hSerial = INVALID_HANDLE_VALUE;
HANDLE hReadThread = NULL;

 atomic<bool> g_bRunning(false);
 atomic<bool> g_bErrorEmulation(false);
 atomic<bool> g_bCsmaCdEmulation(false);
 atomic<bool> g_bIsSending(false);

 atomic<unsigned long long> g_txCount(0);          // Передано байт (кратно 300)
 atomic<unsigned long long> g_frameCount(0);       // Отправлено кадров
 atomic<unsigned long long> g_errorCount(0);       // Внесено одиночных ошибок (TX)
 atomic<unsigned long long> g_correctedCount(0);   // Исправлено ошибок кодом (RX)
 atomic<unsigned long long> g_collisionCount(0);   // Всего коллизий CSMA/CD
 atomic<unsigned long long> g_lateCollCount(0);    // Поздних коллизий (Burst Mode)
 atomic<unsigned long long> g_burstCount(0);       // Передано Burst-пакетов

bool g_portLocked = false;
int  g_unsentStartPos = 0;

// Потокобезопасный буфер сообщений для отладочного окна
 mutex g_debugMutex;
 vector< wstring> g_debugPendingLines;

// ============================================================================
// ПРОТОТИПЫ ФУНКЦИЙ
// ============================================================================
bool OpenAndConfigureSerial(int portNumber, BYTE stopBits);
void CloseSerial();
DWORD WINAPI SerialReadThread(LPVOID lpParam);
LRESULT CALLBACK EditSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
void CheckAndAutoSend(HWND hWnd);
void SendBurstFrames(const  vector< string>& chunks);
void AppendTextToOutput(const  string& str);
BYTE GetSelectedStopBits();
 vector<int> GetAvailableComPorts();

void PrintStatusHeaderOnce();
void AppendStatusText(const wchar_t* text, COLORREF color, bool bold);
void AppendStatusFormatted(const wchar_t* prefix, const  vector<uint8_t>& frameBody, size_t dataLen, const  vector<bool>& modifiedMask);
void NonBlockingSleep(DWORD ms);

void AppendDebugLog(const  wstring& line);
void FlushDebugLogToWindow();
void ToggleDebugWindow();
void CreateDebugWindow(HINSTANCE hInstance);


void AppendDebugLog(const  wstring& line) {
    SYSTEMTIME st;
    GetLocalTime(&st);

     wstringstream ss;
    ss << L"[" <<  setw(2) <<  setfill(L'0') << st.wHour << L":"
        <<  setw(2) <<  setfill(L'0') << st.wMinute << L":"
        <<  setw(2) <<  setfill(L'0') << st.wSecond << L"."
        <<  setw(3) <<  setfill(L'0') << st.wMilliseconds << L"] "
        << line << L"\r\n";

    {
         lock_guard< mutex> lock(g_debugMutex);
        g_debugPendingLines.push_back(ss.str());
    }

    if (hWndDebug != NULL && IsWindowVisible(hWndDebug)) {
        PostMessageW(hWndDebug, WM_APP + 1, 0, 0);
    }
}

void FlushDebugLogToWindow() {
    if (hDebugEdit == NULL) return;

     vector< wstring> linesToAppend;
    {
         lock_guard< mutex> lock(g_debugMutex);
        if (g_debugPendingLines.empty()) return;
        linesToAppend.swap(g_debugPendingLines);
    }

     wstring combined;
    for (const auto& s : linesToAppend) combined += s;

    int textLen = GetWindowTextLengthW(hDebugEdit);
    if (textLen > 200000) {
        SetWindowTextW(hDebugEdit, L"");
        textLen = 0;
    }

    SendMessageW(hDebugEdit, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hDebugEdit, EM_REPLACESEL, FALSE, (LPARAM)combined.c_str());
    SendMessageW(hDebugEdit, EM_SCROLLCARET, 0, 0);

    if (hDebugStatic != NULL) {
         wstringstream stats;
        stats << L"Burst-пакетов: " << g_burstCount.load()
            << L" | Коллизий: " << g_collisionCount.load()
            << L" (поздних: " << g_lateCollCount.load() << L")"
            << L" | Ошибок TX: " << g_errorCount.load()
            << L" | Исправлено RX: " << g_correctedCount.load();
        SetWindowTextW(hDebugStatic, stats.str().c_str());
    }
}

void ToggleDebugWindow() {
    if (hWndDebug == NULL) return;

    if (IsWindowVisible(hWndDebug)) {
        ShowWindow(hWndDebug, SW_HIDE);
        if (hEditInput != NULL) SetFocus(hEditInput);
    }
    else {
        ShowWindow(hWndDebug, SW_SHOW);
        SetForegroundWindow(hWndDebug);
        FlushDebugLogToWindow();
    }
}

LRESULT CALLBACK WndProcDebug(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HFONT hGuiFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        HFONT hMonoFont = CreateFontW(
            15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            RUSSIAN_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas"
        );

        hDebugStatic = CreateWindowW(L"STATIC",
            L"",
            WS_CHILD | WS_VISIBLE, 10, 12, 620, 20, hWnd, (HMENU)IDC_DEBUG_STATIC, NULL, NULL);
        SendMessageW(hDebugStatic, WM_SETFONT, (WPARAM)hGuiFont, TRUE);

        hDebugBtnClear = CreateWindowW(L"BUTTON", L"Очистить лог",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            640, 8, 120, 26, hWnd, (HMENU)IDC_DEBUG_BTN_CLEAR, NULL, NULL);
        SendMessageW(hDebugBtnClear, WM_SETFONT, (WPARAM)hGuiFont, TRUE);

        hDebugEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL |
            ES_READONLY | WS_VSCROLL | WS_HSCROLL,
            10, 40, 750, 380, hWnd, (HMENU)IDC_DEBUG_EDIT, NULL, NULL);
        SendMessageW(hDebugEdit, WM_SETFONT, (WPARAM)(hMonoFont ? hMonoFont : hGuiFont), TRUE);
        SendMessageW(hDebugEdit, EM_SETLIMITTEXT, 0, 0);
        break;
    }

    case WM_SIZE: {
        int w = LOWORD(lParam);
        int h = HIWORD(lParam);
        if (w > 160 && h > 80) {
            MoveWindow(hDebugStatic, 10, 12, w - 145, 20, TRUE);
            MoveWindow(hDebugBtnClear, w - 130, 8, 120, 26, TRUE);
            MoveWindow(hDebugEdit, 10, 40, w - 20, h - 50, TRUE);
        }
        break;
    }

    case WM_COMMAND: {
        if (LOWORD(wParam) == IDC_DEBUG_BTN_CLEAR && HIWORD(wParam) == BN_CLICKED) {
            SetWindowTextW(hDebugEdit, L"");
        }
        break;
    }

    case WM_APP + 1: {
        FlushDebugLogToWindow();
        break;
    }

    case WM_CLOSE: {
        // Скрываем окно без уничтожения, чтобы сохранить историю лога
        ShowWindow(hWnd, SW_HIDE);
        if (hEditInput != NULL) SetFocus(hEditInput);
        return 0;
    }

    default:
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return 0;
}

void CreateDebugWindow(HINSTANCE hInstance) {
    const wchar_t DEBUG_CLASS[] = L"OSKS_Lab4_DebugWindow";
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProcDebug;
    wc.hInstance = hInstance;
    wc.lpszClassName = DEBUG_CLASS;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    hWndDebug = CreateWindowExW(
        WS_EX_TOOLWINDOW, DEBUG_CLASS,
        L"Отладочное окно — Журнал CSMA/CD, Burst Mode и CRC (Ctrl+D / F12)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 820, 480,
        hWndMain, NULL, hInstance, NULL
    );

    AppendDebugLog(L"Отладочный журнал инициализирован. Нажмите Ctrl+D или F12 для открытия/скрытия.");
}

// ============================================================================
// ПОМЕХОУСТОЙЧИВЫЙ ЦИКЛИЧЕСКИЙ КОД («КАК НА БУМАГЕ»)
// ============================================================================
 vector<uint8_t> DividePolynomialModulo2( vector<uint8_t> dividend) {
    const size_t gLen = CYCLIC_R_BITS + 1; // 13 бит
    for (size_t i = 0; i + gLen <= dividend.size(); ++i) {
        if (dividend[i] == 1) {
            for (size_t j = 0; j < gLen; ++j) {
                dividend[i + j] ^= g_generatorPoly[j];
            }
        }
    }
    return  vector<uint8_t>(dividend.end() - CYCLIC_R_BITS, dividend.end());
}

void CalculateCyclicFCS(const  vector<uint8_t>& dataBytes, uint8_t& outFcs0, uint8_t& outFcs1) {
     vector<uint8_t> bits;
    bits.reserve(CYCLIC_N_BITS);

    for (size_t i = 0; i < DATA_BYTES_LEN; ++i) {
        uint8_t b = (i < dataBytes.size()) ? dataBytes[i] : 0;
        for (int bit = 7; bit >= 0; --bit) {
            bits.push_back((b >> bit) & 1);
        }
    }

    for (size_t i = 0; i < CYCLIC_R_BITS; ++i) {
        bits.push_back(0);
    }

     vector<uint8_t> rem = DividePolynomialModulo2(bits);

    outFcs0 = 0;
    outFcs1 = 0;
    for (int i = 0; i < 8; ++i) {
        if (rem[i]) outFcs0 |= (1 << (7 - i));
    }
    for (int i = 0; i < 4; ++i) {
        if (rem[8 + i]) outFcs1 |= (1 << (7 - i));
    }
}

// Возвращает: -1 если ошибок нет, >= 0 если исправлен бит в позиции pos, -2 если ошибка не исправлена
int CyclicDecodeAndCorrect( vector<uint8_t>& dataBytes, uint8_t fcs0, uint8_t fcs1) {
     vector<uint8_t> codeword;
    codeword.reserve(CYCLIC_N_BITS);

    for (size_t i = 0; i < DATA_BYTES_LEN; ++i) {
        for (int bit = 7; bit >= 0; --bit) {
            codeword.push_back((dataBytes[i] >> bit) & 1);
        }
    }
    for (int i = 0; i < 8; ++i) codeword.push_back((fcs0 >> (7 - i)) & 1);
    for (int i = 0; i < 4; ++i) codeword.push_back((fcs1 >> (7 - i)) & 1);

     vector<uint8_t> syndrome = DividePolynomialModulo2(codeword);

    bool hasError = false;
    for (uint8_t bit : syndrome) {
        if (bit != 0) { hasError = true; break; }
    }
    if (!hasError) return -1;

    uint8_t reg[CYCLIC_R_BITS + 1] = { 0 };
    reg[CYCLIC_R_BITS] = 1;

    for (int pos = (int)CYCLIC_N_BITS - 1; pos >= 0; --pos) {
        bool match = true;
        for (size_t j = 0; j < CYCLIC_R_BITS; ++j) {
            if (reg[1 + j] != syndrome[j]) { match = false; break; }
        }

        if (match) {
            if ((size_t)pos < CYCLIC_K_BITS) {
                size_t byteIdx = (size_t)pos / 8;
                int bitIdx = 7 - ((int)pos % 8);
                dataBytes[byteIdx] ^= (1 << bitIdx);
            }
            return pos;
        }

        for (size_t j = 0; j < CYCLIC_R_BITS; ++j) reg[j] = reg[j + 1];
        reg[CYCLIC_R_BITS] = 0;
        if (reg[0] == 1) {
            for (size_t j = 0; j <= CYCLIC_R_BITS; ++j) reg[j] ^= g_generatorPoly[j];
        }
    }
    return -2;
}

// ============================================================================
// ЭМУЛЯЦИЯ ОДИНОЧНЫХ ОШИБОК (ЛР №3: ВЕРОЯТНОСТЬ 30%)
// ============================================================================
bool EmulateDataError( vector<uint8_t>& frameBody, size_t dataLen,
     vector<bool>& errorModifiedMask, size_t& outByteIdx, int& outBitIdx) {
    errorModifiedMask.assign(frameBody.size(), false);
    outByteIdx = 0;
    outBitIdx = 0;

    if (!g_bErrorEmulation.load() || dataLen == 0) return false;

    static  mt19937 rng((unsigned int) time(NULL) ^ (unsigned int)GetTickCount());
     uniform_int_distribution<int> probDist(0, 99);

    if (probDist(rng) < ERROR_PROBABILITY) {
        size_t dataOffset = 2; // timestamp(1) + PacketType(1)
         uniform_int_distribution<size_t> byteDist(0, dataLen - 1);
         uniform_int_distribution<int> bitDist(0, 7);

        size_t relByte = byteDist(rng);
        int bitIdx = bitDist(rng);
        size_t targetIdx = dataOffset + relByte;

        frameBody[targetIdx] ^= (uint8_t)(1 << bitIdx);
        errorModifiedMask[targetIdx] = true;
        g_errorCount++;

        outByteIdx = relByte;
        outBitIdx = bitIdx;
        return true;
    }
    return false;
}

// ============================================================================
// БИТ-СТАФФИНГ ДЛЯ ФЛАГА "450501-3" (63 БИТА)
// ============================================================================
const bool g_pattern63[63] = {
    0, 0, 1, 1, 0, 1, 0, 0, // '4'
    0, 0, 1, 1, 0, 1, 0, 1, // '5'
    0, 0, 1, 1, 0, 0, 0, 0, // '0'
    0, 0, 1, 1, 0, 1, 0, 1, // '5'
    0, 0, 1, 1, 0, 0, 0, 0, // '0'
    0, 0, 1, 1, 0, 0, 0, 1, // '1'
    0, 0, 1, 0, 1, 1, 0, 1, // '-'
    0, 0, 1, 1, 0, 0, 1     // '3' (первые 7 бит)
};

void BitStuff(const  vector<uint8_t>& inData,  vector<uint8_t>& outData,  vector<bool>& modifiedBytes) {
    outData.clear();
    modifiedBytes.clear();

     vector<bool> inBits;
    for (uint8_t b : inData) {
        for (int i = 7; i >= 0; --i) inBits.push_back((b >> i) & 1);
    }

     vector<bool> outBits;
     vector<bool> bitModifiedMask;

    size_t i = 0;
    while (i < inBits.size()) {
        bool match = false;
        if (i + 63 <= inBits.size()) {
            match = true;
            for (int k = 0; k < 63; ++k) {
                if (inBits[i + k] != g_pattern63[k]) {
                    match = false;
                    break;
                }
            }
        }

        if (match) {
            for (int k = 0; k < 63; ++k) {
                outBits.push_back(inBits[i + k]);
                bitModifiedMask.push_back(false);
            }
            outBits.push_back(false);
            bitModifiedMask.push_back(true);
            i += 63;
        }
        else {
            outBits.push_back(inBits[i]);
            bitModifiedMask.push_back(false);
            i++;
        }
    }

    while (outBits.size() % 8 != 0) {
        outBits.push_back(false);
        bitModifiedMask.push_back(false);
    }

    for (size_t byteIdx = 0; byteIdx < outBits.size(); byteIdx += 8) {
        uint8_t b = 0;
        bool byteMod = false;
        for (int bitIdx = 0; bitIdx < 8; ++bitIdx) {
            if (outBits[byteIdx + bitIdx]) b |= (1 << (7 - bitIdx));
            if (bitModifiedMask[byteIdx + bitIdx]) byteMod = true;
        }
        outData.push_back(b);
        modifiedBytes.push_back(byteMod);
    }
}

 vector<uint8_t> BitDestuff(const  vector<uint8_t>& inData) {
     vector<bool> inBits;
    for (uint8_t b : inData) {
        for (int i = 7; i >= 0; --i) inBits.push_back((b >> i) & 1);
    }

     vector<bool> outBits;
    size_t i = 0;
    while (i < inBits.size()) {
        bool match = false;
        if (i + 63 <= inBits.size()) {
            match = true;
            for (int k = 0; k < 63; ++k) {
                if (inBits[i + k] != g_pattern63[k]) {
                    match = false;
                    break;
                }
            }
        }

        if (match) {
            for (int k = 0; k < 63; ++k) outBits.push_back(inBits[i + k]);
            i += 63;
            if (i < inBits.size()) i++;
        }
        else {
            outBits.push_back(inBits[i]);
            i++;
        }
    }

     vector<uint8_t> outBytes;
    for (size_t byteIdx = 0; byteIdx + 8 <= outBits.size(); byteIdx += 8) {
        uint8_t b = 0;
        for (int bitIdx = 0; bitIdx < 8; ++bitIdx) {
            if (outBits[byteIdx + bitIdx]) b |= (1 << (7 - bitIdx));
        }
        outBytes.push_back(b);
    }
    return outBytes;
}

// ============================================================================
// ПОИСК И НАСТРОЙКА COM-ПОРТОВ
// ============================================================================
 vector<int> GetAvailableComPorts() {
     vector<int> ports;
    wchar_t targetPath[256];

    for (int i = 1; i <= 256; ++i) {
         wstring portName = L"COM" +  to_wstring(i);
        if (QueryDosDeviceW(portName.c_str(), targetPath, 256) != 0) {
            ports.push_back(i);
        }
    }

    HKEY hKey;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        wchar_t valName[256];
        BYTE data[256];
        DWORD index = 0, nameLen = 256, dataSize = 256, type = 0;

        while (RegEnumValueW(hKey, index++, valName, &nameLen, NULL, &type, data, &dataSize) == ERROR_SUCCESS) {
            if (type == REG_SZ) {
                 wstring portStr((wchar_t*)data);
                if (portStr.rfind(L"COM", 0) == 0) {
                    try {
                        int num =  stoi(portStr.substr(3));
                        if ( find(ports.begin(), ports.end(), num) == ports.end()) {
                            ports.push_back(num);
                        }
                    }
                    catch (...) {}
                }
            }
            nameLen = 256; dataSize = 256;
        }
        RegCloseKey(hKey);
    }
     sort(ports.begin(), ports.end());
    return ports;
}

bool OpenAndConfigureSerial(int portNumber, BYTE stopBits) {
    CloseSerial();

     wstring portName = L"\\\\.\\COM" +  to_wstring(portNumber);
    hSerial = CreateFileW(portName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);

    if (hSerial == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
         wstring msg = L"Не удалось открыть " + portName + L"\n";
        if (err == ERROR_FILE_NOT_FOUND) msg += L"Причина: Порт отсутствует в системе.";
        else if (err == ERROR_ACCESS_DENIED) msg += L"Причина: Порт уже занят другой программой.";
        else msg += L"Код ошибки: " +  to_wstring(err);
        MessageBoxW(hWndMain, msg.c_str(), L"Ошибка подключения", MB_ICONWARNING | MB_OK);
        return false;
    }

    SetupComm(hSerial, 4096, 4096);

    DCB dcb = { 0 };
    dcb.DCBlength = sizeof(DCB);
    if (!GetCommState(hSerial, &dcb)) {
        CloseSerial();
        return false;
    }

    dcb.BaudRate = CBR_9600;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = stopBits;

    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;

    if (!SetCommState(hSerial, &dcb)) {
        CloseSerial();
        return false;
    }

    COMMTIMEOUTS timeouts = { 0 };
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = 0;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = 1000;
    SetCommTimeouts(hSerial, &timeouts);

    PurgeComm(hSerial, PURGE_TXCLEAR | PURGE_RXCLEAR);

    g_bRunning = true;
    hReadThread = CreateThread(NULL, 0, SerialReadThread, NULL, 0, NULL);

    if (!g_portLocked) {
        g_portLocked = true;
        EnableWindow(hComboPort, FALSE);
    }

    AppendDebugLog(L"[COM] Открыт порт COM" +  to_wstring(portNumber) +
        L" (9600 8N" +  to_wstring(stopBits == TWOSTOPBITS ? 2 : 1) + L").");
    return true;
}

void CloseSerial() {
    g_bRunning = false;
    if (hReadThread != NULL) {
        WaitForSingleObject(hReadThread, 500);
        CloseHandle(hReadThread);
        hReadThread = NULL;
    }
    if (hSerial != INVALID_HANDLE_VALUE) {
        CloseHandle(hSerial);
        hSerial = INVALID_HANDLE_VALUE;
    }
}

// ============================================================================
// ПОТОК ПРИЁМА КАДРОВ (С ИСПРАВЛЕНИЕМ ОШИБОК ЦИКЛИЧЕСКИМ КОДОМ)
// ============================================================================
DWORD WINAPI SerialReadThread(LPVOID lpParam) {
     vector<uint8_t> rxBuffer;
    char tempBuf[256];
    DWORD bytesRead = 0;
    const  string flagStr = "450501-3";

    while (g_bRunning) {
        if (hSerial == INVALID_HANDLE_VALUE) {
            Sleep(50);
            continue;
        }

        BOOL success = ReadFile(hSerial, tempBuf, sizeof(tempBuf), &bytesRead, NULL);
        if (success && bytesRead > 0) {
            rxBuffer.insert(rxBuffer.end(), tempBuf, tempBuf + bytesRead);

            while (rxBuffer.size() >= FRAME_TOTAL_LEN) {
                auto it =  search(rxBuffer.begin(), rxBuffer.end(), flagStr.begin(), flagStr.end());
                if (it == rxBuffer.end()) {
                    if (rxBuffer.size() > FLAG_BYTES_LEN) {
                        rxBuffer.erase(rxBuffer.begin(), rxBuffer.end() - FLAG_BYTES_LEN);
                    }
                    break;
                }

                if (it != rxBuffer.begin()) rxBuffer.erase(rxBuffer.begin(), it);
                if (rxBuffer.size() < FRAME_TOTAL_LEN) break;

                 vector<uint8_t> stuffedBody(rxBuffer.begin() + FLAG_BYTES_LEN, rxBuffer.begin() + FRAME_TOTAL_LEN);
                rxBuffer.erase(rxBuffer.begin(), rxBuffer.begin() + FRAME_TOTAL_LEN);

                 vector<uint8_t> rawBody = BitDestuff(stuffedBody);

                if (rawBody.size() >= 2 + DATA_BYTES_LEN + FCS_BYTES_LEN) {
                     vector<uint8_t> dataField(rawBody.begin() + 2, rawBody.begin() + 2 + DATA_BYTES_LEN);
                    uint8_t receivedFcs0 = rawBody[281];
                    uint8_t receivedFcs1 = rawBody[282];

                    int corrPos = CyclicDecodeAndCorrect(dataField, receivedFcs0, receivedFcs1);
                    if (corrPos >= 0) {
                        g_correctedCount++;
                         wstringstream dss;
                        dss << L"[RX CRC] Обнаружена и исправлена одиночная ошибка! Позиция бита: "
                            << corrPos << L" (байт данных #" << (corrPos / 8)
                            << L", бит #" << (7 - (corrPos % 8)) << L").";
                        AppendDebugLog(dss.str());
                    }
                    else if (corrPos == -2) {
                        AppendDebugLog(L"[RX CRC] ВНИМАНИЕ: Обнаружена кратная неисправляемая ошибка!");
                    }
                    else {
                        AppendDebugLog(L"[RX CRC] Кадр принят без ошибок (синдром S(x) = 0).");
                    }

                    const char* pData = reinterpret_cast<const char*>(dataField.data());
                    size_t textLen = 0;
                    while (textLen < DATA_BYTES_LEN && pData[textLen] != '\0') {
                        textLen++;
                    }

                    if (textLen > 0) {
                        AppendTextToOutput( string(pData, textLen));
                    }
                }
            }
        }
        else {
            Sleep(10);
        }
    }
    return 0;
}

void AppendTextToOutput(const  string& str) {
    int wlen = MultiByteToWideChar(CP_ACP, 0, str.c_str(), (int)str.length(), NULL, 0);
    if (wlen <= 0) return;
     wstring wstr(wlen, 0);
    MultiByteToWideChar(CP_ACP, 0, str.c_str(), (int)str.length(), &wstr[0], wlen);

    int textLen = GetWindowTextLengthW(hEditOutput);
    SendMessageW(hEditOutput, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hEditOutput, EM_REPLACESEL, FALSE, (LPARAM)wstr.c_str());
    SendMessageW(hEditOutput, EM_SCROLLCARET, 0, 0);
}

BYTE GetSelectedStopBits() {
    int idx = (int)SendMessageW(hComboStopBits, CB_GETCURSEL, 0, 0);
    return (idx == 1) ? TWOSTOPBITS : ONESTOPBIT;
}

// ============================================================================
// ВЫВОД В ОКНО СОСТОЯНИЯ (МОНОШИРИННЫЙ ШРИФТ CONSOLAS)
// ============================================================================
void ApplyMonoFormat(CHARFORMAT2W& cf) {
    ZeroMemory(&cf, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_CHARSET;
    cf.bCharSet = RUSSIAN_CHARSET;
    cf.yHeight = 165; // ~8.25 pt моноширинный шрифт
    wcscpy_s(cf.szFaceName, L"Consolas");
}

void AppendFormattedHexByte(uint8_t b, bool isModified, bool addComma) {
    CHARFORMAT2W cf;
    ApplyMonoFormat(cf);
    cf.dwMask |= CFM_UNDERLINE | CFM_COLOR | CFM_BOLD;
    cf.crTextColor = isModified ? RGB(180, 0, 0) : RGB(0, 0, 0);
    cf.dwEffects = isModified ? (CFE_UNDERLINE | CFE_BOLD) : 0;

     wstringstream ss;
    ss <<  uppercase <<  hex <<  setw(2) <<  setfill(L'0') << (int)b << L"h";
    if (addComma) ss << L",";

     wstring token = ss.str();
    int textLen = GetWindowTextLengthW(hRichStatus);
    SendMessageW(hRichStatus, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hRichStatus, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessageW(hRichStatus, EM_REPLACESEL, FALSE, (LPARAM)token.c_str());
}

void AppendFieldSeparator() {
    CHARFORMAT2W cf;
    ApplyMonoFormat(cf);
    cf.dwMask |= CFM_UNDERLINE | CFM_BOLD;
    cf.dwEffects = 0;

    int textLen = GetWindowTextLengthW(hRichStatus);
    SendMessageW(hRichStatus, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hRichStatus, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessageW(hRichStatus, EM_REPLACESEL, FALSE, (LPARAM)L" ");
}

void AppendStatusText(const wchar_t* text, COLORREF color, bool bold) {
    CHARFORMAT2W cf;
    ApplyMonoFormat(cf);
    cf.dwMask |= CFM_BOLD | CFM_COLOR | CFM_UNDERLINE;
    cf.dwEffects = bold ? CFE_BOLD : 0;
    cf.crTextColor = color;

    int textLen = GetWindowTextLengthW(hRichStatus);
    SendMessageW(hRichStatus, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hRichStatus, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessageW(hRichStatus, EM_REPLACESEL, FALSE, (LPARAM)text);
}

void PrintStatusHeaderOnce() {
     wstring header =
        L"Поля: [Заголовок] [Время формирования кадра ] [Тип] [Данные] [FCS (2 байта)]\r\n"
        L"------------------------------------------------------------------------\r\n";
    AppendStatusText(header.c_str(), RGB(10, 60, 160), true);
}

void AppendStatusFormatted(const wchar_t* prefix, const  vector<uint8_t>& frameBody, size_t dataLen, const  vector<bool>& modifiedMask) {
    AppendStatusText(prefix, RGB(30, 30, 30), true);

    // 1. Заголовок (8 байт: "450501-3")
    const uint8_t flagBytes[] = { '4', '5', '0', '5', '0', '1', '-', '3' };
    for (int i = 0; i < 8; ++i) {
        AppendFormattedHexByte(flagBytes[i], false, (i < 7));
    }
    AppendFieldSeparator();

    // 2. Время формирования кадра  узла (1 байт)
    uint8_t timestamp = (frameBody.size() > 0) ? frameBody[0] : 0;
    bool modtimestamp = (modifiedMask.size() > 0) ? modifiedMask[0] : false;
    AppendFormattedHexByte(timestamp, modtimestamp, false);
    AppendFieldSeparator();

    // 3. Тип кадра (1 байт)
    uint8_t type = (frameBody.size() > 1) ? frameBody[1] : 0;
    bool modType = (modifiedMask.size() > 1) ? modifiedMask[1] : false;
    AppendFormattedHexByte(type, modType, false);
    AppendFieldSeparator();

    // 4. Поле данных (полезная часть)
    size_t dataOffset = 2;
    for (size_t i = 0; i < dataLen; ++i) {
        size_t idx = dataOffset + i;
        if (idx < frameBody.size()) {
            uint8_t b = frameBody[idx];
            bool m = (idx < modifiedMask.size()) ? modifiedMask[idx] : false;
            AppendFormattedHexByte(b, m, (i + 1 < dataLen));
        }
    }
    AppendFieldSeparator();

    // 5. Поле FCS (2 байта: индексы 281 и 282)
    size_t fcsIdx0 = 281, fcsIdx1 = 282;
    uint8_t fcs0 = (fcsIdx0 < frameBody.size()) ? frameBody[fcsIdx0] : 0;
    uint8_t fcs1 = (fcsIdx1 < frameBody.size()) ? frameBody[fcsIdx1] : 0;
    bool modFcs0 = (fcsIdx0 < modifiedMask.size()) ? modifiedMask[fcsIdx0] : false;
    bool modFcs1 = (fcsIdx1 < modifiedMask.size()) ? modifiedMask[fcsIdx1] : false;

    AppendFormattedHexByte(fcs0, modFcs0, true);
    AppendFormattedHexByte(fcs1, modFcs1, false);

    AppendStatusText(L"\r\n", RGB(0, 0, 0), false);
    SendMessageW(hRichStatus, WM_HSCROLL, SB_LEFT, 0);
}

// ============================================================================
// НЕБЛОКИРУЮЩАЯ ПАУЗА (БЕЗ РАСПАРАЛЛЕЛИВАНИЯ АЛГОРИТМА CSMA/CD)
// ============================================================================
void NonBlockingSleep(DWORD ms) {
    if (ms == 0) return;
    DWORD start = GetTickCount();
    MSG msg;
    while (GetTickCount() - start < ms) {
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage((int)msg.wParam);
                return;
            }
            if (msg.message == WM_KEYDOWN) {
                bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if ((ctrl && msg.wParam == 'D') || msg.wParam == VK_F12) {
                    ToggleDebugWindow();
                    continue;
                }
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(1);
    }
}

// ============================================================================
// ПАКЕТНАЯ ПЕРЕДАЧА С АЛГОРИТМОМ CSMA/CD, BURST MODE И ПОЗДНЕЙ КОЛЛИЗИЕЙ
// ============================================================================
PreparedFrame BuildPreparedFrame(const  string& chunk) {
    PreparedFrame pf;
    pf.chunkLen = chunk.length();

     vector<uint8_t> dataField(DATA_BYTES_LEN, 0x00);
    for (size_t i = 0; i < pf.chunkLen && i < DATA_BYTES_LEN; ++i) {
        dataField[i] = (uint8_t)chunk[i];
    }

    // Расчёт 2-байтового поля FCS циклическим кодом
    CalculateCyclicFCS(dataField, pf.fcs0, pf.fcs1);

    // Сборка тела кадра (292 байта)
    pf.rawBody.reserve(BODY_BYTES_LEN);
    pf.rawBody.push_back(0x00); // timestamp
    pf.rawBody.push_back(0x01); // PacketType
    pf.rawBody.insert(pf.rawBody.end(), dataField.begin(), dataField.end());
    pf.rawBody.push_back(pf.fcs0);
    pf.rawBody.push_back(pf.fcs1);
    for (size_t i = 0; i < RESERVED_BYTES_LEN; ++i) {
        pf.rawBody.push_back(0x00);
    }

    pf.rawMask.assign(pf.rawBody.size(), false);

    // Бит-стаффинг кадра с заполненным полем FCS
    BitStuff(pf.rawBody, pf.stuffedBody, pf.stuffedMask);
    pf.stuffedBody.resize(BODY_BYTES_LEN, 0x00);
    pf.stuffedMask.resize(BODY_BYTES_LEN, false);

    // Эмуляция одиночной битовой ошибки (30%) непосредственно перед передачей
    pf.transmittedBody = pf.stuffedBody;
    pf.hadBitError = EmulateDataError(pf.transmittedBody, pf.chunkLen, pf.errorMask, pf.errByteIdx, pf.errBitIdx);

    return pf;
}

void SendBurstFrames(const  vector< string>& chunks) {
    if (hSerial == INVALID_HANDLE_VALUE || chunks.empty()) return;
    if (g_bIsSending.exchange(true)) return; // Защита от повторного входа (рекурсии)

    static  mt19937 rng((unsigned int) time(NULL) ^ (unsigned int)GetTickCount());

    size_t idx = 0;
    while (idx < chunks.size()) {
        // 1. Формируем пакет (Burst Mode) размером до BURST_LIMIT_FRAMES (3) кадров
         vector<PreparedFrame> burst;
        while (burst.size() < (size_t)BURST_LIMIT_FRAMES && idx < chunks.size()) {
            PreparedFrame pf = BuildPreparedFrame(chunks[idx]);
            burst.push_back(pf);
            idx++;

             wstringstream fss;
            fss << L"[TX FRAME] Кадр сформирован (данных: " << pf.chunkLen
                << L" Б, FCS: " <<  uppercase <<  hex
                <<  setw(2) <<  setfill(L'0') << (int)pf.fcs0 << L"h,"
                <<  setw(2) <<  setfill(L'0') << (int)pf.fcs1 << L"h" <<  dec << L")";
            if (pf.hadBitError) {
                fss << L" -> Эмуляция ошибки (30%): байт данных #" << pf.errByteIdx
                    << L", бит #" << pf.errBitIdx;
            }
            AppendDebugLog(fss.str());
        }

        g_burstCount++;
        AppendDebugLog(L"[TX BURST] Начало передачи пакета из " +  to_wstring(burst.size()) + L" кадр(ов).");

        // Подготовка окна состояния для последнего кадра пакета и динамики коллизий
        SetWindowTextW(hRichStatus, L"");
        PrintStatusHeaderOnce();
        AppendStatusText(L"Коллизии (CSMA/CD): ", RGB(150, 20, 20), true);

        // 2. Алгоритм CSMA/CD (в отношении кадра/пакета целиком)
        int n = 0;
        bool success = false;

        while (n < CSMA_MAX_RETRIES) {
            if (g_bCsmaCdEmulation.load()) {
                 uniform_int_distribution<int> probDist(0, 99);

                // ШАГ 1: Прослушивание канала (Carrier Sense — 30% занят)
                int busyWaits = 0;
                while (probDist(rng) < CSMA_BUSY_PROBABILITY) {
                    busyWaits++;
                    AppendDebugLog(L"[CSMA/CD] Шаг 1 (Carrier Sense): канал занят (30%), ожидание 30 мс...");
                    NonBlockingSleep(30);
                    if (busyWaits >= 10) break;
                }

                // ШАГ 2: Обнаружение коллизии (Collision Detection — 20%)
                if (probDist(rng) < CSMA_COLLISION_PROB) {
                    n++;
                    g_collisionCount++;

                    // Проверка на позднюю коллизию (дополнение Варианта 3: Burst Mode)
                    bool isLateCollision = false;
                    int collidedFrameIndex = 0;
                    if (burst.size() > 1) {
                         uniform_int_distribution<int> frameDist(0, (int)burst.size() - 1);
                        collidedFrameIndex = frameDist(rng);
                        if (collidedFrameIndex > 0) {
                            isLateCollision = true;
                            g_lateCollCount++;
                        }
                    }

                    if (isLateCollision) {
                        AppendStatusText(L"*(поздн.) ", RGB(210, 0, 0), true);
                        NonBlockingSleep(45); // Дополнительная задержка передачи предыдущих кадров пакета
                    }
                    else {
                        AppendStatusText(L"* ", RGB(210, 0, 0), true);
                    }

                    // ШАГ 3: Розыгрыш случайной задержки (Exponential Backoff)
                    // k = min(n, 10), r = rand(0, 2^k - 1), Delay = r * SlotTime
                    int k =  min(n, 10);
                    int maxR = (1 << k) - 1;
                     uniform_int_distribution<int> rDist(0, maxR);
                    int r = rDist(rng);
                    DWORD backoffMs = (DWORD)r * CSMA_SLOT_TIME_MS;

                     wstringstream css;
                    css << L"[CSMA/CD] Шаг 2 (Collision): обнаружена "
                        << (isLateCollision ? L"ПОЗДНЯЯ коллизия (кадр #" +  to_wstring(collidedFrameIndex + 1) + L" пакета)"
                            : L"коллизия кадра")
                        << L" (попытка n=" << n << L"). Шаг 3 (Backoff): k=" << k
                        << L", r=" << r << L" из [0.." << maxR << L"], задержка=" << backoffMs << L" мс.";
                    AppendDebugLog(css.str());

                    NonBlockingSleep(backoffMs);
                    continue; // Повторная передача всего пакета
                }
            }

            success = true;
            break;
        }

        // Завершение строки статуса коллизий в окне состояния
        if (success) {
            if (n == 0) {
                AppendStatusText(L"Отсутствуют (Успех)\r\n", RGB(15, 120, 30), true);
            }
            else {
                AppendStatusText(L"-> Успешно передано\r\n", RGB(15, 120, 30), true);
            }

            // 3. Физическая отправка всех кадров пакета (Burst) в COM-порт
            for (size_t fIdx = 0; fIdx < burst.size(); ++fIdx) {
                const auto& pf = burst[fIdx];
                 vector<uint8_t> fullPacket;
                fullPacket.reserve(FRAME_TOTAL_LEN);
                fullPacket.insert(fullPacket.end(), "450501-3", "450501-3" + FLAG_BYTES_LEN);
                fullPacket.insert(fullPacket.end(), pf.transmittedBody.begin(), pf.transmittedBody.end());

                DWORD written = 0;
                WriteFile(hSerial, fullPacket.data(), (DWORD)fullPacket.size(), &written, NULL);

                g_txCount += FRAME_TOTAL_LEN;
                g_frameCount++;

                if (fIdx + 1 < burst.size()) {
                    NonBlockingSleep(10); // Межкадровый интервал (IFG) внутри пакета
                }
            }
            AppendDebugLog(L"[TX BURST] Пакет успешно отправлен в COM-порт (попыток коллизий: " +  to_wstring(n) + L").");
        }
        else {
            AppendStatusText(L"-> Сброс (лимит 16 попыток)\r\n", RGB(180, 0, 0), true);
            AppendDebugLog(L"[CSMA/CD] ОШИБКА: Превышен лимит 16 попыток. Пакет сброшен.");
        }

        // Вывод дампа последнего из переданных кадров в окно состояния
        const PreparedFrame& lastFrame = burst.back();
        AppendStatusFormatted(L"До стаффинга:    ", lastFrame.rawBody, lastFrame.chunkLen, lastFrame.rawMask);
        AppendStatusFormatted(L"После стаффинга: ", lastFrame.stuffedBody, lastFrame.chunkLen, lastFrame.stuffedMask);
        AppendStatusFormatted(L"После ошибки:    ", lastFrame.transmittedBody, lastFrame.chunkLen, lastFrame.errorMask);
    }

    g_bIsSending = false;
}

// Автоматическая отправка при накоплении порций по 279 байт
void CheckAndAutoSend(HWND hWnd) {
    if (hSerial == INVALID_HANDLE_VALUE || g_bIsSending.load()) return;

    while (true) {
        int totalLen = GetWindowTextLengthW(hWnd);
        if (totalLen < g_unsentStartPos) {
            g_unsentStartPos = totalLen;
            return;
        }

        int unsentWLen = totalLen - g_unsentStartPos;
        if (unsentWLen <= 0) return;

         vector<wchar_t> wbuf(totalLen + 1, 0);
        GetWindowTextW(hWnd, wbuf.data(), totalLen + 1);

        const wchar_t* pUnsent = wbuf.data() + g_unsentStartPos;
        int bLen = WideCharToMultiByte(CP_ACP, 0, pUnsent, unsentWLen, NULL, 0, NULL, NULL);
        if (bLen < (int)DATA_BYTES_LEN) return;

         string unsentStr(bLen, 0);
        WideCharToMultiByte(CP_ACP, 0, pUnsent, unsentWLen, &unsentStr[0], bLen, NULL, NULL);

         vector< string> readyChunks;
        while (unsentStr.length() >= DATA_BYTES_LEN) {
             string chunk = unsentStr.substr(0, DATA_BYTES_LEN);
            readyChunks.push_back(chunk);

            int chunkWLen = MultiByteToWideChar(CP_ACP, 0, chunk.c_str(), (int)chunk.length(), NULL, 0);
            g_unsentStartPos += chunkWLen;
            unsentStr = unsentStr.substr(DATA_BYTES_LEN);
        }

        if (readyChunks.empty()) return;
        SendBurstFrames(readyChunks);
    }
}

// ============================================================================
// САБКЛАССИНГ ОКНА ВВОДА СООБЩЕНИЙ
// ============================================================================
LRESULT CALLBACK EditSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    switch (uMsg) {
    case WM_KEYDOWN:
        if (wParam == VK_BACK || wParam == VK_DELETE) return 0;
        break;
    case WM_CUT:
    case WM_CLEAR:
    case WM_UNDO:
    case EM_UNDO:
        return 0;

    case WM_PASTE: {
        if (hSerial == INVALID_HANDLE_VALUE) return 0;
        int len = GetWindowTextLengthW(hWnd);
        SendMessageW(hWnd, EM_SETSEL, (WPARAM)len, (LPARAM)len);
        LRESULT res = CallWindowProc(origEditProc, hWnd, uMsg, wParam, lParam);
        CheckAndAutoSend(hWnd);
        return res;
    }

    case WM_CHAR: {
        if (hSerial == INVALID_HANDLE_VALUE) return 0;
        if (wParam == VK_BACK) return 0;

        if (wParam >= 32 || wParam == VK_RETURN) {
            int len = GetWindowTextLengthW(hWnd);
            SendMessageW(hWnd, EM_SETSEL, (WPARAM)len, (LPARAM)len);
        }

        if (wParam == VK_RETURN) {
            CallWindowProc(origEditProc, hWnd, uMsg, wParam, lParam);
            return 0;
        }

        LRESULT res = CallWindowProc(origEditProc, hWnd, uMsg, wParam, lParam);
        CheckAndAutoSend(hWnd);
        return res;
    }
    }
    return CallWindowProc(origEditProc, hWnd, uMsg, wParam, lParam);
}

// ============================================================================
// ГЛАВНОЕ ОКНО ПРИЛОЖЕНИЯ
// ============================================================================
LRESULT CALLBACK WndProcMain(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

        // 1. Окно управления
        hGroupControl = CreateWindowW(L"BUTTON", L"1. Окно управления (Параметры COM-порта и эмуляции)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupControl, WM_SETFONT, (WPARAM)hFont, TRUE);

        hComboPort = CreateWindowW(L"COMBOBOX", NULL,
            WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_COMBO_PORT, NULL, NULL);
        SendMessageW(hComboPort, WM_SETFONT, (WPARAM)hFont, TRUE);

         vector<int> ports = GetAvailableComPorts();
        if (ports.empty()) {
            SendMessageW(hComboPort, CB_ADDSTRING, 0, (LPARAM)L"COM-порты не найдены");
            SendMessageW(hComboPort, CB_SETITEMDATA, 0, 0);
            SendMessageW(hComboPort, CB_SETCURSEL, 0, 0);
            EnableWindow(hComboPort, FALSE);
        }
        else {
            SendMessageW(hComboPort, CB_ADDSTRING, 0, (LPARAM)L"-- Выберите COM-порт --");
            SendMessageW(hComboPort, CB_SETITEMDATA, 0, 0);
            for (int p : ports) {
                 wstring name = L"COM-порт: COM" +  to_wstring(p);
                int idx = (int)SendMessageW(hComboPort, CB_ADDSTRING, 0, (LPARAM)name.c_str());
                SendMessageW(hComboPort, CB_SETITEMDATA, idx, (LPARAM)p);
            }
            SendMessageW(hComboPort, CB_SETCURSEL, 0, 0);
        }

        hComboStopBits = CreateWindowW(L"COMBOBOX", NULL,
            WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_COMBO_STOPBITS, NULL, NULL);
        SendMessageW(hComboStopBits, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hComboStopBits, CB_ADDSTRING, 0, (LPARAM)L"Стоп-биты: 1 стоп-бит");
        SendMessageW(hComboStopBits, CB_ADDSTRING, 0, (LPARAM)L"Стоп-биты: 2 стоп-бита");
        SendMessageW(hComboStopBits, CB_SETCURSEL, 0, 0);

        hCheckError = CreateWindowW(L"BUTTON", L"Разрешить эмуляцию ошибок (вероятность 30%)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_ERROR, NULL, NULL);
        SendMessageW(hCheckError, WM_SETFONT, (WPARAM)hFont, TRUE);
        // Включаем галочку по умолчанию
        SendMessageW(hCheckError, BM_SETCHECK, BST_CHECKED, 0);
        g_bErrorEmulation = true;

        hCheckCsma = CreateWindowW(L"BUTTON", L"Разрешить эмуляцию CSMA/CD",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_CSMA, NULL, NULL);
        SendMessageW(hCheckCsma, WM_SETFONT, (WPARAM)hFont, TRUE);
        // Включаем галочку по умолчанию
        SendMessageW(hCheckCsma, BM_SETCHECK, BST_CHECKED, 0);
        g_bCsmaCdEmulation = true;

        hStaticHint = CreateWindowW(L"STATIC", L"",
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hStaticHint, WM_SETFONT, (WPARAM)hFont, TRUE);

        // 2. Окно состояния
        hGroupStatus = CreateWindowW(L"BUTTON", L"2. Окно состояния (Кадры, коллизии и статистика)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticStatus = CreateWindowW(L"STATIC", L"Статус: Выберите COM-порт в окне управления...",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hWnd, (HMENU)IDC_STATIC_STATUS, NULL, NULL);
        SendMessageW(hStaticStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hRichStatus = CreateWindowExW(WS_EX_CLIENTEDGE, L"RichEdit20W", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOHSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_RICH_STATUS, NULL, NULL);
        SendMessageW(hRichStatus, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hRichStatus, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(252, 252, 252));

        SetTimer(hWnd, IDT_STATUS_TIMER, 200, NULL);

        // 3. Окно ввода сообщений
        hGroupInput = CreateWindowW(L"BUTTON", L"3. Окно ввода сообщений",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupInput, WM_SETFONT, (WPARAM)hFont, TRUE);

        hEditInput = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN,
            0, 0, 0, 0, hWnd, (HMENU)IDC_EDIT_INPUT, NULL, NULL);
        SendMessageW(hEditInput, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hEditInput, EM_SETLIMITTEXT, 0, 0);
        origEditProc = (WNDPROC)SetWindowLongPtrW(hEditInput, GWLP_WNDPROC, (LONG_PTR)EditSubclassProc);

        // 4. Окно вывода сообщений
        hGroupOutput = CreateWindowW(L"BUTTON", L"4. Окно вывода сообщений (Принятые данные)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupOutput, WM_SETFONT, (WPARAM)hFont, TRUE);

        hEditOutput = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_EDIT_OUTPUT, NULL, NULL);
        SendMessageW(hEditOutput, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hEditOutput, EM_SETLIMITTEXT, 0, 0);

        SetFocus(hEditInput);
        break;
    }

    case WM_SIZE: {
        int totalW = LOWORD(lParam);
        int totalH = HIWORD(lParam);
        int margin = 12;
        int gap = 12;
        int topH = 185;
        int botH = totalH - topH - (margin * 2) - gap;
        int colW = (totalW - (margin * 2) - gap) / 2;

        if (colW > 180 && botH > 60) {
            // 1. Окно управления
            MoveWindow(hGroupControl, margin, margin, colW, topH, TRUE);
            int comboW = (colW - 36) / 2;
            MoveWindow(hComboPort, margin + 12, margin + 28, comboW, 250, TRUE);
            MoveWindow(hComboStopBits, margin + 24 + comboW, margin + 28, comboW, 250, TRUE);
            MoveWindow(hCheckError, margin + 12, margin + 68, colW - 24, 22, TRUE);
            MoveWindow(hCheckCsma, margin + 12, margin + 98, colW - 24, 22, TRUE);
            MoveWindow(hStaticHint, margin + 12, margin + 132, colW - 24, 20, TRUE);

            // 2. Окно состояния
            MoveWindow(hGroupStatus, margin + colW + gap, margin, colW, topH, TRUE);
            MoveWindow(hStaticStatus, margin + colW + gap + 12, margin + 22, colW - 24, 20, TRUE);
            MoveWindow(hRichStatus, margin + colW + gap + 10, margin + 46, colW - 20, topH - 56, TRUE);

            // 3. Окно ввода
            MoveWindow(hGroupInput, margin, margin + topH + gap, colW, botH, TRUE);
            MoveWindow(hEditInput, margin + 10, margin + topH + gap + 25, colW - 20, botH - 35, TRUE);

            // 4. Окно вывода
            MoveWindow(hGroupOutput, margin + colW + gap, margin + topH + gap, colW, botH, TRUE);
            MoveWindow(hEditOutput, margin + colW + gap + 10, margin + topH + gap + 25, colW - 20, botH - 35, TRUE);
        }
        break;
    }

    case WM_COMMAND: {
        int wmId = LOWORD(wParam);
        int wmEvent = HIWORD(wParam);

        if (wmId == IDC_COMBO_PORT && wmEvent == CBN_SELCHANGE) {
            int curSel = (int)SendMessageW(hComboPort, CB_GETCURSEL, 0, 0);
            if (curSel != CB_ERR && !g_portLocked) {
                int portNumber = (int)SendMessageW(hComboPort, CB_GETITEMDATA, curSel, 0);
                if (portNumber > 0) {
                    BYTE stopBits = GetSelectedStopBits();
                    if (OpenAndConfigureSerial(portNumber, stopBits)) {
                        SetWindowTextW(hRichStatus, L"");
                        PrintStatusHeaderOnce();
                    }
                    SetFocus(hEditInput);
                }
            }
        }
        else if (wmId == IDC_COMBO_STOPBITS && wmEvent == CBN_SELCHANGE) {
            BYTE stopBits = GetSelectedStopBits();
            if (hSerial != INVALID_HANDLE_VALUE) {
                DCB dcb = { 0 };
                dcb.DCBlength = sizeof(DCB);
                if (GetCommState(hSerial, &dcb)) {
                    dcb.StopBits = stopBits;
                    SetCommState(hSerial, &dcb);
                }
            }
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_ERROR && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckError, BM_GETCHECK, 0, 0);
            g_bErrorEmulation = (checked == BST_CHECKED);
            AppendDebugLog(g_bErrorEmulation.load()
                ? L"[CFG] Эмуляция одиночных ошибок (30%) ВКЛЮЧЕНА."
                : L"[CFG] Эмуляция одиночных ошибок (30%) ВЫКЛЮЧЕНА.");
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_CSMA && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckCsma, BM_GETCHECK, 0, 0);
            g_bCsmaCdEmulation = (checked == BST_CHECKED);
            AppendDebugLog(g_bCsmaCdEmulation.load()
                ? L"[CFG] Эмуляция CSMA/CD (30% занят, 20% коллизия, Burst Mode) ВКЛЮЧЕНА."
                : L"[CFG] Эмуляция CSMA/CD ВЫКЛЮЧЕНА.");
            SetFocus(hEditInput);
        }
        break;
    }

    case WM_TIMER: {
        if (wParam == IDT_STATUS_TIMER) {
             wstring statusText;
            if (hSerial != INVALID_HANDLE_VALUE) {
                statusText = L"Передано: " +  to_wstring(g_txCount.load());
            }
            else {
                statusText = L"Выберите COM-порт в окне управления.";
            }
            SetWindowTextW(hStaticStatus, statusText.c_str());
        }
        break;
    }

    case WM_SETFOCUS:
        SetFocus(hEditInput);
        break;

    case WM_DESTROY:
        KillTimer(hWnd, IDT_STATUS_TIMER);
        CloseSerial();
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return 0;
}

// ============================================================================
// ТОЧКА ВХОДА WinMain
// ============================================================================
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    LoadLibraryW(L"riched20.dll");

    INITCOMMONCONTROLSEX icex;
    icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
    icex.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icex);

    const wchar_t CLASS_NAME[] = L"OSKS_Lab4_Var3_CSMACD";

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProcMain;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);

    RegisterClassW(&wc);

    hWndMain = CreateWindowExW(
        0, CLASS_NAME,
        L"ОсКС — Лабораторная работа №4 (CSMA/CD, Пакетный режим и CRC, Вариант 3)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1020, 700,
        NULL, NULL, hInstance, NULL
    );

    if (!hWndMain) return 0;

    // Создаём отладочное окно (изначально скрыто, вызывается по Ctrl+D или F12)
    CreateDebugWindow(hInstance);

    ShowWindow(hWndMain, nCmdShow);
    UpdateWindow(hWndMain);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        // Перехват горячей клавиши Ctrl+D или F12 независимо от фокуса элемента
        if (msg.message == WM_KEYDOWN) {
            bool ctrlPressed = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if ((ctrlPressed && msg.wParam == 'D') || msg.wParam == VK_F12) {
                ToggleDebugWindow();
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
