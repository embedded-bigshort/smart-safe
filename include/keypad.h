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
// 일회용 비밀번호 (디스코드 발급 · 1회용) — main.cpp 가 서명을 확인한 명령에서 부른다. 설명은 src/keypad.cpp «일회용 비밀번호» 주석
void tempPinSetCommand(const char* args, long timestamp, const char* nonce);   // args = «<분>:<표식>:<암호문>»
void tempPinClearCommand(const char* tag);
// 웹 관리 화면 로그인 (src/web_admin.cpp) — pinWebAdminCheck 는 금고 태스크에서만 (틀린 횟수·LCD·부저를 만진다)
//   msg 로 세션 열쇠를 만들어 확인값(proof 32바이트)을 대조하고, 맞으면 keyOut 에 세션 열쇠 32바이트를 준다 — 설명은 keypad.cpp
//   PIN_WEB_FACTORY = 출고 비번이 맞음 — allowFactory(처음 설정)면 keyOut 을 주고, 아니면 주지 않는다(받지 않음)
enum PinWebResult { PIN_WEB_OK = 0, PIN_WEB_WRONG, PIN_WEB_LOCKED, PIN_WEB_SEALED, PIN_WEB_FACTORY };
int pinWebAdminCheck(const uint8_t* msg, size_t len, const uint8_t* proof, uint8_t* keyOut, uint32_t* waitSec, uint16_t* fails, bool allowFactory);
bool pinWebFactory();   // 읽기만 — 관리자 비번이 아직 출고값(0000)인가 (처음 설정 판정 — 통신 태스크에서 불러도 된다)
bool pinWebKdf(uint8_t* salt16, uint32_t* rounds);   // 읽기만 — 관리자 비번 해시의 소금(16바이트)·반복 횟수
void pinWebStatus(uint16_t* fails, uint32_t* lockLeftSec, bool* sealed);   // 읽기만 — 통신 태스크에서 불러도 된다
