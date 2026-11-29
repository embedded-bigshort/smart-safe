// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제 — 구현은 src/fingerprint.cpp (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
#pragma once
#include <Arduino.h>

// 지문 등록 단계 (관리자 메뉴 1 · 시리얼 e)
enum FpEnrollStage { FP_ENROLL_IDLE, FP_ENROLL_WAIT1, FP_ENROLL_LIFT, FP_ENROLL_WAIT2 };

extern bool fpAvailable;
extern bool fpSealed;
extern FpEnrollStage fpEnrollStage;
extern uint16_t fpEnrollId;

void fpInit();
void fpEnrollStart();
void fpEnrollStep();
void fpResetStats();
void fpPoll();
void fpOnSafeOpened(const char* reason);
void fpCountCommand();
void fpSendSlots();      // 센서 안 지문 번호 목록(FP_SLOTS)을 서버로 — 부팅·서버 요청(FP_SYNC) 때
bool fpDeleteOne(uint16_t id);
void fpClearCommand();
void fpPrintStats();
void fpSetSecurityLevelCommand(uint8_t level);
void fpCycleRetryCommand();
uint16_t fpCapacity();   // 센서에 넣을 수 있는 지문 수 (관리자 메뉴 «지울 번호 1~N» 안내)
