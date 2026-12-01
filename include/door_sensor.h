// 뚜껑 스위치 (IO34) 읽기 · 흔들림 거르기 · 열림 대기 떨림 기록 — 다른 모듈이 부르는 함수와 읽는 값
//   구현은 src/door_sensor.cpp — main.cpp «뚜껑 스위치 (IO34)» 의 lidInit · lidPoll 읽기 부분에서 옮김(이슈 #3 · 동작은 그대로).
//   판정(열림 대기면 솔레노이드 · 잠김 중이면 강제 개방 · 경보에서 닫히면 닫는 중)과 닫힘 시각 lidClosedSince 는 main.cpp lidOnEvent 에 남는다.
//   하드웨어: IO34 입력 전용(안쪽 풀업 없음) · 외부 10kΩ 풀업(IO34 ↔ 3.3V) · 결선 COM → GND · NO → IO34 — 눌림(닫힘) 0 · 풀림(열림) 1. 핀은 include/pins.h
//   ⚠ 금고 태스크(loop)에서만 부른다 — docs/tasks.md
#pragma once
#include <Arduino.h>

// doorPoll 이 돌려주는 사건 비트 — 한 번에 여럿이 설 수 있다 (main.cpp lidOnEvent 가 FLIP → PULL → CHANGED 차례로 본다)
const uint8_t DOOR_EV_FLIP    = 0x01;   // 이번 부름에서 날값이 바뀜 (lidRaw · lidRawSince 는 이미 새 값)
const uint8_t DOOR_EV_PULL    = 0x02;   // 열림 대기 중 풀림 누적이 LID_PULL_SUM_MS 에 닿음 = 당긴 것 (기록 한 줄은 doorPoll 이 남김)
const uint8_t DOOR_EV_CHANGED = 0x04;   // 흔들림을 거른 확정값(lidStable)이 바뀜 (기록 한 줄은 doorPoll 이 남김)

void doorInit();                     // setup() 에서 한 번 — IO34 를 입력으로 두고 처음 값을 확정값으로 · 한 줄 기록 (동작은 안 함)
uint8_t doorPoll();                  // loop() 에서 매번 — 위 사건 비트 (없으면 0)
unsigned long doorPolledAt();        // 마지막 doorInit · doorPoll 이 읽은 millis() — main 이 같은 시각으로 판정한다

// 다른 파일이 읽는 값 (바꾸는 것은 doorInit · doorPoll — lidSecFlips 만 main.cpp v12Poll 이 1초마다 지운다)
extern int lidStable, lidRaw;        // IO34 확정값·날값 (0 = 닫힘 · 1 = 열림 · -1 = 모름)
extern unsigned long lidRawSince;    // 날값이 마지막으로 바뀐 시각
extern uint32_t lidFlipTotal;        // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)
extern uint16_t lidSecFlips;         // ⚠ 진단 — 상태와 상관없이 날값이 바뀐 횟수 (main.cpp v12Poll 이 1초마다 찍고 지운다)
