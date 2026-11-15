# ESP32 스마트 금고 제어기 개발 현황 (Firmware)

> **과목**: 2026-2 임베디드시스템및실습01  
> **팀명**: 빅쇼트 (BigShort)  
> **모듈**: ESP32 Dev Module (WROOM-32, 2.4GHz Wi-Fi / Bluetooth)  
> **위치**: `embedded-bigshort-smartsafe/src/main.cpp`

---

## 1. 아키텍처 및 핵심 기능 개요

스마트 금고 본체의 제어는 **ESP32**가 단독으로 담당하며, 네트워크가 단절되어도 키패드/지문인식을 통한 독립적인 보안 개폐를 보장합니다.

```
                    [ESP32 제어기]
                          │
     ┌────────────────────┼────────────────────┐
     ▼                    ▼                    ▼
[WiFiManager]        [mDNS & OTA]       [FSM 상태 머신]
- 비하드코딩 웹설정  - ss-esp32.local     - 15초 유예 타이머
- NVS 자동 저장      - 무선 펌웨어 주입   - 2.5초 순간 통전
```

1. **시크릿 완전 격리 (No Hardcoding)**: `WiFiManager`를 통해 소스코드 및 깃허브에 Wi-Fi SSID나 비밀번호를 일절 노출하지 않음.
2. **로컬 고유 도메인 (mDNS)**: DHCP 환경에서 IP 변경과 상관없이 `ss-esp32.local` 도메인으로 상시 탐색 가능.
3. **무선 펌웨어 업데이트 (ArduinoOTA)**: USB 분리 후 실물 금고 내부에 매립된 상태에서도 네트워크 무선 업로드 지원.
4. **솔레노이드 보호형 상태 머신 (FSM)**: 코일 과열을 방지하는 15초 개방 유예 및 2.5초 순간 통전 알고리즘 탑재.

---

## 2. 개발 환경 (`platformio.ini`)

PlatformIO 환경을 유연하게 관리하기 위해 **USB 케이블 환경**과 **무선 OTA 환경**을 2단 분리 구성하였습니다.

```ini
; 기본 공통 환경
[env]
platform = espressif32
board = esp32dev
framework = arduino
monitor_speed = 115200

lib_deps =
    bblanchon/ArduinoJson @ ^7.0.0
    tzapu/WiFiManager @ ^2.0.17
; MQTT 는 ESP-IDF 내장 esp-mqtt 를 쓴다 - 따로 받는 라이브러리가 없다

; 1) USB 시리얼 케이블 플래싱 환경 (기본)
[env:esp32dev]
upload_speed = 921600

; 2) 무선 OTA 네트워크 업로드 환경 (IP 불필요)
[env:esp32_ota]
upload_protocol = espota
upload_port = ss-esp32.local
; 무선 업로드 비밀번호는 src/.env 의 OTA_PASSWORD 를 업로드 직전에 붙인다 (scripts/load_firmware_secrets.py)
```

---

## 3. 네트워크 및 OTA 연동 상세

### 3.1 WiFiManager 기반 캡티브 포털
- **2.4GHz 전용 주의점**: ESP32는 하드웨어 특성상 2.4GHz Wi-Fi만 지원하므로, 모바일 핫스팟/공유기는 반드시 2.4GHz 단일 밴드로 설정해야 합니다.
- **최초 부팅/미연결 시**: `SSPI-SmartSafe-AP` (오픈 AP) 생성. 2026-11-16 부터 포털은 금고 동작을 막지 않고 뒤에서 180초 열리며, 그동안·그 뒤에도 상태 머신은 계속 돈다. 포털이 닫히면 30초마다 저장된 Wi-Fi 에 다시 붙어 본다 (예전에는 실패하면 재부팅을 되풀이했다).
- **설정 진입**: 스마트폰에서 AP 연결 시 `192.168.4.1` 캡티브 포털 자동 실행 $\rightarrow$ 핫스팟 선택 및 암호 입력 $\rightarrow$ 내부 NVS에 저장 후 자동 접속.
- **설정 초기화**: 시리얼 모니터에서 `'w'` 입력 시 저장된 Wi-Fi 정보를 삭제하고 재부팅하여 포털을 다시 엽니다.

### 3.2 mDNS (`ss-esp32.local`) & ArduinoOTA
- 호스트명: **`ss-esp32.local`** (mDNS 레스폰더 상시 활성화)
- OTA 포트: `3232` (인증 비밀번호: `src/.env` 의 `OTA_PASSWORD` — 펌웨어와 업로드가 같은 값을 쓰고, 값이 없으면 펌웨어가 OTA 를 켜지 않는다)
- **무선 업로드 명령**:
  ```bash
  pio run -e esp32_ota -t upload
  ```

---

## 4. 금고 상태 머신 (FSM) 및 시리얼 목업

부품(솔레노이드, 스위치, 키패드) 배송 전까지 **시리얼 모니터 키보드 입력**과 **내장 LED(GPIO 2)**로 시스템을 시뮬레이션합니다.

### 4.1 상태 전이도
```
[LOCKED] ──('u' 인증)──> [OPENING_WINDOW (15초 대기)] ──(15초 만료)──> [LOCKED]
                                │
                        ('o' 뚜껑 당김)
                                ▼
                   [SOLENOID_ACTIVE (2.5초 통전/LED ON)]
                                │
                          (2.5초 만료)
                                ▼
                             [OPEN] ──('c' 뚜껑 닫음)──> [CLOSING (3초 유지)] ──> [LOCKED]
```

### 4.2 시리얼 목업 명령어
| 키 | 시뮬레이션 동작 | FSM 전이 및 하드웨어 동작 |
|---|---|---|
| `'u'` | 로컬 키패드/지문 또는 원격 디스코드 인증 성공 | `STATE_OPENING_WINDOW` (15초 카운트다운 시작) |
| `'o'` | 사용자가 손잡이를 당겨 뚜껑 스위치 풀림 | `STATE_SOLENOID_ACTIVE` (내장 LED 2.5초 점등 후 소등 $\rightarrow$ `STATE_OPEN`) |
| `'c'` | 뚜껑을 닫아 스위치 체결 | `STATE_CLOSING` (3초간 유지 시 `STATE_LOCKED` 복귀) |
| `'f'` | 인증 없는 상태에서 뚜껑 강제 개방 | `STATE_FORCED_ENTRY` (경보 알림 발행) |
| `'r'` | 시스템 리셋 | 즉시 `STATE_LOCKED`로 초기화 |
| `'w'` | Wi-Fi 설정 초기화 | NVS 정보 삭제 후 `SSPI-SmartSafe-AP` 웹 포털 모드 진입 |

---

## 5. 핀 매핑 계획 (ESP32-DevKitC 기준)

부품 도착 시 `src/main.cpp`의 목업 함수를 실제 GPIO 제어로 교체할 핀맵입니다:
- **솔레노이드 제어 (IRLZ44N MOSFET)**: `GPIO 33` (부팅 시 조용한 핀, 10kΩ 풀다운)
- **뚜껑 힌지 롤러 마이크로스위치**: `GPIO 34` (입력 전용, 외부 10kΩ 풀업)
- **솔레노이드 걸쇠 체결 신호 (OT)**: `GPIO 35` (입력 전용, 외부 10kΩ 풀업)
- **I2C 1602 LCD**: `SDA 21`, `SCL 22`
- **AS608 지문인식 센서**: `RX2 16`, `TX2 17` (UART2, 3.3V)
- **4x4 키패드**: 행 `4, 13, 14, 18` / 열 `19, 23, 5, 15`
- **RGB LED 모듈**: `R 26`, `G 27`, `B 32` (PWM)
- **부저 (IRLZ44N 경유)**: `GPIO 25` (PWM)
