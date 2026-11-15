# 스마트 금고 ESP32 펌웨어 구현 및 보안 점검 보고서

- **컴포넌트**: IoT 금고 단말 제어기 (ESP32 DevKit)
- **접속 주소**: `wss://safe.hwaserbit.kr/mqtt` (단일 진입점 FQDN)
- **프레임워크**: PlatformIO / Arduino for ESP32 (ESP-IDF 내장 `esp-mqtt` WSS + `mbedtls`)
- **최종 검증 완료일**: 2026-11-16 (Wi-Fi 없는 부팅·OTA 비밀번호) · 2026-11-15 (이벤트 보관·경보 유지·비밀값 분리) · 2026-11-13 (MQTT 클라이언트 전환분) · 2026-11-11 (그 밖의 항목)
- **검증 상태**: 아래 기록된 항목은 실측으로 통과했다. 시험하지 않은 범위는 각 절에 적는다.

> **2026-11-15~16 갱신 — 이 보고서 뒤에 바뀐 것** (실측 기록 원본 = 팀 볼트 «현재 구현진행상황»)
> - **이벤트 보관**: 브로커에 붙기 전·끊긴 동안 생긴 이벤트를 최대 8건 모아 두었다가 접속하면 `"queued": true` 로 보낸다. 이벤트는 QoS 1, 일어난 시각 `ts` 를 붙이고, (재)접속할 때마다 현재 상태를 `RECONNECT_SYNC` 로 한 번 더 알린다.
> - **강제 개방 경보 유지**: 경보를 NVS 에 걸어 두어 전원을 껐다 켜도 경보 상태로 시작한다(잠김으로 돌아가야 풀림).
> - **Wi-Fi 없이도 동작**: Wi-Fi 에 못 붙으면 재부팅을 되풀이하던 것을 고쳐, 설정 포털을 뒤에서 열어 둔 채 상태 머신은 계속 돌고 30초마다 다시 붙어 본다. 핫스팟을 끄고 부팅해 시리얼 명령·자동 잠김이 동작하고, 켜자 다시 붙어 보관한 이벤트를 보내는 것을 확인했다(2026-11-16).
> - **비밀값**: 금고 브로커 비밀번호·서명 마스터 키·OTA 비밀번호를 소스에서 빼고 빌드할 때 `src/.env` 에서 넣는다. 부팅 로그에는 파생 서명키 앞 8자만 찍는다.
> - **아직 안 한 것**: 리밋 스위치 등 실제 센서 입력(지금은 시리얼 흉내)과 덜 닫힘(`AJAR_WARNING`) 전이.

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
   - **기기 DSN**: eFuse MAC 뒤 3바이트로 만드는 `SSPI-SAFE-E2DC70` (옛 고정 DSN `SSPI-SAFE-2026-01` 은 2026-11-15 브로커에서 삭제)
   - **기기 패스워드**: 소스에 두지 않고 빌드할 때 `src/.env` 의 `MQTT_PASS` 를 넣는다 (`scripts/load_firmware_secrets.py`). 예전 소스에 공개됐던 값은 2026-11-15 교체해 더는 로그인되지 않는다.
   - **결과**: 익명 접속을 막은 브로커(`allow_anonymous false`)에서 `CONNACK 0x00` 으로 인증 통과를 확인했다. 2026-11-15 부터는 계정별 토픽 권한(ACL)도 걸려 있어, 금고 계정은 자기 이벤트·상태 쓰기와 명령 읽기만 된다.
2. **방어선 2: 4단계 무결성 및 리플레이 방어 파이프라인 (Application Integrity)**:
   - **1단계 (DSN 일치 검증)**: 다른 기기 앞으로 간 명령은 버린다 (`strcmp(device, DEVICE_DSN) == 0`).
   - **2단계 (타임스탬프 유효시간 검증)**: NTP 시각 기준 10초를 넘긴 명령은 버린다 (`labs(now - timestamp) <= 10`). 실측 오차 0~2초. 2026-11-15 부터 NTP 가 아직 안 맞춰졌으면 원격 명령을 받지 않는다 (예전에는 이때 검사를 건너뛰었다).
   - **3단계 (논스 유일성 검사)**: 최근 16개 논스(Nonce)를 기억해 같은 명령의 재전송을 막는다. 2026-11-15 부터 논스는 서명 검사까지 통과한 뒤에만 기억한다 (서명 없는 가짜 명령으로 기억 칸을 밀어내지 못하게).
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
