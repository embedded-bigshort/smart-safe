// 열고 닫는 시간 — 설명은 include/timing.h
#include <Arduino.h>
#include <Preferences.h>
#include "config.h"       // 기본값 WINDOW_TIMEOUT_MS · SOLENOID_PULSE_MS
#include "timing.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

static_assert(WINDOW_TIMEOUT_MS >= TIMES_WIN_MIN_MS && WINDOW_TIMEOUT_MS <= TIMES_WIN_MAX_MS && WINDOW_TIMEOUT_MS % TIMES_STEP_MS == 0,
              "기본 열 수 있는 시간이 웹에서 받는 범위 밖");
static_assert(SOLENOID_PULSE_MS >= TIMES_SOL_MIN_MS && SOLENOID_PULSE_MS <= TIMES_SOL_MAX_MS && SOLENOID_PULSE_MS % TIMES_STEP_MS == 0,
              "기본 걸쇠 푸는 시간이 웹에서 받는 범위 밖");

unsigned long tWindowMs = WINDOW_TIMEOUT_MS;
unsigned long tSolMs = SOLENOID_PULSE_MS;

static bool inRange(unsigned long v, unsigned long lo, unsigned long hi) {
    return v >= lo && v <= hi && v % TIMES_STEP_MS == 0;
}

bool timesValid(unsigned long winMs, unsigned long solMs) {
    return inRange(winMs, TIMES_WIN_MIN_MS, TIMES_WIN_MAX_MS) && inRange(solMs, TIMES_SOL_MIN_MS, TIMES_SOL_MAX_MS);
}

const char* timesSec(unsigned long ms, char* buf, size_t len) {
    if (ms % 1000) snprintf(buf, len, "%lu.%lu초", ms / 1000, (ms % 1000) / 100);
    else snprintf(buf, len, "%lu초", ms / 1000);
    return buf;
}

// 한 값 읽기 — 없으면 기본값, 범위 밖이면 기본값 + 한 줄 (조용히 고치지 않는다)
static unsigned long loadOne(Preferences& p, const char* key, unsigned long def, unsigned long lo, unsigned long hi, bool* saved) {
    if (!p.isKey(key)) return def;
    unsigned long v = p.getULong(key, def);
    char a[12], b[12], c[12];
    if (!inRange(v, lo, hi)) {
        Serial.printf("[시간] ⚠ NVS times/%s 값 %lu ms 가 범위(%s~%s · 0.5초 단위) 밖이라 기본값 %s 를 씁니다\n", key, v,
                      timesSec(lo, a, sizeof a), timesSec(hi, b, sizeof b), timesSec(def, c, sizeof c));
        return def;
    }
    if (v != def) *saved = true;
    return v;
}

void timesLoad() {
    Preferences p;
    bool saved = false;
    if (p.begin("times", true)) {   // 읽기 전용 — 이름공간이 아직 없으면 실패하고 기본값 그대로
        tWindowMs = loadOne(p, "win", WINDOW_TIMEOUT_MS, TIMES_WIN_MIN_MS, TIMES_WIN_MAX_MS, &saved);
        tSolMs = loadOne(p, "sol", SOLENOID_PULSE_MS, TIMES_SOL_MIN_MS, TIMES_SOL_MAX_MS, &saved);
        p.end();
    }
    char a[12], b[12];
    Serial.printf("[시간] 열 수 있는 시간 %s · 걸쇠 푸는 시간 %s (%s)\n", timesSec(tWindowMs, a, sizeof a), timesSec(tSolMs, b, sizeof b),
                  saved ? "웹에서 바꾼 값 — NVS times" : "기본값");
}

TimesResult timesSet(unsigned long winMs, unsigned long solMs) {
    if (!timesValid(winMs, solMs)) return TIMES_BAD;
    if (winMs == tWindowMs && solMs == tSolMs) return TIMES_SAME;
    Preferences p;
    if (!p.begin("times", false)) return TIMES_NVS_FAIL;
    bool ok = p.putULong("win", winMs) == sizeof(uint32_t) && p.putULong("sol", solMs) == sizeof(uint32_t);
    p.end();
    if (!ok) return TIMES_NVS_FAIL;   // 일부만 써졌어도 지금 값은 그대로 — 다음 부팅에 읽는 값은 위 timesLoad 가 범위를 다시 본다
    tWindowMs = winMs;
    tSolMs = solMs;
    return TIMES_SAVED;
}
