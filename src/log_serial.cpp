// 시리얼 기록 칸 — 설명은 include/log_serial.h
//   여러 태스크(금고 태스크·통신 태스크·esp-mqtt)가 동시에 찍어도 줄이 섞이지 않게 뮤텍스로 감싼다.
//   끊겨 있으면 LOG_QUEUE_DEPTH 줄까지 담아 두었다 붙으면 보낸다(부팅 직후 기록이 그래서 남는다). 칸이 차면 새 줄을 버리고 수만 센다.
#define LOG_SERIAL_IMPL
#include "log_serial.h"

TeeSerial logSerial(Serial);   // 진짜 하드웨어 시리얼(Serial)을 감싼다 — 위 #define 이 꺼져 있어 여기서는 진짜 Serial 이다

static const UBaseType_t LOG_QUEUE_DEPTH = 64;   // 300B × 64 ≈ 19KB — 40 이면 부팅 뒤 서버에 붙기 전 9줄이 넘쳤다 (2026-11-28 23:17 실측)
static QueueHandle_t     logQueue = NULL;
static SemaphoreHandle_t logLock  = NULL;
static char   logAcc[LOG_LINE_MAX];
static size_t logAccLen = 0;
static volatile uint32_t logDropped = 0;
static volatile bool     logPaused  = false;   // 무선 업로드 중 — 진행률 줄이 패킷마다 찍혀 칸을 채운다 (2026-11-29 00:12 실측: 958줄 넘침)

void logInit() {
    if (logQueue == NULL) logQueue = xQueueCreate(LOG_QUEUE_DEPTH, sizeof(LogLine));
    if (logLock == NULL) logLock = xSemaphoreCreateMutex();
}

// \r 이나 \n 에서 한 줄을 끝낸다 (무선 업로드 진행률은 \r 만 쓴다)
void logFeed(const char* p, size_t n) {
    if (logQueue == NULL || logLock == NULL || logPaused) return;
    if (xSemaphoreTake(logLock, pdMS_TO_TICKS(20)) != pdTRUE) {
        logDropped++;
        return;
    }
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c == '\r' || c == '\n') {
            if (logAccLen > 0) {
                LogLine ln;
                memcpy(ln.s, logAcc, logAccLen);
                ln.s[logAccLen] = '\0';
                if (xQueueSend(logQueue, &ln, 0) != pdTRUE) logDropped++;
                logAccLen = 0;
            }
            continue;
        }
        if (logAccLen < LOG_LINE_MAX - 1) logAcc[logAccLen++] = c;
    }
    xSemaphoreGive(logLock);
}

bool logTake(LogLine* out) {
    return logQueue != NULL && xQueueReceive(logQueue, out, 0) == pdTRUE;
}

uint32_t logDroppedTotal() {
    return logDropped;
}

void logSetPaused(bool paused) {
    logPaused = paused;
}
