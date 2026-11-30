// 열고 닫는 시간 — 웹 관리 화면 «기기 설정 › 열고 닫는 시간» 에서 바꾸는 값 (구현은 src/timing.cpp)
//   NVS 이름공간 "times" 에 ms 로 둔다 (키 "win" = 열 수 있는 시간 · "sol" = 걸쇠 푸는 시간).
//   저장값이 없거나 범위 밖이면 include/config.h 의 상수(WINDOW_TIMEOUT_MS · SOLENOID_PULSE_MS)를 기본값으로 쓴다.
//   바꾸기는 웹이 금고 태스크에 넘겨 잠김일 때만 한다 — 그래서 바뀐 값은 다음 열기부터 쓰인다 (열려 있는 도중에 바뀌지 않는다).
//   닫힘 확인(CLOSE_HOLD_MS)·덜 닫힘 알림(AJAR_AFTER_MS)은 아직 상수다 — 뚜껑 모듈 이슈 #3 이 합쳐진 뒤 같은 방식으로 붙인다.
//   ⚠ 금고 태스크만 바꾼다(timesSet). 통신 태스크(웹 상태·디버그 기록)와 LCD 는 읽기만 한다 — docs/tasks.md
#pragma once
#include <Arduino.h>

// 받는 범위 — 0.5초 단위 (사용자 2026-12-01 «추천 범위 그대로»)
const unsigned long TIMES_STEP_MS    = 500;
const unsigned long TIMES_WIN_MIN_MS = 5000;    // 열 수 있는 시간 — 인증 뒤 뚜껑을 당길 틈
const unsigned long TIMES_WIN_MAX_MS = 30000;   //   길수록 인증된 채 기다리는 시간이 늘어난다
const unsigned long TIMES_SOL_MIN_MS = 2000;    // 걸쇠 푸는 시간 — 솔레노이드 통전
const unsigned long TIMES_SOL_MAX_MS = 4500;    //   안전 상한 SOLENOID_MAX_ON_MS(5초, src/solenoid.cpp)보다 0.5초 짧게 — 그쪽에서 static_assert 로 지킨다

// 지금 쓰는 값 (부팅 때 timesLoad 가 채운다)
extern unsigned long tWindowMs;   // 열 수 있는 시간
extern unsigned long tSolMs;      // 걸쇠 푸는 시간

enum TimesResult : int8_t { TIMES_SAVED = 0, TIMES_SAME = 1, TIMES_BAD = 2, TIMES_NVS_FAIL = 3 };

void timesLoad();                                        // setup() 에서 한 번 — NVS 를 읽고 한 줄 남긴다
bool timesValid(unsigned long winMs, unsigned long solMs);   // 범위·0.5초 단위 안인가
TimesResult timesSet(unsigned long winMs, unsigned long solMs);   // 범위 확인 → NVS 에 쓰고 지금 값을 바꾼다 (같으면 쓰지 않음)
const char* timesSec(unsigned long ms, char* buf, size_t len);   // 4000 → "4초" · 4500 → "4.5초" (기록용)
