# 1순위 온프레미스 노드 (라즈베리파이 4) 구축 및 보안 점검 보고서

> 이 보고서는 2026-11-11~17 시점의 점검 기록입니다. 2026-11-29 에 다시 점검한 결과는 바로 아래 상자에 있습니다. 이후 바뀐 내용은 [README](../README.md)가 더 최신입니다.

- **노드 식별자**: `raspberrypi-sspi` (호스트: `bigshort@sspi.local`)
- **도메인**: 
  - 제어 백엔드 API: `https://sspi.hwaserbit.kr`
  - MQTT WebSockets: `wss://sspi-mqtt.hwaserbit.kr/mqtt`
- **구동 환경**: Raspberry Pi OS (Debian 13 Trixie, aarch64), 2026-11-16 확인

이 문서에서 1순위는 평소 금고를 맡는 이 라즈베리파이를 가리키고, 2순위는 예비 서버인 클라우드 VPS(sscloud)를 가리킵니다. MQTT 는 기기와 서버가 짧은 메시지를 주고받는 통신 규약이고, 이 메시지를 받아 그 주제(토픽)를 구독한 쪽에 넘겨 주는 중계 서버를 브로커(Mosquitto)라고 부릅니다. 금고와 관리자가 접속하는 유일한 주소는 Cloudflare Worker 게이트웨이이고, 이 게이트웨이가 요청을 1순위로 보냈다가 답이 없으면 2순위로 넘깁니다.

> **2026-11-29 재점검** — 라즈베리파이를 다시 켠 뒤 아래 2장의 명령을 지금 상태에 돌렸습니다. 금고를 실제로 여는 `UNLOCK` 대신 읽기 전용 `STATUS` 를 보냈습니다.
> - ✔ 직접 호출 403 · 웹소켓 101(`mqtt`)
> - ✔ 서버·브로커 포트(8000, 1883, 9001)는 모두 `127.0.0.1` 에만 열려 있습니다.
> - ✔ `~/app/.env` 권한 600 · Mosquitto 2.1.2 · `passwd`·`acl` 600, `mosquitto` 소유 · 익명 접속 거부(`not authorised`, 종료 코드 5)
> - 바뀐 것: 서버와 리스너를 2순위와 같은 판으로 맞췄습니다. 꺼져 있는 동안 2순위가 두 브로커에 같이 쓰지 못한 보관값(사용자 원장, 지문·비번 목록, 알림 설정)은 2순위 브로커 값을 그대로 옮겨 두 브로커를 같게 했습니다.
> - 꺼져 있던 동안(2026-11-29 낮) 게이트웨이가 2순위로 넘기는 것도 확인했습니다.

---

## 1. 아키텍처 및 역할

1. **메인 제어 백엔드 서버 (`sspi_server.py`)**:
   - 포트: `127.0.0.1:8000` (Python Threading HTTP Server). 2026-11-15 부터 같은 기기 안에서만 열고, 터널로만 요청이 들어옵니다.
   - 서비스: `systemd` 로 상시 가동합니다(`sspi-server.service`, 재부팅하면 자동으로 켜집니다).
   - 엔드포인트는 다음과 같습니다.
     - `GET /health`
     - `POST /cmd`: UNLOCK, SEAL, STATUS 만 받습니다.
     - `POST /interactions`: 디스코드 Ed25519 서명을 다시 확인하고, 허용된 채널인지 본 다음, 관리자 권한이나 «금고 사용자» 역할이 있는 사람의 UNLOCK, SEAL, STATUS 만 발행합니다(2026-11-17).
   - 이중 발행: 받은 명령을 sscloud 브로커에도 넣습니다(인증서를 검증하고, PUBACK 을 확인하고, 결과를 로그로 남깁니다).
   - 역할: 요청을 받으면 로컬 Mosquitto(`127.0.0.1:1883`)의 `safe/cmd` 토픽으로 바로 발행합니다.
2. **온프레미스 MQTT 브로커 (Eclipse Mosquitto)**:
   - 포트: `127.0.0.1:1883`(로컬 TCP), `127.0.0.1:9001`(WebSockets, 터널만 붙습니다)
   - 버전: 2.1.2 (2026-11-16 공식 저장소 repo.mosquitto.org 로 올렸고, 저장소 설정은 `rpi/mosquitto/mosquitto.sources` 에 있습니다)
   - 인증: 계정과 비밀번호, 그리고 계정별 토픽 권한(ACL, `rpi/mosquitto/acl`)을 씁니다. 비밀번호 파일과 ACL 파일은 `mosquitto` 소유에 권한 0600 입니다.
   - 서비스: `systemd` 로 상시 가동합니다(`mosquitto.service`).
3. **Cloudflare Tunnel (`cloudflared`)**:
   - 서버 포트를 인터넷에 직접 열지 않고, 서버 쪽에서 Cloudflare 로 연결을 걸어 요청을 받는 방식입니다.
   - 서비스: `cloudflared.service` 를 상시 가동합니다.
   - 공개 호스트명은 다음과 같이 연결합니다.
     - `sspi.hwaserbit.kr` 은 `http://localhost:8000` 으로 보냅니다.
     - `sspi-mqtt.hwaserbit.kr` 은 `http://localhost:9001` 으로 보냅니다.
4. **금고 이벤트 수신 리스너 (`uplink_listener.py`)**, 2026-11-15 추가:
   - 서비스: `sspi-listener.service` (`rpi/systemd/sspi-listener.service`)
   - 자기 브로커와 sscloud 브로커를 함께 구독해 강제 개방과 연결 끊김을 기록합니다(`logs/sspi-events.jsonl`).

---

## 2. 외부망 확인 완료 내역

- **다이렉트 접근 차단 확인**:
  - 명령: `curl -s -i -X POST https://sspi.hwaserbit.kr/cmd -H "Content-Type: application/json" -d '{"action": "UNLOCK"}'`
  - 결과: **`HTTP/2 403 Forbidden`** (`Forbidden: Direct access not allowed. Use gateway.`)
- **시크릿 헤더 포함 호출 확인**:
  - 명령: `curl -s -i -X POST https://sspi.hwaserbit.kr/cmd -H "x-gateway-secret: <GATEWAY_SECRET>" ... (당시 값은 2026-11-13 교체됨)`
  - 결과: **`HTTP/2 200 OK`** (`{"success": true, "message": "Command UNLOCK published to Mosquitto"}`)
- **WSS MQTT 핸드셰이크 확인**:
  - 명령: `curl --http1.1 -i -N -H "Connection: Upgrade" -H "Upgrade: websocket" https://sspi-mqtt.hwaserbit.kr/mqtt`
  - 결과: **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt 확인)

---

## 3. 보안 적용 및 잔여 과제

- [x] **다이렉트 호출 차단**: `x-gateway-secret` 헤더가 없으면 외부에서 직접 조작할 수 없습니다.
- [x] **포트 은닉**: 공유기 포트포워딩 없이 터널로만 들어오고, 2026-11-15 부터는 서버와 브로커 포트도 127.0.0.1 에만 엽니다.
- [x] **Mosquitto 인증 강화**: 계정 인증(2026-11-11), 계정별 토픽 권한 ACL(2026-11-15), 2.1.2 버전과 공식 기준에 맞춘 파일 권한(2026-11-16) 순서로 강화했습니다.
