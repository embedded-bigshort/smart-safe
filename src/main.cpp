#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>         // 저장된 Wi-Fi 이름 읽기 (포털 중 훑기)
#include <WiFiClientSecure.h> // TLS 클라이언트 진단용
#include <ESPmDNS.h>          // 로컬 mDNS (ss-esp32.local)
#include <WiFiManager.h>      // 캡티브 포털 웹 설정 (비밀번호 하드코딩 불필요)
#include <ArduinoOTA.h>        // 기본 무선 펌웨어 업로드
#include <ArduinoJson.h>       // JSON 파싱/생성
#include <time.h>             // NTP 시간 동기화
#include "mbedtls/md.h"       // HMAC-SHA256 디지털 서명 검증
#include "mbedtls/pkcs5.h"    // 키패드 비밀번호 해시 (PBKDF2)
#include <esp_system.h>       // esp_fill_random (비밀번호 소금값)
#include "mqtt_client.h"      // esp-mqtt 공식 클라이언트
#include "esp_mac.h"          // ESP32 eFuse 고유 MAC 주소 API
#include <Preferences.h>      // NVS 저장 (강제 개방 경보 유지)
#include <Adafruit_Fingerprint.h> // AS608 지문 센서 (UART2)
#include <Wire.h>               // I2C LCD (라이브러리 없이 PCF8574 에 직접 쓴다)
#include "esp_sleep.h"         // 9V 비상 모드 딥슬립 (타이머·IO36 깨움)

// ---------- 시리얼 기록을 서버로 (2026-11-28 — 사용자 «usb 없이 가능하게 서버로 전체 보내게 펌웨어로그 부분수정해봐 usb는 이제 못꼽아
//   진짜 최후의 수단이야») ----------
// 이 파일의 Serial.print·printf·println 을 모두 TeeSerial 로 바꿔 끼운다(아래 #define). 하드웨어 시리얼에는 그대로 쓰고, 같은 글을 줄 단위로
// 모아 logQueue 에 담는다. loop() 의 logPump() 가 서버(MQTT)에 붙어 있을 때 safe/01/event 에 state "LOG" 로 보낸다 — QoS 0, 진짜 사건의
// 보관 칸(pendingEvents)은 쓰지 않는다(기록 줄이 사건을 밀어내지 않게). 끊겨 있으면 LOG_QUEUE_DEPTH 줄까지 담아 두었다 붙으면 보낸다(부팅 직후 기록이
// 그래서 남는다). 칸이 차면 새 줄을 버리고 그 수를 다음에 한 줄로 알린다. 리스너는 LOG 를 금고 상태로 읽지 않고 따로 회전하는 파일에만 적는다.
// 라이브러리 안의 출력(ESP_LOG 등)은 이 파일이 아니라서 안 걸린다. 비번 숫자는 원래 시리얼에 찍지 않는다(키패드 기록은 «숫자» 로만).
const size_t       LOG_LINE_MAX    = 300;   // 한 줄 최대 바이트 (한글 한 글자 = 3바이트 — 넘치면 자른다)
const UBaseType_t  LOG_QUEUE_DEPTH = 64;    // 담아 두는 줄 수 (300B × 64 ≈ 19KB) — 40 이면 부팅 뒤 서버에 붙기 전 9줄이 넘쳤다 (2026-11-28 23:17 실측)
const int          LOG_PUMP_BATCH  = 4;     // loop 한 번에 보내는 줄 수
struct LogLine { char s[LOG_LINE_MAX]; };
static QueueHandle_t     logQueue = NULL;
static SemaphoreHandle_t logLock  = NULL;   // 여러 태스크(loop·MQTT)가 찍어도 줄이 섞이지 않게
static char   logAcc[LOG_LINE_MAX];
static size_t logAccLen = 0;
static volatile uint32_t logDropped = 0;
static volatile bool     logPaused  = false;   // 무선 업로드 중 — 진행률 줄이 패킷마다 찍혀 칸을 채우므로 안 담는다 (2026-11-29 00:12 실측: 958줄 넘침)

// setup() 맨 앞에서 한 번
static void logInit() {
    if (logQueue == NULL) logQueue = xQueueCreate(LOG_QUEUE_DEPTH, sizeof(LogLine));
    if (logLock == NULL) logLock = xSemaphoreCreateMutex();
}

// 글을 줄 단위로 모은다 — \r 이나 \n 에서 한 줄을 끝낸다(무선 업로드 진행률은 \r 만 쓴다)
static void logFeed(const char* p, size_t n) {
    if (logQueue == NULL || logLock == NULL || logPaused) return;
    if (xSemaphoreTake(logLock, pdMS_TO_TICKS(20)) != pdTRUE) {
        logDropped++;
        return;
    }
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c == '\r' || c == '\n') {
            if (logAccLen > 0) {
                LogLine ln;
                memcpy(ln.s, logAcc, logAccLen);
                ln.s[logAccLen] = '\0';
                if (xQueueSend(logQueue, &ln, 0) != pdTRUE) logDropped++;
                logAccLen = 0;
            }
            continue;
        }
        if (logAccLen < LOG_LINE_MAX - 1) logAcc[logAccLen++] = c;
    }
    xSemaphoreGive(logLock);
}

class TeeSerial : public Print {
public:
    explicit TeeSerial(HardwareSerial& hw) : hw_(hw) {}
    void begin(unsigned long baud) { hw_.begin(baud); }
    int available() { return hw_.available(); }
    int read() { return hw_.read(); }
    void flush() { hw_.flush(); }
    size_t write(uint8_t c) override {
        hw_.write(c);
        logFeed((const char*)&c, 1);
        return 1;
    }
    size_t write(const uint8_t* b, size_t n) override {
        hw_.write(b, n);
        logFeed((const char*)b, n);
        return n;
    }
    using Print::write;
private:
    HardwareSerial& hw_;
};
static TeeSerial logSerial(Serial);
#define Serial logSerial
void logPump();   // 9 «부속 모듈» — 담아 둔 줄을 서버로

// ==========================================
// 1. 하드웨어 핀 배정 (실물 배선 기준)
// ==========================================
// 원본 = 볼트 구조안 «핀 배정» 표. 핀마다 전 기능 시험 스케치(v2.8)로 실물에서 확인한 값이다 (뚜껑 스위치 IO34 는 2026-11-28 풀업을 바로잡고 다시 시험해 통과).
// 솔레노이드·부저 게이트에는 10kΩ 풀다운이 있어 부팅 중에도 꺼져 있다 — setup() 맨 앞에서 한 번 더 LOW 로 잡는다.
const uint8_t PIN_SOLENOID  = 33;  // 솔레노이드 Q1(IRLZ44N) 게이트 — HIGH = 통전(걸쇠 들어감). 코일은 12V 줄에만 이어져 있다
const uint8_t PIN_OT        = 35;  // 솔레노이드 걸쇠 신호(OT) — 입력 전용·외부 10kΩ 풀업. 0 = 걸쇠 나옴(잠김 위치) · 1 = 걸쇠 들어감
const uint8_t PIN_LID       = 34;  // 뚜껑 마이크로스위치 — 입력 전용·외부 10kΩ 풀업 · 결선 COM·NO: 0 = 닫힘(레버 눌림) · 1 = 열림 (⚠ 실측 전 코드 — 5 절 «뚜껑 스위치»)
//   ⚠ 그래서 지금 펌웨어로는 실물 금고가 열리지 않는다 — 비번·지문·원격 인증이 맞아도 열림 유예(15초)만 되고, 솔레노이드를 켜는 «뚜껑 당김» 이 시리얼 o 뿐이다.
//   스위치를 고친 뒤 붙이는 자리·방법 = 아래 «5. 금고 상태 머신» 의 «뚜껑 스위치» 주석 (팀장 담당 — 사용자 2026-11-27 «이거 팀장님 할 범위 아닌가 그럼 설명만 적절히 추가해 넣어»)
const uint8_t PIN_LCD_SDA   = 21;  // I2C 1602 LCD (PCF8574 뒷판 · 레벨 변환기 경유)
const uint8_t PIN_LCD_SCL   = 22;
// 지문 AS608 = UART2 (센서 TX → IO16 · 센서 RX → IO17) — 아래 «6. 지문» 의 Serial2 기본 핀
const uint8_t KEYPAD_ROW_PINS[4] = {4, 13, 14, 18};  // 키패드 1~4번 선(행) — 입력 풀업
const uint8_t KEYPAD_COL_PINS[4] = {19, 23, 5, 15};  // 키패드 5~8번 선(열) — 한 줄씩 LOW 로 내려 훑는다 (5·15 는 스트래핑 핀이라 훑을 때만 출력)
const uint8_t PIN_RGB_R     = 26;  // RGB 모듈 (저항 내장 · 공통 GND) — PWM
const uint8_t PIN_RGB_G     = 27;
const uint8_t PIN_RGB_B     = 32;
const uint8_t PIN_BUZZER    = 25;  // 부저 Q2(IRLZ44N) 게이트 — PWM
const uint8_t PIN_12V_SENSE = 36;  // 12V 끊김 감지 — 10k/2.2k 분압 (입력 전용 · ADC1 · RTC 핀)

// ---------- 솔레노이드 구동 (Q1) ----------
// 상태 머신이 SOLENOID_PULSE_MS 만큼만 켠다. 그와 따로, 어떤 길로 켜졌든 SOLENOID_MAX_ON_MS 를 넘기면 loop() 가 끈다(코일 과열을 막는 안전 상한).
const unsigned long SOLENOID_MAX_ON_MS = 5000;  // 판매처 표기 통전 한도 10초 안쪽 (에이전트 판단)
unsigned long solenoidOnAt = 0;    // 켠 시각 — 0 = 꺼짐
bool otSeenRetracted = false;      // 이번 통전 동안 OT 가 0 → 1(걸쇠 들어감)로 바뀐 적이 있는가
unsigned long otRetractedAfterMs = 0;
int otAtSolenoidOn = -1;           // 켤 때의 OT — 이미 1 이었으면 바뀜으로는 확인할 수 없다
int otStable = -1, otRaw = -1;     // 걸쇠 신호 OT (아래 otPoll 이 쓴다)
unsigned long otRawSince = 0;

void solenoidOn() {
    digitalWrite(PIN_SOLENOID, HIGH);
    solenoidOnAt = millis();
    if (solenoidOnAt == 0) solenoidOnAt = 1;
    otSeenRetracted = false;
    otAtSolenoidOn = otStable;
    Serial.printf("[솔레노이드] 통전 시작 (IO33 HIGH) — 직전 OT=%d\n", otStable);
}

// 끄면서 이번 통전에서 걸쇠가 실제로 들어갔는지(OT=1)를 남긴다 — 이미 꺼져 있었으면 아무것도 적지 않는다
void solenoidOff(const char* why) {
    digitalWrite(PIN_SOLENOID, LOW);
    if (solenoidOnAt == 0) return;
    unsigned long ms = millis() - solenoidOnAt;
    solenoidOnAt = 0;
    if (otSeenRetracted) {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 걸쇠 들어감 확인 (OT=1, 통전 %lu ms 뒤)\n", why, ms, otRetractedAfterMs);
    } else if (otAtSolenoidOn == 1) {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 켜기 전부터 OT=1 이라 걸쇠가 들어갔는지 확인 못 함\n", why, ms);
    } else {
        Serial.printf("[솔레노이드] 통전 끝 (%s, %lu ms) — 경고: 통전 중 OT 가 1 이 안 됨, 걸쇠가 안 들어갔을 수 있음 (12V·Q1·솔레노이드 선 확인)\n", why, ms);
    }
}

void solenoidGuard() {
    if (solenoidOnAt != 0 && millis() - solenoidOnAt >= SOLENOID_MAX_ON_MS) solenoidOff("안전 상한");
}

// ---------- 걸쇠 신호 OT (IO35) — 바뀔 때만 기록 ----------
const unsigned long OT_DEBOUNCE_MS = 30;  // 시험 스케치와 같은 흔들림 거르기

void otPoll() {
    int v = digitalRead(PIN_OT);
    unsigned long now = millis();
    if (v != otRaw) {
        otRaw = v;
        otRawSince = now;
        return;
    }
    if (v == otStable || now - otRawSince < OT_DEBOUNCE_MS) return;
    otStable = v;
    if (v == 1 && solenoidOnAt != 0 && !otSeenRetracted) {
        otSeenRetracted = true;
        otRetractedAfterMs = now - solenoidOnAt;
    }
    Serial.printf("[OT] 걸쇠 %s (IO35=%d)%s\n", v ? "들어감" : "나옴 — 잠김 위치", v, solenoidOnAt != 0 ? " · 통전 중" : "");
}

// ==========================================
// 2. 네트워크 및 보안 설정 (외부망 단일 진입점)
// ==========================================
// 단일 FQDN WSS 엔드포인트 (Cloudflare Gateway Worker가 온프레미스/클라우드 페일오버 자동 중계)
const char* MQTT_URI = "wss://safe.hwaserbit.kr/mqtt";

// 비밀값은 소스에 적지 않는다 — 빌드할 때 scripts/load_firmware_secrets.py 가 src/.env 에서 읽어 넣는다
// (src/.env 가 없으면 아래 자리표시 값으로 빌드되어 서버 접속·원격 명령 검증이 안 된다)
#ifndef SECRET_MQTT_PASS
#define SECRET_MQTT_PASS "SET-MQTT_PASS-IN-src/.env"
#endif
#ifndef SECRET_HMAC_MASTER_KEY
#define SECRET_HMAC_MASTER_KEY "SET-HMAC_MASTER_KEY-IN-src/.env"
#endif

// 방어선 1: 기기 고유 DSN 및 비밀번호 (부팅 시 eFuse MAC으로 동적 생성됨)
char DEVICE_DSN[32] = "SSPI-SAFE-UNKNOWN";
char MQTT_USER[32]  = "SSPI-SAFE-UNKNOWN";
const char* MQTT_PASS  = SECRET_MQTT_PASS;

// 방어선 2: 명령 무결성 및 리플레이 공격 방어용 시스템 마스터 키 (KDF 파생 원본)
const char* HMAC_MASTER_KEY = SECRET_HMAC_MASTER_KEY;

// 런타임에 동적으로 유도될 금고 전용 고유 서명키 버퍼 (64자리 16진수 문자열 + NULL)
char DERIVED_HMAC_KEY[65] = {0};

// eFuse 고유 MAC 주소 기반 DSN 동적 명명 및 KDF 서명키 파생 함수
void initDeviceIdentity() {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    char macStr[18];
    snprintf(macStr, sizeof(macStr), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // MAC 주소 뒤 3바이트(대문자)로 고유 DSN 생성 (예: SSPI-SAFE-E2DC70)
    snprintf(DEVICE_DSN, sizeof(DEVICE_DSN), "SSPI-SAFE-%02X%02X%02X", mac[3], mac[4], mac[5]);
    strncpy(MQTT_USER, DEVICE_DSN, sizeof(MQTT_USER));

    // KDF 연산: SHA256(HMAC_MASTER_KEY + ":" + macStr)
    char seed[128];
    snprintf(seed, sizeof(seed), "%s:%s", HMAC_MASTER_KEY, macStr);

    byte hashResult[32];
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0);
    mbedtls_md_starts(&ctx);
    mbedtls_md_update(&ctx, (const unsigned char*)seed, strlen(seed));
    mbedtls_md_finish(&ctx, hashResult);
    mbedtls_md_free(&ctx);

    for (int i = 0; i < 32; i++) {
        sprintf(&DERIVED_HMAC_KEY[i * 2], "%02x", (unsigned int)hashResult[i]);
    }
    DERIVED_HMAC_KEY[64] = '\0';

    Serial.println("\n[하드웨어 식별 & KDF 보안 유도]");
    Serial.printf(" - eFuse Base MAC : %s\n", macStr);
    Serial.printf(" - 동적 DSN / ID  : %s\n", DEVICE_DSN);
    // 서명키는 비밀값이라 시리얼(로그)에는 앞 8자만 남긴다
    // 키는 앞자리도 찍지 않는다 — 2026-11-28 부터 시리얼 줄이 서버 기록 파일에도 남는다 (위 «시리얼 기록을 서버로»)
    Serial.printf(" - 파생 고유서명키: 만듦 (%u자 · 값은 찍지 않음)\n", (unsigned)strlen(DERIVED_HMAC_KEY));
}

// Cloudflare safe.hwaserbit.kr 신뢰 체인 (GTS Root R4 + ISRG Root X1 + GlobalSign Root CA)
const char* CA_CERT_PEM = 
"-----BEGIN CERTIFICATE-----\n"
"MIICCTCCAY6gAwIBAgINAgPlwGjvYxqccpBQUjAKBggqhkjOPQQDAzBHMQswCQYD\n"
"VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG\n"
"A1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw\n"
"WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz\n"
"IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQAIgNi\n"
"AATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzuhXyi\n"
"QHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/lxKvR\n"
"HYqjQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW\n"
"BBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNpADBmAjEA6ED/g94D\n"
"9J+uHXqnLrmvT/aDHQ4thQEd0dlq7A/Cr8deVl5c1RxYIigL9zC2L7F8AjEA8GE8\n"
"p/SgguMh1YQdc4acLa/KNJvxn7kjNuK8YAOdgLOaVsjh4rsUecrNIdSUtUlD\n"
"-----END CERTIFICATE-----\n"
"-----BEGIN CERTIFICATE-----\n"
"MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw\n"
"TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh\n"
"cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4\n"
"WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu\n"
"ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY\n"
"MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc\n"
"h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+\n"
"0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U\n"
"A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW\n"
"T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH\n"
"B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC\n"
"B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv\n"
"KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn\n"
"OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn\n"
"jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw\n"
"qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI\n"
"rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV\n"
"HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq\n"
"hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL\n"
"ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ\n"
"3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qqSsisRcOj/KK\n"
"NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5\n"
"ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur\n"
"TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC\n"
"jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc\n"
"oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq\n"
"4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA\n"
"mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d\n"
"emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=\n"
"-----END CERTIFICATE-----\n"
"-----BEGIN CERTIFICATE-----\n"
"MIIDdTCCAl2gAwIBAgILBAAAAAABFUtaw5QwDQYJKoZIhvcNAQEFBQAwVzELMAkG\n"
"A1UEBhMCQkUxGTAXBgNVBAoTEEdsb2JhbFNpZ24gbnYtc2ExEDAOBgNVBAsTB1Jv\n"
"b3QgQ0ExGzAZBgNVBAMTEkdsb2JhbFNpZ24gUm9vdCBDQTAeFw05ODA5MDExMjAw\n"
"MDBaFw0yODAxMjgxMjAwMDBaMFcxCzAJBgNVBAYTAkJFMRkwFwYDVQQKExBHbG9i\n"
"YWxTaWduIG52LXNhMRAwDgYDVQQLEwdSb290IENBMRswGQYDVQQDExJHbG9iYWxT\n"
"aWduIFJvb3QgQ0EwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDaDuaZ\n"
"jc6j40+Kfvvxi4Mla+pIH/EqsLmVEQS98GPR4mdmzxzdzxtIK+6NiY6arymAZavp\n"
"xy0Sy6scTHAHoT0KMM0VjU/43dSMUBUc71DuxC73/OlS8pF94G3VNTCOXkNz8kHp\n"
"1Wrjsok6Vjk4bwY8iGlbKk3Fp1S4bInMm/k8yuX9ifUSPJJ4ltbcdG6TRGHRjcdG\n"
"snUOhugZitVtbNV4FpWi6cgKOOvyJBNPc1STE4U6G7weNLWLBYy5d4ux2x8gkasJ\n"
"U26Qzns3dLlwR5EiUWMWea6xrkEmCMgZK9FGqkjWZCrXgzT/LCrBbBlDSgeF59N8\n"
"9iFo7+ryUp9/k5DPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8E\n"
"BTADAQH/MB0GA1UdDgQWBBRge2YaRQ2XyolQL30EzTSo//z9SzANBgkqhkiG9w0B\n"
"AQUFAAOCAQEA1nPnfE920I2/7LqivjTFKDK1fPxsnCwrvQmeU79rXqoRSLblCKOz\n"
"yj1hTdNGCbM+w6DjY1Ub8rrvrTnhQ7k4o+YviiY776BQVvnGCv04zcQLcFGUl5gE\n"
"38NflNUVyRRBnMRddWQVDf9VMOyGj/8N7yy5Y0b2qvzfvGn9LhJIZJrglfCm7ymP\n"
"AbEVtQwdpf5pLGkkeB6zpxxxYu7KyJesF12KwvhHhm4qxFYxldBniYUr+WymXUad\n"
"DKqC5JlR3XC321Y9YeRq4VzW9v493kHMB65jUr9TU/Qr6cf9tveCX4XSQRjbgbME\n"
"HMUfpIBvFSDJ3gyICh3WZlXi/EjJKSZp4A==\n"
"-----END CERTIFICATE-----\n";

// 구독 및 발행 토픽
const char* TOPIC_CMD    = "safe/cmd";
const char* TOPIC_EVENT  = "safe/01/event";
const char* TOPIC_STATUS = "safe/01/status";

// esp-mqtt 클라이언트 핸들 및 큐
esp_mqtt_client_handle_t mqttClient = NULL;
volatile bool mqttConnected = false;
// 접속(재접속) 직후 loop() 에서 밀린 이벤트와 현재 상태를 한 번 보내게 하는 표시
// (MQTT 이벤트 처리기는 다른 태스크라서, 상태 머신 값은 loop() 쪽에서만 만진다)
volatile bool mqttNeedSync = false;

// 브로커에 붙기 전·끊긴 동안 생긴 이벤트를 버리지 않고 모아 두는 칸 (접속되면 순서대로 보낸다)
// 전원이 꺼지면 사라진다 — 강제 개방 경보만은 NVS 에 따로 걸어 둔다(아래 alarmLatch)
#define PENDING_EVENT_MAX 8
struct PendingEvent {
    char json[256];
};
PendingEvent pendingEvents[PENDING_EVENT_MAX];
int pendingHead = 0;   // 가장 오래된 칸
int pendingCount = 0;
int pendingDropped = 0; // 칸이 넘쳐 버린 개수 (다음 접속 때 알린다)

// 강제 개방 경보를 재부팅(전원 끊김) 뒤에도 유지하기 위한 NVS 저장소
Preferences alarmStore;

// Wi-Fi 상태 — 포털을 loop() 에서 처리하려고 전역으로 둔다
WiFiManager wifiManager;
bool networkStarted = false;              // OTA·NTP·MQTT 를 시작했는지 (Wi-Fi 가 처음 붙을 때 한 번)
unsigned long lastWifiRetryMs = 0;
const unsigned long WIFI_RETRY_MS = 15000; // Wi-Fi 가 끊겨 있을 때 저장된 네트워크 재시도 간격 (2026-11-28 30초 → 15초 — 핫스팟을 켜고 붙기까지 기다리는 시간을 줄이려고, 에이전트 판단)
const unsigned long WIFI_PORTAL_SCAN_MS = 15000; // 설정 포털이 열린 동안 저장된 Wi-Fi 가 보이는지 훑는 간격 (wifiPortalScanStep)
const unsigned long WIFI_PORTAL_SEC = 180;       // 설정 포털을 열어 두는 시간
String wifiSavedSsid;                     // 부팅 때 읽어 둔 저장된 Wi-Fi 이름 (없으면 포털 중 훑기를 안 한다)
unsigned long lastWifiScanMs = 0;
bool wifiScanRunning = false;
bool wifiPortalWas = false;               // 지난 loop 에 포털이 열려 있었나 (닫힌 순간 한 번 로그를 남기려고)
void wifiPortalScanStep();

struct MqttCommandMsg {
    char payload[512];
};
QueueHandle_t mqttCmdQueue = NULL;

// ==========================================
// 3. 논스(Nonce) 중복 검사 캐시 (리플레이 방어)
// ==========================================
#define NONCE_CACHE_SIZE 16
String recentNonces[NONCE_CACHE_SIZE];
int nonceIdx = 0;

// 이미 처리한 논스인지 보기만 한다 (기록은 서명까지 통과한 뒤 rememberNonce 로)
// — 서명 없는 가짜 명령으로 캐시를 채워 진짜 논스를 밀어내는 일을 막으려는 순서
bool isNonceReused(const char* nonce) {
    if (!nonce || strlen(nonce) == 0) return true;
    for (int i = 0; i < NONCE_CACHE_SIZE; i++) {
        if (recentNonces[i].length() > 0 && recentNonces[i].equals(nonce)) {
            return true; // 이미 처리된 논스 (리플레이 공격)
        }
    }
    return false;
}

void rememberNonce(const char* nonce) {
    recentNonces[nonceIdx] = String(nonce);
    nonceIdx = (nonceIdx + 1) % NONCE_CACHE_SIZE;
}

// ==========================================
// 4. HMAC-SHA256 서명 검증 함수
// ==========================================
bool verifyHmacSha256(const char* cmd, long timestamp, const char* nonce, const char* receivedSig) {
    if (!cmd || !nonce || !receivedSig) return false;

    char msgToSign[128];
    snprintf(msgToSign, sizeof(msgToSign), "%s:%ld:%s", cmd, timestamp, nonce);

    byte hmacResult[32];
    mbedtls_md_context_t ctx;
    mbedtls_md_type_t md_type = MBEDTLS_MD_SHA256;

    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(md_type), 1);
    mbedtls_md_hmac_starts(&ctx, (const unsigned char*)DERIVED_HMAC_KEY, strlen(DERIVED_HMAC_KEY));
    mbedtls_md_hmac_update(&ctx, (const unsigned char*)msgToSign, strlen(msgToSign));
    mbedtls_md_hmac_finish(&ctx, hmacResult);
    mbedtls_md_free(&ctx);

    char calculatedSig[65];
    for (int i = 0; i < 32; i++) {
        sprintf(&calculatedSig[i * 2], "%02x", (unsigned int)hmacResult[i]);
    }
    calculatedSig[64] = '\0';

    return (strcmp(calculatedSig, receivedSig) == 0);
}

// ==========================================
// 5. 금고 상태 머신 (FSM) 정의
// ==========================================
enum SafeState {
    STATE_LOCKED,            // 닫힘/잠김 (기본)
    STATE_OPENING_WINDOW,    // 인증 성공 후 15초 열림 유예 상태 (솔레노이드 미통전)
    STATE_SOLENOID_ACTIVE,   // 뚜껑 당김 감지 -> 솔레노이드 순간 통전(SOLENOID_PULSE_MS) (지금 «뚜껑 당김» = 시리얼 o 뿐 — 아래 «뚜껑 스위치»)
    STATE_OPEN,              // 열림 상태
    STATE_CLOSING,           // 닫는 중 — 걸쇠가 체결된 뒤(혀 눌림 → 펴짐) 스위치 3초 연속 눌림 대기 · 15초 안에 안 되면 덜 닫힘
    STATE_AJAR_WARNING,      // 덜 닫힘 경고 — CLOSING 에서 15초 안에 «3초 이어서 눌림» 이 안 되면 (lidPoll·loop — 실측 전 코드)
    STATE_FORCED_ENTRY       // 강제 개방 (경보)
};

SafeState currentState = STATE_LOCKED;
unsigned long stateTimer = 0;
const unsigned long WINDOW_TIMEOUT_MS = 15000;    // 열기 유예 15초
// 솔레노이드 통전 — 2026-11-28 2.5초 → 4초 (사용자 «통전시간을 4초로 하고 타이밍 맞춰서 밀어라 라는 영어단어로 적히고 옆의 초가 뜨게 하는거어떰?»).
//   하이박스가 뚜껑을 밀어내는 힘 때문에 혀가 걸쇠받이에 눌려(선부하) 마찰이 솔레노이드 힘보다 크다. 뚜껑을 닫는 쪽으로 살짝 밀면
//   마찰이 풀려 혀가 들어가는데, 2.5초로는 그 타이밍을 맞추기 빠듯했다. 통전 중 LCD 는 «PUSH LID IN 3s» → 혀가 들어가면 «PULL NOW 2s».
//   안전 상한 SOLENOID_MAX_ON_MS(5초) 안쪽이다.
const unsigned long SOLENOID_PULSE_MS = 4000;
const unsigned long CLOSE_HOLD_MS = 3000;         // 닫힘 확정 판정 3초

// ---------- 뚜껑 스위치 (IO34) — 코드는 아래 «5. 뚜껑 스위치» 바로 위 lidInit()·lidPoll() ----------

// 함수 선언
void changeState(SafeState newState, const char* reason);
void handleSerialMockInput();
void publishEvent(const char* eventType, const char* detail);
void setupWiFiManager();
void setupOTA();
void initNTP();
void initMqtt();
void processIncomingCommand(const char* jsonStr);
void flushPendingAndSync();
void startNetworkServices(bool atBoot);
const char* stateCode(SafeState s);
uint32_t battUsedS();     // 6-2 — 지금 배터리로 비상 모드에 있던 누적 초 (NVS)
void battReplaced();      // 6-2 — 관리자 메뉴 5 → # (새 배터리)

// ---------- 뚜껑 스위치 (IO34) ----------
// ⚠ 실측 전 코드 (2026-11-28) — 스위치를 금고에 달기 전에 만들어, 실물로 뚜껑을 여닫아 보지 않았다. 조립 뒤 시험하고 고칠 수 있다
//   (사용자 2026-11-28 «일단 넣어두고 주석에 설치 되지 않은상태로 코드가 만들어져 실측이 되지 않았다 실측후에 이코드의 수정이 필요할수 있다 뭐 그런식으로 넣어두면 될듯?»).
// ⚠ 팀장님께 (이슈 #3): 이 코드를 먼저 넣어 두었습니다. 조립 뒤 시험에서 고칠 곳이 나오면 여기를 고치면 됩니다.
//   이 주의는 11-28 조립을 마친 뒤 빼거나 이슈 #3 으로 옮깁니다.
// 결선 COM·NO (실물 2026-11-28 — 사용자 «그냥 이대로 하는걸로 하자 반대로 하면 되니까»): COM → GND · NO → IO34 · IO34 ↔ 3.3V 10kΩ 풀업.
//   닫힘(레버 눌림) = NO 붙음 → IO34 0 · 열림(뚜껑 들림) = 1 (시험 스케치에서 눌러 둔 동안 0 이 3~4초 이어짐). 입력 전용이라 안쪽 풀업이 없다 → INPUT.
//   선이 빠지면 풀업 때문에 1 = «열림» 으로 읽혀 잠김 중이면 경보가 난다(조용히 «닫힘» 으로 보이지 않는다). 닫혀 있는 동안 풀업으로 약 0.33mA.
// 동작 (구조안 «해제 방식»·«닫힘 판정»):
//   - 열림 대기(OPENING_WINDOW) 중 닫힘→열림 = 사용자가 뚜껑을 당김 → 솔레노이드 + SOLENOID_ACTIVE("DOOR_PULLED") (시리얼 'o' 와 같다)
//   - 잠김(LOCKED) 중 닫힘→열림 = 강제 개방 → FORCED_ENTRY("ILLEGAL_OPEN_ATTEMPT")
//   - 열림(OPEN) → 닫는 중(CLOSING)은 스위치가 아니라 «걸쇠 체결» 로만 간다 — 혀가 눌렸다 펴짐 (loop STATE_OPEN · 구조안 «닫힘 판정» ①,
//     사용자 2026-11-28 «혀가 눌렸다 펴짐 -> 그후에 스위치가 눌림이 일정 시간 되면 잠김처리»). 스위치만 눌려서는 닫는 중으로 안 간다.
//   - 경보·덜 닫힘 중 열림→닫힘 = CLOSING("SWITCH_PRESSED") (시리얼 'c' 와 같다 — 경보 해제·덜 닫힘 복귀는 지금까지와 같다)
//   - CLOSING 에서 3초(CLOSE_HOLD_MS) 이어서 눌려 있으면 LOCKED("CLOSED_CONFIRMED"). 15초(AJAR_AFTER_MS) 안에 안 되면 AJAR_WARNING("CLOSE_NOT_CONFIRMED")
//     — 구조안 «15초의 역할»: 닫힘이 끝내 안 되는 경우(잠금고리를 안 걸어 뚜껑이 뜬 상자)를 알리는 마감. 닫는 중에 다시 들려도 CLOSING 에 머문다.
//   - 부팅 때는 읽기만 하고 동작하지 않는다(바뀔 때만 동작). 스위치를 안 단 보드는 늘 1 이라 아무 일도 안 일어난다.
//   - 시리얼 o·c 흉내는 그대로 쓴다 — 'c' 는 «눌린 것으로 친다»(lidClosedSince), 'o' 는 그 표시를 지운다. 스위치 없이 FSM 을 볼 때.
// 아직 안 한 것: 9V 비상 잠 중 뚜껑 열림으로 깨우기(열림이 1 이라 12V 돌아옴 IO36 과 함께 ext1 ANY_HIGH 로 묶을 수 있다 — ext0 는 하나뿐) — 실물 확인 뒤.
//   («걸쇠가 걸렸다» 를 OT 로 보는 것은 2026-11-28 넣었다 — loop STATE_OPEN. 조립 전엔 실물 확인 뒤로 미뤘고, 임시 ②⑤ 로만 쓰다가
//    14:53 임시를 끌 때 정식 길로 옮기지 않아 빠져 있었다)
// ⚠ 임시 — 뚜껑 스위치가 닫힌 뚜껑에 눌리지 않아 «달려 있지 않은 것» 으로 치는 동안 true (설명은 6-1 «임시 잠금» 절).
//   여기서 정의하는 것은 뚜껑 처리(lidPoll)가 그 절보다 앞에 있어서다. 스위치를 제자리에 달면 false 로 바꾼다.
//   → false (2026-11-28 14:53, 사용자 «높이문제가 있긴 한데 덛대면 되는거 확인 했으니까 스위치가 해제 되고 나서 금고가 열리는 방식으로
//     해야 할것 같아 … 계획대로 구성 한거대로 되게 해줘»). 스위치를 덧대 닫힌 뚜껑에 눌리는 것을 확인했다(14:44~14:48 원본 값 lid 0).
//     이제 인증 → 15초 열림 대기 → 뚜껑을 당겨 스위치가 풀리면 솔레노이드 → 열림 → 걸쇠 체결(혀 눌림 → 펴짐) → 스위치 3초 눌림이면 잠김,
//     잠김 중 풀리면 강제 개방 (걸쇠 체결은 2026-11-28 저녁에 넣음 — loop STATE_OPEN).
//   → 다시 true (2026-11-29 00:3x, 사용자 «잠겼는데 어떻게 열라고 ㅋㅋ 열어라도 주던가 로직을 전에 스위치 없던 시절로 수정해서 ? 문부터 열어야지»).
//     뚜껑 스위치 핀 IO34 가 풀렸을 때 1 로 안 올라가고 떠 있는 것으로 보여(바깥 10kΩ 풀업이 헐거워졌다고 추정 — 구현진행상황 11-29 00:32)
//     인증해도 «당김» 이 안 잡혀 잠긴 금고를 못 열었다. 인증되면 곧바로 솔레노이드(tempPullNow) · 잠김 중 풀림을 경보로 안 봄.
//     풀업을 고치고 IO34 가 풀림 = 1 로 읽히는 것을 확인하면 다시 false.
//   → 다시 false (2026-11-29 00:5x, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자»): IO34 는 비상 잠 뒤에도 정상이었고(00:48~00:49 실측),
//     못 잡은 까닭을 당길 때 문턱 떨림으로 보고 열림 대기 동안만 당김 판정을 LID_PULL_DEBOUNCE_MS 로 줄였다(lidPoll 위 주석).
const bool TEMP_LOCK_NO_LID = false;
void tempPullNow(const char* via);            // 6-1 — 인증되면 곧바로 당긴 것으로 친다 (TEMP_LOCK_NO_LID 일 때만)
// 흔들림 거르기 — 2026-11-28 30ms → 200ms (사용자 «지금 꽉닫혔고 지글링 떄문아님?» · «그렇게 하고 테스트 해볼꼐»).
//   닫는 중 스위치가 한 번만 풀려도 3초를 다시 세는데, 잠금고리를 걸 때의 떨림이 30ms 로는 «풀림» 으로 잡혀 14:39·14:40 에
//   «덜 닫힘» 이 났다(서버 기록 — 떨림 횟수는 못 셌다). 당김·강제 개방 감지가 0.2초 늦어지는 것은 쓰는 데 차이가 없다(에이전트 판단).
const unsigned long LID_DEBOUNCE_MS = 200;
const unsigned long AJAR_AFTER_MS   = 15000;  // 구조안 «15초의 역할» (사용자 2026-11-14 결정) — 걸쇠가 체결된 때(CLOSING 에 들어선 때)부터 센다
// 걸쇠 체결 (loop STATE_OPEN) — 값은 임시 ⑤⑥ 에서 보드로 본 것 그대로 (에이전트 판단)
const unsigned long LATCH_SETTLE_MS = 300;    // 열림이 된 뒤 걸쇠 신호를 안 보는 시간 — 솔레노이드를 끈 직후 혀가 튀어나오는 것을 «눌림 → 펴짐» 으로 잘못 보지 않게
const unsigned long LATCH_HELD_MS   = 2000;   // 혀가 눌린 채 이만큼 그대로이고 스위치도 눌려 있으면 체결로 본다 (잠금고리를 꽉 걸어 혀가 다시 눌린 채 머묾 — 13:33)
int lidStable = -1, lidRaw = -1;              // IO34 확정값·날값 (0 = 닫힘 · 1 = 열림)
unsigned long lidRawSince = 0;
unsigned long lidClosedSince = 0;             // 닫힘이 시작된 시각 (0 = 지금 닫혀 있지 않음) — 시리얼 'c' 도 이 값을 쓴다

void lidInit() {
    pinMode(PIN_LID, INPUT);
    lidStable = lidRaw = digitalRead(PIN_LID);
    unsigned long now = millis();
    lidRawSince = now;
    lidClosedSince = (lidStable == 0) ? (now ? now : 1) : 0;
    Serial.printf("[뚜껑] 처음 IO34=%d (%s) — 실측 전 코드\n", lidStable, lidStable == 0 ? "닫힘 · 레버 눌림" : "열림 · 레버 풀림 또는 스위치 없음");
}

// 열림 대기 동안의 «당김» 판정만 짧게 거른다 (2026-11-29, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자» — 안은 에이전트).
//   걸쇠가 걸린 채 당기면 뚜껑이 유격만큼만 들려, 그 자리가 스위치 문턱이면 접점이 빠르게 붙었다 떨어진다(사용자가 들은 «딸깍딸깍»).
//   0.2초 «계속 풀림» 이 안 생겨 당김을 못 잡았다고 본다(11-29 00:24~00:31 — `[뚜껑]` 줄 0, 추정). 닫을 때·잠김 중 강제 개방은
//   LID_DEBOUNCE_MS(0.2초) 그대로 — 그 값은 닫을 때 잠금고리 떨림 때문에 넣은 것이다(11-28 14:39 덜 닫힘).
//   열림 대기가 끝나면 그 15초 동안 날값이 몇 번 바뀌었는지 · 풀림이 가장 길게 이어진 시간을 한 줄 남긴다(문턱 추정을 확인하려는 것).
const unsigned long LID_PULL_DEBOUNCE_MS = 30;
unsigned long lidWinAt = 0;           // 지켜보는 열림 대기의 시작 시각(stateTimer) — 0 = 지켜보는 중 아님
uint16_t lidWinFlips = 0;             // 그동안 날값이 바뀐 횟수
unsigned long lidWinMaxOpenMs = 0;    // 날값 1(풀림)이 가장 길게 이어진 시간

// loop() 에서 부른다 — 확정값이 바뀔 때만 동작하고 기록한다
void lidPoll() {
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
        return;
    }
    if (window && lidRaw == 1 && now - lidRawSince > lidWinMaxOpenMs) lidWinMaxOpenMs = now - lidRawSince;
    unsigned long need = (window && v == 1) ? LID_PULL_DEBOUNCE_MS : LID_DEBOUNCE_MS;
    if (v == lidStable || now - lidRawSince < need) return;
    lidStable = v;
    Serial.printf("[뚜껑] %s (IO34=%d · 상태 %s)\n", v ? "열림" : "닫힘", v, stateCode(currentState));
    if (v == 1) {   // 닫힘 → 열림
        lidClosedSince = 0;
        if (currentState == STATE_OPENING_WINDOW) {
            solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 loop() 의 상태 머신 · 안전 상한)
            changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
        } else if (currentState == STATE_LOCKED) {
            if (TEMP_LOCK_NO_LID) {
                // ⚠ 임시 ④ — 스위치가 제자리에 없어 손이 스치기만 해도 경보가 걸렸다
                //   (사용자 2026-11-28 «지금 스위치를 건들었는데 부저는 뺴놔서 다행인데 무단접근 처리 되어버렸다»)
                Serial.println("[뚜껑] ⚠ 임시 — 잠김 중 스위치가 풀렸지만 강제 개방으로 보지 않습니다 (TEMP_LOCK_NO_LID)");
            } else {
                changeState(STATE_FORCED_ENTRY, "ILLEGAL_OPEN_ATTEMPT");
            }
        }
    } else {        // 열림 → 닫힘
        lidClosedSince = now ? now : 1;
        // 열림(OPEN)은 여기서 넘기지 않는다 — 걸쇠 체결이 먼저다 (loop STATE_OPEN)
        if (currentState == STATE_FORCED_ENTRY || currentState == STATE_AJAR_WARNING) {
            changeState(STATE_CLOSING, "SWITCH_PRESSED");
        }
    }
}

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
void lcdNote(const char* text, unsigned long ms = 3000) {
    snprintf(lcdNoteText, sizeof(lcdNoteText), "%s", text);
    lcdNoteUntil = millis() + ms;
    lcdRefresh();
}

static const char* lcdStateText(char* buf, size_t len) {
    switch (currentState) {
        case STATE_LOCKED:          return "LOCKED";
        case STATE_OPENING_WINDOW: {
            unsigned long elapsed = millis() - stateTimer;
            unsigned long left = elapsed >= WINDOW_TIMEOUT_MS ? 0 : (WINDOW_TIMEOUT_MS - elapsed + 999) / 1000;
            snprintf(buf, len, "UNLOCKED %2lus", left);
            return buf;
        }
        case STATE_SOLENOID_ACTIVE: {
            // 통전 중 — 혀가 아직 나와 있으면(OT 0) 뚜껑을 밀어 마찰을 풀라고, 들어갔으면(OT 1) 지금 당기라고 남은 초와 함께 띄운다
            unsigned long elapsed = millis() - stateTimer;
            unsigned long left = elapsed >= SOLENOID_PULSE_MS ? 0 : (SOLENOID_PULSE_MS - elapsed + 999) / 1000;
            snprintf(buf, len, otStable == 1 ? "PULL NOW    %2lus" : "PUSH LID IN %2lus", left);
            return buf;
        }
        case STATE_OPEN:            return "OPEN";
        case STATE_CLOSING:         return "CLOSING";
        case STATE_AJAR_WARNING:    return "LID NOT CLOSED";
        case STATE_FORCED_ENTRY:    return "!! ALARM !!";
    }
    return "?";
}

static const char* lcdLinkText() {
    if (WiFi.status() != WL_CONNECTED) {
        return wifiManager.getConfigPortalActive() ? "WIFI SETUP AP" : "OFFLINE (LOCAL)";
    }
    return mqttConnected ? "ONLINE" : "WIFI OK NO SRV";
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
        lcdLine(1, keypadLcdText(kp, sizeof(kp)) ? kp : lcdLinkText());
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

// ==========================================
// 5-2. 부저 · RGB 상태 알림
// ==========================================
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
//   덜 닫힘                           | 노랑 깜빡임 500ms           | 띠 띠 띠 띠 2.7kHz (구조안 «닫힘 판정») | 120ms × 4
//   경보 (강제 개방)                  | 빨강 빠른 깜빡임 125ms      | 사이렌 2.0 ↔ 2.9kHz 번갈아            | 250ms씩 · ALARM_BEEP_MS 동안, 그 뒤 깜빡임만
//   비상 전원 (9V · 6-2)              | 빨강 잠깐 (5초마다)         | 짧은 한 음 2.7kHz                     | EMERGENCY_* 값 (12V 확인은 2초마다)
//   네트워크 끊김 (서버 60초 넘게 못 붙음) | 노랑 짧게 두 번 (10초마다)  | 내림 두 음 2.7 → 2.0kHz (키 누르면 소리만 멈춤) | NET_* 값 — 원래 불이 꺼진 상태에서만
// 부저는 막고 기다리지 않는다(키 «틱» 만 예외) — loop() 의 notifyTick() 이 칸마다 음 높이를 바꾸고 끈다. 실측은 종합 시험 때.
const uint8_t  LEDC_CH_R = 0, LEDC_CH_G = 1, LEDC_CH_B = 2;
const uint8_t  LEDC_CH_BUZZER = 6;               // 6번 = 타이머 3 — RGB(타이머 0·1)와 따로
const uint16_t BUZZER_HZ = 2700;                 // 9055 공진점 (시험 스케치에서 가장 크게 들린 값)
const uint16_t KEY_TICK_HZ = BUZZER_HZ;
const unsigned long KEY_TICK_MS = 15;            // 임시값 — 키 «틱» (이 동안만 loop 를 막는다)
const unsigned long ALARM_BEEP_MS = 30000;       // 임시값 — 경보음을 울리는 시간 (그 뒤엔 빨강 깜빡임만)
const unsigned long RGB_BLINK_MS  = 500;         // 임시값 — 덜 닫힘 깜빡임 반 주기
const unsigned long RGB_FAST_MS   = 125;         // 임시값 — 경보 깜빡임 반 주기
const unsigned long RGB_LOCK_MS   = 250;         // 임시값 — 제한·봉인 깜빡임 반 주기
const unsigned long RGB_OK_MS     = 1000;        // 임시값 — 성공 초록 · 실패 빨강을 켜 두는 시간
const unsigned long RGB_LOCKSHOW_MS = 3000;      // 임시값 — 제한·봉인 깜빡임을 보이는 시간

struct BuzzStep { uint16_t hz; uint16_t ms; };   // hz 0 = 쉼
static const BuzzStep SND_OK[]    = {{2000, 70}, {0, 40}, {2700, 90}};
static const BuzzStep SND_FAIL[]  = {{1000, 500}};
static const BuzzStep SND_LOCK[]  = {{2700, 90}, {0, 90}, {2700, 90}, {0, 90}, {2700, 90}};
static const BuzzStep SND_MODE[]  = {{2700, 60}};
static const BuzzStep SND_AJAR[]  = {{2700, 120}, {0, 120}, {2700, 120}, {0, 120}, {2700, 120}, {0, 120}, {2700, 120}};   // 띠 띠 띠 띠
static const BuzzStep SND_ALARM[] = {{2000, 250}, {2900, 250}};   // 사이렌 — 되풀이
static const BuzzStep SND_NET_LOST[] = {{2700, 90}, {0, 40}, {2000, 120}};   // 내림 두 음 — 성공음(오름 2.0 → 2.7)의 반대
#define SND_LEN(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

static const uint8_t RGB_OFF[3]   = {0, 0, 0};
static const uint8_t RGB_GREEN[3] = {0, 255, 0};
static const uint8_t RGB_RED[3]   = {255, 0, 0};
static const uint8_t RGB_BLUE[3]  = {0, 0, 255};
static const uint8_t RGB_AMBER[3] = {255, 140, 0};   // 임시값 — 모듈에서 노랑으로 보이는 비율은 종합 시험 때

const BuzzStep* buzzSeq = NULL;
uint8_t buzzLen = 0, buzzIdx = 0;
bool buzzRepeat = false;
unsigned long buzzStepAt = 0, buzzRepeatUntil = 0;

uint8_t rgbShown[3] = {1, 1, 1};                 // 마지막으로 쓴 값 (바뀔 때만 다시 쓴다)
const uint8_t* rgbFlashColor = RGB_OFF;
unsigned long rgbFlashAt = 0, rgbFlashUntil = 0, rgbFlashBlink = 0;

bool keypadSetupMode();   // 6-1 — 관리자 메뉴·새 비번·지문 등록 중이면 true (파랑)
bool keypadIdleFor(unsigned long ms);   // 6-1 — 키패드를 ms 동안 안 만졌는가 (지문 센서 다시 부르기처럼 loop 를 잠깐 막는 일을 이때만)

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
void buzzPlay(const BuzzStep* seq, uint8_t len, unsigned long repeatMs = 0) {
    buzzSeq = seq;
    buzzLen = len;
    buzzIdx = 0;
    buzzRepeat = repeatMs > 0;
    buzzRepeatUntil = millis() + repeatMs;
    buzzStepAt = millis();
    buzzTone(seq[0].hz);
}

void buzzStop() {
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
void rgbFlash(const uint8_t* c, unsigned long ms, unsigned long blinkMs = 0) {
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
const unsigned long NET_LOSS_GRACE_MS = 60000;
const unsigned long NET_LOSS_EVERY_MS = 10000;
const unsigned long NET_BLINK_MS      = 120;    // 임시값 — 노랑 한 번 켜는 길이이자 두 번 사이 쉼
unsigned long netDownSince = 0;                 // 서버 연결이 끊긴 것을 처음 본 시각 (0 = 붙어 있음)
bool netLossActive = false;                     // 표시 중
bool netLossMuted = false;                      // 키를 눌러 소리만 껐다
unsigned long netLossCycleAt = 0;               // 이번 표시 차례를 시작한 시각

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
        buzzPlay(SND_AJAR, SND_LEN(SND_AJAR));
    } else if (buzzRepeat) {
        buzzStop();   // 경보에서 벗어나면 경보음을 끊는다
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

// ==========================================
// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제
// ==========================================
// 배선: 센서 TX → IO16(RX2) · 센서 RX → IO17(TX2) · 전원 3V3 (5V 금지) · GND.
// 센서가 없거나 응답하지 않으면 지문 기능만 끈다 — 금고는 센서 없이도 돈다.
// 지문은 LOCKED 상태에서만 읽는다. 일치하면 원격 UNLOCK 과 같은 전이(LOCKED → OPENING_WINDOW)만 하고,
// 솔레노이드는 건드리지 않는다. 등록·삭제는 USB 시리얼 명령(e·n·X — 개발용)과 금고 안 관리자 메뉴(6-1 — 키패드 * 2초 → 관리자 비번 → 1 등록 · 2 번호로 지우기)로 한다.
// 밖으로 내보내는 것은 지문 번호(id)와 신뢰도(confidence)뿐 — 템플릿은 센서 안 플래시에만 있다.
// 틀린 횟수 — 구조안 «입력 실패» 의 «지문 실패» `채택(안)` (사용자 2026-11-10) 그대로: 키패드와 따로 세고, 5번 틀릴 때마다 알리며 제한한다
//   5회 30초 · 10회 1분 · 15회 지문 봉인. 봉인 중에는 키패드·디스코드로만 연다 (그렇게 열면 봉인이 풀린다).
//   금고가 열리면(어느 방법이든) 틀린 횟수·제한·봉인은 0 이 된다. 횟수·제한·봉인은 NVS 에 둬 재부팅해도 이어진다 (키패드와 같은 이유).
//   (2026-11-27 까지는 «연속 5회 → 30초» 하나뿐이었다 — 11-14 설계가 첫 단계만 옮겨 적은 것을 사용자 2026-11-28 «지문은 계획대로» 로 바로잡음)
const uint32_t      FP_BAUD            = 57600;  // AS608 기본 속도
const unsigned long FP_POLL_MS         = 200;    // 센서를 부르는 간격
const uint8_t       FP_FAIL_STEP       = 5;      // 이만큼 틀릴 때마다 알리고 제한
const uint8_t       FP_SEAL_AT         = 15;     // 이 횟수에서 지문 봉인
const unsigned long FP_STEP_TIMEOUT_MS = 15000;  // 등록 단계마다 기다리는 한도
// 인식 마진 — «찍히는데 안 맞는» 일을 줄이는 손잡이 둘. 보드 앞에서 키로 바꿔 가며 재고 고른다 (구조안 «D3 인식 마진»)
const uint8_t       FP_SECURITY_LEVEL  = 3;          // 센서 보안 단계 1~5 — 낮출수록 등록한 손가락이 안 맞는 일은 줄고 남이 맞는 일은 는다 (센서 기본 3)
const uint8_t       FP_RETRY_FRAMES    = 3;          // 한 번 대는 동안 사진을 다시 찍어 검색하는 최대 횟수 (1 = 다시 안 찍음 = 마진 없음). 불일치는 터치당 한 번만 센다

Adafruit_Fingerprint finger(&Serial2);  // 코어가 이미 만든 Serial2 를 쓴다 (기본 핀 RX2=16 · TX2=17)
Preferences fpStore;                    // NVS 이름공간 "fp" — "next_id" = 다음에 매길 지문 번호 (없으면 1) · "fails" 틀린 횟수 · "lockms" 제한 길이 · "sealed" 봉인

bool fpAvailable = false;               // 센서가 응답했는가
bool fpWaitLift = false;                // 한 번 판정한 손가락이 떨어질 때까지 다시 판정하지 않는다
uint8_t fpFailCount = 0;                // 틀린 횟수 (금고가 열릴 때까지 쌓인다 — NVS "fails")
bool fpLockedOut = false;               // 5·10회째라 읽기를 멈춘 중
bool fpSealed = false;                  // 15회째 지문 봉인 — 키패드·디스코드로 열면 풀림 (NVS "sealed")
unsigned long fpLockoutUntil = 0;
unsigned long fpLastPoll = 0;
uint16_t fpNextId = 1;
uint8_t fpRetryFrames = FP_RETRY_FRAMES;  // 지금 쓰는 값 — 시리얼 t 로 바꾼다 (다음 부팅 때는 위 상수로 돌아간다)
uint8_t fpTries = 0;                    // 이번 터치에서 처리한 사진 수
bool fpSawNoMatch = false;              // 이번 터치에서 «못 찾음» 이 있었다
bool fpSawSearchErr = false;            // 이번 터치에서 검색 통신 오류가 있었다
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
};
FpStats fpStats = {0, 0, 0, 0, 0, 0, 0, 0xFFFF, 0};

enum FpEnrollStage { FP_ENROLL_IDLE, FP_ENROLL_WAIT1, FP_ENROLL_LIFT, FP_ENROLL_WAIT2 };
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

void fpInit() {
    fpStore.begin("fp", false);
    fpNextId = fpStore.getUShort("next_id", 1);
    fpFailCount = fpStore.getUChar("fails", 0);
    fpSealed = fpStore.getBool("sealed", false);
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

        // 센서 보안 단계를 상수에 맞춘다 — 다르면 쓰고 다시 읽어, 센서가 받았는지 로그로 남긴다
        if (gp == FINGERPRINT_OK && finger.security_level != FP_SECURITY_LEVEL) {
            uint16_t before = finger.security_level;
            uint8_t sr = finger.setSecurityLevel(FP_SECURITY_LEVEL);
            finger.getParameters();
            Serial.printf("[FP] 보안 단계 %u → %u 요청 (쓰기 응답 코드 %u, 센서가 답한 값 %u)\n",
                          before, FP_SECURITY_LEVEL, sr, finger.security_level);
        }
        Serial.printf("[FP] 설정: 보안 단계 %u · 터치당 시도 %u회\n", finger.security_level, fpRetryFrames);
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
    fpStats = {0, 0, 0, 0, 0, 0, 0, 0xFFFF, 0};
}

// 한 번 대는 동안의 판정을 마무리한다 — 시도를 다 썼거나(손가락은 아직 센서 위), 시도 도중 손가락이 떨어졌을 때(fingerStillOn=false).
// «못 찾음» 이 한 번이라도 있었으면 불일치 1회로 센다 (R4). 특징을 못 뽑았거나 통신 오류만 있었으면 횟수에 안 넣는다
void fpTouchFinish(bool fingerStillOn) {
    fpStats.touches++;
    if (fpSawNoMatch) {
        fpStats.mismatched++;
        char detail[32];
        if (fpFailCount < 255) fpFailCount++;
        fpStore.putUChar("fails", fpFailCount);
        snprintf(detail, sizeof(detail), "fail=%u", fpFailCount);
        Serial.printf("[FP] 불일치 (%u회째 — %u회마다 제한 · %u회 봉인)\n", fpFailCount, FP_FAIL_STEP, FP_SEAL_AT);
        publishEvent("FP_NOMATCH", detail);   // 채널 카드는 안 띄운다 — 리스너가 기록만 (알림은 아래 5회마다)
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
            char note[17];
            snprintf(note, sizeof(note), "FP LOCKED %lus", lock / 1000);
            lcdNote(note, lock);
            notifyLock();
            publishEvent("FP_LOCKOUT", detail);
        } else {
            lcdNote("FINGER NO MATCH");
            notifyFail();
        }
    } else if (fpSawSearchErr) {
        fpStats.searchErr++;
    } else {
        fpStats.featFail++;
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
                publishEvent("FP_SENSOR_BACK", "reprobe=ok");
                lcdNote("FP SENSOR OK");
            }
        }
        return;
    }
    if (fpEnrollStage != FP_ENROLL_IDLE || currentState != STATE_LOCKED) {   // 읽을 때가 아니면 터치 도중 상태도 비운다
        fpTries = 0;
        fpSawNoMatch = false;
        fpSawSearchErr = false;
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
    if (fpSealed) {                        // 봉인 중 — 판정하지 않고, 손가락을 대면 «봉인» 만 보여 준다 (횟수에도 안 넣는다)
        if (p == FINGERPRINT_NOFINGER) {
            fpWaitLift = false;
        } else if (p == FINGERPRINT_OK && !fpWaitLift) {
            Serial.println("[FP] 지문 봉인 중 — 키패드·디스코드로 열면 풀립니다");
            lcdNote("FP SEALED");
            notifyLock();
            fpWaitLift = true;
        }
        return;
    }
    if (fpWaitLift) {                      // 판정한 손가락이 떨어질 때까지는 다시 판정하지 않는다
        if (p == FINGERPRINT_NOFINGER) fpWaitLift = false;
        return;
    }
    if (p == FINGERPRINT_NOFINGER) {       // 손가락이 없다 — 시도 도중이었다면 그 터치를 여기서 마무리한다
        if (fpTries > 0) fpTouchFinish(false);
        return;
    }
    if (p != FINGERPRINT_OK) return;       // 읽기 실패 — 로그 없이 돌아간다

    fpTries++;
    if (finger.image2Tz(1) != FINGERPRINT_OK) {   // 덜 댄 경우 — 불일치로 세지 않는다. 시도가 남았으면 다음 사진을 본다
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
        char note[17];
        snprintf(note, sizeof(note), "FINGER OK #%u", finger.fingerID);
        lcdNote(note);
        notifyOk();
        publishEvent("FP_MATCH", detail);
        changeState(STATE_OPENING_WINDOW, "FINGERPRINT_VERIFIED");
        tempPullNow("지문");   // ⚠ 임시 ③ — 뚜껑 스위치 없이 바로 솔레노이드 (TEMP_LOCK_NO_LID 일 때만)
    } else if (p == FINGERPRINT_NOTFOUND) {
        fpSawNoMatch = true;
        if (fpTries >= fpRetryFrames) fpTouchFinish(true);
    } else {
        Serial.printf("[FP] 검색 실패 (코드 %u)\n", p);   // 센서 통신 오류 등 — 횟수에 넣지 않고 로그만
        fpSawSearchErr = true;
        if (fpTries >= fpRetryFrames) fpTouchFinish(true);
    }
}

// 금고가 열렸을 때 (6-1 pinOnSafeOpened 가 부른다) — 틀린 횟수·제한·봉인을 지운다.
// 봉인 중에는 지문으로 못 여니, 여기 오는 것은 키패드·디스코드(또는 개발용 시리얼)로 연 때다 — 구조안대로 지문 봉인이 풀린다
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

// 관리자 메뉴 2 — 지문 한 개 지우기. 이벤트는 구조안 «서버↔금고 지문 메시지 규격» 의 FP_DELETED (원래 비어 있던 번호도 센서가 OK 면 지운 것으로 본다).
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
    Serial.printf("[FP 통계] 터치 %lu · 일치 %lu (그중 다시 찍어서 %lu) · 불일치 %lu · 특징 추출 실패 %lu · 검색 오류 %lu · 일치율 %lu%% (첫 사진만이면 %lu%%)",
                  fpStats.touches, fpStats.matched, fpStats.matchedRetry, fpStats.mismatched,
                  fpStats.featFail, fpStats.searchErr,
                  fpStats.matched * 100UL / fpStats.touches, firstOnly * 100UL / fpStats.touches);
    if (fpStats.matched > 0) {
        Serial.printf(" · 신뢰도 최소 %u 평균 %lu 최대 %u", fpStats.confMin, fpStats.confSum / fpStats.matched, fpStats.confMax);
    }
    Serial.printf(" · 보안 단계 %u · 터치당 시도 %u회\n", finger.security_level, fpRetryFrames);
}

// 시리얼 '1'~'5' — 센서 보안 단계를 바꾼다. 쓴 뒤 다시 읽어 센서가 받았는지 보인다 (다음 부팅 때는 상수 FP_SECURITY_LEVEL 로 되돌린다)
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

// ==========================================
// 6-1. 키패드 (4×4) · 비밀번호 열기
// ==========================================
// 스캔 = 시험 스케치 v2.8 그대로 (16키 실물 확인 2026-11-27): 행(1~4번 선) = 입력 풀업, 열(5~8번 선) = 한 줄씩 LOW, 30ms 흔들림 거르기.
// 비밀번호 — 구조안 «사용자 관리» 결정(해시로만 저장 · 등급 A 관리자 / U 사용자 · ⓔ 로컬 관리자 0000)과 «입력 실패» 결정을 따른다:
//  - 계정 = 0번 로컬 관리자(등급 A · 지울 수 없고 비번만 바꾼다) + 1~PIN_USER_MAX 번 사용자 비번(등급 U).
//    NVS 이름공간 "pin" 의 키 acc0~ 에 계정마다 PBKDF2-HMAC-SHA256(비번, 계정마다 무작위 소금값)만 둔다. 비번·누른 숫자는 시리얼에도 찍지 않는다(자릿수만).
//  - 첫 부팅(관리자 계정이 없을 때) 관리자를 출고 비번 0000 으로 만든다 (사용자 2026-11-27 «넣고 어드민 계정히나 만들어둬» · 구조안 ⓔ).
//    출고 비번인 동안 관리자 비번으로는 금고가 열리지 않는다 — 0000 은 누구나 아는 값이라서 (구조안 ⓔ «첫 로그인 때 반드시 바꾸게 한다»).
//  - 키패드 열기 = 사용자 비번 또는 바꾼 관리자 비번. 열 수 있는 비번이 하나도 없으면 꺼져 있다 (LCD «NO PIN: HOLD *»).
//  - 비번·지문 등록·지우기는 금고 안 관리자 메뉴(* 2초 → 관리자 비번 → 번호 메뉴 — 아래 «관리자 메뉴» 주석)에서 한다 (사용자 2026-11-27
//    «원격지문 등록은 보류하고 일단 임베디드 하드웨어 안에서 가능하게끔 만들고 나중에 추가 하는걸로»). 디스코드에서 시작하는 등록은 아직 없다.
//    USB 시리얼 k = 사용자 비번 추가(숫자는 키패드로 두 번) · K = 출고 상태로(사용자 비번 전부 지움 · 관리자 0000) — 둘 다 개발용.
//  - 잠김 상태에서만 받는다: 숫자 → # 확인 · * 지움(2초 누르면 관리자 메뉴) · 손을 떼고 PIN_ENTRY_IDLE_MS 지나면 지움. A~D 는 아직 기능 없음.
//  - 틀린 횟수 제한: 5·10회 5분 · 15회 30분 · 20·25회 5분 · 30회 봉인. 횟수·제한·봉인은 NVS 에 둬 재부팅해도 이어진다.
//    봉인은 디스코드 원격 열기로만 풀린다. 금고가 열리면(어느 방법이든) 키패드·지문 틀린 횟수는 0 이 된다.
//  - 틀릴 때마다 디스코드로 알리는 것(구조안 결정)은 아직 없다 — 리스너가 모르는 이벤트 이름을 보내면 금고 상태로 잘못 읽어서, 서버 쪽을 먼저 고쳐야 한다.
//  - 자릿수 4~8 · 입력 대기 10초 · 등록 단계 30초는 사용자 2026-11-27 «이렇게 일단 설정하고 실제 테스트나 최종 시연전 팀안에서 시연에서 확인 하면 좋을듯함»
//    — 값은 그대로 두고 최종 시연 전 팀 안에서 확인한다.
const char KEYPAD_MAP[4][4] = {{'1', '2', '3', 'A'}, {'4', '5', '6', 'B'}, {'7', '8', '9', 'C'}, {'*', '0', '#', 'D'}};
const unsigned long KEY_DEBOUNCE_MS   = 30;     // 시험 스케치와 같은 값
const unsigned long KEY_SETTLE_US     = 50;     // 열을 내린 뒤 행을 읽기까지 기다림 — 2026-11-28 10 → 50µs (keypadScan 주석)
const unsigned long KEY_SHORT_MS      = 80;     // 이보다 짧게 눌렸다 떨어진 키는 기록한다 (유령 키 의심 — 사람 손은 보통 이보다 길다, 에이전트 판단)
const uint8_t       PIN_MIN_LEN       = 4;      // 임시값 — 최종 시연 전 팀 안에서 확인 (구조안에 자릿수 결정 없음)
const uint8_t       PIN_MAX_LEN       = 8;      // 임시값 — 최종 시연 전 팀 안에서 확인
const unsigned long PIN_ENTRY_IDLE_MS = 10000;  // 임시값 — 치다 만 숫자를 지우는 시간 (최종 시연 전 팀 안에서 확인)
const unsigned long PIN_SETUP_STEP_MS = 30000;  // 임시값 — 등록·관리자 메뉴 단계마다 키를 기다리는 시간 (최종 시연 전 팀 안에서 확인)
const unsigned long ADMIN_HOLD_MS     = 2000;   // 임시값 — * 를 이만큼 누르고 있으면 관리자 비번 입력으로 (최종 시연 전 팀 안에서 확인)
const uint32_t      PIN_KDF_ROUNDS    = 2000;   // 임시값 — 보드에서 «확인 N ms» 기록을 보고 고른다 (구조안: 느린 해시로 대입을 늦출 뿐, 막지는 못함)
const uint8_t       PIN_SEAL_AT       = 30;     // 이 횟수에서 봉인 (구조안 «입력 실패»)
const char          PIN_FACTORY[]     = "0000"; // 출고 관리자 비번 (구조안 ⓔ · 사용자 지시 2026-11-27) — 이것도 해시로만 저장된다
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
    KM_BATT           // 새 배터리로 바꿨나 확인 (# = 예 · * = 돌아가기)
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
}

void keypadInit() {
    for (int r = 0; r < 4; r++) pinMode(KEYPAD_ROW_PINS[r], INPUT_PULLUP);
    for (int c = 0; c < 4; c++) pinMode(KEYPAD_COL_PINS[c], INPUT);
    pinLoad();
}

static void pinFail() {
    pinFails++;
    pinStore.putUShort("fails", pinFails);
    if (pinFails >= PIN_SEAL_AT) {
        pinSealed = true;
        pinStore.putBool("sealed", true);
        Serial.printf("[키패드] 비밀번호 틀림 %u회 — 키패드 봉인 (디스코드 원격 열기로만 풀림)\n", pinFails);
        lcdNote("KEYPAD SEALED", 5000);
        notifyLock();
        return;
    }
    unsigned long lock = pinLockoutFor(pinFails);
    if (lock > 0) {
        pinLocked = true;
        pinLockUntil = millis() + lock;
        pinStore.putUInt("lockms", lock);
        Serial.printf("[키패드] 비밀번호 틀림 %u회 — %lu분 동안 입력 제한\n", pinFails, lock / 60000UL);
        notifyLock();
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
    Serial.println("[관리자] 관리자 메뉴 — 1 지문 등록 · 2 지문 지우기 · 3 사용자 비번 추가 · 4 사용자 비번 지우기 · 0 관리자 비번 바꾸기 · * 나가기");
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
const bool TEMP_PIN_1234 = true;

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
//   ④ (같은 날, 사용자 «지금 스위치를 건들었는데 … 무단접근 처리 되어버렸다») 잠김 중 스위치가 풀려도 강제 개방 경보로 보지 않는다 (lidPoll).
//   ⑤ (같은 날, 사용자 «완전히 하이박스 걸쇠까지 걸리면 다시 솔레노이드가 살짝눌릴가능성이 있는데 …») ② 에서 걸쇠가 «들어감» 인 채
//      TEMP_OT_HELD_MS 넘게 그대로면 닫혀 눌린 것으로 보고 잠근다 (사유 TEMP_LATCH_HELD — ② 의 TEMP_LATCH_CLOSED 와 가르려고).
//   ⚠ 남는 빈틈: 열고 나서 뚜껑을 아예 안 열었거나, 솔레노이드가 켜진 2.5초 안에 열었다 닫았으면(혀가 들어가 있어 받이를 안 탄다)
//      걸쇠가 계속 «나옴» 이라 열림에 머문다 (뚜껑 스위치 없이는 «안 열었음·이미 닫음» 과 «열어 둔 채» 를 가를 수 없다).
//      그때는 # 2초(①)로 잠근다 — 디스코드 버튼 카드는 열림 동안 안 뜬다.
//   ⑥ (같은 날, 사용자 «오픈인데 그냥 열었다 닫았던것 같은데 살짝만 걸쳐노 눌림으로 판정해서 꼬였나») 13:48 열림이 잠김으로 안 갔다.
//      그 뒤 금고가 보낸 원본 값은 걸쇠 0(나옴)·뚜껑 스위치 1 — 눌린 채가 아니라, 닫을 때의 눌림을 못 본 것이다. 열림 직후 안 보는
//      시간이 1.5초라 그 사이에 닫으면 놓쳤다 → 0.3초로 줄였다 (솔레노이드를 끄면 혀는 0.1초 안쪽에 튀어나온다고 보고 — 에이전트 판단).
const unsigned long TEMP_LOCK_HOLD_MS  = 2000;   // # 누르고 있는 시간 (관리자 * 길게와 같은 값)
const unsigned long TEMP_OT_SETTLE_MS  = 300;    // 열림이 된 뒤 OT 를 안 보는 시간 (임시값 — 에이전트 판단 · ⑥ 에서 1.5초 → 0.3초)
const unsigned long TEMP_OT_HELD_MS    = 2000;   // ⑤ 걸쇠가 «들어감» 인 채 이만큼 그대로면 닫혀 눌린 것으로 본다 (임시값 — 에이전트 판단:
                                                 //   닫을 때 혀가 받이를 타고 넘는 순간은 이보다 훨씬 짧다)

// ⚠ 임시 ③ — 열림 대기(OPENING_WINDOW)에 막 들어왔으면 곧바로 당긴 것으로 쳐서 솔레노이드 → 열림
void tempPullNow(const char* via) {
    if (!TEMP_LOCK_NO_LID || currentState != STATE_OPENING_WINDOW) return;
    Serial.printf("[임시] ⚠ %s 인증 — 뚜껑 스위치 없이 곧바로 당긴 것으로 쳐서 솔레노이드를 켭니다 (TEMP_LOCK_NO_LID)\n", via);
    lidClosedSince = 0;
    solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 loop() 의 상태 머신 · 안전 상한)
    changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
}

static bool tempPin1234Typed() {
    return TEMP_PIN_1234 && keyLen == 4 && memcmp(keyBuf, "1234", 4) == 0;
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
    keyBufClear();
    if (who < 0 && !pinCanOpen()) {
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
        Serial.printf("[키패드] 비밀번호 일치 (%s · 확인 %lu ms)\n", who == 0 ? "관리자" : "사용자 비번", ms);
        lcdNote("PIN OK");
        notifyOk();
        changeState(STATE_OPENING_WINDOW, "KEYPAD_VERIFIED");
        tempPullNow("사용자 비번");   // ⚠ 임시 ③
    } else {
        pinFail();
    }
}

// ---------- 금고 안 관리자 메뉴 (키패드·LCD 만으로 — 사용자 2026-11-27 «일단 임베디드 하드웨어 안에서 가능하게끔») ----------
// 들어가기: 잠김 상태에서 * 를 ADMIN_HOLD_MS(2초) 누르고 있음 → LCD «ADMIN LOGIN» → 관리자 비번 + #
//   (독립형 키패드 도어락의 «* + 마스터 비번 + # → 번호 메뉴» 꼴 — 짧게 누른 * 는 지금처럼 «지움» 이라 길게로 갈랐다)
//   - 관리자 비번이 출고 비번(0000)이면 메뉴 대신 «CHANGE 0000 PIN» 화면으로 — 새 관리자 비번을 두 번 쳐야 메뉴가 열린다 (구조안 ⓔ «첫 로그인 때 반드시 바꾸게»)
//   - 틀린 관리자 비번은 키패드 틀린 횟수(5·10·15… 제한·봉인)에 그대로 센다. 사용자 비번을 댄 것은 세지 않고 «NOT ADMIN PIN» 만
//   - 입력 제한·봉인 중에는 안 열린다. 관리자 지문으로 들어가기는 없다 (지문 등급표 FP_ROW 를 아직 안 받는다 — 서버↔금고 지문 규격 단계)
// 메뉴 (LCD 1줄 «1FP+ 2FP- 5BAT *» · 2줄 «3PIN+ 4PIN- 0ADM»):
//   1 = 지문 등록 (6 의 fpEnrollStart — LCD 안내대로 같은 손가락 두 번, 끝나면 메뉴로) · 2 = 지문 지우기 (번호 + #)
//   3 = 사용자 비번 추가 (빈 칸에 두 번) · 4 = 사용자 비번 지우기 (번호 + #) · 0 = 관리자 비번 바꾸기 · * = 나가기
//   5 = 새 9V 배터리로 바꿈 (# 로 확인 → 6-2 의 배터리 누적을 0 으로 · BATT_REPLACED)
//   어느 단계든 * = 친 숫자 지움, 비었을 때 * = 한 단계 뒤로. 키를 PIN_SETUP_STEP_MS(30초) 안 누르면 닫힌다. 금고가 잠김에서 벗어나도 닫힌다.
// 메뉴 동작은 시리얼에 남긴다 (비번·숫자는 빼고). 서버 이벤트는 지문 등록·지우기(FP_ENROLLED · FP_DELETED)만 — 비번 계정 이벤트 이름은 아직 서버와 안 정했다.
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
        Serial.printf("[관리자] 지울 지문 번호(1~%u)를 치고 # (* = 돌아가기)\n", finger.capacity);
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
    if (!digit && k != '*' && k != '#') {
        Serial.printf("[키패드] '%c' 키 — 아직 기능 없음\n", k);
        return;
    }
    if (!pinCanOpen() && !TEMP_PIN_1234) {   // 임시 1234# 가 켜져 있으면 숫자를 받는다 (pinSubmit 이 가른다)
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
        if (k >= 0) netLossMute();   // 네트워크 끊김 소리만 멈춤 (키는 그대로 쓴다)
        // 키를 누르면 떠 있던 2줄 안내(«12V RESTORED» 등)를 내린다 — 안내가 2줄을 덮고 있으면 친 «*» 가 0.25초마다 다시 그리는 화면에서
        //   안내로 되덮여 «입력은 되는데 되돌아가는» 것처럼 보였다 (사용자 2026-11-28 «… 화면이 *이 뜨다가 다시 바뀌고 …»).
        //   이 키가 새 안내를 띄우면(«WRONG PIN» 등) 그것은 keypadOnKey 가 다시 건다.
        if (k >= 0) lcdNoteUntil = 0;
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
        }
    }
    fpOnSafeOpened(reason);   // 지문 틀린 횟수·제한·봉인도 0 (구조안 «입력 실패» — 어느 방법으로 열든, 봉인은 키패드·디스코드로 열 때)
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
            snprintf(out, len, "3PIN+ 4PIN- 0ADM");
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
        default:
            break;
    }
    if (currentState != STATE_LOCKED) return false;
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
    if (fpSealed) {   // 6 의 지문 봉인 — 키패드는 쓸 수 있으니 키패드 줄 뒤에 보인다
        snprintf(out, len, "FP SEALED");
        return true;
    }
    return false;
}

// ==========================================
// 6-2. 12V 감지 (IO36) · 9V 비상 동작
// ==========================================
// 감지 = 시험 스케치 v2.8 과 같다 — analogReadMilliVolts 8번 평균, 1500mV 를 넘으면 12V 있음 · 800mV 밑이면 없음 (그 사이는 앞 판정 유지).
//   10k/2.2k 분압이라 입력 전압 ≈ 읽은 값 × 5.55 (실측 2026-11-21: 2028~2045 mV ≈ 11.2V).
// 비상 동작 — 사용자 결정 2026-11-27 «감지는 모든 전장을 비활성화 하되 최소한의 전력으로만 이용되게 부저나 RGB 의 빨간색을 잠깐씩 울리고 켜지게 하는 방식으로»
//   · 구조안 «전원»(단전 때 솔레노이드는 포기하고 딥슬립, 통신은 «전원 끊김» 알릴 때만):
//   12V 가 «있다가» 끊기면(V12_LOSS_CONFIRM_MS 동안 계속 없음) → 솔레노이드·부저 끔 · LCD 백라이트·RGB 끔 → Wi-Fi 가 붙어 있으면
//   «전원 끊김»(POWER_LOST) 을 한 번 보냄 → Wi-Fi 끔 → 딥슬립. EMERGENCY_CHECK_MS 마다 깨어나 12V 를 보고, EMERGENCY_INDICATE_MS 마다
//   RGB 빨강을 잠깐 켜고 부저를 짧게 한 번 울린 뒤 다시 잔다. 깨어났을 때 12V 가 돌아와 있으면 정상 부팅으로 이어가고 «전원 돌아옴»(POWER_RESTORED) 을 한 번 보낸다
//   (detail «12V_BACK mv=<IO36 mV> slept_s=<비상 모드로 지낸 초>» — 비상 중이었다는 것·들어간 시각은 RTC 메모리에 둔다. 서버에 붙기 전이면 보관했다 보낸다).
//   ⚠ 깨는 주기·빨강·소리 길이는 사용자 2026-11-27 «적절히 임시로 설정 하고 테스트 안됨 필요 하다 라는 메시지남겨두면 됨» 에 따른 임시값이다
//     — 보드 시험 안 됨, 시험 필요 (9V 배터리를 끼운 12단계 · 깨어날 때마다 드는 전기는 «멀티미터만 쓴다» 측정으로 같이 본다).
//   - 부팅 때부터 12V 가 없으면(USB 만 꽂은 개발 중 · 배터리만으로 켬) 비상 모드에 들어가지 않는다 — USB 로 개발하는 동안 금고가 잠들어 버리지 않게 (에이전트 판단).
//   - 깨움 = 타이머(보장) + IO36 ext0(12V 가 돌아오면 바로 깨우려는 것). 분압 전압 약 2.0V 가 디지털 HIGH 보장 문턱(0.75×3.3V ≈ 2.5V) 아래라
//     ext0 는 안 깰 수 있다 — 그때는 타이머가 잡는다. 확실히 하려면 구조안 10단계대로 2.2k 자리를 2.2k+1k 로 (그러면 ADC 문턱도 다시 정해야 함).
//   - 잠든 동안에도 LCD·지문 센서·레벨 변환기는 5V·3.3V 줄에서 전기를 먹는다 (끊을 부하 스위치가 없다 — 구조안 미해결 그대로).
//   - 받는 쪽(서버·리스너)은 이 펌웨어 밖에서 POWER_LOST·POWER_RESTORED 두 이름·꼴로 만든다 (2026-11-27). 잠든 뒤에는 연결 유지 시간이 지나 OFFLINE(LWT)이 나간다.
//   - 전원이 완전히 끊기면(9V 도 없음) RTC 메모리가 지워져 돌아와도 POWER_RESTORED 는 안 나간다 — 그때는 비상 중이었는지 알 길이 없다.
//   - 전원이 처져서 재부팅됐는데(브라운아웃) 12V 가 없으면, Wi-Fi 를 다시 켜지 않고 바로 비상 모드로 잔다.
//     계기 = 사용자 실측 2026-11-28 «9볼트로는 부팅이 안되는것같다? 부팅 와이파이 커넥트 에서 다시 리셋인지 부팅으로 다시 바뀌면서 무한 로딩되는데?».
//     Wi-Fi 를 켜는 순간 전류가 크게 뛰는데, 9V 배터리 → 1N4007(약 0.8V 강하) → LM2596(입력 7V 이상) 길은 여유가 얇아 5V 가 처지는 것으로 본다
//     (원인은 추정이다 — 부팅 코드에 스스로 재부팅하는 곳이 없다는 것까지만 확인했고, 처지는 전압은 아직 재지 않았다).
//     막지 않으면 «부팅 → WIFI CONNECT → 재부팅» 을 끝없이 되풀이하며 배터리만 닳는다. 12V 가 돌아오면 POWER_RESTORED 에 cause=BROWNOUT 을 붙인다
//     — 이 길로 잠들었으면 POWER_LOST 는 못 나갔을 수 있고, 서버는 60초 끊김 경고로 먼저 안다.
//     USB 로 개발하다 이 판정에 걸려 잠들면 EN(리셋) 버튼을 누른다 — 전원 켬 재시작으로 잡혀 이 판정에 걸리지 않는다(기억값 — 보드에서 확인 안 함).
// 배터리 누적 — 사용자 2026-11-28 «얼마나 썻고 얼마정도 남았고 … 교체를 필수 적으로 해달라는 요청의 문구로»:
//   새 배터리를 넣은 뒤 비상 모드로 지낸 초를 NVS "power"/"batt_s" 에 더해 둔다. 12V 가 돌아와 POWER_RESTORED 를 보낼 때 한 번만 쓴다
//   (깨어날 때마다 쓰면 2초마다 플래시를 쓴다). POWER_LOST·POWER_RESTORED detail 에 «batt_s=<누적 초>» 를 붙이고,
//   mAh·남은 % 계산과 «바꿔 주세요» 판정은 리스너가 한다 (추정 값을 펌웨어를 다시 올리지 않고 고치려는 것).
//   새 배터리로 바꾸면 금고 안 관리자 메뉴 5 → # 로 0 으로 돌린다 (배터리가 금고 안에 있어 바꾸는 자리가 곧 금고 앞이다) → BATT_REPLACED.
const int      V12_PRESENT_MV = 1500;               // 시험 스케치와 같은 문턱
const int      V12_ABSENT_MV  = 800;
const float    V12_DIVIDER    = (10.0f + 2.2f) / 2.2f;
const unsigned long V12_POLL_MS          = 200;
const unsigned long V12_LOSS_CONFIRM_MS  = 1000;    // 임시값 — 이만큼 계속 없어야 끊김으로 본다 (순간 처짐 거르기)
// 비상 표시 값 — 임시값 · 보드 시험 안 됨 — 시험 필요 (에이전트 판단, 사용자 2026-11-27 «적절히 임시로»)
// 확인과 표시를 뗀다 — 2026-11-28 30초 한 가지 → 확인 2초 · 표시 5초 (사용자 «2초확인에 5초마다 알림으로 해 그렇게 하고 너무 늦거나
//   뭔가 불편하다 싶으면 한번 더 수정 하면 되고 30초에서 5초로 바꾸는건 백라이트 줄었으니까 주기를 빠르게 해도 될 듯 해서?»).
//   30초일 때는 12V 를 다시 꽂아도 다음 깸까지 최대 30초 기다렸다(IO36 으로 바로 깨는 길은 분압 2.0V 라 거의 안 듣는다 — 위 «깨움»).
//   한 번 깨는 데 드는 전기(부팅 0.3초 남짓 × 수십 mA — 기억값·미측정)는 2초 주기로도 평균 몇 mA 라, 잠든 동안 늘 흐르는 LCD·지문 센서 쪽
//   전류(9V 시험 평균 92mA)보다 작다고 본다(계산 — 미측정).
const unsigned long EMERGENCY_CHECK_MS    = 2000;   // 깨어나 12V 를 다시 보는 주기 — 12V 가 돌아오면 최대 이만큼 뒤에 정상 부팅
const unsigned long EMERGENCY_INDICATE_MS = 5000;   // 빨강·삑을 내는 주기 (확인만 하는 깸에는 내지 않는다)
const unsigned long EMERGENCY_RED_MS     = 150;     // 빨강을 켜 두는 시간 — 눈에 «깜빡» 으로 확실히 보이는 짧은 길이(0.1초 넘게)
const unsigned long EMERGENCY_BEEP_MS    = 50;      // 소리 길이 — 공진점 2.7kHz 짧은 «삑». 키 틱(15ms)보다 길고 성공 두 음보다 짧게
const unsigned long POWER_LOST_LINK_WAIT_MS = 8000; // 임시값 — Wi-Fi 는 붙어 있는데 서버 연결이 끊겨 있으면 다시 붙기를 기다리는 시간
const unsigned long POWER_LOST_ACK_WAIT_MS  = 3000; // 임시값 — 보낸 뒤 서버가 받았다는 답(PUBACK)을 기다리는 시간

RTC_DATA_ATTR uint32_t emergencyWakes = 0;          // 딥슬립을 지나도 남는다 — 비상 모드에서 몇 번 깨어났나 (돌아올 때 기록)
RTC_DATA_ATTR bool     emergencyActive = false;     // 비상 모드로 잠들었다 — 12V 가 돌아와 정상 부팅할 때 POWER_RESTORED 를 한 번 보내고 지운다
RTC_DATA_ATTR int64_t  emergencySinceS = 0;         // 비상 모드에 들어간 시스템 시각(초) — 딥슬립 동안에도 RTC 타이머로 이어진다 (내부 RC 라 몇 % 어긋날 수 있음)
RTC_DATA_ATTR bool     emergencyViaBrownout = false; // 전원이 처져 재부팅된 뒤 비상 모드로 잠들었다 (POWER_LOST 를 못 보냈을 수 있음)
RTC_DATA_ATTR int64_t  emergencyLastIndicateMs = 0; // 마지막으로 빨강·삑을 낸 시스템 시각(ms) — 딥슬립 동안에도 RTC 타이머로 이어진다
bool v12Present = false;

#include <sys/time.h>
// 시스템 시각(ms) — 딥슬립을 지나도 이어진다 (emergencySinceS 와 같은 시계)
static int64_t sysNowMs() {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

// 지난 표시에서 몇 ms 지났나 — 시계가 뒤로 갔으면(전원이 완전히 끊겼다 켜짐 등) 표시 차례로 본다
static int64_t emergencySinceIndicateMs() {
    int64_t d = sysNowMs() - emergencyLastIndicateMs;
    return d < 0 ? (int64_t)EMERGENCY_INDICATE_MS : d;
}
unsigned long v12LastPoll = 0, v12LowSince = 0;
volatile int mqttLastAckId = -1;                    // MQTT_EVENT_PUBLISHED 가 적는다 (전원 끊김 알림이 나갔는지 보려고)
Preferences powerStore;                             // NVS 이름공간 "power" — "batt_s" = 지금 배터리로 비상 모드에 있던 누적 초

uint32_t battUsedS() {
    powerStore.begin("power", true);
    uint32_t v = powerStore.getUInt("batt_s", 0);
    powerStore.end();
    return v;
}

static void battStore(uint32_t v) {
    powerStore.begin("power", false);
    powerStore.putUInt("batt_s", v);
    powerStore.end();
}

// 6-1 관리자 메뉴 5 → # — 새 배터리로 바꿨다
void battReplaced() {
    uint32_t before = battUsedS();
    battStore(0);
    char detail[32];
    snprintf(detail, sizeof(detail), "prev_s=%lu", (unsigned long)before);
    Serial.printf("[전원] 새 9V 배터리로 바꿈 — 누적 비상 시간 %lu초 → 0\n", (unsigned long)before);
    publishEvent("BATT_REPLACED", detail);
}
static void buildEventJson(char* out, size_t outLen, const char* state, const char* detail);

void v12AdcInit() {
    analogReadResolution(12);
    analogSetPinAttenuation(PIN_12V_SENSE, ADC_11db);
}

int read12mv() {
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(PIN_12V_SENSE);
    return (int)(sum / 8);
}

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

// 비상 표시 한 번 — RGB 빨강을 잠깐 켜고 부저를 짧게 한 번
void emergencyIndicate() {
    notifyInit();
    rgbWrite(255, 0, 0);
    ledcWriteTone(LEDC_CH_BUZZER, BUZZER_HZ);
    delay(EMERGENCY_BEEP_MS);
    buzzOff();
    if (EMERGENCY_RED_MS > EMERGENCY_BEEP_MS) delay(EMERGENCY_RED_MS - EMERGENCY_BEEP_MS);
    rgbWrite(0, 0, 0);
}

// 돌아오지 않는다 — 다음은 깨어나 setup() 부터.
// ext0 는 IO36 이 확실히 LOW(800mV 밑 — 디지털 LOW 보장 0.25×3.3V ≈ 0.8V 근처)일 때만 건다: 그 사이 값에서 걸면 잠들자마자 깨어나
// 빨강·소리를 쉬지 않고 되풀이할 수 있다 (12V 가 반쯤 처진 경우). 그때는 타이머로만 깬다
void enterEmergencySleep(int mv) {
    digitalWrite(PIN_SOLENOID, LOW);   // 잠든 동안은 게이트 10kΩ 풀다운이 잡는다
    // 다음 깸 = 확인 주기(2초), 다음 표시 차례가 그보다 먼저면 그때 — 표시가 5초 간격에서 밀리지 않게
    int64_t untilIndicate = (int64_t)EMERGENCY_INDICATE_MS - emergencySinceIndicateMs();
    uint64_t sleepMs = EMERGENCY_CHECK_MS;
    if (untilIndicate > 0 && untilIndicate < (int64_t)sleepMs) sleepMs = (uint64_t)untilIndicate;
    if (sleepMs < 200) sleepMs = 200;
    esp_sleep_enable_timer_wakeup(sleepMs * 1000ULL);
    if (mv < V12_ABSENT_MV) esp_sleep_enable_ext0_wakeup(GPIO_NUM_36, 1);
    Serial.flush();
    esp_deep_sleep_start();
}

// 정상 동작 중 12V 끊김을 확인했을 때 — 출력 끄기 → «전원 끊김» 한 번 → Wi-Fi 끄기 → 비상 표시 → 딥슬립
void powerLostShutdown(int mv) {
    Serial.printf("[전원] 12V 끊김 — IO36 %d mV(입력 약 %.1fV)가 %lu ms 동안 이어짐 · 비상 모드로 들어갑니다 (상태 %s)\n",
                  mv, mv * V12_DIVIDER / 1000.0f, V12_LOSS_CONFIRM_MS, stateCode(currentState));
    solenoidOff("12V 끊김");
    notifyAllOff();
    lcdEmergencyScreen();   // 상태 + 배터리 그림 · «OFFLINE: NO 12V» 를 쓰고 백라이트 끔

    const char* result = "안 보냄 — Wi-Fi 안 붙어 있음";
    if (WiFi.status() == WL_CONNECTED) {
        unsigned long t0 = millis();
        while (!mqttConnected && millis() - t0 < POWER_LOST_LINK_WAIT_MS) delay(50);
        result = "못 보냄 — 서버 연결 안 됨";
        if (mqttConnected && mqttClient != NULL) {
            char detail[48], json[256];
            snprintf(detail, sizeof(detail), "12V_LOST mv=%d batt_s=%lu", mv, (unsigned long)battUsedS());
            buildEventJson(json, sizeof(json), "POWER_LOST", detail);
            int id = esp_mqtt_client_publish(mqttClient, TOPIC_EVENT, json, 0, 1, 0);
            result = "못 보냄 — 발행 실패";
            if (id >= 0) {
                unsigned long t1 = millis();
                while (mqttLastAckId != id && millis() - t1 < POWER_LOST_ACK_WAIT_MS) delay(20);
                result = (mqttLastAckId == id) ? "보냄 (서버 받음 확인)" : "보냈으나 서버 받음 확인 못 함";
            }
        }
    }
    Serial.printf("[전원] «전원 끊김»(POWER_LOST) 알림 %s · %lu초마다 깨어나 12V 를 보고, %lu초마다 빨강 %lu ms·소리 %lu ms 로 알립니다\n",
                  result, EMERGENCY_CHECK_MS / 1000, EMERGENCY_INDICATE_MS / 1000, EMERGENCY_RED_MS, EMERGENCY_BEEP_MS);
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    emergencyWakes = 0;
    emergencyActive = true;
    emergencyViaBrownout = false;
    emergencySinceS = (int64_t)time(nullptr);
    emergencyIndicate();
    emergencyLastIndicateMs = sysNowMs();
    enterEmergencySleep(mv);
}

// loop() 에서 부른다 — 12V 가 들어오고 끊기는 것만 기록 (아무 일 없는 주기 출력은 없다)
void v12Poll() {
    unsigned long now = millis();
    if (now - v12LastPoll < V12_POLL_MS) return;
    v12LastPoll = now;
    int mv = read12mv();
    if (mv >= V12_PRESENT_MV) {
        if (!v12Present) {
            v12Present = true;
            Serial.printf("[전원] 12V 들어옴 — IO36 %d mV(입력 약 %.1fV) · LCD 배터리 그림 내림 · «12V RESTORED» 5초\n", mv, mv * V12_DIVIDER / 1000.0f);
            lcdNote("12V RESTORED", 5000);
        }
        v12LowSince = 0;
        return;
    }
    if (mv >= V12_ABSENT_MV || !v12Present) {    // 그 사이 값은 앞 판정 유지 · 처음부터 없으면 비상 모드 아님
        v12LowSince = 0;
        return;
    }
    if (solenoidOnAt != 0) return;               // 통전하는 동안의 순간 처짐은 세지 않는다 (끝나면 다시 본다)
    if (v12LowSince == 0) {
        v12LowSince = now ? now : 1;
        return;
    }
    if (now - v12LowSince >= V12_LOSS_CONFIRM_MS) powerLostShutdown(mv);
}

// ==========================================
// 7. 명령 무결성 검증 및 실행 파이프라인
// ==========================================
void processIncomingCommand(const char* jsonStr) {
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, jsonStr);
    if (error) {
        Serial.printf("[보안 실패] JSON 파싱 오류: %s\n", error.c_str());
        return;
    }

    const char* cmd       = doc["cmd"];
    const char* device    = doc["device"];
    long        timestamp = doc["timestamp"] | 0L;
    const char* nonce     = doc["nonce"];
    const char* sig       = doc["sig"];
    const char* source    = doc["source"] | "unknown";

    if (!cmd || !device || !nonce || !sig || timestamp == 0) {
        Serial.println("[보안 거부] 필수 보안 필드 누락 (cmd, device, timestamp, nonce, sig)");
        return;
    }

    // 1단계 검증: 대상 기기 DSN 확인
    if (strcmp(device, DEVICE_DSN) != 0) {
        Serial.printf("[보안 거부] 타 기기 명령 무시 (수신 DSN: %s, 본 기기: %s)\n", device, DEVICE_DSN);
        return;
    }

    // 2단계 검증: 타임스탬프 10초 유효시간 검증 (NTP 동기화 기준)
    // 시간이 안 맞춰진 동안에는 리플레이를 가려낼 수 없으므로 원격 명령을 받지 않는다
    // (예전에는 이때 검사를 건너뛰고 통과시켰다). 로컬 동작(시리얼·지문 등)은 이것과 무관하다.
    time_t now = time(nullptr);
    if (now <= 1700000000) {
        Serial.println("[보안 거부] NTP 시간 미동기화 상태 — 타임스탬프를 검증할 수 없어 원격 명령을 거부합니다");
        return;
    }
    long diff = labs((long)now - timestamp);
    if (diff > 10) {
        Serial.printf("[보안 거부] 타임스탬프 유효시간(10초) 초과! (오차: %ld초, 리플레이 공격 의심)\n", diff);
        return;
    }
    Serial.printf("[보안 통과 1/3] 타임스탬프 유효 확인 (오차: %ld초)\n", diff);

    // 3단계 검증: 논스(Nonce) 중복 검사 (리플레이 방어)
    if (isNonceReused(nonce)) {
        Serial.printf("[보안 거부] 중복된 논스(Nonce: %s) 감지! (리플레이 공격 차단)\n", nonce);
        return;
    }
    Serial.printf("[보안 통과 2/3] 논스 유일성 검증 완료 (Nonce: %s)\n", nonce);

    // 4단계 검증: HMAC-SHA256 디지털 서명 검증
    if (!verifyHmacSha256(cmd, timestamp, nonce, sig)) {
        Serial.println("[보안 거부] ★ HMAC-SHA256 디지털 서명 불일치! (명령 위조 차단)");
        return;
    }
    Serial.println("[보안 통과 3/3] ★ HMAC-SHA256 디지털 서명 무결성 검증 완료!");
    rememberNonce(nonce);

    // 모든 보안 검증 통과 -> FSM 상태 전이
    Serial.printf("[명령 집행] 유효 명령 '%s' (발신원: %s) 집행 시작\n", cmd, source);

    if (strcmp(cmd, "UNLOCK") == 0) {
        if (currentState == STATE_LOCKED) {
            changeState(STATE_OPENING_WINDOW, "REMOTE_VERIFIED_UNLOCK");
            tempPullNow("디스코드 원격");   // ⚠ 임시 ③ — 뚜껑 스위치 없이 바로 솔레노이드 (TEMP_LOCK_NO_LID 일 때만)
        } else {
            Serial.println("[안내] 이미 열림 유예 또는 작업 진행 중 상태입니다.");
        }
    } else if (strcmp(cmd, "SEAL") == 0) {
        changeState(STATE_LOCKED, "REMOTE_FORCE_SEAL");   // 통전 중이었으면 changeState 가 끈다
    } else if (strcmp(cmd, "STATUS") == 0) {
        // 상태 조회: 지금 상태 코드를 그대로 보낸다 (detail 로 조회 응답임을 표시)
        publishEvent(stateCode(currentState), "STATUS_QUERY");
    }
}

// ==========================================
// 8. setup() 및 loop()
// ==========================================
void setup() {
    // 출력은 맨 먼저 LOW — 게이트 10kΩ 풀다운이 이미 잡고 있지만 한 번 더 (부팅 순간 솔레노이드가 열리지 않게)
    pinMode(PIN_SOLENOID, OUTPUT);
    digitalWrite(PIN_SOLENOID, LOW);
    logInit();   // 시리얼 줄을 서버로 보낼 칸 — 이 뒤로 찍는 줄부터 담긴다
    pinMode(PIN_BUZZER, OUTPUT);
    digitalWrite(PIN_BUZZER, LOW);
    pinMode(PIN_OT, INPUT);   // 외부 10kΩ 풀업

    // [9V 비상 모드] 딥슬립에서 깨어났으면 12V 부터 본다 — 아직 없으면 Wi-Fi·LCD·지문을 켜지 않고 표시만 한 뒤 다시 잔다
    v12AdcInit();
    esp_sleep_wakeup_cause_t wake = esp_sleep_get_wakeup_cause();
    bool wokeFromEmergency = (wake == ESP_SLEEP_WAKEUP_TIMER || wake == ESP_SLEEP_WAKEUP_EXT0);
    int bootMv = read12mv();
    if (wokeFromEmergency && bootMv < V12_PRESENT_MV) {
        emergencyWakes++;
        if (emergencySinceIndicateMs() >= (int64_t)EMERGENCY_INDICATE_MS - 100) {   // 0.1초 여유 — 타이머 오차로 한 차례 건너뛰지 않게
            emergencyIndicate();
            emergencyLastIndicateMs = sysNowMs();
        }
        enterEmergencySleep(bootMv);   // 확인만 하는 깸은 빨강·삑 없이 곧바로 다시 잔다
    }

    // [9V 비상 모드] 전원이 처져 재부팅됐는데(브라운아웃) 12V 가 없다 — 배터리로는 Wi-Fi 를 못 켜는 것이다.
    //   Wi-Fi 를 다시 켜면 또 처져 재부팅을 되풀이하므로 켜지 않고 비상 모드로 잔다 (6-2 절 «브라운아웃»).
    //   이미 비상 모드였으면(RTC 메모리가 남아 있으면) 들어간 시각은 그대로 둔다
    esp_reset_reason_t bootReset = esp_reset_reason();
    if (bootReset == ESP_RST_BROWNOUT && bootMv < V12_PRESENT_MV) {
        if (!emergencyActive) {
            emergencyWakes = 0;
            emergencySinceS = (int64_t)time(nullptr);
        }
        emergencyActive = true;
        emergencyViaBrownout = true;
        // 여기서는 빨강·삑을 내지 않고 곧바로 잔다 (2026-11-28 — 사용자 «굉음 내길래 부저 뽑고 12v 전원 꼽음»).
        //   약해진 배터리에서는 삑·빨강이 먹는 전류로 다시 처져 «재부팅 → 삑 → 재부팅» 이 1초에 몇 번씩 되풀이돼 굉음이 났고,
        //   비상 잠에도 못 들어 12V 가 돌아와도 POWER_RESTORED 가 안 나갔다(16:20~16:24 서버 기록). 표시는 다음 표시 차례
        //   (EMERGENCY_INDICATE_MS 뒤, 위 wokeFromEmergency 길)에 한다 — 그때 또 처지면 이 길로 와서 소리 없이 다시 자고, 표시 차례가
        //   다시 그만큼 밀린다(삑 때문에 처지는 배터리에서 2초마다 «재부팅 → 삑» 을 되풀이하지 않게 — 에이전트 판단).
        emergencyLastIndicateMs = sysNowMs();
        Serial.println("[전원] 처져서 재부팅됨 — 표시 없이 바로 비상 잠 (표시는 다음 표시 차례)");
        // LCD 비상 화면만은 여기서 쓴다 (2026-11-28 — 9V 시험 두 번이 다 이 길이었다). 백라이트를 끈 채 I2C 로 몇 바이트 쓰는 것이라
        //   삑·빨강보다 전류가 훨씬 작다고 본다(에이전트 판단 — 재지 않음). 재부팅으로 상태가 사라졌으니 평소 부팅과 같은 규칙으로 쓴다:
        //   저장된 강제 개방 경보가 있으면 경보, 없으면 잠김.
        lcdBlBit = 0;
        lcdInit();
        alarmStore.begin("safe", true);
        currentState = alarmStore.getBool("alarm", false) ? STATE_FORCED_ENTRY : STATE_LOCKED;
        alarmStore.end();
        lcdEmergencyScreen();
        enterEmergencySleep(bootMv);
    }

    // 비상 모드에서 12V 가 돌아왔다 — 지낸 시간은 RTC 가 이어 센 시스템 시각의 차 (모르면 0)
    bool powerRestored = wokeFromEmergency && emergencyActive;
    bool restoredViaBrownout = powerRestored && emergencyViaBrownout;
    long sleptS = 0;
    if (powerRestored) {
        int64_t d = (int64_t)time(nullptr) - emergencySinceS;
        if (d > 0 && d < 400LL * 24 * 3600) sleptS = (long)d;
    }
    emergencyActive = false;
    emergencyViaBrownout = false;

    Serial.begin(115200);
    delay(1000);
    // 직전 재시작 이유 — 브라운아웃(전원 처짐)이 찍히면 전원 길을 먼저 본다
    Serial.printf("\n[부팅] 재시작 이유 = %s (esp_reset_reason %d)\n",
                  bootReset == ESP_RST_POWERON   ? "전원 켬·EN 버튼" :
                  bootReset == ESP_RST_BROWNOUT  ? "브라운아웃 — 전원이 처짐" :
                  bootReset == ESP_RST_DEEPSLEEP ? "딥슬립에서 깸" :
                  bootReset == ESP_RST_SW        ? "펌웨어가 재부팅함" :
                  bootReset == ESP_RST_PANIC     ? "오류로 멈춤(패닉)" :
                  (bootReset == ESP_RST_INT_WDT || bootReset == ESP_RST_TASK_WDT || bootReset == ESP_RST_WDT) ? "워치독" : "그 밖",
                  (int)bootReset);
    if (wokeFromEmergency) {
        Serial.printf("\n[전원] 비상 모드에서 %lu번 깨어난 뒤 12V 가 돌아와 정상 부팅합니다 (IO36 %d mV · 깨움 %s · 비상 모드 약 %ld초%s)\n",
                      (unsigned long)emergencyWakes, bootMv, wake == ESP_SLEEP_WAKEUP_EXT0 ? "IO36" : "타이머", sleptS,
                      powerRestored ? "" : " — 비상 진입 기록 없음, 전원 돌아옴 알림 안 보냄");
        emergencyWakes = 0;
    }

    // [하드웨어 식별] eFuse 공장 MAC 읽기 및 DSN / 동적 KDF 서명키 초기화
    initDeviceIdentity();

    Serial.println("\n==================================================");
    Serial.println("  스마트 금고 (SSPI) ESP32 Firmware - BigShort");
    Serial.println("  External WSS Gateway Failover & Dual Security");
    Serial.println("==================================================");
    Serial.println("[시리얼 가상 테스트 명령어]");
    Serial.println(" 'u': 인증 성공 (15초 열림 유예 시작)");
    Serial.println(" 'o': 뚜껑 당김 (솔레노이드 4초 순간 통전)");
    Serial.println(" 'c': 뚜껑 닫음 (3초 연속 눌림 시 잠김 확정)");
    Serial.println(" 'f': 무단 개방 (강제 개방 경보)");
    Serial.println(" 'r': 리셋 (초기 잠김 상태)");
    Serial.println(" 'w': Wi-Fi 설정 초기화 (웹 설정 포털 모드)");
    Serial.println(" 'e': 지문 등록 시작 (잠김 상태에서만)");
    Serial.println(" 'n': 등록된 지문 개수");
    Serial.println(" 'X': 지문 전부 삭제 (대문자)");
    Serial.println(" '1'~'5': 지문 센서 보안 단계 (낮을수록 너그러움)");
    Serial.println(" 't': 터치당 시도 횟수 바꾸기 (1→3→5)");
    Serial.println(" 'p': 지문 통계 보기 · 'P': 통계 지우기 (대문자)");
    Serial.println(" 'k': 사용자 비밀번호 추가 (잠김 상태에서만 — 숫자는 키패드로 두 번 · 개발용)");
    Serial.println(" 'K': 비밀번호 출고 상태로 (대문자 — 사용자 비번 전부 지움 · 관리자 0000 · 개발용)");
    Serial.println(" (키패드) '*' 2초 → 관리자 비번 # → 1 지문 등록 · 2 지문 지우기 · 3 비번 추가 · 4 비번 지우기 · 5 새 배터리 · 0 관리자 비번 · * 나가기");
    Serial.println("==================================================\n");

    otStable = otRaw = digitalRead(PIN_OT);
    otRawSince = millis();
    Serial.printf("[OT] 처음 걸쇠 신호 IO35=%d (%s)\n", otStable, otStable ? "걸쇠 들어감" : "걸쇠 나옴 — 잠김 위치");
    lidInit();   // 뚜껑 스위치 IO34 (실측 전 코드 — 5 절 «뚜껑 스위치»)

    // [전원] 처음 12V — 부팅 때부터 없으면 비상 모드는 12V 가 한 번 들어온 뒤에만 (USB 개발 중 잠들지 않게)
    v12Present = bootMv >= V12_PRESENT_MV;
    Serial.printf("[전원] 처음 12V 감지 — IO36 %d mV(입력 약 %.1fV) · %s\n", bootMv, bootMv * V12_DIVIDER / 1000.0f,
                  v12Present ? "12V 있음" : "12V 없음 (솔레노이드는 움직이지 않음 · 12V 가 들어온 뒤 끊겨야 비상 모드)");
    Serial.printf("[전원] 9V 비상 = %lu초마다 깨어나 12V 확인 · %lu초마다 빨강 %lu ms·소리 %lu ms\n",
                  EMERGENCY_CHECK_MS / 1000, EMERGENCY_INDICATE_MS / 1000, EMERGENCY_RED_MS, EMERGENCY_BEEP_MS);
    if (powerRestored) {
        uint32_t battS = battUsedS() + (uint32_t)sleptS;   // 이번 비상 시간을 배터리 누적에 더한다 (여기서 한 번만 쓴다)
        battStore(battS);
        char detail[80];
        snprintf(detail, sizeof(detail), "12V_BACK mv=%d slept_s=%ld batt_s=%lu%s", bootMv, sleptS, (unsigned long)battS,
                 restoredViaBrownout ? " cause=BROWNOUT" : "");   // 전원이 처져 재부팅된 뒤 잠들었었다 — POWER_LOST 는 못 나갔을 수 있다
        Serial.printf("[전원] «전원 돌아옴»(POWER_RESTORED) — %s (서버에 붙으면 보냅니다)\n", detail);
        publishEvent("POWER_RESTORED", detail);   // 아직 접속 전이라 보관 칸에 들어가고, 접속하면 순서대로 나간다
    }

    // [LCD] 없거나 I2C 가 붙잡혀 있어도 부팅은 그대로 (표시만 꺼짐)
    lcdInit();
    if (powerRestored) lcdLine(0, "12V RESTORED");   // 켜자마자 — Wi-Fi 연결(최대 10초)을 기다리지 않고 (끝에 2줄에도 5초 더 띄운다)

    // [부저·RGB] LEDC 채널 잡기 — 둘 다 끈 채로 시작
    notifyInit();

    // [경보 유지] 재부팅(전원 끊김) 전에 강제 개방 경보가 풀리지 않았으면 경보 상태로 다시 시작한다
    // — 전원을 끊었다 켜는 것만으로 경보가 지워지지 않게 하려는 것. 잠김(LOCKED)으로 돌아가면 풀린다.
    alarmStore.begin("safe", false);
    if (alarmStore.getBool("alarm", false)) {
        currentState = STATE_FORCED_ENTRY;
        stateTimer = millis();
        Serial.println("[경보 유지] 재부팅 전 강제 개방 경보가 풀리지 않았습니다 — 경보 상태로 시작합니다");
        notifyState(STATE_FORCED_ENTRY);
        publishEvent(stateCode(STATE_FORCED_ENTRY), "ALARM_RESTORED_AFTER_REBOOT"); // 접속되면 보낸다
    }

    // [지문] 센서 확인 — 응답이 없어도 부팅은 그대로 가고 지문 기능만 꺼진다
    fpInit();

    // [키패드] 핀 설정 · 저장된 비밀번호와 틀린 횟수 읽기
    keypadInit();

    lcdLine(1, "WIFI CONNECT...");   // 저장된 Wi-Fi 시도는 최대 10초 — 그동안 멈춰 보이지 않게

    // 1. WiFiManager 로 Wi-Fi 연결 — 실패해도 재부팅하지 않는다 (금고는 통신과 무관하게 동작해야 한다)
    //    붙지 않으면 설정 포털을 뒤에서 열어 두고, loop() 가 저장된 Wi-Fi 를 주기적으로 다시 시도한다
    setupWiFiManager();

    // 2. Wi-Fi 가 붙었으면 네트워크 기능(OTA·NTP·MQTT) 시작 — 안 붙었으면 loop() 에서 붙는 순간 시작
    if (WiFi.status() == WL_CONNECTED) {
        startNetworkServices(true);
    }

    lcdRefresh();   // 부팅 안내를 지우고 지금 상태로
    if (powerRestored) lcdNote("12V RESTORED", 5000);   // 비상 모드에서 12V 가 돌아와 켜졌다 (디스코드에는 «금고 전원 돌아옴» 카드가 따로 간다)

    // 부팅 및 플래싱 잔류 시리얼 버퍼 플러시
    while (Serial.available() > 0) {
        Serial.read();
    }
}

void loop() {
    // 0. MQTT 수신 큐 처리 (태스크 분리 보장)
    if (mqttCmdQueue != NULL) {
        MqttCommandMsg msg;
        if (xQueueReceive(mqttCmdQueue, &msg, 0) == pdTRUE) {
            processIncomingCommand(msg.payload);
        }
    }

    // 0-1. (재)접속 직후: 밀린 이벤트를 순서대로 보내고 현재 상태를 한 번 다시 알린다
    if (mqttConnected && mqttNeedSync) {
        mqttNeedSync = false;
        flushPendingAndSync();
    }
    logPump();   // 0-2. 담아 둔 시리얼 줄을 서버로 (밀린 사건을 먼저 보낸 뒤)

    // 0-2. Wi-Fi: 설정 포털 처리, 포털이 열린 동안에도 저장된 Wi-Fi 가 보이는지 훑기, 끊겨 있으면 15초마다 저장된 Wi-Fi 재시도,
    //      처음 붙는 순간 네트워크 기능 시작
    wifiManager.process();
    bool portalNow = wifiManager.getConfigPortalActive();
    if (wifiPortalWas && !portalNow && WiFi.status() != WL_CONNECTED) {
        Serial.printf("[WiFi] 설정 포털이 %lu초 한도로 닫혔습니다 — 이제 %lu초마다 저장된 Wi-Fi 를 다시 시도합니다\n",
                      WIFI_PORTAL_SEC, WIFI_RETRY_MS / 1000);
    }
    wifiPortalWas = portalNow;
    if (WiFi.status() == WL_CONNECTED) {
        if (!networkStarted) {
            Serial.printf("[WiFi] 연결됨 (IP %s · 켜진 지 %lu초) — 네트워크 기능을 시작합니다\n", WiFi.localIP().toString().c_str(), millis() / 1000);
            startNetworkServices(false);
        }
    } else if (portalNow) {
        wifiPortalScanStep();
    } else if (millis() - lastWifiRetryMs >= WIFI_RETRY_MS) {
        lastWifiRetryMs = millis();
        Serial.println("[WiFi] 연결 안 됨 — 저장된 Wi-Fi 로 다시 시도합니다 (금고 로컬 동작은 계속)");
        WiFi.begin();
    }

    // 1. ArduinoOTA 무선 업로드 핸들러 (네트워크 기능이 시작된 뒤에만)
    if (networkStarted) {
        ArduinoOTA.handle();
    }

    // 2. 시리얼 가상 테스트 명령어 입력 처리
    handleSerialMockInput();

    // 3. 지문 — 등록 단계 진행, 잠김 상태에서 인식 (센서가 없으면 둘 다 바로 돌아간다)
    fpEnrollStep();
    fpPoll();

    // 3-0. 키패드 — 비밀번호 입력·등록 (잠김 상태에서만 열기)
    keypadPoll();

    // 3-0-1. 12V 감지 — 있다가 끊기면 비상 모드(딥슬립)로 들어가고 돌아오지 않는다
    v12Poll();

    // 3-1. 걸쇠 신호(OT) · 뚜껑 스위치(IO34 — 실측 전 코드) 읽기 · 솔레노이드 안전 상한
    otPoll();
    lidPoll();
    solenoidGuard();

    // 3-2. LCD — 남은 초·통신 상태 (바뀐 줄만 쓴다)
    lcdTick();

    // 3-3. 부저 다음 칸 · RGB 상태 색
    notifyTick();

    // 4. 상태 머신 시간 기반 전이 로직
    unsigned long now = millis();

    switch (currentState) {
        case STATE_OPENING_WINDOW:
            // 열림 대기 중 뚜껑 스위치가 «풀려 있기만 하면» 당긴 것으로 본다 (2026-11-28 — 사용자 «스위치가 풀렸는데 그래도 그 4초의
            //   구간으로 넘어가지 못했다는거지 문구 구분 이 문제가 아니라는거야»). lidPoll 은 «눌림 → 풀림» 으로 바뀌는 순간만 보므로,
            //   인증 전에 이미 풀려 있으면(잠금고리를 풀자 패킹이 뚜껑을 띄움 · 뚜껑이 뜬 채 재부팅) 아무리 당겨도 넘어가지 않았다
            //   (17:02~17:04 네 번 — 서버 기록). 구조안 «잠금고리만 풀어도 스위치가 풀리는 경우» 와 같은 처리: 곧바로 솔레노이드.
            if (lidStable == 1) {
                Serial.println("[뚜껑] 열림 대기 중 스위치가 풀려 있음 — 당긴 것으로 보고 솔레노이드를 켭니다");
                lidClosedSince = 0;
                solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 아래 SOLENOID_ACTIVE · 안전 상한)
                changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
                break;
            }
            if (now - stateTimer >= WINDOW_TIMEOUT_MS) {
                changeState(STATE_LOCKED, "TIMEOUT_EXPIRED_AUTO_LOCK");
            }
            break;

        case STATE_SOLENOID_ACTIVE:
            if (now - stateTimer >= SOLENOID_PULSE_MS) {
                changeState(STATE_OPEN, "SOLENOID_CUTOFF");   // 통전 종료는 changeState 가 한다
            }
            break;

        case STATE_OPEN:
            // 닫는 중으로 가는 길은 «걸쇠 체결» 하나다 — 혀가 눌렸다 펴짐 (구조안 «닫힘 판정» ① · 사용자 2026-11-28 «혀가 눌렸다 펴짐 -> 그후에
            //   스위치가 눌림이 일정 시간 되면 잠김처리»). 그 뒤 스위치 3초는 CLOSING 이 본다. 스위치만 눌려서는 안 넘어간다(손으로 눌러 잠그지 않게).
            //   같은 규칙 안에서 실물로 본 두 경우도 체결로 친다 (사용자 2026-11-28 «그렇게 하고» — 안은 에이전트):
            //   · 솔레노이드가 켜진 4초 안에 다시 닫음 — 혀가 들어간 채 닫혀 받이를 타지 않는다. 열림이 된 순간(통전이 끝난 순간) 스위치가 눌려 있었고
            //     그 뒤 한 번도 안 풀린 채 혀가 나와 있으면(받이 구멍에 들어감) 체결 (LATCH_AT_CUTOFF). 뚜껑이 열린 채면 스위치가 풀려 있어 치지 않는다.
            //   · 잠금고리를 꽉 걸어 혀가 다시 눌린 채 머묾(13:33) — 혀가 LATCH_HELD_MS 넘게 눌린 채이고 스위치도 눌려 있으면 체결 (LATCH_HELD).
            {
                static unsigned long latchOpenAt = 0;     // 이번 열림이 시작된 시각 — 바뀌면 처음부터
                static uint8_t latchStage = 0;            // 0 = 혀 나옴을 기다림 · 1 = 나옴 봄, 눌림을 기다림 · 2 = 눌림 봄, 펴짐을 기다림
                static unsigned long latchInSince = 0;    // 혀가 눌린 채 이어진 시작 시각 (0 = 지금 나와 있음)
                static bool closedAtCutoff = false;       // 열림이 된 순간 스위치가 눌려 있었고 그 뒤 한 번도 안 풀림
                if (latchOpenAt != stateTimer) {
                    latchOpenAt = stateTimer;
                    latchStage = 0;
                    latchInSince = 0;
                    closedAtCutoff = (lidStable == 0);
                }
                if (lidStable == 1) closedAtCutoff = false;
                if (now - stateTimer >= LATCH_SETTLE_MS) {
                    if (otStable == 1) {
                        if (latchInSince == 0) latchInSince = now;
                    } else {
                        latchInSince = 0;
                    }
                    const char* why = NULL;
                    if (latchStage == 0 && otStable == 0) {
                        if (closedAtCutoff) why = "LATCH_AT_CUTOFF";
                        else latchStage = 1;
                    } else if (latchStage == 1 && otStable == 1) {
                        latchStage = 2;
                    } else if (latchStage == 2 && otStable == 0) {
                        why = "LATCH_ENGAGED";
                    }
                    if (!why && latchInSince != 0 && now - latchInSince >= LATCH_HELD_MS && lidStable == 0) why = "LATCH_HELD";
                    if (why) {
                        Serial.printf("[걸쇠] 체결 (%s · 스위치 %s) — 닫는 중으로 갑니다. 스위치가 %lu초 이어서 눌리면 잠기고, %lu초 안에 안 되면 덜 닫힘\n",
                                      why, lidStable == 0 ? "눌림" : "풀림", CLOSE_HOLD_MS / 1000, AJAR_AFTER_MS / 1000);
                        if (lidStable == 0) lidClosedSince = now;   // 3초는 닫는 중에 들어선 때부터 센다 (구조안 «닫힘 판정» ② — 에이전트 판단)
                        changeState(STATE_CLOSING, why);
                        break;
                    }
                }
            }
            // ⚠ 임시: 걸쇠 «나옴 → 들어감 → 나옴» 이면 잠김 (TEMP_LOCK_NO_LID 절 ②)
            if (TEMP_LOCK_NO_LID) {
                static unsigned long tempOtOpenAt = 0;   // 이번 열림이 시작된 시각 — 바뀌면 단계를 처음부터
                static uint8_t tempOtStage = 0;          // 0 = 나옴을 기다림 · 1 = 나옴 봄, 들어감을 기다림 · 2 = 들어감 봄, 나옴을 기다림
                static unsigned long tempOtInAt = 0;     // 2 단계(들어감)에 들어선 시각
                if (tempOtOpenAt != stateTimer) {
                    tempOtOpenAt = stateTimer;
                    tempOtStage = 0;
                }
                if (now - stateTimer >= TEMP_OT_SETTLE_MS) {
                    if (tempOtStage == 0 && otStable == 0) tempOtStage = 1;
                    else if (tempOtStage == 1 && otStable == 1) {
                        tempOtStage = 2;
                        tempOtInAt = now;
                    } else if (tempOtStage == 2 && otStable == 0) {
                        Serial.println("[OT] ⚠ 임시 — 열림에서 걸쇠가 들어갔다 나옴 = 뚜껑이 닫혀 걸린 것으로 보고 잠급니다 (TEMP_LOCK_NO_LID)");
                        changeState(STATE_LOCKED, "TEMP_LATCH_CLOSED");
                    } else if (tempOtStage == 2 && now - tempOtInAt >= TEMP_OT_HELD_MS) {
                        // ⑤ 하이박스 잠금고리까지 꽉 걸면 혀가 받이에 눌린 채 «들어감» 에 머물러 마지막 «나옴» 이 안 온다
                        //   (사용자 2026-11-28 «완전히 하이박스 걸쇠까지 걸리면 다시 솔레노이드가 살짝눌릴가능성이 있는데 그것 때문에
                        //    뭔가 현상태 판정에 오류가 있는것 같은데?» — 그날 13:33 열림 뒤 잠김이 안 옴, 서버 기록)
                        Serial.printf("[OT] ⚠ 임시 — 걸쇠가 %lu초 넘게 들어간 채 그대로 = 닫혀 눌린 것으로 보고 잠급니다 (TEMP_LOCK_NO_LID)\n",
                                      TEMP_OT_HELD_MS / 1000);
                        changeState(STATE_LOCKED, "TEMP_LATCH_HELD");
                    }
                }
            }
            break;

        case STATE_CLOSING:
            // 3초 이어서 눌리면 잠김 · 15초 안에 안 되면 덜 닫힘 (구조안 «닫힘 판정» — 시리얼 'c' 는 눌린 것으로 친다)
            if (lidClosedSince != 0 && now - lidClosedSince >= CLOSE_HOLD_MS) {
                changeState(STATE_LOCKED, "CLOSED_CONFIRMED");
            } else if (now - stateTimer >= AJAR_AFTER_MS) {
                changeState(STATE_AJAR_WARNING, "CLOSE_NOT_CONFIRMED");
            }
            break;

        default:
            break;
    }

    delay(10);
}

// ==========================================
// 9. 부속 모듈 구현 (WiFi, OTA, NTP, MQTT)
// ==========================================
void setupWiFiManager() {
    // 포털을 «막지 않는» 방식으로 연다 — 예전에는 붙을 때까지 180초 동안 멈췄다가 실패하면 재부팅해서,
    // Wi-Fi 가 없으면 금고가 아무 동작도 못 하고 재부팅만 되풀이했다 (구조안 «통신과 무관한 동작»과 어긋남)
    wifiManager.setConfigPortalBlocking(false);
    wifiManager.setConfigPortalTimeout(WIFI_PORTAL_SEC);
    wifiManager.setConnectTimeout(10);   // 저장된 Wi-Fi 시도는 10초까지만 기다린다 (부팅이 오래 멈추지 않게)

    // 저장된 Wi-Fi 이름을 먼저 읽어 둔다 — 포털이 열린 동안 그 이름이 보이는지 훑는 데 쓴다 (wifiPortalScanStep).
    // Wi-Fi 를 켜야 저장값을 읽을 수 있다. autoConnect 도 STA 로 켜고 시작하므로 동작은 같다.
    WiFi.mode(WIFI_STA);
    wifi_config_t saved = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK) {
        char ssid[33] = {0};
        memcpy(ssid, saved.sta.ssid, 32);
        wifiSavedSsid = ssid;
    }

    Serial.printf("[WiFi] 저장된 네트워크 '%s' 에 연결 시도 중...\n", wifiSavedSsid.length() ? wifiSavedSsid.c_str() : "(없음)");
    if (wifiManager.autoConnect("SSPI-SmartSafe-AP")) {
        Serial.println("\n[WiFi] 연결 성공!");
        Serial.printf("[WiFi] 할당된 IP: %s\n", WiFi.localIP().toString().c_str());
    } else {
        Serial.printf("\n[WiFi] 연결 안 됨 — 금고는 로컬로 계속 동작합니다 (설정 포털 SSPI-SmartSafe-AP %lu초 열림 · 그동안 %lu초마다 "
                      "저장된 Wi-Fi 가 보이는지 훑어 보이면 바로 붙음 · 포털이 닫힌 뒤엔 %lu초마다 재시도)\n",
                      WIFI_PORTAL_SEC, WIFI_PORTAL_SCAN_MS / 1000, WIFI_RETRY_MS / 1000);
    }
    wifiPortalWas = wifiManager.getConfigPortalActive();
}

// 포털이 열린 동안에도 저장된 Wi-Fi 가 다시 보이는지 훑는다
//   (사용자 2026-11-28 «와이파이연결 -> AP 모드 전환 유지 가 아니라 적절히 와이파이가 잡히는지 확인 하는로직은 들어가야 할 것 같은데?»)
//   WiFiManager 2.0.17 은 Wi-Fi 에 안 붙은 채 포털을 열면 접속 기능(STA)을 끄고(_disableSTAConn 기본값), 포털이 열린 동안엔 다시 붙어 보지 않는다.
//   그래서 핫스팟을 늦게 켜면 포털 180초에 재시도 간격까지 기다렸다 (2026-11-28 13:09 — 켜진 지 269초 만에 서버에 붙음).
//   WIFI_PORTAL_SCAN_MS 마다 저장된 이름만 골라 비동기로 훑고(loop 를 막지 않는다), 보이면 포털을 닫고 붙는다.
//   폰이 포털에 붙어 설정하는 중이면 훑지 않는다 — 훑는 동안 채널이 바뀌어 폰이 끊긴다.
//   로그는 «보였다» 와 «훑기 실패» 만 남긴다 (안 보인 차례는 적지 않는다).
void wifiPortalScanStep() {
    if (wifiSavedSsid.length() == 0) return;   // 저장된 Wi-Fi 가 없으면 포털로 새로 넣는 수밖에 없다
    unsigned long now = millis();
    if (!wifiScanRunning) {
        if (now - lastWifiScanMs < WIFI_PORTAL_SCAN_MS) return;
        lastWifiScanMs = now;
        if (WiFi.softAPgetStationNum() > 0) return;
        WiFi.enableSTA(true);
        if (WiFi.scanNetworks(true, false, false, 120, 0, wifiSavedSsid.c_str()) == WIFI_SCAN_FAILED) {
            Serial.println("[WiFi] 포털 중 주변 훑기를 시작하지 못했습니다 — 다음 차례에 다시 합니다");
            WiFi.enableSTA(false);
            return;
        }
        wifiScanRunning = true;
        return;
    }
    int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        if (now - lastWifiScanMs < 10000) return;   // 10초가 넘도록 안 끝나면 이번 차례는 버린다
        Serial.println("[WiFi] 포털 중 주변 훑기가 10초 안에 안 끝났습니다 — 버리고 다음 차례에 다시 합니다");
        n = 0;
    }
    wifiScanRunning = false;
    int32_t rssi = 0;
    bool seen = false;
    for (int16_t i = 0; i < n; i++) {
        if (WiFi.SSID(i) == wifiSavedSsid) {
            seen = true;
            rssi = WiFi.RSSI(i);
            break;
        }
    }
    WiFi.scanDelete();
    if (!seen) {
        WiFi.enableSTA(false);   // 포털을 열 때 WiFiManager 가 둔 상태(AP 만)로 되돌린다
        return;
    }
    Serial.printf("[WiFi] 포털이 열린 중에 저장된 '%s' 가 보입니다 (신호 %ld dBm · 켜진 지 %lu초) — 포털을 닫고 붙습니다\n",
                  wifiSavedSsid.c_str(), (long)rssi, now / 1000);
    wifiManager.stopConfigPortal();   // 라이브러리가 1초 기다린 뒤 AP 를 끄고 STA 로 돌린다
    wifiPortalWas = false;
    WiFi.begin();
    lastWifiRetryMs = millis();
}

// Wi-Fi 가 처음 붙었을 때 한 번만: mDNS·OTA·NTP·MQTT 를 시작한다
// atBoot = 부팅 직후 바로 붙은 경우 — 그때만 NTP 를 최대 15초 기다린다 (늦게 붙으면 기다리지 않고,
// 시간이 맞춰지기 전 TLS 실패는 esp-mqtt 가 재접속으로 넘긴다)
void startNetworkServices(bool atBoot) {
    networkStarted = true;
    setupOTA();
    initNTP();
    if (atBoot) {
        Serial.println("[NTP] 시간 동기화 대기 중...");
        time_t now = 0;
        int retry = 0;
        while (now < 1700000000 && retry < 30) {
            delay(500);
            now = time(nullptr);
            Serial.print(".");
            retry++;
        }
        if (now >= 1700000000) {
            Serial.printf("\n[NTP] 시간 동기화 완료! 현재 Unix 타임스탬프: %ld\n", (long)now);
        } else {
            Serial.println("\n[NTP] 15초 안에 시간을 못 맞췄습니다 — 맞춰질 때까지 원격 명령만 거부하고 로컬 동작은 그대로 합니다");
        }
    }
    initMqtt();
}

void setupOTA() {
    if (MDNS.begin("ss-esp32")) {
        Serial.println("[mDNS] ss-esp32.local 활성화 완료");
    }

#ifndef SECRET_OTA_PASSWORD
    // src/.env 에 OTA_PASSWORD 가 없으면 비밀번호 없는 OTA 가 열리지 않게 아예 켜지 않는다
    Serial.println("[OTA] src/.env 에 OTA_PASSWORD 가 없어 무선 업로드를 켜지 않습니다 (USB 업로드만)");
    return;
#else
    ArduinoOTA.setPort(3232);
    ArduinoOTA.setHostname("ss-esp32");
    ArduinoOTA.setPassword(SECRET_OTA_PASSWORD);   // 값은 빌드 때 src/.env 에서 (scripts/load_firmware_secrets.py)

    ArduinoOTA
        .onStart([]() {
            // 올리는 동안은 loop() 가 안 돌아 상한이 듣지 않는다 — 출력은 먼저 끈다 (예전 목업은 여기서 내장 LED 를 켰다)
            solenoidOff("OTA 시작");
            notifyAllOff();
            Serial.println("\n[OTA] 무선 펌웨어 업로드 시작");
            logPaused = true;   // 진행률 줄은 서버로 안 보낸다 (실패하면 onError 가 푼다)
            lcdNote("OTA UPDATING...", 120000);
        })
        .onEnd([]() {
            Serial.println("\n[OTA] 업로드 완료! 보드를 재부팅합니다.");
        })
        .onProgress([](unsigned int progress, unsigned int total) {
            Serial.printf("[OTA] 진행률: %u%%\r", (progress / (total / 100)));
        })
        .onError([](ota_error_t error) {
            logPaused = false;
            Serial.printf("[OTA] 오류 발생[%u]\n", error);
        });

    ArduinoOTA.begin();
    Serial.println("[OTA] ArduinoOTA 준비 완료 (ss-esp32.local:3232)");
#endif
}

void initNTP() {
    Serial.println("[NTP] 한국 표준시(KST, UTC+9) 동기화 시작...");
    configTime(9 * 3600, 0, "pool.ntp.org", "time.google.com");
}

static esp_err_t mqttEventHandler(esp_mqtt_event_handle_t event) {
    esp_mqtt_client_handle_t client = event->client;
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            Serial.println("[MQTT] MQTT_EVENT_CONNECTED - 브로커 연결 성공!");
            mqttConnected = true;
            esp_mqtt_client_subscribe(client, TOPIC_CMD, 0);
            Serial.printf("[MQTT] %s 토픽 구독 요청 완료\n", TOPIC_CMD);

            // 온라인 상태 retain 발행 (QoS 1, retain 1)
            {
                char onlineMsg[128];
                snprintf(onlineMsg, sizeof(onlineMsg), "{\"device\":\"%s\",\"state\":\"ONLINE\"}", DEVICE_DSN);
                esp_mqtt_client_publish(client, TOPIC_STATUS, onlineMsg, 0, 1, 1);
                Serial.printf("[MQTT] %s 온라인 상태 발행 완료: %s\n", TOPIC_STATUS, onlineMsg);
            }
            // 밀린 이벤트·현재 상태 재발행은 loop() 에서 (상태 머신 값은 loop 태스크만 만진다)
            mqttNeedSync = true;
            break;

        case MQTT_EVENT_DISCONNECTED:
            Serial.println("[MQTT] MQTT_EVENT_DISCONNECTED - 연결 끊김");
            mqttConnected = false;
            break;

        case MQTT_EVENT_SUBSCRIBED:
            Serial.printf("[MQTT] MQTT_EVENT_SUBSCRIBED, msg_id=%d\n", event->msg_id);
            break;

        case MQTT_EVENT_UNSUBSCRIBED:
            Serial.printf("[MQTT] MQTT_EVENT_UNSUBSCRIBED, msg_id=%d\n", event->msg_id);
            break;

        case MQTT_EVENT_PUBLISHED:
            Serial.printf("[MQTT] MQTT_EVENT_PUBLISHED, msg_id=%d\n", event->msg_id);
            mqttLastAckId = event->msg_id;
            break;

        case MQTT_EVENT_DATA: {
            Serial.printf("[MQTT] MQTT_EVENT_DATA 수신! 토픽길이=%d, 데이터길이=%d/%d\n",
                          event->topic_len, event->data_len, event->total_data_len);
            if (event->data_len != event->total_data_len || event->total_data_len > 511) {
                Serial.println("[MQTT] 경고: 조각난 메시지이거나 511바이트 초과로 무시합니다.");
                break;
            }
            if (mqttCmdQueue != NULL) {
                MqttCommandMsg msg;
                memcpy(msg.payload, event->data, event->data_len);
                msg.payload[event->data_len] = '\0';
                if (xQueueSend(mqttCmdQueue, &msg, 0) != pdTRUE) {
                    Serial.println("[MQTT] 큐가 가득 차서 명령을 드롭합니다.");
                }
            }
            break;
        }

        case MQTT_EVENT_ERROR:
            Serial.println("[MQTT] MQTT_EVENT_ERROR 발생!");
            if (event->error_handle != NULL) {
                Serial.printf("[MQTT] esp_tls_last_esp_err: 0x%x\n", event->error_handle->esp_tls_last_esp_err);
                Serial.printf("[MQTT] esp_tls_stack_err: 0x%x\n", event->error_handle->esp_tls_stack_err);
                Serial.printf("[MQTT] esp_tls_cert_verify_flags: 0x%x\n", event->error_handle->esp_tls_cert_verify_flags);
            }
            break;

        default:
            break;
    }
    return ESP_OK;
}

void initMqtt() {
    Serial.printf("[MQTT] esp-mqtt 초기화: %s\n", MQTT_URI);

    if (mqttCmdQueue == NULL) {
        mqttCmdQueue = xQueueCreate(4, sizeof(MqttCommandMsg));
    }

    static char s_lwt_msg[128];
    snprintf(s_lwt_msg, sizeof(s_lwt_msg), "{\"device\":\"%s\",\"state\":\"OFFLINE\"}", DEVICE_DSN);

    esp_mqtt_client_config_t mqtt_cfg = {};
    mqtt_cfg.uri = MQTT_URI;
    mqtt_cfg.client_id = DEVICE_DSN;
    mqtt_cfg.username = MQTT_USER;
    mqtt_cfg.password = MQTT_PASS;
    mqtt_cfg.cert_pem = CA_CERT_PEM;
    mqtt_cfg.keepalive = 30;
    mqtt_cfg.lwt_topic = TOPIC_STATUS;
    mqtt_cfg.lwt_msg = s_lwt_msg;
    mqtt_cfg.lwt_qos = 1;
    mqtt_cfg.lwt_retain = 1;
    mqtt_cfg.event_handle = mqttEventHandler;

    mqttClient = esp_mqtt_client_init(&mqtt_cfg);
    if (mqttClient != NULL) {
        esp_err_t ret = esp_mqtt_client_start(mqttClient);
        Serial.printf("[MQTT] esp_mqtt_client_start 호출 (결과: %d)\n", (int)ret);
    } else {
        Serial.println("[MQTT] esp_mqtt_client_init 실패!");
    }
}

// 서버로 보내는 상태 코드 (괄호 설명 없이 이름만 — 리스너가 그대로 비교한다)
const char* stateCode(SafeState s) {
    switch (s) {
        case STATE_LOCKED:          return "LOCKED";
        case STATE_OPENING_WINDOW:  return "OPENING_WINDOW";
        case STATE_SOLENOID_ACTIVE: return "SOLENOID_ACTIVE";
        case STATE_OPEN:            return "OPEN";
        case STATE_CLOSING:         return "CLOSING";
        case STATE_AJAR_WARNING:    return "AJAR_WARNING";
        case STATE_FORCED_ENTRY:    return "FORCED_ENTRY_ALARM";
    }
    return "UNKNOWN";
}

// 시리얼에만 쓰는 사람용 설명
const char* stateLabel(SafeState s) {
    switch (s) {
        case STATE_OPENING_WINDOW:  return "OPENING_WINDOW (15s)";
        case STATE_SOLENOID_ACTIVE: return "SOLENOID_ACTIVE (2.5s)";
        case STATE_CLOSING:         return "CLOSING (3s wait)";
        default:                    return stateCode(s);
    }
}

void changeState(SafeState newState, const char* reason) {
    // 통전 상태를 벗어나면 어떤 길로 바뀌든(정해진 시간·강제 잠금·리셋·경보) 솔레노이드를 먼저 끈다
    if (newState != STATE_SOLENOID_ACTIVE) solenoidOff(reason);
    if (newState == STATE_OPENING_WINDOW) pinOnSafeOpened(reason);
    currentState = newState;
    stateTimer = millis();

    // 강제 개방 경보는 NVS 에 걸어 두고, 잠김으로 돌아가야 푼다 (재부팅으로 경보가 지워지지 않게)
    if (newState == STATE_FORCED_ENTRY) {
        alarmStore.putBool("alarm", true);
    } else if (newState == STATE_LOCKED && alarmStore.getBool("alarm", false)) {
        alarmStore.putBool("alarm", false);
        Serial.println("[경보 유지] 잠김으로 돌아가 강제 개방 경보를 풀었습니다");
    }

    Serial.printf("[FSM 전이] -> %s (이유: %s)\n", stateLabel(newState), reason);
    lcdRefresh();
    notifyState(newState);
    publishEvent(stateCode(newState), reason);
}

void handleSerialMockInput() {
    if (Serial.available() > 0) {
        char ch = Serial.read();
        // 개행 및 공백 무시
        if (ch == '\r' || ch == '\n' || ch == ' ' || ch == 0) return;

        switch (ch) {
            case 'u': // Unlock (인증 성공 시뮬레이션)
                if (currentState == STATE_LOCKED) {
                    changeState(STATE_OPENING_WINDOW, "MANUAL_SERIAL_AUTH");
                } else {
                    Serial.println("[무시] 이미 해제 상태이거나 처리 중입니다.");
                }
                break;

            case 'o': // Open (뚜껑 당김 흉내) — lidPoll() 이 실제 들림을 볼 때와 같다 (5 절 «뚜껑 스위치»)
                lidClosedSince = 0;
                if (currentState == STATE_OPENING_WINDOW) {
                    solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 loop() 의 상태 머신 · 안전 상한)
                    changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
                } else if (currentState == STATE_LOCKED) {
                    changeState(STATE_FORCED_ENTRY, "ILLEGAL_OPEN_ATTEMPT");
                }
                break;

            case 'c': // Close (뚜껑 닫음 흉내) — 눌린 것으로 친다(3초 뒤 잠김). lidPoll() 이 실제 닫힘(레버 눌림 = 0)을 볼 때와 같다
                lidClosedSince = millis() ? millis() : 1;
                if (currentState == STATE_OPEN || currentState == STATE_FORCED_ENTRY || currentState == STATE_AJAR_WARNING) {
                    changeState(STATE_CLOSING, "SWITCH_PRESSED");
                }
                break;

            case 'f': // Forced (강제 개방)
                changeState(STATE_FORCED_ENTRY, "TAMPER_DETECTED");
                break;

            case 'r': // Reset (통전 중이었으면 changeState 가 끈다)
                changeState(STATE_LOCKED, "MANUAL_RESET");
                break;

            case 'w': // Reset WiFi (웹 포털 모드 진입)
                Serial.println("\n[WiFi] 설정을 초기화하고 재부팅합니다... (웹 포털 모드)");
                {
                    WiFiManager wm;
                    wm.resetSettings();
                }
                delay(1000);
                ESP.restart();
                break;

            case 'e': // 지문 등록 시작 (잠김 상태에서만)
                fpEnrollStart();
                break;

            case 'n': // 센서에 등록된 지문 개수
                fpCountCommand();
                break;

            case 'X': // 지문 전부 삭제 (대문자만 — 실수 방지)
                fpClearCommand();
                break;

            case '1': case '2': case '3': case '4': case '5': // 지문 센서 보안 단계
                fpSetSecurityLevelCommand(ch - '0');
                break;

            case 't': // 터치당 시도 횟수 바꾸기 (1 → 3 → 5)
                fpCycleRetryCommand();
                break;

            case 'p': // 지문 통계 보기
                fpPrintStats();
                break;

            case 'P': // 지문 통계 지우기 (대문자만)
                fpResetStats();
                Serial.println("[FP] 통계를 지웠습니다");
                break;

            case 'k': // 사용자 비밀번호 추가 (잠김 상태에서만 — 숫자는 키패드로 · 개발용)
                pinSetupStartCommand();
                break;

            case 'K': // 비밀번호 출고 상태로 (대문자만 — 실수 방지 · 개발용)
                pinClearCommand();
                break;

            default:
                break;
        }

        // 명령 처리 후 잔류 버퍼 플러시
        while (Serial.available() > 0) {
            Serial.read();
        }
    }
}

// 이벤트 한 건을 JSON 으로 만든다. ts = 일어난 시각(NTP 가 맞춰졌을 때만), uptime = 부팅 후 초
static void buildEventJson(char* out, size_t outLen, const char* state, const char* detail) {
    JsonDocument doc;
    doc["device"] = DEVICE_DSN;
    doc["state"] = state;
    doc["detail"] = detail;
    doc["uptime"] = millis() / 1000;
    // 그 순간의 걸쇠 신호(OT: 0 나옴·1 들어감)와 뚜껑 스위치(0 눌림·1 풀림) — 뚜껑 스위치 없이 걸쇠로 잠김을 가리는 동안
    //   판정이 어긋날 때 원인을 보려고 싣는다 (사용자 2026-11-28 «오픈인데 … 살짝만 걸쳐노 눌림으로 판정해서 꼬였나»).
    //   리스너는 모르는 칸을 무시하므로 서버는 그대로다. 원본 메시지(safe/01/event)를 구독하면 보인다.
    doc["ot"] = otStable;
    doc["lid"] = lidStable;
    time_t now = time(nullptr);
    if (now > 1700000000) doc["ts"] = (long)now;
    serializeJson(doc, out, outLen);
}

// 접속 중이면 QoS 1 로 보낸다 (PUBACK 을 못 받으면 esp-mqtt 가 재접속 때 다시 보낸다)
static bool sendEventJson(const char* json) {
    if (!mqttConnected || mqttClient == NULL) return false;
    int msgId = esp_mqtt_client_publish(mqttClient, TOPIC_EVENT, json, 0, 1, 0);
    return msgId >= 0;
}

// 브로커에 안 붙어 있으면 칸에 모아 둔다 (예전에는 여기서 그냥 버렸다 — 2026-11-15 실측 T5)
static void queuePendingEvent(const char* json) {
    if (pendingCount == PENDING_EVENT_MAX) {
        // 칸이 차면 가장 오래된 것을 버린다 (지금 상태는 재접속 때 다시 보내므로)
        pendingHead = (pendingHead + 1) % PENDING_EVENT_MAX;
        pendingCount--;
        pendingDropped++;
    }
    int idx = (pendingHead + pendingCount) % PENDING_EVENT_MAX;
    strncpy(pendingEvents[idx].json, json, sizeof(pendingEvents[idx].json) - 1);
    pendingEvents[idx].json[sizeof(pendingEvents[idx].json) - 1] = '\0';
    pendingCount++;
    Serial.printf("[이벤트 보관] 브로커 미접속 — 접속되면 보냅니다 (보관 %d건)\n", pendingCount);
}

void publishEvent(const char* eventType, const char* detail) {
    char buffer[256];
    buildEventJson(buffer, sizeof(buffer), eventType, detail);
    if (!sendEventJson(buffer)) {
        queuePendingEvent(buffer);
    }
}

// 시리얼 기록 한 줄을 서버로 — QoS 0 (못 가면 그만이다. 진짜 사건은 위 publishEvent 가 따로 지킨다)
static uint32_t logSeq = 0;
static void logSend(const char* line) {
    JsonDocument doc;
    doc["device"] = DEVICE_DSN;
    doc["state"] = "LOG";
    doc["detail"] = line;
    doc["uptime"] = millis() / 1000;
    doc["seq"] = ++logSeq;   // 받는 쪽이 빠진 줄을 알게 (부팅마다 1부터)
    char buf[LOG_LINE_MAX + 160];
    serializeJson(doc, buf, sizeof(buf));
    esp_mqtt_client_publish(mqttClient, TOPIC_EVENT, buf, 0, 0, 0);
}

// loop() 에서 — 서버에 붙어 있을 때만, 한 번에 LOG_PUMP_BATCH 줄까지. 이 함수는 시리얼에 아무것도 찍지 않는다(찍으면 다시 담긴다)
static uint32_t logDropReported = 0;
void logPump() {
    if (logQueue == NULL || !mqttConnected || mqttClient == NULL) return;
    uint32_t dropped = logDropped;
    if (dropped != logDropReported) {
        char m[80];
        snprintf(m, sizeof(m), "[기록] 담는 칸이 차서 시리얼 줄 %lu개를 못 보냈습니다", (unsigned long)(dropped - logDropReported));
        logSend(m);
        logDropReported = dropped;
    }
    LogLine ln;
    for (int i = 0; i < LOG_PUMP_BATCH && xQueueReceive(logQueue, &ln, 0) == pdTRUE; i++) logSend(ln.s);
}

// (재)접속 직후 loop() 에서 한 번: 밀린 이벤트를 순서대로 보내고, 현재 상태를 한 번 더 알린다
// — 서버가 놓친 전이가 있어도 «지금 상태»는 맞춰지게 하려는 것 (2026-11-15 실측 T5·T6)
void flushPendingAndSync() {
    int sent = 0;
    while (pendingCount > 0) {
        // 보관했던 이벤트에는 "queued":true 를 붙여, 받는 쪽이 늦게 도착한 것임을 알게 한다
        JsonDocument doc;
        char buffer[288];
        if (deserializeJson(doc, pendingEvents[pendingHead].json) == DeserializationError::Ok) {
            doc["queued"] = true;
            serializeJson(doc, buffer, sizeof(buffer));
        } else {
            strncpy(buffer, pendingEvents[pendingHead].json, sizeof(buffer) - 1);
            buffer[sizeof(buffer) - 1] = '\0';
        }
        if (!sendEventJson(buffer)) break; // 또 끊겼으면 다음 접속 때 이어서
        pendingHead = (pendingHead + 1) % PENDING_EVENT_MAX;
        pendingCount--;
        sent++;
    }
    if (sent > 0 || pendingDropped > 0) {
        Serial.printf("[이벤트 보관] 밀린 이벤트 %d건 전송 (칸이 넘쳐 버린 것 %d건)\n", sent, pendingDropped);
    }

    char detail[48];
    if (pendingDropped > 0) {
        snprintf(detail, sizeof(detail), "RECONNECT_SYNC (dropped=%d)", pendingDropped);
        pendingDropped = 0;
    } else {
        snprintf(detail, sizeof(detail), "RECONNECT_SYNC");
    }
    char buffer[256];
    buildEventJson(buffer, sizeof(buffer), stateCode(currentState), detail);
    if (sendEventJson(buffer)) {
        Serial.printf("[MQTT] 재접속 상태 동기화 발행: %s\n", stateCode(currentState));
    }
}
