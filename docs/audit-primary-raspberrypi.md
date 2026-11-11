# 1순위 온프레미스 노드 (라즈베리파이 4) 구축 및 보안 점검 보고서

- **노드 식별자**: `raspberrypi-sspi` (호스트: `bigshort@sspi.local`)
- **도메인**: 
  - 제어 백엔드 API: `https://sspi.hwaserbit.kr`
  - MQTT WebSockets: `wss://sspi-mqtt.hwaserbit.kr/mqtt`
- **구동 환경**: Raspberry Pi OS (Debian 12 Bookworm, aarch64)

---

## 1. 아키텍처 및 역할

1. **메인 제어 백엔드 서버 (`sspi_server.py`)**:
   - 포트: `8000` (Python Threading HTTP Server)
   - 서비스: `systemd` 상시 가동 (`sspi-server.service`, 재부팅 시 자동 기동)
   - 엔드포인트: `GET /health`, `POST /cmd`, `POST /interactions`
   - 역할: 요청 수신 후 로컬 Mosquitto (`127.0.0.1:1883`)의 `safe/cmd` 토픽으로 즉시 발행.
2. **온프레미스 MQTT 브로커 (Eclipse Mosquitto)**:
   - 포트: `1883` (로컬 TCP), `9001` (WebSockets 리스너)
   - 서비스: `systemd` 상시 가동 (`mosquitto.service`)
3. **Cloudflare Tunnel (`cloudflared`)**:
   - 서비스: `sspi-tunnel.service` 상시 가동
   - 공개 호스트명 라우팅:
     - `sspi.hwaserbit.kr` $\rightarrow$ `http://localhost:8000`
     - `sspi-mqtt.hwaserbit.kr` $\rightarrow$ `http://localhost:9001`

---

## 2. 외부망 확인 완료 내역

- **다이렉트 접근 차단 확인**:
  - 명령: `curl -s -i -X POST https://sspi.hwaserbit.kr/cmd -H "Content-Type: application/json" -d '{"action": "UNLOCK"}'`
  - 결과: **`HTTP/2 403 Forbidden`** (`Forbidden: Direct access not allowed. Use gateway.`)
- **시크릿 헤더 포함 호출 확인**:
  - 명령: `curl -s -i -X POST https://sspi.hwaserbit.kr/cmd -H "x-gateway-secret: bigshort-safe-secret-key-2026-v1" ...`
  - 결과: **`HTTP/2 200 OK`** (`{"success": true, "message": "Command UNLOCK published to Mosquitto"}`)
- **WSS MQTT 핸드셰이크 확인**:
  - 명령: `curl --http1.1 -i -N -H "Connection: Upgrade" -H "Upgrade: websocket" https://sspi-mqtt.hwaserbit.kr/mqtt`
  - 결과: **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt 확인)

---

## 3. 보안 적용 및 잔여 과제

- [x] **다이렉트 호출 차단**: `x-gateway-secret` 헤더 없이는 외부에서 직접 조작 불가.
- [x] **포트 은닉**: 라즈베리파이의 어떤 포트도 외부 공유기 포트포워딩 없이 100% 비노출.
- [ ] **Mosquitto 인증 강화**: 현재 `allow_anonymous true` $\rightarrow$ 추후 계정 인증 적용 고려.
