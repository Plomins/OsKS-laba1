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
#include <cstdint>
#include <utility>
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
// Идентификаторы элементов управления TCP (ЛР №6)
#define IDC_CHECK_TCP        109
#define IDC_CHECK_SPD        110
#define IDC_BTN_CONNECT      111
#define IDC_BTN_DISCONNECT   112
#define IDC_RICH_TCP         113
#define IDC_STATIC_TCP_HINT  114

// Идентификаторы элементов отладочного окна
#define IDC_DEBUG_EDIT       301
#define IDC_DEBUG_BTN_CLEAR  302
#define IDC_DEBUG_STATIC     303

#define IDT_STATUS_TIMER     201
#define IDT_TCP_TIMER        202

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

// ============================================================================
// ПАРАМЕТРЫ УПРОЩЁННОГО TCP И ЭМУЛЯЦИИ НЕДЕТЕРМИНИРОВАННОСТИ СПД
// (ЛР №6, ВАРИАНТ 3)
// 1. Вероятность потери одного случайного сегмента: 30%.
// 2. Вероятность перепутывания двух случайных сегментов: 20%.
// 3. Дополнение (Вариант 3): Slow Start — cwnd начинается с 1 MSS и
//    удваивается на каждом новом подтверждении до ssthresh, затем растёт
//    на 1 MSS (упрощённый переход к congestion avoidance).
// 4. Данные передаются по одному сегменту («маятником»); перепутывание
//    моделируется перестановкой текущего и следующего сегментов в канале.
// 5. Поля SN и AN занимают по одному зарезервированному байту, флаги
//    FIN/SYN/ACK размещены побитно в одном зарезервированном байте.
// ============================================================================
constexpr int    TCP_LOSS_PROBABILITY = 30;   // Потеря сегмента: 30%
constexpr int    TCP_SWAP_PROBABILITY = 20;   // Перепутывание сегментов: 20%
constexpr DWORD  TCP_RTO_MS = 1000;           // Таймер повторной передачи (мс)
constexpr int    TCP_INITIAL_CWND = 1;        // Начальное окно Slow Start (1 MSS)
constexpr int    TCP_SSTHRESH = 8;            // Порог Slow Start (8 MSS)
constexpr int    TCP_MAX_CWND = 16;           // Верхняя граница cwnd (16 MSS)
constexpr uint8_t TCP_ADVERTISED_WINDOW = 1;  // Рекламируемое окно приёма (1 MSS)
constexpr int    TCP_MAX_CTRL_RETRIES = 12;   // Предел повторов управляющих сегментов
constexpr DWORD  TCP_TIME_WAIT_MS = 1000;     // Длительность TIME_WAIT (мс)

// Смещения полей TCP в массиве reserved[] структуры DataFrame.
// reserved[0] = SN, reserved[1] = AN, reserved[2] = флаги, reserved[3] = окно.
constexpr size_t RES_SN_OFFSET = 0;
constexpr size_t RES_AN_OFFSET = 1;
constexpr size_t RES_FLAGS_OFFSET = 2;
constexpr size_t RES_WND_OFFSET = 3;

// Флаги TCP (размещены побитно в одном байте, как в заголовке TCP).
constexpr uint8_t TCP_FLAG_FIN = 0x01;
constexpr uint8_t TCP_FLAG_SYN = 0x02;
constexpr uint8_t TCP_FLAG_ACK = 0x10;

// Структура кадра фиксированной длины 300 байт
#pragma pack(push, 1)
struct DataFrame {
    char    flag[FLAG_BYTES_LEN];          // Флаг начала кадра ("450501-3")
    uint8_t timestamp;                          // Время формирования кадра  узла (1 байт)
    uint8_t packetType;                    // Тип пакета (1 байт)
    uint8_t data[DATA_BYTES_LEN];          // Поле данных + Padding (279 байт)
    uint8_t fcs[FCS_BYTES_LEN];            // Поле FCS (2 байта, 12 бит CRC)
    uint8_t reserved[RESERVED_BYTES_LEN];  // Зарезервированные байты (9 байт):
                                            // [0] SN, [1] AN, [2] флаги TCP, [3] окно приёма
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
// СТРУКТУРЫ И СОСТОЯНИЕ УПРОЩЁННОГО TCP (ЛР №6)
// ============================================================================
enum class TcpState {
    CLOSED,
    LISTEN,
    SYN_SENT,
    SYN_RCVD,
    ESTABLISHED,
    FIN_WAIT_1,
    FIN_WAIT_2,
    CLOSING,
    TIME_WAIT,
    CLOSE_WAIT,
    LAST_ACK
};

enum class SpdAction {
    Send,
    Lose,
    Swap
};

// Разобранный TCP-сегмент, полученный от подпрограммы разбора кадров.
struct TcpRxFrame {
    uint8_t sn = 0;
    uint8_t an = 0;
    uint8_t flags = 0;
    uint8_t wnd = 0;
    std::vector<uint8_t> data;
};

// Отправленный, но ещё не подтверждённый сегмент.
struct TcpOutstanding {
    uint64_t offset = 0;   // Абсолютное смещение первого байта в буфере передачи
    uint16_t len = 0;      // Длина полезных данных
    uint8_t  seqEnd = 0;   // Номер следующего ожидаемого байта (SN + len)
    bool     sent = false; // Был ли сегмент физически передан
    DWORD    lastTick = 0; // Время последней передачи/попытки
    int      retries = 0;  // Число повторных передач
};

// Управляющий сегмент (SYN, SYN+ACK, FIN), ожидающий подтверждения.
struct TcpControlPending {
    bool    active = false;
    uint8_t flags = 0;
    uint8_t sn = 0;
    uint8_t an = 0;
    DWORD   lastTick = 0;
    int     attempts = 0;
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
HWND hCheckTcp = NULL;
HWND hCheckSpd = NULL;
HWND hBtnConnect = NULL;
HWND hBtnDisconnect = NULL;
HWND hStaticTcpHint = NULL;
HWND hRichTcp = NULL;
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

// --- Состояние TCP (ЛР №6) ------------------------------------------------
 atomic<bool> g_bTcpEnabled(true);                  // Алгоритм TCP разрешён
 atomic<bool> g_bSpdEmulation(true);                // Эмуляция недетерминированности СПД
 atomic<unsigned long long> g_tcpLossCount(0);      // Потеряно сегментов (эмуляция СПД)
 atomic<unsigned long long> g_tcpSwapCount(0);      // Перепутано сегментов (эмуляция СПД)
 atomic<unsigned long long> g_tcpRetransmitCount(0);// Повторных передач TCP

// Буфер передачи для нужд TCP: содержит байты, начиная с snd_una.
// Буферизация выполняется до формирования кадров.
 vector<uint8_t> g_tcpTxBuffer;

// Буфер приёма для нужд TCP: сегменты, пришедшие не по порядку.
// Буферизация выполняется после разбора кадров.
 vector< pair<uint8_t,  vector<uint8_t>>> g_tcpRxBuffer;

// Очередь разобранных кадров между потоком приёма и TCP-процессом.
 mutex g_tcpRxMutex;
 vector<TcpRxFrame> g_tcpRxQueue;

// Номера и состояние соединения.
TcpState g_tcpState = TcpState::LISTEN;
uint8_t  g_tcpIss = 0;          // Начальный номер отправителя (случайный)
uint8_t  g_tcpIrs = 0;          // Начальный номер получателя
uint8_t  g_tcpRcvNxt = 0;       // Следующий ожидаемый номер приёма
uint64_t g_tcpSndUnaOff = 0;    // Абсолютное смещение неподтверждённых данных
uint64_t g_tcpSndNxtOff = 0;    // Абсолютное смещение следующих данных

// Slow Start.
int g_tcpCwnd = TCP_INITIAL_CWND;
int g_tcpSsthresh = TCP_SSTHRESH;

// Неподтверждённые сегменты и отложенный (перепутанный) сегмент.
 vector<TcpOutstanding> g_tcpOutstanding;
bool g_tcpHeldValid = false;
PreparedFrame g_tcpHeldFrame;
uint8_t  g_tcpHeldSn = 0;
uint8_t  g_tcpHeldAn = 0;
uint8_t  g_tcpHeldFlags = 0;
uint8_t  g_tcpHeldWnd = 0;
uint16_t g_tcpHeldLen = 0;
uint64_t g_tcpHeldOff = 0;

// Ожидание подтверждения управляющего сегмента и закрытие соединения.
TcpControlPending g_tcpCtrl;
bool     g_tcpCloseRequested = false;
bool     g_tcpFinSent = false;
uint8_t  g_tcpFinSeq = 0;
DWORD    g_tcpTimeWaitTick = 0;
DWORD    g_tcpLastInputTick = 0; // Время последнего ввода (для накопления сегмента)
bool     g_tcpFlushNow = false;  // Принудительно отправить накопленное (Enter)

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

// Прототипы TCP-подпрограмм (ЛР №6).
const wchar_t* TcpStateName(TcpState state);
void TcpProcess();
void TcpStartConnect();
void TcpRequestClose();
void TcpResetProtocol(bool toListen);
void UpdateTcpControlState();
void AppendTcpSegmentInfo(uint8_t sn, uint8_t an, uint8_t flags, uint8_t wnd, uint16_t len);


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
            << L" | Исправлено RX: " << g_correctedCount.load()
            << L" | TCP: " << TcpStateName(g_tcpState)
            << L" cwnd=" << g_tcpCwnd
            << L" | Потерь TCP: " << g_tcpLossCount.load()
            << L" | Перестановок TCP: " << g_tcpSwapCount.load();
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
    const wchar_t DEBUG_CLASS[] = L"OSKS_Lab6_DebugWindow";
    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProcDebug;
    wc.hInstance = hInstance;
    wc.lpszClassName = DEBUG_CLASS;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassW(&wc);

    hWndDebug = CreateWindowExW(
        WS_EX_TOOLWINDOW, DEBUG_CLASS,
        L"Отладочное окно — Журнал TCP, Slow Start и эмуляции СПД (Ctrl+D / F12)",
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
// УПРОЩЁННЫЙ TCP: БУФЕРЫ, TCP-ПРОЦЕСС И ЭМУЛЯЦИЯ НЕДЕТЕРМИНИРОВАННОСТИ СПД
// (ЛР №6, ВАРИАНТ 3)
// ============================================================================

uint8_t TcpRandomByte() {
    static  mt19937 rng((unsigned int) time(NULL) ^ (unsigned int)GetTickCount());
     uniform_int_distribution<int> dist(0, 255);
    return (uint8_t)dist(rng);
}

int TcpRandomPercent() {
    static  mt19937 rng((unsigned int) time(NULL) ^ (unsigned int)GetTickCount());
     uniform_int_distribution<int> dist(0, 99);
    return dist(rng);
}

// Номер последовательности TCP для абсолютного смещения байта сообщения.
// SYN занимает один номер, поэтому данные начинаются с ISS + 1.
uint8_t TcpSeqForOffset(uint64_t offset) {
    return (uint8_t)((uint64_t)g_tcpIss + 1u + offset);
}

// Текущий номер следующей отправки. После FIN следующим номером является
// finSeq + 1 (FIN занимает один номер последовательности).
uint8_t TcpCurrentSendSeq() {
    if (g_tcpFinSent) return (uint8_t)(g_tcpFinSeq + 1);
    return TcpSeqForOffset(g_tcpSndNxtOff);
}

const wchar_t* TcpStateName(TcpState state) {
    switch (state) {
    case TcpState::CLOSED:      return L"ЗАКРЫТО";
    case TcpState::LISTEN:      return L"ОЖИДАНИЕ";
    case TcpState::SYN_SENT:    return L"SYN ОТПРАВЛЕН";
    case TcpState::SYN_RCVD:    return L"SYN ПОЛУЧЕН";
    case TcpState::ESTABLISHED: return L"УСТАНОВЛЕНО";
    case TcpState::FIN_WAIT_1:  return L"FIN_WAIT_1";
    case TcpState::FIN_WAIT_2:  return L"FIN_WAIT_2";
    case TcpState::CLOSING:     return L"CLOSING";
    case TcpState::TIME_WAIT:   return L"TIME_WAIT";
    case TcpState::CLOSE_WAIT:  return L"CLOSE_WAIT";
    case TcpState::LAST_ACK:    return L"LAST_ACK";
    }
    return L"НЕИЗВЕСТНО";
}

// Сброс протокольного состояния. Буфер передачи не очищается: данные,
// введённые до установления соединения, должны быть отправлены после него.
void TcpResetProtocol(bool toListen) {
    g_tcpState = toListen ? TcpState::LISTEN : TcpState::CLOSED;
    g_tcpIss = TcpRandomByte();
    g_tcpIrs = 0;
    g_tcpRcvNxt = 0;
    g_tcpSndUnaOff = 0;
    g_tcpSndNxtOff = 0;
    g_tcpCwnd = TCP_INITIAL_CWND;
    g_tcpSsthresh = TCP_SSTHRESH;
    g_tcpOutstanding.clear();
    g_tcpRxBuffer.clear();
    g_tcpHeldValid = false;
    g_tcpCtrl = TcpControlPending();
    g_tcpCloseRequested = false;
    g_tcpFinSent = false;
    g_tcpFinSeq = 0;
    g_tcpTimeWaitTick = 0;
    g_tcpFlushNow = false;
    {
         lock_guard< mutex> lock(g_tcpRxMutex);
        g_tcpRxQueue.clear();
    }
    if (hRichTcp != NULL) SetWindowTextW(hRichTcp, L"");
}

// Формирование кадра TCP. Поля SN, AN и флаги размещаются в зарезервированных
// байтах, поэтому общая структура и длина кадра (300 байт) не меняются.
PreparedFrame BuildTcpFrame(uint8_t sn, uint8_t an, uint8_t flags, uint8_t wnd,
    const uint8_t* data, size_t len, uint16_t& outLen) {
    PreparedFrame pf;

    outLen = (uint16_t) min(len, DATA_BYTES_LEN);
    pf.chunkLen = outLen;

     vector<uint8_t> dataField(DATA_BYTES_LEN, 0x00);
    for (size_t i = 0; i < outLen; ++i) {
        dataField[i] = data[i];
    }

    CalculateCyclicFCS(dataField, pf.fcs0, pf.fcs1);

    pf.rawBody.reserve(BODY_BYTES_LEN);
    pf.rawBody.push_back(0x00); // timestamp
    pf.rawBody.push_back(0x01); // PacketType (данные/управление TCP)
    pf.rawBody.insert(pf.rawBody.end(), dataField.begin(), dataField.end());
    pf.rawBody.push_back(pf.fcs0);
    pf.rawBody.push_back(pf.fcs1);

    // Зарезервированные байты: SN, AN, флаги, окно, затем нули.
    pf.rawBody.push_back(sn);
    pf.rawBody.push_back(an);
    pf.rawBody.push_back(flags);
    pf.rawBody.push_back(wnd);
    for (size_t i = 4; i < RESERVED_BYTES_LEN; ++i) {
        pf.rawBody.push_back(0x00);
    }

    pf.rawMask.assign(pf.rawBody.size(), false);

    BitStuff(pf.rawBody, pf.stuffedBody, pf.stuffedMask);
    pf.stuffedBody.resize(BODY_BYTES_LEN, 0x00);
    pf.stuffedMask.resize(BODY_BYTES_LEN, false);

    // В TCP-режиме эмуляция одиночных ошибок запрещена, поэтому
    // передаваемое тело совпадает со стаффингованным.
    pf.transmittedBody = pf.stuffedBody;
    pf.errorMask.assign(pf.transmittedBody.size(), false);
    return pf;
}

// Вывод информации о переданном TCP-сегменте в отдельное окно состояния.
// Формат: field=value, значения — в hex с суффиксом 'h'.
void AppendTcpSegmentInfo(uint8_t sn, uint8_t an, uint8_t flags, uint8_t wnd, uint16_t len) {
    if (hRichTcp == NULL) return;

     wstringstream ss;
    ss << L"SN=" <<  uppercase <<  hex <<  setw(2) <<  setfill(L'0') << (int)sn << L"h,"
        << L"AN=" <<  setw(2) << (int)an << L"h,"
        << L"FLAGS=" <<  setw(2) << (int)flags << L"h,"
        << L"LEN=" <<  setw(4) << (int)len << L"h,"
        << L"WND=" <<  setw(2) << (int)wnd << L"h ";

    int textLen = GetWindowTextLengthW(hRichTcp);
    if (textLen > 200000) {
        SetWindowTextW(hRichTcp, L"");
        textLen = 0;
    }
    SendMessageW(hRichTcp, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hRichTcp, EM_REPLACESEL, FALSE, (LPARAM)ss.str().c_str());
    SendMessageW(hRichTcp, EM_SCROLLCARET, 0, 0);
}

// Физическая передача подготовленного TCP-кадра в COM-порт.
bool SendTcpPreparedFrame(const PreparedFrame& pf, uint8_t sn, uint8_t an,
    uint8_t flags, uint8_t wnd, uint16_t len) {
    if (hSerial == INVALID_HANDLE_VALUE) return false;

     vector<uint8_t> fullPacket;
    fullPacket.reserve(FRAME_TOTAL_LEN);
    fullPacket.insert(fullPacket.end(), "450501-3", "450501-3" + FLAG_BYTES_LEN);
    fullPacket.insert(fullPacket.end(), pf.transmittedBody.begin(), pf.transmittedBody.end());

    DWORD written = 0;
    BOOL ok = WriteFile(hSerial, fullPacket.data(), (DWORD)fullPacket.size(), &written, NULL);
    if (!ok || written != (DWORD)fullPacket.size()) {
        AppendDebugLog(L"[TCP TX] Ошибка записи кадра в COM-порт.");
        return false;
    }

    g_txCount += FRAME_TOTAL_LEN;
    g_frameCount++;

    AppendTcpSegmentInfo(sn, an, flags, wnd, len);

    // Структура последнего переданного кадра — отдельно от информации о TCP.
    SetWindowTextW(hRichStatus, L"");
    PrintStatusHeaderOnce();
    AppendStatusFormatted(L"До стаффинга:    ", pf.rawBody, len, pf.rawMask);
    AppendStatusFormatted(L"После стаффинга: ", pf.stuffedBody, len, pf.stuffedMask);
    return true;
}

// Подпрограмма эмуляции недетерминированности СПД. Вызывается непосредственно
// перед передачей (в последнюю очередь). Возвращает решение канального уровня.
SpdAction EmulateSpdNondeterminism(bool allowSwap = true) {
    if (!g_bSpdEmulation.load()) return SpdAction::Send;

    int r = TcpRandomPercent();
    if (r < TCP_LOSS_PROBABILITY) {
        return SpdAction::Lose;
    }
    if (allowSwap && r < TCP_LOSS_PROBABILITY + TCP_SWAP_PROBABILITY) {
        return SpdAction::Swap;
    }
    return SpdAction::Send;
}

// Отправка управляющего сегмента (SYN, SYN+ACK, ACK, FIN).
// track == true означает, что сегмент нужно повторять по таймеру RTO.
void TcpSendControl(uint8_t flags, uint8_t sn, uint8_t an, bool track) {
    uint8_t wnd = TCP_ADVERTISED_WINDOW;
    uint16_t len = 0;
    PreparedFrame pf = BuildTcpFrame(sn, an, flags, wnd, NULL, 0, len);

    SpdAction action = EmulateSpdNondeterminism(false);
    bool sent = false;

    if (action == SpdAction::Lose) {
        g_tcpLossCount++;
         wstringstream ls;
        ls << L"[TCP SPD] Потерян управляющий сегмент (SN=" <<  uppercase <<  hex
            <<  setw(2) <<  setfill(L'0') << (int)sn << L"h, FLAGS="
            <<  setw(2) << (int)flags << L"h).";
        AppendDebugLog(ls.str());
    }
    else {
        // Для управляющего сегмента перепутывание не с чем выполнять,
        // поэтому действие Swap вырождается в обычную передачу.
        sent = SendTcpPreparedFrame(pf, sn, an, flags, wnd, len);
    }

    if (track) {
        g_tcpCtrl.active = true;
        g_tcpCtrl.flags = flags;
        g_tcpCtrl.sn = sn;
        g_tcpCtrl.an = an;
        g_tcpCtrl.lastTick = GetTickCount();
        g_tcpCtrl.attempts = 1;
        if (!sent) {
            AppendDebugLog(L"[TCP] Управляющий сегмент будет повторён по таймеру RTO.");
        }
    }
}

void TcpSendFinWithSeq(uint8_t seq) {
    g_tcpFinSeq = seq;
    g_tcpFinSent = true;
    TcpSendControl(TCP_FLAG_FIN | TCP_FLAG_ACK, seq, g_tcpRcvNxt, true);
}

void TcpSendFin() {
    TcpSendFinWithSeq(TcpSeqForOffset(g_tcpSndNxtOff));
}

// Выбор длины очередного сегмента: длина привязана к полю данных кадра.
size_t TcpChooseSegmentLen(size_t remaining) {
    return  min(remaining, DATA_BYTES_LEN);
}

void TcpAddOutstanding(uint64_t offset, uint16_t len, uint8_t seqEnd, bool sent) {
    TcpOutstanding item;
    item.offset = offset;
    item.len = len;
    item.seqEnd = seqEnd;
    item.sent = sent;
    item.lastTick = GetTickCount();
    g_tcpOutstanding.push_back(item);

     sort(g_tcpOutstanding.begin(), g_tcpOutstanding.end(),
        [](const TcpOutstanding& a, const TcpOutstanding& b) {
            return a.offset < b.offset;
        });
}

// Обработка кумулятивного подтверждения. Возвращает true, если подтверждён
// хотя бы один новый сегмент.
bool TcpAckData(uint8_t an) {
    if (g_tcpOutstanding.empty()) return false;

    int best = -1;
    uint64_t bestOffset = (uint64_t)-1;

    for (size_t i = 0; i < g_tcpOutstanding.size(); ++i) {
        if (g_tcpOutstanding[i].seqEnd == an &&
            g_tcpOutstanding[i].offset < bestOffset) {
            best = (int)i;
            bestOffset = g_tcpOutstanding[i].offset;
        }
    }

    // Кумулятивное подтверждение: подтверждаются все сегменты с меньшими
    // смещениями, даже если ACK пришёл на более поздний сегмент.
    if (best < 0) return false;

    uint64_t ackEnd = g_tcpOutstanding[best].offset + g_tcpOutstanding[best].len;
    if (ackEnd > g_tcpSndUnaOff + g_tcpTxBuffer.size()) return false;

     vector<TcpOutstanding> keep;
    for (const auto& item : g_tcpOutstanding) {
        if (item.offset > bestOffset) keep.push_back(item);
    }
    g_tcpOutstanding.swap(keep);

    if (ackEnd > g_tcpSndUnaOff) {
        size_t count = (size_t)(ackEnd - g_tcpSndUnaOff);
        if (count > g_tcpTxBuffer.size()) count = g_tcpTxBuffer.size();
        g_tcpTxBuffer.erase(g_tcpTxBuffer.begin(), g_tcpTxBuffer.begin() + count);
        g_tcpSndUnaOff = ackEnd;
    }

    // Slow Start: удвоение cwnd до ssthresh, затем линейный рост.
    int oldCwnd = g_tcpCwnd;
    if (g_tcpCwnd < g_tcpSsthresh) {
        g_tcpCwnd =  min(g_tcpCwnd * 2, g_tcpSsthresh);
    }
    else {
        g_tcpCwnd =  min(g_tcpCwnd + 1, TCP_MAX_CWND);
    }

     wstringstream ss;
    ss << L"[TCP Slow Start] ACK AN=" <<  uppercase <<  hex <<  setw(2) <<  setfill(L'0')
        << (int)an << L"h: cwnd " <<  dec << oldCwnd << L" -> " << g_tcpCwnd
        << L" MSS (ssthresh=" << g_tcpSsthresh << L").";
    AppendDebugLog(ss.str());
    return true;
}

void TcpHandleSyn(const TcpRxFrame& f) {
    if (g_tcpState == TcpState::LISTEN || g_tcpState == TcpState::CLOSED) {
        g_tcpIrs = f.sn;
        g_tcpRcvNxt = (uint8_t)(f.sn + 1);
        g_tcpIss = TcpRandomByte();
        g_tcpSndUnaOff = 0;
        g_tcpSndNxtOff = 0;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpSsthresh = TCP_SSTHRESH;
        g_tcpOutstanding.clear();
        g_tcpRxBuffer.clear();
        g_tcpHeldValid = false;
        g_tcpCtrl = TcpControlPending();
        g_tcpCloseRequested = false;
        g_tcpFinSent = false;
        g_tcpFlushNow = false;
        g_tcpState = TcpState::SYN_RCVD;
        if (hRichTcp != NULL) SetWindowTextW(hRichTcp, L"");
        AppendDebugLog(L"[TCP] Получен SYN. Отправляется SYN+ACK.");
        TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
    }
    else if (g_tcpState == TcpState::SYN_SENT) {
        g_tcpIrs = f.sn;
        g_tcpRcvNxt = (uint8_t)(f.sn + 1);
        if ((f.flags & TCP_FLAG_ACK) != 0) {
            // Обычный SYN+ACK: состояние изменит обработчик ACK.
            return;
        }
        // Одновременное открытие: оба узла отправили SYN.
        g_tcpState = TcpState::SYN_RCVD;
        AppendDebugLog(L"[TCP] Одновременное открытие: получен SYN без ACK.");
        TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
    }
    else if (g_tcpState == TcpState::SYN_RCVD) {
        if ((f.flags & TCP_FLAG_ACK) == 0) {
            // Повторный SYN: повторяем SYN+ACK.
            TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
        }
    }
    else if (g_tcpState == TcpState::ESTABLISHED ||
             g_tcpState == TcpState::FIN_WAIT_1 ||
             g_tcpState == TcpState::FIN_WAIT_2 ||
             g_tcpState == TcpState::CLOSE_WAIT ||
             g_tcpState == TcpState::LAST_ACK ||
             g_tcpState == TcpState::TIME_WAIT) {
        // Повторный SYN после установления соединения: подтверждаем.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
}

void TcpHandleAck(uint8_t an) {
    uint8_t synAck = (uint8_t)(g_tcpIss + 1);

    if (g_tcpState == TcpState::SYN_SENT) {
        if (an == synAck) {
            g_tcpSndUnaOff = 0;
            g_tcpState = TcpState::ESTABLISHED;
            g_tcpCtrl = TcpControlPending();
            AppendDebugLog(L"[TCP] Соединение установлено (инициатор). Отправляется ACK.");
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        }
        return;
    }

    if (g_tcpState == TcpState::SYN_RCVD) {
        if (an == synAck) {
            g_tcpSndUnaOff = 0;
            g_tcpState = TcpState::ESTABLISHED;
            g_tcpCtrl = TcpControlPending();
            AppendDebugLog(L"[TCP] Соединение установлено (ответчик).");
        }
        return;
    }

    if (g_tcpState == TcpState::FIN_WAIT_1 && g_tcpFinSent &&
        an == (uint8_t)(g_tcpFinSeq + 1)) {
        g_tcpState = TcpState::FIN_WAIT_2;
        g_tcpCtrl = TcpControlPending();
        AppendDebugLog(L"[TCP] FIN подтверждён, состояние FIN_WAIT_2.");
        return;
    }

    if (g_tcpState == TcpState::LAST_ACK && g_tcpFinSent &&
        an == (uint8_t)(g_tcpFinSeq + 1)) {
        g_tcpState = TcpState::CLOSED;
        g_tcpCtrl = TcpControlPending();
        g_tcpFinSent = false;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpSsthresh = TCP_SSTHRESH;
        AppendDebugLog(L"[TCP] Соединение закрыто (LAST_ACK -> CLOSED).");
        return;
    }

    if (g_tcpState == TcpState::CLOSING && g_tcpFinSent &&
        an == (uint8_t)(g_tcpFinSeq + 1)) {
        g_tcpState = TcpState::TIME_WAIT;
        g_tcpTimeWaitTick = GetTickCount();
        g_tcpCtrl = TcpControlPending();
        return;
    }

    if (g_tcpState == TcpState::ESTABLISHED ||
        g_tcpState == TcpState::FIN_WAIT_1 ||
        g_tcpState == TcpState::FIN_WAIT_2) {
        TcpAckData(an);
    }
}

void TcpDeliverData(const  vector<uint8_t>& data, size_t len) {
    if (len == 0) return;
     string text((const char*)data.data(), len);
    AppendTextToOutput(text);
}

void TcpHandleData(const TcpRxFrame& f) {
    if (g_tcpState != TcpState::ESTABLISHED &&
        g_tcpState != TcpState::FIN_WAIT_1 &&
        g_tcpState != TcpState::FIN_WAIT_2 &&
        g_tcpState != TcpState::CLOSE_WAIT) {
        return;
    }

    // Поле данных дополнено нулями, поэтому фактическая длина — до первого 0x00.
    size_t len = 0;
    while (len < f.data.size() && f.data[len] != 0x00) len++;
    if (len == 0) return;

    int distance = (int)(int8_t)(uint8_t)(f.sn - g_tcpRcvNxt);

    if (distance == 0) {
        TcpDeliverData(f.data, len);
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + len);

        // После приёма очередного сегмента выдаём накопленные «будущие» сегменты.
        bool progress = true;
        while (progress) {
            progress = false;
            for (auto it = g_tcpRxBuffer.begin(); it != g_tcpRxBuffer.end(); ++it) {
                if (it->first == g_tcpRcvNxt) {
                    TcpDeliverData(it->second, it->second.size());
                    g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + it->second.size());
                    g_tcpRxBuffer.erase(it);
                    progress = true;
                    break;
                }
            }
        }

        // Кумулятивное подтверждение.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
    else if (distance > 0 && distance < 128) {
        // Сегмент пришёл раньше предыдущего: кладём в буфер приёма.
        bool exists = false;
        for (const auto& item : g_tcpRxBuffer) {
            if (item.first == f.sn) { exists = true; break; }
        }
        if (!exists && g_tcpRxBuffer.size() < 16) {
             vector<uint8_t> part(f.data.begin(), f.data.begin() + len);
            g_tcpRxBuffer.push_back( make_pair(f.sn, part));
            AppendDebugLog(L"[TCP RX] Сегмент пришёл не по порядку и помещён в буфер приёма.");
        }
        // Дубликат подтверждения: сообщаем текущий ожидаемый номер.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
    else {
        // Старый (уже принятый) сегмент: повторяем ACK.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
}

void TcpHandleFin(const TcpRxFrame& f) {
    if (g_tcpState == TcpState::ESTABLISHED) {
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + 1);

        // Подтверждаем FIN и переходим к встречному закрытию.
        TcpSendControl(TCP_FLAG_ACK, f.an, g_tcpRcvNxt, false);

        // Данные, которые не успели уйти, больше не нужны: соединение
        // закрывается встречным FIN. Номер FIN берём из ACK принятого FIN.
        g_tcpOutstanding.clear();
        g_tcpTxBuffer.clear();
        g_tcpHeldValid = false;
        TcpSendFinWithSeq(f.an);

        g_tcpState = TcpState::LAST_ACK;
        AppendDebugLog(L"[TCP] Получен FIN, отправлен встречный FIN (LAST_ACK).");
    }
    else if (g_tcpState == TcpState::FIN_WAIT_1 ||
             g_tcpState == TcpState::FIN_WAIT_2) {
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + 1);
        uint8_t ackSn = g_tcpFinSent ? (uint8_t)(g_tcpFinSeq + 1)
                                     : TcpSeqForOffset(g_tcpSndNxtOff);
        TcpSendControl(TCP_FLAG_ACK, ackSn, g_tcpRcvNxt, false);

        if (g_tcpState == TcpState::FIN_WAIT_1) {
            g_tcpState = TcpState::CLOSING;
        }
        else {
            g_tcpState = TcpState::TIME_WAIT;
            g_tcpTimeWaitTick = GetTickCount();
        }
        AppendDebugLog(L"[TCP] Получен FIN от второй стороны.");
    }
    else if (g_tcpState == TcpState::CLOSE_WAIT) {
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + 1);
        TcpSendControl(TCP_FLAG_ACK, f.an, g_tcpRcvNxt, false);
        if (!g_tcpFinSent) TcpSendFinWithSeq(f.an);
        g_tcpState = TcpState::LAST_ACK;
    }
    else if (g_tcpState == TcpState::LAST_ACK) {
        TcpSendControl(TCP_FLAG_ACK, (uint8_t)(g_tcpFinSeq + 1), g_tcpRcvNxt, false);
    }
    else if (g_tcpState == TcpState::TIME_WAIT ||
             g_tcpState == TcpState::CLOSING) {
        // Повторный FIN: подтверждаем ещё раз.
        TcpSendControl(TCP_FLAG_ACK, (uint8_t)(g_tcpFinSeq + 1), g_tcpRcvNxt, false);
    }
    else if (g_tcpState == TcpState::CLOSED) {
        // Запоздалый FIN после закрытия: подтверждаем, чтобы вторая сторона
        // тоже завершила соединение.
        TcpSendControl(TCP_FLAG_ACK, (uint8_t)(g_tcpFinSeq + 1), g_tcpRcvNxt, false);
    }
}

// ============================================================================
// ПОДПРОГРАММА TCP-ПРОЦЕССА
// ============================================================================
void TcpProcess() {
    if (!g_bTcpEnabled.load() || hSerial == INVALID_HANDLE_VALUE) return;

    DWORD now = GetTickCount();

    // 1. Разбор принятых кадров (после разбора кадров работает буфер приёма).
     vector<TcpRxFrame> incoming;
    {
         lock_guard< mutex> lock(g_tcpRxMutex);
        incoming.swap(g_tcpRxQueue);
    }

    for (const auto& frame : incoming) {
        if ((frame.flags & TCP_FLAG_SYN) != 0) TcpHandleSyn(frame);
        if ((frame.flags & TCP_FLAG_ACK) != 0) TcpHandleAck(frame.an);
        if ((frame.flags & TCP_FLAG_SYN) == 0) TcpHandleData(frame);
        if ((frame.flags & TCP_FLAG_FIN) != 0) TcpHandleFin(frame);
    }

    // 2. Завершение TIME_WAIT.
    if (g_tcpState == TcpState::TIME_WAIT &&
        now - g_tcpTimeWaitTick >= TCP_TIME_WAIT_MS) {
        g_tcpState = TcpState::CLOSED;
        g_tcpFinSent = false;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpSsthresh = TCP_SSTHRESH;
        AppendDebugLog(L"[TCP] TIME_WAIT истёк, соединение закрыто.");
    }

    // 3. Повтор управляющего сегмента (SYN, SYN+ACK, FIN).
    if (g_tcpCtrl.active && now - g_tcpCtrl.lastTick >= TCP_RTO_MS) {
        if (g_tcpCtrl.attempts >= TCP_MAX_CTRL_RETRIES) {
            AppendDebugLog(L"[TCP] Превышено число повторов управляющего сегмента. Сброс.");
            TcpResetProtocol(true);
            return;
        }
        ++g_tcpCtrl.attempts;
        g_tcpCtrl.lastTick = now;
        g_tcpRetransmitCount++;

        uint8_t wnd = TCP_ADVERTISED_WINDOW;
        uint8_t ctrlAn = g_tcpCtrl.an;
        // Для FIN поле AN должно отражать текущий ожидаемый номер приёма.
        if ((g_tcpCtrl.flags & TCP_FLAG_FIN) != 0) ctrlAn = g_tcpRcvNxt;
        uint16_t len = 0;
        PreparedFrame pf = BuildTcpFrame(g_tcpCtrl.sn, ctrlAn,
            g_tcpCtrl.flags, wnd, NULL, 0, len);
        SpdAction action = EmulateSpdNondeterminism(false);
        if (action == SpdAction::Lose) {
            g_tcpLossCount++;
            AppendDebugLog(L"[TCP] Повтор управляющего сегмента потерян (эмуляция СПД).");
        }
        else {
            SendTcpPreparedFrame(pf, g_tcpCtrl.sn, ctrlAn,
                g_tcpCtrl.flags, wnd, len);
        }
    }

    // 4. Повторная передача данных по таймеру RTO.
    if (!g_tcpHeldValid && !g_tcpOutstanding.empty()) {
        TcpOutstanding& first = g_tcpOutstanding.front();
        if (now - first.lastTick >= TCP_RTO_MS) {
            // Реакция на тайм-аут: Slow Start начинается заново.
            g_tcpSsthresh =  max(g_tcpCwnd / 2, 2);
            g_tcpCwnd = TCP_INITIAL_CWND;

            uint64_t index64 = first.offset - g_tcpSndUnaOff;
            if (index64 < g_tcpTxBuffer.size()) {
                size_t index = (size_t)index64;
                size_t len =  min((size_t)first.len, g_tcpTxBuffer.size() - index);

                uint16_t actualLen = 0;
                uint8_t sn = TcpSeqForOffset(first.offset);
                PreparedFrame pf = BuildTcpFrame(sn, g_tcpRcvNxt,
                    TCP_FLAG_ACK, TCP_ADVERTISED_WINDOW,
                    &g_tcpTxBuffer[index], len, actualLen);

                SpdAction action = EmulateSpdNondeterminism(false);
                if (action == SpdAction::Lose) {
                    g_tcpLossCount++;
                    AppendDebugLog(L"[TCP] Повторная передача сегмента потеряна (эмуляция СПД).");
                }
                else {
                    SendTcpPreparedFrame(pf, sn, g_tcpRcvNxt,
                        TCP_FLAG_ACK, TCP_ADVERTISED_WINDOW, actualLen);
                }

                first.lastTick = now;
                first.sent = true;
                g_tcpRetransmitCount++;

                if (++first.retries > 20) {
                    AppendDebugLog(L"[TCP] Превышено число повторов данных. Сброс соединения.");
                    TcpResetProtocol(true);
                    g_tcpTxBuffer.clear();
                    return;
                }

                AppendDebugLog(L"[TCP] Тайм-аут RTO: cwnd сброшен в 1 MSS.");
            }
            else {
                g_tcpOutstanding.erase(g_tcpOutstanding.begin());
            }
        }
    }

    // 5. Отправка сегмента, отложенного из-за перепутывания в канале.
    if (g_tcpHeldValid) {
        if (SendTcpPreparedFrame(g_tcpHeldFrame, g_tcpHeldSn, g_tcpHeldAn,
            g_tcpHeldFlags, g_tcpHeldWnd, g_tcpHeldLen)) {
            for (auto& item : g_tcpOutstanding) {
                if (item.offset == g_tcpHeldOff) {
                    item.sent = true;
                    item.lastTick = GetTickCount();
                    break;
                }
            }
        }
        g_tcpHeldValid = false;
    }

    // 6. Отправка новых данных: не более одного сегмента за такт
    //    (данные передаются «маятником»).
    if ((g_tcpState == TcpState::ESTABLISHED ||
         g_tcpState == TcpState::CLOSE_WAIT) &&
        !g_tcpHeldValid &&
        g_tcpOutstanding.empty() &&
        g_tcpSndNxtOff < g_tcpSndUnaOff + g_tcpTxBuffer.size() &&
        (g_tcpFlushNow ||
         g_tcpTxBuffer.size() >= DATA_BYTES_LEN ||
         g_tcpCloseRequested ||
         GetTickCount() - g_tcpLastInputTick >= 400)) {

        size_t index = (size_t)(g_tcpSndNxtOff - g_tcpSndUnaOff);
        size_t len = TcpChooseSegmentLen(g_tcpTxBuffer.size() - index);
        uint64_t offset = g_tcpSndNxtOff;
        uint8_t sn = TcpSeqForOffset(offset);
        uint8_t an = g_tcpRcvNxt;
        uint8_t wnd = TCP_ADVERTISED_WINDOW;

        uint16_t actualLen = 0;
        PreparedFrame pf = BuildTcpFrame(sn, an, TCP_FLAG_ACK, wnd,
            &g_tcpTxBuffer[index], len, actualLen);

        SpdAction action = EmulateSpdNondeterminism();

        if (action == SpdAction::Lose) {
            // Сегмент «потерян» в канале: учитываем его как отправленный,
            // чтобы таймер RTO выполнил повторную передачу.
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len), false);
            g_tcpSndNxtOff += len;
            g_tcpLossCount++;
            AppendDebugLog(L"[TCP SPD] Потерян сегмент данных (30%).");
        }
        else if (action == SpdAction::Swap &&
                 offset + len < g_tcpSndUnaOff + g_tcpTxBuffer.size()) {
            // Перепутывание двух сегментов: следующим в канал уходит сегмент
            // offset+len, а текущий временно задерживается.
            size_t index2 = index + len;
            size_t len2 = TcpChooseSegmentLen(g_tcpTxBuffer.size() - index2);
            uint16_t actualLen2 = 0;
            PreparedFrame pf2 = BuildTcpFrame(TcpSeqForOffset(offset + len),
                an, TCP_FLAG_ACK, wnd, &g_tcpTxBuffer[index2], len2, actualLen2);

            SendTcpPreparedFrame(pf2, TcpSeqForOffset(offset + len),
                an, TCP_FLAG_ACK, wnd, actualLen2);

            g_tcpHeldFrame = pf;
            g_tcpHeldSn = sn;
            g_tcpHeldAn = an;
            g_tcpHeldFlags = TCP_FLAG_ACK;
            g_tcpHeldWnd = wnd;
            g_tcpHeldLen = actualLen;
            g_tcpHeldOff = offset;
            g_tcpHeldValid = true;

            TcpAddOutstanding(offset + len, (uint16_t)len2,
                TcpSeqForOffset(offset + len + len2), true);
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len), false);

            g_tcpSndNxtOff += len + len2;
            g_tcpSwapCount++;
            AppendDebugLog(L"[TCP SPD] Перепутаны два сегмента (20%).");
        }
        else {
            SendTcpPreparedFrame(pf, sn, an, TCP_FLAG_ACK, wnd, actualLen);
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len), true);
            g_tcpSndNxtOff += len;
        }

        if (g_tcpSndNxtOff >= g_tcpSndUnaOff + g_tcpTxBuffer.size()) {
            g_tcpFlushNow = false;
        }
    }

    // 7. Закрытие соединения по команде пользователя.
    if (g_tcpCloseRequested && g_tcpState == TcpState::ESTABLISHED &&
        g_tcpOutstanding.empty() && !g_tcpHeldValid &&
        g_tcpSndNxtOff >= g_tcpSndUnaOff + g_tcpTxBuffer.size()) {
        TcpSendFin();
        g_tcpState = TcpState::FIN_WAIT_1;
        AppendDebugLog(L"[TCP] Отправлен FIN (FIN_WAIT_1).");
    }
}

// ============================================================================
// УПРАВЛЕНИЕ TCP-СОЕДИНЕНИЕМ ИЗ ИНТЕРФЕЙСА
// ============================================================================
void TcpStartConnect() {
    if (!g_bTcpEnabled.load()) return;
    if (hSerial == INVALID_HANDLE_VALUE) {
        MessageBoxW(hWndMain, L"Сначала выберите и откройте COM-порт.",
            L"TCP", MB_ICONWARNING | MB_OK);
        return;
    }
    if (g_tcpState != TcpState::LISTEN && g_tcpState != TcpState::CLOSED) {
        AppendDebugLog(L"[TCP] Соединение уже устанавливается или установлено.");
        return;
    }

    TcpResetProtocol(false);
    g_tcpState = TcpState::SYN_SENT;
    AppendDebugLog(L"[TCP] Отправлен SYN (инициатор).");
    TcpSendControl(TCP_FLAG_SYN, g_tcpIss, 0, true);
}

void TcpRequestClose() {
    if (!g_bTcpEnabled.load()) return;

    if (g_tcpState == TcpState::ESTABLISHED) {
        if (g_tcpCloseRequested) {
            AppendDebugLog(L"[TCP] Повторное закрытие: принудительный сброс соединения.");
            TcpResetProtocol(true);
            g_tcpTxBuffer.clear();
        }
        else {
            g_tcpCloseRequested = true;
            AppendDebugLog(L"[TCP] Запрошено закрытие соединения (дождитесь отправки данных).");
        }
    }
    else {
        AppendDebugLog(L"[TCP] Принудительный сброс соединения.");
        TcpResetProtocol(true);
    }
}

// Согласование доступности элементов управления: при включённом TCP
// эмуляция ошибок и CSMA/CD запрещены, а эмуляция СПД разрешена.
void UpdateTcpControlState() {
    bool tcp = g_bTcpEnabled.load();

    EnableWindow(hCheckTcp, TRUE);
    EnableWindow(hCheckSpd, tcp ? TRUE : FALSE);
    EnableWindow(hCheckError, tcp ? FALSE : TRUE);
    EnableWindow(hCheckCsma, tcp ? FALSE : TRUE);
    EnableWindow(hBtnConnect, tcp ? TRUE : FALSE);
    EnableWindow(hBtnDisconnect, tcp ? TRUE : FALSE);

    if (tcp) {
        SendMessageW(hCheckSpd, BM_SETCHECK, BST_CHECKED, 0);
        g_bSpdEmulation = true;
        SendMessageW(hCheckError, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(hCheckCsma, BM_SETCHECK, BST_UNCHECKED, 0);
        g_bErrorEmulation = false;
        g_bCsmaCdEmulation = false;
    }
    else {
        SendMessageW(hCheckSpd, BM_SETCHECK, BST_UNCHECKED, 0);
        g_bSpdEmulation = false;
        SendMessageW(hCheckError, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(hCheckCsma, BM_SETCHECK, BST_CHECKED, 0);
        g_bErrorEmulation = true;
        g_bCsmaCdEmulation = true;
    }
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

                    if (g_bTcpEnabled.load()) {
                        // В режиме TCP данные не выдаются напрямую: после разбора
                        // кадра они помещаются в буфер приёма TCP-процесса.
                        if (rawBody.size() >= BODY_BYTES_LEN) {
                            TcpRxFrame frame;
                            frame.sn = rawBody[281 + 2 + RES_SN_OFFSET];
                            frame.an = rawBody[281 + 2 + RES_AN_OFFSET];
                            frame.flags = rawBody[281 + 2 + RES_FLAGS_OFFSET];
                            frame.wnd = rawBody[281 + 2 + RES_WND_OFFSET];
                            frame.data = dataField;
                            {
                                 lock_guard< mutex> lock(g_tcpRxMutex);
                                g_tcpRxQueue.push_back(frame);
                            }
                        }
                    }
                    else if (textLen > 0) {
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
    if (hSerial == INVALID_HANDLE_VALUE) return;
    if (!g_bTcpEnabled.load() && g_bIsSending.load()) return;

    // В режиме TCP введённые байты сначала попадают в буфер передачи TCP.
    // Буферизация выполняется до формирования кадров, как требует задание.
    if (g_bTcpEnabled.load()) {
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
        if (bLen <= 0) return;

         string bytes(bLen, 0);
        WideCharToMultiByte(CP_ACP, 0, pUnsent, unsentWLen, &bytes[0], bLen, NULL, NULL);

        g_tcpTxBuffer.insert(g_tcpTxBuffer.end(), bytes.begin(), bytes.end());
        g_tcpLastInputTick = GetTickCount();
        g_unsentStartPos = totalLen;
        return;
    }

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
            if (g_bTcpEnabled.load()) {
                g_tcpFlushNow = true; // Enter — отправить накопленное сразу
                CheckAndAutoSend(hWnd);
            }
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
        hGroupControl = CreateWindowW(L"BUTTON", L"1. Окно управления (COM-порт, TCP и эмуляции)",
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

        hCheckTcp = CreateWindowW(L"BUTTON", L"Разрешить алгоритм TCP (ЛР №6)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_TCP, NULL, NULL);
        SendMessageW(hCheckTcp, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hCheckTcp, BM_SETCHECK, BST_CHECKED, 0);
        g_bTcpEnabled = true;

        hCheckSpd = CreateWindowW(L"BUTTON", L"Разрешить эмуляцию недетерминированности СПД (TCP)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_SPD, NULL, NULL);
        SendMessageW(hCheckSpd, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hCheckSpd, BM_SETCHECK, BST_CHECKED, 0);
        g_bSpdEmulation = true;

        hCheckError = CreateWindowW(L"BUTTON", L"Разрешить эмуляцию ошибок (вероятность 30%)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_ERROR, NULL, NULL);
        SendMessageW(hCheckError, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hCheckError, BM_SETCHECK, BST_UNCHECKED, 0);
        g_bErrorEmulation = false;

        hCheckCsma = CreateWindowW(L"BUTTON", L"Разрешить эмуляцию CSMA/CD",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hWnd, (HMENU)IDC_CHECK_CSMA, NULL, NULL);
        SendMessageW(hCheckCsma, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hCheckCsma, BM_SETCHECK, BST_UNCHECKED, 0);
        g_bCsmaCdEmulation = false;

        hBtnConnect = CreateWindowW(L"BUTTON", L"Установить соединение",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            0, 0, 0, 0, hWnd, (HMENU)IDC_BTN_CONNECT, NULL, NULL);
        SendMessageW(hBtnConnect, WM_SETFONT, (WPARAM)hFont, TRUE);

        hBtnDisconnect = CreateWindowW(L"BUTTON", L"Разорвать соединение",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            0, 0, 0, 0, hWnd, (HMENU)IDC_BTN_DISCONNECT, NULL, NULL);
        SendMessageW(hBtnDisconnect, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticHint = CreateWindowW(L"STATIC",
            L"TCP: выберите COM-порт и установите соединение.\nБез TCP доступны эмуляции ошибок и CSMA/CD (ЛР №3–4).",
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hStaticHint, WM_SETFONT, (WPARAM)hFont, TRUE);

        // 2. Окно состояния
        hGroupStatus = CreateWindowW(L"BUTTON", L"2. Окно состояния (TCP-соединение и структура кадра)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticStatus = CreateWindowW(L"STATIC", L"Статус: Выберите COM-порт в окне управления...",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hWnd, (HMENU)IDC_STATIC_STATUS, NULL, NULL);
        SendMessageW(hStaticStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticTcpHint = CreateWindowW(L"STATIC",
            L"Поля TCP-сегментов: SN, AN, FLAGS, LEN, WND (hex; сегменты разделены пробелами)",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hWnd, (HMENU)IDC_STATIC_TCP_HINT, NULL, NULL);
        SendMessageW(hStaticTcpHint, WM_SETFONT, (WPARAM)hFont, TRUE);

        hRichTcp = CreateWindowExW(WS_EX_CLIENTEDGE, L"RichEdit20W", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_RICH_TCP, NULL, NULL);
        SendMessageW(hRichTcp, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hRichTcp, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(248, 252, 248));

        hRichStatus = CreateWindowExW(WS_EX_CLIENTEDGE, L"RichEdit20W", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOHSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_RICH_STATUS, NULL, NULL);
        SendMessageW(hRichStatus, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hRichStatus, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(252, 252, 252));

        SetTimer(hWnd, IDT_STATUS_TIMER, 200, NULL);
        SetTimer(hWnd, IDT_TCP_TIMER, 30, NULL);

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

        // Начальное состояние TCP: ожидание соединения.
        TcpResetProtocol(true);
        UpdateTcpControlState();
        break;
    }

    case WM_SIZE: {
        int totalW = LOWORD(lParam);
        int totalH = HIWORD(lParam);
        int margin = 12;
        int gap = 12;
        int topH = 265;
        int botH = totalH - topH - (margin * 2) - gap;
        int colW = (totalW - (margin * 2) - gap) / 2;

        if (colW > 180 && botH > 60) {
            // 1. Окно управления
            MoveWindow(hGroupControl, margin, margin, colW, topH, TRUE);
            int comboW = (colW - 36) / 2;
            MoveWindow(hComboPort, margin + 12, margin + 28, comboW, 250, TRUE);
            MoveWindow(hComboStopBits, margin + 24 + comboW, margin + 28, comboW, 250, TRUE);
            MoveWindow(hCheckTcp, margin + 12, margin + 64, colW - 24, 22, TRUE);
            MoveWindow(hCheckSpd, margin + 12, margin + 90, colW - 24, 22, TRUE);
            MoveWindow(hCheckError, margin + 12, margin + 116, colW - 24, 22, TRUE);
            MoveWindow(hCheckCsma, margin + 12, margin + 142, colW - 24, 22, TRUE);
            MoveWindow(hBtnConnect, margin + 12, margin + 172, 150, 26, TRUE);
            MoveWindow(hBtnDisconnect, margin + 174, margin + 172, 150, 26, TRUE);
            MoveWindow(hStaticHint, margin + 12, margin + 206, colW - 24, 44, TRUE);

            // 2. Окно состояния
            MoveWindow(hGroupStatus, margin + colW + gap, margin, colW, topH, TRUE);
            MoveWindow(hStaticStatus, margin + colW + gap + 12, margin + 22, colW - 24, 20, TRUE);
            MoveWindow(hStaticTcpHint, margin + colW + gap + 12, margin + 44, colW - 24, 18, TRUE);
            MoveWindow(hRichTcp, margin + colW + gap + 10, margin + 64, colW - 20, 70, TRUE);
            MoveWindow(hRichStatus, margin + colW + gap + 10, margin + 140, colW - 20, topH - 150, TRUE);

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
                        if (g_bTcpEnabled.load()) CheckAndAutoSend(hEditInput);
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
            if (g_bTcpEnabled.load()) break;
            LRESULT checked = SendMessageW(hCheckError, BM_GETCHECK, 0, 0);
            g_bErrorEmulation = (checked == BST_CHECKED);
            AppendDebugLog(g_bErrorEmulation.load()
                ? L"[CFG] Эмуляция одиночных ошибок (30%) ВКЛЮЧЕНА."
                : L"[CFG] Эмуляция одиночных ошибок (30%) ВЫКЛЮЧЕНА.");
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_CSMA && wmEvent == BN_CLICKED) {
            if (g_bTcpEnabled.load()) break;
            LRESULT checked = SendMessageW(hCheckCsma, BM_GETCHECK, 0, 0);
            g_bCsmaCdEmulation = (checked == BST_CHECKED);
            AppendDebugLog(g_bCsmaCdEmulation.load()
                ? L"[CFG] Эмуляция CSMA/CD (30% занят, 20% коллизия, Burst Mode) ВКЛЮЧЕНА."
                : L"[CFG] Эмуляция CSMA/CD ВЫКЛЮЧЕНА.");
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_TCP && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckTcp, BM_GETCHECK, 0, 0);
            g_bTcpEnabled = (checked == BST_CHECKED);
            if (!g_bTcpEnabled.load()) {
                TcpResetProtocol(false);
                g_tcpTxBuffer.clear();
            }
            else {
                TcpResetProtocol(true);
            }
            UpdateTcpControlState();
            AppendDebugLog(g_bTcpEnabled.load()
                ? L"[CFG] Алгоритм TCP ВКЛЮЧЁН; эмуляция ошибок и CSMA/CD запрещены."
                : L"[CFG] Алгоритм TCP ВЫКЛЮЧЕН; доступны эмуляции ЛР №3 и ЛР №4.");
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_SPD && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckSpd, BM_GETCHECK, 0, 0);
            g_bSpdEmulation = (checked == BST_CHECKED);
            AppendDebugLog(g_bSpdEmulation.load()
                ? L"[CFG] Эмуляция недетерминированности СПД (TCP) ВКЛЮЧЕНА."
                : L"[CFG] Эмуляция недетерминированности СПД (TCP) ВЫКЛЮЧЕНА.");
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_BTN_CONNECT && wmEvent == BN_CLICKED) {
            TcpStartConnect();
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_BTN_DISCONNECT && wmEvent == BN_CLICKED) {
            TcpRequestClose();
            SetFocus(hEditInput);
        }
        break;
    }

    case WM_TIMER: {
        if (wParam == IDT_TCP_TIMER) {
            if (g_bTcpEnabled.load()) TcpProcess();
        }
        else if (wParam == IDT_STATUS_TIMER) {
             wstring statusText;
            if (hSerial != INVALID_HANDLE_VALUE) {
                if (g_bTcpEnabled.load()) {
                    statusText = L"TCP: " +  wstring(TcpStateName(g_tcpState))
                        + L" | cwnd=" +  to_wstring(g_tcpCwnd)
                        + L" MSS | ssthresh=" +  to_wstring(g_tcpSsthresh)
                        + L" | Передано: " +  to_wstring(g_txCount.load());
                }
                else {
                    statusText = L"Передано: " +  to_wstring(g_txCount.load());
                }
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
        KillTimer(hWnd, IDT_TCP_TIMER);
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

    const wchar_t CLASS_NAME[] = L"OSKS_Lab6_Var3_TCP";

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = WndProcMain;
    wc.hInstance = hInstance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);

    RegisterClassW(&wc);

    hWndMain = CreateWindowExW(
        0, CLASS_NAME,
        L"ОсКС — Лабораторная работа №6 (TCP, Slow Start и эмуляция СПД, Вариант 3)",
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
