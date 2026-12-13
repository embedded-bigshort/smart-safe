// 6-1. 키패드 (4×4) · 비밀번호 열기 — 설명은 include/keypad.h (main.cpp 에서 2026-11-29 옮김 · 동작은 그대로)
#include <Arduino.h>
#include <Preferences.h>
#include "mbedtls/pkcs5.h"
#include <esp_system.h>
#include "lcd.h"
#include "notify.h"
#include "fingerprint.h"
#include "pins.h"
#include "config.h"
#include "fsm.h"
#include "keypad.h"
#include "security.h"     // 일회용 비밀번호 암호문 풀기 (tempPinDecrypt)
#include "solenoid.h"     // solenoidOn — tempPullNow 가 통전
#include <WiFi.h>         // 관리자 메뉴 6 — 지금 IP
#include "web_admin.h"    // webSetupActive — 설정 모드가 이미 열렸나
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤

// main.cpp 에 있는 것
extern volatile bool wifiSetupRequest; // 관리자 메뉴 6 → # — 통신 태스크가 설정 모드를 연다 (Wi-Fi 는 통신 태스크만 만진다 — docs/tasks.md 규칙 5)
extern unsigned long lidClosedSince;   // 뚜껑 스위치 닫힘이 시작된 시각 (tempPullNow 가 지운다)
uint32_t battUsedS();                  // 6-2 — 지금 배터리로 비상 모드에 있던 누적 초
void battReplaced();                   // 6-2 — 관리자 메뉴 5 → # (새 배터리)
// ==========================================
// 6-1. 키패드 (4×4) · 비밀번호 열기
// ==========================================
// 스캔 = 시험 스케치 v2.8 그대로 (16키 실물 확인 2026-11-27): 행(1~4번 선) = 입력 풀업, 열(5~8번 선) = 한 줄씩 LOW, 30ms 흔들림 거르기.
// 비밀번호 — 해시로만 저장 · 등급 A 관리자 / U 사용자 · 로컬 관리자 0000, 그리고 입력 실패 제한을 따른다:
//  - 계정 = 0번 로컬 관리자(등급 A · 지울 수 없고 비번만 바꾼다) + 1~PIN_USER_MAX 번 사용자 비번(등급 U).
//    NVS 이름공간 "pin" 의 키 acc0~ 에 계정마다 PBKDF2-HMAC-SHA256(비번, 계정마다 무작위 소금값)만 둔다. 비번·누른 숫자는 시리얼에도 찍지 않는다(자릿수만).
//  - 첫 부팅(관리자 계정이 없을 때) 관리자를 출고 비번 0000 으로 만든다 (사용자 2026-11-27 «넣고 어드민 계정히나 만들어둬»).
//    출고 비번인 동안 관리자 비번으로는 금고가 열리지 않는다 — 0000 은 누구나 아는 값이라서 (첫 로그인 때 반드시 바꾸게 한다).
//  - 키패드 열기 = 사용자 비번 또는 바꾼 관리자 비번. 열 수 있는 비번이 하나도 없으면 꺼져 있다 (LCD «NO PIN: HOLD *»).
//  - 비번·지문 등록·지우기는 금고 안 관리자 메뉴(* 2초 → 관리자 비번 → 번호 메뉴 — 아래 «관리자 메뉴» 주석)에서 한다 (사용자 2026-11-27
//    «원격지문 등록은 보류하고 일단 임베디드 하드웨어 안에서 가능하게끔 만들고 나중에 추가 하는걸로»). 디스코드에서 시작하는 등록은 아직 없다.
//    USB 시리얼 k = 사용자 비번 추가(숫자는 키패드로 두 번) · K = 출고 상태로(사용자 비번 전부 지움 · 관리자 0000) — 둘 다 개발용.
//  - 잠김 상태에서만 받는다: 숫자 → # 확인 · * 지움(2초 누르면 관리자 메뉴) · 손을 떼고 PIN_ENTRY_IDLE_MS 지나면 지움. A~D 는 아직 기능 없음.
//  - 틀린 횟수 제한: 5·10회 5분 · 15회 30분 · 20·25회 5분 · 30회 봉인. 횟수·제한·봉인은 NVS 에 둬 재부팅해도 이어진다.
//    봉인은 디스코드 원격 열기로만 풀린다. 금고가 열리면(어느 방법이든) 키패드·지문 틀린 횟수는 0 이 된다.
//  - 디스코드 알림은 지문과 같은 꼴로 제한·봉인·봉인 풀림 때만 보낸다 (사용자 2026-12-13 «5분간 키패드가 잠겼다 … 같은 알림을 장치와 서버 로직에 반영»):
//    PIN_LOCKOUT «300s fails=5»(15번째는 1800s) · PIN_SEALED «fails=30» · PIN_UNSEALED <연 방법>. 틀릴 때마다는 안 보낸다(부저·RGB 만).
//    이름이 PIN_ 로 시작하면 리스너가 금고 상태로 읽지 않는다 (PIN_TEMP_ 는 일회용 비밀번호 몫이라 피한다).
//  - 자릿수 4~8 · 입력 대기 10초 · 등록 단계 30초는 사용자 2026-11-27 «이렇게 일단 설정하고 실제 테스트나 최종 시연전 팀안에서 시연에서 확인 하면 좋을듯함»
//    — 값은 그대로 두고 최종 시연 전 팀 안에서 확인한다.
const char KEYPAD_MAP[4][4] = {{'1', '2', '3', 'A'}, {'4', '5', '6', 'B'}, {'7', '8', '9', 'C'}, {'*', '0', '#', 'D'}};
const unsigned long KEY_DEBOUNCE_MS   = 30;     // 시험 스케치와 같은 값
const unsigned long KEY_SETTLE_US     = 50;     // 열을 내린 뒤 행을 읽기까지 기다림 — 2026-11-28 10 → 50µs (keypadScan 주석)
const unsigned long KEY_SHORT_MS      = 80;     // 이보다 짧게 눌렸다 떨어진 키는 기록한다 (유령 키 의심 — 사람 손은 보통 이보다 길다, 에이전트 판단)
const uint8_t       PIN_MIN_LEN       = 4;      // 임시값 — 최종 시연 전 팀 안에서 확인 (자릿수는 아직 정하지 않음)
const uint8_t       PIN_MAX_LEN       = 8;      // 임시값 — 최종 시연 전 팀 안에서 확인
const unsigned long PIN_ENTRY_IDLE_MS = 10000;  // 임시값 — 치다 만 숫자를 지우는 시간 (최종 시연 전 팀 안에서 확인)
const unsigned long PIN_SETUP_STEP_MS = 30000;  // 임시값 — 등록·관리자 메뉴 단계마다 키를 기다리는 시간 (최종 시연 전 팀 안에서 확인)
const unsigned long ADMIN_HOLD_MS     = 2000;   // 임시값 — * 를 이만큼 누르고 있으면 관리자 비번 입력으로 (최종 시연 전 팀 안에서 확인)
const uint32_t      PIN_KDF_ROUNDS    = 2000;   // 임시값 — 보드에서 «확인 N ms» 기록을 보고 고른다 (느린 해시는 대입을 늦출 뿐, 막지는 못함)
const uint8_t       PIN_SEAL_AT       = 30;     // 이 횟수에서 봉인
const char          PIN_FACTORY[]     = "0000"; // 출고 관리자 비번 (사용자 지시 2026-11-27) — 이것도 해시로만 저장된다
#define PIN_SALT_LEN 16
#define PIN_HASH_LEN 32
#define PIN_USER_MAX 4                          // 임시값 — 사용자 비번 칸 수 (열 때 칸마다 해시를 한 번씩 계산하므로 늘리면 확인이 느려진다)
#define PIN_ACC_MAX  (1 + PIN_USER_MAX)         // 0번 = 관리자
const uint8_t PIN_GRADE_ADMIN = 'A', PIN_GRADE_USER = 'U';

struct PinAccount {                   // NVS 에 통째로 (키 acc0 ~ acc4)
    uint8_t  used;
    uint8_t  grade;                   // 'A' 관리자 · 'U' 사용자
    uint8_t  factory;                 // 1 = 출고 비번 그대로 (관리자만) — 이 비번으로는 열지 않는다
    uint8_t  reserved;
    uint32_t rounds;
    uint8_t  salt[PIN_SALT_LEN];
    uint8_t  hash[PIN_HASH_LEN];
};

Preferences pinStore;                 // 키: acc0~acc4 · fails · lockms · sealed
PinAccount pinAcc[PIN_ACC_MAX];
uint16_t pinFails = 0;                // 틀린 횟수 (금고가 열리면 0)
bool pinSealed = false;               // 30회 봉인 — 디스코드 원격 열기로만 풀림
bool pinLocked = false;               // 5분·30분 제한 중
unsigned long pinLockUntil = 0;

char keyBuf[PIN_MAX_LEN + 1];         // 지금 치고 있는 숫자 (확인·지움·시간 초과 때 0 으로 덮는다)
uint8_t keyLen = 0;
unsigned long keyLastAt = 0;
int8_t keyRaw = -1, keyStable = -1;
unsigned long keyRawSince = 0;

unsigned long keyDownAt = 0;          // 지금 누르고 있는 키를 누른 시각 (* 길게)
bool keyHoldDone = false;

// 키패드 단계 — 평소(비번 열기) 말고는 전부 금고 앞의 관리자가 쓰는 단계다 (시리얼 k 의 새 비번만 USB 에서 시작)
enum KeyMode {
    KM_NORMAL,        // 잠김 상태에서 비번 열기
    KM_ADMIN_AUTH,    // * 길게 → 관리자 비번
    KM_MENU,          // 번호 메뉴
    KM_PIN_FIRST,     // 새 비번 첫 번째 (관리자 바꾸기 · 사용자 추가 · 시리얼 k)
    KM_PIN_SECOND,    // 새 비번 한 번 더
    KM_FP_DEL,        // 지울 지문 번호
    KM_PIN_DEL,       // 지울 사용자 비번 번호
    KM_FP_ENROLL,     // 지문 등록 중 (6 의 fpEnrollStep 이 진행 — 끝나면 메뉴로)
    KM_BATT,          // 새 배터리로 바꿨나 확인 (# = 예 · * = 돌아가기)
    KM_WIFI           // 6 — 지금 IP 보기 · # = 설정용 Wi-Fi 열기 · * = 돌아가기
};
KeyMode keyMode = KM_NORMAL;
unsigned long keyModeAt = 0;          // 이 단계에서 마지막으로 키를 누른 시각 (PIN_SETUP_STEP_MS 동안 안 누르면 닫는다)
uint8_t pinTarget = 0;                // 새 비번을 걸 계정 번호
bool keyModeFromMenu = false;         // 새 비번 단계가 끝나면 메뉴로 돌아가나 (시리얼 k 로 시작했으면 아니다)
bool pinForcedChange = false;         // 출고 비번으로 들어와 관리자 비번을 바꾸는 중 — 바꿔야 메뉴가 열린다
char pinSetupFirst[PIN_MAX_LEN + 1];

static void keyBufClear() {
    memset(keyBuf, 0, sizeof(keyBuf));
    keyLen = 0;
}

// 틀린 횟수 → 제한 시간. 0 = 제한 없음 (봉인은 따로)
static unsigned long pinLockoutFor(uint16_t fails) {
    switch (fails) {
        case 5: case 10: case 20: case 25: return 5UL * 60UL * 1000UL;
        case 15:                           return 30UL * 60UL * 1000UL;
        default:                           return 0;
    }
}

static bool pinDerive(const char* pin, const uint8_t* salt, uint32_t rounds, uint8_t* out) {
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    int rc = mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    if (rc == 0) {
        rc = mbedtls_pkcs5_pbkdf2_hmac(&ctx, (const unsigned char*)pin, strlen(pin), salt, PIN_SALT_LEN, rounds, PIN_HASH_LEN, out);
    }
    mbedtls_md_free(&ctx);
    return rc == 0;
}

static bool sameBytes(const uint8_t* a, const uint8_t* b, size_t n) {   // 걸린 시간으로 어디서 틀렸는지 안 드러나게 끝까지 비교
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}

static void pinAccKey(char* key, size_t len, uint8_t i) {
    snprintf(key, len, "acc%u", (unsigned)i);
}

static bool pinAccStore(uint8_t i) {
    char key[8];
    pinAccKey(key, sizeof(key), i);
    if (!pinAcc[i].used) {
        if (pinStore.isKey(key)) pinStore.remove(key);
        return true;
    }
    return pinStore.putBytes(key, &pinAcc[i], sizeof(PinAccount)) == sizeof(PinAccount);
}

// 계정 i 에 비번을 새로 건다 (소금값도 새로) — 해시에 걸린 ms, 실패면 -1
static long pinAccSet(uint8_t i, const char* pin, uint8_t grade, bool factory) {
    PinAccount a;
    memset(&a, 0, sizeof(a));
    a.used = 1;
    a.grade = grade;
    a.factory = factory ? 1 : 0;
    a.rounds = PIN_KDF_ROUNDS;
    esp_fill_random(a.salt, PIN_SALT_LEN);
    unsigned long t0 = millis();
    bool ok = pinDerive(pin, a.salt, a.rounds, a.hash);
    long ms = (long)(millis() - t0);
    if (ok) {
        pinAcc[i] = a;
        ok = pinAccStore(i);
    }
    memset(&a, 0, sizeof(a));
    return ok ? ms : -1;
}

static void pinMakeFactoryAdmin() {
    long ms = pinAccSet(0, PIN_FACTORY, PIN_GRADE_ADMIN, true);
    if (ms >= 0) {
        Serial.printf("[계정] 관리자 계정을 출고 비번(0000)으로 만들었습니다 (해시 %u회 반복 %ld ms) — 바꾸기 전에는 이 비번으로 금고가 열리지 않습니다\n",
                      (unsigned)PIN_KDF_ROUNDS, ms);
    } else {
        Serial.println("[계정] 관리자 계정을 만들지 못했습니다 (해시 계산 또는 NVS 저장 실패) — 다음 부팅 때 다시 만듭니다");
    }
}

// 친 비번과 맞는 계정 번호 (없으면 -1). 쓰는 칸은 맞는 것을 찾은 뒤에도 끝까지 계산한다 — 걸린 시간으로 몇 번 칸인지 덜 드러나게
static int pinMatch(const char* pin, unsigned long* msOut) {
    int found = -1;
    uint8_t h[PIN_HASH_LEN];
    unsigned long t0 = millis();
    for (uint8_t i = 0; i < PIN_ACC_MAX; i++) {
        if (!pinAcc[i].used) continue;
        if (pinDerive(pin, pinAcc[i].salt, pinAcc[i].rounds, h) && sameBytes(h, pinAcc[i].hash, PIN_HASH_LEN) && found < 0) found = i;
    }
    memset(h, 0, sizeof(h));
    if (msOut) *msOut = millis() - t0;
    return found;
}

static bool pinCanOpen() {            // 열 수 있는 비번이 하나라도 있나 (출고 비번 관리자는 못 연다)
    for (uint8_t i = 0; i < PIN_ACC_MAX; i++) {
        if (pinAcc[i].used && !pinAcc[i].factory) return true;
    }
    return false;
}

static uint8_t pinUserCount() {
    uint8_t n = 0;
    for (uint8_t i = 1; i < PIN_ACC_MAX; i++) if (pinAcc[i].used) n++;
    return n;
}

// 사용자 비번 칸 목록을 서버로 (PIN_SLOTS «n=2,ids=1.3») — 금고는 칸 번호만 알고, 사람과 묶는 것은 서버 원장이 한다
//   (사용자 2026-11-29 «비번이나 지문 같은걸 등록하고 등록된 구분하는 번호 를 기반으로 디코 안에서 이거는 누구꺼다 … 설정» → 판단 «그렇게 판단대로 해»).
//   부팅·추가·지우기·출고 상태·서버 요청(FP_SYNC) 때 보낸다. 0번(로컬 관리자)은 묶지 않으므로 넣지 않는다
void pinSendSlots() {
    char detail[48];
    int len = snprintf(detail, sizeof(detail), "n=%u,ids=", (unsigned)pinUserCount());
    bool first = true;
    for (uint8_t i = 1; i < PIN_ACC_MAX && len < (int)sizeof(detail) - 4; i++) {
        if (!pinAcc[i].used) continue;
        len += snprintf(detail + len, sizeof(detail) - len, "%s%u", first ? "" : ".", (unsigned)i);
        first = false;
    }
    publishEvent("PIN_SLOTS", detail);
}

static int pinFreeUserSlot() {
    for (uint8_t i = 1; i < PIN_ACC_MAX; i++) if (!pinAcc[i].used) return i;
    return -1;
}

void pinLoad() {
    pinStore.begin("pin", false);
    for (uint8_t i = 0; i < PIN_ACC_MAX; i++) {
        char key[8];
        pinAccKey(key, sizeof(key), i);
        memset(&pinAcc[i], 0, sizeof(PinAccount));
        if (pinStore.isKey(key) && pinStore.getBytes(key, &pinAcc[i], sizeof(PinAccount)) != sizeof(PinAccount)) {
            memset(&pinAcc[i], 0, sizeof(PinAccount));
            Serial.printf("[계정] %u번 계정 기록이 깨져 비웁니다\n", (unsigned)i);
        }
    }
    // 옛 판(비번 하나 — 키 salt·hash·rounds)이 남아 있으면 사용자 1번으로 옮긴다 (그 비번으로 계속 열리게)
    if (pinStore.isKey("hash") || pinStore.isKey("salt")) {
        PinAccount a;
        memset(&a, 0, sizeof(a));
        if (!pinAcc[1].used && pinStore.isKey("hash") && pinStore.isKey("salt") &&
            pinStore.getBytes("hash", a.hash, PIN_HASH_LEN) == PIN_HASH_LEN &&
            pinStore.getBytes("salt", a.salt, PIN_SALT_LEN) == PIN_SALT_LEN) {
            a.used = 1;
            a.grade = PIN_GRADE_USER;
            a.rounds = pinStore.getUInt("rounds", PIN_KDF_ROUNDS);
            pinAcc[1] = a;
            pinAccStore(1);
            Serial.println("[계정] 옛 판의 비번 하나를 사용자 1번으로 옮겼습니다");
        }
        memset(&a, 0, sizeof(a));
        if (pinStore.isKey("hash")) pinStore.remove("hash");
        if (pinStore.isKey("salt")) pinStore.remove("salt");
        if (pinStore.isKey("rounds")) pinStore.remove("rounds");
    }
    if (!pinAcc[0].used) pinMakeFactoryAdmin();

    pinFails = pinStore.getUShort("fails", 0);
    pinSealed = pinStore.getBool("sealed", false);
    uint32_t lockMs = pinStore.getUInt("lockms", 0);
    if (lockMs > 0) {
        // 재부팅 전에 얼마나 남았는지 모른다 — 처음부터 다시 센다 (전원을 뽑아 제한을 줄이지 못하게)
        pinLocked = true;
        pinLockUntil = millis() + lockMs;
    }
    Serial.printf("[키패드] 관리자 비번 %s · 사용자 비번 %u개%s · 틀린 횟수 %u%s%s\n",
                  pinAcc[0].factory ? "출고 비번 그대로 (바꾸기 전에는 관리자 비번으로 안 열림)" : "바꿈",
                  pinUserCount(), pinCanOpen() ? "" : " — 열 수 있는 비번이 없어 키패드 열기 꺼짐",
                  pinFails, pinLocked ? " · 입력 제한 중(재부팅 전부터)" : "", pinSealed ? " · 봉인 중" : "");
    pinSendSlots();   // 서버가 «주인 없는 비번» 을 알게 — 브로커에 붙기 전이면 보관했다가 보낸다
}

void keypadInit() {
    for (int r = 0; r < 4; r++) pinMode(KEYPAD_ROW_PINS[r], INPUT_PULLUP);
    for (int c = 0; c < 4; c++) pinMode(KEYPAD_COL_PINS[c], INPUT);
    pinLoad();
}

static void pinFail() {
    char detail[32];
    pinFails++;
    pinStore.putUShort("fails", pinFails);
    if (pinFails >= PIN_SEAL_AT) {
        pinSealed = true;
        pinStore.putBool("sealed", true);
        snprintf(detail, sizeof(detail), "fails=%u", pinFails);
        Serial.printf("[키패드] 비밀번호 틀림 %u회 — 키패드 봉인 (디스코드 원격 열기로만 풀림)\n", pinFails);
        lcdNote("KEYPAD SEALED", 5000);
        notifyLock();
        publishEvent("PIN_SEALED", detail);
        return;
    }
    unsigned long lock = pinLockoutFor(pinFails);
    if (lock > 0) {
        pinLocked = true;
        pinLockUntil = millis() + lock;
        pinStore.putUInt("lockms", lock);
        snprintf(detail, sizeof(detail), "%lus fails=%u", lock / 1000UL, pinFails);   // 지문 FP_LOCKOUT 과 같은 꼴 («30s fails=5»)
        Serial.printf("[키패드] 비밀번호 틀림 %u회 — %lu분 동안 입력 제한\n", pinFails, lock / 60000UL);
        notifyLock();
        publishEvent("PIN_LOCKOUT", detail);
    } else {
        Serial.printf("[키패드] 비밀번호 틀림 (%u회)\n", pinFails);
        lcdNote("WRONG PIN");
        notifyFail();
    }
}

// 계정 slot 에 새 비번을 저장한다 — 성공하면 틀린 횟수·제한·봉인을 비운다
// (새 비번을 넣는 사람 = 금고 앞의 관리자 — USB 를 꽂았거나 관리자 비번을 댔다. 에이전트 판단)
static bool pinSaveNew(uint8_t slot, const char* pin) {
    long ms = pinAccSet(slot, pin, slot == 0 ? PIN_GRADE_ADMIN : PIN_GRADE_USER, false);
    if (ms < 0) {
        Serial.println("[비밀번호 등록] 해시 계산 또는 NVS 저장 실패 — 저장 안 함");
        lcdNote("PIN SAVE FAIL");
        notifyFail();
        return false;
    }
    pinFails = 0;
    pinLocked = false;
    pinSealed = false;
    pinStore.putUShort("fails", 0);
    pinStore.putUInt("lockms", 0);
    pinStore.putBool("sealed", false);
    char who[24];
    if (slot == 0) snprintf(who, sizeof(who), "관리자");
    else snprintf(who, sizeof(who), "사용자 %u번", (unsigned)slot);
    Serial.printf("[비밀번호 등록] %s 비번 저장 완료 (%u자리 · 해시 %u회 반복 %ld ms)\n", who, (unsigned)strlen(pin), (unsigned)PIN_KDF_ROUNDS, ms);
    char note[24];   // LCD 에는 앞 16자만 (lcdNote 가 자른다)
    if (slot == 0) snprintf(note, sizeof(note), "ADMIN PIN SAVED");
    else snprintf(note, sizeof(note), "PIN SAVED #%u", (unsigned)slot);
    lcdNote(note);
    notifyOk();
    if (slot > 0) pinSendSlots();
    return true;
}

static void keypadModeSet(KeyMode m) {
    keyMode = m;
    keyModeAt = millis();
    keyBufClear();
    lcdRefresh();
}

// 관리자 메뉴·새 비번 단계를 닫고 평소 비번 열기로 돌아간다 — 이유는 시리얼에, note 가 있으면 LCD 2줄에
static void keypadModeClose(const char* why, const char* note) {
    keyMode = KM_NORMAL;
    pinForcedChange = false;
    keyModeFromMenu = false;
    keyBufClear();
    memset(pinSetupFirst, 0, sizeof(pinSetupFirst));
    Serial.printf("[관리자] %s\n", why);
    if (note) lcdNote(note);
    else lcdRefresh();
}

static void adminMenuShow() {
    keypadModeSet(KM_MENU);
    Serial.println("[관리자] 관리자 메뉴 — 1 지문 등록 · 2 지문 지우기 · 3 사용자 비번 추가 · 4 사용자 비번 지우기 · 5 새 배터리 · 6 Wi-Fi(IP 보기·설정용 Wi-Fi 열기) · 0 관리자 비번 바꾸기 · * 나가기");
}

// 새 비번 두 번 치기를 시작한다 — slot 0 = 관리자 비번 바꾸기 · 1~ = 사용자 비번. fromMenu = 끝나면 관리자 메뉴로 돌아간다
static void pinSetupBegin(uint8_t slot, bool fromMenu) {
    memset(pinSetupFirst, 0, sizeof(pinSetupFirst));
    pinTarget = slot;
    keyModeFromMenu = fromMenu;
    keypadModeSet(KM_PIN_FIRST);
}

// 새 비번 단계를 끝낸다 — 출고 비번으로 들어와 바꾸는 중이었으면 바꿨을 때만 메뉴를 연다
static void pinSetupEnd(bool saved) {
    keyBufClear();
    memset(pinSetupFirst, 0, sizeof(pinSetupFirst));
    if (pinForcedChange) {
        if (saved) {
            pinForcedChange = false;
            keyModeFromMenu = false;
            adminMenuShow();
        } else {
            keypadModeClose("출고 비번을 바꾸지 않아 관리자 메뉴를 열지 않았습니다", NULL);
        }
        return;
    }
    if (keyModeFromMenu) {
        keyModeFromMenu = false;
        keypadModeSet(KM_MENU);
    } else {
        keyMode = KM_NORMAL;   // 시리얼 k 로 시작한 것
        lcdRefresh();
    }
}

// 시리얼 'k' — 빈 칸에 사용자 비번 추가 (잠김 상태에서만 · 개발용 — USB 를 꽂을 수 있는 사람 = 관리자로 본다).
// 숫자는 키패드로만 받는다 — 비번이 USB 선으로도 안 지나가게
void pinSetupStartCommand() {
    if (currentState != STATE_LOCKED) {
        Serial.println("[비밀번호 등록] 잠김 상태에서만 등록할 수 있습니다");
        return;
    }
    if (keyMode != KM_NORMAL) {
        Serial.println("[비밀번호 등록] 키패드 관리자 메뉴·등록이 열려 있어 실행하지 않음");
        return;
    }
    int slot = pinFreeUserSlot();
    if (slot < 0) {
        Serial.printf("[비밀번호 등록] 사용자 비번 칸(%u개)이 다 찼습니다 — 관리자 메뉴 4 로 지운 뒤 다시\n", (unsigned)PIN_USER_MAX);
        lcdNote("PIN FULL");
        notifyFail();
        return;
    }
    pinSetupBegin((uint8_t)slot, false);
    Serial.printf("[비밀번호 등록] 사용자 %d번 — 키패드로 새 비밀번호(%u~%u자리)를 치고 # 를 누르세요 (손 떼고 %lu초 지나면 취소)\n", slot, PIN_MIN_LEN, PIN_MAX_LEN,
                  PIN_SETUP_STEP_MS / 1000);
}

// 시리얼 'K'(대문자 — 실수 방지) — 출고 상태로: 사용자 비번 전부 지움 · 관리자 비번 0000 · 틀린 횟수·제한·봉인도 지움 (개발용)
void pinClearCommand() {
    if (keyMode != KM_NORMAL) keypadModeClose("시리얼 K — 열려 있던 관리자 메뉴·등록을 닫았습니다", NULL);
    pinStore.clear();
    memset(pinAcc, 0, sizeof(pinAcc));
    pinFails = 0;
    pinLocked = false;
    pinSealed = false;
    keyBufClear();
    memset(pinSetupFirst, 0, sizeof(pinSetupFirst));
    Serial.println("[비밀번호] 출고 상태로 되돌림 — 사용자 비번 전부 지움 · 틀린 횟수·제한·봉인 지움");
    pinMakeFactoryAdmin();
    lcdNote("PINS RESET");
    pinSendSlots();
}

static void pinSetupSubmit() {
    if (keyLen < PIN_MIN_LEN) {
        Serial.printf("[비밀번호 등록] %u자리 — %u~%u자리여야 합니다. 다시 치세요\n", keyLen, PIN_MIN_LEN, PIN_MAX_LEN);
        lcdNote("NEED 4-8 DIGITS");
        keyBufClear();
        return;
    }
    if (keyMode == KM_PIN_FIRST) {
        memcpy(pinSetupFirst, keyBuf, sizeof(pinSetupFirst));
        keypadModeSet(KM_PIN_SECOND);
        Serial.println("[비밀번호 등록] 같은 비밀번호를 한 번 더 치고 # 를 누르세요");
        return;
    }
    bool saved = false;
    if (strcmp(pinSetupFirst, keyBuf) != 0) {
        Serial.println("[비밀번호 등록] 두 번 친 것이 달라 등록을 취소했습니다");
        lcdNote("PIN MISMATCH");
        notifyFail();
    } else if (pinTarget == 0 && strcmp(keyBuf, PIN_FACTORY) == 0) {
        Serial.println("[비밀번호 등록] 관리자 비번은 출고 비번과 달라야 합니다 — 취소했습니다");
        lcdNote("NOT 0000");
        notifyFail();
    } else {
        int dup = pinMatch(keyBuf, NULL);
        if (dup >= 0 && dup != pinTarget) {
            Serial.printf("[비밀번호 등록] %d번 계정이 이미 쓰는 비번이라 취소했습니다 (같은 비번이 두 계정에 있으면 누가 열었는지 갈리지 않는다)\n", dup);
            lcdNote("PIN IN USE");
            notifyFail();
        } else {
            saved = pinSaveNew(pinTarget, keyBuf);
        }
    }
    pinSetupEnd(saved);
}

// ⚠ 임시 1234# (2026-11-28, 사용자 «그럼 1234# 만 순서대로 눌리면 열리는걸 임시로 넣어줘봐 정상적으로 열린걸로 판정되게 해서»)
//   잠김 상태에서 1234# → 비번이 맞은 것으로 친다(KEYPAD_VERIFIED). 등록된 비번이 없어도 받는다.
//   처음(04:38)에는 곧바로 뚜껑을 당긴 것으로 쳐서 솔레노이드를 켰다 — 뚜껑 스위치가 안 눌리던 때 솔레노이드를 시험하려던 것.
//   14:53 부터는 그 뒤를 계획대로 한다(15초 안에 뚜껑을 당기면 열림 — pinSubmit 의 tempPullNow 는 TEMP_LOCK_NO_LID 일 때만 돈다).
//   열린 뒤 다시 잠그는 길은 아래 TEMP_LOCK_NO_LID 두 가지와, 뚜껑 스위치를 뗐다가 3초 눌러 두기(시리얼이면 'c')다.
//   ⚠ 누구나 아는 값이라 그대로 두면 아무나 연다 — 시험이 끝나면 TEMP_PIN_1234 를 false 로 바꾸거나 이 블록을 지운다.
const bool TEMP_PIN_1234 = false;   // 2026-11-29 끔 — 키패드는 관리자 메뉴 3 으로 등록한 사용자 비번으로만 연다

// ⚠ 임시 잠금 두 가지 (2026-11-28, 사용자 «달려는 있는데 눌리지가 않는 상태라 안달린거랑 진배 없어 그렇게 넣어줘.
//   아니면 임시로 열고나서 oT가 눌렸다 펴짐 판정이 되면 자동으로 잠기게 하던가»)
//   뚜껑 스위치가 닫힌 뚜껑에 눌리지 않아, 열린 뒤 «닫는 중» 으로 못 가고 열림에 머문다(키패드도 잠김에서만 받는다). 그동안 쓰는 길:
//   ① # 를 2초 누르고 있으면 잠김 — 열림·닫는 중·덜 닫힘에서만 (강제 개방 경보 중에는 안 받는다 — 비번 없이 경보를 끄게 되므로)
//   ② 열림에서 걸쇠 신호(OT)가 «나옴 → 들어감 → 나옴» 으로 바뀌면 잠김 — 뚜껑을 닫을 때 걸쇠 혀가 받침에 밀려 들어갔다 튀어나오는 것.
//      열림이 된 직후 TEMP_OT_SETTLE_MS 동안은 보지 않는다 (솔레노이드를 끈 직후 걸쇠가 튀어나오는 것을 닫힘으로 잘못 보지 않게 — 에이전트 판단, ⑥ 참고).
//      뚜껑을 연 채 손으로 혀를 밀었다 놓아도 잠김이 된다 — 임시라 받아들인다.
//   ⚠ 뚜껑 스위치를 제자리에 달면 TEMP_LOCK_NO_LID 를 false 로 바꾼다 (정의는 5 «뚜껑» 절 맨 위 — 뚜껑 처리가 이 절보다 앞에 있어서).
//   ② 는 보드에서 두 번 잠김을 확인했다(2026-11-28 04:54). ① 은 아직 시험하지 않았다.
//   ③ (2026-11-28, 사용자 «야 하면서 디코로 원격열기도 동작하게 만들어라 이거 키패드는 자꾸 안되는게 … 여는데에 너무 시간을 쓰게 된다»)
//      디스코드 원격·지문·사용자 비번으로 인증되면 1234# 처럼 곧바로 당긴 것으로 쳐서 솔레노이드를 켠다 (tempPullNow).
//      스위치가 «눌림 → 풀림» 을 못 내서 15초 열림 대기가 그냥 지나가 다시 잠기던 것을 막는다.
//   ④ (같은 날, 사용자 «지금 스위치를 건들었는데 … 무단접근 처리 되어버렸다») 잠김 중 스위치가 풀려도 강제 개방 경보로 보지 않는다 (lidOnEvent).
//   ⑤ (같은 날, 사용자 «완전히 하이박스 걸쇠까지 걸리면 다시 솔레노이드가 살짝눌릴가능성이 있는데 …») ② 에서 걸쇠가 «들어감» 인 채
//      TEMP_OT_HELD_MS 넘게 그대로면 닫혀 눌린 것으로 보고 잠근다 (사유 TEMP_LATCH_HELD — ② 의 TEMP_LATCH_CLOSED 와 가르려고).
//   ⚠ 남는 빈틈: 열고 나서 뚜껑을 아예 안 열었거나, 솔레노이드가 켜진 4초 안에 열었다 닫았으면(혀가 들어가 있어 받이를 안 탄다)
//      걸쇠가 계속 «나옴» 이라 열림에 머문다 (뚜껑 스위치 없이는 «안 열었음·이미 닫음» 과 «열어 둔 채» 를 가를 수 없다).
//      그때는 # 2초(①)로 잠근다 — 디스코드 버튼 카드는 열림 동안 안 뜬다.
//   ⑥ (같은 날, 사용자 «오픈인데 그냥 열었다 닫았던것 같은데 살짝만 걸쳐노 눌림으로 판정해서 꼬였나») 13:48 열림이 잠김으로 안 갔다.
//      그 뒤 금고가 보낸 원본 값은 걸쇠 0(나옴)·뚜껑 스위치 1 — 눌린 채가 아니라, 닫을 때의 눌림을 못 본 것이다. 열림 직후 안 보는
//      시간이 1.5초라 그 사이에 닫으면 놓쳤다 → 0.3초로 줄였다 (솔레노이드를 끄면 혀는 0.1초 안쪽에 튀어나온다고 보고 — 에이전트 판단).
const unsigned long TEMP_LOCK_HOLD_MS  = 2000;   // # 누르고 있는 시간 (관리자 * 길게와 같은 값)

// ⚠ 임시 ③ — 열림 대기(OPENING_WINDOW)에 막 들어왔으면 곧바로 당긴 것으로 쳐서 솔레노이드 → 열림
void tempPullNow(const char* via) {
    if (!TEMP_LOCK_NO_LID || currentState != STATE_OPENING_WINDOW) return;
    Serial.printf("[임시] ⚠ %s 인증 — 뚜껑 스위치 없이 곧바로 당긴 것으로 쳐서 솔레노이드를 켭니다 (TEMP_LOCK_NO_LID)\n", via);
    lidClosedSince = 0;
    solenoidOn();   // 솔레노이드 통전 tSolMs (끄는 것은 loop() 의 상태 머신 · 안전 상한)
    changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
}

static bool tempPin1234Typed() {
    return TEMP_PIN_1234 && keyLen == 4 && memcmp(keyBuf, "1234", 4) == 0;
}

// ---------- 일회용 비밀번호 (디스코드 «🔑 일회용 비밀번호» 에서 발급 · 1회용 · 동시에 하나) ----------
// 서버가 무작위 6자리를 만들어 기기 키로 암호화해 보낸다 — 명령 PIN_TEMP_SET:<분>:<표식 8자리>:<암호문> (풀기 = src/security.cpp
//   tempPinDecrypt) · 취소 PIN_TEMP_CLEAR:<표식>. 번호는 RAM 에만 두고(다시 켜면 사라진다 — 그쪽이 안전하다, 에이전트 판단),
//   시리얼·서버로 보내는 줄에는 번호를 찍지 않는다(표식·분만). 유효 시간은 금고 시계가 아니라 받은 뒤 millis 로 잰다.
// 쓰면 지우고, 시간이 지나면 지우고, 새로 받으면 전 것을 지운다. 취소는 표식이 지금 번호와 같을 때만 (옛 카드로 새 번호를 못 지우게).
// 틀리게 친 것은 다른 비번과 같이 키패드 틀린 횟수(5·10·15… 제한 · 30회 봉인)에 센다 — 제한·봉인 중에는 임시 번호도 못 친다.
// 서버로 보내는 것(전부 PIN_ 로 시작 — 리스너가 금고 상태로 읽지 않게): PIN_TEMP_SET «tag=,min=,replaced=» · PIN_TEMP_BAD «tag=,why=»
//   · PIN_TEMP_CLEARED «tag=» · PIN_TEMP_GONE «tag=» · PIN_TEMP_USED «tag=» · PIN_TEMP_EXPIRED «tag=,min=»
#define TEMP_PIN_LEN     6
#define TEMP_PIN_TAG_LEN 8
static const uint8_t TEMP_PIN_MINUTES_OK[] = {10, 30, 60};   // 서버 TEMP_PIN_MINUTES 와 같은 값
static char tempPin[TEMP_PIN_LEN + 1];                      // 지금 임시 번호 (없으면 0 으로 덮여 있다)
static char tempTag[TEMP_PIN_TAG_LEN + 1] = "";             // 그 번호의 표식 — 서버 카드·채널 기록과 맞춰 보는 값 (번호가 아니다)
static uint8_t tempMin = 0;
static unsigned long tempSetAt = 0;
static bool tempOn = false;

static bool tempTagOk(const char* tag) {
    if (!tag || strlen(tag) != TEMP_PIN_TAG_LEN) return false;
    for (int i = 0; i < TEMP_PIN_TAG_LEN; i++) if (tag[i] < '0' || tag[i] > '9') return false;
    return true;
}

static bool tempLive(unsigned long now) {   // 부호 있는 차로 잰다 — 받은 시각이 now 보다 1ms 늦어도 «지남» 으로 뒤집히지 않게 (keypadPoll 주석)
    return tempOn && (long)(now - tempSetAt) < (long)tempMin * 60000L;
}

static void tempWipe() {
    memset(tempPin, 0, sizeof(tempPin));
    tempOn = false;
}

void tempPinSetCommand(const char* args, long timestamp, const char* nonce) {
    char buf[40];
    strncpy(buf, args ? args : "", sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char* save = NULL;
    char* minS = strtok_r(buf, ":", &save);
    char* tag = strtok_r(NULL, ":", &save);
    char* cipher = strtok_r(NULL, ":", &save);
    int minutes = minS ? atoi(minS) : 0;
    bool minOk = false;
    for (uint8_t m : TEMP_PIN_MINUTES_OK) if (minutes == m) minOk = true;
    char detail[48];
    char pin[TEMP_PIN_LEN + 1];
    const char* why = !minOk || !tempTagOk(tag) || !cipher ? "FORMAT"
                    : !tempPinDecrypt(cipher, timestamp, nonce, pin, sizeof(pin)) ? "DECRYPT" : NULL;
    if (why) {
        snprintf(detail, sizeof(detail), "tag=%s,why=%s", tempTagOk(tag) ? tag : "-", why);
        memset(buf, 0, sizeof(buf));
        Serial.printf("[일회용 비밀번호] 받은 명령을 못 씀 (%s) — 전 번호는 그대로\n", why);
        publishEvent("PIN_TEMP_BAD", detail);
        return;
    }
    bool replaced = tempOn;
    memcpy(tempPin, pin, sizeof(tempPin));
    memset(pin, 0, sizeof(pin));
    strncpy(tempTag, tag, sizeof(tempTag) - 1);
    tempTag[sizeof(tempTag) - 1] = '\0';
    memset(buf, 0, sizeof(buf));
    tempMin = (uint8_t)minutes;
    tempSetAt = millis();
    tempOn = true;
    Serial.printf("[일회용 비밀번호] 받음 — 표식 %s · %u분 · 1회용%s (번호는 찍지 않음)\n", tempTag, (unsigned)tempMin,
                  replaced ? " · 전 번호는 지움" : "");
    snprintf(detail, sizeof(detail), "tag=%s,min=%u,replaced=%d", tempTag, (unsigned)tempMin, replaced ? 1 : 0);
    publishEvent("PIN_TEMP_SET", detail);
}

void tempPinClearCommand(const char* tag) {
    char detail[24];
    snprintf(detail, sizeof(detail), "tag=%s", tempTagOk(tag) ? tag : "-");
    if (tempLive(millis()) && tempTagOk(tag) && strcmp(tag, tempTag) == 0) {
        tempWipe();
        Serial.printf("[일회용 비밀번호] 취소 — 표식 %s 지움\n", tempTag);
        publishEvent("PIN_TEMP_CLEARED", detail);
    } else {
        Serial.printf("[일회용 비밀번호] 취소 요청 — 표식 %s 는 지금 번호가 아님 (이미 쓰였거나·지났거나·바뀜)\n", tempTagOk(tag) ? tag : "-");
        publishEvent("PIN_TEMP_GONE", detail);
    }
}

// 친 숫자가 살아 있는 임시 번호와 같은가 — 끝까지 비교한다 (걸린 시간으로 몇 번째 숫자에서 틀렸는지 안 드러나게)
static bool tempPinTyped() {
    if (!tempLive(millis()) || keyLen != TEMP_PIN_LEN) return false;
    uint8_t d = 0;
    for (int i = 0; i < TEMP_PIN_LEN; i++) d |= (uint8_t)(keyBuf[i] ^ tempPin[i]);
    return d == 0;
}

static void tempPinOpen() {
    char detail[24];
    snprintf(detail, sizeof(detail), "tag=%s", tempTag);
    tempWipe();   // 1회용
    Serial.printf("[키패드] 일회용 비밀번호 일치 — 표식 %s · 1회용이라 지움\n", tempTag);
    lcdNote("ONE-TIME PIN OK");   // LCD 는 영문 16자 — 15자
    notifyOk();
    publishEvent("PIN_TEMP_USED", detail);   // 열림 전이보다 먼저 — 리스너가 열림 카드에 발급한 사람을 붙이게
    changeState(STATE_OPENING_WINDOW, "TEMP_PIN_VERIFIED");
    tempPullNow("일회용 비밀번호");   // ⚠ 임시 ③
}

// keypadPoll 이 부른다 — 시간이 지난 임시 번호를 지우고 알린다
static void tempPinPoll(unsigned long now) {
    if (!tempOn || tempLive(now)) return;
    char detail[32];
    snprintf(detail, sizeof(detail), "tag=%s,min=%u", tempTag, (unsigned)tempMin);
    tempWipe();
    Serial.printf("[일회용 비밀번호] 만료 — 표식 %s · %u분 지남\n", tempTag, (unsigned)tempMin);
    publishEvent("PIN_TEMP_EXPIRED", detail);
}

static void pinSubmit() {
    if (tempPin1234Typed()) {
        // 2026-11-28 14:53 부터 비번이 맞은 것으로 치는 데까지만 한다 — 그 뒤는 다른 인증과 같이 계획대로(15초 안에 뚜껑을 당기면 열림).
        //   (사용자 «… 계획대로 구성 한거대로 되게 해줘». 그 전에는 뚜껑 스위치가 안 눌려 곧바로 솔레노이드를 켰다.)
        keyBufClear();
        Serial.println("[키패드] ⚠ 임시 1234# — 비번이 맞은 것으로 칩니다. 15초 안에 뚜껑을 당기면 열립니다 (TEMP_PIN_1234 — 시험 뒤 끌 것)");
        lcdNote("TEMP 1234 OK");
        notifyOk();
        changeState(STATE_OPENING_WINDOW, "KEYPAD_VERIFIED");
        tempPullNow("임시 1234");   // TEMP_LOCK_NO_LID 를 다시 켜면 예전처럼 곧바로 솔레노이드
        return;
    }
    unsigned long ms = 0;
    int who = keyLen >= PIN_MIN_LEN ? pinMatch(keyBuf, &ms) : -1;
    bool temp = who < 0 && tempPinTyped();   // 등록된 비번을 먼저 본다 — 숫자가 같으면 그 사람 비번으로 열고 임시 번호는 남긴다
    keyBufClear();
    if (temp) {
        tempPinOpen();
        return;
    }
    if (who < 0 && !pinCanOpen() && !tempOn) {
        // 임시 1234 때문에 숫자를 받았지만 열 수 있는 비번이 아직 없다 — 예전처럼 틀린 횟수에 넣지 않는다
        Serial.println("[키패드] 열 수 있는 비밀번호가 아직 없습니다 (임시 1234# 만 엽니다 · * 를 2초 누르고 관리자 비번 → 메뉴 3 으로 추가)");
        lcdNote("NO PIN: HOLD *");
        notifyFail();
        return;
    }
    if (who >= 0 && pinAcc[who].factory) {
        // 출고 비번(0000)은 누구나 아는 값이라 열지 않는다 — 틀린 횟수에도 넣지 않는다
        Serial.printf("[키패드] 관리자 출고 비번이라 열지 않습니다 — * 를 2초 누르고 관리자 비번을 대면 바꾸는 화면이 나옵니다 (확인 %lu ms)\n", ms);
        lcdNote("CHANGE ADMIN PIN");
        notifyFail();
    } else if (who >= 0) {
        if (who == 0) Serial.printf("[키패드] 비밀번호 일치 (관리자 · 확인 %lu ms)\n", ms);
        else Serial.printf("[키패드] 비밀번호 일치 (사용자 %d번 · 확인 %lu ms)\n", who, ms);
        lcdNote("PIN OK");
        notifyOk();
        char det[12];
        snprintf(det, sizeof(det), "id=%d", who);   // 몇 번 칸인지만 — 누구인지는 서버 원장이 붙인다 (0 = 로컬 관리자)
        publishEvent("PIN_MATCH", det);             // 열림 전이보다 먼저 — 리스너가 카드에 이름을 붙일 수 있게
        changeState(STATE_OPENING_WINDOW, "KEYPAD_VERIFIED");
        tempPullNow("사용자 비번");   // ⚠ 임시 ③
    } else {
        pinFail();
    }
}

// ---------- 금고 안 관리자 메뉴 (키패드·LCD 만으로 — 사용자 2026-11-27 «일단 임베디드 하드웨어 안에서 가능하게끔») ----------
// 들어가기: 잠김 상태에서 * 를 ADMIN_HOLD_MS(2초) 누르고 있음 → LCD «ADMIN LOGIN» → 관리자 비번 + #
//   (독립형 키패드 도어락의 «* + 마스터 비번 + # → 번호 메뉴» 꼴 — 짧게 누른 * 는 지금처럼 «지움» 이라 길게로 갈랐다)
//   - 관리자 비번이 출고 비번(0000)이면 메뉴 대신 «CHANGE 0000 PIN» 화면으로 — 새 관리자 비번을 두 번 쳐야 메뉴가 열린다 (첫 로그인 때 반드시 바꾸게)
//   - 틀린 관리자 비번은 키패드 틀린 횟수(5·10·15… 제한·봉인)에 그대로 센다. 사용자 비번을 댄 것은 세지 않고 «NOT ADMIN PIN» 만
//   - 입력 제한·봉인 중에는 안 열린다. 관리자 지문으로 들어가기는 없다 (지문 등급표 FP_ROW 를 아직 안 받는다 — 서버↔금고 지문 규격 단계)
// 메뉴 (LCD 1줄 «1FP+ 2FP- 5BAT *» · 2줄 «3PIN+ 4PIN- 0ADM»):
//   1 = 지문 등록 (6 의 fpEnrollStart — LCD 안내대로 같은 손가락 두 번, 끝나면 메뉴로) · 2 = 지문 지우기 (번호 + #)
//   3 = 사용자 비번 추가 (빈 칸에 두 번) · 4 = 사용자 비번 지우기 (번호 + #) · 0 = 관리자 비번 바꾸기 · * = 나가기
//   5 = 새 9V 배터리로 바꿈 (# 로 확인 → 6-2 의 배터리 누적을 0 으로 · BATT_REPLACED)
//   어느 단계든 * = 친 숫자 지움, 비었을 때 * = 한 단계 뒤로. 키를 PIN_SETUP_STEP_MS(30초) 안 누르면 닫힌다. 금고가 잠김에서 벗어나도 닫힌다.
// 메뉴 동작은 시리얼에 남긴다 (비번·숫자는 빼고). 서버 이벤트는 지문 등록·지우기(FP_ENROLLED · FP_DELETED)와 비번 칸 목록(PIN_SLOTS)이다.
static void adminLoginStart() {
    if (pinSealed || pinLocked) {
        Serial.println("[관리자] 키패드 입력 제한·봉인 중이라 관리자 메뉴를 열 수 없습니다");
        notifyLock();
        lcdRefresh();
        return;
    }
    keypadModeSet(KM_ADMIN_AUTH);
    notifyMode();   // 짧은 한 음 — 손을 떼도 된다는 뜻 (파랑은 notifyTick 이)
    Serial.println("[관리자] * 길게 — 관리자 비번을 치고 # (* = 지움, 비었을 때 * = 나가기)");
}

static void adminAuthSubmit() {
    unsigned long ms = 0;
    int who = keyLen >= PIN_MIN_LEN ? pinMatch(keyBuf, &ms) : -1;
    keyBufClear();
    if (who == 0) {
        Serial.printf("[관리자] 관리자 인증 (확인 %lu ms)\n", ms);
        notifyOk();
        if (pinAcc[0].factory) {
            Serial.println("[관리자] 관리자 비번이 출고 비번 그대로라 먼저 바꿉니다 — 새 관리자 비번을 두 번 치세요 (바꾸기 전에는 메뉴가 열리지 않음)");
            pinForcedChange = true;
            pinSetupBegin(0, true);
        } else {
            adminMenuShow();
        }
    } else if (who > 0) {
        keypadModeClose("사용자 비번이라 관리자 메뉴를 열지 않았습니다 (틀린 횟수에 안 셈)", "NOT ADMIN PIN");
        notifyFail();
    } else {
        keypadModeClose("관리자 비번 틀림", NULL);
        pinFail();
    }
}

static void adminMenuKey(char k) {
    if (k == '1') {
        if (!fpAvailable) {
            Serial.println("[관리자] 지문 센서가 없어 등록할 수 없습니다");
            lcdNote("NO FP SENSOR");
            notifyFail();
            return;
        }
        fpEnrollStart();                       // 꽉 찼으면 여기서 FULL 로 끝나고 메뉴에 남는다
        if (fpEnrollStage != FP_ENROLL_IDLE) {
            keyMode = KM_FP_ENROLL;
            keyModeAt = millis();
            Serial.printf("[관리자] 지문 등록 %u번 — LCD 안내대로 같은 손가락을 두 번 (끝나면 메뉴로)\n", fpEnrollId);
        }
    } else if (k == '2') {
        if (!fpAvailable) {
            Serial.println("[관리자] 지문 센서가 없어 지울 수 없습니다");
            lcdNote("NO FP SENSOR");
            notifyFail();
            return;
        }
        keypadModeSet(KM_FP_DEL);
        Serial.printf("[관리자] 지울 지문 번호(1~%u)를 치고 # (* = 돌아가기)\n", fpCapacity());
    } else if (k == '3') {
        int slot = pinFreeUserSlot();
        if (slot < 0) {
            Serial.printf("[관리자] 사용자 비번 칸(%u개)이 다 찼습니다 — 4 로 지운 뒤 다시\n", (unsigned)PIN_USER_MAX);
            lcdNote("PIN FULL");
            notifyFail();
            return;
        }
        Serial.printf("[관리자] 사용자 %d번 비번 추가 — 새 비번(%u~%u자리)을 두 번 치세요, 끝은 #\n", slot, PIN_MIN_LEN, PIN_MAX_LEN);
        pinSetupBegin((uint8_t)slot, true);
    } else if (k == '4') {
        if (pinUserCount() == 0) {
            Serial.println("[관리자] 지울 사용자 비번이 없습니다");
            lcdNote("NO USER PIN");
            notifyFail();
            return;
        }
        keypadModeSet(KM_PIN_DEL);
        Serial.printf("[관리자] 지울 사용자 비번 번호(1~%u)를 치고 # (* = 돌아가기)\n", (unsigned)PIN_USER_MAX);
    } else if (k == '0') {
        Serial.printf("[관리자] 관리자 비번 바꾸기 — 새 비번(%u~%u자리)을 두 번 치세요, 끝은 #\n", PIN_MIN_LEN, PIN_MAX_LEN);
        pinSetupBegin(0, true);
    } else if (k == '6') {
        // 지금 IP 를 보고, 필요하면 # 로 그 자리에서 설정용 Wi-Fi 를 연다 (사용자 2026-12-12 «그렇게 넣어줘»)
        //   계기: 9V 배터리가 있으면 12V 를 뺐다 꽂아도 다시 켜지지 않아 설정 모드(부팅 때만 열림)로 못 넘어가고,
        //   폰 핫스팟에 붙이면 그 폰에선 smart-safe-….local 이 안 열려 IP 를 알 길이 없었다
        keypadModeSet(KM_WIFI);
        if (WiFi.status() == WL_CONNECTED) {
            Serial.printf("[관리자] Wi-Fi — '%s' 에 붙어 있음 · IP %s · # = 설정용 Wi-Fi 열기 · * = 돌아가기\n",
                          WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
        } else {
            Serial.printf("[관리자] Wi-Fi — 안 붙어 있음%s · # = 설정용 Wi-Fi 열기 · * = 돌아가기\n", webSetupActive() ? " (설정 모드 열림)" : "");
        }
    } else if (k == '5') {
        keypadModeSet(KM_BATT);
        Serial.printf("[관리자] 새 9V 배터리로 바꿨으면 # (누적 비상 시간 %lu초를 0 으로) · * = 돌아가기\n", (unsigned long)battUsedS());
    } else if (k == '*') {
        keypadModeClose("관리자 메뉴를 닫았습니다", "MENU CLOSED");
    }
}

// 메뉴 2·4 — 번호 + #
static void adminNumberKey(char k, bool digit) {
    uint8_t maxLen = (keyMode == KM_FP_DEL) ? 3 : 1;
    if (digit) {
        if (keyLen < maxLen) keyBuf[keyLen++] = k;
        return;
    }
    if (k == '*') {
        if (keyLen > 0) keyBufClear();
        else keypadModeSet(KM_MENU);
        return;
    }
    if (k != '#' || keyLen == 0) return;
    uint16_t n = (uint16_t)atoi(keyBuf);       // 많아야 세 자리
    char note[24];   // LCD 에는 앞 16자만 (lcdNote 가 자른다)
    if (keyMode == KM_FP_DEL) {
        if (fpDeleteOne((uint16_t)n)) {
            snprintf(note, sizeof(note), "FP #%u DELETED", (unsigned)n);
            notifyOk();
        } else {
            snprintf(note, sizeof(note), "FP DEL FAIL");
            notifyFail();
        }
    } else if (n >= 1 && n <= PIN_USER_MAX && pinAcc[n].used) {
        memset(&pinAcc[n], 0, sizeof(PinAccount));
        pinAccStore((uint8_t)n);
        Serial.printf("[관리자] 사용자 %u번 비번 지움 (남은 사용자 비번 %u개)\n", (unsigned)n, pinUserCount());
        snprintf(note, sizeof(note), "PIN #%u DELETED", (unsigned)n);
        pinSendSlots();
        notifyOk();
    } else {
        Serial.printf("[관리자] 사용자 %u번 비번이 없습니다\n", (unsigned)n);
        snprintf(note, sizeof(note), "NO SUCH PIN");
        notifyFail();
    }
    keypadModeSet(KM_MENU);
    lcdNote(note);
}

// 평소 비번 열기가 아닌 단계(관리자 메뉴·새 비번)의 키
static void adminOnKey(char k, bool digit) {
    switch (keyMode) {
        case KM_ADMIN_AUTH:
            if (digit) {
                if (keyLen < PIN_MAX_LEN) keyBuf[keyLen++] = k;
            } else if (k == '*') {
                if (keyLen > 0) keyBufClear();
                else keypadModeClose("관리자 비번 입력을 그만뒀습니다", "MENU CLOSED");
            } else if (k == '#' && keyLen > 0) {
                adminAuthSubmit();
            }
            break;
        case KM_MENU:
            adminMenuKey(k);
            break;
        case KM_PIN_FIRST:
        case KM_PIN_SECOND:
            if (digit) {
                if (keyLen < PIN_MAX_LEN) keyBuf[keyLen++] = k;
            } else if (k == '*') {
                if (keyLen > 0) {
                    keyBufClear();
                } else {
                    Serial.println("[비밀번호 등록] 새 비번 입력을 그만뒀습니다");
                    pinSetupEnd(false);
                }
            } else if (k == '#') {
                pinSetupSubmit();
            }
            break;
        case KM_FP_DEL:
        case KM_PIN_DEL:
            adminNumberKey(k, digit);
            break;
        case KM_BATT:
            if (k == '#') {
                battReplaced();
                keypadModeSet(KM_MENU);
                lcdNote("BATTERY RESET");
                notifyOk();
            } else if (k == '*') {
                keypadModeSet(KM_MENU);
            }
            break;
        case KM_WIFI:
            if (k == '#') {
                if (webSetupActive()) {
                    Serial.println("[관리자] 설정용 Wi-Fi 는 이미 열려 있습니다");
                    lcdNote("AP ALREADY ON");
                } else {
                    wifiSetupRequest = true;   // 통신 태스크(netStep)가 다음 차례에 연다
                    keypadModeClose("관리자 메뉴 6 — 설정용 Wi-Fi 를 엽니다 (메뉴를 닫음)", "WIFI SETUP AP");
                    notifyOk();
                }
            } else if (k == '*') {
                keypadModeSet(KM_MENU);
            }
            break;
        default:   // KM_FP_ENROLL — 등록은 6 의 fpEnrollStep 이 진행한다 (단계마다 15초가 지나면 저절로 끝난다)
            break;
    }
}

static void keypadOnKey(char k) {
    keyLastAt = millis();
    bool digit = (k >= '0' && k <= '9');
    if (k != '#') buzzClick();   // # 은 뒤따르는 맞음·틀림 소리가 대신한다

    if (keyMode != KM_NORMAL) {                     // 관리자 메뉴·새 비번 단계
        keyModeAt = millis();
        adminOnKey(k, digit);
        lcdRefresh();
        return;
    }

    if (currentState != STATE_LOCKED) return;       // 잠김 상태에서만 비번을 받는다
    if (alarmLock) {                                // 경보 잠금 — 비번·일회용 비밀번호 모두 안 받는다 (관리자 메뉴 * 길게는 받음 — 열지 않으니까)
        lcdNote("UNLOCK: DISCORD", 2500);
        if (k == '#') Serial.println("[키패드] 경보 잠금 중이라 비번을 받지 않았습니다 — 디스코드 «강제 잠금» 으로 먼저 풀어야 합니다");
        return;
    }
    if (!digit && k != '*' && k != '#') {
        Serial.printf("[키패드] '%c' 키 — 아직 기능 없음\n", k);
        return;
    }
    if (!pinCanOpen() && !TEMP_PIN_1234 && !tempOn) {   // 임시 1234#·일회용 비밀번호가 있으면 숫자를 받는다 (pinSubmit 이 가른다)
        if (keyLen == 0 && k != '*') Serial.println("[키패드] 열 수 있는 비밀번호가 아직 없어 키패드 열기는 꺼져 있습니다 (* 를 2초 누르고 관리자 비번 → 메뉴 3 으로 추가)");
        lcdNote("NO PIN: HOLD *");
        return;
    }
    if (pinSealed || pinLocked) {
        lcdRefresh();   // 2줄에 제한·봉인 표시 (keypadLcdText)
        return;
    }
    if (digit) {
        if (keyLen < PIN_MAX_LEN) keyBuf[keyLen++] = k;   // 넘친 숫자는 버린다
    } else if (k == '*') {
        if (keyLen > 0) Serial.printf("[키패드] * — 친 숫자 %u자 지움\n", keyLen);
        keyBufClear();
    } else if (keyLen > 0) {                        // '#'
        pinSubmit();
    }
    lcdRefresh();
}

// 2026-11-28 저녁 — 12V 를 뺐다 꽂은 뒤(브라운아웃·비상 잠을 거쳐 켜짐) 키패드가 «처음 한 번은 두 자리 뒤 지워지고, 그 뒤로는 기준 없이
//   지워지다가 입력되려다 지워지기를 되풀이» (사용자 «그거 초기 한번만 2자리 표시되고 초기화인데 이후에는 기준없이 초기화 되다가 입력이 되려다가
//   초기화 되거나 뭐 그런게 반복된다는거야»). 무선 업로드 뒤 재부팅에서는 정상이다. 서버 기록에 틀린 비번이 없어 «제출» 이 아니라 «지움» 이다.
//   숫자를 지우는 길은 * · 10초 안 누름 · 잠김이 아닌 상태 셋인데 상태가 바뀐 기록도 없어, 누르지 않은 * 가 읽히는 «유령 키» 를 가장 의심한다
//   (* 는 첫째 열 IO19 · 넷째 행 IO18 — 맨 먼저 훑는 열이라 «처음 걸린 키» 로 뽑히기 쉽다). 전원 전환 뒤에만 그러는 까닭은 미확인(에이전트 판단).
//   막는 길: ① 훑을 때마다 행 풀업을 다시 건다 — 사용자 «키패드를 셋업에서 초기화 하거나 그런 부분이 있잖아 그걸전원이 살아날떄 다시 해주는건
//   어떰?» 을 «늘 다시 건다» 로 · ② 열을 내린 뒤 KEY_SETTLE_US 기다렸다 읽는다(10 → 50µs, 선이 길어 신호가 늦게 자리 잡는 경우) ·
//   ③ 한 번 훑기에서 키가 둘 이상 읽히면 그 훑기를 버린다(사람은 두 키를 한꺼번에 누를 일이 없다). 버린 수는 keypadPoll 이 기록한다.
//   ④ (같은 날 23:0x — 사용자 «이제는 그냥 싹다 유령카 먹는것 같은데? 그냥 이제는 깜박이기만해»: ③ 만으로는 유령이 «계속» 읽혀 진짜 키까지
//   «유령 + 진짜» 로 버려졌다) 네 열 모두에서 LOW 로 읽히는 행은 키가 아니라 «붙어 버린 행» 으로 보고 빼고 읽는다 — 진짜 키 하나는 한 열에서만
//   읽히므로 안전하다(같은 행 네 키를 한꺼번에 누를 일은 없다). 그 뒤에도 둘 이상이면 ③ 대로 버린다.
//   기록은 2초 요약 한 줄 (keypadPoll) — 열별 LOW 행 비트(1 = 행0 IO4 · 2 = 행1 IO13 · 4 = 행2 IO14 · 8 = 행3 IO18), 뺀 붙은 행, 짧게 읽힌 키의 열·행.
uint32_t keyMultiHits = 0, keyMultiLogged = 0;   // ③ 으로 버린 훑기 수 (쌓이기만 한다 — 요약은 늘어난 만큼만)
uint32_t keyStuckScans = 0, keyStuckLogged = 0;  // ④ 붙은 행을 빼고 읽은 훑기 수
uint8_t  keyLastMasks[4] = {0, 0, 0, 0};         // 마지막으로 버린 훑기의 열별 LOW 행
uint8_t  keyLastStuck = 0;                       // 마지막으로 뺀 붙은 행
uint16_t keyShortCnt[16] = {0};                  // 짧게 읽힌 키 수 (열·행별)
uint16_t keyStarCnt = 0;                         // * 가 읽힌 수
uint32_t keyPressTotal = 0;                      // 키가 눌린 횟수 (부팅 뒤 쌓이기만 — 디버그 모드가 읽는다 · 어느 키인지는 안 센다)
unsigned long keyDiagAt = 0;
static int8_t keypadScan() {
    for (int r = 0; r < 4; r++) pinMode(KEYPAD_ROW_PINS[r], INPUT_PULLUP);   // ①
    uint8_t masks[4];
    for (int c = 0; c < 4; c++) {
        pinMode(KEYPAD_COL_PINS[c], OUTPUT);
        digitalWrite(KEYPAD_COL_PINS[c], LOW);
        delayMicroseconds(KEY_SETTLE_US);                                       // ②
        uint8_t m = 0;
        for (int r = 0; r < 4; r++) {
            if (digitalRead(KEYPAD_ROW_PINS[r]) == LOW) m |= (uint8_t)(1 << r);
        }
        masks[c] = m;
        pinMode(KEYPAD_COL_PINS[c], INPUT);
    }
    uint8_t stuck = masks[0] & masks[1] & masks[2] & masks[3];                 // ④
    if (stuck) {
        keyStuckScans++;
        keyLastStuck = stuck;
    }
    int8_t first = -1;
    uint8_t hits = 0;
    for (int c = 0; c < 4; c++) {
        uint8_t m = masks[c] & (uint8_t)~stuck;
        for (int r = 0; r < 4; r++) {
            if (m & (1 << r)) {
                hits++;
                if (first < 0) first = r * 4 + c;
            }
        }
    }
    if (hits > 1) {                                                             // ③
        keyMultiHits++;
        memcpy(keyLastMasks, masks, sizeof(keyLastMasks));
        return -1;
    }
    return first;
}


// loop() 에서 부른다 — 키 스캔 · * 길게 · 치다 만 숫자 지우기 · 메뉴·등록 단계 시간 초과 · 입력 제한 풀기
void keypadPoll() {
    unsigned long now = millis();
    int8_t k = keypadScan();
    if (k != keyRaw) {
        keyRaw = k;
        keyRawSince = now;
    } else if (k != keyStable && now - keyRawSince >= KEY_DEBOUNCE_MS) {
        if (keyStable >= 0 && now - keyDownAt < KEY_SHORT_MS && keyShortCnt[keyStable] < 0xFFFF) keyShortCnt[keyStable]++;   // 유령 키 의심 — 2초 요약에
        if (k >= 0 && KEYPAD_MAP[k / 4][k % 4] == '*' && keyStarCnt < 0xFFFF) keyStarCnt++;
        keyStable = k;
        keyDownAt = now;
        keyHoldDone = false;
        if (k >= 0) keyPressTotal++;
        if (k >= 0) netLossMute();   // 네트워크 끊김 소리만 멈춤 (키는 그대로 쓴다)
        // 키를 누르면 떠 있던 2줄 안내(«12V RESTORED» 등)를 내린다 — 안내가 2줄을 덮고 있으면 친 «*» 가 0.25초마다 다시 그리는 화면에서
        //   안내로 되덮여 «입력은 되는데 되돌아가는» 것처럼 보였다 (사용자 2026-11-28 «… 화면이 *이 뜨다가 다시 바뀌고 …»).
        //   이 키가 새 안내를 띄우면(«WRONG PIN» 등) 그것은 keypadOnKey 가 다시 건다.
        if (k >= 0) lcdNoteClear();
        if (k >= 0) keypadOnKey(KEYPAD_MAP[k / 4][k % 4]);
    }

    // 아래 시간 초과 판정은 «지금» 을 다시 잰다 (2026-11-29 — 키패드가 «기준 없이 지워짐» 의 진짜 원인).
    //   keypadOnKey 가 keyLastAt·keyModeAt 을 millis() 로 새로 적는데, 위에서 잰 now 와 그 사이에 1ms 가 넘어가면 keyLastAt 이 now 보다
    //   1ms 뒤가 되고, «now − keyLastAt» 이 부호 없는 수라 약 42억으로 뒤집혀 «10초 동안 안 누름» 으로 방금 친 숫자를 지웠다.
    //   훑기가 길수록 잘 걸린다 — 10µs 일 때는 가끔, 11-28 23:00 에 50µs·풀업 다시 걸기로 훑기가 길어지자 거의 매번
    //   (서버 기록 2026-11-29 00:08 — 키를 누를 때마다 0.5초 안에 «1자 지움 — 10초 동안 안 누름», 유령 키 요약은 0건. 실측).
    now = millis();

    // ⚠ 임시: # 길게 → 잠김 (열림·닫는 중·덜 닫힘에서만 — TEMP_LOCK_NO_LID 절)
    if (TEMP_LOCK_NO_LID && keyStable >= 0 && !keyHoldDone && KEYPAD_MAP[keyStable / 4][keyStable % 4] == '#' &&
        now - keyDownAt >= TEMP_LOCK_HOLD_MS) {
        keyHoldDone = true;
        if (currentState == STATE_OPEN || currentState == STATE_CLOSING || currentState == STATE_AJAR_WARNING) {
            Serial.printf("[키패드] ⚠ 임시 # 길게 — %s 에서 잠급니다 (TEMP_LOCK_NO_LID — 뚜껑 스위치를 달면 끌 것)\n", stateCode(currentState));
            lcdNote("TEMP # LOCK");
            notifyOk();
            changeState(STATE_LOCKED, "TEMP_HASH_HOLD");
        }
    }

    // * 길게 → 관리자 비번 입력 (평소 단계 · 잠김 상태에서만. 누르고 있는 동안 한 번만)
    if (keyStable >= 0 && !keyHoldDone && KEYPAD_MAP[keyStable / 4][keyStable % 4] == '*' && now - keyDownAt >= ADMIN_HOLD_MS) {
        keyHoldDone = true;
        if (keyMode == KM_NORMAL && currentState == STATE_LOCKED) adminLoginStart();
    }

    if (keyMode != KM_NORMAL && currentState != STATE_LOCKED) {
        keypadModeClose("금고가 잠김에서 벗어나 관리자 메뉴·등록을 닫았습니다", NULL);
    } else if (keyMode == KM_FP_ENROLL) {
        if (fpEnrollStage == FP_ENROLL_IDLE) {     // 등록이 끝남(성공·실패 — 결과는 6 이 LCD·소리·이벤트로) → 메뉴로
            keyMode = KM_MENU;
            keyModeAt = now;
            lcdRefresh();
        }
    } else if (keyMode != KM_NORMAL && now - keyModeAt >= PIN_SETUP_STEP_MS) {
        char why[80];
        snprintf(why, sizeof(why), "키를 %lu초 동안 안 눌러 닫았습니다", PIN_SETUP_STEP_MS / 1000);
        keypadModeClose(why, "MENU TIMEOUT");
    } else if (keyMode == KM_NORMAL && keyLen > 0 &&
               (currentState != STATE_LOCKED || now - keyLastAt >= PIN_ENTRY_IDLE_MS)) {
        Serial.printf("[키패드] 친 숫자 %u자 지움 — %s\n", keyLen,
                      currentState != STATE_LOCKED ? "잠김이 아님" : "10초 동안 안 누름");
        keyBufClear();
        lcdRefresh();
    }
    // 2초 요약 — 이상한 것이 하나라도 있었을 때만 한 줄 (아무 일 없으면 안 찍는다)
    if (now - keyDiagAt >= 2000) {
        keyDiagAt = now;
        uint32_t multi = keyMultiHits - keyMultiLogged, stuck = keyStuckScans - keyStuckLogged;
        char shortTxt[112] = "";
        size_t o = 0;
        for (int i = 0; i < 16 && o + 16 < sizeof(shortTxt); i++) {
            if (keyShortCnt[i]) o += snprintf(shortTxt + o, sizeof(shortTxt) - o, " 열%d행%d×%u", i % 4, i / 4, (unsigned)keyShortCnt[i]);
        }
        if (multi || stuck || o) {   // 유령 징후가 있을 때만 (* 만 눌린 것은 정상이라 안 찍는다 — 2026-11-29)
            Serial.printf("[키패드] 2초 요약 — 둘 이상 읽혀 버린 훑기 %lu (마지막 열별 LOW 행 %X·%X·%X·%X) · 붙은 행 빼고 읽은 훑기 %lu (행 비트 %X)"
                          " · 짧게 읽힌 키%s · * %u번 · 친 숫자 %u자\n",
                          (unsigned long)multi, keyLastMasks[0], keyLastMasks[1], keyLastMasks[2], keyLastMasks[3],
                          (unsigned long)stuck, keyLastStuck, o ? shortTxt : " 없음", (unsigned)keyStarCnt, keyLen);
            keyMultiLogged = keyMultiHits;
            keyStuckLogged = keyStuckScans;
            memset(keyShortCnt, 0, sizeof(keyShortCnt));
            keyStarCnt = 0;
        }
    }
    tempPinPoll(now);   // 시간이 지난 일회용 비밀번호 지우기
    if (pinLocked && (long)(now - pinLockUntil) >= 0) {
        pinLocked = false;
        pinStore.putUInt("lockms", 0);
        Serial.printf("[키패드] 입력 제한 풀림 (틀린 횟수 %u — 계속 쌓임)\n", pinFails);
        lcdRefresh();
    }
}

// changeState 가 OPENING_WINDOW 로 갈 때 부른다 — 금고가 열리면 틀린 횟수는 0, 봉인은 디스코드 원격 열기일 때만 푼다
void pinOnSafeOpened(const char* reason) {
    bool remote = strcmp(reason, "REMOTE_VERIFIED_UNLOCK") == 0;
    bool unseal = remote && pinSealed;
    if (pinFails > 0 || pinLocked || unseal) {
        Serial.printf("[키패드] 금고가 열려 틀린 횟수 %u → 0%s%s\n", pinFails, pinLocked ? " · 입력 제한 풀림" : "", unseal ? " · 봉인 풀림(원격)" : "");
        pinFails = 0;
        pinLocked = false;
        pinStore.putUShort("fails", 0);
        pinStore.putUInt("lockms", 0);
        if (unseal) {
            pinSealed = false;
            pinStore.putBool("sealed", false);
            publishEvent("PIN_UNSEALED", reason);   // 지문 FP_UNSEALED 와 같은 꼴 — 무엇으로 열어 풀렸나
        }
    }
    fpOnSafeOpened(reason);   // 지문 틀린 횟수·제한·봉인도 0 (어느 방법으로 열든, 봉인은 키패드·디스코드로 열 때)
}

// 5-2 의 RGB 가 본다 — 관리자 메뉴·새 비번·지문 등록(시리얼 e 포함) 중이면 «설정 모드»(파랑)
bool keypadSetupMode() {
    return keyMode != KM_NORMAL || fpEnrollStage != FP_ENROLL_IDLE;
}

bool keypadIdleFor(unsigned long ms) {
    return keyMode == KM_NORMAL && keyLen == 0 && keyStable < 0 && millis() - keyLastAt >= ms;
}

// LCD 1줄 — 관리자 메뉴·새 비번 단계에서만 키패드가 쓴다 (아니면 금고 상태)
bool keypadLcdTitle(char* out, size_t len) {
    switch (keyMode) {
        case KM_ADMIN_AUTH:
            snprintf(out, len, "ADMIN LOGIN");
            return true;
        case KM_MENU:
            snprintf(out, len, "1FP+ 2FP- 5BAT *");
            return true;
        case KM_BATT:
            snprintf(out, len, "NEW 9V BATTERY?");
            return true;
        case KM_WIFI:   // 윗줄 = 지금 이 금고에 닿는 주소 (폰 핫스팟이면 그 폰에서 http://<이 IP>)
            if (WiFi.status() == WL_CONNECTED) snprintf(out, len, "%s", WiFi.localIP().toString().c_str());
            else if (webSetupActive()) snprintf(out, len, "AP %s", WiFi.softAPIP().toString().c_str());
            else snprintf(out, len, "NO WIFI");
            return true;
        case KM_PIN_FIRST:
        case KM_PIN_SECOND:
            if (pinTarget != 0) snprintf(out, len, "NEW USER PIN #%u", (unsigned)pinTarget);
            else if (pinForcedChange) snprintf(out, len, "CHANGE 0000 PIN");
            else snprintf(out, len, "NEW ADMIN PIN");
            return true;
        case KM_FP_DEL:
            snprintf(out, len, "DELETE FP NO.");
            return true;
        case KM_PIN_DEL: {
            size_t n = (size_t)snprintf(out, len, "DEL PIN:");   // 쓰는 칸 번호를 늘어놓는다 (예: DEL PIN: 1 2 4)
            for (uint8_t i = 1; i < PIN_ACC_MAX && n + 2 < len; i++) {
                if (pinAcc[i].used) n += (size_t)snprintf(out + n, len - n, " %u", (unsigned)i);
            }
            return true;
        }
        case KM_FP_ENROLL:
            snprintf(out, len, "FP ENROLL #%u", fpEnrollId);
            return true;
        default:
            return false;
    }
}

// LCD 2줄 — 메뉴·등록 중·치는 중·제한·봉인일 때만 키패드가 쓴다 (아니면 통신 상태)
bool keypadLcdText(char* out, size_t len) {
    switch (keyMode) {
        case KM_ADMIN_AUTH:
            snprintf(out, len, "PIN:%.*s", keyLen, "********");
            return true;
        case KM_MENU:
            snprintf(out, len, "3P+ 4P- 0ADM 6IP");   // 16자 — 6 을 넣으며 PIN 을 P 로 줄임 (2026-12-12)
            return true;
        case KM_PIN_FIRST:
            snprintf(out, len, "NEW PIN:%.*s", keyLen, "********");
            return true;
        case KM_PIN_SECOND:
            snprintf(out, len, "AGAIN:%.*s", keyLen, "********");
            return true;
        case KM_FP_DEL:
        case KM_PIN_DEL:
            snprintf(out, len, "NO.:%s  #=OK", keyBuf);
            return true;
        case KM_FP_ENROLL:
            snprintf(out, len, "FP: WAIT");
            return true;
        case KM_BATT:
            snprintf(out, len, "#=YES  *=BACK");
            return true;
        case KM_WIFI:
            snprintf(out, len, "#=SETUP  *=BACK");
            return true;
        default:
            break;
    }
    if (currentState != STATE_LOCKED) return false;
    if (alarmLock) {   // 경보 잠금 — 디스코드로만 풀린다
        snprintf(out, len, "UNLOCK: DISCORD");
        return true;
    }
    if (keyLen > 0) {
        snprintf(out, len, "PIN:%.*s", keyLen, "********");
        return true;
    }
    if (pinSealed) {
        snprintf(out, len, "KEYPAD SEALED");
        return true;
    }
    if (pinLocked) {
        unsigned long left = (long)(pinLockUntil - millis()) > 0 ? (pinLockUntil - millis() + 999) / 1000 : 0;
        snprintf(out, len, "KEY LOCK %lu:%02lu", left / 60, left % 60);
        return true;
    }
    if (fpLockedOut && (long)(fpLockoutUntil - millis()) > 0) {   // 지문 제한 — 키패드 제한과 같은 꼴로 남은 시간을 센다 (2026-12-12)
        unsigned long left = (fpLockoutUntil - millis() + 999) / 1000;
        snprintf(out, len, "FP LOCK %lu:%02lu", left / 60, left % 60);
        return true;
    }
    if (fpSealed) {   // 6 의 지문 봉인 — 키패드는 쓸 수 있으니 키패드 줄 뒤에 보인다
        snprintf(out, len, "FP SEALED");
        return true;
    }
    return false;
}



// ---------- 웹 관리 화면 로그인 (src/web_admin.cpp 가 금고 태스크에서 부른다 — webSafeStep) ----------
// - 비번은 웹 줄에 실리지 않는다. 브라우저가 비번 해시(아래 소금·횟수로 PBKDF2)를 열쇠로 써서 세션 열쇠를 만들고 확인값만 보낸다:
//   세션 열쇠 K = HMAC-SHA256(관리자 해시, msg) · 확인값 = HMAC-SHA256(K, "login") — msg 는 web_admin.cpp 가 만든다
//   (맞춘 열쇠 · 양쪽 공개 열쇠 · 금고 난수 · 인증 코드). 해시는 이 파일 밖으로 나가지 않는다.
// - 관리자 계정(0번)만 대조한다. 사용자 비번을 넣어도 «틀림» 으로 센다 — 웹이 «이건 사용자 비번» 이라고 알려 주면
//   같은 Wi-Fi 의 누구든 금고를 열 수 있는 비번을 골라낼 수 있어서다 (키패드의 «NOT ADMIN PIN» 과 다르다 — 에이전트 판단).
//   비번과 코드 중 무엇이 틀렸는지도 알려 주지 않는다 (확인값 하나라 금고도 모른다).
// - 틀린 횟수·제한·봉인은 키패드와 같은 칸(pinFails)을 쓴다 — 웹으로 대입해도 키패드와 합쳐 5번이면 5분 막힌다.
//   틀리면 금고도 키패드 틀림과 같이 소리·«WRONG PIN» 을 낸다 (금고 앞 사람이 알 수 있게).
// - 출고 비번(0000)이면 맞아도 받지 않는다 — 누구나 아는 값이라 키패드에서 먼저 바꾸게 한다(관리자 메뉴의 강제 바꾸기와 같은 길).
//   출고값인지는 맞았을 때만 알려 준다 (먼저 알려 주면 «비번이 0000» 이라고 말하는 셈이다).
//   단 처음 설정(allowFactory — 설정 모드에서만 web_admin.cpp 가 켠다)에서는 받고 열쇠를 준다 → Wi-Fi 만 되는 세션.
// - 맞아도 틀린 횟수를 0 으로 만들지 않는다 — 키패드 관리자 로그인과 같다 (0 이 되는 것은 금고가 열릴 때).
bool pinWebKdf(uint8_t* salt16, uint32_t* rounds) {   // 읽기만 — 소금·횟수는 비밀이 아니다 (브라우저가 같은 해시를 만들려면 필요)
    if (!pinAcc[0].used) return false;
    memcpy(salt16, pinAcc[0].salt, PIN_SALT_LEN);
    *rounds = pinAcc[0].rounds;
    return true;
}

bool pinWebFactory() { return pinAcc[0].used && pinAcc[0].factory; }   // 읽기만 — 관리자 비번이 아직 출고값인가 (처음 설정 판정)

int pinWebAdminCheck(const uint8_t* msg, size_t len, const uint8_t* proof, uint8_t* keyOut, uint32_t* waitSec, uint16_t* fails, bool allowFactory) {
    *waitSec = 0;
    *fails = pinFails;
    memset(keyOut, 0, 32);
    if (pinSealed) return PIN_WEB_SEALED;
    if (pinLocked && (long)(pinLockUntil - millis()) > 0) {
        *waitSec = (pinLockUntil - millis() + 999) / 1000;
        return PIN_WEB_LOCKED;
    }
    bool ok = false;
    uint8_t k[32], want[32];
    const mbedtls_md_info_t* sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (pinAcc[0].used &&
        mbedtls_md_hmac(sha, pinAcc[0].hash, PIN_HASH_LEN, msg, len, k) == 0 &&
        mbedtls_md_hmac(sha, k, sizeof(k), (const unsigned char*)"login", 5, want) == 0) {
        ok = sameBytes(want, proof, sizeof(want));
    }
    if (ok && pinAcc[0].factory && allowFactory) {
        memcpy(keyOut, k, 32);
        memset(k, 0, sizeof(k));
        Serial.println("[키패드] 웹 처음 설정 로그인 — 출고 비번 확인값 일치 (Wi-Fi 설정만 되는 세션)");
        lcdNote("WEB FIRST SETUP");
        return PIN_WEB_FACTORY;
    }
    if (ok && pinAcc[0].factory) {
        Serial.println("[키패드] 웹 로그인 — 관리자 비번이 출고값이라 받지 않습니다 (키패드에서 먼저 바꿀 것)");
        lcdNote("CHANGE ADMIN PIN");
        memset(k, 0, sizeof(k));
        return PIN_WEB_FACTORY;
    }
    if (ok) {
        memcpy(keyOut, k, 32);
        memset(k, 0, sizeof(k));
        Serial.println("[키패드] 웹 관리자 로그인 — 비번·코드 확인값 일치");
        lcdNote("WEB ADMIN LOGIN");
        return PIN_WEB_OK;
    }
    memset(k, 0, sizeof(k));
    Serial.println("[키패드] 웹 로그인 확인값 틀림(비번 또는 코드) — 키패드 틀린 횟수에 같이 셉니다");
    pinFail();
    *fails = pinFails;
    if (pinSealed) return PIN_WEB_SEALED;
    if (pinLocked) {
        *waitSec = (pinLockUntil - millis() + 999) / 1000;
        return PIN_WEB_LOCKED;
    }
    return PIN_WEB_WRONG;
}

// 웹 상태 화면 — 읽기만 한다 (통신 태스크에서 불려도 값을 바꾸지 않는다)
void pinWebStatus(uint16_t* fails, uint32_t* lockLeftSec, bool* sealed) {
    *fails = pinFails;
    *sealed = pinSealed;
    long left = (long)(pinLockUntil - millis());
    *lockLeftSec = (pinLocked && left > 0) ? (uint32_t)((left + 999) / 1000) : 0;
}

// 디버그 모드가 읽는 값 (include/keypad.h KeypadDbg — 금고 태스크에서 부른다). 비번·해시·친 숫자·어느 키인지는 넣지 않는다
void keypadDebug(KeypadDbg* o) {
    unsigned long now = millis();
    o->fails = pinFails;
    o->locked = pinLocked;
    o->lockLeftS = (pinLocked && (long)(pinLockUntil - now) > 0) ? (pinLockUntil - now) / 1000 : 0;
    o->sealed = pinSealed;
    o->mode = (uint8_t)keyMode;
    o->typing = keyLen > 0;
    o->presses = keyPressTotal;
    uint32_t sh = 0;
    for (int i = 0; i < 16; i++) sh += keyShortCnt[i];
    o->shortPresses = sh;
    o->multiHits = keyMultiHits;
    o->stuckScans = keyStuckScans;
    o->starPresses = keyStarCnt;
    o->tempOn = tempLive(now);
    o->tempMin = tempOn ? tempMin : 0;
    o->tempLeftS = o->tempOn ? ((unsigned long)tempMin * 60000UL - (now - tempSetAt)) / 1000 : 0;
    o->factory = pinAcc[0].used && pinAcc[0].factory;
    uint8_t n = 0;
    for (int i = 0; i < PIN_ACC_MAX; i++) if (pinAcc[i].used) n++;
    o->accounts = n;
}
