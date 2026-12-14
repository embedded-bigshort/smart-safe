// LCD 1602 — 설명은 include/lcd.h (main.cpp «5-1. LCD 상태 표시» 에서 2026-11-29 옮김 · 동작은 그대로)
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include "pins.h"
#include "config.h"
#include "fsm.h"
#include "lcd.h"
#include "web_admin.h"
#include "timing.h"       // tWindowMs · tSolMs — 남은 초
#include "solenoid.h"     // otStable — 통전 중 «PUSH LID IN / PULL NOW» 를 가른다
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// main.cpp 에 있는 값 (읽기만)
extern volatile bool mqttConnected;     // 서버에 붙어 있나
// ==========================================
// 5-1. LCD 상태 표시 (I2C 1602 · PCF8574 뒷판 · 라이브러리 없이)
// ==========================================
// 시험 스케치 v2.8 과 같은 방식이다 — PCF8574 P0 = RS · P2 = EN · P3 = 백라이트 · P4~P7 = 데이터 4비트. 실물 주소는 0x27 (2026-11-24 확인).
// HD44780 글자 ROM 이라 한글을 못 띄운다 — 영문·숫자만 쓴다.
// 1줄 = 금고 상태(관리자 메뉴 중엔 메뉴 제목) · 2줄 = 잠깐 띄우는 안내(lcdNote), 없으면 키패드·통신 상태. 바뀐 줄만 다시 쓴다.
// LCD 가 없거나 I2C 선이 붙잡혀 있으면 표시만 끄고 금고는 그대로 돈다.
const uint8_t LCD_ADDR_FIRST = 0x27;              // 실물 주소 — 먼저 본다. 없으면 PCF8574(0x20~0x27)·PCF8574A(0x38~0x3F) 자리를 훑는다
const unsigned long LCD_REFRESH_MS = 250;         // 남은 초·통신 상태를 다시 보는 간격 (바뀐 줄만 쓴다)
const uint8_t LCD_RS = 0x01, LCD_EN = 0x04, LCD_BL = 0x08;
uint8_t lcdAddr = 0;
bool lcdOk = false;
uint8_t lcdBlBit = LCD_BL;                        // 백라이트 비트 (0 = 끔)
char lcdShown[2][17];
// 비상전원 표시 (2026-11-28, 사용자 «위에 (비상전원!) 이라는 뜻으로 해서 들어가는게 좋을것같은데?» · 안 «그렇게 해» — 안은 에이전트):
//   12V 가 없으면(배터리·USB 로 돎) 1줄 16번째 칸에 배터리 그림을 띄운다. 상태 문구는 가장 길어도 15칸(«PUSH LID IN  4s»)이라
//   그 칸이 늘 빈다. 관례 — 경보 패널은 평소 표시에 «AC LOSS» 를 덧붙이고, UPS 는 상태 옆에 «On Battery» 표시등을 켠다.
//   그림은 HD44780 사용자 정의 글자(CGRAM) 1번 칸 — 0번은 C 문자열 끝 글자(0x00)와 겹쳐 안 쓴다.
const uint8_t LCD_CH_BATT = 1;
static const uint8_t LCD_BATT_GLYPH[8] = {0b01110, 0b11111, 0b10001, 0b10001, 0b10001, 0b11111, 0b11111, 0b11111};
char lcdNoteText[17] = "";
unsigned long lcdNoteUntil = 0;
unsigned long lcdLastRefresh = 0;

static void lcdPulse(uint8_t d) {
    Wire.beginTransmission(lcdAddr);
    Wire.write(d | LCD_EN);
    Wire.write(d & ~LCD_EN);
    Wire.endTransmission();
    delayMicroseconds(60);
}

static void lcdSend(uint8_t v, uint8_t rs) {
    lcdPulse((v & 0xF0) | lcdBlBit | rs);
    lcdPulse(((v << 4) & 0xF0) | lcdBlBit | rs);
}

static void lcdCmd(uint8_t c) {
    lcdSend(c, 0);
    if (c <= 0x02) delay(2);
}

// 한 줄을 16칸으로 채워 쓴다 — 지난번과 같으면 버스에 아무것도 안 보낸다
void lcdLine(uint8_t row, const char* text) {
    if (!lcdOk) return;
    char pad[17];
    snprintf(pad, sizeof(pad), "%-16s", text);
    if (strcmp(pad, lcdShown[row]) == 0) return;
    strcpy(lcdShown[row], pad);
    lcdCmd(0x80 | (row ? 0x40 : 0x00));
    for (int i = 0; i < 16; i++) lcdSend((uint8_t)pad[i], LCD_RS);
}

extern bool v12Present;   // 6-2 «비상 동작» — 12V 가 들어와 있나 (LCD 1줄 배터리 그림이 본다)

// 1줄 = 금고 상태 — onBattery 면 16번째 칸에 배터리 그림 (상태 글자는 15칸까지)
static void lcdTopLine(const char* text, bool onBattery) {
    if (!onBattery) {
        lcdLine(0, text);
        return;
    }
    char buf[17];
    snprintf(buf, sizeof(buf), "%-15.15s%c", text, (char)LCD_CH_BATT);
    lcdLine(0, buf);
}

void lcdRefresh();
bool keypadLcdText(char* out, size_t len);   // 6-1 키패드 — 메뉴·등록 중·치는 중·제한·봉인일 때 2줄을 쓴다
bool keypadLcdTitle(char* out, size_t len);  // 6-1 키패드 — 관리자 메뉴·새 비번 단계일 때 1줄을 쓴다

// 2줄에 잠깐 띄우는 안내 (지문 일치·등록 단계 등) — ms 가 지나면 통신 상태로 돌아간다
void lcdNote(const char* text, unsigned long ms) {
    snprintf(lcdNoteText, sizeof(lcdNoteText), "%s", text);
    lcdNoteUntil = millis() + ms;
    lcdRefresh();
}

static const char* lcdStateText(char* buf, size_t len) {
    switch (currentState) {
        case STATE_LOCKED:          return alarmLock ? (alarmLockByDiscord ? "DISCORD LOCK" : "ALARM LOCK") : "LOCKED";   // 경보 잠금·디스코드 강제 잠금 — 둘째 줄 «UNLOCK: DISCORD» (keypad.cpp)
        case STATE_OPENING_WINDOW: {
            unsigned long elapsed = millis() - stateTimer;
            unsigned long left = elapsed >= tWindowMs ? 0 : (tWindowMs - elapsed + 999) / 1000;
            snprintf(buf, len, "UNLOCKED %2lus", left);
            return buf;
        }
        case STATE_SOLENOID_ACTIVE: {
            // 통전 중 — 혀가 아직 나와 있으면(OT 0) 뚜껑을 밀어 마찰을 풀라고, 들어갔으면(OT 1) 지금 당기라고 남은 초와 함께 띄운다
            unsigned long elapsed = millis() - stateTimer;
            unsigned long left = elapsed >= tSolMs ? 0 : (tSolMs - elapsed + 999) / 1000;
            snprintf(buf, len, otStable == 1 ? "PULL NOW    %2lus" : "PUSH LID IN %2lus", left);
            return buf;
        }
        case STATE_OPEN:            return "OPEN";
        case STATE_CLOSING:         return "CLOSING";
        case STATE_AJAR_WARNING:    return "HOOK THE CLASP";   // 덜 닫힘 — 잠금고리를 거세요 (2026-11-29 사용자가 고름, 예전 "LID NOT CLOSED")
        case STATE_FORCED_ENTRY:    return "!! ALARM !!";
    }
    return "?";
}

const char* lcdLinkText() {
    if (WiFi.status() != WL_CONNECTED) {
        return webSetupActive() ? "WIFI SETUP AP" : "OFFLINE (LOCAL)";
    }
    return mqttConnected ? "ONLINE" : "WIFI OK NO SRV";
}

// 설정용 Wi-Fi 에 폰이 붙어 있으면 아랫줄에 그 안의 주소(192.168.4.1)를 띄운다 — 화면이 저절로 안 열리면 브라우저에 그대로 친다
//   (사용자 2026-12-12 «그냥 이건 셋팅이니까 내부망 주소로하고» — 이름(.local)은 16자 두 줄에 깔끔히 안 들어가고 설정 모드에선 안 열린다)
//   키패드 글자·로그인 코드(WEB CODE)가 먼저다. 통신 상태 글자(lcdLinkText)는 끊김 로그에도 쓰여 따로 둔다.
static bool lcdSetupAddr(char* buf, size_t len) {
    if (!webSetupActive() || WiFi.status() == WL_CONNECTED || WiFi.softAPgetStationNum() == 0) return false;
    strlcpy(buf, WiFi.softAPIP().toString().c_str(), len);
    return true;
}

// 상태가 바뀔 때(changeState)와 loop() 의 LCD_REFRESH_MS 마다 부른다
void lcdRefresh() {
    if (!lcdOk) return;
    lcdLastRefresh = millis();
    char buf[17], title[17];
    lcdTopLine(keypadLcdTitle(title, sizeof(title)) ? title : lcdStateText(buf, sizeof(buf)), !v12Present);
    if (lcdNoteUntil != 0 && (long)(millis() - lcdNoteUntil) < 0) {
        lcdLine(1, lcdNoteText);
    } else {
        lcdNoteUntil = 0;
        char kp[17];
        lcdLine(1, keypadLcdText(kp, sizeof(kp)) || lcdSetupAddr(kp, sizeof(kp)) ? kp : lcdLinkText());
    }
}

void lcdTick() {
    if (lcdOk && millis() - lcdLastRefresh >= LCD_REFRESH_MS) lcdRefresh();
}

// 부팅 때 한 번 — 선 높낮이를 먼저 보고(붙잡혀 있으면 훑지 않는다), 주소 하나가 0.2초를 넘기면 버스가 멈춘 것으로 보고 그만둔다
// (시험 스케치 v2·v2.1 에서 3.3V 마디가 끊긴 채로 주소마다 1초씩 멈춰 부팅이 126초 걸렸던 것을 막는 장치 그대로)
void lcdInit() {
    pinMode(PIN_LCD_SDA, INPUT);
    pinMode(PIN_LCD_SCL, INPUT);
    delay(2);
    int sda = digitalRead(PIN_LCD_SDA), scl = digitalRead(PIN_LCD_SCL);
    if (!sda || !scl) {
        Serial.printf("[LCD] I2C 선이 LOW 로 붙잡힘 (SDA IO21=%d · SCL IO22=%d) — LCD 를 끄고 계속합니다 (레벨 변환기 3.3V·5V 전원 확인)\n", sda, scl);
        return;
    }
    Wire.begin(PIN_LCD_SDA, PIN_LCD_SCL, 100000);
    Wire.setTimeOut(30);

    uint8_t candidates[17];
    int n = 0;
    candidates[n++] = LCD_ADDR_FIRST;
    for (uint8_t a = 0x20; a <= 0x27; a++) if (a != LCD_ADDR_FIRST) candidates[n++] = a;
    for (uint8_t a = 0x38; a <= 0x3F; a++) if (a != LCD_ADDR_FIRST) candidates[n++] = a;
    for (int i = 0; i < n; i++) {
        unsigned long t0 = millis();
        Wire.beginTransmission(candidates[i]);
        uint8_t rc = Wire.endTransmission();
        if (millis() - t0 > 200) {
            Serial.printf("[LCD] I2C 버스 멈춤 — 0x%02X 한 번에 %lu ms 걸려 찾기를 그만둠 (LCD 끔)\n", candidates[i], millis() - t0);
            return;
        }
        if (rc == 0) {
            lcdAddr = candidates[i];
            break;
        }
    }
    if (lcdAddr == 0) {
        Serial.println("[LCD] LCD 주소(0x20~0x27·0x38~0x3F)를 못 찾음 — LCD 없이 계속합니다");
        return;
    }

    delay(50);
    lcdPulse(0x30 | lcdBlBit);
    delay(5);
    lcdPulse(0x30 | lcdBlBit);
    delayMicroseconds(200);
    lcdPulse(0x30 | lcdBlBit);
    lcdPulse(0x20 | lcdBlBit);
    lcdCmd(0x28);  // 4비트 · 2줄
    lcdCmd(0x0C);  // 화면 켬 · 커서 끔
    lcdCmd(0x01);  // 지움
    lcdCmd(0x06);  // 글자마다 오른쪽으로
    lcdCmd(0x40 | (LCD_CH_BATT << 3));   // 사용자 정의 글자 1번 칸 = 배터리 그림 (전원이 끊기면 지워지므로 켤 때마다 쓴다)
    for (int i = 0; i < 8; i++) lcdSend(LCD_BATT_GLYPH[i], LCD_RS);
    memset(lcdShown, 0, sizeof(lcdShown));
    lcdOk = true;
    Serial.printf("[LCD] 0x%02X 로 켬%s\n", lcdAddr, lcdAddr == LCD_ADDR_FIRST ? "" : " (실물 주소 0x27 이 아님 — 다른 LCD 인지 확인)");
    lcdLine(0, "SMART SAFE");
    lcdLine(1, "BOOTING...");
}

void lcdNoteClear() {
    lcdNoteUntil = 0;
}

void lcdSetBacklight(bool on) {
    lcdBlBit = on ? LCD_BL : 0;
}

// ---------- 비상 동작 쪽에서 쓰던 두 함수 (main.cpp «6-2» 에서 같이 옮김) ----------
void lcdBacklightOff() {
    if (!lcdOk) return;
    lcdBlBit = 0;
    Wire.beginTransmission(lcdAddr);   // PCF8574 는 5V 줄에 남아 마지막 값을 잡고 있다 — 백라이트 비트를 0 으로 써 둔다
    Wire.write(0);
    Wire.endTransmission();
}

// 비상 잠에 들기 직전 한 번 — 1줄 = 금고 상태 + 배터리 그림, 2줄 = «OFFLINE: NO 12V» (Wi-Fi 를 끄므로 «ONLINE» 이 남지 않게).
//   백라이트는 끈 채로 쓴다(11-27 결정 «모든 전장을 비활성화» — 전류를 늘리지 않게). LCD 는 잠든 동안에도 5V 줄에서 켜져 있어
//   글자가 남는다(어두우면 안 보일 수 있다). 30초마다 깰 때는 LCD 를 건드리지 않는다 — 글자는 그대로 남아 있다.
//   열림 대기·통전 중이었으면 남은 초가 멈춘 채 남지 않게 «LOCKED» 로 쓴다 — 12V 가 돌아오면 어차피 잠김으로 다시 켜진다.
void lcdEmergencyScreen() {
    if (!lcdOk) return;
    lcdBlBit = 0;
    char buf[17];
    bool counting = currentState == STATE_OPENING_WINDOW || currentState == STATE_SOLENOID_ACTIVE;
    const char* top = counting ? "LOCKED" : lcdStateText(buf, sizeof(buf));
    lcdTopLine(top, true);
    lcdLine(1, "OFFLINE: NO 12V");
    lcdBacklightOff();
    Serial.printf("[LCD] 비상 화면 — 1줄 «%s»+배터리 그림 · 2줄 «OFFLINE: NO 12V» (백라이트 끔)\n", top);
}

// 디버그 모드가 읽는 값 (include/lcd.h LcdDbg) — 글자는 넣지 않는다
void lcdDebug(LcdDbg* o) {
    o->ok = lcdOk;
    o->backlight = lcdOk && lcdBlBit != 0;
    o->addr = lcdAddr;
    o->noteOn = lcdNoteUntil != 0 && (long)(lcdNoteUntil - millis()) > 0;
}
