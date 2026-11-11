# 스마트 금고 (SSPI — Smart Safe Pi & ESP32)

> **2026-2 한남대학교 컴퓨터공학과 임베디드시스템및실습01 기말 팀 프로젝트**  
> **팀명**: 빅쇼트 (BigShort)  
> **팀원**: 계동영, 노경현, 심화섭, 이재현

---

## 📌 프로젝트 소개

물리적 강제 개방 및 단전 시에도 잠김 상태를 유지(Fail-Secure)하며, 네트워크가 단절되어도 로컬 인증(키패드/지문)으로 독립 동작하는 **스마트 금고 시스템**입니다.  
특히 원격 제어망의 통신 장애 시 라즈베리파이 주 서버에서 클라우드(EMQX Cloud)로 실시간 자동 전환되는 **통신 페일오버(Failover)** 아키텍처를 시연합니다.

---

## 🏗 시스템 아키텍처

```
[Discord Bot] 
     ↕ (HTTP Interactions)
[Cloudflare Workers] (공통 진입점 및 페일오버 분기 라우터)
     ├─ 1순위: Cloudflare Tunnel (wss://) ──> [Raspberry Pi (SSPI)] ──> [ESP32]
     └─ 2순위: (Pi 장애 시 자동 우회) ──────> [EMQX Cloud MQTT] ─────> [ESP32]
```

- **ESP32 금고 제어기**: FSM 상태 머신, 솔레노이드 과열 방지(15초 유예 + 2.5초 통전), 뚜껑 스위치 4단계 판정, WiFiManager 웹 설정, mDNS(`ss-esp32.local`), ArduinoOTA 무선 업로드.
- **SSPI (Raspberry Pi 4)**: 로컬 Mosquitto MQTT 브로커, WireGuard VPN 관리망, Cloudflare Tunnel 게이트웨이.

---

## 📂 디렉터리 구조

```text
embedded-bigshort-smartsafe/
├── platformio.ini          # PlatformIO 빌드/업로드 환경 (USB & 무선 OTA 분리)
├── src/
│   └── main.cpp            # ESP32 메인 펌웨어 (WiFiManager + OTA + FSM 목업)
├── include/                # 공용 헤더
├── docs/                   # 상세 개발 및 인프라 문서
│   ├── esp32-development.md # ESP32 펌웨어, OTA, FSM 목업 상세
│   └── sspi-development.md  # 라즈베리파이 OS, VPN, Mosquitto 인프라 상세
├── rpi/                    # 라즈베리파이 스크립트 및 설정 백업
└── README.md
```

---

## 🚀 빠른 시작 가이드 (ESP32)

### 1. USB 유선 빌드 및 업로드
```bash
pio run -e esp32dev -t upload
```

### 2. Wi-Fi 설정 (비하드코딩 캡티브 포털)
1. ESP32 전원 인가 후 스마트폰 Wi-Fi 목록에서 **`SSPI-SmartSafe-AP`** 연결.
2. 자동 실행되는 웹 포털(또는 `192.168.4.1`)에서 시연용 핫스팟/공유기 선택 및 비밀번호 저장.
3. ESP32가 자체 NVS에 저장 후 자동 연결 (`ss-esp32.local` 활성화).

### 3. 무선 OTA 펌웨어 업데이트
USB 케이블 없이 같은 네트워크 상에서 무선으로 펌웨어를 전송합니다:
```bash
pio run -e esp32_ota -t upload
```
*(기본 인증 비밀번호: `sspi1234`)*

---

## 📚 상세 문서 링크
- [ESP32 펌웨어 개발 현황](docs/esp32-development.md)
- [SSPI (라즈베리파이) 인프라 구축 현황](docs/sspi-development.md)
