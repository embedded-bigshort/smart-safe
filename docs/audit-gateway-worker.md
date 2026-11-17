# Cloudflare Gateway Worker 구축 및 보안 점검 보고서

- **컴포넌트**: L7 스마트 게이트웨이 (`safe-gateway`)
- **도메인**: `https://safe.hwaserbit.kr` (기본 주소: `https://ss-gateway.hwaserbit.workers.dev`)
- **배포 형태**: Cloudflare Serverless Workers (글로벌 300+ 엣지 로케이션)

---

## 1. 아키텍처 및 역할

1. **디스코드 인터랙션 웹훅 프록시 (`POST /interactions`)**:
   - 디스코드 3초 응답 제한을 엄수하기 위해 1순위(라즈베리파이) 대기 시간을 **1.2초**로 상한 제한.
   - 1순위 타임아웃 또는 네트워크 장애 시 즉시 2순위(RackNerd 클라우드)로 동일 요청 패킷을 자동 재전송(Failover).
2. **금고 단말 전용 WSS MQTT 투명 프록시 (`GET /mqtt`, `Upgrade: websocket`)**:
   - ESP32의 단일 진입점 역할 (`wss://safe.hwaserbit.kr/mqtt`).
   - 1순위 `sspi-mqtt.hwaserbit.kr/mqtt` 시도 $\rightarrow$ 장애 시 2순위 `sscloud-mqtt.hwaserbit.kr/mqtt` 자동 연결.
3. **직접 제어 API 프록시 (`POST /cmd`)**:
   - 관리자 또는 웹 프론트엔드의 직접 제어 요청 라우팅 및 페일오버.
4. **보안 시크릿 헤더 자동 주입**:
   - 백엔드로 패킷 전달 시 `x-gateway-secret` 헤더 자동 첨부.

---

## 2. 외부망 확인 완료 내역

- **헬스체크 (`GET /health`)**:
  - 명령: `curl -s -i https://safe.hwaserbit.kr/health`
  - 결과: `HTTP/2 200 OK` (`role: failover-gateway`, `security_header_active: true`)
- **제어 명령 라우팅 (`POST /cmd`)**:
  - 명령: `curl -s -i -X POST https://safe.hwaserbit.kr/cmd -H "Authorization: Bearer <CMD_AUTH_TOKEN>" -H "Content-Type: application/json" -d '{"action": "STATUS"}'`
  - 결과: `HTTP/2 200 OK` (`x-gateway-routed-to: primary-onpremise`) · 토큰이 없거나 틀리면 `401` (2026-11-15 확인)
  - 라즈베리파이가 꺼져 있으면 `x-gateway-routed-to: secondary-cloud` 로 넘어가 금고까지 닿는 것을 확인했다(2026-11-16).
- **WSS MQTT 웹소켓 핸드셰이크 (`wss://safe.hwaserbit.kr/mqtt`)**:
  - 명령: `curl --http1.1 -i -N -H "Connection: Upgrade" -H "Upgrade: websocket" https://safe.hwaserbit.kr/mqtt`
  - 결과: **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt 확인)

---

## 3. 보안 적용 및 잔여 과제

- [x] **백엔드 다이렉트 차단 키 연동**: Worker가 백엔드로 보낼 때 내부 비밀 키 자동 주입.
- [x] **비밀값 소스 분리**: `GATEWAY_SECRET`·`CMD_AUTH_TOKEN` 은 Cloudflare 대시보드 Secret 으로만 등록(2026-11-13 이관, 소스 기본값은 2026-11-15 제거). 값이 빠지면 «비밀값 미등록» 503 으로 알린다(로컬 커밋 `c6ac254` — 다음 배포 때 반영).
- [x] **디스코드 Ed25519 서명 검증**: 워커 `/interactions` 가 `DISCORD_PUBLIC_KEY`(대시보드 Secret)로 서명을 확인한 요청만 서버로 넘긴다 — 공개키가 없으면 503, 서명 틀림·없음·300초 지난 요청은 401. 두 서버도 서명을 다시 확인한다(2026-11-17).
- [ ] **2순위 실패 응답**: 2순위로 넘어간 응답은 실패여도 HTTP 200 으로 감싸서 돌려준다 — 본문의 `success` 로 판단해야 한다.
