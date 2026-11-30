// 스마트 금고 — 전 기능 시험 스케치 v2.8 (2026-11-26 — v2.8: 게이트 켜 두기 G 를 웹(/cmd?c=G)에서도 받음 — USB 없이 5V 레귤레이터로만 켠 판을 와이파이로 시험(사용자 지시) · v2.7: 직렬 G = 게이트(IO33)를 켜 둔 채 두고 G 를 다시 보내면 끔 — 솔레노이드를 뺀 채 드레인↔GND 도통을 오래 재기(사용자 지시), 30분 상한·통전 명령이 오면 먼저 끔 · v2.6: 직렬 k = 12V 가 있을 때만 솔레노이드 1초(사용자 지시) · 직렬 g = 12V 가 없을 때만 솔레노이드 게이트(IO33)를 최대 15초 켬(도통 시험용 — 12V 있으면 거부) · v2.5: 키패드가 없을 때 ESP32 보드 BOOT 단추(IO0) = 솔레노이드 1초(사람 손으로만) · v2.4: 직렬 m = 5초마다 음계(도~도 6옥타브) 켜고 끄기, 5분 뒤 저절로 끔 · 2026-11-21 v2.3: 직렬 l = 송신 세기를 가장 낮춰 와이파이 켜기(순간 전류 가르기) · v2.2: 바로 전 재부팅이 브라운아웃이면 와이파이를 자동으로 안 켬(직렬 w) · v2.1: I2C 선 높낮이 먼저 보고 붙잡혔으면 훑기 건너뜀 · 네트워크를 맨 먼저)
// 원래 펌웨어가 아니다. 판에 붙인 부품이 하나씩 다 도는지만 본다.
// 핀 = 조립 배선도 ④ v7(hardware/조립 배선도).
// v2: USB 없이 — 저장된 와이파이로 붙고, ArduinoOTA(smart-safe-<MAC 뒤 6자리>.local:3232 · 원래 펌웨어와 같은 비밀번호)로 무선 올리기,
//     웹 http://smart-safe-<MAC 뒤 6자리>.local/ 에서 기록을 보고 시험 단추를 누른다(/log?since=N 은 글자 그대로라 curl 로도 읽힌다).
// 기록은 사건 한 줄씩(아무 일 없는 주기 출력은 안 한다) — 직렬 115200 과 웹 둘 다로.
//
// 명령(직렬 글자 · 웹 단추): s 상태 · i I2C 훑기 · r RGB 돌리기 · b 부저 2.7kHz 1초 · c 부저 계속(10초 뒤 자동 끔, 다시 c = 끔)
//            h 부저 직류 2초(드레인–소스 전압 잴 때만) · m 음계 5초마다(다시 m = 끔) · f 지문 찾기 · e 지문 등록(시험 칸) · x 시험 칸 지우기
// 키패드:   A RGB · B 부저 · C 지문 찾기 · D 다음 5초 안에 # = 솔레노이드 1초 통전(사람 손으로만 — 직렬·웹 명령 없음)
// BOOT 단추(IO0, 보드 위): 누를 때마다 솔레노이드 1초 통전 — 키패드가 없을 때의 사람 손 길(직렬·웹 명령은 여전히 없음, 3초 쉼은 같음)
// 직렬 g(도통 시험용, 사용자 지시 2026-11-25): IO36 이 12V 없음(800mV 미만)일 때만 IO33 을 최대 15초 켠다 — Q1 은 켜지지만 코일에 전기가 못 가 솔레노이드는 안 움직인다.
//            12V 가 있으면 거부, 켜 둔 동안 12V 가 들어오거나 아무 글자가 오면 즉시 끈다. 웹·키패드에는 없다(웹 허용 목록에도 g 없음).
// 직렬 k(사용자 지시 2026-11-25 «지금 12v 연결 똑바로 했고 솔레노이드에도 연결 했으니까 지금 작동 시켜서 센싱까지 해봐»): 12V 가 있을 때만(IO36 1500mV 이상) 솔레노이드 1초 통전(대문자 K 는 2초) —
//            BOOT·키패드와 같은 solPulse()(3초 쉼·통전 전중후 IO36·OT 기록). 웹에는 없다. 위의 «직렬·웹 명령 없음» 은 k 만 직렬로 열린 것으로 읽는다.
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <Adafruit_Fingerprint.h>
#include <esp_system.h>
#include <stdarg.h>

static const uint8_t ROW_PINS[4] = {4, 13, 14, 18};  // 키패드 1~4 (검·빨·흰·노)
static const uint8_t COL_PINS[4] = {19, 23, 5, 15};  // 키패드 5~8 (주·초·파·보)
static const char KEYMAP[4][4] = {
    {'1', '2', '3', 'A'}, {'4', '5', '6', 'B'}, {'7', '8', '9', 'C'}, {'*', '0', '#', 'D'}};

static const uint8_t PIN_SDA = 21, PIN_SCL = 22, PIN_FP_RX = 16, PIN_FP_TX = 17;
static const uint8_t PIN_R = 26, PIN_G = 27, PIN_B = 32, PIN_BUZ = 25, PIN_SOL = 33;
static const uint8_t PIN_LID = 34, PIN_OT = 35, PIN_12V = 36;
static const uint8_t CH_R = 0, CH_G = 1, CH_B = 2, CH_BUZ = 6;  // 6 = 따로 쓰는 타이머(3) — RGB 주파수와 안 엮인다
static const float DIVIDER = (10.0f + 2.2f) / 2.2f;          // 12V 감지 분압 10k / 2.2k
static char HOST[24] = "smart-safe";                          // 원래 펌웨어와 같은 이름 smart-safe-<MAC 뒤 6자리 소문자> — 무선 올리기 자리가 그대로 (hostInit)
static void hostInit() {
  uint8_t m[6];
  esp_read_mac(m, ESP_MAC_WIFI_STA);
  snprintf(HOST, sizeof(HOST), "smart-safe-%02x%02x%02x", m[3], m[4], m[5]);
}

// ---------- 기록 (직렬 + 웹용 고리 버퍼) ----------
static const int RING = 150, LINE = 256;
static char ringBuf[RING][LINE];
static uint32_t ringSeq = 0;  // 지금까지 쓴 줄 수(줄 번호는 1부터)

static void logf(const char *fmt, ...) {
  char msg[220];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  char *slot = ringBuf[ringSeq % RING];
  snprintf(slot, LINE, "[%9.3f] %s", millis() / 1000.0, msg);
  ringSeq++;
  Serial.println(slot);
}

// ---------- 네트워크 (저장된 와이파이 · mDNS · OTA · 웹) ----------
static WebServer server(80);
static bool netStarted = false, otaOn = false, wifiWas = false, wifiEnabled = false;
static uint32_t wifiRetryAt = 0;
static volatile char pendingCmd = 0;
static void wifiStart(bool low = false);  // 아래 «웹» 다음에 있다 — 명령 'w'·'l' 이 먼저 부른다

static void serviceNet() {
  if (otaOn) ArduinoOTA.handle();
  if (netStarted) server.handleClient();
}
static void waitServ(uint32_t ms) {  // 기다리는 동안에도 웹·OTA 를 돌린다
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    serviceNet();
    delay(5);
  }
}

// ---------- LCD (PCF8574 뒷판 + HD44780, 라이브러리 없이) ----------
static uint8_t lcdAddr = 0;
static bool lcdOk = false;
static const uint8_t LCD_BL = 0x08, LCD_EN = 0x04, LCD_RS = 0x01;
static char lcdShown[2][17];
static char lcdMsg[17];
static uint32_t lcdMsgUntil = 0;

static void lcdPulse(uint8_t d) {
  Wire.beginTransmission(lcdAddr);
  Wire.write(d | LCD_EN);
  Wire.write(d & ~LCD_EN);
  Wire.endTransmission();
  delayMicroseconds(60);
}
static void lcdSend(uint8_t v, uint8_t rs) {
  lcdPulse((v & 0xF0) | LCD_BL | rs);
  lcdPulse(((v << 4) & 0xF0) | LCD_BL | rs);
}
static void lcdCmd(uint8_t c) {
  lcdSend(c, 0);
  if (c <= 0x02) delay(2);
}
static void lcdInit() {
  delay(50);
  lcdPulse(0x30 | LCD_BL);
  delay(5);
  lcdPulse(0x30 | LCD_BL);
  delayMicroseconds(200);
  lcdPulse(0x30 | LCD_BL);
  lcdPulse(0x20 | LCD_BL);
  lcdCmd(0x28);  // 4비트 · 2줄
  lcdCmd(0x0C);  // 화면 켬 · 커서 끔
  lcdCmd(0x01);  // 지움
  lcdCmd(0x06);  // 오른쪽으로
  memset(lcdShown, 0, sizeof lcdShown);
}
static void lcdLine(uint8_t row, const char *text) {
  if (!lcdOk) return;
  char pad[17];
  snprintf(pad, sizeof pad, "%-16s", text);
  if (strcmp(pad, lcdShown[row]) == 0) return;
  strcpy(lcdShown[row], pad);
  lcdCmd(0x80 | (row ? 0x40 : 0x00));
  for (int i = 0; i < 16; i++) lcdSend((uint8_t)pad[i], LCD_RS);
}
static void lcdNote(const char *text, uint32_t ms = 3000) {
  snprintf(lcdMsg, sizeof lcdMsg, "%s", text);
  lcdMsgUntil = millis() + ms;
  lcdLine(1, lcdMsg);
}

// 훑기 전에 두 선의 높낮이부터 — 풀업(변환기 VL 쪽)이 살아 있으면 둘 다 1. 다만 VL(3.3V 마디)이 끊긴 채로도 1 로 읽히고
// 주소마다 약 1초씩 멈췄다(v2·v2.1 실측 126초) — 그래서 훑기 안에서도 한 주소가 0.2초를 넘기면 그만둔다
static bool i2cLinesOk() {
  pinMode(PIN_SDA, INPUT);
  pinMode(PIN_SCL, INPUT);
  delay(2);
  int sda = digitalRead(PIN_SDA), scl = digitalRead(PIN_SCL);
  if (sda && scl) {
    logf("I2C 선 높낮이 — SDA(IO21)=1 · SCL(IO22)=1 (정상)");
    return true;
  }
  logf("I2C 선이 LOW 로 붙잡힘 — SDA(IO21)=%d · SCL(IO22)=%d (둘 다 1 이어야 함) → 훑기 건너뜀. 변환기 VL(u20 3.3V) 전원·선 합선 의심", sda,
       scl);
  return false;
}
static void i2cScan(bool pickLcd) {
  Wire.end();
  if (!i2cLinesOk()) return;
  Wire.begin(PIN_SDA, PIN_SCL, 100000);
  Wire.setTimeOut(30);
  char found[120] = "";
  int n = 0;
  for (uint8_t a = 1; a < 127; a++) {
    uint32_t t0 = millis();
    Wire.beginTransmission(a);
    uint8_t rc = Wire.endTransmission();
    if (millis() - t0 > 200) {  // 정상이면 주소 하나에 1ms 안팎 — 오래 걸리면 버스가 멈춘 것
      logf("I2C 버스 멈춤 — 0x%02X 한 번에 %lu ms 걸려 훑기를 그만둠 (변환기 VL 3.3V·VH 5V 전원 확인)", a,
           (unsigned long)(millis() - t0));
      return;
    }
    if (rc == 0) {
      char one[8];
      snprintf(one, sizeof one, "%s0x%02X", n ? " " : "", a);
      strncat(found, one, sizeof found - strlen(found) - 1);
      n++;
      if (pickLcd && !lcdAddr && ((a >= 0x20 && a <= 0x27) || (a >= 0x38 && a <= 0x3F))) lcdAddr = a;
    }
  }
  if (n) logf("I2C 훑기 — %d개: %s", n, found);
  else logf("I2C 훑기 — 아무것도 없음 (변환기 VL·VH 전원, L1·L2/H1·H2 선, LCD 전원 확인)");
}

// ---------- 12V 감지 (IO36) ----------
static int read12mv() {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(PIN_12V);
  return (int)(sum / 8);
}
static bool v12Present = false;
static uint32_t v12Last = 0;

// ---------- 입력 (IO34 뚜껑 스위치 · IO35 OT) — 외부 10k 풀업 ----------
struct Input {
  uint8_t pin;
  const char *name;
  int stable, raw;
  uint32_t since;
};
static Input inLid = {PIN_LID, "뚜껑 스위치(IO34)", 1, 1, 0};
static Input inOt = {PIN_OT, "OT 신호(IO35)", 1, 1, 0};
static Input inBoot = {0, "BOOT 단추(IO0)", 1, 1, 0};  // 보드 위 단추 — 누르면 LOW(보드에 풀업 있음)
static void pollInput(Input &in) {
  int v = digitalRead(in.pin);
  uint32_t now = millis();
  if (v != in.raw) {
    in.raw = v;
    in.since = now;
  } else if (v != in.stable && now - in.since >= 30) {
    in.stable = v;
    logf("%s = %d → 접점 %s", in.name, v, v ? "떨어짐(HIGH)" : "붙음(LOW)");
  }
}

// ---------- RGB ----------
static void rgbSet(uint8_t r, uint8_t g, uint8_t b) {
  ledcWrite(CH_R, r);
  ledcWrite(CH_G, g);
  ledcWrite(CH_B, b);
}
static void rgbCycle() {
  struct { const char *ko, *lcd; uint8_t r, g, b; } steps[] = {
      {"빨강", "RGB RED", 255, 0, 0},     {"초록", "RGB GREEN", 0, 255, 0},
      {"파랑", "RGB BLUE", 0, 0, 255},    {"흰색(셋 다)", "RGB WHITE", 255, 255, 255},
  };
  for (auto &s : steps) {
    logf("RGB %s", s.ko);
    lcdNote(s.lcd, 900);
    rgbSet(s.r, s.g, s.b);
    waitServ(900);
  }
  rgbSet(0, 0, 0);
  logf("RGB 끔 — 순서가 빨강·초록·파랑·흰색이었는지 봐 주세요");
}

// ---------- 부저 (IO25 → Q2) ----------
static bool buzOn = false;
static uint32_t buzOffAt = 0;
static void buzStop() {
  ledcWriteTone(CH_BUZ, 0);
  ledcWrite(CH_BUZ, 0);
  buzOn = false;
}
static void buzBeep() {
  logf("부저 2.7kHz 1초");
  lcdNote("BUZZER 2.7kHz");
  ledcWriteTone(CH_BUZ, 2700);
  waitServ(1000);
  buzStop();
}
static void buzToggle() {
  if (buzOn) {
    buzStop();
    logf("부저 계속 — 끔");
    return;
  }
  ledcWriteTone(CH_BUZ, 2700);
  buzOn = true;
  buzOffAt = millis() + 10000;
  logf("부저 계속 켬 (10초 뒤 저절로 끔)");
  lcdNote("BUZZER ON 10s", 10000);
}
static void buzDc() {
  logf("부저 직류 2초 — 드레인(r13)–소스(s13) 전압을 잴 때만 (0.1V 아래면 통과)");
  lcdNote("BUZZER DC 2s");
  ledcDetachPin(PIN_BUZ);
  pinMode(PIN_BUZ, OUTPUT);
  digitalWrite(PIN_BUZ, HIGH);
  waitServ(2000);
  digitalWrite(PIN_BUZ, LOW);
  ledcAttachPin(PIN_BUZ, CH_BUZ);
  buzStop();
  logf("부저 직류 끝");
}

// ---------- 음계 반복 (직렬 m) — 5초마다 도레미파솔라시도 한 번, 5분 뒤 저절로 끔 ----------
// 9055 는 공진점 2.7kHz 에서 가장 커서 6옥타브(1047~2093Hz)로 낸다 — 4옥타브(262Hz~)는 거의 안 들린다
static const uint16_t SCALE_HZ[] = {1047, 1175, 1319, 1397, 1568, 1760, 1976, 2093};
static const uint8_t SCALE_N = sizeof(SCALE_HZ) / sizeof(SCALE_HZ[0]);
static const uint16_t NOTE_MS = 150, GAP_MS = 30;
static const uint32_t MEL_PERIOD_MS = 5000, MEL_LIMIT_MS = 300000;
static bool melOn = false, melGap = false;
static uint32_t melStart = 0, melCycleAt = 0, melNoteAt = 0, melRounds = 0;
static int8_t melIdx = -1;  // -1 = 다음 차례까지 쉬는 중
static void melodyOff(const char *why) {
  if (!melOn) return;
  melOn = false;
  melIdx = -1;
  buzStop();
  logf("음계 반복 끔 — %s (%lu번 울림)", why, (unsigned long)melRounds);
}
static void melodyToggle() {
  if (melOn) {
    melodyOff("다시 m");
    return;
  }
  buzStop();
  melOn = true;
  melRounds = 0;
  melIdx = -1;
  melStart = melCycleAt = millis();
  logf("음계 반복 켬 — 5초마다 도레미파솔라시도(1047~2093Hz, 한 음 %ums) · 5분 뒤 저절로 끔 · 다시 m = 끔", NOTE_MS);
  lcdNote("SCALE every 5s");
}
static void melodyLoop(uint32_t now) {
  if (!melOn) return;
  if (now - melStart >= MEL_LIMIT_MS) {
    melodyOff("5분 지남");
    return;
  }
  if (melIdx < 0) {
    if ((int32_t)(now - melCycleAt) < 0) return;
    melIdx = 0;
    melRounds++;
    melCycleAt += MEL_PERIOD_MS;
    ledcWriteTone(CH_BUZ, SCALE_HZ[0]);
    melNoteAt = now;
    melGap = false;
    logf("음계 %lu번째", (unsigned long)melRounds);
    return;
  }
  uint32_t t = now - melNoteAt;
  if (t >= NOTE_MS + GAP_MS) {
    if (++melIdx >= SCALE_N) {
      melIdx = -1;
      buzStop();
      return;
    }
    ledcWriteTone(CH_BUZ, SCALE_HZ[melIdx]);
    melNoteAt = now;
    melGap = false;
  } else if (t >= NOTE_MS && !melGap) {
    ledcWriteTone(CH_BUZ, 0);  // 음 사이를 짧게 끊어 계단처럼 들리게
    melGap = true;
  }
}

// ---------- 솔레노이드 (IO33 → Q1) — 키패드 D 뒤 # 로만 ----------
static uint32_t solArmedUntil = 0, solLast = 0;

// ---------- 게이트 켜 두기 (직렬 G — 솔레노이드를 뺀 채 Q1 드레인↔GND 도통을 오래 재기, v2.7) ----------
// 막고 기다리지 않는다 — 켜 둔 동안에도 웹·OTA·키 입력이 돈다. 끄는 길: 직렬 G 다시 · 30분 상한 · 솔레노이드 통전·g 명령.
static bool gateHold = false;
static uint32_t gateHoldT0 = 0;
static const uint32_t GATE_HOLD_MAX_MS = 30UL * 60UL * 1000UL;  // 솔레노이드를 다시 꽂고 잊었을 때의 안전 상한(에이전트 판단)
static void gateHoldOff(const char *why) {
  if (!gateHold) return;
  digitalWrite(PIN_SOL, LOW);
  gateHold = false;
  logf("게이트 켜 두기 끝 (%s) — IO33 을 %lu초 켬", why, (unsigned long)((millis() - gateHoldT0) / 1000));
  lcdNote("GATE HOLD off", 1500);
}
static void gateHoldOn() {
  int mv = read12mv();
  digitalWrite(PIN_SOL, HIGH);
  gateHold = true;
  gateHoldT0 = millis();
  logf("게이트 켜 두기 시작 — IO33=HIGH · IO36 %d mV(입력 약 %.1fV)%s · 끄기 = 직렬 G 다시(30분 지나면 저절로 끔)", mv,
       mv * DIVIDER / 1000, mv >= 800 ? " · 12V 있음 — 솔레노이드가 빠져 있어야 한다(꽂으면 계속 통전)" : "");
  lcdNote("GATE HOLD on", 3000);
}

static void solPulse(uint32_t ms = 1000) {  // 키패드·BOOT 는 기본 1초, 직렬 K 만 2초(12V 있을 때)
  gateHoldOff("솔레노이드 통전 명령");
  if (solLast && millis() - solLast < 3000) {
    logf("솔레노이드 — 직전 통전 뒤 3초가 안 지나 건너뜀");
    return;
  }
  int ot0 = digitalRead(PIN_OT), mv0 = read12mv(), mvMin = mv0, last = ot0, changes = 0;
  logf("솔레노이드 통전 시작 (%lu ms) — 직전 IO36 %d mV(입력 약 %.1fV) · OT=%d", (unsigned long)ms, mv0, mv0 * DIVIDER / 1000, ot0);
  lcdNote(ms >= 5000 ? "SOLENOID 5s" : ms >= 2000 ? "SOLENOID 2s" : "SOLENOID 1s");
  digitalWrite(PIN_SOL, HIGH);
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {  // 이 시간은 웹·OTA 를 돌리지 않는다(통전 시간이 늘어나지 않게)
    int o = digitalRead(PIN_OT);
    if (o != last) {
      changes++;
      last = o;
      logf("  통전 중 OT → %d (%lu ms)", o, (unsigned long)(millis() - t0));
    }
    int mv = read12mv();
    if (mv < mvMin) mvMin = mv;
    delay(5);
  }
  digitalWrite(PIN_SOL, LOW);
  solLast = millis();
  logf("솔레노이드 통전 끝 — 통전 중 IO36 최저 %d mV(약 %.1fV) · OT 바뀜 %d번 · 지금 OT=%d", mvMin,
       mvMin * DIVIDER / 1000, changes, digitalRead(PIN_OT));
}

// ---------- 솔레노이드 게이트 도통 시험 (직렬 g 만 — 12V 가 없을 때만) ----------
// 솔레노이드 − 단자(Q1 드레인)↔GND 가 «켜진 동안만» 도통하는지 테스터로 재기 위한 것. 12V 가 없으면 코일에 전기가 못 가서 움직이지 않는다.
static void solGateTest() {
  gateHoldOff("g 명령");
  int mv = read12mv();
  if (mv >= 800 || v12Present) {
    logf("게이트 시험 거부 — 12V 가 있음(IO36 %d mV·입력 약 %.1fV). 어댑터를 뽑고 다시", mv, mv * DIVIDER / 1000);
    return;
  }
  logf("게이트 시험 시작 (최대 15초) — IO36 %d mV(12V 없음) · IO33=HIGH · 지금 솔레노이드 − 단자↔GND 도통을 재 보세요 · 12V 가 들어오거나 아무 글자를 보내면 즉시 끔", mv);
  lcdNote("GATE TEST 15s", 15000);
  while (Serial.available()) Serial.read();
  digitalWrite(PIN_SOL, HIGH);
  uint32_t t0 = millis();
  const char *why = "15초 끝";
  while (millis() - t0 < 15000) {
    if (read12mv() >= 800) {
      why = "12V 들어옴";
      break;
    }
    if (Serial.available()) {
      Serial.read();
      why = "글자 받음";
      break;
    }
    delay(20);
  }
  digitalWrite(PIN_SOL, LOW);
  logf("게이트 시험 끝 (%s) — IO33 을 %lu ms 켬", why, (unsigned long)(millis() - t0));
  lcdNote("GATE TEST end", 1500);
}

// ---------- 지문 (UART2 16·17, 57600) ----------
static HardwareSerial fpSerial(2);
static Adafruit_Fingerprint finger(&fpSerial);
static bool fpOk = false;
static uint16_t fpTestId = 0;

static void fpInit() {
  fpSerial.begin(57600, SERIAL_8N1, PIN_FP_RX, PIN_FP_TX);
  delay(300);
  fpOk = finger.verifyPassword();
  if (!fpOk) {
    logf("지문 센서 못 찾음 — 노랑(센서 TX)→IO16 · 하양(센서 RX)→IO17 · 주황 3.3V · 회색 GND 확인 (57600bps 가정)");
    return;
  }
  finger.getParameters();
  finger.getTemplateCount();
  fpTestId = finger.capacity ? finger.capacity - 1 : 0;
  logf("지문 센서 찾음 — 용량 %u · 등록 %u개 · 보안 단계 %u · 시험 칸 %u번", finger.capacity, finger.templateCount,
       finger.security_level, fpTestId);
}
static bool fpWait(uint8_t want, uint32_t ms) {  // want = OK(손가락 올림) / NOFINGER(뗌)
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    uint8_t p = finger.getImage();
    if (p == want) return true;
    if (want == FINGERPRINT_OK && p != FINGERPRINT_NOFINGER) logf("  지문 읽기 응답 코드 %u (다시 시도)", p);
    waitServ(80);
  }
  return false;
}
static void fpSearch() {
  if (!fpOk) fpInit();
  if (!fpOk) return;
  logf("지문 찾기 — 10초 안에 손가락을 올려 주세요");
  lcdNote("FP: put finger", 10000);
  if (!fpWait(FINGERPRINT_OK, 10000)) {
    logf("지문 찾기 — 10초 동안 손가락을 못 봄");
    lcdNote("FP: timeout");
    return;
  }
  uint8_t p = finger.image2Tz(1);
  if (p != FINGERPRINT_OK) {
    logf("지문 특징 뽑기 실패 (코드 %u) — 손가락을 조금 더 눌러 다시", p);
    lcdNote("FP: bad image");
    return;
  }
  p = finger.fingerSearch();
  if (p == FINGERPRINT_OK) {
    logf("지문 일치 — %u번 · 신뢰도 %u", finger.fingerID, finger.confidence);
    lcdNote("FP: MATCH");
  } else if (p == FINGERPRINT_NOTFOUND) {
    logf("지문 불일치 — 등록된 지문과 안 맞음 (등록 %u개) · 읽기·특징 뽑기까지는 됨", finger.templateCount);
    lcdNote("FP: no match");
  } else {
    logf("지문 찾기 실패 (코드 %u)", p);
  }
}
static void fpEnroll() {
  if (!fpOk) fpInit();
  if (!fpOk) return;
  if (finger.loadModel(fpTestId) == FINGERPRINT_OK) {
    logf("지문 등록 — 시험 칸 %u번에 이미 무언가 있어 멈춤 (x 로 지운 뒤 다시)", fpTestId);
    return;
  }
  logf("지문 등록 시험 — 시험 칸 %u번 · 15초 안에 손가락을 올려 주세요", fpTestId);
  lcdNote("ENROLL: finger", 15000);
  if (!fpWait(FINGERPRINT_OK, 15000) || finger.image2Tz(1) != FINGERPRINT_OK) {
    logf("지문 등록 — 첫 번째 읽기 실패");
    return;
  }
  logf("지문 등록 — 첫 번째 읽음 · 손가락을 떼 주세요");
  lcdNote("ENROLL: lift", 10000);
  if (!fpWait(FINGERPRINT_NOFINGER, 10000)) {
    logf("지문 등록 — 손가락을 안 뗌");
    return;
  }
  logf("지문 등록 — 같은 손가락을 한 번 더 올려 주세요");
  lcdNote("ENROLL: again", 15000);
  if (!fpWait(FINGERPRINT_OK, 15000) || finger.image2Tz(2) != FINGERPRINT_OK) {
    logf("지문 등록 — 두 번째 읽기 실패");
    return;
  }
  uint8_t p = finger.createModel();
  if (p != FINGERPRINT_OK) {
    logf("지문 등록 — 두 번이 서로 안 맞음 (코드 %u)", p);
    return;
  }
  p = finger.storeModel(fpTestId);
  finger.getTemplateCount();
  if (p == FINGERPRINT_OK) {
    logf("지문 등록 완료 — 시험 칸 %u번 · 이제 등록 %u개 (끝나면 x 로 지움)", fpTestId, finger.templateCount);
    lcdNote("ENROLL: done");
  } else {
    logf("지문 저장 실패 (코드 %u)", p);
  }
}
static void fpDeleteTest() {
  if (!fpOk) fpInit();
  if (!fpOk) return;
  uint8_t p = finger.deleteModel(fpTestId);
  finger.getTemplateCount();
  logf("지문 시험 칸 %u번 지움 — 결과 코드 %u · 이제 등록 %u개", fpTestId, p, finger.templateCount);
}

// ---------- 키패드 (행 = 입력 풀업 · 열 = 한 줄씩 LOW) ----------
static int8_t keyRaw = -1, keyStable = -1;
static uint32_t keySince = 0;
static char keyLast = '-';
static int8_t scanKeys(uint8_t *count) {
  int8_t first = -1;
  uint8_t n = 0;
  for (int c = 0; c < 4; c++) {
    pinMode(COL_PINS[c], OUTPUT);
    digitalWrite(COL_PINS[c], LOW);
    delayMicroseconds(10);
    for (int r = 0; r < 4; r++) {
      if (digitalRead(ROW_PINS[r]) == LOW) {
        if (first < 0) first = r * 4 + c;
        n++;
      }
    }
    pinMode(COL_PINS[c], INPUT);
  }
  *count = n;
  return first;
}
static void onKey(int8_t idx, uint8_t count) {
  int r = idx / 4, c = idx % 4;
  char k = KEYMAP[r][c];
  keyLast = k;
  logf("키 '%c' — 행%d(IO%u) × 열%d(IO%u)%s", k, r + 1, ROW_PINS[r], c + 1, COL_PINS[c],
       count > 1 ? " · ⚠ 여러 키가 같이 눌림" : "");
  if (k == 'A') rgbCycle();
  else if (k == 'B') buzBeep();
  else if (k == 'C') fpSearch();
  else if (k == 'D') {
    solArmedUntil = millis() + 5000;
    logf("솔레노이드 대기 — 5초 안에 # 를 누르면 1초 통전");
    lcdNote("SOL? press # 5s", 5000);
  } else if (k == '#') {
    if (solArmedUntil && millis() < solArmedUntil) {
      solArmedUntil = 0;
      solPulse();
    }
  }
}
static void pollKeys() {
  uint8_t count = 0;
  int8_t k = scanKeys(&count);
  uint32_t now = millis();
  if (k != keyRaw) {
    keyRaw = k;
    keySince = now;
  } else if (k != keyStable && now - keySince >= 30) {
    keyStable = k;
    if (k >= 0) onKey(k, count);
  }
}

// ---------- 상태 · 명령 ----------
static const char *resetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "전원 켬";
    case ESP_RST_SW: return "소프트웨어(OTA 뒤 포함)";
    case ESP_RST_PANIC: return "패닉";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "워치독";
    case ESP_RST_BROWNOUT: return "전압 떨어짐(브라운아웃)";
    case ESP_RST_EXT: return "외부 리셋(EN)";
    default: return "기타";
  }
}
static void printStatus() {
  int mv = read12mv();
  logf("상태 — 마지막 키 '%c' · IO34=%d · IO35=%d · IO36 %d mV(입력 약 %.1fV) · LCD %s0x%02X · 지문 %s(등록 %u) · 와이파이 %s %d dBm · 가동 %lus",
       keyLast, digitalRead(PIN_LID), digitalRead(PIN_OT), mv, mv * DIVIDER / 1000, lcdOk ? "" : "없음 ", lcdAddr,
       fpOk ? "있음" : "없음", fpOk ? finger.templateCount : 0,
       WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "끊김", (int)WiFi.RSSI(),
       (unsigned long)(millis() / 1000));
}
static void printHelp() {
  logf("명령(직렬 글자·웹 단추): s 상태 · i I2C · r RGB · b 부저 1초 · c 부저 계속 · h 부저 직류 2초 · m 음계 5초마다 · f 지문 찾기 · e 지문 등록 · x 시험 칸 지움 · w 와이파이 켜기 · l 송신 세기 낮춰 켜기(직렬만) · g 솔레노이드 게이트 15초(직렬만·12V 없을 때만 — 도통 시험) · G 게이트 켜 두기/끄기(직렬·웹 — 솔레노이드 뺀 채 도통 시험, 30분 상한) · k 솔레노이드 1초 · K 2초 · L 5초(직렬만·12V 있을 때만)");
  logf("키패드: A RGB · B 부저 · C 지문 찾기 · D 다음 # = 솔레노이드 1초 · BOOT 단추 = 솔레노이드 1초 (둘 다 사람 손으로만)");
}
static void runCmd(char ch, const char *from) {
  if (!strchr("sirbchmfexwlgGkKL?", ch)) return;
  logf("명령 '%c' (%s)", ch, from);
  if (strchr("bch", ch)) melodyOff("다른 부저 명령");
  switch (ch) {
    case 'm': melodyToggle(); break;
    case 's': printStatus(); break;
    case 'i': i2cScan(false); break;
    case 'r': rgbCycle(); break;
    case 'b': buzBeep(); break;
    case 'c': buzToggle(); break;
    case 'h': buzDc(); break;
    case 'f': fpSearch(); break;
    case 'e': fpEnroll(); break;
    case 'x': fpDeleteTest(); break;
    case 'w':
    case 'l':
      if (wifiEnabled) logf("와이파이는 이미 켜져 있음");
      else {
        logf("와이파이 손으로 켬 — 또 브라운아웃이면 다시 꺼진 채로 재부팅");
        wifiStart(ch == 'l');
      }
      break;
    case 'g':
      if (strcmp(from, "직렬") == 0) solGateTest();
      else logf("게이트 시험은 직렬로만 됩니다");
      break;
    case 'G':
      if (gateHold) gateHoldOff(strcmp(from, "직렬") == 0 ? "직렬 G 다시" : "웹 G 다시");
      else gateHoldOn();
      break;
    case 'k':
    case 'K':
    case 'L': {  // k = 1초, K = 2초, L = 5초 — 모두 직렬 전용·12V 있을 때만(판매처 표기 통전 한도 10초 안)
      if (strcmp(from, "직렬") != 0) {
        logf("솔레노이드 작동은 직렬(k·K·L)·키패드·BOOT 로만 됩니다");
        break;
      }
      int mv = read12mv();
      if (mv < 1500) {
        logf("솔레노이드 작동 거부 — 12V 없음(IO36 %d mV). 12V 를 꽂은 뒤 다시", mv);
        break;
      }
      logf("솔레노이드 작동 — 사용자 지시(직렬 %c) · 12V 있음 IO36 %d mV(입력 약 %.1fV)", ch, mv, mv * DIVIDER / 1000);
      solPulse(ch == 'L' ? 5000 : ch == 'K' ? 2000 : 1000);
      break;
    }
    case '?': printHelp(); break;
    default: break;
  }
}

// ---------- 웹 ----------
static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html lang=ko><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>금고 시험</title>
<style>body{font-family:sans-serif;margin:10px;background:#f6f5f0;color:#333}
button{margin:3px;padding:9px 11px;font-size:15px;border:1px solid #c9c4b8;border-radius:8px;background:#e8eef6}
#log{white-space:pre-wrap;font:13px/1.45 monospace;background:#fff;border:1px solid #d8d4ca;border-radius:8px;height:62vh;overflow:auto;padding:8px}
small{color:#777}</style>
<h3>스마트 금고 전 기능 시험 v2.3</h3><div id=b></div>
<p><small>솔레노이드는 키패드 D → # 로만 켜집니다. 기록은 1초마다 새로 받습니다.</small> <span id=st></span></p>
<div id=log></div>
<script>
const C=[['s','상태'],['i','I2C'],['r','RGB'],['b','부저 1초'],['c','부저 계속'],['h','부저 직류 2초'],['f','지문 찾기'],['e','지문 등록'],['x','시험 칸 지움']];
const B=document.getElementById('b'),L=document.getElementById('log'),S=document.getElementById('st');
C.forEach(([k,t])=>{const e=document.createElement('button');e.textContent=t;e.onclick=()=>fetch('/cmd?c='+k);B.appendChild(e)});
let n=0;
async function p(){try{const r=await fetch('/log?since='+n);const ls=(await r.text()).split('\n');const h=ls.shift();
if(h.startsWith('next='))n=+h.slice(5);const end=L.scrollTop+L.clientHeight>=L.scrollHeight-8;
for(const x of ls)if(x)L.textContent+=x+'\n';if(end)L.scrollTop=L.scrollHeight;S.textContent=''}
catch(e){S.textContent='(연결 끊김 — 다시 시도 중)'}setTimeout(p,1000)}p();
</script></html>)HTML";

static void handleLog() {
  uint32_t since = (uint32_t)server.arg("since").toInt();
  uint32_t first = ringSeq > RING ? ringSeq - RING + 1 : 1;
  String out;
  out.reserve(4096);
  out += "next=";
  out += ringSeq;
  out += '\n';
  if (since + 1 < first && since > 0) out += "(앞 기록 일부는 밀려나 없어짐)\n";
  for (uint32_t s = max(since + 1, first); s <= ringSeq; s++) {
    out += ringBuf[(s - 1) % RING];
    out += '\n';
  }
  server.send(200, "text/plain; charset=utf-8", out);
}
static void handleCmd() {
  String c = server.arg("c");
  if (c.length() != 1 || !strchr("sirbchfexG?", c[0])) {
    server.send(400, "text/plain; charset=utf-8", "모르는 명령 (솔레노이드는 키패드로만)");
    return;
  }
  pendingCmd = c[0];  // 실행은 loop 에서 — 응답을 오래 붙잡지 않게
  server.send(200, "text/plain; charset=utf-8", "ok");
}

static void startNet() {
  netStarted = true;
  if (MDNS.begin(HOST)) MDNS.addService("http", "tcp", 80);
#ifdef SECRET_OTA_PASSWORD
  ArduinoOTA.setPort(3232);
  ArduinoOTA.setHostname(HOST);
  ArduinoOTA.setPassword(SECRET_OTA_PASSWORD);  // 값은 빌드 때 저장소 src/.env 에서 (ota_secret.py)
  ArduinoOTA.onStart([]() {
    digitalWrite(PIN_SOL, LOW);
    buzStop();
    rgbSet(0, 0, 0);
    logf("OTA 무선 올리기 시작");
    lcdNote("OTA update...", 60000);
  });
  ArduinoOTA.onEnd([]() { logf("OTA 끝 — 재부팅"); });
  ArduinoOTA.onProgress([](unsigned int p, unsigned int t) {
    static int lastQ = -1;
    int pct = t ? (int)((uint64_t)p * 100 / t) : 0;
    if (pct / 25 != lastQ) {
      lastQ = pct / 25;
      logf("OTA %d%%", pct);
    }
  });
  ArduinoOTA.onError([](ota_error_t e) { logf("OTA 오류 %u", (unsigned)e); });
  ArduinoOTA.begin();
  otaOn = true;
#else
  logf("OTA 꺼짐 — 빌드 때 OTA_PASSWORD 를 못 읽음 (USB 로만 올릴 수 있음)");
#endif
  server.on("/", []() { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/log", handleLog);
  server.on("/cmd", handleCmd);
  server.begin();
  logf("네트워크 시작 — IP %s · 웹 http://%s.local/ · 무선 올리기 %s", WiFi.localIP().toString().c_str(), HOST,
       otaOn ? "켬(3232)" : "꺼짐");
}
static void wifiStart(bool low) {
  wifiEnabled = true;
  hostInit();
  WiFi.setHostname(HOST);  // WiFi.mode 보다 먼저 — 뒤에 부르면 DHCP 에 안 실린다
  WiFi.mode(WIFI_STA);
  if (low) {
    WiFi.setTxPower(WIFI_POWER_2dBm);  // 송신 세기 가장 낮게 — 이걸로는 붙고 보통 세기로만 떨어지면 전원이 순간 전류를 못 대는 것
    logf("와이파이 송신 세기 2dBm(가장 낮게)로 켬");
  }
  WiFi.begin();
  wifiRetryAt = millis() + 30000;
}
static void netLoop() {
  if (!wifiEnabled) return;
  bool up = WiFi.status() == WL_CONNECTED;
  if (up != wifiWas) {
    wifiWas = up;
    if (up) logf("와이파이 연결 — %s (%d dBm)", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
    else logf("와이파이 끊김 — 30초마다 저장된 설정으로 다시 시도");
  }
  if (up && !netStarted) startNet();
  if (!up && millis() >= wifiRetryAt) {
    wifiRetryAt = millis() + 30000;
    WiFi.begin();
  }
}

void setup() {
  // 출력 둘은 맨 먼저 LOW — 게이트 10k 풀다운이 이미 잡고 있지만 한 번 더
  pinMode(PIN_SOL, OUTPUT);
  digitalWrite(PIN_SOL, LOW);
  pinMode(PIN_BUZ, OUTPUT);
  digitalWrite(PIN_BUZ, LOW);

  Serial.begin(115200);
  delay(300);
  Serial.println();
  logf("=== 스마트 금고 전 기능 시험 스케치 v2.8 — 리셋 원인: %s ===", resetName(esp_reset_reason()));

  // 와이파이는 먼저 걸어 두고(저장된 설정 — 소스에 이름·비밀번호 없음) 나머지를 준비하는 동안 붙게 한다.
  // 단, 바로 전 재부팅이 브라운아웃이면 켜지 않는다 — 와이파이를 켜는 순간의 전류로 재부팅을 되풀이하던 것(2026-11-21 실측)을 끊고
  // 직렬·LCD 로 상태를 보게 하려는 것. 직렬 'w' 로 손으로 켤 수 있다.
  if (esp_reset_reason() == ESP_RST_BROWNOUT) {
    wifiEnabled = false;
    logf("바로 전 재부팅이 브라운아웃 — 와이파이를 자동으로 켜지 않음 (3.3V 전원 확인 뒤 직렬 'w' 로 켬)");
  } else {
    wifiStart();
  }

  for (int r = 0; r < 4; r++) pinMode(ROW_PINS[r], INPUT_PULLUP);
  for (int c = 0; c < 4; c++) pinMode(COL_PINS[c], INPUT);
  pinMode(PIN_LID, INPUT);
  pinMode(PIN_OT, INPUT);
  pinMode(inBoot.pin, INPUT_PULLUP);
  inBoot.stable = inBoot.raw = digitalRead(inBoot.pin);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_12V, ADC_11db);

  ledcSetup(CH_R, 5000, 8);
  ledcSetup(CH_G, 5000, 8);
  ledcSetup(CH_B, 5000, 8);
  ledcAttachPin(PIN_R, CH_R);
  ledcAttachPin(PIN_G, CH_G);
  ledcAttachPin(PIN_B, CH_B);
  rgbSet(0, 0, 0);
  ledcSetup(CH_BUZ, 2700, 10);
  ledcAttachPin(PIN_BUZ, CH_BUZ);
  buzStop();

  // 네트워크를 먼저 — 뒤에서 무엇이 멈춰도 기록은 웹에서 바로 보이게 (와이파이는 10초까지만 기다린다)
  uint32_t t0 = millis();
  while (wifiEnabled && WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(100);
  netLoop();
  if (wifiEnabled && !netStarted) logf("와이파이가 아직 안 붙음 — 시험은 로컬(LCD·직렬)로 계속, 30초마다 다시 시도");

  i2cScan(true);
  if (lcdAddr) {
    lcdOk = true;
    lcdInit();
    logf("LCD 0x%02X 로 켬 — 글자가 안 보이면 LCD 뒤 파란 가변저항(명암)", lcdAddr);
    lcdLine(0, wifiEnabled ? "SAFE HW TEST 2.5" : "2.5 NO WIFI(BO)");
    lcdNote("booting...", 1500);
  } else {
    logf("LCD 주소(0x20~0x27·0x38~0x3F)를 못 찾음");
  }

  fpInit();

  inLid.stable = inLid.raw = digitalRead(PIN_LID);
  inOt.stable = inOt.raw = digitalRead(PIN_OT);
  logf("처음 입력 — 뚜껑 스위치 IO34=%d · OT IO35=%d (1 = 접점 떨어짐 · 0 = 붙음)", inLid.stable, inOt.stable);
  int mv = read12mv();
  v12Present = mv > 1500;
  logf("처음 12V 감지 — IO36 %d mV → 입력 약 %.1fV (%s)", mv, mv * DIVIDER / 1000, v12Present ? "12V 있음" : "12V 없음");

  printHelp();
  logf("준비 완료");
}

void loop() {
  netLoop();
  serviceNet();
  pollKeys();
  pollInput(inLid);
  pollInput(inOt);
  int bootPrev = inBoot.stable;
  pollInput(inBoot);
  if (bootPrev == 1 && inBoot.stable == 0) {
    logf("BOOT 단추 눌림 → 솔레노이드 1초 (키패드 없을 때의 사람 손 길)");
    solPulse();
  }

  uint32_t now = millis();
  if (gateHold && now - gateHoldT0 >= GATE_HOLD_MAX_MS) gateHoldOff("30분 상한");
  if (now - v12Last >= 200) {
    v12Last = now;
    int mv = read12mv();
    if (!v12Present && mv > 1500) {
      v12Present = true;
      logf("12V 들어옴 — IO36 %d mV (입력 약 %.1fV)", mv, mv * DIVIDER / 1000);
    } else if (v12Present && mv < 800) {
      v12Present = false;
      logf("12V 끊김 — IO36 %d mV", mv);
    }
  }

  if (buzOn && now >= buzOffAt) {
    buzStop();
    logf("부저 계속 — 10초 지나 저절로 끔");
  }
  melodyLoop(now);
  if (solArmedUntil && now >= solArmedUntil) {
    solArmedUntil = 0;
    logf("솔레노이드 대기 풀림 (5초 안에 # 없음)");
  }

  while (Serial.available()) runCmd((char)Serial.read(), "직렬");
  if (pendingCmd) {
    char c = pendingCmd;
    pendingCmd = 0;
    runCmd(c, "웹");
  }

  static uint32_t lcdLast = 0;
  if (lcdOk && now - lcdLast >= 250) {
    lcdLast = now;
    char l0[40], l1[40];  // 16칸으로 자르는 일은 lcdLine 이 한다
    snprintf(l0, sizeof l0, "Key:%c S34:%d 35:%d", keyLast, inLid.stable, inOt.stable);
    lcdLine(0, l0);
    if (now >= lcdMsgUntil) {
      int mv = read12mv();
      snprintf(l1, sizeof l1, "In:%4.1fV up%4lus", mv * DIVIDER / 1000, (unsigned long)(now / 1000));
      lcdLine(1, l1);
    }
  }
  delay(2);
}
