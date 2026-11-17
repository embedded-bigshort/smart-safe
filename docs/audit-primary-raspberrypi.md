# 1순위 온프레미스 노드 (라즈베리파이 4) 구축 및 보안 점검 보고서

- **노드 식별자**: `raspberrypi-sspi` (호스트: `bigshort@sspi.local`)
- **도메인**: 
  - 제어 백엔드 API: `https://sspi.hwaserbit.kr`
  - MQTT WebSockets: `wss://sspi-mqtt.hwaserbit.kr/mqtt`
- **구동 환경**: Raspberry Pi OS (Debian 13 Trixie, aarch64) — 2026-11-16 확인

---

## 1. 아키텍처 및 역할

1. **메인 제어 백엔드 서버 (`sspi_server.py`)**:
   - 포트: `127.0.0.1:8000` (Python Threading HTTP Server — 2026-11-15 부터 같은 기기 안에서만 열고 터널로만 들어온다)
   - 서비스: `systemd` 상시 가동 (`sspi-server.service`, 재부팅 시 자동 기동)
   - 엔드포인트: `GET /health`, `POST /cmd`(UNLOCK·SEAL·STATUS 만), `POST /interactions`(디스코드 Ed25519 서명 재확인 → 허용 채널 → 관리자 권한·«금고 사용자» 역할 → UNLOCK·SEAL·STATUS 발행, 2026-11-17)
   - 이중 발행: 받은 명령을 sscloud 브로커에도 넣는다(인증서 검증·PUBACK 확인·결과 로그)
   - 역할: 요청 수신 후 로컬 Mosquitto (`127.0.0.1:1883`)의 `safe/cmd` 토픽으로 즉시 발행.
2. **온프레미스 MQTT 브로커 (Eclipse Mosquitto)**:
   - 포트: `127.0.0.1:1883` (로컬 TCP), `127.0.0.1:9001` (WebSockets — 터널만 붙음)
   - 판: 2.1.2 (2026-11-16 공식 저장소 repo.mosquitto.org 로 올림 — 저장소 설정 `rpi/mosquitto/mosquitto.sources`)
   - 인증: 계정·비밀번호 + 계정별 토픽 권한(ACL, `rpi/mosquitto/acl`), 비밀번호·ACL 파일은 `mosquitto` 소유 0600
   - 서비스: `systemd` 상시 가동 (`mosquitto.service`)
3. **Cloudflare Tunnel (`cloudflared`)**:
   - 서비스: `cloudflared.service` 상시 가동
   - 공개 호스트명 라우팅:
     - `sspi.hwaserbit.kr` $\rightarrow$ `http://localhost:8000`
     - `sspi-mqtt.hwaserbit.kr` $\rightarrow$ `http://localhost:9001`
4. **금고 이벤트 수신 리스너 (`uplink_listener.py`)** — 2026-11-15 추가:
   - 서비스: `sspi-listener.service` (`rpi/systemd/sspi-listener.service`)
   - 자기 브로커와 sscloud 브로커를 함께 구독해 강제 개방·연결 끊김을 기록한다 (`logs/sspi-events.jsonl`)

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

- [x] **다이렉트 호출 차단**: `x-gateway-secret` 헤더 없이는 외부에서 직접 조작 불가.
- [x] **포트 은닉**: 공유기 포트포워딩 없이 터널로만 들어오고, 2026-11-15 부터 서버·브로커 포트도 127.0.0.1 에만 연다.
- [x] **Mosquitto 인증 강화**: 계정 인증(2026-11-11) → 계정별 토픽 권한 ACL(2026-11-15) → 2.1.2 와 파일 권한 공식 기준(2026-11-16).
