// 부저 · RGB 상태 알림 — 설명은 include/notify.h (main.cpp «5-2. 부저 · RGB 상태 알림» 에서 2026-11-30 옮김 · 동작은 그대로)
#include <Arduino.h>
#include "lcd.h"        // lcdLinkText — 네트워크 끊김 기록 줄
#include "keypad.h"     // keypadSetupMode — 설정 모드면 파랑
#include "pins.h"       // PIN_RGB_R·G·B · PIN_BUZZER
#include "config.h"
#include "fsm.h"        // currentState (읽기만)
#include "notify.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// main.cpp 에 있는 값 (읽기만)
extern volatile bool mqttConnected;   // 서버에 붙어 있나 — 네트워크 끊김 표시
// ==========================================
// 5-2. 부저 · RGB 상태 알림
// ==========================================
// ▶ 이슈 #4 — 이 절 전체(소리표 · 색 · notify* · notifyTick · 네트워크 끊김 표시)를 src/notify.cpp 로. 선언은 include/notify.h 에 이미 있다.
//   6-2 의 emergencyIndicate 가 쓰는 buzzOff · rgbWrite 는 notify 쪽에 «비상 표시 한 번» 함수를 두고 그걸 부르게 바꾼다.
//   색을 고를 때 쓰는 currentState(fsm.h) · keypadSetupMode(keypad.h) · mqttConnected(extern)는 읽기만 한다. 규칙 = docs/refactoring.md
// 구동은 시험 스케치 v2.8 과 같다 — RGB = LEDC 0·1·2번 채널(5kHz·8비트) · 부저 = LEDC 6번 채널(따로 쓰는 타이머라 RGB 주파수와 안 엮임).
// 부저(9055)는 소리판을 PWM 으로 흔드는 수동 부저라 ledcWriteTone(채널, Hz) 한 줄로 음 높이를 바꾼다 (코어 3.20017 은 부를 때마다
// 6번 채널의 타이머 3 을 그 주파수·50% 로 다시 잡는다). 같은 회로에서 시험 스케치 v2.4 가 1047~2093Hz 음계를 냈고(2026-11-24),
// 가장 크게 들린 것은 공진점 2.7kHz 다 — 그래서 알려야 하는 소리는 공진점 근처, «낮은 음» 만 1kHz 로 둔다.
//
// 색·소리 체계 — 사용자 2026-11-27 «프로덕션 레벨로 올리고 실측은 나중에 종합테스트 할떄 하는걸로». 상용 도어락·금고 관례(초록 = 허용 ·
// 빨강 = 거부·경보 · 노랑 = 주의 · 파랑 = 설정 모드 · 평소 끔)를 따른 에이전트 판단 값이다. 밝기·크기·길이가 실물에서 알아보기 좋은지는 종합 시험 때 잰다.
//   상태·사건                         | RGB                         | 부저                                  | 길이
//   잠김(평소)·열림·닫는 중           | 끔 (전력)                   | —                                     | —
//   키 누름                           | —                           | 아주 짧은 틱 2.7kHz                   | 15ms
//   성공 (비번·지문 맞음·저장·지움)   | 초록 잠깐                   | 짧은 두 음 오름 2.0 → 2.7kHz          | 70 · 쉼 40 · 90ms / 초록 1초
//   열림 유예·통전 (당기면 열린다)    | 초록 켜짐                   | —                                     | 유예 동안
//   실패 (틀림·등록 실패·거절)        | 빨강 잠깐                   | 낮은 긴 음 1.0kHz                     | 500ms / 빨강 1초
//   입력 제한·봉인·지문 잠금          | 빨강 깜빡임 250ms           | 짧은 세 음 2.7kHz                     | 90ms × 3 (쉼 90) / 깜빡임 3초
//   관리자 메뉴·등록 중 (설정 모드)   | 파랑 켜짐                   | 들어갈 때 짧은 한 음 2.7kHz           | 60ms
//   덜 닫힘                           | 노랑 깜빡임 500ms           | 띠딕 2.7kHz → 3초 쉼, 잠길 때까지 되풀이 | 80 · 쉼 70 · 80ms · 쉼 3초
//   경보 (강제 개방)                  | 빨강 빠른 깜빡임 125ms      | 사이렌 2.0 ↔ 2.9kHz 번갈아            | 250ms씩 · ALARM_BEEP_MS 동안, 그 뒤 깜빡임만
//   비상 전원 (9V · 6-2)              | 빨강 잠깐 (5초마다)         | 짧은 한 음 2.7kHz                     | EMERGENCY_* 값 (12V 확인은 2초마다)
//   네트워크 끊김 (서버 60초 넘게 못 붙음) | 노랑 짧게 두 번 (10초마다)  | 내림 두 음 2.7 → 2.0kHz (키 누르면 소리만 멈춤) | NET_* 값 — 원래 불이 꺼진 상태에서만
// 부저는 막고 기다리지 않는다(키 «틱» 만 예외) — loop() 의 notifyTick() 이 칸마다 음 높이를 바꾸고 끈다. 실측은 종합 시험 때.
static const uint8_t  LEDC_CH_R = 0, LEDC_CH_G = 1, LEDC_CH_B = 2;
static const uint8_t  LEDC_CH_BUZZER = 6;               // 6번 = 타이머 3 — RGB(타이머 0·1)와 따로
static const uint16_t BUZZER_HZ = 2700;                 // 9055 공진점 (시험 스케치에서 가장 크게 들린 값)
static const uint16_t KEY_TICK_HZ = BUZZER_HZ;
static const unsigned long KEY_TICK_MS = 15;            // 임시값 — 키 «틱» (이 동안만 loop 를 막는다)
static const unsigned long ALARM_BEEP_MS = 30000;       // 임시값 — 경보음을 울리는 시간 (그 뒤엔 빨강 깜빡임만)
static const unsigned long RGB_BLINK_MS  = 500;         // 임시값 — 덜 닫힘 깜빡임 반 주기
static const unsigned long RGB_FAST_MS   = 125;         // 임시값 — 경보 깜빡임 반 주기
static const unsigned long RGB_LOCK_MS   = 250;         // 임시값 — 제한·봉인 깜빡임 반 주기
static const unsigned long RGB_OK_MS     = 1000;        // 임시값 — 성공 초록 · 실패 빨강을 켜 두는 시간
static const unsigned long RGB_LOCKSHOW_MS = 3000;      // 임시값 — 제한·봉인 깜빡임을 보이는 시간

struct BuzzStep { uint16_t hz; uint16_t ms; };   // hz 0 = 쉼
static const BuzzStep SND_OK[]    = {{2000, 70}, {0, 40}, {2700, 90}};
static const BuzzStep SND_FAIL[]  = {{1000, 500}};
static const BuzzStep SND_LOCK[]  = {{2700, 90}, {0, 90}, {2700, 90}, {0, 90}, {2700, 90}};
static const BuzzStep SND_MODE[]  = {{2700, 60}};
// 덜 닫힘 — 띠딕 → 3초 쉼 (2026-11-29, 사용자 «띠딕 3초뒤 띠딕 하는 그런 알림» · «잠길 때까지 계속». 예전엔 «띠 띠 띠 띠» 한 번만 울렸다).
//   덜 닫힘인 동안 notifyTick 이 끝날 때마다 다시 틀어 잠길 때까지 되풀이한다(다른 소리에 끊겨도 이어 감). 음 길이는 에이전트 판단.
static const BuzzStep SND_AJAR[]  = {{2700, 80}, {0, 70}, {2700, 80}, {0, 3000}};
static const BuzzStep SND_ALARM[] = {{2000, 250}, {2900, 250}};   // 사이렌 — 되풀이
static const BuzzStep SND_NET_LOST[] = {{2700, 90}, {0, 40}, {2000, 120}};   // 내림 두 음 — 성공음(오름 2.0 → 2.7)의 반대
#define SND_LEN(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

static const uint8_t RGB_OFF[3]   = {0, 0, 0};
static const uint8_t RGB_GREEN[3] = {0, 255, 0};
static const uint8_t RGB_RED[3]   = {255, 0, 0};
static const uint8_t RGB_BLUE[3]  = {0, 0, 255};
static const uint8_t RGB_AMBER[3] = {255, 140, 0};   // 임시값 — 모듈에서 노랑으로 보이는 비율은 종합 시험 때

static const BuzzStep* buzzSeq = NULL;
static uint8_t buzzLen = 0, buzzIdx = 0;
static bool buzzRepeat = false;
static unsigned long buzzStepAt = 0, buzzRepeatUntil = 0;

static uint8_t rgbShown[3] = {1, 1, 1};                 // 마지막으로 쓴 값 (바뀔 때만 다시 쓴다)
static const uint8_t* rgbFlashColor = RGB_OFF;
static unsigned long rgbFlashAt = 0, rgbFlashUntil = 0, rgbFlashBlink = 0;

static void rgbWrite(uint8_t r, uint8_t g, uint8_t b) {
    if (rgbShown[0] == r && rgbShown[1] == g && rgbShown[2] == b) return;
    rgbShown[0] = r;
    rgbShown[1] = g;
    rgbShown[2] = b;
    ledcWrite(LEDC_CH_R, r);
    ledcWrite(LEDC_CH_G, g);
    ledcWrite(LEDC_CH_B, b);
}

static void rgbSet(const uint8_t* c, bool on = true) {
    if (on) rgbWrite(c[0], c[1], c[2]);
    else rgbWrite(0, 0, 0);
}

static void buzzOff() {
    ledcWriteTone(LEDC_CH_BUZZER, 0);
    ledcWrite(LEDC_CH_BUZZER, 0);
}

static void buzzTone(uint16_t hz) {
    if (hz == 0) buzzOff();
    else ledcWriteTone(LEDC_CH_BUZZER, hz);
}

void notifyInit() {
    ledcSetup(LEDC_CH_R, 5000, 8);
    ledcSetup(LEDC_CH_G, 5000, 8);
    ledcSetup(LEDC_CH_B, 5000, 8);
    ledcAttachPin(PIN_RGB_R, LEDC_CH_R);
    ledcAttachPin(PIN_RGB_G, LEDC_CH_G);
    ledcAttachPin(PIN_RGB_B, LEDC_CH_B);
    rgbWrite(0, 0, 0);
    ledcSetup(LEDC_CH_BUZZER, BUZZER_HZ, 10);
    ledcAttachPin(PIN_BUZZER, LEDC_CH_BUZZER);
    buzzOff();
}

// 소리 하나를 처음부터 (울리던 것은 끊는다). repeatMs > 0 이면 그 시간 동안 되풀이
static void buzzPlay(const BuzzStep* seq, uint8_t len, unsigned long repeatMs = 0) {
    buzzSeq = seq;
    buzzLen = len;
    buzzIdx = 0;
    buzzRepeat = repeatMs > 0;
    buzzRepeatUntil = millis() + repeatMs;
    buzzStepAt = millis();
    buzzTone(seq[0].hz);
}

static void buzzStop() {
    buzzSeq = NULL;
    buzzRepeat = false;
    buzzOff();
}

// 키를 누를 때마다 — KEY_TICK_MS 만 막고 바로 끈다 (울리던 소리가 있으면 그대로 둔다)
void buzzClick() {
    if (buzzSeq != NULL) return;
    ledcWriteTone(LEDC_CH_BUZZER, KEY_TICK_HZ);
    delay(KEY_TICK_MS);
    buzzOff();
}

// 상태 색 위에 잠깐 덮어 보이는 색 — blinkMs > 0 이면 그 반 주기로 깜빡인다
static void rgbFlash(const uint8_t* c, unsigned long ms, unsigned long blinkMs = 0) {
    rgbFlashColor = c;
    rgbFlashAt = millis();
    rgbFlashUntil = rgbFlashAt + ms;
    if (rgbFlashUntil == 0) rgbFlashUntil = 1;
    rgbFlashBlink = blinkMs;
}

void notifyOk()   { buzzPlay(SND_OK, SND_LEN(SND_OK));     rgbFlash(RGB_GREEN, RGB_OK_MS); }
void notifyFail() { buzzPlay(SND_FAIL, SND_LEN(SND_FAIL)); rgbFlash(RGB_RED, RGB_OK_MS); }
void notifyLock() { buzzPlay(SND_LOCK, SND_LEN(SND_LOCK)); rgbFlash(RGB_RED, RGB_LOCKSHOW_MS, RGB_LOCK_MS); }
void notifyMode() { buzzPlay(SND_MODE, SND_LEN(SND_MODE)); }   // 관리자 메뉴 들어감 — 색은 notifyTick 이 파랑으로

// 네트워크 끊김 표시 (2026-11-28, 사용자 «노랑으로 해서 해 이제 만들어 논의 했던거» — 안은 에이전트, 주기 10초·두 번·음계는 사용자 안).
//   관례 (웹 검색 2026-11-28): DSC 경보 패널 «문제» = 노란 표시등 + 10초마다 짧은 삑 두 번, 키를 누르면 소리만 멈춤 ·
//   구글 네스트 와이파이 «천천히 깜빡이는 노랑 = 네트워크 오류» · 이어콘 연구 «낮아지는 음 = 사라짐». 파랑은 이 금고에서 «설정 모드» 라 안 쓴다.
//   - 시작: 서버(MQTT) 연결이 NET_LOSS_GRACE_MS 넘게 끊김 — 서버의 «연결 끊김» 알림(60초)과 같게. 부팅 직후·잠깐 끊김엔 안 울린다.
//   - 원래 불이 꺼진 상태(잠김·열림·닫는 중, 설정 모드 아님)에서만 — 경보·덜 닫힘·열림 대기·설정 모드·잠깐 켜는 색이 먼저다.
//     다른 소리가 울리는 중이면 그 차례 소리는 건너뛴다. 위험도가 비상 전원(5초마다)보다 낮아 더 드물고, 펄스는 두 번까지만(IEC 60601-1-8 의
//     «세 번 = 중간 위험» 보다 아래).
//   - 아무 키나 누르면 소리만 멈춘다(누른 키는 그대로 쓴다). 불빛은 다시 붙을 때까지. 다시 붙으면 소리 끔도 풀린다.
//   - 기록: 시작·소리 끔·다시 붙음 세 가지만 한 줄씩 (차례마다는 안 적는다).
static const unsigned long NET_LOSS_GRACE_MS = 60000;
static const unsigned long NET_LOSS_EVERY_MS = 10000;
static const unsigned long NET_BLINK_MS      = 120;    // 임시값 — 노랑 한 번 켜는 길이이자 두 번 사이 쉼
unsigned long netDownSince = 0;                 // 서버 연결이 끊긴 것을 처음 본 시각 (0 = 붙어 있음)
static bool netLossActive = false;                     // 표시 중
static bool netLossMuted = false;                      // 키를 눌러 소리만 껐다
static unsigned long netLossCycleAt = 0;               // 이번 표시 차례를 시작한 시각

// 키를 누르면 (keypadPoll) — 소리만 끈다
void netLossMute() {
    if (!netLossActive || netLossMuted) return;
    netLossMuted = true;
    Serial.println("[네트워크] 키를 눌러 끊김 소리를 멈춤 — 노랑 깜빡임은 다시 붙을 때까지");
}

// notifyTick 에서 — 끊김을 지켜보고, 표시할 차례면 노랑을 그리고 true (그 아래 상태 색은 건너뛴다)
static bool netLossTick(unsigned long now) {
    if (mqttConnected) {
        if (netLossActive) {
            Serial.printf("[네트워크] 서버에 다시 붙음 — 끊김 표시를 멈춥니다 (끊긴 채 약 %lu초 · 소리 %s)\n",
                          (now - netDownSince) / 1000, netLossMuted ? "꺼 두었음" : "울렸음");
        }
        netDownSince = 0;
        netLossActive = false;
        netLossMuted = false;
        return false;
    }
    if (netDownSince == 0) netDownSince = now ? now : 1;
    if (!netLossActive) {
        if (now - netDownSince < NET_LOSS_GRACE_MS) return false;
        netLossActive = true;
        netLossCycleAt = now - NET_LOSS_EVERY_MS;   // 곧바로 첫 차례
        Serial.printf("[네트워크] 서버 연결이 %lu초 넘게 끊김 (%s) — %lu초마다 노랑 두 번·내림 두 음 (아무 키나 누르면 소리만 멈춤)\n",
                      NET_LOSS_GRACE_MS / 1000, lcdLinkText(), NET_LOSS_EVERY_MS / 1000);
    }
    bool flashing = rgbFlashUntil != 0 && (long)(now - rgbFlashUntil) < 0;
    bool quiet = !flashing && ((currentState == STATE_LOCKED && !keypadSetupMode()) ||
                               currentState == STATE_OPEN || currentState == STATE_CLOSING);
    if (!quiet) return false;
    if (now - netLossCycleAt >= NET_LOSS_EVERY_MS) {
        netLossCycleAt = now;
        if (!netLossMuted && buzzSeq == NULL) buzzPlay(SND_NET_LOST, SND_LEN(SND_NET_LOST));
    }
    unsigned long t = now - netLossCycleAt;
    if (t >= 3 * NET_BLINK_MS) return false;   // 두 번 깜빡임이 끝났으면 평소 색(끔)으로
    rgbSet(RGB_AMBER, t < NET_BLINK_MS || t >= 2 * NET_BLINK_MS);
    return true;
}

// changeState 에서 부른다 — 경보·덜 닫힘 소리만 상태가 정하고, 색은 notifyTick 이 상태를 보고 고른다
void notifyState(SafeState s) {
    if (s == STATE_FORCED_ENTRY) {
        buzzPlay(SND_ALARM, SND_LEN(SND_ALARM), ALARM_BEEP_MS);
    } else if (s == STATE_AJAR_WARNING) {
        buzzPlay(SND_AJAR, SND_LEN(SND_AJAR));   // 되풀이는 notifyTick 이 한다
    } else if (buzzRepeat || buzzSeq == SND_AJAR) {
        buzzStop();   // 경보·덜 닫힘에서 벗어나면 그 소리를 끊는다 (덜 닫힘의 3초 쉼이 남아 키 «틱» 을 막지 않게)
    }
}

// loop() 에서 부른다 — 부저 다음 칸 · 상태 색 (바뀔 때만 쓴다)
void notifyTick() {
    unsigned long now = millis();
    if (buzzSeq != NULL && now - buzzStepAt >= buzzSeq[buzzIdx].ms) {
        buzzStepAt = now;
        buzzIdx++;
        if (buzzIdx >= buzzLen) {
            if (buzzRepeat && (long)(now - buzzRepeatUntil) < 0) {
                buzzIdx = 0;
            } else {
                buzzStop();
            }
        }
        if (buzzSeq != NULL) buzzTone(buzzSeq[buzzIdx].hz);
    }
    // 덜 닫힘인 동안은 띠딕(+3초 쉼)을 잠길 때까지 되풀이 — 끝났거나 다른 소리(키 성공·실패 등)가 끝난 뒤면 다시 튼다
    if (currentState == STATE_AJAR_WARNING && buzzSeq == NULL) buzzPlay(SND_AJAR, SND_LEN(SND_AJAR));

    if (netLossTick(now)) return;   // 네트워크 끊김 노랑 — 원래 불이 꺼진 상태에서만 그린다
    if (rgbFlashUntil != 0 && (long)(now - rgbFlashUntil) < 0) {
        rgbSet(rgbFlashColor, rgbFlashBlink == 0 || ((now - rgbFlashAt) / rgbFlashBlink) % 2 == 0);
        return;
    }
    rgbFlashUntil = 0;
    switch (currentState) {
        case STATE_LOCKED:          rgbSet(keypadSetupMode() ? RGB_BLUE : RGB_OFF); break;
        case STATE_OPENING_WINDOW:
        case STATE_SOLENOID_ACTIVE: rgbSet(RGB_GREEN); break;
        case STATE_OPEN:
        case STATE_CLOSING:         rgbSet(RGB_OFF); break;
        case STATE_AJAR_WARNING:    rgbSet(RGB_AMBER, (now / RGB_BLINK_MS) % 2 == 0); break;
        case STATE_FORCED_ENTRY:    rgbSet(RGB_RED, (now / RGB_FAST_MS) % 2 == 0); break;
    }
}

// 출력을 다 끈다 (OTA 시작 때)
void notifyAllOff() {
    buzzStop();
    rgbFlashUntil = 0;
    rgbWrite(0, 0, 0);
}

// 디버그 모드가 읽는 값 (include/notify.h NotifyDbg) — 부저는 LEDC 에 실제로 걸린 값(듀티·주파수)을 읽는다
void notifyDebug(NotifyDbg* o) {
    o->buzzing = buzzSeq != NULL;
    o->buzzDuty = ledcRead(LEDC_CH_BUZZER);
    o->buzzHz = o->buzzDuty ? (uint32_t)ledcReadFreq(LEDC_CH_BUZZER) : 0;
    o->rgb[0] = rgbShown[0];
    o->rgb[1] = rgbShown[1];
    o->rgb[2] = rgbShown[2];
    o->netLoss = netLossActive;
    o->netLossMuted = netLossMuted;
}

// 비상 표시 한 번 — 6-2 비상 동작이 부른다 (main.cpp emergencyIndicate · 배터리로 깨어 있는 동안 5초마다에서 2026-11-30 옮김 · 동작은 그대로)
//   빨강을 켜고 2.7kHz 로 짧게 한 번. 비상 표시라 이것만 막고 기다린다
void notifyEmergencyBlink(unsigned long redMs, unsigned long beepMs) {
    rgbWrite(255, 0, 0);
    ledcWriteTone(LEDC_CH_BUZZER, BUZZER_HZ);
    delay(beepMs);
    buzzOff();
    if (redMs > beepMs) delay(redMs - beepMs);
    rgbWrite(0, 0, 0);
}
