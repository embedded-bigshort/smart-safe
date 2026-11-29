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
// 웹 관리 화면 로그인 (src/web_admin.cpp) — pinWebAdminCheck 는 금고 태스크에서만 (틀린 횟수·LCD·부저를 만진다)
enum PinWebResult { PIN_WEB_OK = 0, PIN_WEB_WRONG, PIN_WEB_LOCKED, PIN_WEB_SEALED, PIN_WEB_FACTORY };
int pinWebAdminCheck(const char* pin, uint32_t* waitSec, uint16_t* fails);
void pinWebStatus(uint16_t* fails, uint32_t* lockLeftSec, bool* sealed);   // 읽기만 — 통신 태스크에서 불러도 된다
