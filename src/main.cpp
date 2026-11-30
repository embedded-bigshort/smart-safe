#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>         // 저장된 Wi-Fi 이름 읽기 (포털 중 훑기)
#include <WiFiClientSecure.h> // TLS 클라이언트 진단용
#include <ESPmDNS.h>          // 로컬 mDNS (ss-esp32.local)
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

#include "log_serial.h"   // 시리얼 기록을 서버로 — Serial 을 바꿔 끼운다 (⚠ 라이브러리 include 뒤에 둘 것)
#include "pins.h"
#include "config.h"
#include "fsm.h"
#include "lcd.h"
#include "security.h"
#include "fingerprint.h"
#include "notify.h"
#include "keypad.h"
#include "web_admin.h"
#include "debug_telemetry.h"
void logPump();   // 9 «부속 모듈» — 담아 둔 줄을 서버로

// ==========================================
// 1. 하드웨어 핀 배정 (실물 배선 기준)
// ==========================================
// 핀 번호 = include/pins.h

// ▶ 이슈 #2 — 이 묶음(솔레노이드 구동 · 5초 안전 상한 · 걸쇠 신호 OT 읽기: solenoidOn/Off/Guard · otPoll 과 그 값들)을
//   include/solenoid.h · src/solenoid.cpp 로 옮긴다. 동작은 바꾸지 않고 줄만 옮긴다.
//   다른 파일이 쓰는 것(solenoidOn · solenoidOff · solenoidGuard · otPoll · otStable · solenoidOnAt)만 헤더에 내놓고 나머지는 static.
//   keypad.cpp 의 «void solenoidOn();» 선언은 solenoid.h 를 include 하는 것으로 바꾼다. 규칙 = docs/refactoring.md
// ---------- 솔레노이드 구동 (Q1) ----------
// 상태 머신이 SOLENOID_PULSE_MS 만큼만 켠다. 그와 따로, 어떤 길로 켜졌든 SOLENOID_MAX_ON_MS 를 넘기면 loop() 가 끈다(코일 과열을 막는 안전 상한).
const unsigned long SOLENOID_MAX_ON_MS = 5000;  // 판매처 표기 통전 한도 10초 안쪽 (에이전트 판단)
unsigned long solenoidOnAt = 0;    // 켠 시각 — 0 = 꺼짐
bool otSeenRetracted = false;      // 이번 통전 동안 OT 가 0 → 1(걸쇠 들어감)로 바뀐 적이 있는가
unsigned long otRetractedAfterMs = 0;
int otAtSolenoidOn = -1;           // 켤 때의 OT — 이미 1 이었으면 바뀜으로는 확인할 수 없다
int otStable = -1, otRaw = -1;     // 걸쇠 신호 OT (아래 otPoll 이 쓴다)
unsigned long otRawSince = 0;
uint32_t otFlipTotal = 0;          // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)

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
        otFlipTotal++;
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
uint32_t pendingSeqHead = 0;   // 가장 오래된 칸의 일련번호 — 보내는 사이 칸이 넘쳐 밀렸는지 알려고 (통신 태스크)
SemaphoreHandle_t pendingLock = NULL;   // 보관 칸 잠금 — 금고 태스크가 넣고 통신 태스크가 꺼낸다 (docs/tasks.md 규칙 3)

// ---------- 통신 태스크 (docs/tasks.md — 2026-11-29 사용자 결정 «2개로 하고») ----------
// Wi-Fi·설정 화면·OTA·시간 맞추기·MQTT 시작·밀린 사건·시리얼 기록 보내기를 코어 0 에서 따로 돌린다. 금고 태스크(loop)는 이걸 기다리지 않는다.
// 전에는 부팅 때 Wi-Fi 최대 10초 + 시간 맞추기 최대 15초, 무선 업로드 중 내내 loop 전체(키패드·지문·뚜껑 감시)가 멈췄다.
const uint32_t    NET_TASK_STACK = 10240; // 원래 loopTask(8KB) 하나가 하던 몫 + 여유
const UBaseType_t NET_TASK_PRIO  = 1;     // 금고 태스크(loopTask)와 같은 우선순위 — 같은 코어에서 1ms 마다 번갈아 돈다
// 코어 1 — Espressif 는 통신 태스크를 보통 코어 0 에 두지만, 이 아두이노 코어 설정은 코어 0 의 IDLE 을 감시하다 5초 넘게 못 돌면
//   리셋한다(sdkconfig CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0=y · TIMEOUT_S=5 · PANIC=y — 2026-11-29 실측). 무선 업로드 중 ArduinoOTA 가
//   쉬지 않고 받으면 업로드가 리셋으로 막힐 수 있고, 그러면 USB 없이는 펌웨어를 못 바꾼다. 업로드는 코어 1 의 loopTask 에서 검증된 길이다.
//   Wi-Fi 시스템 태스크는 원래대로 코어 0 에서 돈다.
const BaseType_t  NET_TASK_CORE  = 1;
TaskHandle_t netTaskHandle = NULL;
volatile bool otaActive  = false;   // 통신 태스크가 OTA 시작 때 세운다 → 금고 태스크가 출력을 끄고 LCD 안내 (규칙 4 — 부품은 금고 태스크만)
volatile bool netStopped = false;   // 금고 태스크가 12V 끊김으로 Wi-Fi 를 끄기 전에 세운다 → 통신 태스크가 Wi-Fi 를 안 만진다 (규칙 5)
// 1순위로 되돌리기 (명령 MQTT_FAILBACK) — 금고 태스크가 받은 시각을 적고, 통신 태스크가 MQTT_FAILBACK_DELAY_MS 뒤 연결을 끊었다 다시 붙는다
volatile unsigned long mqttFailbackAt = 0;   // 0 = 할 일 없음
const unsigned long MQTT_FAILBACK_DELAY_MS = 1500;   // «받았다» 사건(QoS 1)이 나가고 PUBACK 이 올 틈 (에이전트 판단)
void netTask(void* arg);
int pendingDropped = 0; // 칸이 넘쳐 버린 개수 (다음 접속 때 알린다)

// 강제 개방 경보를 재부팅(전원 끊김) 뒤에도 유지하기 위한 NVS 저장소
Preferences alarmStore;

// Wi-Fi 상태 — 설정 모드(웹 관리 화면이 여는 Wi-Fi — src/web_admin.cpp)는 통신 태스크가 처리한다
bool networkStarted = false;              // OTA·NTP·MQTT 를 시작했는지 (Wi-Fi 가 처음 붙을 때 한 번)
unsigned long lastWifiRetryMs = 0;
const unsigned long WIFI_RETRY_MS = 15000; // Wi-Fi 가 끊겨 있을 때 저장된 네트워크 재시도 간격 (2026-11-28 30초 → 15초 — 핫스팟을 켜고 붙기까지 기다리는 시간을 줄이려고, 에이전트 판단)
const unsigned long WIFI_PORTAL_SCAN_MS = 15000; // 설정 포털이 열린 동안 저장된 Wi-Fi 가 보이는지 훑는 간격 (wifiPortalScanStep)
const unsigned long WIFI_PORTAL_SEC = 180;       // 설정 모드를 열어 두는 시간 (폰이 붙어 있으면 그동안은 닫지 않는다)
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
// 3·4. 논스 중복 검사 · HMAC 서명 검증 = src/security.cpp · include/security.h (2026-11-29 옮김)
// ==========================================

// ==========================================
// 5. 금고 상태 머신 (FSM) 정의
// ==========================================
// 상태 이름(SafeState)·공용 선언 = include/fsm.h

SafeState currentState = STATE_LOCKED;
unsigned long stateTimer = 0;
// 열림 유예·통전·닫힘 확인 시간 = include/config.h (WINDOW_TIMEOUT_MS · SOLENOID_PULSE_MS · CLOSE_HOLD_MS)

// ---------- 뚜껑 스위치 (IO34) — 코드는 아래 «5. 뚜껑 스위치» 바로 위 lidInit()·lidPoll() ----------

// 함수 선언
void changeState(SafeState newState, const char* reason);
void handleSerialMockInput();
void publishEvent(const char* eventType, const char* detail);
void setupWiFi();
void setupOTA();
void initNTP();
void initMqtt();
void processIncomingCommand(const char* jsonStr);
void flushPendingAndSync();
void startNetworkServices(bool atBoot);
const char* stateCode(SafeState s);
uint32_t battUsedS();     // 6-2 — 지금 배터리로 비상 모드에 있던 누적 초 (NVS)
void battReplaced();      // 6-2 — 관리자 메뉴 5 → # (새 배터리)

// ▶ 이슈 #3 — 뚜껑 스위치 «읽기»(lidInit · lidPoll 의 읽기 · 흔들림 거르기 · 열림 대기 떨림 기록)를 include/door_sensor.h · src/door_sensor.cpp 로.
//   lidPoll 안의 판정(열림 대기면 솔레노이드 · 잠김 중이면 강제 개방 · 경보·덜 닫힘에서 닫히면 닫는 중)은 main.cpp 에 남기고,
//   모듈은 «눌림/풀림이 확정됐다» 는 사건만 돌려주게 나눈다 (예: int doorPoll() — 바뀌었으면 0·1, 아니면 -1).
//   lidStable · lidClosedSince 를 쓰는 곳이 여럿이라 읽기 함수로 바꿀지 extern 으로 둘지 정해서 PR 에 적는다. 규칙 = docs/refactoring.md
// ---------- 뚜껑 스위치 (IO34) ----------
// 실물 확인 (2026-11-28 조립 뒤) — 처음에는 스위치를 금고에 달기 전에 만든 코드였고, 조립한 실물로 여닫아 확인했다.
//   열림 대기 «당김» 판정은 2026-11-29 에 0.03초로 바꿨다(LID_PULL_DEBOUNCE_MS — 아래 lidPoll 위 주석).
// 결선 COM·NO (실물 2026-11-28 — 사용자 «그냥 이대로 하는걸로 하자 반대로 하면 되니까»): COM → GND · NO → IO34 · IO34 ↔ 3.3V 10kΩ 풀업.
//   닫힘(레버 눌림) = NO 붙음 → IO34 0 · 열림(뚜껑 들림) = 1 (시험 스케치에서 눌러 둔 동안 0 이 3~4초 이어짐). 입력 전용이라 안쪽 풀업이 없다 → INPUT.
//   선이 빠지면 풀업 때문에 1 = «열림» 으로 읽혀 잠김 중이면 경보가 난다(조용히 «닫힘» 으로 보이지 않는다). 닫혀 있는 동안 풀업으로 약 0.33mA.
// 동작:
//   - 열림 대기(OPENING_WINDOW) 중 닫힘→열림 = 사용자가 뚜껑을 당김 → 솔레노이드 + SOLENOID_ACTIVE("DOOR_PULLED") (시리얼 'o' 와 같다)
//   - 잠김(LOCKED) 중 닫힘→열림 = 강제 개방 → FORCED_ENTRY("ILLEGAL_OPEN_ATTEMPT")
//     — 잠근 직후라도 강제 개방이다 (lidLiftedWhileLocked — 잠근 뒤 15초 유예는 2026-11-30 걷어냄, 그 함수 위 주석)
//   - 열림(OPEN) → 닫는 중(CLOSING)은 스위치가 아니라 «걸쇠 체결» 로만 간다 — 혀가 눌렸다 펴짐 (loop STATE_OPEN ·
//     사용자 2026-11-28 «혀가 눌렸다 펴짐 -> 그후에 스위치가 눌림이 일정 시간 되면 잠김처리»). 스위치만 눌려서는 닫는 중으로 안 간다.
//   - 경보 중 열림→닫힘 = CLOSING("SWITCH_PRESSED") (시리얼 'c' 와 같다 — 경보 해제는 지금까지와 같다)
//   - CLOSING 에서 날값이 흔들림 없이 3초(CLOSE_HOLD_MS) 이어서 눌려 있으면 LOCKED("CLOSED_CONFIRMED") (2026-11-30 — 예전엔 0.2초 거른 값으로 셌다). 5초(AJAR_AFTER_MS) 안에 안 되면 AJAR_WARNING("CLOSE_NOT_CONFIRMED")
//     — 닫힘이 안 되는 경우(잠금고리를 안 걸어 뚜껑이 뜬 상자)를 알리는 마감. 닫는 중에 다시 들려도 CLOSING 에 머문다.
//   - 덜 닫힘(AJAR_WARNING)에서 스위치 날값이 흔들림 없이 0.2초(LID_DEBOUNCE_MS) 넘게 눌리면 CLOSING("SWITCH_PRESSED") — 소리가 멈추고
//     LCD 가 CLOSING 이 된 뒤 3초가 차면 잠김 (2026-11-30, 사용자 «뜨고나서 스위치 눌리면 클로징이 뜨다가 닫혀야 할듯? … 덜닫힘에서
//     눌리고나서 바로 잠금으로 바뀌니까 좀 중간 과정이 빠진 기분이야»). «눌리는 순간» 이 아니라 «지금 이어서 눌려 있나» 를 매 루프
//     보므로(loop STATE_AJAR_WARNING) 눌린 채 덜 닫힘에 갇히지 않는다. 닫는 중 5초 안에 못 잠기면 다시 덜 닫힘 — 디스코드 덜 닫힘 카드는
//     리스너가 같은 금고 경보를 30초에 한 번만 올려 오가도 쌓이지 않는다(ALERT_COOLDOWN_SEC).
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
//     뚜껑 스위치 핀 IO34 가 풀렸을 때 1 로 안 올라가고 떠 있는 것으로 보여(바깥 10kΩ 풀업이 헐거워졌다고 추정 — 2026-11-29 00:32 시리얼 기록)
//     인증해도 «당김» 이 안 잡혀 잠긴 금고를 못 열었다. 인증되면 곧바로 솔레노이드(tempPullNow) · 잠김 중 풀림을 경보로 안 봄.
//     풀업을 고치고 IO34 가 풀림 = 1 로 읽히는 것을 확인하면 다시 false.
//   → 다시 false (2026-11-29 00:5x, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자»): IO34 는 비상 잠 뒤에도 정상이었고(00:48~00:49 실측),
//     못 잡은 까닭을 당길 때 문턱 떨림으로 보고 열림 대기 동안만 당김 판정을 LID_PULL_DEBOUNCE_MS 로 줄였다(lidPoll 위 주석).
// TEMP_LOCK_NO_LID 정의 = include/config.h (키패드 모듈도 쓴다 — 위 주석이 그 사유·경과)
void tempPullNow(const char* via);            // 6-1 — 인증되면 곧바로 당긴 것으로 친다 (TEMP_LOCK_NO_LID 일 때만)
// 흔들림 거르기 — 2026-11-28 30ms → 200ms (사용자 «지금 꽉닫혔고 지글링 떄문아님?» · «그렇게 하고 테스트 해볼꼐»).
//   닫는 중 스위치가 한 번만 풀려도 3초를 다시 세는데, 잠금고리를 걸 때의 떨림이 30ms 로는 «풀림» 으로 잡혀 14:39·14:40 에
//   «덜 닫힘» 이 났다(서버 기록 — 떨림 횟수는 못 셌다). 당김·강제 개방 감지가 0.2초 늦어지는 것은 쓰는 데 차이가 없다(에이전트 판단).
const unsigned long LID_DEBOUNCE_MS = 200;
// 덜 닫힘 마감 — 걸쇠가 체결된 때(CLOSING 에 들어선 때)부터 센다. 15초 → 5초 (2026-11-29, 사용자 «15초는 너무 긴것 같은데
//   한 5초 뒤부터는 덜닫힘으로 판정해서 알림음이랑 lcd 문구가 떠야 할것 같은데?» · 기준 시점은 사용자가 고른 «걸쇠 체결부터»).
//   닫힘 3초가 차야 잠기니 여유는 2초다. 11-29 10:49 뒤 닫는 10번은 모두 체결 1초 안에 눌려 3초에 잠겼다(서버 기록 실측).
const unsigned long AJAR_AFTER_MS   = 5000;
// 걸쇠 체결 (loop STATE_OPEN) — 값은 임시 ⑤⑥ 에서 보드로 본 것 그대로 (에이전트 판단)
const unsigned long LATCH_SETTLE_MS = 300;    // 열림이 된 뒤 걸쇠 신호를 안 보는 시간 — 솔레노이드를 끈 직후 혀가 튀어나오는 것을 «눌림 → 펴짐» 으로 잘못 보지 않게
// 솔레노이드가 놓인 뒤 «짐작으로 다시 걸렸다»(LATCH_AT_CUTOFF)로 보기 전의 갭 — 그동안은 열림으로 둔다 (2026-11-30, 사용자 «솔레노이드가
//   놓인다음에 혀가 눌리는지는 갭을 둬야지 지금 오픈구간이 사라졌잖아» — 값은 에이전트 판단).
//   LATCH_AT_CUTOFF 는 «통전이 끝난 순간 스위치가 눌려 있으면 = 4초 안에 다시 닫았다» 로 봤는데, 그 전제는 «스위치가 풀린 뒤에만 솔레노이드가
//   켜진다» 였다. 강제 작동(FORCE_PULL)과 열림 대기 흔들림 판정(LID_PULL_SUM_MS)은 스위치가 아직 눌림으로 읽히는 채 켜서, 뚜껑이 문턱에서
//   떠 있는 동안 통전이 끝나자마자 «체결» → 잠김이 됐다(11-30 00:31·00:46 강제 작동, 00:55·00:57 비밀번호 — 놓인 뒤 4~5초에 열었는데
//   이미 잠겨 덜 닫힘). 그래서 스위치가 풀린 것을 한 번도 못 본 열림은 이 갭이 지나고, 스위치 날값이 흔들림 없이 CLOSE_HOLD_MS 이어서
//   눌려 있을 때만 다시 걸린 것으로 본다. 그 사이 스위치가 풀리면 평소처럼 열린 것이다.
//   혀 신호(눌림 → 펴짐 LATCH_ENGAGED · 2초 눌린 채 LATCH_HELD)는 갭과 상관없이 곧바로 본다 — 처음 판(efeb117)은 이것까지 막아
//   살살 닫아 혀가 걸렸는데도 50초 동안 열림으로 남았다(11-30 01:14:28~01:15:21).
const unsigned long LATCH_CUTOFF_GAP_MS = 10000;
bool pullSeenOpen = false;   // 이번 통전이 켜진 뒤 스위치가 «풀림» 으로 읽힌 적이 있다 (loop STATE_SOLENOID_ACTIVE) — 있으면 갭 없이 예전 규칙
const unsigned long LATCH_HELD_MS   = 2000;   // 혀가 눌린 채 이만큼 그대로이고 스위치도 눌려 있으면 체결로 본다 (잠금고리를 꽉 걸어 혀가 다시 눌린 채 머묾 — 13:33)
int lidStable = -1, lidRaw = -1;              // IO34 확정값·날값 (0 = 닫힘 · 1 = 열림)
unsigned long lidRawSince = 0;
unsigned long lidClosedSince = 0;             // 날값이 흔들림 없이 눌려 온 시작 시각 (0 = 지금 눌려 있지 않음 — lidPoll 이 날값이 바뀔 때마다 맞춘다) — 시리얼 'c' 도 이 값을 쓴다

void lidInit() {
    pinMode(PIN_LID, INPUT);
    lidStable = lidRaw = digitalRead(PIN_LID);
    unsigned long now = millis();
    lidRawSince = now;
    lidClosedSince = (lidStable == 0) ? (now ? now : 1) : 0;
    Serial.printf("[뚜껑] 처음 IO34=%d (%s) \n", lidStable, lidStable == 0 ? "닫힘 · 레버 눌림" : "열림 · 레버 풀림 또는 스위치 없음");
}

// 열림 대기 동안의 «당김» 판정만 짧게 거른다 (2026-11-29, 사용자 «그렇게 하고 되돌려서 테스트 해보는걸로 하자» — 안은 에이전트).
//   걸쇠가 걸린 채 당기면 뚜껑이 유격만큼만 들려, 그 자리가 스위치 문턱이면 접점이 빠르게 붙었다 떨어진다(사용자가 들은 «딸깍딸깍»).
//   0.2초 «계속 풀림» 이 안 생겨 당김을 못 잡았다고 본다(11-29 00:24~00:31 — `[뚜껑]` 줄 0, 추정). 닫을 때·잠김 중 강제 개방은
//   LID_DEBOUNCE_MS(0.2초) 그대로 — 그 값은 닫을 때 잠금고리 떨림 때문에 넣은 것이다(11-28 14:39 덜 닫힘).
//   열림 대기가 끝나면 그 15초 동안 날값이 몇 번 바뀌었는지 · 풀림이 가장 길게 이어진 시간 · 풀림 누적을 한 줄, 바뀐 적이 있으면
//   처음 바뀐 시각(최대 LID_WIN_FLIP_LOG 개)을 한 줄 더 남긴다(문턱 추정을 확인하려는 것).
const unsigned long LID_PULL_DEBOUNCE_MS = 30;
// 열림 대기 중 «흔들림» 도 당김으로 본다 (2026-11-30, 사용자 «그럼 잡음을 배제하고 열림을 판정 할수는 없는거야? 하드웨어는 멀티미터로 봤는데
//   정상 작동해» → 메인 세션 안에 «그렇게 해» — 방식·값은 에이전트 판단).
//   11-30 00:08~00:24 열림 대기 일곱 번 모두 당겨도 «날값 바뀜 638~863번 · 풀림 가장 길게 36~50 ms» 라 30 ms 판정까지 가는 연속 풀림이
//   한 번도 안 생겨 솔레노이드가 안 켜졌다(서버 기록). 같은 때 잠김 중 당김은 0.2초 판정으로 깨끗이 «열림» 이었다. 원인은 확정 못 함 —
//   레버가 걸쇠 유격 끝에서 문턱에 걸려 떠는 쪽을 의심한다. 그래서 열림 대기 동안만 날값 1(풀림)인 시간을 «이어진 것» 이 아니라
//   «모두 더한 것» 으로도 본다: LID_PULL_SUM_MS 를 넘으면 당긴 것. 15초에 800번이면 풀림 구간이 평균 수십 ms 라 1초 안에 넘고,
//   뚜껑을 안 건드린 대기는 바뀜 0번 · 누적 0 ms 다(00:07:29). 잠김 중 강제 개방·닫힘·덜 닫힘 판정은 그대로.
const unsigned long LID_PULL_SUM_MS = 120;
const uint8_t LID_WIN_FLIP_LOG = 24;  // 대기 끝에 적는 «처음 바뀐 시각» 개수 (시리얼 → 서버 기록 칸이 64줄이라 한 줄로)
unsigned long lidWinAt = 0;           // 지켜보는 열림 대기의 시작 시각(stateTimer) — 0 = 지켜보는 중 아님
uint16_t lidWinFlips = 0;             // 그동안 날값이 바뀐 횟수
uint32_t lidFlipTotal = 0;            // 날값이 바뀐 횟수 (쌓이기만 — 디버그 모드가 구간마다 차를 본다)
uint16_t lidSecFlips = 0;             // ⚠ 진단 — 상태와 상관없이 날값이 바뀐 횟수 (v12Poll 이 1초마다 찍고 지운다 · 2026-11-30 9V 에서 뚜껑을 못 잡은 까닭 재기)
unsigned long lidWinMaxOpenMs = 0;    // 날값 1(풀림)이 가장 길게 이어진 시간
unsigned long lidWinOpenSumMs = 0;    // 날값 1(풀림)인 시간을 모두 더한 것 (끝난 구간만 — 지금 이어지는 몫은 lidWinOpenNow 로)
int lidWinStartRaw = -1;              // 대기 시작 때 날값 (처음 바뀐 시각 줄의 시작값)
uint16_t lidWinFlipAt[LID_WIN_FLIP_LOG];   // 처음 바뀐 시각들 (대기 시작부터 ms — 값은 번갈아라 안 적는다)

// 지금 이어지는 풀림 구간 중 이번 대기 안에 든 몫 — 대기 전부터 풀려 있었으면 대기 시작부터 센다
static unsigned long lidWinOpenNow(unsigned long now) {
    if (lidRaw != 1) return 0;
    unsigned long from = ((long)(lidRawSince - lidWinAt) < 0) ? lidWinAt : lidRawSince;
    return now - from;
}

// 잠김 중 뚜껑이 들림 (lidPoll · 시리얼 'o') — 언제든 강제 개방. 이슈 #3 으로 판정이 옮겨 가도 이 함수 하나를 부르면 된다.
//   잠근 직후라도 덜 닫힘으로 바꾸지 않는다 (2026-11-30, 사용자 «강제 개방일떄 덜닫혔다고 알리는 로직은 잘못되었다 그부분만 개선 하면 될듯?»).
//   11-29 밤에 «사람이 닫아 잠근 지 15초 안 들림 = 덜 닫힘» 을 넣었는데(22:27 처럼 잠금고리 없이 손으로 눌러 잠근 뒤 손을 떼면 경보가 나서),
//   센서로는 그 경우와 진짜 강제 개방을 가를 수 없어 경보 뒤 다시 닫아 잠근 직후 든 것까지 덜 닫힘이 됐다(11-30 01:06:16 · 01:07:09 실측).
//   그래서 유예는 걷어내고, 잠근 지 2분 안의 경보에는 기록에 «최근 잠금» 만 붙인다 (경보 패널 표준 CP-01 «Recent Closing» 과 같은 생각).
void lidLiftedWhileLocked(unsigned long now) {
    unsigned long sinceLock = now - stateTimer;   // 잠김에 들어선 뒤 지난 시간 (changeState 가 stateTimer 를 맞춘다)
    Serial.printf("[뚜껑] 잠김 중 들림 — 잠김에 들어선 지 %lu초%s → 강제 개방 경보\n",
                  sinceLock / 1000, sinceLock < 120000UL ? " (최근 잠금 · 2분 안)" : "");
    changeState(STATE_FORCED_ENTRY, "ILLEGAL_OPEN_ATTEMPT");
}

// loop() 에서 부른다 — 확정값이 바뀔 때만 동작하고 기록한다
void lidPoll() {
    int v = digitalRead(PIN_LID);
    unsigned long now = millis();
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
        // 닫힘 3초(닫는 중·덜 닫힘 → 잠김)는 «흔들림 없이» 눌린 시간으로 센다 — 날값이 풀림으로 바뀌면 곧바로 지우고, 눌림으로 바뀐 때부터 다시 센다.
        //   (2026-11-30 01:20, 사용자 «스위치가 안눌렸는데 지금 눌렸다는 판정을 지나서 강제열림 판정으로 들어가 버리는데 고쳐줘».
        //    뚜껑이 잠금고리 없이 뜬 높이가 스위치 문턱이라 날값이 흔들리면, 0.2초 거른 값(lidStable)은 0.2초 이어진 풀림이 안 생겨
        //    «눌림» 에 머문다 — 그 값으로 3초를 세 01:20:27 잠김 → 01:20:29 풀림 → 강제 개방이 됐다. 이제는 덜 닫힘으로 간다)
        lidClosedSince = (v == 0) ? (now ? now : 1) : 0;
    }
    if (window) {
        unsigned long openNow = lidWinOpenNow(now);
        if (openNow > lidWinMaxOpenMs) lidWinMaxOpenMs = openNow;
        // 흔들림 — 풀림을 모두 더해 LID_PULL_SUM_MS 를 넘으면 당긴 것 (연속 30 ms 판정보다 먼저 와도 같은 길)
        if (lidWinOpenSumMs + openNow >= LID_PULL_SUM_MS) {
            Serial.printf("[뚜껑] 열림 대기 중 흔들림 — 풀림 누적 %lu ms · 바뀜 %u번 → 당긴 것으로 보고 솔레노이드를 켭니다\n",
                          lidWinOpenSumMs + openNow, (unsigned)lidWinFlips);
            lidClosedSince = 0;
            solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 loop() 의 상태 머신 · 안전 상한)
            changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
            return;
        }
    }
    if (flipped) return;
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
                lidLiftedWhileLocked(now);
            }
        }
    } else {        // 열림 → 닫힘
        if (lidClosedSince == 0) lidClosedSince = now ? now : 1;   // 날값이 눌림으로 바뀐 때 이미 맞춰 둠 — 0.2초 늦게 덮어쓰지 않는다
        // 열림(OPEN)은 여기서 넘기지 않는다 — 걸쇠 체결이 먼저다 (loop STATE_OPEN)
        // 덜 닫힘은 여기서 넘기지 않는다 — loop STATE_AJAR_WARNING 이 «이어서 눌려 있나» 를 보고 닫는 중으로 넘긴다 (위 «동작» 주석)
        if (currentState == STATE_FORCED_ENTRY) {
            changeState(STATE_CLOSING, "SWITCH_PRESSED");
        }
    }
}

// ==========================================
// 5-1. LCD 상태 표시 = src/lcd.cpp · include/lcd.h (2026-11-29 옮김)
// ==========================================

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

// ==========================================
// 6. 지문 인식 (AS608) — 등록·인식·잠금 해제 = src/fingerprint.cpp · include/fingerprint.h (2026-11-29 옮김)
// ==========================================

// ==========================================
// 6-1. 키패드 (4×4) · 비밀번호 열기 = src/keypad.cpp · include/keypad.h (2026-11-29 옮김)
// ==========================================

// ==========================================
// 6-2. 12V 감지 (IO36) · 9V 비상 동작
// ==========================================
// 감지 = 시험 스케치 v2.8 과 같다 — analogReadMilliVolts 8번 평균, 1500mV 를 넘으면 12V 있음 · 800mV 밑이면 없음 (그 사이는 앞 판정 유지).
//   10k/2.2k 분압이라 입력 전압 ≈ 읽은 값 × 5.55 (실측 2026-11-21: 2028~2045 mV ≈ 11.2V).
// 비상 동작 — 사용자 결정 2026-11-27 «감지는 모든 전장을 비활성화 하되 최소한의 전력으로만 이용되게 부저나 RGB 의 빨간색을 잠깐씩 울리고 켜지게 하는 방식으로»
//   · 전원 방침(단전 때 솔레노이드는 포기하고 딥슬립, 통신은 «전원 끊김» 알릴 때만):
//   12V 가 «있다가» 끊기면(V12_LOSS_CONFIRM_MS 동안 계속 없음) → 솔레노이드·부저 끔 · LCD 백라이트·RGB 끔 → Wi-Fi 가 붙어 있으면
//   «전원 끊김»(POWER_LOST) 을 한 번 보냄 → Wi-Fi 끔 → 딥슬립. EMERGENCY_CHECK_MS 마다 깨어나 12V 를 보고, EMERGENCY_INDICATE_MS 마다
//   RGB 빨강을 잠깐 켜고 부저를 짧게 한 번 울린 뒤 다시 잔다. 깨어났을 때 12V 가 돌아와 있으면 정상 부팅으로 이어가고 «전원 돌아옴»(POWER_RESTORED) 을 한 번 보낸다
//   (detail «12V_BACK mv=<IO36 mV> slept_s=<비상 모드로 지낸 초>» — 비상 중이었다는 것·들어간 시각은 RTC 메모리에 둔다. 서버에 붙기 전이면 보관했다 보낸다).
//   ⚠ 깨는 주기·빨강·소리 길이는 사용자 2026-11-27 «적절히 임시로 설정 하고 테스트 안됨 필요 하다 라는 메시지남겨두면 됨» 에 따른 임시값이다
//     — 보드 시험 안 됨, 시험 필요 (9V 배터리를 끼운 12단계 · 깨어날 때마다 드는 전기는 «멀티미터만 쓴다» 측정으로 같이 본다).
//   - 부팅 때부터 12V 가 없으면(USB 만 꽂은 개발 중 · 배터리만으로 켬) 비상 모드에 들어가지 않는다 — USB 로 개발하는 동안 금고가 잠들어 버리지 않게 (에이전트 판단).
//   - 깨움 = 타이머(보장) + IO36 ext0(12V 가 돌아오면 바로 깨우려는 것). 분압 전압 약 2.0V 가 디지털 HIGH 보장 문턱(0.75×3.3V ≈ 2.5V) 아래라
//     ext0 는 안 깰 수 있다 — 그때는 타이머가 잡는다. 확실히 하려면 2.2k 자리를 2.2k+1k 로 (그러면 ADC 문턱도 다시 정해야 함).
//   - 잠든 동안에도 LCD·지문 센서·레벨 변환기는 5V·3.3V 줄에서 전기를 먹는다 (끊을 부하 스위치가 없다 — 아직 해결하지 않음).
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
// 문턱은 2026-11-30 실측으로 다시 잡았다. 전에는 시험 스케치와 같은 1500·800 이었는데, DC 잭을 뽑아도 IO36 이 0 으로
//   떨어지지 않고 9V 배터리 쪽 전압(다이오드 하나 뺀 값)을 읽어 1519~1549 mV(입력 약 8.4~8.6V)에 머물렀다 → 1500 이상이라
//   «12V 있음» 으로 남아 끊김을 끝까지 몰랐다(02:20:48~02:21:18 서버 기록). 평소 12V 는 1979~2037 mV.
//   그 사이에 둔다: 1850 이상 = 있음 · 1750 아래 1초 = 끊김 · 그 사이 = 앞 판정 유지 (에이전트 판단 — 양쪽 여유 약 130~200 mV.
//   어댑터나 배터리 종류를 바꾸면 «[전원] IO36 … mV» 기록 줄로 다시 볼 것).
const int      V12_PRESENT_MV = 1850;
const int      V12_ABSENT_MV  = 1750;
const float    V12_DIVIDER    = (10.0f + 2.2f) / 2.2f;
const unsigned long V12_POLL_MS          = 200;
const int      V12_LOG_NORMAL_MV = 1900;            // 이 값 아래면 «평소 12V 아님» 으로 보고 10초마다 IO36 값을 찍는다 (기록용 — 판정에는 안 씀)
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

// ⚠ 시험 — 배터리로도 깨어 있기 (2026-11-30 사용자 «알카라인으로 바꾼거니까 와이파이 유지해서 문제없이 되는지 한번 확인 해줘
//   펌웨어를 그렇게 해서 고쳐서 만들어봐»). true 면 12V 가 끊겨도 «전원 끊김» 을 보낸 뒤 Wi-Fi·뚜껑·키패드·지문을 그대로 두고
//   깨어 있는다 — 잠김 중 뚜껑이 들리면 평소처럼 강제 개방 알림이 나간다. 솔레노이드는 12V 줄에만 있어 못 쓰므로 열림은 막는다.
//   배터리 쪽 IO36 이 BATT_ONLINE_FLOOR_MV 아래로 1초 이어지면 원래대로 Wi-Fi 를 끄고 비상 잠. 처져서 재부팅되면 원래의
//   브라운아웃 길(setup 의 비상 갈래)로 간다. false 면 예전 그대로(알림 뒤 Wi-Fi 끄고 비상 잠).
//   계기: 새 알카라인 + 5V 쪽 1000µF 로 DC 잭을 30초 뽑은 동안 Wi-Fi 를 켠 채 재부팅 없이 버텼다(2026-11-30 02:20 실측).
const bool TEMP_BATTERY_STAY_ONLINE = true;
const int  BATT_ONLINE_FLOOR_MV = 1300;   // 임시값 — 입력 약 7.2V. 새 알카라인일 때 1519~1549 mV(실측). LM2596 이 버틸 입력 아래로 가기 전에 잠든다 (에이전트 판단)
const int  V12_EXT0_SAFE_MV = 800;        // ext0 는 IO36 이 확실히 LOW 일 때만 건다 (enterEmergencySleep 주석 — 배터리 쪽 1.5V 에서 걸면 헛깸)
bool battOnline = false;                  // 12V 없이 배터리로 깨어 있는 중
unsigned long battOnlineSinceMs = 0, battOnlineLastIndicate = 0, battFloorSince = 0;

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
int v12LastMv = -1;                                 // 마지막으로 읽은 IO36 mV (디버그 모드가 읽는다)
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

// lcdBacklightOff = src/lcd.cpp

// lcdEmergencyScreen = src/lcd.cpp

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
    if (mv < V12_EXT0_SAFE_MV) esp_sleep_enable_ext0_wakeup(GPIO_NUM_36, 1);   // 2026-11-30 문턱을 올리며 V12_ABSENT_MV 를 같이 쓰다 1.5V 에서도 걸렸다 — 따로 둔다
    Serial.flush();
    esp_deep_sleep_start();
}

void emergencySleepAfterLoss(int mv, int64_t sinceS);

// 정상 동작 중 12V 끊김을 확인했을 때 — 출력 끄기 → «전원 끊김» 한 번 → Wi-Fi 끄기 → 비상 표시 → 딥슬립
//   (⚠ 시험 TEMP_BATTERY_STAY_ONLINE 이면 «전원 끊김» 뒤 잠들지 않고 배터리로 깨어 있는다)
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
    if (TEMP_BATTERY_STAY_ONLINE) {
        // ⚠ 시험 — 잠들지 않고 배터리로 깨어 있는다 (위 TEMP_BATTERY_STAY_ONLINE 주석). LCD 비상 화면은 지우고 평소 화면(1줄 배터리 그림)으로
        Serial.printf("[전원] «전원 끊김»(POWER_LOST) 알림 %s · ⚠ 시험 — 배터리로 깨어 있습니다 (Wi-Fi·뚜껑·키패드·지문 그대로 · 열림은 막음 · IO36 %d mV 아래 1초면 비상 잠)\n",
                      result, BATT_ONLINE_FLOOR_MV);
        battOnline = true;
        battOnlineSinceMs = millis();
        battOnlineLastIndicate = 0;
        battFloorSince = 0;
        v12Present = false;
        lcdSetBacklight(true);   // 비상 화면이 끈 백라이트를 다시 켜고 평소 화면으로 (1줄 끝 배터리 그림은 v12Present 가 본다)
        lcdRefresh();
        lcdNote("ON 9V BATTERY", 5000);
        return;
    }
    Serial.printf("[전원] «전원 끊김»(POWER_LOST) 알림 %s · %lu초마다 깨어나 12V 를 보고, %lu초마다 빨강 %lu ms·소리 %lu ms 로 알립니다\n",
                  result, EMERGENCY_CHECK_MS / 1000, EMERGENCY_INDICATE_MS / 1000, EMERGENCY_RED_MS, EMERGENCY_BEEP_MS);
    emergencySleepAfterLoss(mv, (int64_t)time(nullptr));
}

// 12V 가 끊긴 뒤 Wi-Fi 를 끄고 비상 잠으로 — sinceS = 비상(배터리)에 들어간 시각 (배터리로 깨어 있다 넘어오면 그만큼 앞)
void emergencySleepAfterLoss(int mv, int64_t sinceS) {
    battOnline = false;
    netStopped = true;            // 통신 태스크가 Wi-Fi 를 더 만지지 않게 (docs/tasks.md 규칙 5)
    vTaskDelay(pdMS_TO_TICKS(30)); // 하던 한 차례를 끝낼 틈
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    emergencyWakes = 0;
    emergencyActive = true;
    emergencyViaBrownout = false;
    emergencySinceS = sinceS;
    lcdEmergencyScreen();   // 상태 + 배터리 그림 · «OFFLINE: NO 12V» 를 쓰고 백라이트 끔 (배터리로 깨어 있다 넘어올 때도)
    emergencyIndicate();
    emergencyLastIndicateMs = sysNowMs();
    enterEmergencySleep(mv);
}

// loop() 에서 부른다 — 12V 가 들어오고 끊기는 것과 IO36 값이 움직인 것만 기록 (평소 12V 에서는 주기 출력이 없다)
void v12Poll() {
    unsigned long now = millis();
    if (now - v12LastPoll < V12_POLL_MS) return;
    v12LastPoll = now;
    int mv = read12mv();
    v12LastMv = mv;
    // IO36 값 기록 (2026-11-30 — DC 잭을 뽑아도 끊김을 못 알아챈 까닭을 재려고. 사용자 «… 값을 뽑을수 있게 니가 셋팅하고
    //   내가 일정시간 뽑아봐?»). 아무 일 없을 때는 찍지 않는다: 마지막으로 찍은 값에서 100 mV 넘게 움직였을 때,
    //   또는 평소 12V(약 2000 mV)보다 낮은 동안 10초마다 한 줄. 1초에 한 줄을 넘지 않는다.
    static int v12LoggedMv = -1;
    static unsigned long v12LoggedAt = 0;
    bool moved = v12LoggedMv < 0 || abs(mv - v12LoggedMv) >= 100;
    bool lowHeartbeat = mv < V12_LOG_NORMAL_MV && now - v12LoggedAt >= 10000;
    if ((moved || lowHeartbeat) && now - v12LoggedAt >= 1000) {
        Serial.printf("[전원] IO36 %d mV(입력 약 %.1fV) · 판정 %s\n", mv, mv * V12_DIVIDER / 1000.0f,
                      mv >= V12_PRESENT_MV ? "12V 있음" : mv >= V12_ABSENT_MV ? "가운데 — 앞 판정 유지" : "없음 쪽");
        v12LoggedMv = mv;
        v12LoggedAt = now;
    }
    // ⚠ 진단 — 뚜껑 스위치 1초 요약: 배터리로 깨어 있는 동안은 늘, 12V 일 때는 날값이 움직였을 때만 (2026-11-30 9V 에서 뚜껑을
    //   들어도 강제 개방이 안 잡혔다 — 흔들려서 200 ms 판정을 못 넘는지, 풀업이 없어 0 에 붙어 있는지 가르려고)
    static unsigned long lidSecAt = 0;
    if (now - lidSecAt >= 1000) {
        if (battOnline || lidSecFlips > 0) {
            Serial.printf("[뚜껑] (진단) 1초 동안 날값 바뀜 %u번 · 지금 날값 %d · 확정 %d · %s · 상태 %s\n",
                          (unsigned)lidSecFlips, lidRaw, lidStable, battOnline ? "배터리" : "12V", stateCode(currentState));
        }
        lidSecFlips = 0;
        lidSecAt = now;
    }
    if (mv >= V12_PRESENT_MV) {
        if (!v12Present && battOnline) {
            // ⚠ 시험 — 배터리로 깨어 있다가 12V 가 돌아옴: 버틴 시간을 배터리 누적에 더하고 «전원 돌아옴» (꼴은 비상 잠에서 돌아올 때와 같다 + online=1)
            unsigned long onS = (now - battOnlineSinceMs) / 1000;
            uint32_t battS = battUsedS() + (uint32_t)onS;
            battStore(battS);
            battOnline = false;
            char detail[80];
            snprintf(detail, sizeof(detail), "12V_BACK mv=%d slept_s=%lu batt_s=%lu online=1", mv, onS, (unsigned long)battS);
            Serial.printf("[전원] «전원 돌아옴»(POWER_RESTORED) — %s · 배터리로 깨어 있던 %lu초\n", detail, onS);
            publishEvent("POWER_RESTORED", detail);
        }
        if (!v12Present) {
            v12Present = true;
            Serial.printf("[전원] 12V 들어옴 — IO36 %d mV(입력 약 %.1fV) · LCD 배터리 그림 내림 · «12V RESTORED» 5초\n", mv, mv * V12_DIVIDER / 1000.0f);
            lcdNote("12V RESTORED", 5000);
        }
        v12LowSince = 0;
        return;
    }
    if (battOnline) {
        // ⚠ 시험 — 배터리로 깨어 있는 동안: 5초마다 빨강·삑(비상 잠 때와 같은 표시) · 배터리 쪽이 바닥 문턱 아래로 1초면 원래대로 비상 잠
        if (now - battOnlineLastIndicate >= EMERGENCY_INDICATE_MS) {
            battOnlineLastIndicate = now;
            rgbWrite(255, 0, 0);
            ledcWriteTone(LEDC_CH_BUZZER, BUZZER_HZ);
            delay(EMERGENCY_BEEP_MS);
            buzzOff();
            if (EMERGENCY_RED_MS > EMERGENCY_BEEP_MS) delay(EMERGENCY_RED_MS - EMERGENCY_BEEP_MS);
            rgbWrite(0, 0, 0);   // 다음 notifyTick 이 상태 색을 다시 칠한다
        }
        if (mv >= BATT_ONLINE_FLOOR_MV) {
            battFloorSince = 0;
        } else if (battFloorSince == 0) {
            battFloorSince = now ? now : 1;
        } else if (now - battFloorSince >= V12_LOSS_CONFIRM_MS) {
            unsigned long onS = (now - battOnlineSinceMs) / 1000;
            Serial.printf("[전원] ⚠ 시험 — 배터리 쪽 IO36 %d mV(입력 약 %.1fV)가 %d mV 아래로 이어짐 · 배터리로 깨어 있던 %lu초 뒤 비상 잠으로 넘어갑니다\n",
                          mv, mv * V12_DIVIDER / 1000.0f, BATT_ONLINE_FLOOR_MV, onS);
            emergencySleepAfterLoss(mv, (int64_t)time(nullptr) - (int64_t)onS);   // 돌아오면 slept_s 에 깨어 있던 시간까지 든다
        }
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
// 원격 재부팅 표시 — RTC 메모리의 이 칸은 펌웨어 재시작(ESP.restart)에는 지워지지 않아, 다시 켠 뒤 «왜 다시 켰나» 를 찍는다
#define REMOTE_REBOOT_MAGIC 0x52425430UL
RTC_NOINIT_ATTR uint32_t remoteRebootMark;
const unsigned long REMOTE_REBOOT_DELAY_MS = 2000;   // 응답 이벤트를 브로커로 보낼 틈 (통신 태스크가 보낸다)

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
    // 일회용 비밀번호 발급 명령은 이름만 찍는다 — 뒤에 붙은 암호문을 시리얼(→ 서버 기록)에 남기지 않게
    bool tempPinCmd = strncmp(cmd, "PIN_TEMP_SET:", 13) == 0;
    Serial.printf("[명령 집행] 유효 명령 '%s' (발신원: %s) 집행 시작\n", tempPinCmd ? "PIN_TEMP_SET:…" : cmd, source);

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
    } else if (strcmp(cmd, "REBOOT") == 0) {
        // 원격 재부팅 — 서버는 디스코드 «세부 설정» 의 관리자 버튼에서만 보낸다 (사용자 2026-11-29 «원격 재부팅 이건 디코에도 만들어 넣어야 할듯함»
        //   → 안 «관리자만 · 잠김일 때만 · 세부 설정 안» 에 «그렇게해»). 잠김일 때만 받는 이유: 다시 켜면 늘 잠김으로 시작해서,
        //   열린 채 다시 켜면 뚜껑이 열린 채 «잠김» 이 된다 (2026-11-29 열린 채 무선 업로드했을 때 실제로 그랬다)
        if (currentState == STATE_LOCKED) {
            publishEvent(stateCode(currentState), "REMOTE_REBOOT");
            Serial.printf("[명령 집행] 원격 재부팅 — 응답을 보내고 %lu초 뒤 다시 켭니다\n", REMOTE_REBOOT_DELAY_MS / 1000);
            lcdNote("REBOOTING...", 10000);
            notifyAllOff();
            remoteRebootMark = REMOTE_REBOOT_MAGIC;
            delay(REMOTE_REBOOT_DELAY_MS);   // 금고 태스크만 멈춘다 — 잠김이라 움직일 부품이 없다
            ESP.restart();
        } else {
            Serial.printf("[안내] 원격 재부팅은 잠김일 때만 받습니다 (지금 %s) — 다시 켜지 않았습니다\n", stateCode(currentState));
            publishEvent(stateCode(currentState), "REMOTE_REBOOT_REFUSED");
        }
    } else if (strcmp(cmd, "FORCE_PULL") == 0) {
        // ⚠ 임시 — 디스코드 «⚡ 솔레노이드 강제 작동» (사유·뺄 때 = include/config.h TEMP_REMOTE_FORCE_PULL 주석).
        //   뚜껑 스위치와 상관없이 tempPullNow 와 같은 길로 솔레노이드 SOLENOID_PULSE_MS → 뒤는 기존대로(통전 끝 → 열림 → 걸쇠 → 닫는 중 → 잠김).
        //   잠김·열림 대기일 때만 받는다 — 그 밖의 상태(열림·닫는 중·경보 중)에는 걸쇠를 풀 까닭이 없다. 안전 상한 SOLENOID_MAX_ON_MS 는 그대로.
        //   «받았다» 를 지금 상태 그대로 먼저 보낸다 — 서버는 이것으로 누른 사람에게 답하고, 리스너는 기록 카드 한 장을 올린다.
        if (TEMP_REMOTE_FORCE_PULL && !battOnline && (currentState == STATE_LOCKED || currentState == STATE_OPENING_WINDOW)) {
            publishEvent(stateCode(currentState), "REMOTE_FORCE_PULL");
            Serial.printf("[명령 집행] ⚠ 임시 — 디스코드 강제 솔레노이드: 뚜껑 스위치 없이 %lu초 켭니다\n", SOLENOID_PULSE_MS / 1000);
            if (currentState == STATE_LOCKED) changeState(STATE_OPENING_WINDOW, "REMOTE_FORCE_PULL");
            lidClosedSince = 0;
            solenoidOn();   // 솔레노이드 통전 SOLENOID_PULSE_MS (끄는 것은 loop() 의 상태 머신 · 안전 상한)
            changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
        } else {
            Serial.printf("[안내] 강제 솔레노이드는 잠김·열림 대기일 때만 (지금 %s)%s\n", stateCode(currentState),
                          battOnline ? " · 12V 없음 — 솔레노이드가 안 움직임" : TEMP_REMOTE_FORCE_PULL ? "" : " · TEMP_REMOTE_FORCE_PULL 꺼짐");
            publishEvent(stateCode(currentState), "REMOTE_FORCE_PULL_REFUSED");
        }
    } else if (strcmp(cmd, "MQTT_FAILBACK") == 0) {
        // 1순위로 되돌리기 — 금고는 wss://safe.hwaserbit.kr/mqtt 하나로 붙고 워커는 접속을 맺는 순간에만 1순위·2순위를 고른다.
        //   한 번 2순위에 붙으면 끊기기 전까지 2순위에 남아, 1순위가 살아나도 돌아오지 않았다 (2026-11-30 16:30 — 패널 «연결됨 · 클라우드»).
        //   1순위 서버가 «금고가 2순위에 60초 넘게 · 잠김» 일 때 보낸다 (서버 _failback_watch). 받으면 «받았다» 를 보내고 통신 태스크가
        //   연결을 끊었다 다시 붙는다 → 워커가 1순위로 넘긴다. 다시 붙는 동안 금고 태스크가 1~4초 멈출 수 있어(TLS 접속 — 디버그 모드 점검
        //   2026-11-30) 잠김 · 솔레노이드 꺼짐 · 배터리 상시 연결 아님 · 업로드 중 아님일 때만 받는다 (서버 쪽 판단과 함께 — 사용자가 뒤집을 수 있음).
        const char* why = currentState != STATE_LOCKED ? "잠김 아님" : solenoidOnAt != 0 ? "솔레노이드 켜짐"
                        : battOnline ? "배터리로 깨어 있음" : otaActive ? "업로드 중" : mqttFailbackAt ? "이미 되돌리는 중" : NULL;
        if (why == NULL) {
            publishEvent(stateCode(currentState), "REMOTE_MQTT_FAILBACK");
            Serial.printf("[MQTT] 1순위로 되돌리기 — 받았다는 사건을 보내고 %lu ms 뒤 연결을 끊었다 다시 붙습니다 (워커가 1순위로 넘김)\n",
                          MQTT_FAILBACK_DELAY_MS);
            unsigned long t = millis();
            mqttFailbackAt = t ? t : 1;
        } else {
            Serial.printf("[MQTT] 1순위로 되돌리기 거절 — %s (상태 %s)\n", why, stateCode(currentState));
            publishEvent(stateCode(currentState), "REMOTE_MQTT_FAILBACK_REFUSED");
        }
    } else if (strcmp(cmd, "DEBUG_ON") == 0 || strcmp(cmd, "DEBUG_OFF") == 0) {
        // 전체 디버그 모드 켜기·끄기 (include/debug_telemetry.h) — 값을 보내기만 하고 부품은 안 움직여서 상태와 상관없이 받는다.
        //   «받았다» 를 지금 상태 그대로 보낸다 — 서버는 이것으로 누른 사람에게 답하고, 리스너는 기록 카드 한 장을 올린다.
        bool on = strcmp(cmd, "DEBUG_ON") == 0;
        dbgSet(on, source);
        publishEvent(stateCode(currentState), on ? "REMOTE_DEBUG_ON" : "REMOTE_DEBUG_OFF");
    } else if (strncmp(cmd, "WEB_CODE_SET:", 13) == 0) {
        // 디스코드 «🔔 알림 설정 → 🌐 웹 관리 코드» — 서버가 만든 6자리를 기기 키로 가려 보낸다 (풀기·범위·시간은 src/web_admin.cpp)
        webCodeSetCommand(cmd + 13, timestamp, nonce);
    } else if (strncmp(cmd, "LINK_OK:", 8) == 0) {
        // 디스코드 «/연결» — 서버가 연결 코드를 확인해 이 금고를 그 디코 서버에 묶었다 (저장·LCD 는 src/web_admin.cpp)
        webLinkCommand(cmd + 8);
    } else if (strcmp(cmd, "FP_SYNC") == 0) {
        // 서버가 목록을 다시 달라고 함 (서버가 새로 켜졌을 때 등) — 지문·비번 칸 목록만 보낸다. 서버 표(FP_ROW)는 아직 받지 않는다
        fpSendSlots();
        pinSendSlots();
    } else if (tempPinCmd) {
        // 디스코드 «🔑 일회용 비밀번호» — 암호문은 이 명령 자신의 timestamp·nonce 로 푼다 (src/keypad.cpp «일회용 비밀번호» 주석)
        tempPinSetCommand(cmd + 13, timestamp, nonce);
    } else if (strncmp(cmd, "PIN_TEMP_CLEAR:", 15) == 0) {
        tempPinClearCommand(cmd + 15);
    }
}

// 웹 관리 화면이 넘긴 명령 (금고 태스크 — src/web_admin.cpp webSafeStep 이 부른다). 판정은 원격 명령과 같은 자리에 둔다
//   ⚠ 초안 — 보드 시험 전. 누가 무엇을 할 수 있는지는 웹 쪽 문이 먼저 가른다: 열기 = «열기 포함» 코드로 연 세션만 ·
//   강제 잠금·다시 켜기 = 로그인한 세션 모두 (사용자 2026-11-29 «열고 잠그는 기능은 넣되 보안을 관리자 비번과 디스코드에서 … OTP»).
//   다시 켜기는 잠김일 때만 받는다(원격 재부팅과 같은 이유). 열기·잠금 이유 이름(WEB_ADMIN_UNLOCK·WEB_ADMIN_SEAL)은 리스너 표에
//   아직 없어 «확인 안 된 방법» 카드로 뜬다 — 리스너 OPEN_METHOD·LOCK_METHOD 에 한 줄씩 더할 것 (서버 쪽, 임시 비밀번호 작업 뒤).
int webCommand(uint8_t job) {
    if (job == WEB_JOB_REBOOT) {
        if (currentState != STATE_LOCKED) return WEB_REFUSED_STATE;
        Serial.println("[웹] 관리자가 «금고 다시 켜기» 를 눌렀습니다 — 잠김이라 1.5초 뒤 다시 켭니다");
        lcdNote("REBOOTING...", 10000);
        notifyAllOff();
        return WEB_DONE;
    }
    if (job == WEB_JOB_UNLOCK) {
        if (currentState != STATE_LOCKED) return WEB_REFUSED_STATE;
        changeState(STATE_OPENING_WINDOW, "WEB_ADMIN_UNLOCK");
        tempPullNow("웹 관리 화면");   // ⚠ 임시 ③ — TEMP_LOCK_NO_LID 일 때만
        return WEB_DONE;
    }
    if (job == WEB_JOB_SEAL) {
        changeState(STATE_LOCKED, "WEB_ADMIN_SEAL");   // 통전 중이었으면 changeState 가 끈다
        return WEB_DONE;
    }
    return WEB_REFUSED_STATE;
}

// ==========================================
// 8. setup() 및 loop()
// ==========================================
void setup() {
    // 출력은 맨 먼저 LOW — 게이트 10kΩ 풀다운이 이미 잡고 있지만 한 번 더 (부팅 순간 솔레노이드가 열리지 않게)
    pinMode(PIN_SOLENOID, OUTPUT);
    digitalWrite(PIN_SOLENOID, LOW);
    logInit();   // 시리얼 줄을 서버로 보낼 칸 — 이 뒤로 찍는 줄부터 담긴다
    if (pendingLock == NULL) pendingLock = xSemaphoreCreateMutex();   // 사건 보관 칸 잠금 (통신 태스크와 나눠 씀)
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
        lcdSetBacklight(false);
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
    if (bootReset == ESP_RST_SW && remoteRebootMark == REMOTE_REBOOT_MAGIC) {
        Serial.println("[부팅] 디스코드 원격 재부팅으로 다시 켰습니다 (누른 사람은 서버 기록에)");
    }
    remoteRebootMark = 0;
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
    lidInit();   // 뚜껑 스위치 IO34 (5 절 «뚜껑 스위치»)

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

    // 통신(Wi-Fi·OTA·시간 맞추기·MQTT)은 통신 태스크가 맡는다 — setup 은 Wi-Fi 를 기다리지 않고 곧바로 금고 동작으로 들어간다 (docs/tasks.md)
    BaseType_t netOk = xTaskCreatePinnedToCore(netTask, "net", NET_TASK_STACK, NULL, NET_TASK_PRIO, &netTaskHandle, NET_TASK_CORE);
    Serial.printf("[태스크] 통신 태스크 %s (코어 %d · 우선순위 %u · 스택 %lu) — 금고 태스크(loop)는 코어 %d\n",
                  netOk == pdPASS ? "시작" : "못 만듦", (int)NET_TASK_CORE, (unsigned)NET_TASK_PRIO, (unsigned long)NET_TASK_STACK, xPortGetCoreID());

    lcdRefresh();   // 부팅 안내를 지우고 지금 상태로
    if (powerRestored) lcdNote("12V RESTORED", 5000);

    // [디버그 모드] 켜 둔 채 재부팅했으면 다시 켠다 (include/debug_telemetry.h)
    dbgInit();   // 비상 모드에서 12V 가 돌아와 켜졌다 (디스코드에는 «금고 전원 돌아옴» 카드가 따로 간다)

    // 부팅 및 플래싱 잔류 시리얼 버퍼 플러시
    while (Serial.available() > 0) {
        Serial.read();
    }
}

void loop() {
    dbgLoopMark();   // 디버그 모드 — 루프 한 바퀴 간격 (꺼져 있으면 아무것도 안 함)

    // 0. MQTT 수신 큐 처리 (태스크 분리 보장)
    if (mqttCmdQueue != NULL) {
        MqttCommandMsg msg;
        if (xQueueReceive(mqttCmdQueue, &msg, 0) == pdTRUE) {
            processIncomingCommand(msg.payload);
        }
    }
    dbgSeg(1);

    // 0-0. 웹 관리 화면이 넘긴 일 — 로그인 확인·열기·잠그기·다시 켜기 (통신 태스크 → 금고 태스크, src/web_admin.cpp)
    webSafeStep();
    dbgSeg(2);

    // 0-1. 무선 업로드가 시작됐으면(통신 태스크가 otaActive 를 세움) 출력을 끄고 LCD 에 안내한 뒤, 끝날 때까지 금고 동작을 멈춘다
    //      — 전에 loop 하나일 때도 업로드 중에는 아무것도 안 돌았다(같은 동작). 부품은 금고 태스크만 만진다 (docs/tasks.md 규칙 4)
    static bool otaShown = false;
    if (otaActive) {
        if (!otaShown) {
            otaShown = true;
            solenoidOff("OTA 시작");
            notifyAllOff();
            lcdNote("OTA UPDATING...", 120000);
        }
        delay(10);
        return;
    }
    if (otaShown) {   // 업로드가 실패해 돌아왔다 — 안내를 내리고 평소대로
        otaShown = false;
        lcdNoteClear();
        lcdRefresh();
    }

    // 2. 시리얼 가상 테스트 명령어 입력 처리
    handleSerialMockInput();
    dbgSeg(3);

    // 3. 지문 — 등록 단계 진행, 잠김 상태에서 인식 (센서가 없으면 둘 다 바로 돌아간다)
    fpEnrollStep();
    fpPoll();
    dbgSeg(4);

    // 3-0. 키패드 — 비밀번호 입력·등록 (잠김 상태에서만 열기)
    keypadPoll();
    dbgSeg(5);

    // 3-0-1. 12V 감지 — 있다가 끊기면 비상 모드(딥슬립)로 들어가고 돌아오지 않는다
    v12Poll();
    dbgSeg(6);

    // 3-1. 걸쇠 신호(OT) · 뚜껑 스위치(IO34) 읽기 · 솔레노이드 안전 상한
    otPoll();
    lidPoll();
    solenoidGuard();
    dbgSeg(7);

    // 3-2. LCD — 남은 초·통신 상태 (바뀐 줄만 쓴다)
    lcdTick();
    dbgSeg(8);

    // 3-3. 부저 다음 칸 · RGB 상태 색
    notifyTick();
    dbgSeg(9);

    // 3-4. 디버그 모드 — 아날로그 샘플 · 값 묶음 (꺼져 있으면 아무것도 안 함 · 보내는 것은 통신 태스크)
    dbgSafeStep();
    dbgSeg(10);

    // 4. 상태 머신 시간 기반 전이 로직
    unsigned long now = millis();

    switch (currentState) {
        case STATE_OPENING_WINDOW:
            // 열림 대기 중 뚜껑 스위치가 «풀려 있기만 하면» 당긴 것으로 본다 (2026-11-28 — 사용자 «스위치가 풀렸는데 그래도 그 4초의
            //   구간으로 넘어가지 못했다는거지 문구 구분 이 문제가 아니라는거야»). lidPoll 은 «눌림 → 풀림» 으로 바뀌는 순간만 보므로,
            //   인증 전에 이미 풀려 있으면(잠금고리를 풀자 패킹이 뚜껑을 띄움 · 뚜껑이 뜬 채 재부팅) 아무리 당겨도 넘어가지 않았다
            //   (17:02~17:04 네 번 — 서버 기록). «잠금고리만 풀어도 스위치가 풀리는 경우» 와 같은 처리: 곧바로 솔레노이드.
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
            {
                // 이번 통전에서 스위치가 풀림으로 읽힌 적이 있나 — 예전 길(당겨서 풀린 뒤 켬)이면 처음부터 true,
                //   흔들림 판정·강제 작동처럼 눌림으로 읽히는 채 켰으면 false 로 시작 (LATCH_CUTOFF_GAP_MS 주석)
                static unsigned long solAt = 0;
                if (solAt != stateTimer) {
                    solAt = stateTimer;
                    pullSeenOpen = (lidStable == 1);
                }
                if (lidStable == 1) pullSeenOpen = true;
            }
            if (now - stateTimer >= SOLENOID_PULSE_MS) {
                changeState(STATE_OPEN, "SOLENOID_CUTOFF");   // 통전 종료는 changeState 가 한다
            }
            break;

        case STATE_OPEN:
            // 닫는 중으로 가는 길은 «걸쇠 체결» 하나다 — 혀가 눌렸다 펴짐 (사용자 2026-11-28 «혀가 눌렸다 펴짐 -> 그후에
            //   스위치가 눌림이 일정 시간 되면 잠김처리»). 그 뒤 스위치 3초는 CLOSING 이 본다. 스위치만 눌려서는 안 넘어간다(손으로 눌러 잠그지 않게).
            //   같은 규칙 안에서 실물로 본 두 경우도 체결로 친다 (사용자 2026-11-28 «그렇게 하고» — 안은 에이전트):
            //   · 솔레노이드가 켜진 4초 안에 다시 닫음 — 혀가 들어간 채 닫혀 받이를 타지 않는다. 열림이 된 순간(통전이 끝난 순간) 스위치가 눌려 있었고
            //     그 뒤 한 번도 안 풀린 채 혀가 나와 있으면(받이 구멍에 들어감) 체결 (LATCH_AT_CUTOFF). 뚜껑이 열린 채면 스위치가 풀려 있어 치지 않는다.
            //     — 2026-11-30 부터는 놓인 뒤 LATCH_CUTOFF_GAP_MS(10초) 갭이 지나고 스위치 날값이 3초 흔들림 없이 눌려 있을 때만 (상수 위 주석)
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
                    if (closedAtCutoff && !pullSeenOpen) {
                        Serial.printf("[걸쇠] 솔레노이드가 놓임 · 스위치는 아직 눌림으로 읽힘 — %lu초 동안 열림으로 둡니다 (그 사이 스위치가 풀리면 열림 · "
                                      "혀가 눌렸다 펴지면 곧바로 걸림 · %lu초 뒤에도 흔들림 없이 %lu초 이어서 눌려 있고 혀가 나와 있으면 다시 걸린 것으로 봄)\n",
                                      LATCH_CUTOFF_GAP_MS / 1000, LATCH_CUTOFF_GAP_MS / 1000, CLOSE_HOLD_MS / 1000);
                    }
                }
                if (lidStable == 1) closedAtCutoff = false;
                // 갭 — 스위치가 풀린 것을 아직 못 본 열림이면 LATCH_CUTOFF_GAP_MS 가 지나고 날값이 흔들림 없이 이어서 눌려 있어야 «다시 걸림» 을 본다
                bool gapCase = closedAtCutoff && !pullSeenOpen;   // 통전 중 스위치가 한 번도 안 풀림 (예전 길이면 false — 예전 규칙 그대로)
                bool cutoffGap = gapCase &&
                                 (now - stateTimer < LATCH_CUTOFF_GAP_MS || lidRaw != 0 || now - lidRawSince < CLOSE_HOLD_MS);
                if (now - stateTimer >= LATCH_SETTLE_MS) {
                    if (otStable == 1) {
                        if (latchInSince == 0) latchInSince = now;
                    } else {
                        latchInSince = 0;
                    }
                    const char* why = NULL;
                    if (latchStage == 0 && otStable == 0) {
                        if (closedAtCutoff && !gapCase) why = "LATCH_AT_CUTOFF";   // 예전 길 — 통전 중 스위치가 풀렸다가 다시 닫힘
                        else latchStage = 1;                                       // 갭 길도 혀 눌림 → 펴짐은 그대로 본다
                    } else if (latchStage == 1 && otStable == 1) {
                        latchStage = 2;
                    } else if (latchStage == 2 && otStable == 0) {
                        why = "LATCH_ENGAGED";
                    }
                    // 혀 신호(눌림 → 펴짐 · 2초 눌린 채)는 갭과 상관없이 본다 — 갭은 아래 «짐작으로 다시 걸림» 하나에만 건다
                    //   (2026-11-30 01:14 — 갭이 혀 신호까지 막아, 살살 닫아 혀가 3초 눌렸다 펴졌는데도 50초 동안 열림으로 남았다.
                    //    사용자 «솔레노이드를 살살 넣었는데 이거 판정 못하고 오픈상태인데 … 이부분은 개선 해야 하지 않냐?»)
                    if (!why && latchInSince != 0 && now - latchInSince >= LATCH_HELD_MS && lidStable == 0) why = "LATCH_HELD";
                    // 갭 길 — 혀가 안 움직였어도(뚜껑을 안 엶) 갭 뒤 스위치가 흔들림 없이 3초 눌려 있고 혀가 나와 있으면 다시 걸림
                    if (!why && gapCase && !cutoffGap && otStable == 0) why = "LATCH_AT_CUTOFF";
                    if (why && gapCase && strcmp(why, "LATCH_AT_CUTOFF") == 0) {
                        Serial.printf("[걸쇠] 놓인 지 %lu초 동안 스위치가 한 번도 안 풀림 · 날값이 %lu ms 이어서 눌림 — 열지 않은 것으로 보고 다시 걸린 것으로 칩니다\n",
                                      (now - stateTimer) / 1000, now - lidRawSince);
                    }
                    if (why) {
                        Serial.printf("[걸쇠] 체결 (%s · 스위치 날값 %s%s) — 닫는 중으로 갑니다. 스위치가 흔들림 없이 %lu초 이어서 눌리면 잠기고, %lu초 안에 안 되면 덜 닫힘\n",
                                      why, lidRaw == 0 ? "눌림" : "풀림", lidRaw == 0 && now - lidRawSince < 1000 ? " · 방금 바뀜(흔들리는 중일 수 있음)" : "",
                                      CLOSE_HOLD_MS / 1000, AJAR_AFTER_MS / 1000);
                        lidClosedSince = (lidRaw == 0) ? now : 0;   // 3초는 닫는 중에 들어선 때부터 센다 (에이전트 판단) — 날값이 눌림일 때만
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
            // 3초 이어서 눌리면 잠김 · 5초 안에 안 되면 덜 닫힘 (시리얼 'c' 는 눌린 것으로 친다)
            //   5초가 지나도 지금 흔들림 없이 눌려 있는 중이면 덜 닫힘으로 넘기지 않고 3초를 마저 센다 — 늦게 눌렀을 때 덜 닫힘이
            //   잠깐 났다가(띠딕·디스코드 카드) 곧바로 닫는 중으로 돌아오지 않게 (2026-11-30, 에이전트 판단). 풀리면 그때 덜 닫힘.
            if (lidClosedSince != 0 && now - lidClosedSince >= CLOSE_HOLD_MS) {
                changeState(STATE_LOCKED, "CLOSED_CONFIRMED");
            } else if (now - stateTimer >= AJAR_AFTER_MS && !(lidClosedSince != 0 && now - lidClosedSince >= LID_DEBOUNCE_MS)) {
                if (lidClosedSince != 0) {
                    Serial.printf("[뚜껑] 닫는 중 %lu초 — 스위치가 눌린 지 %lu ms 라 아직 안 잠김 (%lu초 차면 잠김) → 덜 닫힘\n",
                                  AJAR_AFTER_MS / 1000, now - lidClosedSince, CLOSE_HOLD_MS / 1000);
                } else if (lidStable == 0) {
                    Serial.printf("[뚜껑] 닫는 중 %lu초 — 스위치 날값이 흔들림 (문턱 — 잠금고리를 안 건 채 뚜껑이 떠 있음) → 덜 닫힘\n", AJAR_AFTER_MS / 1000);
                } else {
                    Serial.printf("[뚜껑] 닫는 중 %lu초 — 스위치가 풀려 있음 (잠금고리를 안 건 채 뚜껑이 뜸) → 덜 닫힘\n", AJAR_AFTER_MS / 1000);
                }
                changeState(STATE_AJAR_WARNING, "CLOSE_NOT_CONFIRMED");
            }
            break;

        case STATE_AJAR_WARNING:
            // 덜 닫힘에서 스위치가 흔들림 없이 0.2초 넘게 눌리면 닫는 중 → 3초면 잠김 (lidPoll 위 «동작» 주석)
            if (lidClosedSince != 0 && now - lidClosedSince >= LID_DEBOUNCE_MS) {
                Serial.printf("[뚜껑] 덜 닫힘 %lu초 만에 스위치가 눌림 → 닫는 중 (흔들림 없이 %lu초 이어서 눌려 있으면 잠김)\n",
                              (now - stateTimer) / 1000, CLOSE_HOLD_MS / 1000);
                changeState(STATE_CLOSING, "SWITCH_PRESSED");
            }
            break;

        default:
            break;
    }
    dbgSeg(11);

    delay(10);
}

// ==========================================
// 9. 부속 모듈 구현 (WiFi, OTA, NTP, MQTT)
// ==========================================
// 통신 태스크 — 옛 loop() 의 0-1·0-2·1 을 그대로 옮겼다 (밀린 사건·시리얼 기록 보내기 · Wi-Fi 포털·재시도 · OTA)
static void netStep() {
    // (재)접속 직후: 밀린 이벤트를 순서대로 보내고 현재 상태를 한 번 다시 알린다
    if (mqttConnected && mqttNeedSync) {
        mqttNeedSync = false;
        flushPendingAndSync();
    }
    // 1순위로 되돌리기 (명령 MQTT_FAILBACK) — «받았다» 가 나갈 틈을 둔 뒤 MQTT 를 멈췄다 다시 시작한다. 다시 붙을 때 워커가 1순위를 고른다.
    //   stop 은 이벤트 처리기 밖(통신 태스크)에서만 부를 수 있다(esp-mqtt). 멈춘 동안 다른 곳이 보내지 않게 붙음 표시를 먼저 내린다
    //   — 그동안 생긴 사건은 보관 칸에 들어갔다가 다시 붙으면 나간다(재접속 동기화와 같은 길).
    if (mqttFailbackAt && mqttClient != NULL && millis() - mqttFailbackAt >= MQTT_FAILBACK_DELAY_MS) {
        mqttFailbackAt = 0;
        Serial.println("[MQTT] 1순위로 되돌리기 — 연결을 끊습니다");
        mqttConnected = false;
        esp_err_t stopRet = esp_mqtt_client_stop(mqttClient);
        esp_err_t startRet = esp_mqtt_client_start(mqttClient);
        Serial.printf("[MQTT] 1순위로 되돌리기 — 다시 시작 (멈춤 %d · 시작 %d)\n", (int)stopRet, (int)startRet);
    }
    logPump();   // 담아 둔 시리얼 줄을 서버로 (밀린 사건을 먼저 보낸 뒤)
    dbgPump();   // 디버그 모드 묶음을 서버로 (꺼져 있으면 칸이 비어 있다)

    // Wi-Fi: 설정 포털 처리, 포털이 열린 동안에도 저장된 Wi-Fi 가 보이는지 훑기, 끊겨 있으면 15초마다 저장된 Wi-Fi 재시도,
    //        처음 붙는 순간 네트워크 기능 시작
    webStep();   // 웹 관리 화면 요청 · 설정 모드 시간 한도 (src/web_admin.cpp)
    bool portalNow = webSetupActive();
    if (wifiPortalWas && !portalNow && WiFi.status() != WL_CONNECTED) {
        Serial.printf("[WiFi] 설정 모드가 %lu초 한도로 닫혔습니다 — 이제 %lu초마다 저장된 Wi-Fi 를 다시 시도합니다\n",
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

    // ArduinoOTA 무선 업로드 (네트워크 기능이 시작된 뒤에만) — 업로드 중에는 이 안에서 끝날 때까지 머문다
    if (networkStarted) {
        ArduinoOTA.handle();
    }
}

void netTask(void* arg) {
    // 처음 한 번: 저장된 Wi-Fi 로 붙어 보기(최대 10초) · 붙었으면 OTA·시간 맞추기(최대 15초)·MQTT — 이 기다림은 통신 태스크만 한다
    setupWiFi();
    if (WiFi.status() == WL_CONNECTED) {
        startNetworkServices(true);
    }
    for (;;) {
        if (!netStopped) netStep();   // 12V 끊김으로 금고 태스크가 Wi-Fi 를 끄는 중이면 손대지 않는다
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void setupWiFi() {
    // 설정 모드를 «막지 않는» 방식으로 연다 — 예전에는 붙을 때까지 180초 동안 멈췄다가 실패하면 재부팅해서,
    // Wi-Fi 가 없으면 금고가 아무 동작도 못 하고 재부팅만 되풀이했다 (통신이 없어도 금고는 동작해야 한다)
    // 2026-11-29 초안: WiFiManager 기본 포털(비밀번호 없는 Wi-Fi · 인증 없는 /update)을 빼고 웹 관리 화면의 설정 모드로 바꿨다 (보드 시험 전).

    // 저장된 Wi-Fi 이름을 먼저 읽어 둔다 — 포털이 열린 동안 그 이름이 보이는지 훑는 데 쓴다 (wifiPortalScanStep).
    // Wi-Fi 를 켜야 저장값을 읽을 수 있다. autoConnect 도 STA 로 켜고 시작하므로 동작은 같다.
    WiFi.mode(WIFI_STA);
    wifi_config_t saved = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &saved) == ESP_OK) {
        char ssid[33] = {0};
        memcpy(ssid, saved.sta.ssid, 32);
        wifiSavedSsid = ssid;
    }

    webBegin();   // 웹 관리 화면 — 설정 모드·평소 화면이 같은 서버를 쓴다 (WiFi.mode 를 정한 뒤에 연다)
    Serial.printf("[WiFi] 저장된 네트워크 '%s' 에 연결 시도 중...\n", wifiSavedSsid.length() ? wifiSavedSsid.c_str() : "(없음)");
    if (wifiSavedSsid.length()) {
        WiFi.begin();
        unsigned long t0 = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(100);   // 10초까지만 (옛 setConnectTimeout(10) 과 같음) — 통신 태스크만 기다린다
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("\n[WiFi] 연결 성공!");
        Serial.printf("[WiFi] 할당된 IP: %s\n", WiFi.localIP().toString().c_str());
    } else {
        Serial.printf("\n[WiFi] 연결 안 됨 — 금고는 로컬로 계속 동작합니다 (설정 모드 %lu초 열림 · 그동안 %lu초마다 "
                      "저장된 Wi-Fi 가 보이는지 훑어 보이면 바로 붙음 · 설정 모드가 닫힌 뒤엔 %lu초마다 재시도)\n",
                      WIFI_PORTAL_SEC, WIFI_PORTAL_SCAN_MS / 1000, WIFI_RETRY_MS / 1000);
        webSetupBegin(WIFI_PORTAL_SEC);
    }
    wifiPortalWas = webSetupActive();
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
        WiFi.enableSTA(false);   // 설정 모드를 열 때 둔 상태(AP 만)로 되돌린다
        return;
    }
    Serial.printf("[WiFi] 포털이 열린 중에 저장된 '%s' 가 보입니다 (신호 %ld dBm · 켜진 지 %lu초) — 포털을 닫고 붙습니다\n",
                  wifiSavedSsid.c_str(), (long)rssi, now / 1000);
    webSetupStop();   // AP 를 끄고 STA 로 돌린다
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
            // 통신 태스크에서 불린다 — 부품(솔레노이드·부저·LCD)은 금고 태스크만 만지므로 깃발만 세운다 (docs/tasks.md 규칙 4)
            otaActive = true;
            Serial.println("\n[OTA] 무선 펌웨어 업로드 시작 — 금고 태스크가 출력을 끄고 기다립니다");
            logSetPaused(true);   // 진행률 줄은 서버로 안 보낸다 (실패하면 onError 가 푼다)
        })
        .onEnd([]() {
            Serial.println("\n[OTA] 업로드 완료! 보드를 재부팅합니다.");
        })
        .onProgress([](unsigned int progress, unsigned int total) {
            Serial.printf("[OTA] 진행률: %u%%\r", (progress / (total / 100)));
        })
        .onError([](ota_error_t error) {
            logSetPaused(false);
            otaActive = false;   // 금고 태스크가 안내를 내리고 평소대로 돈다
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

// 접속·끊김·오류 횟수 (부팅 뒤 쌓이기만 — 디버그 모드가 읽는다)
volatile uint32_t mqttConnCount = 0, mqttDiscCount = 0, mqttErrCount = 0;
volatile int mqttLastTlsErr = 0;
static esp_err_t mqttEventHandler(esp_mqtt_event_handle_t event) {
    esp_mqtt_client_handle_t client = event->client;
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            Serial.println("[MQTT] MQTT_EVENT_CONNECTED - 브로커 연결 성공!");
            mqttConnected = true;
            mqttConnCount++;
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
            mqttDiscCount++;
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
            mqttErrCount++;
            if (event->error_handle != NULL) {
                mqttLastTlsErr = event->error_handle->esp_tls_last_esp_err;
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
    // 확인 주기 30초 → 10초 (2026-11-30, 사용자 «페일오버도 시간이 좀 걸리는것 같다? 이래서 시연 가능하겠어?» → 메인 세션 안에 «그렇게 해»).
    //   00:47:44 1순위(라즈베리파이)가 끊긴 뒤 2순위에 다시 붙은 것이 00:48:05 — 끊김을 알아챈 때와 다시 붙은 때가 같은 가동 1282초라
    //   21초는 거의 다 «알아채는 시간» 이었다(실측). 5초는 핫스팟·Cloudflare 지연에 헛끊김 여지가 있어 10초 (에이전트 판단).
    mqtt_cfg.keepalive = 10;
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
// 시간은 config.h 상수에서 만든다 — 손으로 쓴 숫자가 상수와 어긋나 «2.5s» 가 남았던 일이 있었다(2026-11-29).
// 부르는 곳은 changeState() 하나(금고 태스크)라 버퍼 하나로 충분하다.
const char* stateLabel(SafeState s) {
    static char buf[32];
    switch (s) {
        case STATE_OPENING_WINDOW:  snprintf(buf, sizeof buf, "OPENING_WINDOW (%lus)", WINDOW_TIMEOUT_MS / 1000); return buf;
        case STATE_SOLENOID_ACTIVE: snprintf(buf, sizeof buf, "SOLENOID_ACTIVE (%lus)", SOLENOID_PULSE_MS / 1000); return buf;
        case STATE_CLOSING:         snprintf(buf, sizeof buf, "CLOSING (%lus wait)", CLOSE_HOLD_MS / 1000); return buf;
        default:                    return stateCode(s);
    }
}

void changeState(SafeState newState, const char* reason) {
    // ⚠ 시험 — 배터리로 깨어 있는 동안은 열림 대기로 안 간다: 솔레노이드는 12V 줄에만 있어 움직이지 않는다 (TEMP_BATTERY_STAY_ONLINE)
    if (battOnline && newState == STATE_OPENING_WINDOW) {
        Serial.printf("[전원] ⚠ 시험 — 12V 가 없어 열지 않습니다 (이유 %s · 지금 %s · 솔레노이드는 12V 줄에만)\n", reason, stateCode(currentState));
        lcdNote("NO 12V CANT OPEN", 4000);
        return;
    }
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
    dbgStateChanged();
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
                    lidLiftedWhileLocked(millis());   // 강제 개방 (잠근 지 2분 안이면 기록에 «최근 잠금»)
                }
                break;

            case 'c': // Close (뚜껑 닫음 흉내) — 눌린 것으로 친다(3초 뒤 잠김). lidPoll() 이 실제 닫힘(레버 눌림 = 0)을 볼 때와 같다
                lidClosedSince = millis() ? millis() : 1;
                // 덜 닫힘은 loop STATE_AJAR_WARNING 이 0.2초 뒤 닫는 중으로 넘긴다. 열림은 걸쇠 체결 대신 흉내로 넘긴다
                if (currentState == STATE_OPEN || currentState == STATE_FORCED_ENTRY) {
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
                Serial.println("\n[WiFi] 설정을 초기화하고 재부팅합니다... (설정 모드)");
                WiFi.disconnect(true, true);   // 저장된 이름·비밀번호를 지운다 (옛 WiFiManager resetSettings 와 같은 일)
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
    if (pendingLock) xSemaphoreTake(pendingLock, portMAX_DELAY);   // 칸을 만지는 짧은 동안만 (보내는 동안은 안 잡는다)
    if (pendingCount == PENDING_EVENT_MAX) {
        // 칸이 차면 가장 오래된 것을 버린다 (지금 상태는 재접속 때 다시 보내므로)
        pendingHead = (pendingHead + 1) % PENDING_EVENT_MAX;
        pendingSeqHead++;
        pendingCount--;
        pendingDropped++;
    }
    int idx = (pendingHead + pendingCount) % PENDING_EVENT_MAX;
    strncpy(pendingEvents[idx].json, json, sizeof(pendingEvents[idx].json) - 1);
    pendingEvents[idx].json[sizeof(pendingEvents[idx].json) - 1] = '\0';
    pendingCount++;
    int count = pendingCount;
    if (pendingLock) xSemaphoreGive(pendingLock);
    Serial.printf("[이벤트 보관] 브로커 미접속 — 접속되면 보냅니다 (보관 %d건)\n", count);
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
static const int LOG_PUMP_BATCH = 4;   // loop 한 번에 보내는 줄 수
void logPump() {
    if (!mqttConnected || mqttClient == NULL) return;
    uint32_t dropped = logDroppedTotal();
    if (dropped != logDropReported) {
        char m[80];
        snprintf(m, sizeof(m), "[기록] 담는 칸이 차서 시리얼 줄 %lu개를 못 보냈습니다", (unsigned long)(dropped - logDropReported));
        logSend(m);
        logDropReported = dropped;
    }
    LogLine ln;
    for (int i = 0; i < LOG_PUMP_BATCH && logTake(&ln); i++) logSend(ln.s);
}

// (재)접속 직후 loop() 에서 한 번: 밀린 이벤트를 순서대로 보내고, 현재 상태를 한 번 더 알린다
// — 서버가 놓친 전이가 있어도 «지금 상태»는 맞춰지게 하려는 것 (2026-11-15 실측 T5·T6)
void flushPendingAndSync() {
    // 통신 태스크에서 돈다. 칸은 짧게만 잡고(맨 앞 복사·꺼내기), 보내는 동안은 놓는다 — 네트워크가 느려도 금고 태스크가 안 막히게.
    // 보내는 사이 칸이 넘쳐 맨 앞이 밀려났으면(pendingSeqHead 가 바뀜) 꺼내지 않는다.
    int sent = 0;
    for (;;) {
        char raw[sizeof(pendingEvents[0].json)];
        uint32_t seq;
        if (pendingLock) xSemaphoreTake(pendingLock, portMAX_DELAY);
        bool have = pendingCount > 0;
        if (have) {
            strncpy(raw, pendingEvents[pendingHead].json, sizeof(raw) - 1);
            raw[sizeof(raw) - 1] = '\0';
            seq = pendingSeqHead;
        }
        if (pendingLock) xSemaphoreGive(pendingLock);
        if (!have) break;
        // 보관했던 이벤트에는 "queued":true 를 붙여, 받는 쪽이 늦게 도착한 것임을 알게 한다
        JsonDocument doc;
        char buffer[288];
        if (deserializeJson(doc, raw) == DeserializationError::Ok) {
            doc["queued"] = true;
            serializeJson(doc, buffer, sizeof(buffer));
        } else {
            strncpy(buffer, raw, sizeof(buffer) - 1);
            buffer[sizeof(buffer) - 1] = '\0';
        }
        if (!sendEventJson(buffer)) break; // 또 끊겼으면 다음 접속 때 이어서
        if (pendingLock) xSemaphoreTake(pendingLock, portMAX_DELAY);
        if (pendingCount > 0 && pendingSeqHead == seq) {
            pendingHead = (pendingHead + 1) % PENDING_EVENT_MAX;
            pendingSeqHead++;
            pendingCount--;
        }
        if (pendingLock) xSemaphoreGive(pendingLock);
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
