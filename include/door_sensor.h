// 뚜껑 스위치 (IO34) 읽기 · 흔들림 거르기 · 열림 대기 떨림 기록 — 구현은 src/door_sensor.cpp (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
//   판정(열림 대기면 솔레노이드 · 잠김 중이면 강제 개방 · 경보·덜 닫힘에서 닫히면 닫는 중)과 닫힘 3초를 세는 시각(lidClosedSince)은
//   main.cpp 의 상태 머신(lidOnEvent · loop)에 남는다. 모듈은 상태(currentState · stateTimer)를 fsm.h 로 읽기만 한다 — 열림 대기 동안만
//   당김을 짧게 거르고 떨림을 세려고. doorInit·doorPoll 은 금고 태스크(setup·loop)에서만 부른다.
#pragma once
#include <Arduino.h>

// 부팅 때 한 번 — IO34 를 입력으로 두고 처음 읽은 값을 확정값으로 삼아 «[뚜껑] 처음 IO34=…» 한 줄을 남긴다.
//   읽기만 하고 동작하지 않는다. 닫힌 채 켜졌을 때의 닫힘 시각은 main 이 doorStable()·doorChangedAt() 으로 정한다.
void doorInit();

// loop() 에서 매번 — 흔들림을 거른 확정값이 이번 부름에서 바뀌었으면 그 값(0 = 닫힘·레버 눌림 · 1 = 열림·레버 풀림), 아니면 -1.
//   거르는 시간은 열림 대기 중 풀림(당김)만 LID_PULL_DEBOUNCE_MS, 그 밖은 LID_DEBOUNCE_MS. 바뀔 때 «[뚜껑] 열림/닫힘» 한 줄,
//   열림 대기가 끝날 때 그동안의 떨림 기록 한 줄을 남긴다.
int doorPoll();

// 지금 확정값 (0 = 닫힘 · 1 = 열림 · doorInit 전에는 -1). 바꾸는 것은 doorInit·doorPoll 뿐 — 다른 곳은 읽기만 한다 (통신 태스크의 사건 JSON 도).
int doorStable();

// doorInit 때, 또는 doorPoll 이 마지막으로 확정값을 바꾼 때 읽은 millis() — main 이 닫힘 시각(lidClosedSince)을 이 값으로 적는다.
unsigned long doorChangedAt();
