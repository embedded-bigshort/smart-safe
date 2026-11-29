// 뚜껑 스위치 (IO34) 읽기 — 설명은 include/door_sensor.h (main.cpp «5. 금고 상태 머신» 의 «뚜껑 스위치» 에서 2026-11-29 옮김 · 동작은 그대로)
#include <Arduino.h>
#include "pins.h"
#include "fsm.h"
#include "door_sensor.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// ---------- 뚜껑 스위치 (IO34) ----------
// 실물 확인 (2026-11-28 조립 뒤) — 처음에는 스위치를 금고에 달기 전에 만든 코드였고, 조립한 실물로 여닫아 확인했다.
//   열림 대기 «당김» 판정은 2026-11-29 에 0.03초로 바꿨다(LID_PULL_DEBOUNCE_MS — 아래 doorPoll 위 주석).
// 결선 COM·NO (실물 2026-11-28 — 사용자 «그냥 이대로 하는걸로 하자 반대로 하면 되니까»): COM → GND · NO → IO34 · IO34 ↔ 3.3V 10kΩ 풀업.
//   닫힘(레버 눌림) = NO 붙음 → IO34 0 · 열림(뚜껑 들림) = 1 (시험 스케치에서 눌러 둔 동안 0 이 3~4초 이어짐). 입력 전용이라 안쪽 풀업이 없다 → INPUT.
//   선이 빠지면 풀업 때문에 1 = «열림» 으로 읽혀 잠김 중이면 경보가 난다(조용히 «닫힘» 으로 보이지 않는다). 닫혀 있는 동안 풀업으로 약 0.33mA.
// 흔들림 거르기 — 2026-11-28 30ms → 200ms (사용자 «지금 꽉닫혔고 지글링 떄문아님?» · «그렇게 하고 테스트 해볼꼐»).
//   닫는 중 스위치가 한 번만 풀려도 3초를 다시 세는데, 잠금고리를 걸 때의 떨림이 30ms 로는 «풀림» 으로 잡혀 14:39·14:40 에
//   «덜 닫힘» 이 났다(서버 기록 — 떨림 횟수는 못 셌다). 당김·강제 개방 감지가 0.2초 늦어지는 것은 쓰는 데 차이가 없다(에이전트 판단).
const unsigned long LID_DEBOUNCE_MS = 200;
static int lidStable = -1, lidRaw = -1;              // IO34 확정값·날값 (0 = 닫힘 · 1 = 열림)
static unsigned long lidRawSince = 0;
static unsigned long lidChangedAt = 0;        // 확정값을 정한 시각 (doorInit 때 · doorPoll 이 바꾼 때) — doorChangedAt() 이 돌려준다

void doorInit() {
    pinMode(PIN_LID, INPUT);
    lidStable = lidRaw = digitalRead(PIN_LID);
    unsigned long now = millis();
    lidRawSince = now;
    lidChangedAt = now;
    Serial.printf("[뚜껑] 처음 IO34=%d (%s) \n", lidStable, lidStable == 0 ? "닫힘 · 레버 눌림" : "열림 · 레버 풀림 또는 스위치 없음");
}

// 열림 대기 동안의 «당김» 판정만 짧게 거른다 (2026-11-29, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자» — 안은 에이전트).
//   걸쇠가 걸린 채 당기면 뚜껑이 유격만큼만 들려, 그 자리가 스위치 문턱이면 접점이 빠르게 붙었다 떨어진다(사용자가 들은 «딸깍딸깍»).
//   0.2초 «계속 풀림» 이 안 생겨 당김을 못 잡았다고 본다(11-29 00:24~00:31 — `[뚜껑]` 줄 0, 추정). 닫을 때·잠김 중 강제 개방은
//   LID_DEBOUNCE_MS(0.2초) 그대로 — 그 값은 닫을 때 잠금고리 떨림 때문에 넣은 것이다(11-28 14:39 덜 닫힘).
//   열림 대기가 끝나면 그 15초 동안 날값이 몇 번 바뀌었는지 · 풀림이 가장 길게 이어진 시간을 한 줄 남긴다(문턱 추정을 확인하려는 것).
const unsigned long LID_PULL_DEBOUNCE_MS = 30;
static unsigned long lidWinAt = 0;           // 지켜보는 열림 대기의 시작 시각(stateTimer) — 0 = 지켜보는 중 아님
static uint16_t lidWinFlips = 0;             // 그동안 날값이 바뀐 횟수
static unsigned long lidWinMaxOpenMs = 0;    // 날값 1(풀림)이 가장 길게 이어진 시간

int doorPoll() {
    int v = digitalRead(PIN_LID);
    unsigned long now = millis();
    bool window = currentState == STATE_OPENING_WINDOW;
    if (window && lidWinAt != stateTimer) {          // 새 열림 대기 — 떨림 세기를 처음부터
        lidWinAt = stateTimer;
        lidWinFlips = 0;
        lidWinMaxOpenMs = 0;
    } else if (!window && lidWinAt != 0) {           // 열림 대기가 끝남 — 한 줄
        Serial.printf("[뚜껑] 열림 대기 끝 (%s) — 접점 날값 바뀜 %u번 · 풀림이 가장 길게 이어진 시간 %lu ms (당김 판정 %lu ms · 다른 때 %lu ms)\n",
                      stateCode(currentState), (unsigned)lidWinFlips, lidWinMaxOpenMs, LID_PULL_DEBOUNCE_MS, LID_DEBOUNCE_MS);
        lidWinAt = 0;
    }
    if (v != lidRaw) {
        if (window) {
            if (lidWinFlips < 0xFFFF) lidWinFlips++;
            if (lidRaw == 1 && now - lidRawSince > lidWinMaxOpenMs) lidWinMaxOpenMs = now - lidRawSince;
        }
        lidRaw = v;
        lidRawSince = now;
        return -1;
    }
    if (window && lidRaw == 1 && now - lidRawSince > lidWinMaxOpenMs) lidWinMaxOpenMs = now - lidRawSince;
    unsigned long need = (window && v == 1) ? LID_PULL_DEBOUNCE_MS : LID_DEBOUNCE_MS;
    if (v == lidStable || now - lidRawSince < need) return -1;
    lidStable = v;
    Serial.printf("[뚜껑] %s (IO34=%d · 상태 %s)\n", v ? "열림" : "닫힘", v, stateCode(currentState));
    lidChangedAt = now;
    return v;
}

int doorStable() {
    return lidStable;
}

unsigned long doorChangedAt() {
    return lidChangedAt;
}
