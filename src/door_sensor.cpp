// 뚜껑 스위치 (IO34) 읽기 · 흔들림 거르기 · 열림 대기 떨림 기록 — 설명은 include/door_sensor.h (main.cpp 에서 2026-12-01 옮김 · 동작은 그대로)
#include <Arduino.h>
#include "pins.h"       // PIN_LID
#include "config.h"
#include "fsm.h"        // currentState · stateTimer · stateCode (읽기만)
#include "door_sensor.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

int lidStable = -1, lidRaw = -1;              // IO34 확정값·날값 (0 = 닫힘 · 1 = 열림)
unsigned long lidRawSince = 0;
static unsigned long doorNow = 0;              // 마지막 doorInit · doorPoll 이 읽은 millis() — doorPolledAt() (main 의 판정이 같은 시각을 쓴다)

void doorInit() {
    pinMode(PIN_LID, INPUT);
    lidStable = lidRaw = digitalRead(PIN_LID);
    unsigned long now = millis();
    lidRawSince = now;
    doorNow = now;
    Serial.printf("[뚜껑] 처음 IO34=%d (%s) \n", lidStable, lidStable == 0 ? "닫힘 · 레버 눌림" : "열림 · 레버 풀림 또는 스위치 없음");
}

unsigned long doorPolledAt() { return doorNow; }

// 열림 대기 동안의 «당김» 판정만 짧게 거른다 (2026-11-29, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자» — 안은 에이전트).
//   걸쇠가 걸린 채 당기면 뚜껑이 유격만큼만 들려, 그 자리가 스위치 문턱이면 접점이 빠르게 붙었다 떨어진다(사용자가 들은 «딸깍딸깍»).
//   0.2초 «계속 풀림» 이 안 생겨 당김을 못 잡았다고 본다(11-29 00:24~00:31 — `[뚜껑]` 줄 0, 추정). 닫을 때·잠김 중 강제 개방은
//   LID_DEBOUNCE_MS(0.2초) 그대로 — 그 값은 닫을 때 잠금고리 떨림 때문에 넣은 것이다(11-28 14:39 덜 닫힘).
//   열림 대기가 끝나면 그 15초 동안 날값이 몇 번 바뀌었는지 · 풀림이 가장 길게 이어진 시간 · 풀림 누적을 한 줄, 바뀐 적이 있으면
//   처음 바뀐 시각(최대 LID_WIN_FLIP_LOG 개)을 한 줄 더 남긴다(문턱 추정을 확인하려는 것).
static const unsigned long LID_PULL_DEBOUNCE_MS = 30;
// 열림 대기 중 «흔들림» 도 당김으로 본다 (2026-11-30, 사용자 «그럼 잡음을 배제하고 열림을 판정 할수는 없는거야? 하드웨어는 멀티미터로 봤는데
//   정상 작동해» → 메인 세션 안에 «그렇게 해» — 방식·값은 에이전트 판단).
//   11-30 00:08~00:24 열림 대기 일곱 번 모두 당겨도 «날값 바뀜 638~863번 · 풀림 가장 길게 36~50 ms» 라 30 ms 판정까지 가는 연속 풀림이
//   한 번도 안 생겨 솔레노이드가 안 켜졌다(서버 기록). 같은 때 잠김 중 당김은 0.2초 판정으로 깨끗이 «열림» 이었다. 원인은 확정 못 함 —
//   레버가 걸쇠 유격 끝에서 문턱에 걸려 떠는 쪽을 의심한다. 그래서 열림 대기 동안만 날값 1(풀림)인 시간을 «이어진 것» 이 아니라
//   «모두 더한 것» 으로도 본다: LID_PULL_SUM_MS 를 넘으면 당긴 것. 15초에 800번이면 풀림 구간이 평균 수십 ms 라 1초 안에 넘고,
//   뚜껑을 안 건드린 대기는 바뀜 0번 · 누적 0 ms 다(00:07:29). 잠김 중 강제 개방·닫힘·덜 닫힘 판정은 그대로.
static const unsigned long LID_PULL_SUM_MS = 120;
static const uint8_t LID_WIN_FLIP_LOG = 24;  // 대기 끝에 적는 «처음 바뀐 시각» 개수 (시리얼 → 서버 기록 칸이 64줄이라 한 줄로)
static unsigned long lidWinAt = 0;           // 지켜보는 열림 대기의 시작 시각(stateTimer) — 0 = 지켜보는 중 아님
static uint16_t lidWinFlips = 0;             // 그동안 날값이 바뀐 횟수
uint32_t lidFlipTotal = 0;            // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)
uint16_t lidSecFlips = 0;             // ⚠ 진단 — 상태와 상관없이 날값이 바뀐 횟수 (v12Poll 이 1초마다 찍고 지운다 · 2026-11-30 9V 에서 뚜껑을 못 잡은 까닭 재기)
static unsigned long lidWinMaxOpenMs = 0;    // 날값 1(풀림)이 가장 길게 이어진 시간
static unsigned long lidWinOpenSumMs = 0;    // 날값 1(풀림)인 시간을 모두 더한 것 (끝난 구간만 — 지금 이어지는 몫은 lidWinOpenNow 로)
static int lidWinStartRaw = -1;              // 대기 시작 때 날값 (처음 바뀐 시각 줄의 시작값)
static uint16_t lidWinFlipAt[LID_WIN_FLIP_LOG];   // 처음 바뀐 시각들 (대기 시작부터 ms — 값은 번갈아라 안 적는다)

// 지금 이어지는 풀림 구간 중 이번 대기 안에 든 몫 — 대기 전부터 풀려 있었으면 대기 시작부터 센다
static unsigned long lidWinOpenNow(unsigned long now) {
    if (lidRaw != 1) return 0;
    unsigned long from = ((long)(lidRawSince - lidWinAt) < 0) ? lidWinAt : lidRawSince;
    return now - from;
}

// loop() 에서 부른다 — 읽기·흔들림 거르기·기록만 하고 사건 비트(include/door_sensor.h)를 돌려준다 · 동작(판정)은 main.cpp lidOnEvent
uint8_t doorPoll() {
    int v = digitalRead(PIN_LID);
    unsigned long now = millis();
    doorNow = now;
    bool window = currentState == STATE_OPENING_WINDOW;
    if (window && lidWinAt != stateTimer) {          // 새 열림 대기 — 떨림 세기를 처음부터
        lidWinAt = stateTimer;
        lidWinFlips = 0;
        lidWinMaxOpenMs = 0;
        lidWinOpenSumMs = 0;
        lidWinStartRaw = lidRaw;
    } else if (!window && lidWinAt != 0) {           // 열림 대기가 끝남 — 한 줄 (+ 바뀐 적이 있으면 처음 바뀐 시각 한 줄)
        unsigned long openNow = lidWinOpenNow(now);
        if (openNow > lidWinMaxOpenMs) lidWinMaxOpenMs = openNow;
        Serial.printf("[뚜껑] 열림 대기 끝 (%s) — 접점 날값 바뀜 %u번 · 풀림이 가장 길게 이어진 시간 %lu ms · 풀림 누적 %lu ms (당김 판정 %lu ms 연속 또는 %lu ms 누적 · 다른 때 %lu ms)\n",
                      stateCode(currentState), (unsigned)lidWinFlips, lidWinMaxOpenMs, lidWinOpenSumMs + openNow,
                      LID_PULL_DEBOUNCE_MS, LID_PULL_SUM_MS, LID_DEBOUNCE_MS);
        if (lidWinFlips > 0) {
            char buf[24 * 6 + 1];
            size_t n = 0;
            uint8_t cnt = lidWinFlips < LID_WIN_FLIP_LOG ? (uint8_t)lidWinFlips : LID_WIN_FLIP_LOG;
            buf[0] = 0;
            for (uint8_t i = 0; i < cnt && n < sizeof buf; i++) n += snprintf(buf + n, sizeof buf - n, " %u", (unsigned)lidWinFlipAt[i]);
            Serial.printf("[뚜껑] 열림 대기 처음 바뀐 시각 (대기 시작부터 ms · 시작값 %d · %u개):%s\n", lidWinStartRaw, (unsigned)cnt, buf);
        }
        lidWinAt = 0;
    }
    bool flipped = false;
    if (v != lidRaw) {
        if (lidSecFlips < 0xFFFF) lidSecFlips++;
        lidFlipTotal++;
        if (window) {
            if (lidWinFlips < LID_WIN_FLIP_LOG) {
                unsigned long at = now - lidWinAt;
                lidWinFlipAt[lidWinFlips] = at > 0xFFFF ? 0xFFFF : (uint16_t)at;
            }
            if (lidWinFlips < 0xFFFF) lidWinFlips++;
            unsigned long span = lidWinOpenNow(now);   // 1 → 0 이면 끝난 풀림 구간 (0 → 1 이면 0)
            if (span > lidWinMaxOpenMs) lidWinMaxOpenMs = span;
            lidWinOpenSumMs += span;
        }
        lidRaw = v;
        lidRawSince = now;
        flipped = true;
    }
    if (window) {
        unsigned long openNow = lidWinOpenNow(now);
        if (openNow > lidWinMaxOpenMs) lidWinMaxOpenMs = openNow;
        // 흔들림 — 풀림을 모두 더해 LID_PULL_SUM_MS 를 넘으면 당긴 것 (연속 30 ms 판정보다 먼저 와도 같은 길)
        if (lidWinOpenSumMs + openNow >= LID_PULL_SUM_MS) {
            Serial.printf("[뚜껑] 열림 대기 중 흔들림 — 풀림 누적 %lu ms · 바뀜 %u번 → 당긴 것으로 보고 솔레노이드를 켭니다\n",
                          lidWinOpenSumMs + openNow, (unsigned)lidWinFlips);
            return flipped ? (DOOR_EV_FLIP | DOOR_EV_PULL) : DOOR_EV_PULL;
        }
    }
    if (flipped) return DOOR_EV_FLIP;
    unsigned long need = (window && v == 1) ? LID_PULL_DEBOUNCE_MS : LID_DEBOUNCE_MS;
    if (v == lidStable || now - lidRawSince < need) return 0;
    lidStable = v;
    Serial.printf("[뚜껑] %s (IO34=%d · 상태 %s)\n", v ? "열림" : "닫힘", v, stateCode(currentState));
    return DOOR_EV_CHANGED;
}
