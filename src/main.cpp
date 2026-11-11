#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h> // TLS 클라이언트 진단용
#include <ESPmDNS.h>          // 로컬 mDNS (ss-esp32.local)
#include <WiFiManager.h>      // 캡티브 포털 웹 설정 (비밀번호 하드코딩 불필요)
#include <ArduinoOTA.h>        // 기본 무선 펌웨어 업로드
#include <ArduinoJson.h>       // JSON 파싱/생성
#include <time.h>             // NTP 시간 동기화
#include <WebSocketsClient.h>  // TLS 호환 WSS 클라이언트
#include "mbedtls/md.h"       // HMAC-SHA256 디지털 서명 검증

// ==========================================
// 1. 하드웨어 핀 설정 (부품 미도착 상태: 내장 LED 사용)
// ==========================================
#define PIN_LED_INDICATOR 2   // ESP32 내장 LED (솔레노이드 통전 시뮬레이션용)

// ==========================================
// 2. 네트워크 및 보안 설정 (100% 외부망 단일 진입점)
// ==========================================
// 단일 FQDN WSS 엔드포인트 (Cloudflare Gateway Worker가 온프레미스/클라우드 페일오버 자동 중계)
const char* MQTT_URI = "wss://safe.hwaserbit.kr/mqtt";

// 방어선 1: 기기 고유 DSN 및 비밀번호
const char* DEVICE_DSN = "SSPI-SAFE-2026-01";
const char* MQTT_USER  = "SSPI-SAFE-2026-01";
const char* MQTT_PASS  = "tok_safe_9f8a3c2e7b1d4e0a8f5c6b7a8d9e0f1a";

// 방어선 2: 명령 무결성 및 리플레이 공격 방어용 비밀키
const char* HMAC_SECRET = "sspi-payload-secret-hmac-key-2026-v1";

// Cloudflare safe.hwaserbit.kr 전체 신뢰 체인 (GlobalSign Root CA -> GTS Root R4 -> WE1 -> hwaserbit.kr)
const char* CA_CERT_PEM = 
"-----BEGIN CERTIFICATE-----\n"
"MIIDejCCAmKgAwIBAgIQf+UwvzMTQ77dghYQST2KGzANBgkqhkiG9w0BAQsFADBX\n"
"MQswCQYDVQQGEwJCRTEZMBcGA1UEChMQR2xvYmFsU2lnbiBudi1zYTEQMA4GA1UE\n"
"CxMHUm9vdCBDQTEbMBkGA1UEAxMSR2xvYmFsU2lnbiBSb290IENBMB4XDTIzMTEx\n"
"NTAzNDMyMVoXDTI4MDEyODAwMDA0MlowRzELMAkGA1UEBhMCVVMxIjAgBgNVBAoT\n"
"GUdvb2dsZSBUcnVzdCBTZXJ2aWNlcyBMTEMxFDASBgNVBAMTC0dUUyBSb290IFI0\n"
"MHYwEAYHKoZIzj0CAQYFK4EEACIDYgAE83Rzp2iLYK5DuDXFgTB7S0md+8Fhzube\n"
"Rr1r1WEYNa5A3XP3iZEwWus87oV8okB2O6nGuEfYKueSkWpz6bFyOZ8pn6KY019e\n"
"WIZlD6GEZQbR3IvJx3PIjGov5cSr0R2Ko4H/MIH8MA4GA1UdDwEB/wQEAwIBhjAd\n"
"BgNVHSUEFjAUBggrBgEFBQcDAQYIKwYBBQUHAwIwDwYDVR0TAQH/BAUwAwEB/zAd\n"
"BgNVHQ4EFgQUgEzW63T/STaj1dj8tT7FavCUHYwwHwYDVR0jBBgwFoAUYHtmGkUN\n"
"l8qJUC99BM00qP/8/UswNgYIKwYBBQUHAQEEKjAoMCYGCCsGAQUFBzAChhpodHRw\n"
"Oi8vaS5wa2kuZ29vZy9nc3IxLmNydDAtBgNVHR8EJjAkMCKgIKAehhxodHRwOi8v\n"
"Yy5wa2kuZ29vZy9yL2dzcjEuY3JsMBMGA1UdIAQMMAowCAYGZ4EMAQIBMA0GCSqG\n"
"SIb3DQEBCwUAA4IBAQAYQrsPBtYDh5bjP2OBDwmkoWhIDDkic574y04tfzHpn+cJ\n"
"odI2D4SseesQ6bDrarZ7C30ddLibZatoKiws3UL9xnELz4ct92vID24FfVbiI1hY\n"
"+SW6FoVHkNeWIP0GCbaM4C6uVdF5dTUsMVs/ZbzNnIdCp5Gxmx5ejvEau8otR/Cs\n"
"kGN+hr/W5GvT1tMBjgWKZ1i4//emhA1JG1BbPzoLJQvyEotc03lXjTaCzv8mEbep\n"
"8RqZ7a2CPsgRbuvTPBwcOMBBmuFeU88+FSBX6+7iP0il8b4Z0QFqIwwMHfs/L6K1\n"
"vepuoxtGzi4CZ68zJpiq1UvSqTbFJjtbD4seiMHl\n"
"-----END CERTIFICATE-----\n"
"-----BEGIN CERTIFICATE-----\n"
"MIICnzCCAiWgAwIBAgIQf/MZd5csIkp2FV0TttaF4zAKBggqhkjOPQQDAzBHMQsw\n"
"CQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEU\n"
"MBIGA1UEAxMLR1RTIFJvb3QgUjQwHhcNMjMxMjEzMDkwMDAwWhcNMjkwMjIwMTQw\n"
"MDAwWjA7MQswCQYDVQQGEwJVUzEeMBwGA1UEChMVR29vZ2xlIFRydXN0IFNlcnZp\n"
"Y2VzMQwwCgYDVQQDEwNXRTEwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAARvzTr+\n"
"Z1dHTCEDhUDCR127WEcPQMFcF4XGGTfn1XzthkubgdnXGhOlCgP4mMTG6J7/EFmP\n"
"LCaY9eYmJbsPAvpWo4H+MIH7MA4GA1UdDwEB/wQEAwIBhjAdBgNVHSUEFjAUBggr\n"
"BgEFBQcDAQYIKwYBBQUHAwIwEgYDVR0TAQH/BAgwBgEB/wIBADAdBgNVHQ4EFgQU\n"
"kHeSNWfE/6jMqeZ72YB5e8yT+TgwHwYDVR0jBBgwFoAUgEzW63T/STaj1dj8tT7F\n"
"avCUHYwwNAYIKwYBBQUHAQEEKDAmMCQGCCsGAQUFBzAChhhodHRwOi8vaS5wa2ku\n"
"Z29vZy9yNC5jcnQwKwYDVR0fBCQwIjAgoB6gHIYaaHR0cDovL2MucGtpLmdvb2cv\n"
"ci9yNC5jcmwwEwYDVR0gBAwwCjAIBgZngQwBAgEwCgYIKoZIzj0EAwMDaAAwZQIx\n"
"AOcCq1HW90OVznX+0RGU1cxAQXomvtgM8zItPZCuFQ8jSBJSjz5keROv9aYsAm5V\n"
"sQIwJonMaAFi54mrfhfoFNZEfuNMSQ6/bIBiNLiyoX46FohQvKeIoJ99cx7sUkFN\n"
"7uJW\n"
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

// WebSocketsClient WSS 핸들
WebSocketsClient wsClient;
bool mqttConnected = false;
unsigned long lastPingTime = 0;

// ==========================================
// 3. 논스(Nonce) 중복 검사 캐시 (리플레이 방어)
// ==========================================
#define NONCE_CACHE_SIZE 16
String recentNonces[NONCE_CACHE_SIZE];
int nonceIdx = 0;

bool isNonceReused(const char* nonce) {
    if (!nonce || strlen(nonce) == 0) return true;
    for (int i = 0; i < NONCE_CACHE_SIZE; i++) {
        if (recentNonces[i].length() > 0 && recentNonces[i].equals(nonce)) {
            return true; // 이미 처리된 논스 (리플레이 공격)
        }
    }
    recentNonces[nonceIdx] = String(nonce);
    nonceIdx = (nonceIdx + 1) % NONCE_CACHE_SIZE;
    return false;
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
    mbedtls_md_hmac_starts(&ctx, (const unsigned char*)HMAC_SECRET, strlen(HMAC_SECRET));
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

// 함수 선언
void changeState(SafeState newState, const char* reason);
void handleSerialMockInput();
void publishEvent(const char* eventType, const char* detail);
void setupWiFiManager();
void setupOTA();
void initNTP();
void initMqtt();
void processIncomingCommand(const char* jsonStr);
void sendMqttConnect();
void sendMqttSubscribe(const char* topic);
void sendMqttPublish(const char* topic, const char* payload);
void sendMqttPing();
void webSocketEvent(WStype_t type, uint8_t * payload, size_t length);

// ==========================================
// 6. MQTT over WebSocket 바이너리 패킷 처리기
// ==========================================
void sendMqttConnect() {
    uint8_t packet[256];
    int idx = 0;

    packet[idx++] = 0x10; // CONNECT
    int lenPos = idx++;    // 길이 자리 확보

    // Variable Header: Protocol "MQTT", Level 4, Flags 0xC2 (User+Pass+CleanSession), Keepalive 30s
    packet[idx++] = 0x00;
    packet[idx++] = 0x04;
    packet[idx++] = 'M';
    packet[idx++] = 'Q';
    packet[idx++] = 'T';
    packet[idx++] = 'T';
    packet[idx++] = 0x04; // v3.1.1
    packet[idx++] = 0xC2; // Flags: Username(1), Password(1), CleanSession(1)
    packet[idx++] = 0x00;
    packet[idx++] = 0x1E; // Keepalive: 30초

    // Payload: Client ID (DSN)
    int cidLen = strlen(DEVICE_DSN);
    packet[idx++] = (cidLen >> 8) & 0xFF;
    packet[idx++] = cidLen & 0xFF;
    memcpy(&packet[idx], DEVICE_DSN, cidLen);
    idx += cidLen;

    // Payload: Username
    int uLen = strlen(MQTT_USER);
    packet[idx++] = (uLen >> 8) & 0xFF;
    packet[idx++] = uLen & 0xFF;
    memcpy(&packet[idx], MQTT_USER, uLen);
    idx += uLen;

    // Payload: Password
    int pLen = strlen(MQTT_PASS);
    packet[idx++] = (pLen >> 8) & 0xFF;
    packet[idx++] = pLen & 0xFF;
    memcpy(&packet[idx], MQTT_PASS, pLen);
    idx += pLen;

    // Remaining Length 기록
    packet[lenPos] = idx - 2;

    Serial.printf("[MQTT WSS] CONNECT 전송 (%d바이트, 계정: %s)\n", idx, MQTT_USER);
    wsClient.sendBIN(packet, idx);
}

void sendMqttSubscribe(const char* topic) {
    uint8_t packet[128];
    int idx = 0;

    packet[idx++] = 0x82; // SUBSCRIBE (QoS 1 헤더)
    int lenPos = idx++;

    // Packet ID
    packet[idx++] = 0x00;
    packet[idx++] = 0x01;

    // Topic Filter
    int tLen = strlen(topic);
    packet[idx++] = (tLen >> 8) & 0xFF;
    packet[idx++] = tLen & 0xFF;
    memcpy(&packet[idx], topic, tLen);
    idx += tLen;

    // Requested QoS (0)
    packet[idx++] = 0x00;

    packet[lenPos] = idx - 2;

    Serial.printf("[MQTT WSS] SUBSCRIBE 전송 (토픽: %s)\n", topic);
    wsClient.sendBIN(packet, idx);
}

void sendMqttPublish(const char* topic, const char* payload) {
    if (!mqttConnected) return;

    int tLen = strlen(topic);
    int pLen = strlen(payload);
    int remLen = 2 + tLen + pLen;

    uint8_t packet[1024];
    int idx = 0;

    packet[idx++] = 0x30; // PUBLISH (QoS 0)
    
    // Remaining Length 가변 바이트 인코딩
    int X = remLen;
    do {
        uint8_t encodedByte = X % 128;
        X = X / 128;
        if (X > 0) encodedByte |= 128;
        packet[idx++] = encodedByte;
    } while (X > 0);

    // Topic
    packet[idx++] = (tLen >> 8) & 0xFF;
    packet[idx++] = tLen & 0xFF;
    memcpy(&packet[idx], topic, tLen);
    idx += tLen;

    // Payload
    memcpy(&packet[idx], payload, pLen);
    idx += pLen;

    wsClient.sendBIN(packet, idx);
}

void sendMqttPing() {
    uint8_t ping[2] = {0xC0, 0x00};
    wsClient.sendBIN(ping, 2);
}

void webSocketEvent(WStype_t type, uint8_t * payload, size_t length) {
    switch (type) {
        case WStype_DISCONNECTED:
            Serial.println("[MQTT WSS] WebSocket 연결 종료됨 (자동 재연결 대기)");
            mqttConnected = false;
            break;

        case WStype_CONNECTED:
            Serial.printf("\n[MQTT WSS] ★ WebSocket WSS 핸드셰이크 성공! (URL: %s)\n", payload);
            sendMqttConnect();
            break;

        case WStype_BIN: {
            if (length < 2) return;
            uint8_t packetType = payload[0] & 0xF0;

            if (packetType == 0x20) { // CONNACK
                if (length >= 4 && payload[3] == 0) {
                    Serial.println("[MQTT WSS] ★ Mosquitto 로그인 인증 성공! (CONNACK 0x00)");
                    sendMqttSubscribe(TOPIC_CMD);
                } else {
                    Serial.printf("[MQTT WSS 오류] Mosquitto 로그인 거부 (코드: 0x%02x)\n", payload[3]);
                }
            } else if (packetType == 0x90) { // SUBACK
                Serial.printf("[MQTT WSS] ★ 제어 토픽 구독 완료! (SUBACK: %s)\n", TOPIC_CMD);
                mqttConnected = true;
                publishEvent("ONLINE", "ESP32 Secure Safe Connected via WSS");
            } else if (packetType == 0x30) { // PUBLISH
                // Remaining length 파싱
                int pos = 1;
                int multiplier = 1;
                int remLen = 0;
                uint8_t encodedByte;
                do {
                    encodedByte = payload[pos++];
                    remLen += (encodedByte & 127) * multiplier;
                    multiplier *= 128;
                } while ((encodedByte & 128) != 0 && pos < length);

                // Topic 길이
                int topicLen = (payload[pos] << 8) | payload[pos + 1];
                pos += 2;

                char topicBuf[64] = {0};
                int cpLen = topicLen < 63 ? topicLen : 63;
                memcpy(topicBuf, &payload[pos], cpLen);
                pos += topicLen;

                int payloadLen = length - pos;
                char dataBuf[512] = {0};
                int dCpLen = payloadLen < 511 ? payloadLen : 511;
                memcpy(dataBuf, &payload[pos], dCpLen);

                Serial.printf("\n[MQTT WSS 수신] 토픽: %s | 길이: %d바이트\n", topicBuf, payloadLen);
                Serial.printf("[MQTT WSS 페이로드] %s\n", dataBuf);

                if (strcmp(topicBuf, TOPIC_CMD) == 0) {
                    processIncomingCommand(dataBuf);
                }
            } else if (packetType == 0xD0) { // PINGRESP
                // Ping-Pong 정상 응답 수신
            }
            break;
        }

        case WStype_ERROR:
            Serial.println("[MQTT WSS] WebSocket 오류 발생");
            break;

        default:
            break;
    }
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
    time_t now = time(nullptr);
    if (now > 1700000000) { // NTP 동기화 완료 상태
        long diff = labs((long)now - timestamp);
        if (diff > 10) {
            Serial.printf("[보안 거부] 타임스탬프 유효시간(10초) 초과! (오차: %ld초, 리플레이 공격 의심)\n", diff);
            return;
        }
        Serial.printf("[보안 통과 1/3] 타임스탬프 유효 확인 (오차: %ld초)\n", diff);
    } else {
        Serial.println("[NTP 대기] 시간 미동기화 상태: 타임스탬프 검증 임시 통과");
    }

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

    // 모든 보안 검증 통과 -> FSM 상태 전이
    Serial.printf("[명령 집행] 유효 명령 '%s' (발신원: %s) 집행 시작\n", cmd, source);

    if (strcmp(cmd, "UNLOCK") == 0) {
        if (currentState == STATE_LOCKED) {
            changeState(STATE_OPENING_WINDOW, "REMOTE_VERIFIED_UNLOCK");
        } else {
            Serial.println("[안내] 이미 열림 유예 또는 작업 진행 중 상태입니다.");
        }
    } else if (strcmp(cmd, "SEAL") == 0) {
        digitalWrite(PIN_LED_INDICATOR, LOW);
        changeState(STATE_LOCKED, "REMOTE_FORCE_SEAL");
    } else if (strcmp(cmd, "STATUS") == 0) {
        publishEvent("STATUS_QUERY", "Current state reported");
    }
}

// ==========================================
// 8. setup() 및 loop()
// ==========================================
void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println("\n==================================================");
    Serial.println("  스마트 금고 (SSPI) ESP32 Firmware - BigShort");
    Serial.println("  100% External WSS Gateway Failover & Dual Security");
    Serial.println("==================================================");
    Serial.println("[시리얼 가상 테스트 명령어]");
    Serial.println(" 'u': 인증 성공 (15초 열림 유예 시작)");
    Serial.println(" 'o': 뚜껑 당김 (솔레노이드 2.5초 순간 통전)");
    Serial.println(" 'c': 뚜껑 닫음 (3초 연속 눌림 시 잠김 확정)");
    Serial.println(" 'f': 무단 개방 (강제 개방 경보)");
    Serial.println(" 'r': 리셋 (초기 잠김 상태)");
    Serial.println(" 'w': Wi-Fi 설정 초기화 (웹 설정 포털 모드)");
    Serial.println("==================================================\n");

    pinMode(PIN_LED_INDICATOR, OUTPUT);
    digitalWrite(PIN_LED_INDICATOR, LOW);

    // 1. WiFiManager 웹 설정 포털을 통한 Wi-Fi 연결
    setupWiFiManager();

    // 2. ArduinoOTA 초기화 (무선 업로드 대기)
    setupOTA();

    // 3. NTP 시간 동기화 대기 (TLS 인증서 검증 필수 요건)
    initNTP();
    Serial.println("[NTP] 시간 동기화 대기 중...");
    time_t now = 0;
    int retry = 0;
    while (now < 1700000000 && retry < 30) {
        delay(500);
        now = time(nullptr);
        Serial.print(".");
        retry++;
    }
    Serial.printf("\n[NTP] 시간 동기화 완료! 현재 Unix 타임스탬프: %ld\n", (long)now);

    // [TLS 진단] WiFiClientSecure로 safe.hwaserbit.kr:443 접속 진단
    Serial.println("[TLS 진단] WiFiClientSecure로 safe.hwaserbit.kr:443 접속 시도...");
    WiFiClientSecure diagClient;
    diagClient.setInsecure();
    if (diagClient.connect("safe.hwaserbit.kr", 443)) {
        Serial.println("[TLS 진단 성공] ★ WiFiClientSecure 443 TLS 핸드셰이크 성공!");
        diagClient.print("GET /health HTTP/1.1\r\nHost: safe.hwaserbit.kr\r\nConnection: close\r\n\r\n");
        unsigned long t0 = millis();
        while (diagClient.connected() && millis() - t0 < 3000) {
            String line = diagClient.readStringUntil('\n');
            if (line.length() > 0) {
                Serial.printf("[TLS 응답] %s\n", line.c_str());
                break;
            }
        }
        diagClient.stop();
    } else {
        char errBuf[100];
        diagClient.lastError(errBuf, sizeof(errBuf));
        Serial.printf("[TLS 진단 실패] 443 연결 실패! 에러: %s\n", errBuf);
    }

    // 4. 단일 WSS MQTT 클라이언트 초기화 및 기동
    initMqtt();

    // 부팅 및 플래싱 잔류 시리얼 버퍼 플러시
    while (Serial.available() > 0) {
        Serial.read();
    }
}

void loop() {
    // 0. WebSocket WSS 폴링
    wsClient.loop();

    // 1. MQTT Keep-Alive 핑 (15초 간격)
    if (mqttConnected && millis() - lastPingTime > 15000) {
        lastPingTime = millis();
        sendMqttPing();
    }

    // 2. ArduinoOTA 무선 업로드 핸들러
    ArduinoOTA.handle();

    // 3. 시리얼 가상 테스트 명령어 입력 처리
    handleSerialMockInput();

    // 4. 상태 머신 시간 기반 전이 로직
    unsigned long now = millis();

    switch (currentState) {
        case STATE_OPENING_WINDOW:
            if (now - stateTimer >= WINDOW_TIMEOUT_MS) {
                changeState(STATE_LOCKED, "TIMEOUT_EXPIRED_AUTO_LOCK");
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
// 9. 부속 모듈 구현 (WiFi, OTA, NTP, MQTT)
// ==========================================
void setupWiFiManager() {
    WiFiManager wm;
    wm.setConfigPortalTimeout(180);

    Serial.println("[WiFi] 저장된 네트워크에 연결 시도 중...");
    bool connected = wm.autoConnect("SSPI-SmartSafe-AP");

    if (!connected) {
        Serial.println("\n[WiFi] 연결 실패 또는 웹 설정 타임아웃! 재부팅합니다...");
        delay(2000);
        ESP.restart();
    }

    Serial.println("\n[WiFi] 연결 성공!");
    Serial.printf("[WiFi] 할당된 IP: %s\n", WiFi.localIP().toString().c_str());
}

void setupOTA() {
    if (MDNS.begin("ss-esp32")) {
        Serial.println("[mDNS] ss-esp32.local 활성화 완료");
    }

    ArduinoOTA.setPort(3232);
    ArduinoOTA.setHostname("ss-esp32");
    ArduinoOTA.setPassword("sspi1234");

    ArduinoOTA
        .onStart([]() {
            Serial.println("\n[OTA] 무선 펌웨어 업로드 시작");
            digitalWrite(PIN_LED_INDICATOR, HIGH);
        })
        .onEnd([]() {
            Serial.println("\n[OTA] 업로드 완료! 보드를 재부팅합니다.");
            digitalWrite(PIN_LED_INDICATOR, LOW);
        })
        .onProgress([](unsigned int progress, unsigned int total) {
            Serial.printf("[OTA] 진행률: %u%%\r", (progress / (total / 100)));
        })
        .onError([](ota_error_t error) {
            Serial.printf("[OTA] 오류 발생[%u]\n", error);
        });

    ArduinoOTA.begin();
    Serial.println("[OTA] ArduinoOTA 준비 완료 (ss-esp32.local:3232)");
}

void initNTP() {
    Serial.println("[NTP] 한국 표준시(KST, UTC+9) 동기화 시작...");
    configTime(9 * 3600, 0, "pool.ntp.org", "time.google.com");
}

void initMqtt() {
    Serial.printf("[MQTT] WSS 게이트웨이 초기화: %s\n", MQTT_URI);
    // safe.hwaserbit.kr:443, path: /mqtt, subprotocol: "mqtt"
    wsClient.beginSSL("safe.hwaserbit.kr", 443, "/mqtt", NULL, "mqtt");
    wsClient.onEvent(webSocketEvent);
    wsClient.setReconnectInterval(5000);
    wsClient.enableHeartbeat(15000, 3000, 2);
}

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

            case 'o': // Open (뚜껑 당김)
                if (currentState == STATE_OPENING_WINDOW) {
                    digitalWrite(PIN_LED_INDICATOR, HIGH); // 솔레노이드 2.5초 통전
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

            case 'w': // Reset WiFi (웹 포털 모드 진입)
                Serial.println("\n[WiFi] 설정을 초기화하고 재부팅합니다... (웹 포털 모드)");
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

        // 명령 처리 후 잔류 버퍼 플러시
        while (Serial.available() > 0) {
            Serial.read();
        }
    }
}

void publishEvent(const char* eventType, const char* detail) {
    if (!mqttConnected) return;

    JsonDocument doc;
    doc["device"] = DEVICE_DSN;
    doc["state"] = eventType;
    doc["detail"] = detail;
    doc["uptime"] = millis() / 1000;

    char buffer[256];
    serializeJson(doc, buffer);
    sendMqttPublish(TOPIC_EVENT, buffer);
}
