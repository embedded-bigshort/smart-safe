# 스마트 금고 (SSPI — Smart Safe Pi & ESP32)

> **2026-2 한남대학교 컴퓨터공학과 임베디드시스템및실습01 기말 팀 프로젝트**  
> **팀명**: 빅쇼트 (BigShort)  
> **팀원**: 계동영, 노경현, 심화섭, 이재현

---

## 📌 프로젝트 소개

물리적 강제 개방 및 단전 시에도 잠김 상태를 유지(Fail-Secure)하며, 네트워크가 단절되어도 로컬 인증(키패드/지문)으로 독립 동작하는 **상용 IoT 수준의 고신뢰성 스마트 금고 시스템**입니다.  

특히 원격 제어망의 통신 장애나 정전 시, 온프레미스 라즈베리파이 메인 서버에서 클라우드 핫스페어 노드로 1.2초 만에 무중단 자동 우회되는 **이중화 페일오버(Failover) 게이트웨이**와, 명령 위조 및 리플레이 공격을 원천 차단하는 **2중 보안 체계(계정 통제 + HMAC-SHA256 디지털 서명)**를 갖추고 있습니다.

---

## 🏗 시스템 아키텍처

단일 진입점(`safe.hwaserbit.kr`)을 통해 ESP32 단말과 관리자(디스코드 봇)가 복잡한 내부 인프라 주소 변경 없이 상시 연결을 유지합니다.

```
[Discord Bot / 관리자] 
     ↕ (HTTP Interactions / API)
[Cloudflare Serverless Gateway] (safe.hwaserbit.kr)
     │ - 1.2초 타임아웃 감시 및 페일오버
     │ - 단일 진입점 WSS 프록시 (/mqtt)
     │ - 게이트웨이 전용 보안 헤더 검증
     │
     ├─ [1순위] 온프레미스 라즈베리파이 4 (sspi.hwaserbit.kr)
     │       ├─ FastAPI 제어 백엔드 (:8000)
     │       ├─ Mosquitto MQTT 브로커 (:1883 / :9001 WSS)
     │       └─ 외부망 비동기 듀얼 퍼블리시
     │
     └─ [2순위 장애 시 자동 우회] 클라우드 핫스페어 VPS (sscloud.hwaserbit.kr)
             ├─ FastAPI 핫스페어 백엔드 (:8000)
             ├─ Mosquitto MQTT 브로커 (:1883 / :9001 WSS)
             └─ Docker Compose 완비 스택
     │
     ▼ WSS TLS 443 (safe.hwaserbit.kr/mqtt)
[ESP32 스마트 금고 단말]
     ├─ Links2004/WebSockets 기반 TLS 443 WSS 클라이언트
     ├─ NTP 동기화 기반 4단계 보안 파이프라인 (DSN·시간·논스·HMAC)
     └─ FreeRTOS FSM 상태 머신 & 솔레노이드 과열 방지 타이머
```

---

## 🛡️ 2중 보안 방어선 (Zero-Trust Security)

외부 인터넷망을 경유하는 IoT 제어의 보안 취약점을 차단하기 위해 2단계의 상용급 암호학적 방어선을 구축했습니다.

| 방어 계층 | 보안 기술 | 역할 및 동작 원리 |
|---|---|---|
| **방어선 1** | **네트워크 출입 통제** | Mosquitto 브로커 익명 접속 원천 차단(`allow_anonymous false`), 단말 고유 DSN(`SSPI-SAFE-2026-01`) 및 32자리 난수 토큰 패스워드 인증 |
| **방어선 2** | **명령 무결성 및 리플레이 방어** | 제어 명령 발행 시 4개 보안 필드 자동 날인: `cmd`, `timestamp`(Unix 초), `nonce`(8자리 난수), `sig`(`HMAC-SHA256`). ESP32에서 타임스탬프 유효시간(10초) 및 원형 큐 논스 캐시로 재전송 공격 차단 |
| **인프라 보호** | **다이렉트 접근 차단** | 백엔드 노드 직접 호출 차단. Cloudflare Gateway를 통해서만 내부 비밀 키(`x-gateway-secret`)가 주입되어 `200 OK` 처리 (외부 다이렉트 호출 시 `403 Forbidden` 차단) |
| **시크릿 격리** | **최소 권한 기반 환경변수 격리** | 컴포넌트별로 필요한 키만 분리하여 피해 반경 최소화 ([환경변수 셋팅 가이드](docs/environment-setup-guide.md)) |

---

## ⚙️ 금고 상태 머신 (FSM) 및 안전 메커니즘

ESP32 펌웨어는 상태 머신을 기반으로 구동되며, 하드웨어 파손과 오동작을 방지하는 안전 로직을 내장하고 있습니다.

```
[LOCKED (잠김)]
   │
   │ 🔓 원격 UNLOCK 인증 성공 (HMAC 서명 일치)
   ▼
[OPENING_WINDOW (개방 유예 15초)] ──(15초 초과 시 자동 복귀)──> [LOCKED]
   │
   │ 👆 뚜껑 당김 감지 (마이크로 리밋 스위치 해제)
   ▼
[SOLENOID_ACTIVE (순간 통전 2.5초)]
   │
   │ ⏱️ 2.5초 자동 차단 (코일 과열 및 화재 방지)
   ▼
[OPEN (완전 열림)]
   │
   │ 🚪 뚜껑 닫힘 감지
   ▼
[CLOSING (닫힘 대기 3초)] ──(중간에 열리면)──> [OPEN]
   │
   │ ⏱️ 3초 연속 닫힘 유지 시
   ▼
[LOCKED (잠김 확정)]
```

- **솔레노이드 과열 방지**: 해제 명령 수신 즉시 통전하지 않고 15초의 개방 유예 시간을 두며, 사용자가 실제로 뚜껑을 당긴 순간에만 2.5초간 통전 후 즉시 차단합니다.
- **채터링 및 불완전 닫힘 방어**: 마이크로 리밋 스위치의 기계적 접점 튐을 50ms 디바운스로 거르고, 3초간 연속으로 닫힘 상태가 유지될 때만 정상 잠김으로 인정합니다.

---

## 📂 프로젝트 디렉터리 구조

```text
embedded-bigshort-smartsafe/
├── .github/
│   ├── pull_request_template.md     # PR 본문 양식 (리뷰 요청 @devhwaseop 포함)
│   └── workflows/auto-request-review.yml  # PR 이 열리면 devhwaseop 을 담당자·리뷰어로 자동 지정
├── platformio.ini              # PlatformIO 빌드/업로드 환경 설정 (USB 및 무선 OTA)
├── src/
│   └── main.cpp                # ESP32 메인 펌웨어 (WSS MQTT + 2중 보안 검증 + FSM)
├── worker/                     # Cloudflare Serverless Gateway Worker
│   ├── src/index.js            # WSS 투명 프록시, API 라우팅, 1순위 1.2초 타임아웃 후 2순위로 페일오버
│   └── wrangler.toml           # Cloudflare Worker 배포 설정
├── rpi/                        # 1순위 온프레미스 노드 (Raspberry Pi 4)
│   └── sspi_server.py          # 제어 백엔드(파이썬 표준 http.server), HMAC 날인, 듀얼 퍼블리시
├── cloud/                      # 2순위 클라우드 핫스페어 노드 (RackNerd VPS)
│   ├── docker-compose.yml      # Mosquitto + 제어 서버 + Cloudflared 3-컨테이너 스택
│   ├── mosquitto/              # 브로커 계정 패스워드 및 보안 설정
│   └── server/                 # 클라우드 제어 서버(http.server) Docker 빌드 파일
└── docs/                       # 상세 아키텍처 및 보안 전수 점검 보고서
    ├── fork-pr-guide.md        # 팀원용 포크 → PR 기여 안내
    ├── platformio-setup-guide.md # 팀원용 VS Code + PlatformIO 개발 환경 만들기
    ├── audit-overview.md       # 시스템 통합 점검표 및 페일오버 검증 확인
    ├── audit-gateway-worker.md # L7 게이트웨이 워커 점검 보고서
    ├── audit-primary-raspberrypi.md # 1순위 라즈베리파이 노드 점검 보고서
    ├── audit-secondary-cloud.md     # 2순위 클라우드 핫스페어 노드 점검 보고서
    ├── audit-esp32-firmware.md # ESP32 펌웨어 통신/보안/FSM 점검 보고서
    ├── esp32-development.md    # ESP32 펌웨어 개발 기술 문서
    └── sspi-development.md     # 라즈베리파이 인프라 구축 상세 가이드
```

---

## 🚀 빠른 시작 가이드 (ESP32)

### 1. USB 유선 빌드 및 플래싱
```bash
pio run -e esp32dev -t upload
```

### 2. Wi-Fi 설정 (비하드코딩 캡티브 포털)
1. ESP32 전원 인가 후 스마트폰 Wi-Fi 목록에서 **`SSPI-SmartSafe-AP`** 연결.
2. 자동 실행되는 웹 포털(또는 `192.168.4.1`)에서 시연용 Wi-Fi 선택 및 비밀번호 저장.
3. ESP32 NVS에 저장 후 자동 재부팅 및 고정 WSS 단일 진입점(`wss://safe.hwaserbit.kr/mqtt`) 자동 접속.

### 3. 무선 OTA 펌웨어 업데이트
USB 케이블 없이 Wi-Fi 네트워크를 통해 무선으로 펌웨어를 배포합니다:
```bash
pio run -e esp32_ota -t upload
```
*(OTA 기본 인증 비밀번호: `sspi1234`)*

### 4. 시리얼 가상 테스트 명령어 가이드
하드웨어 센서 결합 전에도 시리얼 모니터(115200 bps)를 통해 금고의 전 동작을 검증할 수 있습니다:
- **`o` 입력**: 뚜껑 열림/당김 가상 신호 (15초 유예 시간 중 솔레노이드 2.5초 통전 유발)
- **`c` 입력**: 뚜껑 닫힘 가상 신호 (3초 카운트다운 후 잠김 확정 유발)

---

## 🤝 팀원 기여 방법
- 팀원은 저장소를 **포크해서 PR 로만** 기여합니다(원 저장소는 읽기 권한). 처음이면 [포크 → PR 기여 안내](docs/fork-pr-guide.md)를 따라 하세요.
- 개발 환경이 아직 없으면 [VS Code + PlatformIO 개발 환경 만들기](docs/platformio-setup-guide.md)로 빌드까지 되는 것을 먼저 확인하세요.

## 📚 상세 기술 및 점검 보고서
- [시스템 통합 점검표 및 페일오버 확인 보고서](docs/audit-overview.md)
- [Cloudflare Gateway Worker 점검 보고서](docs/audit-gateway-worker.md)
- [1순위 온프레미스 라즈베리파이 점검 보고서](docs/audit-primary-raspberrypi.md)
- [2순위 클라우드 핫스페어 노드 점검 보고서](docs/audit-secondary-cloud.md)
- [ESP32 펌웨어 통신·보안·FSM 점검 보고서](docs/audit-esp32-firmware.md)
