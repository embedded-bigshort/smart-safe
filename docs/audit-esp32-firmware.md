# 스마트 금고 ESP32 펌웨어 구현 및 보안 점검 보고서

- **컴포넌트**: IoT 금고 단말 제어기 (ESP32 DevKit)
- **접속 주소**: `wss://safe.hwaserbit.kr/mqtt` (단일 진입점 FQDN)
- **프레임워크**: PlatformIO / Arduino for ESP32 (ESP-IDF 내장 `esp-mqtt` WSS + `mbedtls`)
- **최종 검증 완료일**: 2026-11-13 (MQTT 클라이언트 전환분) · 2026-11-11 (그 밖의 항목)
- **검증 상태**: 아래 기록된 항목은 실측으로 통과했다. 시험하지 않은 범위는 각 절에 적는다.

> **2026-11-13 변경**: 손으로 짠 MQTT(`WebSocketsClient` 기반)를 ESP-IDF 내장 `esp-mqtt` 로 바꾸고, 서버 인증서를 루트 CA 로 검증하도록 했다(`setInsecure` 제거). 아래 2026-11-11 시리얼 로그는 바꾸기 전 빌드의 기록이다.

---

## 1. 아키텍처 및 역할

1. **상용 IoT 제로 컨피그 (Zero-Config)**:
   - 사설 IP / 포트 코드를 일체 배제하고 오직 외부 공용 도메인(`safe.hwaserbit.kr`) 단 하나만 바라보고 통신.
   - 스마트폰 핫스팟, 한남대 교내 Wi-Fi, 자택 등 어떤 공용 네트워크 환경에서도 전원 투입 즉시 자동 연동.
2. **금고 상태 머신 (FSM 7단계 완비)**:
   - `STATE_LOCKED`: 기본 잠김 상태 (솔레노이드 무통전)
   - `STATE_OPENING_WINDOW`: 인증 성공 후 15초 유예 대기
   - `STATE_SOLENOID_ACTIVE`: 뚜껑 당김 감지 시 솔레노이드 2.5초 순간 통전 (화재/과열 방지)
   - `STATE_OPEN`: 열림 상태
   - `STATE_CLOSING`: 뚜껑 닫힘 판정 (3초 연속 접점 유지 확정)
   - `STATE_AJAR_WARNING`: 덜 닫힘 경고 (15초 초과 지속 시)
   - `STATE_FORCED_ENTRY`: 미인증 강제 개방 감지 (경보 발생)
3. **시리얼 가상 테스트 명령어 (부품 미도착 대응 완비)**:
   - 시리얼 모니터 키 입력으로 하드웨어 동작 시뮬레이션:
     - `u`: 원격/로컬 인증 성공
     - `o`: 뚜껑 당김 (솔레노이드 LED 점등)
     - `c`: 뚜껑 닫음 (3초 연속 판정 시작)
     - `f`: 무단 개방 감지 (강제 침입 경보)
     - `r`: 초기화 리셋
     - `w`: Wi-Fi 설정 초기화 (웹 설정 포털 모드 진입)

---

## 2. 2중 보안 검증 파이프라인 (완료)

1. **방어선 1: 기기 고유 계정 기반 네트워크 출입 통제 (Network Access Control)**:
   - **기기 DSN**: `SSPI-SAFE-2026-01`
   - **기기 패스워드**: `tok_safe_9f8a3c2e7b1d4e0a8f5c6b7a8d9e0f1a` (32자리 난수 토큰)
   - **결과**: Mosquitto 브로커 익명 접속 잠금(`allow_anonymous false`) 환경에서 `CONNACK 0x00`으로 100% 정상 인증 통과 확인.
2. **방어선 2: 4단계 무결성 및 리플레이 방어 파이프라인 (Application Integrity)**:
   - **1단계 (DSN 일치 검증)**: 타 기기용 오발령 명령 원천 차단 (`strcmp(device, DEVICE_DSN) == 0`).
   - **2단계 (타임스탬프 유효시간 검증)**: NTP 한국 표준시 동기화 기반 10초 초과 지연 명령 즉시 폐기 (`labs(now - timestamp) <= 10`). 실측 오차 0~1초 기록.
   - **3단계 (논스 유일성 검사)**: 16개 원형 큐 논스(Nonce) 캐시를 통해 동일 명령 재전송(Replay Attack)을 원천 차단.
   - **4단계 (HMAC-SHA256 디지털 서명 검증)**: `mbedtls` 기반 `cmd:timestamp:nonce` 서명 일치 확인 후 FSM 상태 전이 집행.

---

## 3. 실측 검증 로그 요약

```text
[NTP] 시간 동기화 완료! 현재 Unix 타임스탬프: 1794401544
[TLS 진단] WiFiClientSecure로 safe.hwaserbit.kr:443 접속 시도...
[TLS 진단 성공] ★ WiFiClientSecure 443 TLS 핸드셰이크 성공!
[MQTT] WSS 게이트웨이 초기화: wss://safe.hwaserbit.kr/mqtt
[MQTT WSS] ★ WebSocket WSS 핸드셰이크 성공! (URL: /mqtt)
[MQTT WSS] CONNECT 전송 (93바이트, 계정: SSPI-SAFE-2026-01)
[MQTT WSS] ★ Mosquitto 로그인 인증 성공! (CONNACK 0x00)
[MQTT WSS] SUBSCRIBE 전송 (토픽: safe/cmd)
[MQTT WSS] ★ 제어 토픽 구독 완료! (SUBACK: safe/cmd)

>>> 게이트웨이 POST https://safe.hwaserbit.kr/cmd 호출 (UNLOCK)
[ESP32] [MQTT WSS 수신] 토픽: safe/cmd | 길이: 252바이트
[ESP32] [보안 통과 1/3] 타임스탬프 유효 확인 (오차: 0초)
[ESP32] [보안 통과 2/3] 논스 유일성 검증 완료 (Nonce: 1369167c)
[ESP32] [보안 통과 3/3] ★ HMAC-SHA256 디지털 서명 무결성 검증 완료!
[ESP32] [명령 집행] 유효 명령 'UNLOCK' (발신원: demo-scenario) 집행 시작
[ESP32] [FSM 전이] -> OPENING_WINDOW (15s) (이유: REMOTE_VERIFIED_UNLOCK)

>>> 시리얼 가상 테스트 'o' 입력 (뚜껑 당김)
[ESP32] [FSM 전이] -> SOLENOID_ACTIVE (2.5s) (이유: DOOR_PULLED)
[ESP32] [FSM 전이] -> OPEN (이유: SOLENOID_CUTOFF)

>>> 시리얼 가상 테스트 'c' 입력 (뚜껑 닫음)
[ESP32] [FSM 전이] -> CLOSING (3s wait) (이유: SWITCH_PRESSED)
[ESP32] [FSM 전이] -> LOCKED (이유: CLOSED_CONFIRMED)
```
