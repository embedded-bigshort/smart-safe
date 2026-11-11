#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>          // 로컬 mDNS (ss-esp32.local)
#include <WiFiManager.h>      // 캡티브 포털 웹 설정 (비밀번호 하드코딩 불필요)
#include <ArduinoOTA.h>        // 기본 무선 펌웨어 업로드
#include <PubSubClient.h>     // MQTT 통신
#include <ArduinoJson.h>       // JSON 파싱/생성

// ==========================================
// 핀 설정 (부품 미도착 상태: 내장 LED 사용)
// ==========================================
#define PIN_LED_INDICATOR 2   // ESP32 내장 LED (솔레노이드 통전 시뮬레이션용)

// ==========================================
// MQTT 설정 (라즈베리파이 Mosquitto 브로커)
// ==========================================
const char* MQTT_SERVER = "192.168.121.204"; // 라즈베리파이 IP (핫스팟 대역)
const int   MQTT_PORT = 1883;

WiFiClient espClient;
PubSubClient mqttClient(espClient);

// ==========================================
// 금고 상태 머신 (FSM) 정의
// ==========================================
enum SafeState {
    STATE_LOCKED,            // 닫힘/잠김 (기본)
    STATE_OPENING_WINDOW,    // 인증 성공 후 15초 열림 유예 상태 (솔레노이드 미통전)
    STATE_SOLENOID_ACTIVE,   // 뚜껑 당김 감지 -> 솔레노이드 2.5초 순간 통전
    STATE_OPEN,              // 열림 상태
    STATE_CLOSING,           // 닫는 중 (3초 연속 스위치 눌림 대기)
    STATE_AJAR_WARNING,      // 덜 닫힘 경고 (15초 초과)
    STATE_FORCED_ENTRY       // 강제 개방 (경보)
};

SafeState currentState = STATE_LOCKED;
unsigned long stateTimer = 0;
const unsigned long WINDOW_TIMEOUT_MS = 15000;    // 열기 유예 15초
const unsigned long SOLENOID_PULSE_MS = 2500;     // 솔레노이드 통전 2.5초
const unsigned long CLOSE_HOLD_MS = 3000;         // 닫힘 확정 판정 3초

// ==========================================
// 함수 선언
// ==========================================
void changeState(SafeState newState, const char* reason);
void handleSerialMockInput();
void publishEvent(const char* eventType, const char* detail);
void setupWiFiManager();
void setupOTA();
void reconnectMQTT();
void mqttCallback(char* topic, byte* payload, unsigned int length);

void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println("\n==================================================");
    Serial.println("  스마트 금고 (SSPI) ESP32 Firmware with OTA & WebSetup");
    Serial.println("==================================================");
    Serial.println("[시리얼 목업 명령어]");
    Serial.println(" 'u': 인증 성공 (15초 열림 유예 시작)");
    Serial.println(" 'o': 뚜껑 당김 (솔레노이드 2.5초 순간 통전)");
    Serial.println(" 'c': 뚜껑 닫음 (3초 연속 눌림 시 잠김)");
    Serial.println(" 'f': 무단 개방 (강제 개방 경보)");
    Serial.println(" 'r': 리셋 (초기 잠김 상태)");
    Serial.println(" 'w': Wi-Fi 설정 초기화 (웹 설정 화면 다시 열기)");
    Serial.println("==================================================\n");

    pinMode(PIN_LED_INDICATOR, OUTPUT);
    digitalWrite(PIN_LED_INDICATOR, LOW);

    // 1. WiFiManager 웹 설정 포털을 통한 Wi-Fi 연결
    setupWiFiManager();

    // 2. ArduinoOTA 초기화 (무선 업로드 대기)
    setupOTA();

    // 3. MQTT 설정
    mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
    mqttClient.setCallback(mqttCallback);
}

void loop() {
    // 1. ArduinoOTA 무선 업로드 핸들러 (최우선 처리)
    ArduinoOTA.handle();

    // 2. 시리얼 목업 입력 처리
    handleSerialMockInput();

    // 3. MQTT 통신 루프
    if (WiFi.status() == WL_CONNECTED) {
        if (!mqttClient.connected()) {
            reconnectMQTT();
        }
        mqttClient.loop();
    }

    // 4. 상태 머신 시간 기반 전이 로직
    unsigned long now = millis();

    switch (currentState) {
        case STATE_OPENING_WINDOW:
            if (now - stateTimer >= WINDOW_TIMEOUT_MS) {
                changeState(STATE_LOCKED, "TIMEOUT_EXPIRED");
            }
            break;

        case STATE_SOLENOID_ACTIVE:
            if (now - stateTimer >= SOLENOID_PULSE_MS) {
                digitalWrite(PIN_LED_INDICATOR, LOW); // 통전 종료
                changeState(STATE_OPEN, "SOLENOID_CUTOFF");
            }
            break;

        case STATE_CLOSING:
            if (now - stateTimer >= CLOSE_HOLD_MS) {
                changeState(STATE_LOCKED, "CLOSED_CONFIRMED");
            }
            break;

        default:
            break;
    }

    delay(10);
}

// ==========================================
// WiFiManager: 캡티브 포털 웹 설정
// ==========================================
void setupWiFiManager() {
    WiFiManager wm;

    // 타임아웃 설정: 180초 동안 접속자가 없으면 재부팅 또는 이전 설정 재시도
    wm.setConfigPortalTimeout(180);

    Serial.println("[WiFi] 저장된 네트워크에 연결 시도 중...");

    // 저장된 Wi-Fi가 없으면 "SSPI-SmartSafe-AP"라는 오픈 AP를 띄움
    // 비밀번호 없는 오픈 AP 또는 wm.autoConnect("SSPI-SmartSafe-AP", "12345678");
    bool connected = wm.autoConnect("SSPI-SmartSafe-AP");

    if (!connected) {
        Serial.println("\n[WiFi] 연결 실패 또는 웹 설정 타임아웃!");
        Serial.println("[WiFi] 재부팅 후 다시 시도합니다...");
        delay(2000);
        ESP.restart();
    }

    Serial.println("\n[WiFi] 연결 성공!");
    Serial.printf("[WiFi] 할당된 IP: %s\n", WiFi.localIP().toString().c_str());
    Serial.printf("[WiFi] 게이트웨이: %s\n", WiFi.gatewayIP().toString().c_str());
}

// ==========================================
// ArduinoOTA & mDNS: 로컬 이름(ss-esp32.local) 및 무선 업로드
// ==========================================
void setupOTA() {
    // 1. mDNS 초기화: ss-esp32.local 도메인 등록
    if (MDNS.begin("ss-esp32")) {
        Serial.println("[mDNS] http://ss-esp32.local 활성화 완료!");
    }

    ArduinoOTA.setPort(3232);
    ArduinoOTA.setHostname("ss-esp32");

    // OTA 업로드 보호 비밀번호
    ArduinoOTA.setPassword("sspi1234");

    ArduinoOTA
        .onStart([]() {
            String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
            Serial.println("\n[OTA] 무선 업로드 시작: " + type);
            digitalWrite(PIN_LED_INDICATOR, HIGH);
        })
        .onEnd([]() {
            Serial.println("\n[OTA] 업로드 완료! 보드를 재부팅합니다.");
            digitalWrite(PIN_LED_INDICATOR, LOW);
        })
        .onProgress([](unsigned int progress, unsigned int total) {
            Serial.printf("[OTA] 업로드 진행률: %u%%\r", (progress / (total / 100)));
        })
        .onError([](ota_error_t error) {
            Serial.printf("[OTA] 오류 발생[%u]: ", error);
            if (error == OTA_AUTH_ERROR) Serial.println("인증 실패");
            else if (error == OTA_BEGIN_ERROR) Serial.println("시작 실패");
            else if (error == OTA_CONNECT_ERROR) Serial.println("연결 실패");
            else if (error == OTA_RECEIVE_ERROR) Serial.println("수신 실패");
            else if (error == OTA_END_ERROR) Serial.println("종료 실패");
        });

    ArduinoOTA.begin();
    Serial.println("[OTA] ArduinoOTA 준비 완료 (무선 업로드 대기 중)");
}

// ==========================================
// 상태 머신 및 시리얼 목업 입력
// ==========================================
void changeState(SafeState newState, const char* reason) {
    currentState = newState;
    stateTimer = millis();

    const char* stateName = "UNKNOWN";
    switch (currentState) {
        case STATE_LOCKED:          stateName = "LOCKED"; break;
        case STATE_OPENING_WINDOW:  stateName = "OPENING_WINDOW (15s)"; break;
        case STATE_SOLENOID_ACTIVE: stateName = "SOLENOID_ACTIVE (2.5s)"; break;
        case STATE_OPEN:            stateName = "OPEN"; break;
        case STATE_CLOSING:         stateName = "CLOSING (3s wait)"; break;
        case STATE_AJAR_WARNING:    stateName = "AJAR_WARNING"; break;
        case STATE_FORCED_ENTRY:    stateName = "FORCED_ENTRY_ALARM"; break;
    }

    Serial.printf("[FSM 전이] -> %s (이유: %s)\n", stateName, reason);
    publishEvent(stateName, reason);
}

void handleSerialMockInput() {
    if (Serial.available() > 0) {
        char ch = Serial.read();
        switch (ch) {
            case 'u': // Unlock (인증 성공)
                if (currentState == STATE_LOCKED) {
                    changeState(STATE_OPENING_WINDOW, "AUTH_SUCCESS");
                } else {
                    Serial.println("[무시] 이미 해제 상태이거나 처리 중입니다.");
                }
                break;

            case 'o': // Open (뚜껑 당김)
                if (currentState == STATE_OPENING_WINDOW) {
                    digitalWrite(PIN_LED_INDICATOR, HIGH); // 솔레노이드 통전 (LED 점등)
                    changeState(STATE_SOLENOID_ACTIVE, "DOOR_PULLED");
                } else if (currentState == STATE_LOCKED) {
                    changeState(STATE_FORCED_ENTRY, "ILLEGAL_OPEN_ATTEMPT");
                }
                break;

            case 'c': // Close (뚜껑 닫음)
                if (currentState == STATE_OPEN || currentState == STATE_FORCED_ENTRY) {
                    changeState(STATE_CLOSING, "SWITCH_PRESSED");
                }
                break;

            case 'f': // Forced (강제 개방)
                changeState(STATE_FORCED_ENTRY, "TAMPER_DETECTED");
                break;

            case 'r': // Reset
                digitalWrite(PIN_LED_INDICATOR, LOW);
                changeState(STATE_LOCKED, "MANUAL_RESET");
                break;

            case 'w': // Reset WiFi (설정 웹 화면 다시 띄우기)
                Serial.println("\n[WiFi] 설정을 초기화하고 재부팅합니다... (웹 포털 모드 진입)");
                {
                    WiFiManager wm;
                    wm.resetSettings();
                }
                delay(1000);
                ESP.restart();
                break;

            default:
                break;
        }
    }
}

void publishEvent(const char* eventType, const char* detail) {
    if (!mqttClient.connected()) return;

    StaticJsonDocument<200> doc;
    doc["device"] = "esp32-safe-01";
    doc["state"] = eventType;
    doc["detail"] = detail;
    doc["uptime"] = millis() / 1000;

    char buffer[256];
    serializeJson(doc, buffer);
    mqttClient.publish("safe/01/event", buffer);
}

void mqttCallback(char* topic, byte* payload, unsigned int length) {
    Serial.printf("[MQTT 수신: %s] ", topic);
    char msg[length + 1];
    memcpy(msg, payload, length);
    msg[length] = '\0';
    Serial.println(msg);

    StaticJsonDocument<256> doc;
    DeserializationError error = deserializeJson(doc, msg);
    if (!error) {
        const char* action = doc["action"];
        if (action && strcmp(action, "UNLOCK") == 0) {
            if (currentState == STATE_LOCKED) {
                changeState(STATE_OPENING_WINDOW, "REMOTE_DISCORD_UNLOCK");
            }
        }
    }
}

void reconnectMQTT() {
    static unsigned long lastAttempt = 0;
    if (millis() - lastAttempt > 5000) { // 5초마다 비차단 재시도
        lastAttempt = millis();
        Serial.print("[MQTT 연결 시도] ... ");
        const char* willTopic = "safe/01/status";
        const char* willMessage = "offline";
        if (mqttClient.connect("ESP32_Safe_01", willTopic, 1, true, willMessage)) {
            Serial.println("성공!");
            mqttClient.publish("safe/01/status", "online", true);
            mqttClient.subscribe("safe/01/cmd");
        } else {
            Serial.printf("실패 (rc=%d)\n", mqttClient.state());
        }
    }
}
