# Cloudflare Gateway Worker 구축 및 보안 점검 보고서

> 이 보고서는 2026-11-11~17 시점의 점검 기록입니다. 2026-11-29 에 다시 점검한 결과는 바로 아래 상자에 있습니다. 이후 바뀐 내용은 [README](../README.md)가 더 최신입니다.

- **컴포넌트**: L7(응용 계층) 스마트 게이트웨이 (`safe-gateway`)
- **도메인**: `https://safe.hwaserbit.kr` (기본 주소: `https://ss-gateway.hwaserbit.workers.dev`)
- **배포 형태**: Cloudflare Serverless Workers (전 세계 300곳 이상의 엣지 로케이션)

이 문서에서 1순위는 라즈베리파이(평소 담당), 2순위는 클라우드 VPS(예비)입니다. 워커(Cloudflare Worker 게이트웨이)는 금고와 관리자가 접속하는 유일한 주소로, 요청을 1순위로 보내고 답이 없으면 2순위로 넘깁니다. 이렇게 장애 때 예비 서버로 자동으로 넘어가는 것을 페일오버라고 부릅니다. MQTT 는 기기와 서버가 짧은 메시지를 주고받는 통신 규약이고, WSS 는 암호화된 웹소켓 연결입니다.

> **2026-11-29 재점검** — 같은 명령을 지금 상태에 다시 돌렸습니다. 금고를 실제로 여는 `UNLOCK` 대신 읽기 전용 `STATUS` 를 보냈습니다.
> - ✔ `/health` 200 · `security_header_active: true` · 1순위 응답 한도 1.2초
> - ✔ `/cmd` 토큰 없음·틀린 토큰 401, 토큰을 붙인 `STATUS` 200
> - ✔ 페일오버: 라즈베리파이가 보류 중이라 꺼져 있어 `x-gateway-routed-to: secondary-cloud` 로 넘어갔고, 금고가 그 명령을 받아 검증을 통과해 집행했습니다(금고 기록 11:39:07).
> - ✔ `/interactions` 서명 없는 요청 401 · 웹소켓 `wss://safe.hwaserbit.kr/mqtt` 101(`mqtt`)
> - 남은 과제였던 «2순위 실패 응답을 200 으로 감쌈» 은 같은 날 고쳐 배포했습니다(아래 3장). 비밀값이 빠졌을 때의 503 은 코드에 있지만, 비밀값을 빼 보는 시험은 하지 않았습니다.

---

## 1. 아키텍처 및 역할

1. **디스코드 인터랙션 웹훅 프록시 (`POST /interactions`)**:
   - 디스코드의 3초 응답 제한을 지키려고 1순위(라즈베리파이)를 기다리는 시간을 **1.2초**로 제한했습니다.
   - 1순위가 시간 안에 답하지 않거나 네트워크 장애가 나면 즉시 2순위(RackNerd 클라우드)로 같은 요청 패킷을 자동으로 다시 보냅니다(페일오버).
2. **금고 단말 전용 WSS MQTT 투명 프록시 (`GET /mqtt`, `Upgrade: websocket`)**:
   - ESP32 가 접속하는 단일 진입점입니다(`wss://safe.hwaserbit.kr/mqtt`).
   - 먼저 1순위 `sspi-mqtt.hwaserbit.kr/mqtt` 에 연결하고, 장애가 있으면 2순위 `sscloud-mqtt.hwaserbit.kr/mqtt` 에 자동으로 연결합니다.
3. **직접 제어 API 프록시 (`POST /cmd`)**:
   - 관리자나 웹 프론트엔드가 직접 보내는 제어 요청을 라우팅하고 페일오버합니다.
4. **보안 시크릿 헤더 자동 주입**:
   - 백엔드로 패킷을 넘길 때 `x-gateway-secret` 헤더를 자동으로 붙입니다.

---

## 2. 외부망 확인 완료 내역

- **헬스체크 (`GET /health`)**:
  - 명령: `curl -s -i https://safe.hwaserbit.kr/health`
  - 결과: `HTTP/2 200 OK` (`role: failover-gateway`, `security_header_active: true`)
- **제어 명령 라우팅 (`POST /cmd`)**:
  - 명령: `curl -s -i -X POST https://safe.hwaserbit.kr/cmd -H "Authorization: Bearer <CMD_AUTH_TOKEN>" -H "Content-Type: application/json" -d '{"action": "STATUS"}'`
  - 결과: `HTTP/2 200 OK` (`x-gateway-routed-to: primary-onpremise`) 이고, 토큰이 없거나 틀리면 `401` 이 나옵니다(2026-11-15 확인).
  - 라즈베리파이가 꺼져 있으면 `x-gateway-routed-to: secondary-cloud` 로 넘어가 금고까지 닿는 것을 확인했습니다(2026-11-16).
- **WSS MQTT 웹소켓 핸드셰이크 (`wss://safe.hwaserbit.kr/mqtt`)**:
  - 명령: `curl --http1.1 -i -N -H "Connection: Upgrade" -H "Upgrade: websocket" https://safe.hwaserbit.kr/mqtt`
  - 결과: **`HTTP/1.1 101 Switching Protocols`** (Sec-WebSocket-Protocol: mqtt 확인)

---

## 3. 보안 적용 및 잔여 과제

- [x] **백엔드 다이렉트 차단 키 연동**: Worker 가 백엔드로 보낼 때 내부 비밀 키를 자동으로 넣습니다.
- [x] **비밀값 소스 분리**: `GATEWAY_SECRET` 과 `CMD_AUTH_TOKEN` 은 Cloudflare 대시보드의 Secret 으로만 등록했습니다(2026-11-13 이관, 소스 기본값은 2026-11-15 제거). 값이 빠져 있으면 «비밀값 미등록» 503 으로 알립니다(로컬 커밋 `c6ac254` 이며 다음 배포 때 반영됩니다).
- [x] **디스코드 Ed25519 서명 검증**: 워커의 `/interactions` 는 `DISCORD_PUBLIC_KEY`(대시보드 Secret)로 서명을 확인한 요청만 서버로 넘깁니다. 공개키가 없으면 503, 서명이 틀리거나 없거나 300초가 지난 요청은 401 입니다. 두 서버도 서명을 다시 확인합니다(2026-11-17).
- [x] **2순위 실패 응답** (2026-11-29 고쳐 배포): 예전에는 2순위로 넘어간 응답이 실패해도 HTTP 200 으로 감싸서, 상태 코드만 보는 쪽이 실패를 성공으로 읽었습니다. 이제 2순위의 상태 코드(예: 403·500)를 그대로 넘기고, 2순위마저 닿지 않으면 두 노드의 실패 이유를 담은 502 를 돌려줍니다. 가짜 응답으로 네 경우(1순위 성공 · 2순위 성공 · 2순위 403 · 둘 다 안 닿음)를 돌려 확인했고, 배포 뒤에는 2순위가 400 으로 거부하는 시험 명령에 게이트웨이도 400 을 돌려주는 것을 확인했습니다(정상 `STATUS` 는 200).
