// 솔레노이드 구동 · 5초 안전 상한 · 걸쇠 신호 OT 읽기 — 설명은 include/solenoid.h (main.cpp 에서 2026-11-30 옮김 · 동작은 그대로)
#include <Arduino.h>
#include "pins.h"       // PIN_SOLENOID · PIN_OT
#include "config.h"
#include "solenoid.h"
#include "timing.h"     // 웹에서 받는 걸쇠 푸는 시간 상한 — 안전 상한과 대조
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// ---------- 솔레노이드 구동 (Q1) ----------
// 상태 머신이 tSolMs(웹 «걸쇠 푸는 시간» · 기본 SOLENOID_PULSE_MS) 만큼만 켠다. 그와 따로, 어떤 길로 켜졌든 SOLENOID_MAX_ON_MS 를 넘기면 loop() 가 끈다(코일 과열을 막는 안전 상한).
static const unsigned long SOLENOID_MAX_ON_MS = 5000;  // 판매처 표기 통전 한도 10초 안쪽 (에이전트 판단)
static_assert(TIMES_SOL_MAX_MS < SOLENOID_MAX_ON_MS, "웹에서 받는 걸쇠 푸는 시간 상한은 안전 상한보다 짧아야 한다 (include/timing.h)");
unsigned long solenoidOnAt = 0;    // 켠 시각 — 0 = 꺼짐
bool otSeenRetracted = false;      // 이번 통전 동안 OT 가 0 → 1(걸쇠 들어감)로 바뀐 적이 있는가
static unsigned long otRetractedAfterMs = 0;
static int otAtSolenoidOn = -1;           // 켤 때의 OT — 이미 1 이었으면 바뀜으로는 확인할 수 없다
int otStable = -1, otRaw = -1;     // 걸쇠 신호 OT (아래 otPoll 이 쓴다)
unsigned long otRawSince = 0;
uint32_t otFlipTotal = 0;          // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)

void solenoidOn() {
    digitalWrite(PIN_SOLENOID, HIGH);
    solenoidOnAt = millis();
    if (solenoidOnAt == 0) solenoidOnAt = 1;
    otSeenRetracted = false;
    otAtSolenoidOn = otStable;
    Serial.printf("[솔레노이드] 통전 시작 (IO33 HIGH) — 직전 OT=%d\n", otStable);
}

// 끄면서 이번 통전에서 걸쇠가 실제로 들어갔는지(OT=1)를 남긴다 — 이미 꺼져 있었으면 아무것도 적지 않는다
void solenoidOff(const char* why) {
    digitalWrite(PIN_SOLENOID, LOW);
    if (solenoidOnAt == 0) return;
    unsigned long ms = millis() - solenoidOnAt;
    solenoidOnAt = 0;
    if (otSeenRetracted) {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 걸쇠 들어감 확인 (OT=1, 통전 %lu ms 뒤)\n", why, ms, otRetractedAfterMs);
    } else if (otAtSolenoidOn == 1) {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 켜기 전부터 OT=1 이라 걸쇠가 들어갔는지 확인 못 함\n", why, ms);
    } else {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 경고: 통전 중 OT 가 1 이 안 됨, 걸쇠가 안 들어갔을 수 있음 (12V·Q1·솔레노이드 선 확인)\n", why, ms);
    }
}

void solenoidGuard() {
    if (solenoidOnAt != 0 && millis() - solenoidOnAt >= SOLENOID_MAX_ON_MS) solenoidOff("안전 상한");
}

// ---------- 걸쇠 신호 OT (IO35) — 바뀔 때만 기록 ----------
static const unsigned long OT_DEBOUNCE_MS = 30;  // 시험 스케치와 같은 흔들림 거르기

void otPoll() {
    int v = digitalRead(PIN_OT);
    unsigned long now = millis();
    if (v != otRaw) {
        otRaw = v;
        otRawSince = now;
        otFlipTotal++;
        return;
    }
    if (v == otStable || now - otRawSince < OT_DEBOUNCE_MS) return;
    otStable = v;
    if (v == 1 && solenoidOnAt != 0 && !otSeenRetracted) {
        otSeenRetracted = true;
        otRetractedAfterMs = now - solenoidOnAt;
    }
    Serial.printf("[OT] 걸쇠 %s (IO35=%d)%s\n", v ? "들어감" : "나옴 — 잠김 위치", v, solenoidOnAt != 0 ? " · 통전 중" : "");
}
