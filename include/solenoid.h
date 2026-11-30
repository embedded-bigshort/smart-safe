// 솔레노이드 구동 · 5초 안전 상한 · 걸쇠 신호 OT 읽기 — 다른 모듈이 부르는 함수와 읽는 값
//   구현은 src/solenoid.cpp — main.cpp «솔레노이드 구동 (Q1)» · «걸쇠 신호 OT (IO35)» 에서 옮김(이슈 #2 · 동작은 그대로).
//   하드웨어: 게이트 IO33(IRLZ44N, HIGH 면 통전) · OT IO35(외부 풀업, 0 = 혀 나옴 · 1 = 들어감). 핀은 include/pins.h
//   ⚠ 금고 태스크(loop)에서만 부른다 — docs/tasks.md
#pragma once
#include <Arduino.h>

void solenoidOn();                   // 통전 시작 (끄는 것은 loop() 의 상태 머신 · 안전 상한)
void solenoidOff(const char* why);   // 끄면서 이번 통전에서 걸쇠가 들어갔는지 남긴다 (이미 꺼져 있으면 아무것도 안 적음)
void solenoidGuard();                // loop() 에서 — 어떤 길로 켜졌든 안전 상한을 넘기면 끈다
void otPoll();                       // loop() 에서 — 걸쇠 신호 OT 흔들림 거르기 · 바뀔 때만 기록

// 다른 파일이 읽는 값 (setup() 이 OT 첫 값을 채운다)
extern unsigned long solenoidOnAt;   // 켠 시각 — 0 = 꺼짐
extern bool otSeenRetracted;         // 이번 통전 동안 OT 가 0 → 1(걸쇠 들어감)로 바뀐 적이 있는가
extern int otStable, otRaw;          // 걸쇠 신호 OT — 거른 값 · 날값 (-1 = 모름)
extern unsigned long otRawSince;     // 날값이 마지막으로 바뀐 시각
extern uint32_t otFlipTotal;         // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)
