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
#define IDC_CHECK_TCP        109
#define IDC_CHECK_SPD        110
#define IDC_BTN_CONNECT      111
#define IDC_BTN_DISCONNECT   112
#define IDC_RICH_TCP         113
#define IDC_STATIC_TCP_HINT  114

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
// ============================================================================
constexpr int   CSMA_BUSY_PROBABILITY = 30;
constexpr int   CSMA_COLLISION_PROB = 20;
constexpr int   CSMA_MAX_RETRIES = 16;
constexpr DWORD CSMA_SLOT_TIME_MS = 20;
constexpr int   BURST_LIMIT_FRAMES = 3;

// ============================================================================
// ПАРАМЕТРЫ УПРОЩЁННОГО TCP И ЭМУЛЯЦИИ НЕДЕТЕРМИНИРОВАННОСТИ СПД
// (ЛР №6, ВАРИАНТ 3)
// 1. Потеря одного случайного сегмента: 30%.
// 2. Перепутывание двух случайных сегментов: 20%.
// 3. Дополнение варианта 3: Slow Start. Данные передаются по одному сегменту
//    («маятником»), поэтому Slow Start меняет размер полезной нагрузки сегмента:
//    IW = 16 Б -> 32 -> 64 -> 127 Б (удвоение на каждом новом ACK),
//    по тайм-ауту RTO размер сбрасывается к 16 Б. ssthresh и линейный рост
//    (Congestion Avoidance) не реализуются.
// 4. Поля SN и AN — по одному байту (нумерация 0..255, всего 256 значений).
//    Максимальный размер данных сегмента — 127 Б (половина пространства номеров),
//    что обеспечивает однозначную знаковую разницу SN/AN.
// 5. Буферы передачи и приёма ограничены 256 Б. На одно соединение приходится
//    1 SYN + 254 данных + 1 FIN = 256 уникальных значений нумерации; после
//    исчерпания нумерации соединение закрывается и пересоздаётся с новым ISN.
// 6. Перестановка (20%): в ветке Swap отправляются следующий сегмент B,
//    затем текущий A, без повторного розыгрыша потерь.
//    Итоговые вероятности: 30% потеря, 20% перестановка, 50% норма.
// ============================================================================
constexpr int    TCP_LOSS_PROBABILITY = 30;         // Потеря сегмента: 30%
constexpr int    TCP_SWAP_PROBABILITY = 20;         // Перепутывание: 20%
constexpr DWORD  TCP_RTO_MS = 2500;                 // RTO управляющих сегментов (SYN/FIN): 2.5 с
constexpr DWORD  TCP_DATA_RTO_MS = 6000;            // RTO данных при вкл. СПД: 6.0 с
constexpr int    TCP_INITIAL_CWND = 16;             // Начальный размер сегмента IW, байт
constexpr size_t TCP_MAX_SEGMENT_DATA = 127;        // Максимум данных в сегменте, байт
constexpr size_t TCP_TX_BUFFER_MAX = 256;           // Размер буфера передачи TCP, байт
constexpr size_t TCP_RX_BUFFER_MAX = 256;           // Размер буфера приёма TCP, байт
constexpr size_t TCP_MAX_SESSION_DATA = 254;        // Данных на 1 соединение (1 SYN + 254 + 1 FIN = 256)
constexpr DWORD  TCP_TIME_WAIT_MS = 5000;           // TIME_WAIT = 2 * RTO
constexpr size_t TCP_FIELDS_MIN_BODY = 2 + DATA_BYTES_LEN + FCS_BYTES_LEN + 3; // 286 байт

// Смещения полей TCP в reserved[]: SN, AN, флаги.
constexpr size_t RES_SN_OFFSET = 0;
constexpr size_t RES_AN_OFFSET = 1;
constexpr size_t RES_FLAGS_OFFSET = 2;

// Флаги TCP размещены побитно в одном байте.
constexpr uint8_t TCP_FLAG_FIN = 0x01;
constexpr uint8_t TCP_FLAG_SYN = 0x02;
constexpr uint8_t TCP_FLAG_ACK = 0x10;

// Структура кадра фиксированной длины 300 байт
#pragma pack(push, 1)
struct DataFrame {
    char    flag[FLAG_BYTES_LEN];
    uint8_t timestamp;
    uint8_t packetType;
    uint8_t data[DATA_BYTES_LEN];
    uint8_t fcs[FCS_BYTES_LEN];
    uint8_t reserved[RESERVED_BYTES_LEN];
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
    std::vector<uint8_t> data;
};

// Отправленный, но ещё не подтверждённый сегмент.
struct TcpOutstanding {
    uint64_t offset = 0;   // Абсолютное смещение первого байта в буфере передачи
    uint16_t len = 0;      // Длина полезных данных
    uint8_t  seqEnd = 0;   // Номер следующего ожидаемого байта (SN + len)
    DWORD    lastTick = 0; // Время последней передачи/попытки
};

// Управляющий сегмент (SYN, SYN+ACK, FIN), ожидающий подтверждения.
struct TcpControlPending {
    bool    active = false;
    uint8_t flags = 0;
    uint8_t sn = 0;
    uint8_t an = 0;
    DWORD   lastTick = 0;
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

HANDLE hSerial = INVALID_HANDLE_VALUE;
HANDLE hReadThread = NULL;

atomic<bool> g_bRunning(false);
atomic<bool> g_bErrorEmulation(false);
atomic<bool> g_bCsmaCdEmulation(false);
atomic<bool> g_bIsSending(false);

atomic<unsigned long long> g_txCount(0);
atomic<unsigned long long> g_frameCount(0);
atomic<unsigned long long> g_errorCount(0);
atomic<unsigned long long> g_correctedCount(0);
atomic<unsigned long long> g_collisionCount(0);
atomic<unsigned long long> g_lateCollCount(0);
atomic<unsigned long long> g_burstCount(0);

// --- Состояние TCP (ЛР №6) ------------------------------------------------
atomic<bool> g_bTcpEnabled(true);
atomic<bool> g_bSpdEmulation(true);

// Буфер передачи для нужд TCP: байты, начиная с snd_una (до формирования кадров).
vector<uint8_t> g_tcpTxBuffer;
// Буфер приёма для нужд TCP: сегменты, пришедшие не по порядку (после разбора кадров).
vector<pair<uint8_t, vector<uint8_t>>> g_tcpRxBuffer;
// Очередь разобранных кадров между потоком приёма и TCP-процессом.
mutex g_tcpRxMutex;
vector<TcpRxFrame> g_tcpRxQueue;

TcpState g_tcpState = TcpState::LISTEN;
uint8_t  g_tcpIss = 0;          // Начальный номер отправителя (случайный)
uint8_t  g_tcpRcvNxt = 0;       // Следующий ожидаемый номер приёма
uint64_t g_tcpSndUnaOff = 0;    // Абсолютное смещение неподтверждённых данных
uint64_t g_tcpSndNxtOff = 0;    // Абсолютное смещение следующих данных

// Slow Start: размер полезной нагрузки сегмента (cwnd) в байтах.
int g_tcpCwnd = TCP_INITIAL_CWND;

// Неподтверждённые сегменты.
vector<TcpOutstanding> g_tcpOutstanding;

// Ожидание подтверждения управляющего сегмента и закрытие соединения.
TcpControlPending g_tcpCtrl;
bool     g_tcpCloseRequested = false;
bool     g_tcpFinSent = false;
uint8_t  g_tcpFinSeq = 0;
DWORD    g_tcpTimeWaitTick = 0;
bool     g_tcpTailMode = false;  // Начата отправка пачки: досылаем остаток очереди
bool     g_tcpAutoReconnect = false; // Пересоздать соединение после исчерпания 256-байтной нумерации
bool     g_tcpMyTurn = false;        // Право отправки очередного сегмента данных («маятник»)
bool     g_tcpFlushRequested = false; // Отправить накопленные данные (< cwnd) по Enter

bool g_portLocked = false;
int  g_unsentStartPos = 0;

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
void TcpFeedTxBufferFromInput();
void TcpStartConnect(bool autoReconnect = false);

// ============================================================================
// ПОМЕХОУСТОЙЧИВЫЙ ЦИКЛИЧЕСКИЙ КОД («КАК НА БУМАГЕ»)
// ============================================================================
vector<uint8_t> DividePolynomialModulo2(vector<uint8_t> dividend) {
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

int CyclicDecodeAndCorrect(vector<uint8_t>& dataBytes, uint8_t fcs0, uint8_t fcs1) {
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
bool EmulateDataError(vector<uint8_t>& frameBody, size_t dataLen,
    vector<bool>& errorModifiedMask, size_t& outByteIdx, int& outBitIdx) {
    errorModifiedMask.assign(frameBody.size(), false);
    outByteIdx = 0;
    outBitIdx = 0;

    if (!g_bErrorEmulation.load() || dataLen == 0) return false;

    static  mt19937 rng((unsigned int)time(NULL) ^ (unsigned int)GetTickCount());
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
    0, 0, 1, 1, 0, 1, 0, 0,
    0, 0, 1, 1, 0, 1, 0, 1,
    0, 0, 1, 1, 0, 0, 0, 0,
    0, 0, 1, 1, 0, 1, 0, 1,
    0, 0, 1, 1, 0, 0, 0, 0,
    0, 0, 1, 1, 0, 0, 0, 1,
    0, 0, 1, 0, 1, 1, 0, 1,
    0, 0, 1, 1, 0, 0, 1
};

void BitStuff(const  vector<uint8_t>& inData, vector<uint8_t>& outData, vector<bool>& modifiedBytes) {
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
    static mt19937 rng((unsigned int)time(NULL) ^ (unsigned int)GetTickCount());
    uniform_int_distribution<int> dist(0, 255);
    return (uint8_t)dist(rng);
}

int TcpRandomPercent() {
    static mt19937 rng((unsigned int)time(NULL) ^ (unsigned int)GetTickCount());
    uniform_int_distribution<int> dist(0, 99);
    return dist(rng);
}

// Проверка истечения интервала с учётом возможного lastTick > now
// (например, lastTick установлен уже после снятия now в начале TcpProcess).
bool TcpElapsed(DWORD now, DWORD since, DWORD interval) {
    return (int32_t)(now - since) >= (int32_t)interval;
}

// Номер последовательности TCP для абсолютного смещения байта сообщения.
// SYN занимает один номер, поэтому данные начинаются с ISS + 1.
uint8_t TcpSeqForOffset(uint64_t offset) {
    return (uint8_t)((uint64_t)g_tcpIss + 1u + offset);
}

// Текущий номер следующей отправки (после FIN — finSeq + 1).
uint8_t TcpCurrentSendSeq() {
    if (g_tcpFinSent) return (uint8_t)(g_tcpFinSeq + 1);
    return TcpSeqForOffset(g_tcpSndNxtOff);
}

// Сброс протокольного состояния. Буфер передачи не очищается: данные,
// введённые до установления соединения, должны быть отправлены после него.
// Окно состояния TCP не очищается — в нём сохраняются все переданные сегменты.
void TcpResetProtocol(bool toListen) {
    g_tcpState = toListen ? TcpState::LISTEN : TcpState::CLOSED;
    g_tcpIss = TcpRandomByte();
    g_tcpRcvNxt = 0;
    g_tcpSndUnaOff = 0;
    g_tcpSndNxtOff = 0;
    g_tcpCwnd = TCP_INITIAL_CWND;
    g_tcpOutstanding.clear();
    g_tcpRxBuffer.clear();
    g_tcpCtrl = TcpControlPending();
    g_tcpCloseRequested = false;
    g_tcpFinSent = false;
    g_tcpFinSeq = 0;
    g_tcpTimeWaitTick = 0;
    g_tcpTailMode = false;
    g_tcpAutoReconnect = false;
    g_tcpMyTurn = false;
    g_tcpFlushRequested = false;
    {
        lock_guard<mutex> lock(g_tcpRxMutex);
        g_tcpRxQueue.clear();
    }
}

// Размер полезной нагрузки очередного сегмента определяется Slow Start (cwnd)
// и ограничен TCP_MAX_SEGMENT_DATA = 127 байт (однобайтовые SN/AN).
size_t TcpChooseSegmentLen(size_t remaining) {
    size_t limit = (size_t)g_tcpCwnd;
    if (limit < 1) limit = 1;
    if (limit > TCP_MAX_SEGMENT_DATA) limit = TCP_MAX_SEGMENT_DATA;
    return min(remaining, limit);
}

// Формирование кадра TCP. Поля SN, AN и флаги размещаются в зарезервированных
// байтах, поэтому общая структура и длина кадра (300 байт) не меняются.
PreparedFrame BuildTcpFrame(uint8_t sn, uint8_t an, uint8_t flags,
    const uint8_t* data, size_t len, uint16_t& outLen) {
    PreparedFrame pf;

    outLen = (uint16_t)min(len, DATA_BYTES_LEN);
    pf.chunkLen = outLen;

    vector<uint8_t> dataField(DATA_BYTES_LEN, 0x00);
    for (size_t i = 0; i < outLen; ++i) {
        dataField[i] = data[i];
    }

    CalculateCyclicFCS(dataField, pf.fcs0, pf.fcs1);

    pf.rawBody.reserve(BODY_BYTES_LEN);
    pf.rawBody.push_back(0x00); // timestamp
    pf.rawBody.push_back(0x01); // PacketType
    pf.rawBody.insert(pf.rawBody.end(), dataField.begin(), dataField.end());
    pf.rawBody.push_back(pf.fcs0);
    pf.rawBody.push_back(pf.fcs1);

    // Зарезервированные байты: SN, AN, флаги, затем нули.
    pf.rawBody.push_back(sn);
    pf.rawBody.push_back(an);
    pf.rawBody.push_back(flags);
    for (size_t i = 3; i < RESERVED_BYTES_LEN; ++i) {
        pf.rawBody.push_back(0x00);
    }

    pf.rawMask.assign(pf.rawBody.size(), false);

    BitStuff(pf.rawBody, pf.stuffedBody, pf.stuffedMask);
    pf.stuffedBody.resize(BODY_BYTES_LEN, 0x00);
    pf.stuffedMask.resize(BODY_BYTES_LEN, false);

    pf.transmittedBody = pf.stuffedBody;
    pf.errorMask.assign(pf.transmittedBody.size(), false);
    return pf;
}

// Вывод информации о переданном TCP-сегменте в отдельное окно состояния.
// Формат field=value: значения полей — в hex с суффиксом 'h',
// флаги — отдельными полями SYN/ACK/FIN со значением 00h или 01h.
void AppendTcpSegmentInfo(uint8_t sn, uint8_t an, uint8_t flags) {
    if (hRichTcp == NULL) return;

    bool fSyn = (flags & TCP_FLAG_SYN) != 0;
    bool fAck = (flags & TCP_FLAG_ACK) != 0;
    bool fFin = (flags & TCP_FLAG_FIN) != 0;

    wstringstream ss;
    ss << L"SN=" << uppercase << hex << setw(2) << setfill(L'0') << (int)sn << L"h,"
        << L"AN=" << setw(2) << (int)an << L"h,"
        << L"SYN=" << setw(2) << (fSyn ? 1 : 0) << L"h,"
        << L"ACK=" << setw(2) << (fAck ? 1 : 0) << L"h,"
        << L"FIN=" << setw(2) << (fFin ? 1 : 0) << L"h \r\n";

    int textLen = GetWindowTextLengthW(hRichTcp);
    SendMessageW(hRichTcp, EM_SETSEL, (WPARAM)textLen, (LPARAM)textLen);
    SendMessageW(hRichTcp, EM_REPLACESEL, FALSE, (LPARAM)ss.str().c_str());
    SendMessageW(hRichTcp, EM_SCROLLCARET, 0, 0);
}

// Физическая передача подготовленного TCP-кадра в COM-порт.
bool SendTcpPreparedFrame(const PreparedFrame& pf, uint8_t sn, uint8_t an,
    uint8_t flags, uint16_t len) {
    if (hSerial == INVALID_HANDLE_VALUE) return false;

    vector<uint8_t> fullPacket;
    fullPacket.reserve(FRAME_TOTAL_LEN);
    fullPacket.insert(fullPacket.end(), "450501-3", "450501-3" + FLAG_BYTES_LEN);
    fullPacket.insert(fullPacket.end(), pf.transmittedBody.begin(), pf.transmittedBody.end());

    DWORD written = 0;
    BOOL ok = WriteFile(hSerial, fullPacket.data(), (DWORD)fullPacket.size(), &written, NULL);
    if (!ok || written != (DWORD)fullPacket.size()) {
        return false;
    }

    g_txCount += FRAME_TOTAL_LEN;
    g_frameCount++;

    AppendTcpSegmentInfo(sn, an, flags);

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
void TcpSendControl(uint8_t flags, uint8_t sn, uint8_t an, bool track,
    bool bypassEmulation = false) {
    uint16_t len = 0;
    PreparedFrame pf = BuildTcpFrame(sn, an, flags, NULL, 0, len);

    if (bypassEmulation) {
        SendTcpPreparedFrame(pf, sn, an, flags, len);
    }
    else {
        SpdAction action = EmulateSpdNondeterminism(false);
        if (action != SpdAction::Lose) {
            SendTcpPreparedFrame(pf, sn, an, flags, len);
        }
    }

    if (track) {
        g_tcpCtrl.active = true;
        g_tcpCtrl.flags = flags;
        g_tcpCtrl.sn = sn;
        g_tcpCtrl.an = an;
        g_tcpCtrl.lastTick = GetTickCount();
    }
}

void TcpRetransmitFirst(bool resetCwnd) {
    if (g_tcpOutstanding.empty()) return;
    if (resetCwnd) {
        // Slow Start: по тайм-ауту размер сегмента сбрасывается к IW = 16 Б.
        g_tcpCwnd = TCP_INITIAL_CWND;
    }

    TcpOutstanding& first = g_tcpOutstanding.front();
    uint64_t index64 = first.offset - g_tcpSndUnaOff;
    if (index64 < g_tcpTxBuffer.size()) {
        size_t index = (size_t)index64;
        size_t len = min((size_t)first.len, g_tcpTxBuffer.size() - index);

        uint16_t actualLen = 0;
        uint8_t sn = TcpSeqForOffset(first.offset);
        PreparedFrame pf = BuildTcpFrame(sn, g_tcpRcvNxt,
            TCP_FLAG_ACK, &g_tcpTxBuffer[index], len, actualLen);

        SpdAction action = EmulateSpdNondeterminism(false);
        if (action != SpdAction::Lose) {
            SendTcpPreparedFrame(pf, sn, g_tcpRcvNxt, TCP_FLAG_ACK, actualLen);
        }

        first.lastTick = GetTickCount();
    }
    else {
        g_tcpOutstanding.erase(g_tcpOutstanding.begin());
    }
}

void TcpSendFin(bool bypassEmulation = false) {
    g_tcpFinSeq = TcpSeqForOffset(g_tcpSndNxtOff);
    g_tcpFinSent = true;
    TcpSendControl(TCP_FLAG_FIN | TCP_FLAG_ACK, g_tcpFinSeq, g_tcpRcvNxt, true,
        bypassEmulation);
}

void TcpAddOutstanding(uint64_t offset, uint16_t len, uint8_t seqEnd) {
    TcpOutstanding item;
    item.offset = offset;
    item.len = len;
    item.seqEnd = seqEnd;
    item.lastTick = GetTickCount();
    g_tcpOutstanding.push_back(item);

    sort(g_tcpOutstanding.begin(), g_tcpOutstanding.end(),
        [](const TcpOutstanding& a, const TcpOutstanding& b) {
            return a.offset < b.offset;
        });
}

// Обработка кумулятивного подтверждения.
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

    // Новый ACK перезапускает таймер RTO для оставшихся неподтверждённых сегментов.
    DWORD now = GetTickCount();
    for (auto& item : g_tcpOutstanding) {
        item.lastTick = now;
    }
    if (g_tcpTxBuffer.empty()) {
        g_tcpTailMode = false;
    }

    // Slow Start: размер сегмента удваивается на каждом новом ACK (до 127 Б).
    g_tcpCwnd = min(g_tcpCwnd * 2, (int)TCP_MAX_SEGMENT_DATA);
    return true;
}

void TcpHandleSyn(const TcpRxFrame& f) {
    if (g_tcpState == TcpState::LISTEN ||
        g_tcpState == TcpState::CLOSED ||
        (g_tcpState == TcpState::LAST_ACK && (f.flags & TCP_FLAG_ACK) == 0)) {
        g_tcpRcvNxt = (uint8_t)(f.sn + 1);
        g_tcpIss = TcpRandomByte();
        g_tcpSndUnaOff = 0;
        g_tcpSndNxtOff = 0;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpOutstanding.clear();
        g_tcpRxBuffer.clear();
        g_tcpCtrl = TcpControlPending();
        g_tcpCloseRequested = false;
        g_tcpFinSent = false;
        g_tcpTailMode = false;
        g_tcpAutoReconnect = false;
        g_tcpMyTurn = false;
        g_tcpFlushRequested = false;
        g_tcpState = TcpState::SYN_RCVD;
        TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
    }
    else if (g_tcpState == TcpState::SYN_SENT) {
        g_tcpRcvNxt = (uint8_t)(f.sn + 1);
        if ((f.flags & TCP_FLAG_ACK) != 0) {
            return; // обычный SYN+ACK, состояние изменит обработчик ACK
        }
        // Одновременное открытие.
        g_tcpState = TcpState::SYN_RCVD;
        TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
    }
    else if (g_tcpState == TcpState::SYN_RCVD) {
        if ((f.flags & TCP_FLAG_ACK) == 0) {
            TcpSendControl(TCP_FLAG_SYN | TCP_FLAG_ACK, g_tcpIss, g_tcpRcvNxt, true);
        }
    }
    else if (g_tcpState == TcpState::ESTABLISHED ||
        g_tcpState == TcpState::FIN_WAIT_1 ||
        g_tcpState == TcpState::FIN_WAIT_2 ||
        g_tcpState == TcpState::CLOSE_WAIT ||
        g_tcpState == TcpState::LAST_ACK ||
        g_tcpState == TcpState::TIME_WAIT) {
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
}

void TcpHandleAck(uint8_t an) {
    uint8_t synAck = (uint8_t)(g_tcpIss + 1);

    if (g_tcpState == TcpState::SYN_SENT) {
        if (an == synAck) {
            g_tcpSndUnaOff = 0;
            g_tcpState = TcpState::ESTABLISHED;
            g_tcpMyTurn = true;
            g_tcpCtrl = TcpControlPending();
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        }
        return;
    }

    if (g_tcpState == TcpState::SYN_RCVD) {
        if (an == synAck) {
            g_tcpSndUnaOff = 0;
            g_tcpState = TcpState::ESTABLISHED;
            g_tcpMyTurn = false;
            g_tcpCtrl = TcpControlPending();
        }
        return;
    }

    if (g_tcpState == TcpState::FIN_WAIT_1 && g_tcpFinSent &&
        an == (uint8_t)(g_tcpFinSeq + 1)) {
        g_tcpState = TcpState::FIN_WAIT_2;
        g_tcpCtrl = TcpControlPending();
        return;
    }

    if (g_tcpState == TcpState::LAST_ACK && g_tcpFinSent &&
        an == (uint8_t)(g_tcpFinSeq + 1)) {
        g_tcpState = TcpState::CLOSED;
        g_tcpCtrl = TcpControlPending();
        g_tcpFinSent = false;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpMyTurn = false;
        g_tcpFlushRequested = false;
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
        g_tcpState == TcpState::FIN_WAIT_2 ||
        g_tcpState == TcpState::CLOSE_WAIT) {
        TcpAckData(an);
    }
}

void TcpDeliverData(const vector<uint8_t>& data, size_t len) {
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

        if (g_tcpState == TcpState::ESTABLISHED) {
            // В ESTABLISHED пустой ACK не отправляем: AN уйдёт вместе с нашими данными.
            g_tcpMyTurn = true;
        }
        else if (g_tcpState == TcpState::FIN_WAIT_1 ||
            g_tcpState == TcpState::FIN_WAIT_2) {
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        }
    }
    else if (distance > 0 && distance < 128) {
        bool exists = false;
        size_t rxBufferedBytes = 0;
        for (const auto& item : g_tcpRxBuffer) {
            rxBufferedBytes += item.second.size();
            if (item.first == f.sn) { exists = true; }
        }
        if (!exists && rxBufferedBytes + len <= TCP_RX_BUFFER_MAX) {
            vector<uint8_t> part(f.data.begin(), f.data.begin() + len);
            g_tcpRxBuffer.push_back(make_pair(f.sn, part));
        }
        if (g_tcpState == TcpState::FIN_WAIT_1 ||
            g_tcpState == TcpState::FIN_WAIT_2) {
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        }
    }
    else {
        // Старый (уже принятый) сегмент: если наш DATA+ACK потерялся — переотправляем его.
        if (!g_tcpOutstanding.empty()) {
            TcpRetransmitFirst(false);
        }
        else if (g_tcpState == TcpState::FIN_WAIT_1 ||
            g_tcpState == TcpState::FIN_WAIT_2) {
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        }
    }
}

void TcpHandleFin(const TcpRxFrame& f) {
    if (g_tcpState == TcpState::ESTABLISHED) {
        if (f.sn != g_tcpRcvNxt) {
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
            return;
        }
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + 1);
        if (g_tcpTxBuffer.empty() && g_tcpOutstanding.empty()) {
            // Отправляем один объединённый сегмент FIN+ACK и переходим в LAST_ACK.
            TcpSendFin();
            g_tcpState = TcpState::LAST_ACK;
        }
        else {
            // Свои данные ещё не доотправлены: подтверждаем FIN и закрываем после досылки.
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
            g_tcpState = TcpState::CLOSE_WAIT;
            g_tcpCloseRequested = true;
        }
    }
    else if (g_tcpState == TcpState::FIN_WAIT_1 ||
        g_tcpState == TcpState::FIN_WAIT_2) {
        if (f.sn != g_tcpRcvNxt) {
            TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
            return;
        }
        g_tcpRcvNxt = (uint8_t)(g_tcpRcvNxt + 1);
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
        if (g_tcpState == TcpState::FIN_WAIT_1) {
            g_tcpState = TcpState::CLOSING;
        }
        else {
            g_tcpState = TcpState::TIME_WAIT;
            g_tcpTimeWaitTick = GetTickCount();
        }
    }
    else if (g_tcpState == TcpState::TIME_WAIT) {
        g_tcpTimeWaitTick = GetTickCount();
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
    else if (g_tcpState == TcpState::LAST_ACK) {
        // Повторный FIN от клиента означает, что наш FIN+ACK не дошёл:
        // переотправляем FIN+ACK с тем же g_tcpFinSeq и перезапускаем RTO.
        TcpSendControl(TCP_FLAG_FIN | TCP_FLAG_ACK, g_tcpFinSeq, g_tcpRcvNxt, true);
    }
    else if (g_tcpState == TcpState::CLOSE_WAIT ||
        g_tcpState == TcpState::CLOSING) {
        // Повторный/запоздалый FIN: только подтверждаем.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), g_tcpRcvNxt, false);
    }
    else if (g_tcpState == TcpState::CLOSED ||
        g_tcpState == TcpState::LISTEN ||
        g_tcpState == TcpState::SYN_SENT) {
        // Запоздалый повтор FIN от узла в LAST_ACK после нашего выхода в CLOSED.
        TcpSendControl(TCP_FLAG_ACK, TcpCurrentSendSeq(), (uint8_t)(f.sn + 1), false);
    }
}

// ============================================================================
// ПОДПРОГРАММА TCP-ПРОЦЕССА
// ============================================================================
void TcpProcess() {
    if (!g_bTcpEnabled.load() || hSerial == INVALID_HANDLE_VALUE) return;

    // Дозаполняем буфер передачи (до 256 Б) из окна ввода по мере освобождения места.
    TcpFeedTxBufferFromInput();

    // 1. Приём и обработка разобранных кадров.
    vector<TcpRxFrame> incoming;
    {
        lock_guard<mutex> lock(g_tcpRxMutex);
        incoming.swap(g_tcpRxQueue);
    }

    for (const auto& frame : incoming) {
        if ((frame.flags & TCP_FLAG_SYN) != 0) TcpHandleSyn(frame);
        if ((frame.flags & TCP_FLAG_ACK) != 0) TcpHandleAck(frame.an);
        if ((frame.flags & TCP_FLAG_SYN) == 0) TcpHandleData(frame);
        if ((frame.flags & TCP_FLAG_FIN) != 0) TcpHandleFin(frame);
    }

    // Время снимаем заново после обработки входящих кадров: обработчики
    // могли обновить lastTick (TcpAckData, TcpSendControl) уже после старта.
    DWORD now = GetTickCount();

    // 2. Завершение TIME_WAIT и автопереподключение при наличии оставшихся данных.
    if (g_tcpState == TcpState::TIME_WAIT &&
        TcpElapsed(now, g_tcpTimeWaitTick, TCP_TIME_WAIT_MS)) {
        bool reconnect = g_tcpAutoReconnect;
        g_tcpState = TcpState::CLOSED;
        g_tcpFinSent = false;
        g_tcpCloseRequested = false;
        g_tcpAutoReconnect = false;
        g_tcpCwnd = TCP_INITIAL_CWND;
        g_tcpMyTurn = false;
        g_tcpFlushRequested = false;
        if (reconnect) {
            TcpFeedTxBufferFromInput();
            TcpStartConnect(true);
            return;
        }
    }

    // 3. Повтор управляющего сегмента (SYN, SYN+ACK, FIN).
    now = GetTickCount();
    if (g_tcpCtrl.active && TcpElapsed(now, g_tcpCtrl.lastTick, TCP_RTO_MS)) {
        g_tcpCtrl.lastTick = now;

        uint8_t ctrlAn = g_tcpCtrl.an;
        if ((g_tcpCtrl.flags & TCP_FLAG_FIN) != 0) ctrlAn = g_tcpRcvNxt;
        uint16_t len = 0;
        PreparedFrame pf = BuildTcpFrame(g_tcpCtrl.sn, ctrlAn,
            g_tcpCtrl.flags, NULL, 0, len);
        SpdAction action = EmulateSpdNondeterminism(false);
        if (action != SpdAction::Lose) {
            SendTcpPreparedFrame(pf, g_tcpCtrl.sn, ctrlAn,
                g_tcpCtrl.flags, len);
        }
    }

    // 4. Повторная передача данных по таймеру RTO (только при вкл. СПД).
    now = GetTickCount();
    if (g_bSpdEmulation.load() && !g_tcpOutstanding.empty()) {
        TcpOutstanding& first = g_tcpOutstanding.front();
        if (TcpElapsed(now, first.lastTick, TCP_DATA_RTO_MS)) {
            TcpRetransmitFirst(true);
        }
    }

    // 5. Отправка одного нового сегмента (данные передаются «маятником»).
    // Slow Start задаёт размер полезной нагрузки сегмента (cwnd, байт):
    // 16 -> 32 -> 64 -> 127. Подтверждение (AN) отправляется только вместе
    // с исходящими данными. В пределах одного соединения отправляется не более
    // TCP_MAX_SESSION_DATA = 254 Б (1 SYN + 254 данных + 1 FIN = 256 значений).
    // Только событие Swap отправляет пару B, затем A без доп. розыгрыша потерь.
    size_t sessionBudget = (g_tcpSndNxtOff < TCP_MAX_SESSION_DATA)
        ? (size_t)(TCP_MAX_SESSION_DATA - g_tcpSndNxtOff) : 0;
    size_t sentUnacked = (size_t)(g_tcpSndNxtOff - g_tcpSndUnaOff);
    size_t unsent = g_tcpTxBuffer.size() > sentUnacked
        ? g_tcpTxBuffer.size() - sentUnacked : 0;
    size_t allowedUnsent = min(unsent, sessionBudget);
    bool turnAllowed = g_tcpMyTurn || (g_tcpState == TcpState::CLOSE_WAIT);
    bool canSend = g_tcpCloseRequested ||
        g_tcpFlushRequested ||
        allowedUnsent >= (size_t)g_tcpCwnd ||
        (sessionBudget > 0 && allowedUnsent == sessionBudget);

    if ((g_tcpState == TcpState::ESTABLISHED ||
        g_tcpState == TcpState::CLOSE_WAIT) &&
        turnAllowed &&
        g_tcpOutstanding.empty() &&
        allowedUnsent > 0 && canSend) {

        g_tcpMyTurn = false;
        g_tcpFlushRequested = false;

        size_t index = (size_t)(g_tcpSndNxtOff - g_tcpSndUnaOff);
        size_t len = TcpChooseSegmentLen(allowedUnsent);
        uint64_t offset = g_tcpSndNxtOff;
        uint8_t sn = TcpSeqForOffset(offset);
        uint8_t an = g_tcpRcvNxt;

        uint16_t actualLen = 0;
        PreparedFrame pf = BuildTcpFrame(sn, an, TCP_FLAG_ACK,
            &g_tcpTxBuffer[index], len, actualLen);

        SpdAction action = EmulateSpdNondeterminism();

        if (action == SpdAction::Lose) {
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len));
            g_tcpSndNxtOff += len;
            g_tcpTailMode = true;
        }
        else if (action == SpdAction::Swap &&
            allowedUnsent > len &&
            len < TCP_MAX_SEGMENT_DATA) {
            // Перепутывание двух сегментов: сначала B, затем A (len + len2 <= 127).
            // Дополнительный розыгрыш потерь для B и A не выполняется.
            size_t index2 = index + len;
            size_t maxLen2 = min(allowedUnsent - len, TCP_MAX_SEGMENT_DATA - len);
            size_t len2 = TcpChooseSegmentLen(maxLen2);
            uint16_t actualLen2 = 0;
            uint8_t sn2 = TcpSeqForOffset(offset + len);
            PreparedFrame pf2 = BuildTcpFrame(sn2, an, TCP_FLAG_ACK,
                &g_tcpTxBuffer[index2], len2, actualLen2);

            SendTcpPreparedFrame(pf2, sn2, an, TCP_FLAG_ACK, actualLen2);
            TcpAddOutstanding(offset + len, (uint16_t)len2,
                TcpSeqForOffset(offset + len + len2));

            SendTcpPreparedFrame(pf, sn, an, TCP_FLAG_ACK, actualLen);
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len));

            g_tcpSndNxtOff += len + len2;
            g_tcpTailMode = true;
        }
        else {
            SendTcpPreparedFrame(pf, sn, an, TCP_FLAG_ACK, actualLen);
            TcpAddOutstanding(offset, (uint16_t)len,
                TcpSeqForOffset(offset + len));
            g_tcpSndNxtOff += len;
            g_tcpTailMode = true;
        }
    }

    // 5.5. Исчерпана 256-значная нумерация соединения (254 Б данных + SYN + FIN):
    // автоматически закрываем соединение и после TIME_WAIT открываем новое.
    if (g_tcpState == TcpState::ESTABLISHED &&
        !g_tcpCloseRequested && !g_tcpFinSent &&
        g_tcpOutstanding.empty() &&
        g_tcpSndUnaOff >= TCP_MAX_SESSION_DATA) {
        g_tcpCloseRequested = true;
        g_tcpAutoReconnect = true;
    }

    // 6. Закрытие соединения: FIN отправляется после подтверждения данных сессии
    // (либо при исчерпании 254 байт данных соединения).
    bool sessionLimitReached = (g_tcpSndUnaOff >= TCP_MAX_SESSION_DATA);
    bool readyToFin = g_tcpOutstanding.empty() &&
        (g_tcpTxBuffer.empty() || sessionLimitReached);
    if (g_tcpCloseRequested && !g_tcpFinSent &&
        (g_tcpState == TcpState::ESTABLISHED || g_tcpState == TcpState::CLOSE_WAIT) &&
        readyToFin) {
        TcpSendFin();
        g_tcpState = (g_tcpState == TcpState::CLOSE_WAIT)
            ? TcpState::LAST_ACK : TcpState::FIN_WAIT_1;
    }
}

// ============================================================================
// УПРАВЛЕНИЕ TCP-СОЕДИНЕНИЕМ ИЗ ИНТЕРФЕЙСА
// ============================================================================
void TcpStartConnect(bool autoReconnect) {
    if (!g_bTcpEnabled.load()) return;
    if (hSerial == INVALID_HANDLE_VALUE) {
        if (!autoReconnect) {
            MessageBoxW(hWndMain, L"Сначала выберите и откройте COM-порт.",
                L"TCP", MB_ICONWARNING | MB_OK);
        }
        return;
    }
    if (g_tcpState != TcpState::LISTEN && g_tcpState != TcpState::CLOSED) {
        return;
    }

    TcpResetProtocol(false);
    if (autoReconnect && !g_tcpTxBuffer.empty()) {
        g_tcpTailMode = true;
        g_tcpFlushRequested = (g_tcpTxBuffer.size() < (size_t)TCP_INITIAL_CWND);
    }
    g_tcpState = TcpState::SYN_SENT;
    TcpSendControl(TCP_FLAG_SYN, g_tcpIss, 0, true);
}

void TcpRequestClose() {
    if (!g_bTcpEnabled.load()) return;

    g_tcpAutoReconnect = false;
    if (g_tcpState == TcpState::ESTABLISHED ||
        g_tcpState == TcpState::CLOSE_WAIT) {
        g_tcpCloseRequested = true;
    }
    else {
        TcpResetProtocol(true);
    }
}

// Согласование доступности элементов управления: при включённом TCP
// эмуляция ошибок и CSMA/CD запрещены, эмуляция СПД разрешена.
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
        wstring portName = L"COM" + to_wstring(i);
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
                        int num = stoi(portStr.substr(3));
                        if (find(ports.begin(), ports.end(), num) == ports.end()) {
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

    wstring portName = L"\\\\.\\COM" + to_wstring(portNumber);
    hSerial = CreateFileW(portName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);

    if (hSerial == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        wstring msg = L"Не удалось открыть " + portName + L"\n";
        if (err == ERROR_FILE_NOT_FOUND) msg += L"Причина: Порт отсутствует в системе.";
        else if (err == ERROR_ACCESS_DENIED) msg += L"Причина: Порт уже занят другой программой.";
        else msg += L"Код ошибки: " + to_wstring(err);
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
                auto it = search(rxBuffer.begin(), rxBuffer.end(), flagStr.begin(), flagStr.end());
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
                    if (corrPos == -2) {
                        // Неисправимая ошибка CRC — кадр отбрасывается.
                        continue;
                    }
                    if (corrPos >= 0) {
                        g_correctedCount++;
                    }

                    const char* pData = reinterpret_cast<const char*>(dataField.data());
                    size_t textLen = 0;
                    while (textLen < DATA_BYTES_LEN && pData[textLen] != '\0') {
                        textLen++;
                    }

                    if (g_bTcpEnabled.load()) {
                        // В режиме TCP данные не выдаются напрямую: после разбора
                        // кадра они помещаются в очередь TCP-процесса.
                        // Достаточно 286 байт: поля TCP находятся в 283..285,
                        // даже если из-за бит-стаффинга потерян последний байт.
                        if (rawBody.size() >= TCP_FIELDS_MIN_BODY) {
                            TcpRxFrame frame;
                            frame.sn = rawBody[281 + 2 + RES_SN_OFFSET];
                            frame.an = rawBody[281 + 2 + RES_AN_OFFSET];
                            frame.flags = rawBody[281 + 2 + RES_FLAGS_OFFSET];
                            frame.data = dataField;
                            {
                                lock_guard<mutex> lock(g_tcpRxMutex);
                                g_tcpRxQueue.push_back(frame);
                            }
                        }
                    }
                    else if (textLen > 0) {
                        AppendTextToOutput(string(pData, textLen));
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
    cf.yHeight = 165;
    wcscpy_s(cf.szFaceName, L"Consolas");
}

void AppendFormattedHexByte(uint8_t b, bool isModified, bool addComma) {
    CHARFORMAT2W cf;
    ApplyMonoFormat(cf);
    cf.dwMask |= CFM_UNDERLINE | CFM_COLOR | CFM_BOLD;
    cf.crTextColor = isModified ? RGB(180, 0, 0) : RGB(0, 0, 0);
    cf.dwEffects = isModified ? (CFE_UNDERLINE | CFE_BOLD) : 0;

    wstringstream ss;
    ss << uppercase << hex << setw(2) << setfill(L'0') << (int)b << L"h";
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

    const uint8_t flagBytes[] = { '4', '5', '0', '5', '0', '1', '-', '3' };
    for (int i = 0; i < 8; ++i) {
        AppendFormattedHexByte(flagBytes[i], false, (i < 7));
    }
    AppendFieldSeparator();

    uint8_t timestamp = (frameBody.size() > 0) ? frameBody[0] : 0;
    bool modtimestamp = (modifiedMask.size() > 0) ? modifiedMask[0] : false;
    AppendFormattedHexByte(timestamp, modtimestamp, false);
    AppendFieldSeparator();

    uint8_t type = (frameBody.size() > 1) ? frameBody[1] : 0;
    bool modType = (modifiedMask.size() > 1) ? modifiedMask[1] : false;
    AppendFormattedHexByte(type, modType, false);
    AppendFieldSeparator();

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
// НЕБЛОКИРУЮЩАЯ ПАУЗА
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

    CalculateCyclicFCS(dataField, pf.fcs0, pf.fcs1);

    pf.rawBody.reserve(BODY_BYTES_LEN);
    pf.rawBody.push_back(0x00);
    pf.rawBody.push_back(0x01);
    pf.rawBody.insert(pf.rawBody.end(), dataField.begin(), dataField.end());
    pf.rawBody.push_back(pf.fcs0);
    pf.rawBody.push_back(pf.fcs1);
    for (size_t i = 0; i < RESERVED_BYTES_LEN; ++i) {
        pf.rawBody.push_back(0x00);
    }

    pf.rawMask.assign(pf.rawBody.size(), false);

    BitStuff(pf.rawBody, pf.stuffedBody, pf.stuffedMask);
    pf.stuffedBody.resize(BODY_BYTES_LEN, 0x00);
    pf.stuffedMask.resize(BODY_BYTES_LEN, false);

    pf.transmittedBody = pf.stuffedBody;
    pf.hadBitError = EmulateDataError(pf.transmittedBody, pf.chunkLen, pf.errorMask, pf.errByteIdx, pf.errBitIdx);

    return pf;
}

void SendBurstFrames(const vector<string>& chunks) {
    if (hSerial == INVALID_HANDLE_VALUE || chunks.empty()) return;
    if (g_bIsSending.exchange(true)) return;

    static mt19937 rng((unsigned int)time(NULL) ^ (unsigned int)GetTickCount());
    uniform_int_distribution<int> probDist(0, 99);

    size_t idx = 0;
    while (idx < chunks.size()) {
        // Формируем пачку до BURST_LIMIT_FRAMES кадров
        vector<PreparedFrame> burst;
        while (burst.size() < (size_t)BURST_LIMIT_FRAMES && idx < chunks.size()) {
            PreparedFrame pf = BuildPreparedFrame(chunks[idx]);
            burst.push_back(pf);
            idx++;
        }

        g_burstCount++;

        SetWindowTextW(hRichStatus, L"");
        PrintStatusHeaderOnce();
        AppendStatusText(L"Коллизии (CSMA/CD): ", RGB(150, 20, 20), true);

        bool anyFrameSent = false;
        bool anyFrameAborted = false;

        // Передача каждого кадра пачки по алгоритму блок-схемы
        for (size_t fIdx = 0; fIdx < burst.size(); ++fIdx) {
            // 1. Обнулить счетчик попыток
            int n = 0;
            bool frameSent = false;
            bool frameAborted = false;

            // В пакетном режиме (fIdx > 0 при включённой эмуляции) пропускаем проверку занятости канала
            bool isBurstContinuation = g_bCsmaCdEmulation.load() && (fIdx > 0);

            while (true) {
                // 2. Пакетный режим? -> если нет, проверяем "Канал свободен?"
                if (g_bCsmaCdEmulation.load() && !isBurstContinuation) {
                    int busyWaits = 0;
                    while (probDist(rng) < CSMA_BUSY_PROBABILITY) { // "Канал свободен?" -> нет
                        busyWaits++;
                        NonBlockingSleep(30);
                        if (busyWaits >= 10) break;
                    }
                }
                isBurstContinuation = false;

                // 3. Выждать окно коллизий перед проверкой столкновения
                NonBlockingSleep(CSMA_SLOT_TIME_MS);

                // 4. Коллизия обнаружена?
                bool collisionDetected = g_bCsmaCdEmulation.load() && (probDist(rng) < CSMA_COLLISION_PROB);

                if (!collisionDetected) {
                    // Коллизии нет (либо штатно, либо после обычной коллизии и Backoff) -> отправляем кадр
                    const auto& pf = burst[fIdx];
                    vector<uint8_t> fullPacket;
                    fullPacket.reserve(FRAME_TOTAL_LEN);
                    fullPacket.insert(fullPacket.end(), "450501-3", "450501-3" + FLAG_BYTES_LEN);
                    fullPacket.insert(fullPacket.end(), pf.transmittedBody.begin(), pf.transmittedBody.end());

                    DWORD written = 0;
                    WriteFile(hSerial, fullPacket.data(), (DWORD)fullPacket.size(), &written, NULL);

                    g_txCount += FRAME_TOTAL_LEN;
                    g_frameCount++;
                    frameSent = true;
                    break;
                }

                // "да" -> Передать jam-сигнал, выждать окно коллизий
                NonBlockingSleep(CSMA_SLOT_TIME_MS);

                // Инкрементировать счетчик попыток
                n++;
                g_collisionCount++;

                // Коллизия поздняя? (сбой на 2-м или 3-м кадре пачки)
                bool isLateCollision = (burst.size() > 1) && (fIdx > 0);
                if (isLateCollision) {
                    g_lateCollCount++;
                    AppendStatusText(L"*(поздн.) ", RGB(210, 0, 0), true);
                    frameAborted = true;
                    break; // Поздняя коллизия -> кадр не отправляется
                }

                AppendStatusText(L"* ", RGB(210, 0, 0), true);

                // Попыток слишком много?
                if (n >= CSMA_MAX_RETRIES) {
                    frameAborted = true;
                    break; // Лимит 16 попыток -> ошибка
                }

                // Обычная коллизия: вычислить и выждать случайную задержку (Backoff)
                int k = min(n, 10);
                int maxR = (1 << k) - 1;
                uniform_int_distribution<int> rDist(0, maxR);
                int r = rDist(rng);
                DWORD backoffMs = (DWORD)r * CSMA_SLOT_TIME_MS;

                NonBlockingSleep(backoffMs);
                // Возврат к проверке "Канал свободен?" для повторной попытки
            }

            if (frameSent) {
                anyFrameSent = true;
                if (fIdx + 1 < burst.size()) {
                    NonBlockingSleep(10); // Межкадровый интервал внутри пачки
                }
            }
            else if (frameAborted) {
                anyFrameAborted = true;
            }
        }

        const PreparedFrame& lastFrame = burst.back();
        AppendStatusFormatted(L" \r\nДо стаффинга:    ", lastFrame.rawBody, lastFrame.chunkLen, lastFrame.rawMask);
        AppendStatusFormatted(L"После стаффинга: ", lastFrame.stuffedBody, lastFrame.chunkLen, lastFrame.stuffedMask);
        AppendStatusFormatted(L"После ошибки:    ", lastFrame.transmittedBody, lastFrame.chunkLen, lastFrame.errorMask);
    }

    g_bIsSending = false;
}

void TcpFeedTxBufferFromInput() {
    if (!g_bTcpEnabled.load() || hSerial == INVALID_HANDLE_VALUE || hEditInput == NULL) return;
    if (g_tcpTxBuffer.size() >= TCP_TX_BUFFER_MAX) return;

    int totalLen = GetWindowTextLengthW(hEditInput);
    if (totalLen < g_unsentStartPos) {
        g_unsentStartPos = totalLen;
        return;
    }
    if (totalLen <= g_unsentStartPos) return;

    vector<wchar_t> wbuf(totalLen + 1, 0);
    GetWindowTextW(hEditInput, wbuf.data(), totalLen + 1);

    int pos = g_unsentStartPos;
    while (pos < totalLen && g_tcpTxBuffer.size() < TCP_TX_BUFFER_MAX) {
        // Сохраняем суррогатную пару целиком, если встретится.
        int step = 1;
        if (wbuf[pos] >= 0xD800 && wbuf[pos] <= 0xDBFF && pos + 1 < totalLen) {
            step = 2;
        }
        char chBuf[8] = { 0 };
        int bLen = WideCharToMultiByte(CP_ACP, 0, &wbuf[pos], step, chBuf, sizeof(chBuf), NULL, NULL);
        if (bLen <= 0) {
            pos += step;
            continue;
        }
        if (g_tcpTxBuffer.size() + (size_t)bLen > TCP_TX_BUFFER_MAX) {
            break;
        }
        for (int i = 0; i < bLen; ++i) {
            g_tcpTxBuffer.push_back((uint8_t)chBuf[i]);
        }
        pos += step;
    }
    g_unsentStartPos = pos;
}

void CheckAndAutoSend(HWND hWnd) {
    if (hSerial == INVALID_HANDLE_VALUE) return;
    if (!g_bTcpEnabled.load() && g_bIsSending.load()) return;

    // В режиме TCP введённые байты сначала попадают в буфер передачи (до 256 Б).
    if (g_bTcpEnabled.load()) {
        TcpFeedTxBufferFromInput();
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
                CheckAndAutoSend(hWnd);
                if (!g_tcpTxBuffer.empty()) g_tcpFlushRequested = true;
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
                wstring name = L"COM-порт: COM" + to_wstring(p);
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

        hStaticHint = CreateWindowW(L"STATIC", L"",
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hStaticHint, WM_SETFONT, (WPARAM)hFont, TRUE);

        hGroupStatus = CreateWindowW(L"BUTTON", L"2. Окно состояния (TCP-соединение и структура кадра)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticStatus = CreateWindowW(L"STATIC", L"Статус: Выберите COM-порт в окне управления...",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hWnd, (HMENU)IDC_STATIC_STATUS, NULL, NULL);
        SendMessageW(hStaticStatus, WM_SETFONT, (WPARAM)hFont, TRUE);

        hStaticTcpHint = CreateWindowW(L"STATIC",
            L"Поля TCP-сегментов: SN, AN, SYN, ACK, FIN (hex; сегменты разделены пробелами)",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hWnd, (HMENU)IDC_STATIC_TCP_HINT, NULL, NULL);
        SendMessageW(hStaticTcpHint, WM_SETFONT, (WPARAM)hFont, TRUE);

        hRichTcp = CreateWindowExW(WS_EX_CLIENTEDGE, L"RichEdit20W", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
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

        hGroupInput = CreateWindowW(L"BUTTON", L"3. Окно ввода сообщений",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupInput, WM_SETFONT, (WPARAM)hFont, TRUE);

        hEditInput = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN,
            0, 0, 0, 0, hWnd, (HMENU)IDC_EDIT_INPUT, NULL, NULL);
        SendMessageW(hEditInput, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hEditInput, EM_SETLIMITTEXT, 0, 0);
        origEditProc = (WNDPROC)SetWindowLongPtrW(hEditInput, GWLP_WNDPROC, (LONG_PTR)EditSubclassProc);

        hGroupOutput = CreateWindowW(L"BUTTON", L"4. Окно вывода сообщений (Принятые данные)",
            WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 0, 0, 0, 0, hWnd, NULL, NULL, NULL);
        SendMessageW(hGroupOutput, WM_SETFONT, (WPARAM)hFont, TRUE);

        hEditOutput = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
            0, 0, 0, 0, hWnd, (HMENU)IDC_EDIT_OUTPUT, NULL, NULL);
        SendMessageW(hEditOutput, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(hEditOutput, EM_SETLIMITTEXT, 0, 0);

        SetFocus(hEditInput);
        TcpResetProtocol(true);
        UpdateTcpControlState();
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
            MoveWindow(hGroupControl, margin, margin, colW, topH, TRUE);
            int comboW = (colW - 36) / 2;
            MoveWindow(hComboPort, margin + 12, margin + 24, comboW, 200, TRUE);
            MoveWindow(hComboStopBits, margin + 24 + comboW, margin + 24, comboW, 200, TRUE);
            MoveWindow(hCheckTcp, margin + 12, margin + 50, colW - 24, 18, TRUE);
            MoveWindow(hCheckSpd, margin + 12, margin + 69, colW - 24, 18, TRUE);
            MoveWindow(hCheckError, margin + 12, margin + 88, colW - 24, 18, TRUE);
            MoveWindow(hCheckCsma, margin + 12, margin + 107, colW - 24, 18, TRUE);
            MoveWindow(hBtnConnect, margin + 12, margin + 128, 150, 22, TRUE);
            MoveWindow(hBtnDisconnect, margin + 174, margin + 128, 150, 22, TRUE);
            MoveWindow(hStaticHint, margin + 12, margin + 153, colW - 24, 26, TRUE);

            MoveWindow(hGroupStatus, margin + colW + gap, margin, colW, topH, TRUE);
            MoveWindow(hStaticStatus, margin + colW + gap + 12, margin + 20, colW - 24, 18, TRUE);
            MoveWindow(hStaticTcpHint, margin + colW + gap + 12, margin + 39, colW - 24, 16, TRUE);
            MoveWindow(hRichTcp, margin + colW + gap + 10, margin + 56, colW - 20, 44, TRUE);
            MoveWindow(hRichStatus, margin + colW + gap + 10, margin + 102, colW - 20, topH - 112, TRUE);

            MoveWindow(hGroupInput, margin, margin + topH + gap, colW, botH, TRUE);
            MoveWindow(hEditInput, margin + 10, margin + topH + gap + 25, colW - 20, botH - 35, TRUE);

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
            if (g_bTcpEnabled.load()) break;
            LRESULT checked = SendMessageW(hCheckError, BM_GETCHECK, 0, 0);
            g_bErrorEmulation = (checked == BST_CHECKED);
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_CSMA && wmEvent == BN_CLICKED) {
            if (g_bTcpEnabled.load()) break;
            LRESULT checked = SendMessageW(hCheckCsma, BM_GETCHECK, 0, 0);
            g_bCsmaCdEmulation = (checked == BST_CHECKED);
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_TCP && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckTcp, BM_GETCHECK, 0, 0);
            bool newTcp = (checked == BST_CHECKED);
            if (!newTcp) {
                g_tcpAutoReconnect = false;
                // При отключении TCP активное соединение закрывается через FIN.
                if (g_tcpState == TcpState::ESTABLISHED ||
                    g_tcpState == TcpState::CLOSE_WAIT) {
                    TcpSendFin(true); // без эмуляции потерь: ретрансмит уже отключается
                }
                TcpResetProtocol(false);
                g_tcpTxBuffer.clear();
            }
            else {
                TcpResetProtocol(true);
            }
            g_bTcpEnabled = newTcp;
            UpdateTcpControlState();
            SetFocus(hEditInput);
        }
        else if (wmId == IDC_CHECK_SPD && wmEvent == BN_CLICKED) {
            LRESULT checked = SendMessageW(hCheckSpd, BM_GETCHECK, 0, 0);
            g_bSpdEmulation = (checked == BST_CHECKED);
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
                statusText = L"Передано: " + to_wstring(g_txCount.load());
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
        if (g_bTcpEnabled.load() && hSerial != INVALID_HANDLE_VALUE &&
            (g_tcpState == TcpState::ESTABLISHED || g_tcpState == TcpState::CLOSE_WAIT)) {
            TcpSendFin(true);
            Sleep(100);
        }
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
        L"ОсКС — Лабораторная работа №6 (TCP, Slow Start, вариант 3)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1020, 700,
        NULL, NULL, hInstance, NULL
    );

    if (!hWndMain) return 0;

    ShowWindow(hWndMain, nCmdShow);
    UpdateWindow(hWndMain);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}