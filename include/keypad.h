// 6-1. 키패드 (4×4) · 비밀번호 열기 — 구현은 src/keypad.cpp (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
#pragma once
#include <Arduino.h>


void keypadInit();
void keypadPoll();
bool keypadSetupMode();
bool keypadIdleFor(unsigned long ms);
bool keypadLcdText(char* out, size_t len);
bool keypadLcdTitle(char* out, size_t len);
void pinClearCommand();
void pinSendSlots();               // 사용자 비번 칸 목록(PIN_SLOTS)을 서버로 — 부팅·바뀔 때·서버 요청(FP_SYNC) 때
void pinOnSafeOpened(const char* reason);
void pinSetupStartCommand();
void tempPullNow(const char* via);
