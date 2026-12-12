// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제 — 설명은 include/fingerprint.h (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
#include <Arduino.h>
#include <Preferences.h>
#include <Adafruit_Fingerprint.h>
#include "lcd.h"
#include "notify.h"
#include "keypad.h"
#include "pins.h"
#include "config.h"
#include "fsm.h"
#include "fingerprint.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤

// ==========================================
// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제
// ==========================================
// 배선: 센서 TX → IO16(RX2) · 센서 RX → IO17(TX2) · 전원 3V3 (5V 금지) · GND.
// 센서가 없거나 응답하지 않으면 지문 기능만 끈다 — 금고는 센서 없이도 돈다.
// 지문은 LOCKED 상태에서만 읽는다. 일치하면 원격 UNLOCK 과 같은 전이(LOCKED → OPENING_WINDOW)만 하고,
// 솔레노이드는 건드리지 않는다. 등록·삭제는 USB 시리얼 명령(e·n·X — 개발용)과 금고 안 관리자 메뉴(6-1 — 키패드 * 2초 → 관리자 비번 → 1 등록 · 2 번호로 지우기)로 한다.
// 밖으로 내보내는 것은 지문 번호(id)와 신뢰도(confidence)뿐 — 템플릿은 센서 안 플래시에만 있다.
// 틀린 횟수 (사용자 2026-11-10 결정): 키패드와 따로 세고, 5번 틀릴 때마다 알리며 제한한다
//   5회 30초 · 10회 1분 · 15회 지문 봉인. 봉인 중에는 키패드·디스코드로만 연다 (그렇게 열면 봉인이 풀린다).
//   금고가 열리면(어느 방법이든) 틀린 횟수·제한·봉인은 0 이 된다. 횟수·제한·봉인은 NVS 에 둬 재부팅해도 이어진다 (키패드와 같은 이유).
//   (2026-11-27 까지는 «연속 5회 → 30초» 하나뿐이었다 — 11-14 설계가 첫 단계만 옮겨 적은 것을 사용자 2026-11-28 «지문은 계획대로» 로 바로잡음)
const uint32_t      FP_BAUD            = 57600;  // AS608 기본 속도
const unsigned long FP_POLL_MS         = 200;    // 센서를 부르는 간격
const uint8_t       FP_FAIL_STEP       = 5;      // 이만큼 틀릴 때마다 알리고 제한
const uint8_t       FP_SEAL_AT         = 15;     // 이 횟수에서 지문 봉인
const unsigned long FP_STEP_TIMEOUT_MS = 15000;  // 등록 단계마다 기다리는 한도
// 인식 마진 — «찍히는데 안 맞는» 일을 줄이는 손잡이 둘. 보드 앞에서 키로 바꿔 가며 재고 고른다
const uint8_t       FP_SECURITY_LEVEL  = FP_SEC_DEF; // 센서 보안 단계 1~5 의 처음 값 — 낮출수록 등록한 손가락이 안 맞는 일은 줄고 남이 맞는 일은 는다 (센서 기본 3).
                                                     //   웹 «지문 보안 강도» 로 바꾼 값(NVS fp/seclv)이 있으면 부팅 때 그 값을 쓴다 — include/fingerprint.h
const uint8_t       FP_RETRY_FRAMES    = 3;          // 한 번 대는 동안 사진을 다시 찍어 검색하는 최대 횟수 (1 = 다시 안 찍음 = 마진 없음). 불일치는 터치당 한 번만 센다
// 짧은 터치 거르기 — 2026-11-29 밤 방 불을 켜고 끌 때 손가락 없이 불일치가 쌓였다(20:45·21:39·21:40 FP_NOMATCH fail=2~4 ·
//   사용자 «밤에 방 불을 켜고 끄고 하면 또 지문인식이 먹던데»). 빛이 바뀌는 순간 센서가 특징까지 뽑히는 사진을 내는 것으로 본다.
//   «손가락 있음» 사진이 이 장 수보다 적게 이어지다 사라진 터치의 불일치는 틀린 횟수에 넣지 않고 FP_SHORT_NOMATCH 로 기록만 한다.
//   일치는 몇 장째든 그대로 연다. 1 = 거르지 않음(이전과 같음). 값은 장별 터치 기록(아래 «터치 기록»)으로 잰 뒤 정한다
const uint8_t       FP_MIN_FRAMES      = 1;

Adafruit_Fingerprint finger(&Serial2);  // 코어가 이미 만든 Serial2 를 쓴다 (기본 핀 RX2=16 · TX2=17)
Preferences fpStore;                    // NVS 이름공간 "fp" — "next_id" = 다음에 매길 지문 번호 (없으면 1) · "fails" 틀린 횟수 · "lockms" 제한 길이 · "sealed" 봉인

bool fpAvailable = false;               // 센서가 응답했는가
bool fpWaitLift = false;                // 한 번 판정한 손가락이 떨어질 때까지 다시 판정하지 않는다
// 부팅 직후 센서 위에 이미 무언가(손가락·물체·빛)가 있으면 한 번 떨어질 때까지 판정하지 않는다 — 2026-11-29 보드에서
//   다시 켤 때마다 1초 안에 불일치 1회가 붙었다(14:01 «1회째» → 14:41 «14회째»). 원격 재부팅을 넣으면서 막는다
static bool fpBootGuard = true;
static unsigned long fpBootSeenAt = 0;  // 부팅 뒤 처음 «무언가 있음» 을 본 시각 (0 = 못 봄)
uint8_t fpFailCount = 0;                // 틀린 횟수 (금고가 열릴 때까지 쌓인다 — NVS "fails")
bool fpLockedOut = false;               // 5·10회째라 읽기를 멈춘 중
bool fpSealed = false;                  // 15회째 지문 봉인 — 키패드·디스코드로 열면 풀림 (NVS "sealed")
unsigned long fpLockoutUntil = 0;
unsigned long fpLastPoll = 0;
uint16_t fpNextId = 1;
uint8_t fpRetryFrames = FP_RETRY_FRAMES;  // 지금 쓰는 값 — 시리얼 t 로 바꾼다 (다음 부팅 때는 위 상수로 돌아간다)
uint8_t fpMinFrames = FP_MIN_FRAMES;    // 지금 쓰는 값 (시뮬레이션이 바꿔 가며 본다)
uint8_t fpTries = 0;                    // 이번 터치에서 처리한 사진 수
bool fpSawNoMatch = false;              // 이번 터치에서 «못 찾음» 이 있었다
bool fpSawSearchErr = false;            // 이번 터치에서 검색 통신 오류가 있었다
bool fpNoMatchPending = false;          // 시도는 다 썼는데 아직 FP_MIN_FRAMES 장이 안 됐다 — 더 이어지면 세고, 그 전에 떨어지면 짧은 불일치

// 터치 기록 — «손가락 있음» 이 처음 보인 때부터 «없음» 을 볼 때까지를 한 터치로 보고, 판정한 터치는 뗄 때(일치는 그 자리에서) 한 줄을 남긴다.
//   장마다 결과 하나: NF = 특징 뽑힘·못 찾음 · M = 일치 · T<코드> = 특징 못 뽑음 · S<코드> = 검색 통신 오류 ·
//   I<코드> = 사진 읽기 오류(장 수에 안 넣음) · «-» = 판정이 끝나 뗄 때까지 보기만 한 장.
//   불빛이 만드는 가짜 터치와 진짜 손가락을 장 수로 가르려고 넣었다 (2026-11-29)
const uint8_t FP_TRACE_MAX = 16;        // 장별 결과를 이만큼까지 적고 나머지는 «…+n»
static uint16_t fpTouchFrames = 0;      // 이번 터치의 «손가락 있음» 사진 수 (판정 뒤 뗄 때까지 본 장 포함)
static unsigned long fpTouchStart = 0;  // 이번 터치 첫 장 시각
static char fpTrace[FP_TRACE_MAX * 5 + 4];
static uint8_t fpTraceN = 0;
static uint16_t fpTraceMore = 0;
static char fpVerdict[96];              // 이번 터치 판정 (비어 있으면 판정 안 한 터치 — 뗄 때 줄을 남기지 않는다)
// 센서 답이 끊겼을 때 — getImage 는 답이 없으면 1초(라이브러리 DEFAULTTIMEOUT)를 기다리고 돌아온다. 200ms 마다 부르니 loop 가
//   1초씩 막혀 키패드가 짧게 누른 키를 놓친다 (사용자 2026-11-28 «또 키보드가 안먹는데?» 를 보고 코드에서 찾은 길 — 에이전트 판단, 그날 원인인지는 미확인)
// 2026-11-28 저녁: «연달아» → «FP_MISS_WINDOW_MS 안에» 로 바꿈. 12V 를 뺐다 꽂은 뒤(브라운아웃) 키패드가 «입력은 되는데 되돌아가는» 증상
//   (사용자 «전에 내가 키패드가 눌리지 않는다고 했을떄처럼 입력은 되는데 리셋되는 느낌으로 …») — 센서가 가끔만 답하면 연달아 세기가
//   매번 0 으로 돌아가 끊김 판정이 안 나고 1초 멈춤이 띄엄띄엄 이어진다고 봤다(에이전트 판단 — 그날 센서 상태는 기록이 없어 미확인).
//   끊김·돌아옴은 FP_SENSOR_LOST·FP_SENSOR_BACK 으로 서버에 남긴다(리스너는 FP_ 이름을 기록만 한다 — 카드 없음).
const uint8_t       FP_LOST_AFTER = 3;        // FP_MISS_WINDOW_MS 안에 이만큼 답이 없으면 끊긴 것으로 보고 읽기를 끈다
const unsigned long FP_MISS_WINDOW_MS = 30000; // 답 없음을 세는 창 — 첫 답 없음부터 이만큼 지나면 다시 센다
const unsigned long FP_REPROBE_MS = 15000;    // 끊긴 뒤 다시 붙었는지 보는 간격 — 키를 3초 넘게 안 만졌을 때만 (답이 없으면 1초 막힌다)
uint8_t fpNoReply = 0;                  // 창 안에서 답이 없던 횟수
unsigned long fpMissFirstAt = 0;        // 창 안 첫 답 없음 시각
bool fpLost = false;                    // 부팅 때는 있었는데 도중에 답이 끊겼다
uint8_t fpSecLevel = FP_SECURITY_LEVEL;  // 지문 보안 강도 — 저장값(NVS fp/seclv · 없으면 처음 값). 설명은 include/fingerprint.h
unsigned long fpLostCheckAt = 0;

// 측정용 통계 — 보드 앞에서 «몇 번 대서 몇 번 맞았나» 를 바로 보려는 것 (시리얼 p 로 보고 P 로 지운다)
struct FpStats {
    unsigned long touches;       // 판정이 끝난 터치 수
    unsigned long matched;       // 일치
    unsigned long matchedRetry;  // 그중 첫 사진이 아니라 다시 찍은 사진에서 일치
    unsigned long mismatched;    // 불일치 (터치당 한 번)
    unsigned long featFail;      // 손가락은 댔는데 특징을 못 뽑은 터치
    unsigned long searchErr;     // 검색 통신 오류만 있던 터치
    unsigned long confSum;       // 일치 신뢰도 합 (평균용)
    uint16_t confMin;
    uint16_t confMax;
    unsigned long shortNoMatch;  // FP_MIN_FRAMES 장이 안 돼 횟수에 안 넣은 불일치 (touches 에도 들어간다)
};
FpStats fpStats = {0, 0, 0, 0, 0, 0, 0, 0xFFFF, 0, 0};

// FpEnrollStage = include/fingerprint.h
FpEnrollStage fpEnrollStage = FP_ENROLL_IDLE;
unsigned long fpStageStart = 0;         // 지금 등록 단계를 시작한 시각 (단계마다 FP_STEP_TIMEOUT_MS)
unsigned long fpEnrollLastPoll = 0;
uint16_t fpEnrollId = 0;                // 이번에 등록하는 번호

// 부팅 때 센서를 확인한다 — 응답이 없으면 로그만 남기고 지문 기능을 끈다 (finger.begin() 안에서 1초 쉰다)
// 틀린 횟수 → 제한 시간. 0 = 제한 없음 (봉인은 따로)
unsigned long fpLockoutFor(uint8_t fails) {
    switch (fails) {
        case 5:  return 30UL * 1000UL;
        case 10: return 60UL * 1000UL;
        default: return 0;
    }
}

bool fpSecValid(uint8_t lv) {
    return lv == FP_SEC_LOW || lv == FP_SEC_MID || lv == FP_SEC_HIGH;
}

const char* fpSecKo(uint8_t lv) {
    return lv == FP_SEC_LOW ? "낮음" : lv == FP_SEC_MID ? "보통" : lv == FP_SEC_HIGH ? "높음" : "?";
}

// 센서 보안 단계를 fpSecLevel 에 맞춘다 — 다르면 쓰고 다시 읽어, 센서가 받았는지 로그로 남긴다 (부팅·센서가 돌아왔을 때)
static void fpApplySecLevel(const char* why) {
    if (finger.getParameters() != FINGERPRINT_OK) {
        Serial.printf("[FP] ⚠ 센서 설정을 읽지 못해 보안 단계를 맞추지 못했습니다 (%s)\n", why);
        return;
    }
    if (finger.security_level == fpSecLevel) return;
    uint16_t before = finger.security_level;
    uint8_t sr = finger.setSecurityLevel(fpSecLevel);
    finger.getParameters();
    Serial.printf("[FP] 보안 단계 %u → %u 요청 (%s · 쓰기 응답 코드 %u, 센서가 답한 값 %u)\n",
                  before, fpSecLevel, why, sr, finger.security_level);
}

void fpInit() {
    fpStore.begin("fp", false);
    fpNextId = fpStore.getUShort("next_id", 1);
    fpFailCount = fpStore.getUChar("fails", 0);
    fpSealed = fpStore.getBool("sealed", false);
    if (fpStore.isKey("seclv")) {
        uint8_t lv = fpStore.getUChar("seclv", FP_SECURITY_LEVEL);
        if (fpSecValid(lv)) {
            fpSecLevel = lv;
        } else {   // 조용히 고치지 않는다 — 저장값은 그대로 두고 처음 값을 쓴다 (웹에서 다시 고르면 덮인다)
            Serial.printf("[FP] ⚠ NVS fp/seclv 값 %u 가 2·3·4 밖이라 처음 값 %u(%s)를 씁니다\n", lv, FP_SECURITY_LEVEL, fpSecKo(FP_SECURITY_LEVEL));
        }
    }
    uint32_t lockMs = fpStore.getUInt("lockms", 0);
    if (lockMs > 0) {
        // 재부팅 전에 얼마나 남았는지 모른다 — 처음부터 다시 센다 (전원을 뽑아 제한을 줄이지 못하게)
        fpLockedOut = true;
        fpLockoutUntil = millis() + lockMs;
    }
    if (fpFailCount > 0 || fpSealed || fpLockedOut) {
        Serial.printf("[FP] 틀린 횟수 %u%s%s (재부팅 전부터)\n", fpFailCount,
                      fpLockedOut ? " · 읽기 제한 중" : "", fpSealed ? " · 지문 봉인 중" : "");
    }

    finger.begin(FP_BAUD);
    if (finger.verifyPassword()) {
        uint8_t gp = finger.getParameters();
        finger.getTemplateCount();
        fpAvailable = true;
        Serial.printf("[FP] 센서 연결 확인 (용량 %u, 등록 %u개)\n", finger.capacity, finger.templateCount);

        // 센서 보안 단계를 지문 보안 강도(저장값 · 없으면 처음 값)에 맞춘다
        if (gp == FINGERPRINT_OK) fpApplySecLevel("부팅");
        Serial.printf("[FP] 설정: 보안 단계 %u(%s · %s) · 터치당 시도 %u회 · %u장 미만 터치의 불일치는 안 셈\n",
                      finger.security_level, fpSecKo(finger.security_level),
                      fpSecLevel == FP_SECURITY_LEVEL ? "처음 값" : "웹에서 고른 값 — NVS fp/seclv", fpRetryFrames, fpMinFrames);
        fpSendSlots();   // 서버가 «주인 없는 지문» 을 알게 — 브로커에 붙기 전이면 보관했다가 보낸다
    } else {
        fpAvailable = false;
        Serial.println("[FP] 센서 응답 없음 — 지문 기능 끔");
    }
}

// 등록을 끝낸다 — failReason 이 NULL 이면 성공. 끝난 직후 손가락이 센서에 남아 있을 수 있으니 뗄 때까지 판정하지 않는다
void fpEnrollFinish(const char* failReason) {
    if (failReason == NULL) {
        fpNextId = fpEnrollId + 1;
        fpStore.putUShort("next_id", fpNextId);
        char detail[24];
        snprintf(detail, sizeof(detail), "id=%u", fpEnrollId);
        Serial.printf("[FP 등록] 완료 id=%u\n", fpEnrollId);
        char note[17];
        snprintf(note, sizeof(note), "FP SAVED #%u", fpEnrollId);
        lcdNote(note);
        notifyOk();
        publishEvent("FP_ENROLLED", detail);
    } else {
        Serial.printf("[FP 등록] 실패: %s\n", failReason);
        char note[17];
        snprintf(note, sizeof(note), "FP FAIL %s", failReason);
        lcdNote(note);
        notifyFail();
        publishEvent("FP_ENROLL_FAIL", failReason);
    }
    fpEnrollStage = FP_ENROLL_IDLE;
    fpWaitLift = true;
}

// 시리얼 'e' — 등록 시작 (잠김 상태에서만)
void fpEnrollStart() {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    if (currentState != STATE_LOCKED) {
        Serial.println("[FP 등록] 잠김 상태에서만 등록할 수 있습니다");
        return;
    }
    if (fpNextId > finger.capacity) {      // ⚠ 용량(300)까지 받지만 인식은 162번까지만 찾는다 — fpPoll 의 «주의» 참고 (결정 보류)
        fpEnrollFinish("FULL");
        return;
    }
    fpEnrollId = fpNextId;
    fpEnrollStage = FP_ENROLL_WAIT1;
    fpStageStart = millis();
    fpEnrollLastPoll = 0;
    Serial.printf("[FP 등록] 손가락을 올려 주세요 (id=%u)\n", fpEnrollId);
    lcdNote("FP: PUT FINGER", FP_STEP_TIMEOUT_MS);
}

// loop() 에서 부른다 — 등록 중일 때만 단계를 한 걸음씩 진행한다 (FP_POLL_MS 간격으로 센서를 한 번만 불러 loop 를 막지 않는다)
void fpEnrollStep() {
    if (fpEnrollStage == FP_ENROLL_IDLE) return;

    unsigned long now = millis();
    if (now - fpStageStart >= FP_STEP_TIMEOUT_MS) {
        fpEnrollFinish("TIMEOUT");
        return;
    }
    if (now - fpEnrollLastPoll < FP_POLL_MS) return;
    fpEnrollLastPoll = now;

    uint8_t p = finger.getImage();
    switch (fpEnrollStage) {
        case FP_ENROLL_WAIT1:   // 첫 번째 촬영 → 특징 1번 칸
            if (p == FINGERPRINT_OK && finger.image2Tz(1) == FINGERPRINT_OK) {
                Serial.println("[FP 등록] 손가락을 떼 주세요");
                lcdNote("FP: LIFT FINGER", FP_STEP_TIMEOUT_MS);
                fpEnrollStage = FP_ENROLL_LIFT;
                fpStageStart = now;
            }
            break;

        case FP_ENROLL_LIFT:    // 손가락이 떨어졌는지
            if (p == FINGERPRINT_NOFINGER) {
                Serial.println("[FP 등록] 같은 손가락을 다시 올려 주세요");
                lcdNote("FP: SAME AGAIN", FP_STEP_TIMEOUT_MS);
                fpEnrollStage = FP_ENROLL_WAIT2;
                fpStageStart = now;
            }
            break;

        case FP_ENROLL_WAIT2:   // 두 번째 촬영 → 특징 2번 칸 → 합치기 → 저장
            if (p == FINGERPRINT_OK) {
                if (finger.image2Tz(2) != FINGERPRINT_OK)              fpEnrollFinish("IMAGE");
                else if (finger.createModel() != FINGERPRINT_OK)       fpEnrollFinish("MISMATCH");
                else if (finger.storeModel(fpEnrollId) != FINGERPRINT_OK) fpEnrollFinish("STORE");
                else                                                   fpEnrollFinish(NULL);
            }
            break;

        default:
            break;
    }
}

void fpResetStats() {
    fpStats = {0, 0, 0, 0, 0, 0, 0, 0xFFFF, 0, 0};
}

// 터치 기록에 이번 장의 결과 하나를 붙인다 (FP_TRACE_MAX 를 넘으면 개수만 센다)
static void fpTraceAdd(const char* tok) {
    if (fpTraceN >= FP_TRACE_MAX) {
        if (fpTraceMore < 0xFFFF) fpTraceMore++;
        return;
    }
    size_t len = strlen(fpTrace);
    snprintf(fpTrace + len, sizeof(fpTrace) - len, "%s%s", len ? " " : "", tok);
    fpTraceN++;
}

static void fpTraceAddCode(char kind, uint8_t code) {
    char tok[6];
    snprintf(tok, sizeof(tok), "%c%u", kind, code);
    fpTraceAdd(tok);
}

// 짧은 불일치 — 틀린 횟수·제한·알림은 그대로 두고 기록만 (소리·LCD 도 없다: 불빛이면 밤에 울리고, 진짜 손가락이면 다시 대면 된다)
static void fpShortNoMatch() {
    fpStats.shortNoMatch++;
    unsigned long ms = millis() - fpTouchStart;
    char detail[48];
    snprintf(detail, sizeof(detail), "frames=%u,ms=%lu,min=%u", fpTouchFrames, ms, fpMinFrames);
    snprintf(fpVerdict, sizeof(fpVerdict), "짧은 불일치 — %u장 미만이라 틀린 횟수에 안 넣음 (지금 %u회)", fpMinFrames, fpFailCount);
    publishEvent("FP_SHORT_NOMATCH", detail);   // 리스너는 FP_ 이름을 기록만 한다 — 카드 없음
}

// 터치가 끝났다 (손가락 없음을 봤거나, 일치했거나, 잠김이 아니게 됐다) — 판정한 터치면 한 줄을 남기고 터치 기록을 비운다.
// 시도를 다 썼지만 FP_MIN_FRAMES 장이 안 된 채 끝난 불일치는 여기서 짧은 불일치가 된다
static void fpTouchEnd() {
    if (fpNoMatchPending) {
        fpNoMatchPending = false;
        fpShortNoMatch();
    }
    if (fpVerdict[0]) {
        char more[12] = "";
        if (fpTraceMore) snprintf(more, sizeof(more), " …+%u", fpTraceMore);
        Serial.printf("[FP 터치] %u장 · %lu ms · 장별 %s%s · %s\n", fpTouchFrames, millis() - fpTouchStart, fpTrace, more, fpVerdict);
    }
    fpTouchFrames = 0;
    fpTrace[0] = '\0';
    fpTraceN = 0;
    fpTraceMore = 0;
    fpVerdict[0] = '\0';
}

// 불일치 1회를 센다 — 5회마다 제한·알림, 15회 봉인 (사용자 2026-11-10 결정)
static void fpCountNoMatch() {
    fpStats.mismatched++;
    char detail[32];
    if (fpFailCount < 255) fpFailCount++;
    fpStore.putUChar("fails", fpFailCount);
    snprintf(detail, sizeof(detail), "fail=%u", fpFailCount);
    Serial.printf("[FP] 불일치 (%u회째 — %u회마다 제한 · %u회 봉인)\n", fpFailCount, FP_FAIL_STEP, FP_SEAL_AT);
    publishEvent("FP_NOMATCH", detail);   // 채널 카드는 안 띄운다 — 리스너가 기록만 (알림은 아래 5회마다)
    snprintf(fpVerdict, sizeof(fpVerdict), "불일치 %u회째", fpFailCount);
    unsigned long lock = fpLockoutFor(fpFailCount);
    if (fpFailCount >= FP_SEAL_AT) {
        fpSealed = true;
        fpStore.putBool("sealed", true);
        snprintf(detail, sizeof(detail), "fails=%u", fpFailCount);
        Serial.printf("[FP] %u회 틀림 — 지문 봉인 (키패드·디스코드로 열면 풀림)\n", fpFailCount);
        lcdNote("FP SEALED", 5000);
        notifyLock();
        publishEvent("FP_SEALED", detail);
    } else if (lock > 0) {
        fpLockedOut = true;
        fpLockoutUntil = millis() + lock;
        fpStore.putUInt("lockms", lock);
        snprintf(detail, sizeof(detail), "%lus fails=%u", lock / 1000, fpFailCount);
        Serial.printf("[FP] %u회 틀림 — %lu초 동안 지문 읽기 중지\n", fpFailCount, lock / 1000);
        // LCD 아랫줄은 키패드 제한(«KEY LOCK 4:59»)과 같은 꼴로 남은 시간을 1초씩 줄여 보여 준다 — keypadLcdText 의 «FP LOCK 0:30»
        //   (사용자 2026-12-12 «핑거 프린트 제한도 5분 처럼 30초 숫자가 줄어들게 해줘 그러면 일치감 있고 좋을듯?»).
        //   예전엔 «FP LOCKED 30s» 를 30초 동안 고정 안내(lcdNote)로 띄워 숫자가 그대로였다.
        lcdRefresh();
        notifyLock();
        publishEvent("FP_LOCKOUT", detail);
    } else {
        lcdNote("FINGER NO MATCH");
        notifyFail();
    }
}

// 한 번 대는 동안의 판정을 마무리한다 — 시도를 다 썼거나(손가락은 아직 센서 위), 시도 도중 손가락이 떨어졌을 때(fingerStillOn=false).
// «못 찾음» 이 한 번이라도 있었으면 불일치 1회로 센다 (R4). 특징을 못 뽑았거나 통신 오류만 있었으면 횟수에 안 넣는다.
// 단 터치가 FP_MIN_FRAMES 장이 안 되면 — 떨어졌으면 짧은 불일치(기록만), 아직 올려져 있으면 그 장 수가 될 때까지 미룬다
void fpTouchFinish(bool fingerStillOn) {
    fpStats.touches++;
    if (fpSawNoMatch) {
        if (fpTouchFrames >= fpMinFrames) {
            fpCountNoMatch();
        } else if (fingerStillOn) {
            fpNoMatchPending = true;       // 뗄 때까지 보는 동안 장 수가 차면 그때 센다 (fpPoll 의 «뗄 때까지» 갈래)
            snprintf(fpVerdict, sizeof(fpVerdict), "불일치 보류 (%u장 미만)", fpMinFrames);
        } else {
            fpShortNoMatch();
        }
    } else if (fpSawSearchErr) {
        fpStats.searchErr++;
        snprintf(fpVerdict, sizeof(fpVerdict), "검색 오류 — 횟수에 안 넣음");
    } else {
        fpStats.featFail++;
        snprintf(fpVerdict, sizeof(fpVerdict), "특징 못 뽑음 — 횟수에 안 넣음");
    }
    fpTries = 0;
    fpSawNoMatch = false;
    fpSawSearchErr = false;
    fpWaitLift = fingerStillOn;            // 한 번 판정한 손가락은 뗄 때까지 다시 판정하지 않는다
}

// loop() 에서 부른다 — 조건이 하나라도 안 맞으면 바로 돌아간다. 센서는 FP_POLL_MS 간격으로만 부른다.
// 한 번 대는 동안 최대 fpRetryFrames 장까지 다시 찍어 검색한다 (1 이면 첫 사진에서 끝 = 마진 없음)
void fpPoll() {
    if (!fpAvailable) {
        // 도중에 끊긴 센서만 가끔 다시 불러 본다 (부팅 때부터 없던 센서는 예전처럼 재부팅해야 켜진다)
        if (fpLost && currentState == STATE_LOCKED && keypadIdleFor(3000) && millis() - fpLostCheckAt >= FP_REPROBE_MS) {
            fpLostCheckAt = millis();
            if (finger.verifyPassword()) {
                fpAvailable = true;
                fpLost = false;
                fpNoReply = 0;
                Serial.println("[FP] 센서 답이 돌아왔습니다 — 지문 읽기를 다시 켭니다");
                fpApplySecLevel("센서 돌아옴");   // 센서 전원이 끊겼다 왔으면 단계가 처음 값으로 돌아가 있을 수 있다
                publishEvent("FP_SENSOR_BACK", "reprobe=ok");
                lcdNote("FP SENSOR OK");
            }
        }
        return;
    }
    if (fpEnrollStage != FP_ENROLL_IDLE || currentState != STATE_LOCKED || alarmLock) {   // 읽을 때가 아니면(경보 잠금 포함) 터치 도중 상태도 비운다
        fpTries = 0;
        fpSawNoMatch = false;
        fpSawSearchErr = false;
        if (fpTouchFrames) fpTouchEnd();
        return;
    }

    unsigned long now = millis();
    if (fpLockedOut) {
        if ((long)(now - fpLockoutUntil) < 0) return;   // 아직 잠금 시간 안
        fpLockedOut = false;
        fpStore.putUInt("lockms", 0);
        Serial.printf("[FP] 읽기 재개 (틀린 횟수 %u — 다음 제한은 %u회째)\n", fpFailCount,
                      (unsigned)((fpFailCount / FP_FAIL_STEP + 1) * FP_FAIL_STEP));
    }
    if (now - fpLastPoll < FP_POLL_MS) return;
    fpLastPoll = now;

    uint8_t p = finger.getImage();
    if (p == FINGERPRINT_PACKETRECIEVEERR) {   // 답이 없거나 깨짐 — 라이브러리가 1초 기다리고 돌아온 것
        if (fpNoReply == 0 || now - fpMissFirstAt > FP_MISS_WINDOW_MS) {   // 창 밖이면 처음부터 센다
            fpMissFirstAt = now;
            fpNoReply = 0;
        }
        if (++fpNoReply >= FP_LOST_AFTER) {
            fpAvailable = false;
            fpLost = true;
            fpLostCheckAt = millis();
            fpNoReply = 0;
            fpTries = 0;
            fpSawNoMatch = false;
            fpSawSearchErr = false;
            if (fpTouchFrames) fpTouchEnd();
            Serial.printf("[FP] 센서가 %lu초 안에 %u번 답하지 않습니다 (선 빠짐·흔들림·전원 처짐?) — 키패드가 막히지 않게 지문 읽기를 끕니다. "
                          "키를 안 만지는 동안 %lu초마다 다시 불러 봅니다\n", FP_MISS_WINDOW_MS / 1000, FP_LOST_AFTER, FP_REPROBE_MS / 1000);
            char detail[40];
            snprintf(detail, sizeof(detail), "misses=%u window_s=%lu", FP_LOST_AFTER, FP_MISS_WINDOW_MS / 1000);
            publishEvent("FP_SENSOR_LOST", detail);
            lcdNote("FP SENSOR LOST");
        }
        return;
    }
    // 답이 오면 세기를 지우지 않는다 — 창(FP_MISS_WINDOW_MS) 안에서 가끔만 답하는 센서도 끊김으로 잡으려는 것
    if (fpBootGuard) {                     // 부팅 직후 — «손가락 없음» 을 한 번 볼 때까지 판정하지 않는다 (틀린 횟수에도 안 넣는다)
        if (p == FINGERPRINT_NOFINGER) {
            fpBootGuard = false;
            if (fpBootSeenAt) Serial.printf("[FP] 부팅 때 센서 위에 있던 것이 떨어졌습니다 (%lu ms 동안 판정 안 함) — 이제 읽습니다\n",
                                            millis() - fpBootSeenAt);
        } else if (p == FINGERPRINT_OK && fpBootSeenAt == 0) {
            fpBootSeenAt = millis();
            Serial.println("[FP] 부팅 때 센서 위에 무언가 있습니다 (손가락·물체·빛) — 떨어질 때까지 판정하지 않고 틀린 횟수에도 넣지 않습니다");
        }
        return;
    }
    if (p == FINGERPRINT_OK) {             // 터치 기록 — «손가락 있음» 장을 센다 (봉인·뗄 때까지 갈래의 장도)
        if (fpTouchFrames == 0) fpTouchStart = millis();
        if (fpTouchFrames < 0xFFFF) fpTouchFrames++;
    }
    if (fpSealed) {                        // 봉인 중 — 판정하지 않고, 손가락을 대면 «봉인» 만 보여 준다 (횟수에도 안 넣는다)
        if (p == FINGERPRINT_NOFINGER) {
            fpWaitLift = false;
            fpTouchEnd();
        } else if (p == FINGERPRINT_OK && !fpWaitLift) {
            Serial.println("[FP] 지문 봉인 중 — 키패드·디스코드로 열면 풀립니다");
            lcdNote("FP SEALED");
            notifyLock();
            fpWaitLift = true;
        }
        return;
    }
    if (fpWaitLift) {                      // 판정한 손가락이 떨어질 때까지는 다시 판정하지 않는다
        if (p == FINGERPRINT_NOFINGER) {
            fpWaitLift = false;
            fpTouchEnd();
        } else if (p == FINGERPRINT_OK && fpVerdict[0]) {
            fpTraceAdd("-");
            if (fpNoMatchPending && fpTouchFrames >= fpMinFrames) {   // 미뤄 둔 불일치 — 장 수가 찼으니 이제 센다
                fpNoMatchPending = false;
                fpCountNoMatch();
            }
        }
        return;
    }
    if (p == FINGERPRINT_NOFINGER) {       // 손가락이 없다 — 시도 도중이었다면 그 터치를 여기서 마무리한다
        if (fpTries > 0) fpTouchFinish(false);
        fpTouchEnd();
        return;
    }
    if (p != FINGERPRINT_OK) {             // 읽기 실패 — 터치 도중이면 기록에만 남긴다
        if (fpTouchFrames) fpTraceAddCode('I', p);
        return;
    }

    fpTries++;
    uint8_t tz = finger.image2Tz(1);
    if (tz != FINGERPRINT_OK) {            // 덜 댄 경우 — 불일치로 세지 않는다. 시도가 남았으면 다음 사진을 본다
        fpTraceAddCode('T', tz);
        if (fpTries >= fpRetryFrames) fpTouchFinish(true);
        return;
    }

    // ⚠ 주의 — 고려 필요 (판단·결정 보류, 사용자 2026-11-27 «일단 주의사항이나 고려필요로 두고서 관련판단 및 결정은 보류»):
    //   fingerFastSearch() 는 라이브러리 안에서 0번 페이지부터 0x00A3(163)칸만 찾는다 (Adafruit_Fingerprint.cpp 의 HISPEEDSEARCH 인자).
    //   센서가 답한 용량은 300칸(보드 2026-11-25)이고 등록은 next_id 가 용량을 넘을 때까지 받으므로, 163번 칸부터 저장한 지문은 저장은 돼도 여기서 못 찾는다.
    //   지운 번호를 다시 쓰지 않아 등록·지우기를 되풀이해도 번호가 올라간다. 고치는 안(용량까지 찾는 fingerSearch() · 등록 상한을 162 로)은 정하지 않았다.
    p = finger.fingerFastSearch();
    if (p == FINGERPRINT_OK) {
        char detail[24];
        fpStats.touches++;
        fpStats.matched++;
        if (fpTries > 1) fpStats.matchedRetry++;
        fpStats.confSum += finger.confidence;
        if (finger.confidence < fpStats.confMin) fpStats.confMin = finger.confidence;
        if (finger.confidence > fpStats.confMax) fpStats.confMax = finger.confidence;
        fpTries = 0;
        fpSawNoMatch = false;
        fpSawSearchErr = false;
        fpWaitLift = true;                 // 한 번 판정한 손가락은 뗄 때까지 다시 판정하지 않는다 (틀린 횟수는 열림 전이에서 fpOnSafeOpened 가 지운다)
        snprintf(detail, sizeof(detail), "id=%u,conf=%u", finger.fingerID, finger.confidence);
        Serial.printf("[FP] 일치 id=%u 신뢰도=%u\n", finger.fingerID, finger.confidence);
        fpTraceAdd("M");
        snprintf(fpVerdict, sizeof(fpVerdict), "일치 id=%u", finger.fingerID);
        fpTouchEnd();
        char note[17];
        snprintf(note, sizeof(note), "FINGER OK #%u", finger.fingerID);
        lcdNote(note);
        notifyOk();
        publishEvent("FP_MATCH", detail);
        changeState(STATE_OPENING_WINDOW, "FINGERPRINT_VERIFIED");
        tempPullNow("지문");   // ⚠ 임시 ③ — 뚜껑 스위치 없이 바로 솔레노이드 (TEMP_LOCK_NO_LID 일 때만)
    } else if (p == FINGERPRINT_NOTFOUND) {
        fpTraceAdd("NF");
        fpSawNoMatch = true;
        if (fpTries >= fpRetryFrames) fpTouchFinish(true);
    } else {
        Serial.printf("[FP] 검색 실패 (코드 %u)\n", p);   // 센서 통신 오류 등 — 횟수에 넣지 않고 로그만
        fpTraceAddCode('S', p);
        fpSawSearchErr = true;
        if (fpTries >= fpRetryFrames) fpTouchFinish(true);
    }
}

// 금고가 열렸을 때 (6-1 pinOnSafeOpened 가 부른다) — 틀린 횟수·제한·봉인을 지운다.
// 봉인 중에는 지문으로 못 여니, 여기 오는 것은 키패드·디스코드(또는 개발용 시리얼)로 연 때다 — 그래서 지문 봉인이 풀린다
void fpOnSafeOpened(const char* reason) {
    if (fpFailCount == 0 && !fpLockedOut && !fpSealed) return;
    Serial.printf("[FP] 금고가 열려(%s) 틀린 횟수 %u → 0%s%s\n", reason, fpFailCount,
                  fpLockedOut ? " · 읽기 제한 풀림" : "", fpSealed ? " · 지문 봉인 풀림" : "");
    if (fpSealed) publishEvent("FP_UNSEALED", reason);
    fpFailCount = 0;
    fpLockedOut = false;
    fpSealed = false;
    fpStore.putUChar("fails", 0);
    fpStore.putUInt("lockms", 0);
    fpStore.putBool("sealed", false);
}

// 시리얼 'n' — 센서에 등록된 지문 수
void fpCountCommand() {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    if (finger.getTemplateCount() == FINGERPRINT_OK) {
        Serial.printf("[FP] 등록된 지문 %u개\n", finger.templateCount);
    } else {
        Serial.println("[FP] 등록된 지문 수를 읽지 못했습니다");
    }
}

// 센서 안 지문 번호 목록을 서버로 — 서버↔금고 지문 메시지의 FP_SLOTS «part=1/1,ver=0,cap=300,n=2,ids=1.2».
//   서버는 이 목록이 있어야 «주인 없는 지문» 을 보여 주고 사람에 묶는다 (2026-11-29 전에는 금고가 안 보내 목록이 비어 있었다).
//   금고는 서버가 보내는 표(FP_ROW)를 아직 받지 않으므로 ver=0. 번호는 다시 쓰지 않아 1 ~ next_id-1 만 훑고,
//   센서가 알린 개수를 다 찾으면 멈춘다. 한 줄에 FP_SLOTS_PER_PART 개씩 나눠 보낸다 (사건 한 건 256바이트 안)
#define FP_SLOTS_PER_PART 12
#define FP_SLOTS_SCAN_MAX 64
void fpSendSlots() {
    if (!fpAvailable) return;
    if (finger.getTemplateCount() != FINGERPRINT_OK) {
        Serial.println("[FP] 등록 수를 못 읽어 지문 목록을 서버에 보내지 않았습니다");
        return;
    }
    uint16_t want = finger.templateCount;
    uint16_t top = fpNextId > 1 ? fpNextId - 1 : 0;
    if (top > finger.capacity) top = finger.capacity;
    uint16_t ids[FP_SLOTS_SCAN_MAX];
    uint16_t n = 0;
    for (uint16_t id = 1; id <= top && n < want && n < FP_SLOTS_SCAN_MAX; id++) {
        if (finger.loadModel(id) == FINGERPRINT_OK) ids[n++] = id;
    }
    uint16_t parts = n ? (n + FP_SLOTS_PER_PART - 1) / FP_SLOTS_PER_PART : 1;
    for (uint16_t k = 0; k < parts; k++) {
        char detail[120];
        int len = snprintf(detail, sizeof(detail), "part=%u/%u,ver=0,cap=%u,n=%u,ids=",
                           (unsigned)(k + 1), (unsigned)parts, (unsigned)finger.capacity, (unsigned)n);
        for (uint16_t j = k * FP_SLOTS_PER_PART; j < n && j < (k + 1) * FP_SLOTS_PER_PART; j++) {
            len += snprintf(detail + len, sizeof(detail) - len, "%s%u", j == k * FP_SLOTS_PER_PART ? "" : ".", (unsigned)ids[j]);
        }
        publishEvent("FP_SLOTS", detail);
    }
    Serial.printf("[FP] 지문 목록을 서버로 보냄 — %u개 (센서가 알린 수 %u%s)\n", (unsigned)n, (unsigned)want,
                  n < want ? " · 다 못 찾음: 번호가 next_id 위에 있거나 64개를 넘음" : "");
}

// 관리자 메뉴 2 — 지문 한 개 지우기. 이벤트는 서버↔금고 지문 메시지의 FP_DELETED (원래 비어 있던 번호도 센서가 OK 면 지운 것으로 본다).
// 번호는 다시 쓰지 않는다 — 다음 등록은 계속 next_id 부터 (지운 자리는 «전부 삭제» 때 비워진다)
bool fpDeleteOne(uint16_t id) {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return false;
    }
    if (id < 1 || id > finger.capacity) {
        Serial.printf("[FP] %u번은 지울 수 없는 번호 (1~%u)\n", id, finger.capacity);
        return false;
    }
    uint8_t r = finger.deleteModel(id);
    if (r != FINGERPRINT_OK) {
        Serial.printf("[FP] %u번 삭제 실패 (코드 %u)\n", id, r);
        return false;
    }
    char detail[16];
    snprintf(detail, sizeof(detail), "id=%u", id);
    Serial.printf("[FP] %u번 삭제 완료\n", id);
    publishEvent("FP_DELETED", detail);
    return true;
}

// 시리얼 'X'(대문자 — 실수 방지) — 센서 안 지문을 전부 지우고 번호를 1부터 다시 매긴다
void fpClearCommand() {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    if (finger.emptyDatabase() == FINGERPRINT_OK) {
        fpNextId = 1;
        fpStore.putUShort("next_id", fpNextId);
        Serial.println("[FP] 전부 삭제 완료");
        publishEvent("FP_CLEARED", "all");
    } else {
        Serial.println("[FP] 전부 삭제 실패");
    }
}

// 시리얼 'p' — 지금까지 판정한 터치의 통계 (설정을 바꾸면 자동으로 지워진다)
void fpPrintStats() {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    if (fpStats.touches == 0) {
        Serial.printf("[FP 통계] 아직 판정한 터치 없음 · 보안 단계 %u · 터치당 시도 %u회\n", finger.security_level, fpRetryFrames);
        return;
    }
    unsigned long firstOnly = fpStats.matched - fpStats.matchedRetry;
    Serial.printf("[FP 통계] 터치 %lu · 일치 %lu (그중 다시 찍어서 %lu) · 불일치 %lu · 짧은 불일치 %lu · 특징 추출 실패 %lu · 검색 오류 %lu · 일치율 %lu%% (첫 사진만이면 %lu%%)",
                  fpStats.touches, fpStats.matched, fpStats.matchedRetry, fpStats.mismatched, fpStats.shortNoMatch,
                  fpStats.featFail, fpStats.searchErr,
                  fpStats.matched * 100UL / fpStats.touches, firstOnly * 100UL / fpStats.touches);
    if (fpStats.matched > 0) {
        Serial.printf(" · 신뢰도 최소 %u 평균 %lu 최대 %u", fpStats.confMin, fpStats.confSum / fpStats.matched, fpStats.confMax);
    }
    Serial.printf(" · 보안 단계 %u · 터치당 시도 %u회\n", finger.security_level, fpRetryFrames);
}

// 시리얼 '1'~'5' — 센서 보안 단계를 바꾼다. 쓴 뒤 다시 읽어 센서가 받았는지 보인다. 재 보는 용도라 저장하지 않는다
//   (다음 부팅 때는 웹 «지문 보안 강도» 저장값 — 없으면 처음 값 FP_SECURITY_LEVEL — 으로 되돌린다)
void fpSetSecurityLevelCommand(uint8_t level) {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    uint8_t sr = finger.setSecurityLevel(level);
    finger.getParameters();
    Serial.printf("[FP] 보안 단계 %u 요청 (쓰기 응답 코드 %u, 센서가 답한 값 %u) — 통계를 지웁니다\n", level, sr, finger.security_level);
    fpResetStats();
}

// 웹 «지문 보안 강도» 저장 — 금고 태스크에서만 부른다 (잠김·등록 중 아님 확인은 부르는 쪽 src/web_admin.cpp).
//   센서에 쓰고 다시 읽어 받았는지 본 뒤에만 NVS 에 저장한다. 센서가 안 받았거나 저장에 실패하면 센서를 전 값으로 되돌린다.
//   같은 값이어도 센서가 시리얼 '1'~'5' 로 다른 단계에 가 있으면 다시 쓴다
FpSecResult fpSecSet(uint8_t lv) {
    if (!fpSecValid(lv)) return FPSEC_BAD;
    if (!fpAvailable) return FPSEC_NO_SENSOR;
    if (finger.getParameters() != FINGERPRINT_OK) return FPSEC_SENSOR_FAIL;
    const uint16_t sensorBefore = finger.security_level;
    if (lv == fpSecLevel && sensorBefore == lv) return FPSEC_SAME;
    uint8_t sr = finger.setSecurityLevel(lv);
    uint8_t gr = finger.getParameters();
    if (gr != FINGERPRINT_OK || finger.security_level != lv) {
        Serial.printf("[FP] ⚠ 센서가 보안 단계 %u 를 받지 않았습니다 (쓰기 응답 코드 %u, 다시 읽기 %u, 센서가 답한 값 %u)\n",
                      lv, sr, gr, finger.security_level);
        if (sensorBefore >= 1 && sensorBefore <= 5) {
            finger.setSecurityLevel((uint8_t)sensorBefore);
            finger.getParameters();
        }
        return FPSEC_SENSOR_FAIL;
    }
    if (fpStore.putUChar("seclv", lv) != sizeof(uint8_t)) {
        finger.setSecurityLevel(fpSecLevel);   // 저장 못 했으면 센서도 저장된 값으로 — 다시 켜도 같은 값이 되게
        finger.getParameters();
        return FPSEC_NVS_FAIL;
    }
    fpSecLevel = lv;
    fpResetStats();   // 통계의 일치율·신뢰도는 단계마다 따로 봐야 한다 (시리얼 '1'~'5' 와 같다)
    return FPSEC_SAVED;
}

// 시리얼 't' — 터치당 시도 횟수를 1 → 3 → 5 → 1 로 돌린다 (다음 부팅 때는 상수 FP_RETRY_FRAMES 로 되돌아간다)
void fpCycleRetryCommand() {
    if (!fpAvailable) {
        Serial.println("[FP] 센서가 없어 실행하지 않음");
        return;
    }
    fpRetryFrames = (fpRetryFrames == 1) ? 3 : (fpRetryFrames == 3 ? 5 : 1);
    Serial.printf("[FP] 터치당 시도 %u회로 바꿈 — 통계를 지웁니다\n", fpRetryFrames);
    fpResetStats();
}

uint16_t fpCapacity() {
    return finger.capacity;
}


// 디버그 모드가 읽는 값 (include/fingerprint.h FpDbg — 금고 태스크에서 부른다). 지문 원본·템플릿은 넣지 않는다
void fpDebug(FpDbg* o) {
    unsigned long now = millis();
    o->avail = fpAvailable;
    o->lost = fpLost;
    o->sealed = fpSealed;
    o->lockedOut = fpLockedOut;
    o->fails = fpFailCount;
    o->lockLeftS = (fpLockedOut && (long)(fpLockoutUntil - now) > 0) ? (fpLockoutUntil - now) / 1000 : 0;
    o->noReply = fpNoReply;
    o->enrollStage = (uint8_t)fpEnrollStage;
    o->nextId = fpNextId;
    o->retryFrames = fpRetryFrames;
    o->minFrames = fpMinFrames;
    o->touches = fpStats.touches;
    o->matched = fpStats.matched;
    o->matchedRetry = fpStats.matchedRetry;
    o->mismatched = fpStats.mismatched;
    o->featFail = fpStats.featFail;
    o->searchErr = fpStats.searchErr;
    o->shortNoMatch = fpStats.shortNoMatch;
    o->confMin = fpStats.matched ? fpStats.confMin : 0;
    o->confMax = fpStats.confMax;
    o->confAvg = fpStats.matched ? (uint16_t)(fpStats.confSum / fpStats.matched) : 0;
}
