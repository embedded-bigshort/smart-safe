# SSPI (Raspberry Pi 4) 인프라 및 서버 개발 현황

> **과목**: 2026-2 임베디드시스템및실습01  
> **팀명**: 빅쇼트 (BigShort)  
> **기기**: Raspberry Pi 4 Model B (4GB RAM)  
> **호스트명**: `sspi` (Smart Safe Pi)  
> **계정**: `bigshort`

---

## 1. 아키텍처 및 시스템 역할

라즈베리파이(**SSPI**)는 스마트 금고 시스템에서 **로컬 브로커 및 원격 중계 게이트웨이** 역할을 수행합니다.

```
                    [Discord Bot / 관리자]
                              │
                    [Cloudflare Workers] (페일오버 라우팅)
                              │
                   ┌──────────┴──────────┐
          (1순위: 평상시)               (2순위: Pi 전원 차단 시)
                   │                               │
        [Cloudflare Tunnel]              [sscloud (랙너드 VPS)]
                   │                               │
                   ▼                               │
        [SSPI (Raspberry Pi 4)]                    │
        - Mosquitto MQTT 브로커                     │
        - WireGuard VPN 관리망                     │
                   │                               │
                   └──────────────┬────────────────┘
                                  ▼
                            [금고 ESP32]
```

1. **1순위 브로커**: 평상시 금고(ESP32)가 붙는 브로커. 금고도 외부 도메인(워커 → 터널)을 거쳐 붙는다.
2. **시연용 외부망 터널 (Cloudflare Tunnel)**: 모바일 핫스팟의 유동 사설망 환경을 넘어 공인 도메인(`*.hwaserbit.kr`)을 부여하고 웹소켓(WSS) 통신을 제공함.
3. **페일오버 검증 대상**: 2순위는 EMQX Cloud 대신 랙너드 VPS `sscloud` 로 바뀌었다(2026-11-11). 2026-11-16 라즈베리파이를 종료한 시험에서 금고가 16초 만에 sscloud 로 옮겨 붙고, 워커 명령이 2순위로 넘어가 금고에 닿는 것을 확인했다. 원래 문장 — 라즈베리파이 전원을 강제로 차단했을 때, Workers가 터널 단절을 감지하고 2순위로 제어 명령을 자동 우회하는지 증명하는 물리적 장애 노드 역할을 함.

---

## 2. OS 및 기본 환경 구성

- **운영체제**: Raspberry Pi OS Lite (64-bit, Debian GNU/Linux 13 Trixie 기반, 커널 6.18)
- **선정 이유**: GUI를 배제하여 부팅 속도를 최소화하고 메모리 및 CPU 자원을 온전히 네트워크 데몬(Mosquitto, cloudflared)에 할당.
- **SSH 접속**:
  - 로컬 네트워크: `ssh bigshort@sspi.local` (mDNS)
  - VPN 관리망: `ssh bigshort@10.31.3.151` (WireGuard)
  - 인증 방식: ED25519 개인키 인증

---

## 3. 네트워크 및 WireGuard VPN 구축 (트러블슈팅)

### 3.1 모바일 핫스팟 AP Isolation 문제
- **문제**: Galaxy S24 Ultra 핫스팟 환경에서 스마트폰과 라즈베리파이 간 직접 L2/L3 통신(Termius SSH 등)이 차단됨.
- **해결**: 홈 게이트웨이(pfSense)의 WireGuard 서버로 터널링을 구축하여 고정 가상 IP(`10.31.3.151/32`)를 통한 상시 관리 통로 확보.

### 3.2 Debian Trixie DNS 해석 오류 (`openresolv`)
- **장애 로그**: `systemctl start wg-quick@wg0` 실패
  ```text
  wg-quick: /usr/bin/wg-quick: line 32: resolvconf: command not found
  wg-quick: ip link delete dev wg0 (롤백 삭제)
  ```
- **원인**: 최신 Debian 13 Lite 환경에 `resolvconf` 유틸리티가 누락되어 `wg0.conf`의 `DNS` 설정 실패 시 가상 인터페이스를 강제 롤백시킴.
- **조치 및 검증**:
  ```bash
  sudo apt update && sudo apt install -y openresolv
  sudo systemctl restart wg-quick@wg0
  ```
  - `wg0` 정상 업 (`10.31.3.151/32`)
  - `/etc/resolv.conf`에 `nameserver 10.3.31.1` 주입 확인
  - 내부 도메인 `ping pfsense.s5a` (RTT ~40ms, 손실률 0%) 통신 성공 실측 완료.

---

## 4. Mosquitto MQTT 브로커 구축

- **패키지**: `mosquitto`, `mosquitto-clients` (v2.1.2 — 2026-11-16 공식 저장소 repo.mosquitto.org 로 올림, 처음 설치는 Debian 기본 v2.0.21)
- **설정 (`/etc/mosquitto/conf.d/default.conf`, 원본 = 저장소 `rpi/mosquitto/default.conf`)** — 2026-11-15 갱신:
  ```text
  allow_anonymous false
  password_file /etc/mosquitto/passwd
  acl_file /etc/mosquitto/acl

  listener 1883 127.0.0.1

  listener 9001 127.0.0.1
  protocol websockets
  ```
  처음에는 `0.0.0.0` 에 익명 접속을 열었다가(아래 실측은 그때 기록), 계정 인증(2026-11-11) → 계정별 토픽 권한·127.0.0.1 바인딩(2026-11-15)으로 좁혔다. 비밀번호·ACL 파일은 `mosquitto` 소유 0600.
- **실측 검증**:
  - 포트 리슨 상태:
    - `tcp LISTEN 0.0.0.0:1883` (Raw TCP)
    - `tcp LISTEN 0.0.0.0:9001` (WebSockets)
  - Mac 개발 환경에서 로컬 접속 및 외부 WSS 접속 성공 실측 완료.

---

## 5. Cloudflare Tunnel 및 외부 도메인 연동

- **패키지**: `cloudflared` v2026.10.7 (ARM64 deb 패키지 설치 완료)
- **서비스 등록**: `systemd` 서비스(`cloudflared.service`)로 등록되어 부팅 시 자동 연결.
- **도메인 라우팅 (Public Hostname)**:
  - `https://sspi.hwaserbit.kr` $\rightarrow$ `http://localhost:8000` (라즈베리파이 메인 제어 API)
  - `wss://sspi-mqtt.hwaserbit.kr/mqtt` $\rightarrow$ `http://localhost:9001` (Mosquitto WebSockets 브로커)
- **실측 검증**:
  - 외부 인터넷망(Mac)에서 `curl --http1.1`로 `https://sspi-mqtt.hwaserbit.kr/mqtt` 요청 시 **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt) 응답 수신 성공 실측 완료.

---

## 6. 라즈베리파이 메인 제어 서버 (`sspi_server.py`)

- **파일 위치**: `/home/bigshort/app/sspi_server.py` (`rpi/sspi_server.py`)
- **서비스 등록**: `/etc/systemd/system/sspi-server.service` (상시 구동)
- **주요 엔드포인트**:
  - `GET /health`: 헬스체크 (`{"status": "ok", "role": "primary-onpremise"}`)
  - `POST /cmd`: 금고 제어 명령 수신 $\rightarrow$ 로컬 Mosquitto 1883 `safe/cmd` 토픽으로 즉시 발행
  - `POST /interactions`: 디스코드 버튼·슬래시 명령 — Ed25519 서명 재확인, 허용 채널, 관리자 권한·«금고 사용자» 역할, 정해 둔 명령(UNLOCK·SEAL·STATUS)만 발행 (2026-11-17)
- **이벤트 수신 리스너**: `/home/bigshort/app/uplink_listener.py` (`listener/uplink_listener.py`), `sspi-listener.service` — 라즈베리파이·sscloud 두 브로커를 함께 구독 (2026-11-15)
- **실측 검증**:
  - 외부망에서 `curl -s https://sspi.hwaserbit.kr/health` 호출 시 200 OK 정상 수신.
  - 외부망에서 `POST https://sspi.hwaserbit.kr/cmd` 호출 시 Mosquitto 토픽 발행 성공 확인.
