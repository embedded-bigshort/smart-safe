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
        [Cloudflare Tunnel]              [EMQX Cloud Serverless]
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

1. **로컬 주 브로커**: 평상시 ESP32와 초저지연(2~5ms) MQTT 통신을 수행함.
2. **시연용 외부망 터널 (Cloudflare Tunnel)**: 모바일 핫스팟의 유동 사설망 환경을 넘어 공인 도메인(`*.hwaserbit.com`)을 부여하고 웹소켓(WSS) 통신을 제공함.
3. **페일오버 검증 대상**: 시연 시 라즈베리파이 전원을 강제로 차단했을 때, Workers가 터널 단절을 감지하고 EMQX Cloud로 제어 명령을 자동 우회하는지 증명하는 물리적 장애 노드 역할을 함.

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

- **패키지**: `mosquitto`, `mosquitto-clients` (v2.0.21)
- **외부 바인딩 설정 (`/etc/mosquitto/conf.d/default.conf`)**:
  ```text
  listener 1883 0.0.0.0
  allow_anonymous true
  ```
- **실측 검증**:
  - 포트 리슨 상태: `tcp LISTEN 0.0.0.0:1883`
  - Mac 개발 환경에서 `nc -zv sspi.local 1883` 통신 성공 확인.

---

## 5. 향후 구축 계획

1. **Cloudflare Tunnel (`cloudflared`) 설치**:
   - `sspi`에 `cloudflared` 데몬 등록.
   - 외부 도메인(`safe-pi.hwaserbit.com`)을 라즈베리파이 웹소켓 포트로 라우팅.
2. **Cloudflare Workers 페일오버 디스코드 봇 배포**:
   - 디스코드 버튼 클릭 이벤트 수신.
   - 1순위: Cloudflare Tunnel 경유 라즈베리파이 발행.
   - 2순위 (터널 타임아웃 시): EMQX Cloud Serverless API로 즉시 폴백(Fallback) 발행.
