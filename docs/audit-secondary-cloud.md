# 2순위 클라우드 핫스페어 노드 (RackNerd VPS) 구축 및 보안 점검 보고서

- **노드 식별자**: `racknerd-sscloud` (호스트: `s5a-tunnel.s5a`, 공인 IP: 107.174.90.159)
- **도메인**: 
  - 제어 백엔드 API: `https://sscloud.hwaserbit.kr`
  - MQTT WebSockets: `wss://sscloud-mqtt.hwaserbit.kr/mqtt`
- **구동 환경**: Ubuntu 22.04.5 LTS / Docker Compose v5.3.1
- **배포 경로**: `/mnt/work/docker_compose/smart-safe-server/`

---

## 1. 아키텍처 및 역할

호스트를 어지럽히지 않고 포트 충돌을 피하려고 **도커 컴포즈 한 스택**으로 띄운다 (2026-11-15 부터 컨테이너 4개 — 리스너 추가):

1. **`sscloud-mosquitto` (Eclipse Mosquitto)**:
   - 포트: 도커 내부망 `1883` (TCP), `9001` (WebSockets)
   - 호스트 포트 바인딩 없이 도커 내부 네트워크(`sscloud-net`)로만 통신.
   - 판 2.1.2 · 계정별 토픽 권한(ACL) · persistence 켬(재시작해도 금고 상태 유지) · 비밀번호·ACL 파일은 컨테이너 `mosquitto`(1883) 소유 0600 — 고칠 때는 `docker run` 으로 (일반 사용자 `scp` 로는 못 덮어씀)
2. **`sscloud-server` (Python 3.11 Alpine)**:
   - 포트: 도커 내부망 `8000` (HTTP Server)
   - 역할: 온프레미스 노드 장애 시 페일오버 요청 수신 $\rightarrow$ `sscloud-mosquitto:1883`으로 `safe/cmd` 발행, 라즈베리파이 브로커에도 이중 발행.
3. **`sscloud-tunnel` (Cloudflare Tunnel 컨테이너)**:
   - 역할: 외부 요청을 도커 내부 컨테이너 이름으로 바로 프록시
     - `sscloud.hwaserbit.kr` $\rightarrow$ `http://sscloud-server:8000`
     - `sscloud-mqtt.hwaserbit.kr` $\rightarrow$ `http://sscloud-mosquitto:9001`
4. **`sscloud-listener` (금고 이벤트 수신 리스너)** — 2026-11-15 추가:
   - 자기 브로커와 라즈베리파이 브로커를 함께 구독. 라즈베리파이가 꺼진 동안에도 강제 개방을 기록한다(2026-11-16 실측).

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

- [x] **토큰 보안**: `.env` 파일 퍼미션 `chmod 600` 적용 (타 계정 열람 불가).
- [x] **다이렉트 침투 차단**: 게이트웨이 경유 외 직접 조작 차단 완료.
- [x] **격리 및 정리**: `docker compose down -v` 로 스택을 통째로 내릴 수 있다.
- [x] **라즈베리파이와 두 브로커 함께 다루기**: 브로커 브리지 대신 명령은 서버 이중 발행, 이벤트는 두 브로커를 구독하는 리스너로 풀었다(2026-11-15).
