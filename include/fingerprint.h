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
// 디버그 모드(src/debug_telemetry.cpp)가 읽는 값 — 지문 원본·템플릿은 넣지 않는다
struct FpDbg {
    bool avail, lost, sealed, lockedOut;
    uint8_t fails;           // 틀린 횟수 (NVS "fp"/"fails")
    uint32_t lockLeftS;      // 제한 남은 초
    uint8_t noReply;         // 창 안에서 센서 답이 없던 횟수
    uint8_t enrollStage;     // FpEnrollStage 번호 (0 = 등록 안 함)
    uint16_t nextId;
    uint8_t retryFrames, minFrames;
    uint32_t touches, matched, matchedRetry, mismatched, featFail, searchErr, shortNoMatch;
    uint16_t confMin, confMax, confAvg;
};
void fpDebug(FpDbg* o);
