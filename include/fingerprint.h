// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제 — 구현은 src/fingerprint.cpp (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
#pragma once
#include <Arduino.h>

// 지문 등록 단계 (관리자 메뉴 1 · 시리얼 e)
enum FpEnrollStage { FP_ENROLL_IDLE, FP_ENROLL_WAIT1, FP_ENROLL_LIFT, FP_ENROLL_WAIT2 };

extern bool fpAvailable;
extern bool fpSealed;
extern bool fpLockedOut;              // 5·10번째 틀림으로 읽기를 멈춘 중 — LCD 아랫줄이 남은 시간을 센다 (keypadLcdText)
extern unsigned long fpLockoutUntil;  // 읽기를 다시 시작하는 시각 (millis)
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
void fpSetSecurityLevelCommand(uint8_t level);   // 시리얼 '1'~'5' — 재 보는 용도, 저장 안 함 (다음 부팅 때 아래 저장값으로 돌아간다)

// 지문 보안 강도 — 웹 관리 화면 «기기 설정 › 지문 보안 강도» 에서 고르는 값 = 센서 보안 단계(레지스터 5번, 1~5).
//   제조사 매뉴얼: 1 은 남이 맞는 일(오인식)이 가장 많고 내가 거부되는 일이 가장 적다 · 5 는 그 반대.
//   웹은 2·3·4 만 받는다 (낮음·보통·높음). 1 은 뺐다 — 단계 3 에서도 등록 안 한 손가락이 일치한 적이 있다(2026-11-25 신뢰도 114 — 등록 한 번에 두 손가락을 댄 시험).
//   5 도 뺐다 — 내 손가락이 거부되면 틀린 횟수로 세어 5번에 30초 제한 · 15번에 지문 봉인까지 간다 (에이전트 판단 2026-12-01).
//   처음 값 = FP_SEC_DEF(3, 센서 기본 · 2026-11-25 사용자 «… 그냥 그렇게 하고 나중에 장착하고 실제 판정 하는 걸로»).
//   NVS 이름공간 "fp" 키 "seclv" 에 두고 부팅 때 센서에 다시 쓴다 (없거나 2·3·4 밖이면 처음 값 + 한 줄).
//   ⚠ 금고 태스크만 바꾼다(fpSecSet — 센서 UART 를 쓰는 것은 금고 태스크뿐). 통신 태스크(웹)는 fpSecLevel 을 읽기만 한다
const uint8_t FP_SEC_LOW = 2, FP_SEC_MID = 3, FP_SEC_HIGH = 4, FP_SEC_DEF = FP_SEC_MID;
extern uint8_t fpSecLevel;   // 저장된 값 = 부팅 때 센서에 쓴 값 (시리얼 '1'~'5' 로 잠깐 바꾼 값은 여기 안 들어간다)
enum FpSecResult : int8_t { FPSEC_SAVED = 0, FPSEC_SAME = 1, FPSEC_BAD = 2, FPSEC_NO_SENSOR = 3, FPSEC_SENSOR_FAIL = 4, FPSEC_NVS_FAIL = 5 };
bool fpSecValid(uint8_t lv);              // 2·3·4 인가
const char* fpSecKo(uint8_t lv);          // 2 → "낮음" · 3 → "보통" · 4 → "높음" (그 밖 "?")
FpSecResult fpSecSet(uint8_t lv);         // 센서에 쓰고 다시 읽어 받았으면 NVS 에 저장 (안 받았거나 저장 실패면 센서를 전 값으로 되돌린다)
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
