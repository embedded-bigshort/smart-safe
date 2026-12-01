// 전체 디버그 모드 — 설명·메시지 종류·싣지 않는 것 = include/debug_telemetry.h
//   (2026-11-30 사용자 «전체 디버그 모드로 모든 값 서버로 전송되고 시계열 db 로 적절한거 이용해서 저장 되게끔 해서 만들어두고 …
//    전체 esp32 의 모든값 을 전수 조사하고 문제가 있는지 없는지 판단해» — 주기·묶음·속도 상한은 에이전트 판단)
//
// 고속 샘플 (fast): esp_timer 로 1 ms 마다 GPIO 입력 레지스터를 한 번 읽어 IO34(뚜껑)·IO35(걸쇠) 비트를 1초씩 모은다.
//   loop() 는 한 바퀴가 10 ms 넘게 걸려 뚜껑 날값의 잡음 모양(1초 63번 흔들림 · 9V 때 0 에 붙음 — 2026-11-30)을 못 본다.
//   레지스터 읽기 하나라 무겁지 않다. 묶음은 그 1초에 한 번이라도 바뀌었을 때만 보낸다 — 안 바뀐 초는 snap 의 날값이 대신한다.
// 아날로그 (snap 의 lid_mv·ot_mv): DBG_ADC_MS 마다 IO34·IO35 를 ADC 로 한 번씩 읽고 곧바로 디지털 입력으로 되돌린다.
//   «레버가 문턱에서 반쯤 닿아 핀이 중간 전압에 있다» 는 가설을 전압으로 직접 보려는 것이다 (디지털 문턱 0.25·0.75×3.3V).
//   ⚠ 아두이노 코어의 analogRead 는 핀을 ANALOG 로 바꿔 디지털 읽기를 끊는다 (esp32-hal-adc.c __adcAttachPin → pinMode(ANALOG)).
//     그래서 읽자마자 pinMode(INPUT) 으로 되돌리고, 그동안은 고속 샘플이 앞 값을 쓴다(dbgAdcBusy). 금고 태스크 안에서 읽고 되돌리므로
//     doorPoll·otPoll 은 그 사이에 돌지 않는다. 되돌린 뒤 디지털 값이 전압과 뚜렷이 어긋나면(2.6 V 위인데 0 · 0.5 V 아래인데 1)
//     세 번 이어지면 아날로그 읽기를 끈다 — 뚜껑 감시(강제 개방)를 디버그 때문에 망가뜨리지 않으려는 것 (adc_off · 기록 한 줄).
#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include "mqtt_client.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "soc/gpio_reg.h"
#include "driver/rtc_io.h"
#include "mbedtls/base64.h"
#include "pins.h"
#include "config.h"
#include "timing.h"   // c_win_ms · c_sol_ms = 지금 쓰는 값
#include "fsm.h"
#include "keypad.h"
#include "fingerprint.h"
#include "lcd.h"
#include "notify.h"
#include "web_admin.h"
#include "debug_telemetry.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤

#ifndef BUILD_GIT_REV
#define BUILD_GIT_REV "unknown"   // scripts/build_info.py 가 빌드 때 넣는다
#endif

// ---------- main.cpp 가 정의하는 값 (읽기만 한다) ----------
extern char DEVICE_DSN[32];
extern esp_mqtt_client_handle_t mqttClient;
extern volatile bool mqttConnected;
extern volatile uint32_t mqttConnCount, mqttDiscCount, mqttErrCount;
extern volatile int mqttLastTlsErr;
extern bool networkStarted;
extern volatile bool otaActive, netStopped;
extern TaskHandle_t netTaskHandle;
extern int lidStable, lidRaw;
extern unsigned long lidRawSince, lidClosedSince;
extern uint32_t lidFlipTotal;
extern int otStable, otRaw;
extern unsigned long otRawSince;
extern uint32_t otFlipTotal;
extern unsigned long solenoidOnAt;
extern bool otSeenRetracted, pullSeenOpen;
extern bool v12Present, battOnline;
extern unsigned long battOnlineSinceMs;
extern int v12LastMv;
extern int pendingCount, pendingDropped;
extern uint32_t emergencyWakes;
uint32_t battUsedS();
const char* stateCode(SafeState s);

// ---------- 주기 · 상한 (에이전트 판단) ----------
const unsigned long DBG_SNAP_MS     = 2000;   // snap 주기
const unsigned long DBG_SNAP_GAP_MS = 300;    // 바뀌어서 보내는 snap 사이 최소 간격 (상태가 잇따라 바뀌어도 초당 3장 남짓)
const unsigned long DBG_INFO_MS     = 10000;  // info 주기
const unsigned long DBG_MOD_MS      = 30000;  // mod 주기 (NVS 를 여기서만 읽는다)
const unsigned long DBG_ADC_MS      = 100;    // 아날로그 한 번 읽는 간격 (snap 한 장에 약 20개)
const uint16_t DBG_FAST_N = 1000;             // 고속 샘플 한 묶음 = 1 ms × 1000 = 1초
const uint32_t DBG_FAST_US = 1000;
const size_t DBG_MSG_MAX = 1000;              // 한 메시지 상한 (esp-mqtt 보내기 버퍼 1024 안쪽)
const UBaseType_t DBG_Q_LEN = 4;              // 금고 태스크 → 통신 태스크 칸 수 (차면 버리고 센다 — 통신이 느려도 금고는 안 기다린다)
const char* TOPIC_DEBUG = "safe/01/debug";

struct DbgMsg { uint16_t len; char s[DBG_MSG_MAX]; };
static QueueHandle_t dbgQ = NULL;
static DbgMsg dbgOut;      // 금고 태스크가 만드는 칸 (금고 태스크만)
static DbgMsg dbgSend;     // 통신 태스크가 꺼내 보내는 칸 (통신 태스크만)
static bool dbgOn = false;
static uint32_t dbgSeq = 0, dbgQueueDrop = 0, dbgOversize = 0, dbgPubFail = 0, dbgSent = 0;
static uint32_t dbgBoots = 0, dbgBrownouts = 0;
static unsigned long dbgOnAt = 0, lastSnapAt = 0, lastInfoAt = 0, lastModAt = 0, lastAdcAt = 0;
static bool snapWanted = false, infoWanted = false, modWanted = false;
static uint32_t lastSig = 0;

// 루프 간격 (구간마다 다시 센다) + 부팅·켬 뒤 쌓이는 것 (snap 이 칸 넘침으로 버려져도 남게)
static uint32_t loopPrevUs = 0, loopMaxUs = 0, loopCount = 0;
static uint32_t loopMaxEverUs = 0, loopSlowCount = 0;
const uint32_t DBG_LOOP_SLOW_US = 500000;
// loop 구간별 시간 (main.cpp loop() 의 dbgSeg(번호) — 느린 바퀴가 어디서 시간을 썼는지 가르려고). 이름은 기록 줄에만 쓴다
static const char* const SEG_NAME[DBG_SEGS] = {"?", "명령큐", "웹", "시리얼", "지문", "키패드", "12V", "뚜껑·걸쇠", "LCD", "부저·RGB",
                                               "디버그", "상태기계", "쉼(delay)"};
static uint32_t segPrevUs = 0, segCur[DBG_SEGS], segMaxInfo[DBG_SEGS];     // 금고 태스크가 이보다 오래 한 바퀴를 못 돌면 «느린 바퀴» 로 세고 기록 한 줄 (키패드·뚜껑 감시가 그만큼 멈춤)
// 구간의 핀 바뀜 (쌓이는 수의 차)
static uint32_t lidFlipsAtSnap = 0, otFlipsAtSnap = 0;
// 아날로그 구간 통계
struct AdcWin { uint32_t sum; uint16_t n, mn, mx; };
static AdcWin adcLid = {0, 0, 0xFFFF, 0}, adcOt = {0, 0, 0xFFFF, 0};
static bool adcOff = false;
static uint8_t adcMismatchRun = 0;
static uint32_t adcMismatchTotal = 0;
static volatile bool dbgAdcBusy = false;
static volatile int dbgOutboxBytes = -1;   // MQTT 보낼 칸에 쌓인 바이트 — 통신 태스크(dbgPump)가 잰다

// ---------- 고속 샘플 (esp_timer 태스크 · 코어 0) ----------
struct FastBuf {
    uint8_t lid[DBG_FAST_N / 8];
    uint8_t ot[DBG_FAST_N / 8];
    uint16_t n, lidFlips, otFlips, adcSkips;
    int64_t t0us;
    uint8_t lid0, ot0;
};
static FastBuf fastBuf[2];
static volatile uint8_t fastFill = 0;
static volatile int8_t fastReady = -1;
static volatile uint32_t fastOverrun = 0;
static uint8_t fastLastLid = 0, fastLastOt = 0;
static esp_timer_handle_t fastTimer = NULL;
static uint32_t fastSent = 0, fastQuiet = 0;

static void fastTick(void*) {
    FastBuf& b = fastBuf[fastFill];
    uint8_t lid, ot;
    if (dbgAdcBusy) {   // 금고 태스크가 아날로그로 읽는 중 — 디지털 값이 0 으로 읽히므로 앞 값을 쓴다
        lid = fastLastLid;
        ot = fastLastOt;
        if (b.adcSkips < 0xFFFF) b.adcSkips++;
    } else {
        uint32_t in1 = REG_READ(GPIO_IN1_REG);   // GPIO32~39 입력
        lid = (in1 >> (PIN_LID - 32)) & 1;
        ot = (in1 >> (PIN_OT - 32)) & 1;
    }
    uint16_t i = b.n;
    if (i == 0) {
        b.t0us = esp_timer_get_time();
        b.lid0 = lid;
        b.ot0 = ot;
        memset(b.lid, 0, sizeof b.lid);
        memset(b.ot, 0, sizeof b.ot);
    }
    if (lid != fastLastLid) b.lidFlips++;
    if (ot != fastLastOt) b.otFlips++;
    if (lid) b.lid[i >> 3] |= (uint8_t)(1 << (i & 7));
    if (ot) b.ot[i >> 3] |= (uint8_t)(1 << (i & 7));
    fastLastLid = lid;
    fastLastOt = ot;
    b.n = i + 1;
    if (b.n >= DBG_FAST_N) {
        if (fastReady >= 0) fastOverrun++;   // 금고 태스크가 1초 넘게 못 꺼냄 — 덮어쓴다
        fastReady = (int8_t)fastFill;
        uint8_t next = fastFill ^ 1;
        fastBuf[next].n = 0;
        fastBuf[next].lidFlips = fastBuf[next].otFlips = fastBuf[next].adcSkips = 0;
        fastFill = next;
    }
}

static void fastStart() {
    if (fastTimer == NULL) {
        esp_timer_create_args_t a = {};
        a.callback = fastTick;
        a.name = "dbg_fast";
        if (esp_timer_create(&a, &fastTimer) != ESP_OK) {
            fastTimer = NULL;
            Serial.println("[디버그] 고속 샘플 타이머를 못 만들었습니다 — snap·info 만 보냅니다");
            return;
        }
    }
    fastBuf[0].n = fastBuf[1].n = 0;
    fastBuf[0].lidFlips = fastBuf[0].otFlips = fastBuf[0].adcSkips = 0;
    fastFill = 0;
    fastReady = -1;
    fastLastLid = lidRaw > 0;
    fastLastOt = otRaw > 0;
    esp_timer_start_periodic(fastTimer, DBG_FAST_US);
}

static void fastStop() {
    if (fastTimer) esp_timer_stop(fastTimer);
}

// ---------- 시각 ----------
static int64_t epochMs() {
    time_t t = time(nullptr);
    if (t < 1700000000) return 0;   // 시간이 안 맞춰졌으면 0 — 수집기가 받은 시각을 쓴다
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static const char* resetName(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:   return "POWERON";
        case ESP_RST_EXT:       return "EXT";
        case ESP_RST_SW:        return "SW";
        case ESP_RST_PANIC:     return "PANIC";
        case ESP_RST_INT_WDT:   return "INT_WDT";
        case ESP_RST_TASK_WDT:  return "TASK_WDT";
        case ESP_RST_WDT:       return "WDT";
        case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
        case ESP_RST_BROWNOUT:  return "BROWNOUT";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "UNKNOWN";
    }
}

// ---------- 칸에 넣기 (금고 태스크) ----------
static void dbgHead(JsonDocument& d, const char* type, unsigned long now) {
    d["t"] = type;
    d["dsn"] = DEVICE_DSN;
    d["seq"] = ++dbgSeq;
    d["up"] = now;                 // 켜진 지 ms
    int64_t ms = epochMs();
    if (ms) d["ts"] = ms;          // 금고 시각 (epoch ms)
}

static void dbgQueue(JsonDocument& d) {
    size_t need = measureJson(d);
    if (need >= DBG_MSG_MAX) {   // 잘린 JSON 을 보내지 않는다 — 버리고 세고 한 번만 적는다
        if (dbgOversize++ == 0) Serial.printf("[디버그] 묶음 하나가 %u 바이트라 상한 %u 을 넘어 버렸습니다 (종류 %s) — 이후는 수만 셉니다\n",
                                              (unsigned)need, (unsigned)DBG_MSG_MAX, (const char*)(d["t"] | "?"));
        return;
    }
    dbgOut.len = (uint16_t)serializeJson(d, dbgOut.s, sizeof dbgOut.s);
    if (dbgQ == NULL || xQueueSend(dbgQ, &dbgOut, 0) != pdTRUE) dbgQueueDrop++;
}

static uint16_t adcAvg(const AdcWin& w) { return w.n ? (uint16_t)(w.sum / w.n) : 0; }

static void adcReset() {
    adcLid = {0, 0, 0xFFFF, 0};
    adcOt = {0, 0, 0xFFFF, 0};
}

static void adcAdd(AdcWin& w, uint32_t mv) {
    w.sum += mv;
    w.n++;
    if (mv < w.mn) w.mn = (uint16_t)mv;
    if (mv > w.mx) w.mx = (uint16_t)mv;
}

// IO34·IO35 를 ADC 로 한 번 — 읽자마자 디지털 입력으로 되돌린다 (파일 머리 주석)
static void adcSample() {
    dbgAdcBusy = true;
    uint32_t a = analogReadMilliVolts(PIN_LID);
    uint32_t b = analogReadMilliVolts(PIN_OT);
    // 되돌림 — RTC(아날로그) 쪽으로 넘어간 패드를 디지털로 돌리고(pinMode 의 gpio_config 도 하지만 한 번 더 분명히) 입력으로
    rtc_gpio_deinit((gpio_num_t)PIN_LID);
    rtc_gpio_deinit((gpio_num_t)PIN_OT);
    pinMode(PIN_LID, INPUT);
    pinMode(PIN_OT, INPUT);
    dbgAdcBusy = false;
    adcAdd(adcLid, a);
    adcAdd(adcOt, b);
    // 되돌림 확인 — 전압이 뚜렷이 한쪽인데 디지털이 반대면 어긋남 (가운데 전압은 판정하지 않는다)
    int d = digitalRead(PIN_LID);
    bool bad = (a > 2600 && d == 0) || (a < 500 && d == 1);
    if (bad) {
        adcMismatchTotal++;
        if (++adcMismatchRun >= 3) {
            adcOff = true;
            Serial.printf("[디버그] ⚠ 아날로그로 읽은 뒤 IO34 디지털 값이 전압과 세 번 이어서 어긋남 (%lu mV · 디지털 %d) — 뚜껑 감시를 지키려고 아날로그 읽기를 끕니다\n",
                          (unsigned long)a, d);
        }
    } else {
        adcMismatchRun = 0;
    }
}

// 값이 바뀌었는지 보는 지문 — 이것이 바뀌면 snap 을 곧바로 보낸다 (뚜껑 날값처럼 빨리 흔들리는 값은 넣지 않는다 — fast 가 맡는다)
static uint32_t snapSig() {
    NotifyDbg nd;
    notifyDebug(&nd);
    LcdDbg ld;
    lcdDebug(&ld);
    uint32_t s = (uint32_t)currentState;
    s = s * 31 + (uint32_t)(lidStable + 1);
    s = s * 31 + (uint32_t)(otStable + 1);
    s = s * 31 + (solenoidOnAt != 0);
    s = s * 31 + v12Present * 2 + battOnline;
    s = s * 31 + (mqttConnected ? 1 : 0) + (WiFi.status() == WL_CONNECTED ? 2 : 0);
    s = s * 31 + nd.buzzing + (nd.netLoss ? 2 : 0);
    s = s * 31 + nd.rgb[0] * 7 + nd.rgb[1] * 3 + nd.rgb[2];
    s = s * 31 + ld.backlight;
    return s;
}

static void sendSnap(unsigned long now) {
    JsonDocument d;
    dbgHead(d, "snap", now);
    d["st"] = stateCode(currentState);
    d["st_n"] = (int)currentState;
    d["st_ms"] = now - stateTimer;
    // 뚜껑 IO34
    d["lid_raw"] = lidRaw;
    d["lid_st"] = lidStable;
    d["lid_raw_ms"] = now - lidRawSince;
    d["lid_cl_ms"] = lidClosedSince ? (long)(now - lidClosedSince) : -1L;
    d["lid_fl"] = lidFlipTotal - lidFlipsAtSnap;
    d["lid_fl_tot"] = lidFlipTotal;
    // 걸쇠 OT IO35
    d["ot_raw"] = otRaw;
    d["ot_st"] = otStable;
    d["ot_raw_ms"] = now - otRawSince;
    d["ot_fl"] = otFlipTotal - otFlipsAtSnap;
    lidFlipsAtSnap = lidFlipTotal;
    otFlipsAtSnap = otFlipTotal;
    // 아날로그 (구간 평균·최소·최대 · 개수)
    if (!adcOff && adcLid.n) {
        d["lid_mv"] = adcAvg(adcLid);
        d["lid_mv_min"] = adcLid.mn;
        d["lid_mv_max"] = adcLid.mx;
        d["ot_mv"] = adcAvg(adcOt);
        d["ot_mv_min"] = adcOt.mn;
        d["ot_mv_max"] = adcOt.mx;
        d["adc_n"] = adcLid.n;
    }
    d["adc_off"] = adcOff;
    d["adc_bad"] = adcMismatchTotal;
    adcReset();
    // 12V IO36 · 배터리
    d["v12_mv"] = v12LastMv;
    d["v12"] = v12Present;
    d["batt"] = battOnline;
    d["batt_on_s"] = battOnline ? (now - battOnlineSinceMs) / 1000 : 0;
    // 출력 — 솔레노이드는 핀 출력 레지스터를 직접 본다 (변수가 아니라 실제로 내보내는 값)
    d["sol"] = (int)((REG_READ(GPIO_OUT1_REG) >> (PIN_SOLENOID - 32)) & 1);
    d["sol_ms"] = solenoidOnAt ? now - solenoidOnAt : 0;
    d["ot_ret"] = otSeenRetracted;
    d["pull_open"] = pullSeenOpen;
    NotifyDbg nd;
    notifyDebug(&nd);
    d["buz"] = nd.buzzing;
    d["buz_duty"] = nd.buzzDuty;
    d["buz_hz"] = nd.buzzHz;
    d["rgb_r"] = nd.rgb[0];
    d["rgb_g"] = nd.rgb[1];
    d["rgb_b"] = nd.rgb[2];
    d["net_loss"] = nd.netLoss;
    d["net_mute"] = nd.netLossMuted;
    d["net_down_s"] = netDownSince ? (now - netDownSince) / 1000 : 0;
    LcdDbg ld;
    lcdDebug(&ld);
    d["lcd_bl"] = ld.backlight;
    d["lcd_note"] = ld.noteOn;
    // 루프 · 힙 · 연결
    d["loop_max_ms"] = (loopMaxUs + 500) / 1000;
    d["loop_n"] = loopCount;
    d["loop_max_all_ms"] = (loopMaxEverUs + 500) / 1000;   // 켠 뒤 가장 긴 한 바퀴
    d["loop_slow"] = loopSlowCount;                       // 켠 뒤 DBG_LOOP_SLOW_US 넘은 바퀴 수
    loopMaxUs = 0;
    loopCount = 0;
    d["heap"] = ESP.getFreeHeap();
    d["heap_min"] = ESP.getMinFreeHeap();
    d["heap_blk"] = ESP.getMaxAllocHeap();
    d["mq"] = (bool)mqttConnected;
    d["wifi"] = WiFi.status() == WL_CONNECTED;
    d["rssi"] = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
    d["q_drop"] = dbgQueueDrop;
    d["fast_ovr"] = (uint32_t)fastOverrun;
    dbgQueue(d);
    lastSnapAt = now;
}

static void sendInfo(unsigned long now) {
    JsonDocument d;
    dbgHead(d, "info", now);
    d["fw"] = BUILD_GIT_REV;
    d["built"] = __DATE__ " " __TIME__;
    esp_reset_reason_t r = esp_reset_reason();
    d["reset"] = resetName(r);
    d["reset_n"] = (int)r;
    d["boots"] = dbgBoots;          // 디버그 모드가 켜진 채 부팅한 횟수 (NVS "dbg")
    d["brownouts"] = dbgBrownouts;  // 그중 브라운아웃 (비상 잠으로 곧바로 간 부팅은 못 센다)
    d["em_wakes"] = emergencyWakes;
    d["dbg_on_s"] = (now - dbgOnAt) / 1000;
    bool w = WiFi.status() == WL_CONNECTED;
    d["wifi_st"] = (int)WiFi.status();
    if (w) {
        d["ssid"] = WiFi.SSID();
        d["bssid"] = WiFi.BSSIDstr();
        d["ch"] = WiFi.channel();
        d["ip"] = WiFi.localIP().toString();
        d["rssi"] = WiFi.RSSI();
    }
    d["web_ap"] = webSetupActive();
    d["linked"] = webLinked();
    d["time_ok"] = time(nullptr) >= 1700000000;
    d["net_started"] = networkStarted;
    d["ota"] = (bool)otaActive;
    d["net_stop"] = (bool)netStopped;
    d["mq"] = (bool)mqttConnected;
    d["mq_conn"] = (uint32_t)mqttConnCount;
    d["mq_disc"] = (uint32_t)mqttDiscCount;
    d["mq_err"] = (uint32_t)mqttErrCount;
    d["mq_tls"] = (int)mqttLastTlsErr;
    d["mq_outbox"] = (int)dbgOutboxBytes;   // 통신 태스크가 재어 둔 값 (dbgPump 주석 — 금고 태스크에서 MQTT 잠금을 잡지 않으려고)
    d["pend"] = pendingCount;
    d["pend_drop"] = pendingDropped;
    d["log_drop"] = logDroppedTotal();
    d["dbg_sent"] = dbgSent;
    d["dbg_pubfail"] = dbgPubFail;
    d["dbg_over"] = dbgOversize;
    d["fast_sent"] = fastSent;
    d["fast_quiet"] = fastQuiet;
    // 태스크 스택 — 지금까지 가장 적게 남았던 바이트 (ESP32 FreeRTOS 는 바이트 단위)
    d["stk_loop"] = uxTaskGetStackHighWaterMark(NULL);
    if (netTaskHandle) d["stk_net"] = uxTaskGetStackHighWaterMark(netTaskHandle);
    TaskHandle_t mq = xTaskGetHandle("mqtt_task");
    if (mq) d["stk_mqtt"] = uxTaskGetStackHighWaterMark(mq);
    TaskHandle_t tm = xTaskGetHandle("esp_timer");
    if (tm) d["stk_timer"] = uxTaskGetStackHighWaterMark(tm);
    d["cpu_mhz"] = ESP.getCpuFreqMHz();
    // loop 구간별 가장 길었던 한 바퀴 몫 (지난 info 뒤 · ms) — sg1 명령큐 … sg12 쉼 (SEG_NAME 순서)
    for (int i = 1; i < DBG_SEGS; i++) {
        char k[6];
        snprintf(k, sizeof k, "sg%d", i);
        d[k] = (segMaxInfo[i] + 500) / 1000;
        segMaxInfo[i] = 0;
    }
    dbgQueue(d);
    lastInfoAt = now;
}

static void sendMod(unsigned long now) {
    JsonDocument d;
    dbgHead(d, "mod", now);
    KeypadDbg k;
    keypadDebug(&k);
    d["kp_fails"] = k.fails;
    d["kp_locked"] = k.locked;
    d["kp_lock_s"] = k.lockLeftS;
    d["kp_sealed"] = k.sealed;
    d["kp_mode"] = k.mode;
    d["kp_typing"] = k.typing;
    d["kp_press"] = k.presses;
    d["kp_short"] = k.shortPresses;
    d["kp_multi"] = k.multiHits;
    d["kp_stuck"] = k.stuckScans;
    d["kp_star"] = k.starPresses;
    d["kp_temp"] = k.tempOn;
    d["kp_temp_min"] = k.tempMin;
    d["kp_temp_s"] = k.tempLeftS;
    d["kp_factory"] = k.factory;
    d["kp_acc"] = k.accounts;
    LcdDbg l;
    lcdDebug(&l);
    d["lcd_ok"] = l.ok;
    d["lcd_addr"] = l.addr;
    // 설정 상수 (판을 바꿀 때 값이 실제로 바뀌었는지 보려고)
    d["c_sol_ms"] = tSolMs;      // 웹에서 바꾼 값이면 그 값 (include/timing.h)
    d["c_win_ms"] = tWindowMs;
    d["c_close_ms"] = CLOSE_HOLD_MS;
    d["c_no_lid"] = TEMP_LOCK_NO_LID;
    d["c_force_pull"] = TEMP_REMOTE_FORCE_PULL;
    d["c_link_preset"] = DISCORD_LINK_PRESET;
    dbgQueue(d);

    // 둘째 장 — 지문 · 비밀이 아닌 NVS 값 (한 장이 1000바이트를 넘지 않게 나눈다)
    d.clear();
    dbgHead(d, "fpnv", now);
    FpDbg f;
    fpDebug(&f);
    d["fp_ok"] = f.avail;
    d["fp_lost"] = f.lost;
    d["fp_sealed"] = f.sealed;
    d["fp_lockout"] = f.lockedOut;
    d["fp_fails"] = f.fails;
    d["fp_lock_s"] = f.lockLeftS;
    d["fp_noreply"] = f.noReply;
    d["fp_enroll"] = f.enrollStage;
    d["fp_next"] = f.nextId;
    d["fp_retry"] = f.retryFrames;
    d["fp_minfr"] = f.minFrames;
    d["fp_touch"] = f.touches;
    d["fp_match"] = f.matched;
    d["fp_match_re"] = f.matchedRetry;
    d["fp_mismatch"] = f.mismatched;
    d["fp_feat"] = f.featFail;
    d["fp_serr"] = f.searchErr;
    d["fp_short"] = f.shortNoMatch;
    d["fp_conf_min"] = f.confMin;
    d["fp_conf_max"] = f.confMax;
    d["fp_conf_avg"] = f.confAvg;
    // 비밀이 아닌 NVS 값 — 화이트리스트만 (키패드 acc0~acc4 = 해시, weblink 의 코드 등은 읽지 않는다)
    Preferences p;
    if (p.begin("safe", true)) { d["nv_alarm"] = p.getBool("alarm", false); p.end(); }
    d["nv_batt_s"] = battUsedS();
    if (p.begin("fp", true)) {
        d["nv_fp_next"] = p.getUShort("next_id", 0);
        d["nv_fp_fails"] = p.getUChar("fails", 0);
        d["nv_fp_lockms"] = p.getUInt("lockms", 0);
        d["nv_fp_sealed"] = p.getBool("sealed", false);
        p.end();
    }
    if (p.begin("pin", true)) {
        d["nv_pin_fails"] = p.getUShort("fails", 0);
        d["nv_pin_lockms"] = p.getUInt("lockms", 0);
        d["nv_pin_sealed"] = p.getBool("sealed", false);
        p.end();
    }
    if (p.begin("weblink", true)) { d["nv_link"] = p.getBool("on", false); p.end(); }
    if (p.begin("dbg", true)) { d["nv_dbg"] = p.getBool("on", false); p.end(); }
    dbgQueue(d);
    lastModAt = now;
}

// 고속 샘플 묶음 하나 — 그 1초에 바뀐 적이 있을 때만
static void sendFast(unsigned long now) {
    int8_t r = fastReady;
    if (r < 0) return;
    static FastBuf b;   // 꺼내 둔 사본 (고속 샘플은 그사이 다른 칸을 채운다)
    memcpy(&b, &fastBuf[r], sizeof b);
    fastReady = -1;
    if (b.lidFlips == 0 && b.otFlips == 0) {
        fastQuiet++;
        return;
    }
    // 묶음 첫 샘플의 epoch ms — 지금 epoch 에서 esp_timer 차를 뺀다
    int64_t nowEp = epochMs();
    int64_t t0 = nowEp ? nowEp - (esp_timer_get_time() - b.t0us) / 1000 : 0;
    char lid64[180], ot64[180];
    size_t o1 = 0, o2 = 0;
    mbedtls_base64_encode((unsigned char*)lid64, sizeof lid64, &o1, b.lid, sizeof b.lid);
    mbedtls_base64_encode((unsigned char*)ot64, sizeof ot64, &o2, b.ot, sizeof b.ot);
    lid64[o1] = 0;
    ot64[o2] = 0;
    JsonDocument d;
    dbgHead(d, "fast", now);
    if (t0) d["t0"] = t0;
    d["up0"] = (uint32_t)(b.t0us / 1000);
    d["hz"] = 1000000UL / DBG_FAST_US;
    d["n"] = b.n;
    d["lid0"] = b.lid0;
    d["ot0"] = b.ot0;
    d["lid_fl"] = b.lidFlips;
    d["ot_fl"] = b.otFlips;
    d["skip"] = b.adcSkips;
    d["lid"] = lid64;   // 비트 i = i 번째 ms 의 날값 (바이트 안 낮은 비트부터 · base64)
    d["ot"] = ot64;
    dbgQueue(d);
    fastSent++;
}

// ---------- 밖에서 부르는 것 ----------
bool dbgEnabled() { return dbgOn; }

static void dbgStartNow(unsigned long now) {
    if (dbgQ == NULL) dbgQ = xQueueCreate(DBG_Q_LEN, sizeof(DbgMsg));
    dbgOn = true;
    dbgOnAt = now;
    loopPrevUs = 0;
    loopMaxUs = loopCount = 0;
    loopMaxEverUs = loopSlowCount = 0;
    lidFlipsAtSnap = lidFlipTotal;
    otFlipsAtSnap = otFlipTotal;
    adcReset();
    adcOff = false;
    adcMismatchRun = 0;
    snapWanted = infoWanted = modWanted = true;
    fastStart();
}

void dbgInit() {
    Preferences p;
    bool on = false;
    if (p.begin("dbg", false)) {
        on = p.getBool("on", false);
        if (on) {
            // 켜진 채 부팅한 횟수·그중 브라운아웃 — 켜져 있을 때만 센다 (꺼진 금고의 플래시는 안 쓴다)
            dbgBoots = p.getUInt("boots", 0) + 1;
            dbgBrownouts = p.getUInt("bo", 0) + (esp_reset_reason() == ESP_RST_BROWNOUT ? 1 : 0);
            p.putUInt("boots", dbgBoots);
            p.putUInt("bo", dbgBrownouts);
        }
        p.end();
    }
    if (on) {
        dbgStartNow(millis());
        Serial.printf("[디버그] 켜진 채 부팅 (%lu번째 · 리셋 이유 %s) — 값 묶음을 %s 로 보냅니다\n",
                      (unsigned long)dbgBoots, resetName(esp_reset_reason()), TOPIC_DEBUG);
    }
}

void dbgSet(bool on, const char* via) {
    if (on == dbgOn) {
        Serial.printf("[디버그] 이미 %s 상태입니다 (요청 %s) — 그대로 둡니다\n", on ? "켠" : "끈", via);
        if (on) snapWanted = infoWanted = modWanted = true;   // 켜기를 다시 누르면 세 장을 곧바로 다시 보낸다
        return;
    }
    Preferences p;
    if (p.begin("dbg", false)) {
        p.putBool("on", on);
        if (on) {   // 켤 때 부팅 횟수를 0 부터
            p.putUInt("boots", 0);
            p.putUInt("bo", 0);
        }
        p.end();
    }
    if (on) {
        dbgBoots = dbgBrownouts = 0;
        dbgStartNow(millis());
        Serial.printf("[디버그] 켬 (요청 %s) — snap %lu초 · info %lu초 · mod %lu초마다, 뚜껑·걸쇠 1 kHz 샘플은 바뀐 초만 → %s (재부팅해도 켜진 채)\n",
                      via, DBG_SNAP_MS / 1000, DBG_INFO_MS / 1000, DBG_MOD_MS / 1000, TOPIC_DEBUG);
    } else {
        fastStop();
        dbgOn = false;
        if (dbgQ) xQueueReset(dbgQ);
        Serial.printf("[디버그] 끔 (요청 %s · 켜져 있던 %lu초 · 보낸 묶음 %lu · 버림 %lu)\n", via,
                      (millis() - dbgOnAt) / 1000, (unsigned long)dbgSent, (unsigned long)dbgQueueDrop);
    }
}

void dbgSeg(uint8_t id) {
    if (!dbgOn || id >= DBG_SEGS) return;
    uint32_t us = micros();
    segCur[id] += us - segPrevUs;
    segPrevUs = us;
}

void dbgLoopMark() {
    if (!dbgOn) return;
    uint32_t us = micros();
    if (segPrevUs) segCur[DBG_SEGS - 1] += us - segPrevUs;   // 앞 바퀴 끝 표시부터 지금까지 = delay(10) 과 그사이 다른 태스크
    for (int i = 0; i < DBG_SEGS; i++) if (segCur[i] > segMaxInfo[i]) segMaxInfo[i] = segCur[i];
    if (loopPrevUs) {
        uint32_t d = us - loopPrevUs;
        if (d > loopMaxUs) loopMaxUs = d;
        if (d > loopMaxEverUs) loopMaxEverUs = d;
        if (d >= DBG_LOOP_SLOW_US) {
            loopSlowCount++;
            // 어느 구간이 시간을 썼나 — 큰 셋
            int top[3] = {-1, -1, -1};
            for (int i = 1; i < DBG_SEGS; i++) {
                for (int j = 0; j < 3; j++) {
                    if (top[j] < 0 || segCur[i] > segCur[top[j]]) {
                        for (int k = 2; k > j; k--) top[k] = top[k - 1];
                        top[j] = i;
                        break;
                    }
                }
            }
            char seg[96];
            snprintf(seg, sizeof seg, "%s %lu · %s %lu · %s %lu ms", SEG_NAME[top[0]], (unsigned long)(segCur[top[0]] / 1000),
                     SEG_NAME[top[1]], (unsigned long)(segCur[top[1]] / 1000), SEG_NAME[top[2]], (unsigned long)(segCur[top[2]] / 1000));
            Serial.printf("[디버그] 금고 태스크 한 바퀴가 %lu ms — 그동안 키패드·뚜껑 감시가 멈춰 있었음 (%lu번째 · MQTT %s · Wi-Fi %d · 구간 %s)\n",
                          (unsigned long)(d / 1000), (unsigned long)loopSlowCount, mqttConnected ? "붙음" : "끊김", (int)WiFi.status(), seg);
        }
    }
    loopPrevUs = us;
    loopCount++;
    memset(segCur, 0, sizeof segCur);
    segPrevUs = us;
}

void dbgStateChanged() {
    if (dbgOn) snapWanted = true;
}

void dbgSafeStep() {
    if (!dbgOn) return;
    unsigned long now = millis();
    if (!adcOff && now - lastAdcAt >= DBG_ADC_MS) {
        lastAdcAt = now;
        adcSample();
    }
    uint32_t sig = snapSig();
    if (sig != lastSig) {
        lastSig = sig;
        snapWanted = true;
    }
    if ((snapWanted && now - lastSnapAt >= DBG_SNAP_GAP_MS) || now - lastSnapAt >= DBG_SNAP_MS) {
        snapWanted = false;
        sendSnap(now);
        return;   // 한 바퀴에 한 장만 — loop 를 오래 붙잡지 않게
    }
    if (infoWanted || now - lastInfoAt >= DBG_INFO_MS) {
        infoWanted = false;
        sendInfo(now);
        return;
    }
    if (modWanted || now - lastModAt >= DBG_MOD_MS) {
        modWanted = false;
        sendMod(now);
        return;
    }
    sendFast(now);
}

// 통신 태스크 — 칸에서 꺼내 QoS 0 으로 (못 가면 그만 — 다음 묶음이 곧 온다). 한 번에 둘까지
//   MQTT 보낼 칸 크기도 여기서 2초마다 잰다 — esp_mqtt_client_get_outbox_size 는 클라이언트 잠금을 잡는데, MQTT 태스크가 TLS 재접속
//   중이면 그 잠금을 몇 초 쥐고 있어 금고 태스크에서 부르면 키패드·뚜껑 감시가 그만큼 멈춘다 (통신 태스크는 기다려도 된다).
void dbgPump() {
    if (!dbgOn || dbgQ == NULL || mqttClient == NULL) return;
    static unsigned long outboxAt = 0;
    if (millis() - outboxAt >= DBG_SNAP_MS) {
        outboxAt = millis();
        dbgOutboxBytes = esp_mqtt_client_get_outbox_size(mqttClient);
    }
    if (!mqttConnected) return;
    for (int i = 0; i < 2; i++) {
        if (xQueueReceive(dbgQ, &dbgSend, 0) != pdTRUE) return;
        if (esp_mqtt_client_publish(mqttClient, TOPIC_DEBUG, dbgSend.s, dbgSend.len, 0, 0) < 0) dbgPubFail++;
        else dbgSent++;
    }
}
