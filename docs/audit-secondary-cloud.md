# 2순위 클라우드 핫스페어 노드 (RackNerd VPS) 구축 및 보안 점검 보고서

> 이 보고서는 2026-11-11~16 시점의 점검 기록입니다. 2026-11-29 에 다시 점검한 결과는 바로 아래 상자에 있습니다. 이후 바뀐 내용은 [README](../README.md)가 더 최신입니다.

- **노드 식별자**: `racknerd-sscloud` (호스트: `s5a-tunnel.s5a`, 공인 IP: 107.174.90.159)
- **도메인**: 
  - 제어 백엔드 API: `https://sscloud.hwaserbit.kr`
  - MQTT WebSockets: `wss://sscloud-mqtt.hwaserbit.kr/mqtt`
- **구동 환경**: Ubuntu 22.04.5 LTS / Docker Compose v5.3.1
- **배포 경로**: `/mnt/work/docker_compose/smart-safe-server/`

이 문서에서 2순위는 평소에는 대기하다가 1순위인 라즈베리파이에 장애가 나면 이어받는 예비 서버(핫스페어)인 이 클라우드 VPS(sscloud)를 가리킵니다. 이렇게 장애 때 예비 서버로 자동으로 넘어가는 것을 페일오버라고 부릅니다. MQTT 는 기기와 서버가 짧은 메시지를 주고받는 통신 규약이고, 이 메시지를 받아 그 주제(토픽)를 구독한 쪽에 넘겨 주는 중계 서버를 브로커(Mosquitto)라고 부릅니다.

> **2026-11-29 재점검** — 같은 명령을 지금 상태에 다시 돌렸습니다. 금고를 실제로 여는 `UNLOCK` 대신 읽기 전용 `STATUS` 를 보냈습니다.
> - ✔ 직접 호출 403 · 웹소켓 101(`mqtt`)
> - ✔ 스택 `.env` 권한 600 · Mosquitto 2.1.2 · `passwd`·`acl` 600, 브로커 계정(1883) 소유 · 익명 접속 거부(`not authorised`, 종료 코드 5)
> - ✔ 금고 스택의 포트(브로커 1883, 서버 8000)는 공인 IP 에서 닿지 않습니다(바깥에서 연결 시험).
> - 바뀐 것: 컨테이너가 4개입니다(이벤트 리스너 추가 — 2026-11-28).
> - 발견하고 막음: 이 호스트에는 금고 스택 밖의 SSH 와 관리용 에이전트 포트가 공인 IP 로 열려 있었습니다. 같은 날 공인 쪽으로 새로 들어오는 TCP 를 모두 막았고(도커 게시 포트 포함), 남긴 예외는 관리자 SSH 하나입니다. 관리 접속은 VPN 으로 합니다. 바꾼 뒤 바깥 두 곳에서 연결 시험으로 확인했고, 금고 경로(터널)는 그대로 동작합니다.

---

## 1. 아키텍처 및 역할

호스트를 어지럽히지 않고 포트 충돌을 피하려고 **도커 컴포즈 스택 하나**로 띄웁니다(2026-11-15 부터 리스너를 더해 컨테이너가 4개입니다).

1. **`sscloud-mosquitto` (Eclipse Mosquitto)**:
   - 포트: 도커 내부망의 `1883`(TCP)과 `9001`(WebSockets)
   - 호스트 포트에는 연결하지 않고 도커 내부 네트워크(`sscloud-net`)로만 통신합니다.
   - 버전은 2.1.2 이고, 계정별 토픽 권한(ACL)을 적용했으며, persistence 를 켜서 재시작해도 금고 상태가 유지됩니다. 비밀번호 파일과 ACL 파일은 컨테이너의 `mosquitto`(1883) 소유에 권한 0600 이라서, 고칠 때는 `docker run` 으로 해야 합니다(일반 사용자 `scp` 로는 덮어쓰지 못합니다).
2. **`sscloud-server` (Python 3.11 Alpine)**:
   - 포트: 도커 내부망의 `8000`(HTTP Server)
   - 역할: 온프레미스 노드에 장애가 났을 때 페일오버 요청을 받아 `sscloud-mosquitto:1883` 으로 `safe/cmd` 를 발행하고, 라즈베리파이 브로커에도 이중으로 발행합니다.
3. **`sscloud-tunnel` (Cloudflare Tunnel 컨테이너)**:
   - 역할: 서버 포트를 인터넷에 직접 열지 않고, 서버 쪽에서 Cloudflare 로 연결을 걸어 요청을 받습니다. 받은 요청은 도커 내부 컨테이너 이름으로 바로 프록시합니다.
     - `sscloud.hwaserbit.kr` 은 `http://sscloud-server:8000` 으로 보냅니다.
     - `sscloud-mqtt.hwaserbit.kr` 은 `http://sscloud-mosquitto:9001` 으로 보냅니다.
4. **`sscloud-listener` (금고 이벤트 수신 리스너)**, 2026-11-15 추가:
   - 자기 브로커와 라즈베리파이 브로커를 함께 구독합니다. 라즈베리파이가 꺼져 있는 동안에도 강제 개방을 기록하는 것을 확인했습니다(2026-11-16 실측).

---

## 2. 외부망 확인 완료 내역

- **다이렉트 접근 차단 확인**:
  - 명령: `curl -s -i -X POST https://sscloud.hwaserbit.kr/cmd -H "Content-Type: application/json" -d '{"action": "UNLOCK"}'`
  - 결과: **`HTTP/2 403 Forbidden`** (`Forbidden: Direct access not allowed. Use gateway.`)
- **시크릿 헤더 포함 호출 확인**:
  - 명령: `curl -s -i -X POST https://sscloud.hwaserbit.kr/cmd -H "x-gateway-secret: <GATEWAY_SECRET>" ... (당시 값은 2026-11-13 교체됨)`
  - 결과: **`HTTP/2 200 OK`** (`{"success": true, "message": "Command UNLOCK published to Cloud Mosquitto (Failover)"}`)
- **WSS MQTT 핸드셰이크 확인**:
  - 명령: `curl --http1.1 -i -N -H "Connection: Upgrade" -H "Upgrade: websocket" https://sscloud-mqtt.hwaserbit.kr/mqtt`
  - 결과: **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt 확인)

---

## 3. 보안 적용 및 잔여 과제

- [x] **토큰 보안**: `.env` 파일 권한을 `chmod 600` 으로 설정해 다른 계정이 열어 볼 수 없습니다.
- [x] **다이렉트 침투 차단**: 게이트웨이를 거치지 않은 직접 조작을 막았습니다.
- [x] **격리 및 정리**: `docker compose down -v` 로 스택을 통째로 내릴 수 있습니다.
- [x] **라즈베리파이와 두 브로커 함께 다루기**: 브로커 브리지 대신, 명령은 서버의 이중 발행으로, 이벤트는 두 브로커를 구독하는 리스너로 풀었습니다(2026-11-15).
