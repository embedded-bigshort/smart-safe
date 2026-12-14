# SSPI (Raspberry Pi 4) 인프라 및 서버 개발 현황

> **과목**: 2026-2 임베디드시스템및실습01  
> **팀명**: 빅쇼트 (BigShort)  
> **기기**: Raspberry Pi 4 Model B (4GB RAM)  
> **호스트명**: `sspi` (Smart Safe Pi)  
> **계정**: `bigshort`

---

## 1. 아키텍처 및 시스템 역할

라즈베리파이(**SSPI**)는 스마트 금고 시스템에서 평소에 금고를 맡는 서버입니다. 금고와 서버가 MQTT(기기와 서버가 짧은 메시지를 주고받는 통신 규약)로 주고받는 메시지를 중계하는 브로커를 운영하고, 관리자와 디스코드에서 오는 명령을 받아 금고로 전달합니다.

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

1. **1순위 브로커**: 평소에 금고(ESP32)가 연결하는 브로커입니다. 금고도 라즈베리파이에 직접 붙지 않고, 외부 도메인을 거쳐 Cloudflare Worker 게이트웨이(이하 워커)와 Cloudflare 터널을 지나 연결합니다.
2. **외부에서 접속할 수 있게 하는 터널 (Cloudflare Tunnel)**: 시연 때 라즈베리파이는 휴대폰 핫스팟에 붙어 있어 IP 주소가 수시로 바뀌고 밖에서 바로 접속할 수도 없습니다.
   - Cloudflare 터널은 라즈베리파이 쪽에서 Cloudflare로 연결을 걸어 두는 방식입니다.
   - 그래서 이런 환경에서도 고정된 공개 도메인(`*.hwaserbit.kr`)과 암호화된 웹소켓(WSS) 통신을 쓸 수 있게 해 줍니다.
3. **페일오버 시험 대상**: 페일오버는 장애가 났을 때 예비 서버로 자동으로 넘어가는 것을 말합니다. 
   - 2순위 서버는 처음 계획한 EMQX Cloud 대신 랙너드 VPS `sscloud`로 바꿨습니다(2026-11-11).
   - 2026-11-16 라즈베리파이를 종료한 시험에서, 금고가 **16초** 만에 sscloud로 옮겨 붙고 워커로 보낸 명령이 2순위로 넘어가 금고에 닿는 것을 확인했습니다.
   - 처음 계획에서 라즈베리파이는, 전원을 강제로 끊었을 때 워커가 터널이 끊긴 것을 알아채고 제어 명령을 2순위로 자동으로 돌리는지 보여 주는 "실제로 고장 나는 서버" 역할이었습니다.

---

## 2. OS 및 기본 환경 구성

- **운영체제**: Raspberry Pi OS Lite (64-bit, Debian GNU/Linux 13 Trixie 기반, 커널 6.18)
- **고른 이유**: 화면(GUI) 없이 쓰는 판을 골라 부팅 시간을 줄이고, 메모리와 CPU를 네트워크 서비스(Mosquitto, cloudflared)에 온전히 쓰도록 했습니다.
- **SSH 접속**:
  - 같은 네트워크 안에서: `ssh bigshort@sspi.local` (mDNS)
  - VPN 관리망으로: `ssh bigshort@10.31.3.151` (WireGuard)
  - 인증 방식: ED25519 개인키 인증

---

## 3. 네트워크 및 WireGuard VPN 구축 (트러블슈팅)

### 3.1 모바일 핫스팟 AP Isolation 문제
- **문제**: Galaxy S24 Ultra 핫스팟에서는 핫스팟에 붙은 기기끼리 서로 통신하지 못하게 막혀 있습니다(AP Isolation). 그래서 스마트폰에서 라즈베리파이로 직접 SSH 접속(Termius 등)을 할 수 없었습니다.
- **해결**: 집 네트워크의 게이트웨이(pfSense)에 있는 WireGuard VPN 서버로 라즈베리파이를 연결해, 고정된 가상 IP(`10.31.3.151/32`)로 언제든 들어갈 수 있는 관리용 통로를 만들었습니다.

### 3.2 Debian Trixie DNS 해석 오류 (`openresolv`)
- **장애 로그**: `systemctl start wg-quick@wg0` 실패
  ```text
  wg-quick: /usr/bin/wg-quick: line 32: resolvconf: command not found
  wg-quick: ip link delete dev wg0 (롤백 삭제)
  ```
- **원인**: Debian 13 Lite에는 `resolvconf` 프로그램이 들어 있지 않습니다. 그래서 `wg0.conf`의 `DNS` 설정을 적용하지 못했고, wg-quick이 만들던 가상 네트워크 장치(`wg0`)를 도로 지웠습니다.
- **조치 및 검증**:
  ```bash
  sudo apt update && sudo apt install -y openresolv
  sudo systemctl restart wg-quick@wg0
  ```
  - `wg0`가 정상적으로 올라왔습니다(`10.31.3.151/32`).
  - `/etc/resolv.conf`에 `nameserver 10.3.31.1`이 들어간 것을 확인했습니다.
  - 내부 도메인으로 `ping pfsense.s5a`를 보내 응답을 받았습니다(왕복 약 40ms, 손실률 0%).

---

## 4. Mosquitto MQTT 브로커 구축

브로커는 MQTT 메시지를 받아, 그 토픽을 구독한 쪽에 넘겨 주는 중계 서버입니다.

- **패키지**: `mosquitto`, `mosquitto-clients` (v2.1.2). 처음에는 Debian 기본 v2.0.21을 설치했고, 2026-11-16 공식 저장소(repo.mosquitto.org)로 올렸습니다.
- **설정 (`/etc/mosquitto/conf.d/default.conf`, 원본은 저장소의 `rpi/mosquitto/default.conf`)**, 2026-11-15 갱신:
  ```text
  allow_anonymous false
  password_file /etc/mosquitto/passwd
  acl_file /etc/mosquitto/acl

  listener 1883 127.0.0.1

  listener 9001 127.0.0.1
  protocol websockets
  ```
  - 처음에는 `0.0.0.0`에 계정 없이 접속할 수 있게 열어 두었고, 아래 실측은 그때의 기록입니다.
  - 그 뒤 계정 인증을 켜고(2026-11-11), 계정마다 쓸 수 있는 토픽을 정한 접근 권한 목록(ACL)을 넣으면서 `127.0.0.1`에서만 접속을 받도록 좁혔습니다(2026-11-15).
  - 비밀번호 파일과 ACL 파일은 `mosquitto` 계정 소유, 권한 0600입니다.
- **실측 검증**:
  - 포트 대기 상태:
    - `tcp LISTEN 0.0.0.0:1883` (Raw TCP)
    - `tcp LISTEN 0.0.0.0:9001` (WebSockets)
  - Mac 개발 환경에서 같은 네트워크 안의 접속과 외부 WSS 접속이 모두 성공했습니다.

---

## 5. Cloudflare Tunnel 및 외부 도메인 연동

- **패키지**: `cloudflared` v2026.10.7 (ARM64 deb 패키지로 설치)
- **서비스 등록**: `systemd` 서비스(`cloudflared.service`)로 등록해 부팅할 때 자동으로 연결합니다.
- **도메인 연결 (Public Hostname)**:

  | 공개 주소 | 라즈베리파이 안의 대상 |
  |---|---|
  | `https://sspi.hwaserbit.kr` | `http://localhost:8000` (라즈베리파이 제어 서버) |
  | `wss://sspi-mqtt.hwaserbit.kr/mqtt` | `http://localhost:9001` (Mosquitto 웹소켓 브로커) |

- **실측 검증**:
  - 외부 인터넷(Mac)에서 `curl --http1.1`로 `https://sspi-mqtt.hwaserbit.kr/mqtt`를 요청하면 **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt) 응답이 돌아왔습니다. 웹소켓 연결로 넘어갈 준비가 됐다는 뜻입니다.

---

## 6. 라즈베리파이 메인 제어 서버 (`sspi_server.py`)

- **파일 위치**: `/home/bigshort/app/sspi_server.py` (저장소의 `rpi/sspi_server.py`)와 같은 폴더의 `safe_link.py`(저장소의 `rpi/safe_link.py`. 금고 연결 "/연결"과 웹 관리 코드 규칙입니다. 두 서버가 같은 파일을 쓰고, 빠지면 서버가 켜지지 않습니다)
- **서비스 등록**: `/etc/systemd/system/sspi-server.service` (항상 실행)
- **주요 엔드포인트**:
  - `GET /health`: 서버가 살아 있는지 확인합니다 (`{"status": "ok", "role": "primary-onpremise"}`).
  - `POST /cmd`: 금고 제어 명령을 받아, 같은 기기의 Mosquitto(1883 포트) `safe/cmd` 토픽으로 바로 발행합니다.
  - `POST /interactions`: 디스코드 버튼과 슬래시 명령을 받습니다. 디스코드 서명(Ed25519)을 다시 확인하고, 허용된 채널에서 관리자 권한이나 "금고 사용자" 역할이 있는 사람이 보낸, 정해 둔 명령(UNLOCK, SEAL, STATUS)만 발행합니다(2026-11-17).
- **이벤트 수신 리스너**: `/home/bigshort/app/uplink_listener.py` (저장소의 `listener/uplink_listener.py`), 서비스 이름 `sspi-listener.service`. 라즈베리파이와 sscloud 두 브로커를 함께 구독합니다(2026-11-15).
- **실측 검증**:
  - 외부에서 `curl -s https://sspi.hwaserbit.kr/health`를 호출하면 200 OK가 정상적으로 돌아왔습니다.
  - 외부에서 `POST https://sspi.hwaserbit.kr/cmd`를 호출하면 Mosquitto 토픽으로 발행되는 것을 확인했습니다.
