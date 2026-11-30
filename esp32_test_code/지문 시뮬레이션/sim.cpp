// 호스트 시뮬레이션 — 저장소 include/fingerprint.h · src/fingerprint.cpp 를 #include 만 빼고 그대로(fp_block.inc) 가짜 센서에 붙여 돌린다.
// 하드웨어 시험이 아니다: 센서 응답은 이 파일이 정한 대본이고, 보는 것은 상태 머신 논리뿐이다.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdarg>
#include <string>
#include <vector>
#include <deque>
#include <utility>
#include <map>

typedef uint8_t byte;

// ---------- 가짜 Arduino ----------
static unsigned long g_ms = 1000;
unsigned long millis() { return g_ms; }

static std::vector<std::string> g_log;
static std::vector<std::pair<std::string, std::string>> g_events;

struct FakeSerial {
    std::string cur;
    void append(const std::string& s) {
        cur += s;
        size_t pos;
        while ((pos = cur.find('\n')) != std::string::npos) {
            g_log.push_back(cur.substr(0, pos));
            cur.erase(0, pos + 1);
        }
    }
    void printf(const char* fmt, ...) {
        char buf[768];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        append(buf);
    }
    void println(const char* s) { append(std::string(s) + "\n"); }
};
FakeSerial Serial;

struct HardwareSerial {};
HardwareSerial Serial2;

#define FINGERPRINT_OK 0x00
#define FINGERPRINT_PACKETRECIEVEERR 0x01
#define FINGERPRINT_NOFINGER 0x02
#define FINGERPRINT_IMAGEFAIL 0x03
#define FINGERPRINT_IMAGEMESS 0x06
#define FINGERPRINT_NOTFOUND 0x09
#define FINGERPRINT_ENROLLMISMATCH 0x0A
#define FINGERPRINT_BADLOCATION 0x0B

struct SearchRes { uint8_t code; uint16_t id; uint16_t conf; };

struct Adafruit_Fingerprint {
    uint16_t fingerID = 0xFFFF, confidence = 0xFFFF, templateCount = 0, capacity = 162, security_level = 3;
    uint8_t img = FINGERPRINT_NOFINGER;           // 지금 getImage() 가 돌려줄 값
    std::deque<uint8_t> tzQ;                      // image2Tz 결과 대본 (비면 OK)
    std::deque<SearchRes> searchQ;                // 검색 결과 대본 (비면 NOTFOUND)
    uint8_t createCode = 0, storeCode = 0;
    bool ignoreSecWrite = false, pwOk = true;
    int getImageCalls = 0, searchCalls = 0, tzCalls = 0;

    explicit Adafruit_Fingerprint(HardwareSerial*) {}
    void begin(uint32_t) {}
    bool verifyPassword() { return pwOk; }
    uint8_t getParameters() { return 0; }
    uint8_t getTemplateCount() { return 0; }
    uint8_t getImage() { getImageCalls++; return img; }
    uint8_t image2Tz(uint8_t) {
        tzCalls++;
        if (tzQ.empty()) return 0;
        uint8_t r = tzQ.front();
        tzQ.pop_front();
        return r;
    }
    uint8_t fingerFastSearch() {
        searchCalls++;
        SearchRes r{FINGERPRINT_NOTFOUND, 0xFFFF, 0xFFFF};
        if (!searchQ.empty()) { r = searchQ.front(); searchQ.pop_front(); }
        fingerID = r.id;
        confidence = r.conf;
        return r.code;
    }
    uint8_t createModel() { return createCode; }
    uint8_t storeModel(uint16_t) { return storeCode; }
    uint8_t emptyDatabase() { return 0; }
    uint8_t deleteModel(uint16_t) { return 0; }   // 관리자 메뉴의 «지문 한 개 지우기» (fpDeleteOne) — 판정 대본엔 안 씀
    uint8_t loadModel(uint16_t) { return 0; }     // 지문 목록 보내기(fpSendSlots) — 판정 대본엔 안 씀
    uint8_t setSecurityLevel(uint8_t l) { if (!ignoreSecWrite) security_level = l; return 0; }
};

// NVS 흉내 — 키마다 값 하나 (재부팅 흉내는 fpInit() 을 다시 부르면 된다)
struct Preferences {
    std::map<std::string, uint32_t> kv;
    bool begin(const char*, bool) { return true; }
    uint32_t get(const char* k, uint32_t d) { auto it = kv.find(k); return it == kv.end() ? d : it->second; }
    uint16_t getUShort(const char* k, uint16_t d) { return (uint16_t)get(k, d); }
    size_t putUShort(const char* k, uint16_t v) { kv[k] = v; return 2; }
    uint8_t getUChar(const char* k, uint8_t d) { return (uint8_t)get(k, d); }
    size_t putUChar(const char* k, uint8_t v) { kv[k] = v; return 1; }
    bool getBool(const char* k, bool d) { return get(k, d) != 0; }
    size_t putBool(const char* k, bool v) { kv[k] = v; return 1; }
    uint32_t getUInt(const char* k, uint32_t d) { return get(k, d); }
    size_t putUInt(const char* k, uint32_t v) { kv[k] = v; return 4; }
};

enum SafeState { STATE_LOCKED, STATE_OPENING_WINDOW, STATE_SOLENOID_ACTIVE, STATE_OPEN, STATE_CLOSING, STATE_AJAR_WARNING, STATE_FORCED_ENTRY };
SafeState currentState = STATE_LOCKED;
void fpOnSafeOpened(const char* reason);   // fp_block.inc — 펌웨어 changeState 처럼 열림 전이에서 부른다 (6-1 pinOnSafeOpened 를 거쳐)
void changeState(SafeState s, const char* reason) {
    currentState = s;
    if (s == STATE_OPENING_WINDOW) fpOnSafeOpened(reason);
    g_log.push_back(std::string("[FSM 전이] -> ") + (s == STATE_OPENING_WINDOW ? "OPENING_WINDOW" : "OTHER") + " (이유: " + reason + ")");
}
void publishEvent(const char* t, const char* d) { g_events.push_back({t, d}); }
// 통합 펌웨어의 LCD·소리 알림 — 지문 판정 논리와 상관없어 빈 껍데기로 둔다 (5-1·5-2 절)
void lcdNote(const char*, unsigned long = 3000) {}
void notifyOk() {}
void notifyFail() {}
void notifyLock() {}
// 키패드 모듈 — 센서 다시 붙이기(키를 안 만질 때만)와 임시 바로 당기기. 판정 논리와 상관없다
bool keypadIdleFor(unsigned long) { return true; }
void tempPullNow(const char*) {}

// ---------- 실제 소스 블록 ----------
#include "fp_block.inc"

// ---------- 시험 틀 ----------
static int g_fail = 0, g_pass = 0;
#define EXPECT(cond, msg) do { if (cond) { g_pass++; } else { g_fail++; printf("  ✗ 실패: %s  (줄 %d)\n", msg, __LINE__); } } while (0)

static int countLog(const char* sub) {
    int n = 0;
    for (auto& l : g_log) if (l.find(sub) != std::string::npos) n++;
    return n;
}
static int countEvent(const char* type, const char* detail = nullptr) {
    int n = 0;
    for (auto& e : g_events) if (e.first == type && (!detail || e.second == detail)) n++;
    return n;
}
static void fingerOn()  { finger.img = FINGERPRINT_OK; }
static void fingerOff() { finger.img = FINGERPRINT_NOFINGER; }
static void tick(int ms = 200) { g_ms += ms; fpEnrollStep(); fpPoll(); }

static void resetAll(uint8_t retry) {
    finger = Adafruit_Fingerprint(&Serial2);
    fpStore.kv.clear();
    fpNextId = 1;
    fpAvailable = true;
    fpWaitLift = false;
    fpFailCount = 0;
    fpLockedOut = false;
    fpSealed = false;
    fpLockoutUntil = 0;
    fpLastPoll = 0;
    fpRetryFrames = retry;
    fpTries = 0;
    fpSawNoMatch = false;
    fpSawSearchErr = false;
    fpResetStats();
    fpBootGuard = false;                   // 부팅 보호는 G7 에서만 켠다
    fpBootSeenAt = 0;
    fpNoReply = 0;
    fpLost = false;
    fpMinFrames = 1;                       // 짧은 터치 거르기 — Q 절에서만 바꾼다
    fpNoMatchPending = false;
    fpTouchFrames = 0;
    fpTrace[0] = '\0';
    fpTraceN = 0;
    fpTraceMore = 0;
    fpVerdict[0] = '\0';
    fpEnrollStage = FP_ENROLL_IDLE;
    currentState = STATE_LOCKED;
    g_log.clear();
    g_events.clear();
    g_ms += 100000;
}
static void title(const char* t) { printf("• %s\n", t); }

int main() {
    // ----- A. 시도 1회(= 마진 없음, 예전 동작과 같아야 한다) -----
    title("A. 시도 1회: 불일치는 한 번, 올려 둔 채로는 더 안 쌓임(R6), 떼면 다시 판정");
    resetAll(1);
    fingerOn(); finger.tzQ = {0}; finger.searchQ = {{FINGERPRINT_NOTFOUND, 0xFFFF, 0xFFFF}};
    tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1, "첫 터치 불일치 (1회째)");
    for (int i = 0; i < 10; i++) tick();
    EXPECT(countLog("불일치") == 1, "손가락을 올려 둔 채 2초 — 불일치는 한 번만");
    EXPECT(finger.searchCalls == 1, "올려 둔 동안 검색을 다시 부르지 않음");
    fingerOff(); tick();
    EXPECT(!fpWaitLift, "뗐더니 대기가 풀림");
    fingerOn(); finger.tzQ = {0}; tick();
    EXPECT(countLog("[FP] 불일치 (2회째") == 1, "다시 올리면 (2회째)");

    title("A2. 시도 1회: 특징을 못 뽑으면 불일치로 안 센다");
    resetAll(1);
    fingerOn(); finger.tzQ = {FINGERPRINT_IMAGEMESS};
    tick();
    EXPECT(countLog("불일치") == 0, "특징 추출 실패는 불일치 아님");
    EXPECT(fpStats.featFail == 1 && fpStats.touches == 1, "통계: 특징 추출 실패 1·터치 1");
    EXPECT(fpWaitLift, "뗄 때까지 기다림");
    EXPECT(finger.searchCalls == 0, "검색까지 안 감");

    // ----- B~F. 시도 3회 -----
    title("B. 시도 3회: 두 번째 사진에서 일치 → 불일치 로그 없이 열림, 통계에 «다시 찍어서» 1");
    resetAll(3);
    fingerOn(); finger.tzQ = {0, 0};
    finger.searchQ = {{FINGERPRINT_NOTFOUND, 0xFFFF, 0xFFFF}, {FINGERPRINT_OK, 1, 120}};
    tick();
    EXPECT(countLog("불일치") == 0 && currentState == STATE_LOCKED, "첫 사진 못 찾아도 아직 판정 안 끝남");
    tick();
    EXPECT(countLog("[FP] 일치 id=1 신뢰도=120") == 1, "두 번째 사진에서 일치 로그(설계 문구 그대로)");
    EXPECT(currentState == STATE_OPENING_WINDOW, "OPENING_WINDOW 로 전이");
    EXPECT(countLog("FINGERPRINT_VERIFIED") == 1, "이유 FINGERPRINT_VERIFIED");
    EXPECT(countEvent("FP_MATCH", "id=1,conf=120") == 1, "FP_MATCH 이벤트");
    EXPECT(countLog("불일치") == 0, "불일치 로그 없음");
    EXPECT(fpStats.matched == 1 && fpStats.matchedRetry == 1 && fpStats.mismatched == 0, "통계: 일치 1(다시 찍어서 1)·불일치 0");
    EXPECT(fpFailCount == 0, "연속 불일치 0");
    EXPECT(finger.searchCalls == 2, "검색 2번");
    fpPrintStats();
    EXPECT(countLog("[FP 통계] 터치 1 · 일치 1 (그중 다시 찍어서 1) · 불일치 0") == 1, "통계 줄 형식");
    EXPECT(countLog("신뢰도 최소 120 평균 120 최대 120") == 1, "신뢰도 최소·평균·최대");
    EXPECT(countLog("일치율 100% (첫 사진만이면 0%)") == 1, "일치율과 첫 사진만 일치율");

    title("C. 시도 3회: 세 번 다 못 찾으면 그때 불일치 1회");
    resetAll(3);
    fingerOn();
    tick(); tick();
    EXPECT(countLog("불일치") == 0, "두 번째 사진까지는 안 셈");
    tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1, "세 번째 사진에서 불일치 (1회째) 한 번");
    for (int i = 0; i < 10; i++) tick();
    EXPECT(countLog("불일치") == 1 && finger.searchCalls == 3, "올려 둔 채 더 안 쌓임(R6) · 검색은 3번뿐");
    EXPECT(fpStats.mismatched == 1 && fpStats.touches == 1, "통계: 불일치 1·터치 1");

    title("D. 시도 3회: 한 번 못 찾고 손가락을 떼면 그때 불일치 1회");
    resetAll(3);
    fingerOn(); tick();
    EXPECT(countLog("불일치") == 0, "아직 세지 않음");
    fingerOff(); tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1, "뗄 때 불일치 1회");
    EXPECT(!fpWaitLift, "이미 뗐으니 대기 없음");

    title("E. 시도 3회: 특징만 3번 못 뽑으면 불일치 아님");
    resetAll(3);
    fingerOn(); finger.tzQ = {6, 6, 6};
    tick(); tick(); tick();
    EXPECT(countLog("불일치") == 0, "불일치 로그 없음");
    EXPECT(fpStats.featFail == 1 && fpStats.touches == 1, "통계: 특징 추출 실패 1");
    EXPECT(fpWaitLift, "시도를 다 써서 뗄 때까지 기다림");

    title("F. 시도 3회: 못 찾음 → 특징 실패 → 떼기 = 불일치 1회(못 찾음이 한 번이라도 있었으므로)");
    resetAll(3);
    fingerOn(); finger.tzQ = {0, 6};
    tick(); tick();
    fingerOff(); tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && fpStats.mismatched == 1, "불일치 1회");

    title("F2. 검색 통신 오류는 로그만, 횟수에 안 넣음");
    resetAll(1);
    fingerOn(); finger.searchQ = {{0x01, 0xFFFF, 0xFFFF}};
    tick();
    EXPECT(countLog("[FP] 검색 실패 (코드 1)") == 1, "검색 실패 로그");
    EXPECT(countLog("불일치") == 0 && fpStats.searchErr == 1, "불일치 아님 · 통계 검색 오류 1");

    // ----- G. 잠금 -----
    title("G. 5회 불일치 → 30초 잠금 → 재개 (시도 1회)");
    resetAll(1);
    for (int i = 1; i <= 5; i++) { fingerOn(); tick(); fingerOff(); tick(); }
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && countLog("[FP] 불일치 (5회째") == 1, "(1회째) … (5회째)");
    EXPECT(countLog("[FP] 5회 틀림 — 30초 동안 지문 읽기 중지") == 1, "잠금 로그 문구");
    EXPECT(countEvent("FP_LOCKOUT", "30s fails=5") == 1, "FP_LOCKOUT 이벤트 (30s fails=5)");
    EXPECT(countEvent("FP_NOMATCH") == 5 && countEvent("FP_NOMATCH", "fail=5") == 1, "FP_NOMATCH 는 매번 (기록용)");
    EXPECT(fpStore.kv["fails"] == 5 && fpStore.kv["lockms"] == 30000, "NVS: 틀린 횟수 5 · 제한 30000ms");
    int callsBefore = finger.getImageCalls;
    fingerOn();
    for (int i = 0; i < 100; i++) tick();   // 20초
    EXPECT(finger.getImageCalls == callsBefore, "잠금 동안 센서를 안 부름");
    g_ms += 15000; tick();
    EXPECT(countLog("[FP] 읽기 재개") == 1, "30초 뒤 읽기 재개 한 번");
    int searchesBefore = finger.searchCalls;
    for (int i = 0; i < 10; i++) tick();
    EXPECT(finger.searchCalls == searchesBefore, "재개 직후에도 손가락을 올려 둔 채면 판정 안 함(떼야 함)");
    fingerOff(); tick(); fingerOn(); tick();
    EXPECT(finger.searchCalls == searchesBefore + 1, "뗐다 올리면 판정");
    EXPECT(fpFailCount == 6 && fpStore.kv["lockms"] == 0, "재개 뒤 횟수는 이어서 센다(6) · NVS 제한 지움");

    title("G2. 시도 3회에서도 5터치 → 잠금 (터치당 한 번 센다)");
    resetAll(3);
    for (int i = 1; i <= 5; i++) { fingerOn(); tick(); tick(); tick(); fingerOff(); tick(); }
    EXPECT(countLog("[FP] 불일치 (5회째") == 1 && countLog("[FP] 불일치 (6회째") == 0, "5번째에서 잠금");
    EXPECT(countLog("[FP] 5회 틀림") == 1, "잠금 로그 한 번");

    // ----- G3~G6. 단계식 (5회 30초 · 10회 1분 · 15회 봉인) -----
    title("G3. 10회째 1분 제한 · 15회째 지문 봉인 · 봉인 중엔 판정 안 함");
    resetAll(1);
    for (int i = 1; i <= 15; i++) {
        fingerOn(); tick(); fingerOff(); tick();
        if (fpLockedOut) { g_ms += 61000; tick(); }   // 제한이 걸리면 지나가게
    }
    EXPECT(countEvent("FP_LOCKOUT", "30s fails=5") == 1 && countEvent("FP_LOCKOUT", "60s fails=10") == 1, "5회 30초 · 10회 60초");
    EXPECT(countEvent("FP_LOCKOUT") == 2, "제한은 두 번뿐 (15회는 봉인)");
    EXPECT(countEvent("FP_SEALED", "fails=15") == 1 && fpSealed, "15회째 FP_SEALED");
    EXPECT(countLog("[FP] 15회 틀림 — 지문 봉인") == 1, "봉인 로그");
    EXPECT(fpStore.kv["sealed"] == 1 && fpStore.kv["fails"] == 15, "NVS: 봉인 · 15");
    int s3 = finger.searchCalls;
    finger.searchQ = {{FINGERPRINT_OK, 1, 150}};
    fingerOn(); tick();
    for (int i = 0; i < 5; i++) tick();
    EXPECT(finger.searchCalls == s3 && currentState == STATE_LOCKED, "봉인 중엔 맞는 지문도 검색·열기 안 함");
    EXPECT(countLog("[FP] 지문 봉인 중") == 1, "손가락을 대면 «봉인 중» 한 번 (올려 둔 채면 더 안 찍음)");
    EXPECT(fpFailCount == 15, "봉인 중 터치는 횟수에 안 넣음");
    fingerOff(); tick(); fingerOn(); tick();
    EXPECT(countLog("[FP] 지문 봉인 중") == 2, "뗐다 대면 다시 «봉인 중»");

    title("G4. 봉인 중 키패드로 열면 봉인·횟수 풀림 (FP_UNSEALED)");
    changeState(STATE_OPENING_WINDOW, "KEYPAD_VERIFIED");
    EXPECT(!fpSealed && fpFailCount == 0 && !fpLockedOut, "봉인·횟수·제한 풀림");
    EXPECT(countEvent("FP_UNSEALED", "KEYPAD_VERIFIED") == 1, "FP_UNSEALED 이벤트 (어느 방법으로 열었나)");
    EXPECT(fpStore.kv["sealed"] == 0 && fpStore.kv["fails"] == 0 && fpStore.kv["lockms"] == 0, "NVS 도 지움");

    title("G5. 3번 틀린 뒤 지문으로 열면 횟수가 0 (NVS 포함) · 봉인 아니면 FP_UNSEALED 없음");
    resetAll(1);
    for (int i = 1; i <= 3; i++) { fingerOn(); tick(); fingerOff(); tick(); }
    EXPECT(fpStore.kv["fails"] == 3, "NVS 3");
    fingerOn(); finger.searchQ = {{FINGERPRINT_OK, 2, 140}}; tick();
    EXPECT(currentState == STATE_OPENING_WINDOW && fpFailCount == 0 && fpStore.kv["fails"] == 0, "열림 → 0 (NVS 도)");
    EXPECT(countEvent("FP_UNSEALED") == 0, "봉인이 아니었으니 FP_UNSEALED 없음");

    title("G6. 재부팅해도 이어진다 — NVS 에서 횟수·제한·봉인을 읽음");
    resetAll(1);
    fpStore.kv["fails"] = 7; fpStore.kv["lockms"] = 60000; fpStore.kv["sealed"] = 0;
    fpInit();
    EXPECT(fpFailCount == 7 && fpLockedOut && fpLockoutUntil == g_ms + 60000, "횟수 7 · 제한은 처음부터 다시 60초");
    EXPECT(countLog("[FP] 틀린 횟수 7 · 읽기 제한 중 (재부팅 전부터)") == 1, "부팅 로그");
    resetAll(1);
    fpStore.kv["fails"] = 15; fpStore.kv["sealed"] = 1;
    fpInit();
    EXPECT(fpSealed && fpFailCount == 15, "봉인도 이어짐");

    // ----- H. 등록 (판정 B-2) -----
    title("H. 등록: e → 올림 → 뗌 → 다시 올림 → 완료, 끝난 손가락은 바로 판정하지 않음");
    resetAll(3);
    fpEnrollStart();
    EXPECT(countLog("[FP 등록] 손가락을 올려 주세요 (id=1)") == 1, "안내 1");
    fingerOn(); finger.tzQ = {0};
    tick();
    EXPECT(countLog("[FP 등록] 손가락을 떼 주세요") == 1, "안내 2");
    tick();
    EXPECT(countLog("같은 손가락을 다시 올려 주세요") == 0, "손가락을 안 뗐으면 다음 단계로 안 감");
    fingerOff(); tick();
    EXPECT(countLog("[FP 등록] 같은 손가락을 다시 올려 주세요") == 1, "안내 3");
    fingerOn(); finger.tzQ = {0};
    tick();
    EXPECT(countLog("[FP 등록] 완료 id=1") == 1, "완료 id=1");
    EXPECT(fpNextId == 2 && fpStore.kv["next_id"] == 2, "다음 번호 2 를 NVS 에 저장");
    EXPECT(countEvent("FP_ENROLLED", "id=1") == 1, "FP_ENROLLED 이벤트");
    for (int i = 0; i < 6; i++) tick();
    EXPECT(countLog("[FP] 일치") == 0 && countLog("불일치") == 0 && finger.searchCalls == 0, "등록 직후 센서 위의 손가락은 판정하지 않음");
    fingerOff(); tick();
    EXPECT(!fpWaitLift, "뗐더니 풀림");

    title("H2. 등록 실패 이유 — MISMATCH·STORE·IMAGE·TIMEOUT·FULL");
    resetAll(1);
    fpEnrollStart(); fingerOn(); finger.tzQ = {0}; tick(); fingerOff(); tick(); fingerOn(); finger.tzQ = {0}; finger.createCode = FINGERPRINT_ENROLLMISMATCH; tick();
    EXPECT(countLog("[FP 등록] 실패: MISMATCH") == 1 && fpNextId == 1, "MISMATCH · 번호 안 올림");
    EXPECT(countEvent("FP_ENROLL_FAIL", "MISMATCH") == 1, "이벤트 MISMATCH");
    resetAll(1);
    fpEnrollStart(); fingerOn(); finger.tzQ = {0}; tick(); fingerOff(); tick(); fingerOn(); finger.tzQ = {0}; finger.storeCode = FINGERPRINT_BADLOCATION; tick();
    EXPECT(countLog("[FP 등록] 실패: STORE") == 1, "STORE");
    resetAll(1);
    fpEnrollStart(); fingerOn(); finger.tzQ = {0}; tick(); fingerOff(); tick(); fingerOn(); finger.tzQ = {FINGERPRINT_IMAGEMESS}; tick();
    EXPECT(countLog("[FP 등록] 실패: IMAGE") == 1, "IMAGE");
    resetAll(1);
    fpEnrollStart(); g_ms += 16000; tick();
    EXPECT(countLog("[FP 등록] 실패: TIMEOUT") == 1, "TIMEOUT(15초)");
    resetAll(1);
    fpNextId = 163; fpEnrollStart();
    EXPECT(countLog("[FP 등록] 실패: FULL") == 1, "FULL");

    // ----- K. R2·R5 -----
    title("K. 잠김이 아니면 읽지 않고 등록도 거절(R2)");
    resetAll(3);
    currentState = STATE_OPENING_WINDOW; fingerOn();
    for (int i = 0; i < 10; i++) tick();
    EXPECT(finger.getImageCalls == 0, "잠김이 아니면 센서를 안 부름");
    fpEnrollStart();
    EXPECT(countLog("[FP 등록] 잠김 상태에서만 등록할 수 있습니다") == 1, "e 거절 문구");
    title("K2. 등록 중에는 판정하지 않음(R2)");
    resetAll(3);
    fpEnrollStart(); fingerOn(); finger.tzQ = {0}; tick();
    EXPECT(countLog("[FP] 일치") == 0 && finger.searchCalls == 0, "등록 중 검색 안 함");

    title("L. 센서가 없으면 명령은 메시지만, 읽기는 안 함(R5)");
    resetAll(3);
    fpAvailable = false; fingerOn();
    for (int i = 0; i < 5; i++) tick();
    EXPECT(finger.getImageCalls == 0, "센서 없음 — 센서 호출 0");
    fpEnrollStart(); fpCountCommand(); fpClearCommand(); fpPrintStats(); fpCycleRetryCommand(); fpSetSecurityLevelCommand(2);
    EXPECT(countLog("[FP] 센서가 없어 실행하지 않음") == 6, "6개 명령 모두 같은 문구");

    // ----- N. 부팅 시 보안 단계 -----
    title("N. 부팅: 보안 단계가 다르면 맞추고 센서가 답한 값을 찍는다");
    resetAll(3);
    fpAvailable = false; finger.security_level = 2;
    fpInit();
    EXPECT(countLog("[FP] 센서 연결 확인 (용량 162, 등록 0개)") == 1, "B-1 문구 그대로");
    EXPECT(countLog("[FP] 보안 단계 2 → 3 요청 (쓰기 응답 코드 0, 센서가 답한 값 3)") == 1, "2 → 3 요청, 센서가 3 으로 답함");
    EXPECT(countLog("[FP] 설정: 보안 단계 3 · 터치당 시도 3회") == 1, "설정 줄");
    EXPECT(fpAvailable, "센서 사용 가능");
    resetAll(3);
    fpAvailable = false; finger.security_level = 2; finger.ignoreSecWrite = true;
    fpInit();
    EXPECT(countLog("센서가 답한 값 2)") == 1 && countLog("[FP] 설정: 보안 단계 2") == 1, "센서가 쓰기를 무시하면 읽은 값(2)이 그대로 로그에 남음");
    resetAll(3);
    fpAvailable = true; finger.pwOk = false;
    fpInit();
    EXPECT(countLog("[FP] 센서 응답 없음 — 지문 기능 끔") == 1 && !fpAvailable, "A-3 문구 · 지문 기능 끔");
    EXPECT(countLog("[FP] 설정:") == 0, "응답 없으면 설정 줄 없음");
    resetAll(3);
    fpAvailable = false; finger.security_level = 3;
    fpInit();
    EXPECT(countLog("요청") == 0, "이미 3 이면 쓰지 않음");

    title("O. 키 명령: 1~5 · t · P");
    resetAll(3);
    fpStats.touches = 5;
    fpSetSecurityLevelCommand(2);
    EXPECT(countLog("[FP] 보안 단계 2 요청 (쓰기 응답 코드 0, 센서가 답한 값 2) — 통계를 지웁니다") == 1 && fpStats.touches == 0, "단계 변경 + 통계 초기화");
    fpCycleRetryCommand(); EXPECT(fpRetryFrames == 5, "t: 3 → 5");
    fpCycleRetryCommand(); EXPECT(fpRetryFrames == 1, "t: 5 → 1");
    fpCycleRetryCommand(); EXPECT(fpRetryFrames == 3, "t: 1 → 3");
    EXPECT(countLog("[FP] 터치당 시도 5회로 바꿈 — 통계를 지웁니다") == 1, "t 로그");
    fpPrintStats();
    EXPECT(countLog("[FP 통계] 아직 판정한 터치 없음") == 1, "통계 없을 때 문구");

    // ----- Q. 짧은 터치 거르기 · 터치 기록 (2026-11-29 — 방 불을 켜고 끌 때 불일치가 쌓임) -----
    title("Q1. 거르지 않음(1장): 1장짜리 불일치도 센다 — 이전과 같음 · 뗄 때 터치 기록 한 줄");
    resetAll(3);
    fingerOn(); tick(); fingerOff(); tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && fpFailCount == 1, "1장 불일치도 1회");
    EXPECT(countLog("[FP 터치] 1장 · 200 ms · 장별 NF · 불일치 1회째") == 1, "터치 기록 줄 (장 수·시간·장별·판정)");
    EXPECT(countEvent("FP_SHORT_NOMATCH") == 0, "짧은 불일치 이벤트 없음");

    title("Q2. 2장 미만 거름: 1장짜리 불일치(불빛)는 안 세고 FP_SHORT_NOMATCH 로 기록만");
    resetAll(3); fpMinFrames = 2;
    fingerOn(); tick(); fingerOff(); tick();
    EXPECT(countLog("[FP] 불일치") == 0 && fpFailCount == 0 && fpStore.kv.count("fails") == 0, "틀린 횟수 그대로 0 (NVS 도 안 씀)");
    EXPECT(countEvent("FP_SHORT_NOMATCH", "frames=1,ms=200,min=2") == 1, "FP_SHORT_NOMATCH frames=1,ms=200,min=2");
    EXPECT(countEvent("FP_NOMATCH") == 0, "FP_NOMATCH 는 안 감");
    EXPECT(countLog("[FP 터치] 1장 · 200 ms · 장별 NF · 짧은 불일치 — 2장 미만이라 틀린 횟수에 안 넣음 (지금 0회)") == 1, "터치 기록 줄");
    EXPECT(fpStats.shortNoMatch == 1 && fpStats.mismatched == 0 && fpStats.touches == 1, "통계: 짧은 불일치 1");
    fpPrintStats();
    EXPECT(countLog("· 불일치 0 · 짧은 불일치 1 ·") == 1, "통계 줄에 짧은 불일치");

    title("Q3. 2장 미만 거름: 다른 손가락을 올려 둠(3장 다 못 찾음) → 3장째에 센다 · 뗄 때까지 본 장도 기록");
    resetAll(3); fpMinFrames = 2;
    fingerOn(); tick(); tick();
    EXPECT(fpFailCount == 0, "2장째까지는 아직");
    tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && fpFailCount == 1, "3장째 1회째");
    tick(); tick(); fingerOff(); tick();
    EXPECT(countLog("[FP 터치] 5장 · 1000 ms · 장별 NF NF NF - - · 불일치 1회째") == 1, "5장 기록 (판정 뒤 2장은 «-»)");

    title("Q4. 2장 미만 거름: 다른 손가락 2장 뒤 뗌 → 센다 (2장이면 짧지 않음)");
    resetAll(3); fpMinFrames = 2;
    fingerOn(); tick(); tick(); fingerOff(); tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && countEvent("FP_SHORT_NOMATCH") == 0, "2장 = 1회째");

    title("Q5. 3장 미만 거름이어도 일치는 첫 장에서 바로 연다");
    resetAll(3); fpMinFrames = 3;
    fingerOn(); finger.searchQ = {{FINGERPRINT_OK, 1, 130}}; tick();
    EXPECT(currentState == STATE_OPENING_WINDOW && countEvent("FP_MATCH", "id=1,conf=130") == 1, "첫 장 일치 → 열림");
    EXPECT(countLog("[FP 터치] 1장 · 0 ms · 장별 M · 일치 id=1") == 1, "일치는 그 자리에서 기록");

    title("Q6. 5장 미만 거름(시도 3회보다 큼): 3장 못 찾음 → 보류 → 5장째에 센다");
    resetAll(3); fpMinFrames = 5;
    fingerOn(); tick(); tick(); tick();
    EXPECT(fpFailCount == 0 && fpNoMatchPending && fpWaitLift, "3장째: 보류 (뗄 때까지 봄)");
    tick();
    EXPECT(fpFailCount == 0, "4장째: 아직");
    tick();
    EXPECT(countLog("[FP] 불일치 (1회째") == 1 && !fpNoMatchPending, "5장째: 1회째");
    EXPECT(finger.searchCalls == 3, "검색은 3번뿐 (보류 중엔 다시 안 찾음)");
    fingerOff(); tick();
    EXPECT(countLog("[FP 터치] 5장 · 1000 ms · 장별 NF NF NF - - · 불일치 1회째") == 1, "기록 줄 (5장 뒤 뗌 = 1000 ms)");
    EXPECT(countEvent("FP_SHORT_NOMATCH") == 0, "짧은 불일치 아님");

    title("Q7. 5장 미만 거름: 3장 못 찾고 4장째에 뗌 → 짧은 불일치");
    resetAll(3); fpMinFrames = 5;
    fingerOn(); tick(); tick(); tick(); tick(); fingerOff(); tick();
    EXPECT(fpFailCount == 0 && countEvent("FP_SHORT_NOMATCH", "frames=4,ms=800,min=5") == 1, "frames=4 짧은 불일치");
    EXPECT(countLog("[FP 터치] 4장 · 800 ms · 장별 NF NF NF - · 짧은 불일치") == 1, "기록 줄");

    title("Q8. 오래 올려 둔 것 — 장별은 16장까지, 나머지는 개수만");
    resetAll(3);
    fingerOn(); for (int i = 0; i < 30; i++) tick();
    fingerOff(); tick();
    EXPECT(countLog("[FP 터치] 30장 · 6000 ms · 장별 NF NF NF - - - - - - - - - - - - - …+14 · 불일치 1회째") == 1, "…+14");

    title("Q9. 특징 못 뽑음·사진 읽기 오류도 기록 — 횟수엔 안 넣음 (읽기 오류는 장 수에도 안 넣음)");
    resetAll(3); fpMinFrames = 2;
    fingerOn(); finger.tzQ = {FINGERPRINT_IMAGEMESS}; tick();
    finger.img = FINGERPRINT_IMAGEFAIL; tick();
    fingerOn(); finger.tzQ = {FINGERPRINT_IMAGEMESS, FINGERPRINT_IMAGEMESS}; tick(); tick();
    fingerOff(); tick();
    EXPECT(countLog("[FP 터치] 3장 · 800 ms · 장별 T6 I3 T6 T6 · 특징 못 뽑음 — 횟수에 안 넣음") == 1, "T6 I3 T6 T6 · 3장");
    EXPECT(fpFailCount == 0, "횟수 0");

    title("Q10. 2장 미만 거름: 1장짜리 불빛 10번 → 제한·알림 없음");
    resetAll(3); fpMinFrames = 2;
    for (int i = 0; i < 10; i++) { fingerOn(); tick(); fingerOff(); tick(); }
    EXPECT(fpFailCount == 0 && countEvent("FP_LOCKOUT") == 0 && !fpLockedOut, "횟수 0 · 제한 없음");
    EXPECT(countEvent("FP_SHORT_NOMATCH") == 10, "짧은 불일치 10건 기록");

    title("Q11. 부팅 직후 — 보호가 풀린 뒤 1장 깜빡임 (11-29 19:00:57 의 «1회째») · 2장 미만 거름이면 안 셈");
    resetAll(3); fpMinFrames = 2; fpBootGuard = true;
    fingerOn(); tick(); tick();
    fingerOff(); tick();
    EXPECT(!fpBootGuard && countLog("부팅 때 센서 위에 있던 것이 떨어졌습니다") == 1, "부팅 보호 풀림");
    fingerOn(); tick(); fingerOff(); tick();
    EXPECT(fpFailCount == 0 && countEvent("FP_SHORT_NOMATCH", "frames=1,ms=200,min=2") == 1, "그 뒤 1장 깜빡임은 짧은 불일치");

    title("Q12. 보류 중 키패드로 열림 → 짧은 불일치로 정리 (열리면 횟수는 어차피 0)");
    resetAll(3); fpMinFrames = 5;
    fingerOn(); tick(); tick(); tick();
    changeState(STATE_OPENING_WINDOW, "KEYPAD_VERIFIED"); tick();
    EXPECT(!fpNoMatchPending && fpFailCount == 0 && countEvent("FP_SHORT_NOMATCH") == 1, "보류 정리");
    EXPECT(fpTouchFrames == 0, "터치 기록 비움");

    printf("\n결과: 통과 %d · 실패 %d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
