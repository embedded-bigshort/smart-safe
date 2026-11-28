// 키패드 (4×4) · 비밀번호 열기 — 다른 모듈이 부르는 함수 (2026-11-29)
//   구현은 main.cpp «6-1. 키패드» (모듈로 옮기면 src/keypad.cpp).
#pragma once
#include <Arduino.h>

bool keypadSetupMode();                  // 관리자 메뉴·새 비번·지문 등록 중이면 true (RGB 파랑)
bool keypadIdleFor(unsigned long ms);    // 키패드를 ms 동안 안 만졌는가 (지문 센서 다시 부르기처럼 loop 를 잠깐 막는 일을 이때만)
void tempPullNow(const char* via);       // 임시 — 인증되면 곧바로 당긴 것으로 친다 (TEMP_LOCK_NO_LID 일 때만)
