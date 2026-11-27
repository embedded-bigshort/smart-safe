# SSPI 스마트 금고 서비스별 환경변수 및 시크릿 셋팅 가이드

- **문서 목적**: 프로젝트 내 각 서비스/기기별 환경변수 구성 가이드 및 시크릿 격리 원칙 명시
- **최종 수정일**: 2026-11-13
- **보안 원칙**: **최소 권한의 원칙 (Principle of Least Privilege, PoLP)** 및 **침해 피해 반경 최소화 (Blast Radius Reduction)**

---

## 1. 아키텍처 원칙: 왜 루트에 단일 `.env`를 두지 않는가?

프로젝트 루트에 모든 비밀키를 모아둔 하나의 거대한 `.env`를 만들고 전체 서비스가 공유(심볼릭 링크 등)하는 것은 업계 보안 표준에서 **대표적인 안티패턴(Anti-pattern)**으로 규정합니다.

1. **최소 권한의 원칙 (PoLP)**:
   - 외부 웹과 맞닿은 문지기(Cloudflare Worker)는 라즈베리파이 내부 MQTT 브로커 패스워드나 하드웨어 서명키를 알 이유가 없습니다.
   - 라즈베리파이 역시 외부 관리자 마스터 API 토큰을 보유할 이유가 없습니다.
2. **피해 반경 최소화 (Blast Radius Reduction)**:
   - 외부 게이트웨이가 침해당하더라도 내부 금고 제어 서명키(`HMAC_SECRET`)와 브로커 계정은 독립된 기계/디렉터리에 물리적으로 격리되어 있어 전체 시스템으로 공격이 전이되지 않습니다.
3. **물리적 배포 환경의 분리**:
   - Cloudflare Worker(서버리스 엣지), 라즈베리파이(온프레미스), RackNerd VPS(클라우드)는 물리적으로 완전히 분리된 환경이므로 각자의 격리된 환경변수를 주입받습니다.

---

## 2. 컴포넌트별 환경변수 매핑 테이블

| 컴포넌트 | 실행 위치 | 템플릿 파일 | 실제 환경변수 파일 |
| :--- | :--- | :--- | :--- |
| **1. 게이트웨이** | Cloudflare Worker (`ss-gateway`) | [`worker/.env.example`](../worker/.env.example) | [`worker/.env`](../worker/.env)<br>(대시보드 Secret — [4장](#4-게이트웨이-비밀값을-대시보드에-넣는-법)) |
| **2. 온프레미스 노드** | 라즈베리파이 4 (`sspi`) | [`rpi/.env.example`](../rpi/.env.example) | `/home/bigshort/app/.env`<br>([`rpi/.env`](../rpi/.env)) |
| **3. 클라우드 핫스페어** | RackNerd VPS (`sscloud`) | [`cloud/.env.example`](../cloud/.env.example) | `/mnt/work/.../.env`<br>([`cloud/.env`](../cloud/.env)) |
| **4. 금고 단말** | ESP32 Board | [`src/.env.example`](../src/.env.example) | [`src/.env`](../src/.env) |

### 2-1. 템플릿 키 목록 (자동 생성)

각 `.env.example` 의 키와 바로 위 주석을 `python3 scripts/doc_check.py --write` 가 그대로 옮긴 표다. 설명을 고치려면 `.env.example` 의 주석을 고친다. 깃허브 액션이 이 표가 예시 파일과 다르면 실패로 막는다.

<!-- doc-check:env-keys 시작 — scripts/doc_check.py --write 가 각 .env.example 에서 다시 그린다. 손으로 고치지 말 것 -->
| 템플릿 | 키 | 설명 (템플릿 주석) |
|---|---|---|
| `worker/.env.example` | `CMD_AUTH_TOKEN` | [상대경로: worker/src/index.js] 외부 관리자 직접 제어 API (/cmd) Bearer 인증 토큰 |
| `worker/.env.example` | `GATEWAY_SECRET` | [상대경로: worker/src/index.js <-> rpi/.env] 백엔드 전달용 게이트웨이 시크릿 (x-gateway-secret) |
| `worker/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 앱 (2026-11-17) — DISCORD_PUBLIC_KEY 는 Cloudflare 대시보드 Secret 에도 같은 값으로 등록한다 |
| `worker/.env.example` | `DISCORD_APP_ID` | 아래 둘은 슬래시 명령 등록(scripts/register_discord_commands.py)에만 쓴다 — 대시보드에는 넣지 않는다 |
| `worker/.env.example` | `DISCORD_BOT_TOKEN` | 아래 둘은 슬래시 명령 등록(scripts/register_discord_commands.py)에만 쓴다 — 대시보드에는 넣지 않는다 |
| `rpi/.env.example` | `GATEWAY_SECRET` | [상대경로: rpi/sspi_server.py <-> worker/.env] 게이트웨이 내부 통신 인증 시크릿 |
| `rpi/.env.example` | `HMAC_MASTER_KEY` | [상대경로: rpi/sspi_server.py <-> src/main.cpp] 금고 제어 명령 서명키 파생용 시스템 마스터 키 |
| `rpi/.env.example` | `MQTT_USER` | [상대경로: rpi/sspi_server.py] 온프레미스 Mosquitto MQTT 브로커 백엔드 접속 계정 및 비밀번호 |
| `rpi/.env.example` | `MQTT_PASS` | [상대경로: rpi/sspi_server.py] 온프레미스 Mosquitto MQTT 브로커 백엔드 접속 계정 및 비밀번호 |
| `rpi/.env.example` | `DEFAULT_TARGET_MAC` | [상대경로: rpi/sspi_server.py] 명령을 보낼 기본 금고 — 없으면 서버 코드의 기본값을 쓴다 |
| `rpi/.env.example` | `DEFAULT_TARGET_DSN` | [상대경로: rpi/sspi_server.py] 명령을 보낼 기본 금고 — 없으면 서버 코드의 기본값을 쓴다 |
| `rpi/.env.example` | `HMAC_SECRET` | [옛 이름] HMAC_MASTER_KEY 의 예전 이름 — 서버는 HMAC_MASTER_KEY 를 먼저 읽고 그게 없을 때만 이 값을 쓴다 (같은 값을 넣거나 비워 둠) |
| `rpi/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 연동 (2026-11-17) Developer Portal → 앱 → General Information 의 Public Key (서명 재확인용, 비밀은 아님) |
| `rpi/.env.example` | `DISCORD_ALLOWED_CHANNEL_IDS` | 금고를 다룰 수 있는 디스코드 채널 ID, 쉼표로 구분 (비어 있으면 모든 채널을 거부하고 누른 채널 ID 만 서버 기록에 남김) |
| `rpi/.env.example` | `DISCORD_WEBHOOK_URL` | 경보를 보낼 채널의 웹훅 주소 (비밀값) |
| `rpi/.env.example` | `DISCORD_BOT_TOKEN` | 디스코드 금고 채널 카드·역할 목록 읽기 — 봇 토큰(비밀값, Developer Portal → Bot → Reset Token). 금고를 다룰 수 있는 사람은 ID 를 넣지 않고 디스코드 «관리자» 권한과 «금고 사용자» 역할로 정한다 |
| `rpi/.env.example` | `DISCORD_PANEL_CHANNEL_ID` | 조작 카드를 띄울 채널 ID (허용 채널과 같은 값) |
| `rpi/.env.example` | `DISCORD_SILENT` | 비우거나 0 = 알림 켬(기본) · 1 = 무음 시험(모든 카드에 무음, 아무도 안 부름) |
| `rpi/.env.example` | `BATT_AVG_MA` | 9V 비상 배터리 추정 (선택 — 비우면 리스너 기본값: 알카라인 600mAh · 쓸 수 있는 몫 0.8 · 평균 15mA · 기준 24시간) 12단계에서 잰 잠든 동안의 평균 전류(mA)를 BATT_AVG_MA 에 넣는다 |
| `cloud/.env.example` | `TUNNEL_TOKEN` | [상대경로: cloud/docker-compose.yml] Cloudflare Zero Trust Tunnel 커넥터 토큰 |
| `cloud/.env.example` | `GATEWAY_SECRET` | [상대경로: cloud/server/server.py <-> worker/.env] 게이트웨이 내부 통신 인증 시크릿 |
| `cloud/.env.example` | `HMAC_MASTER_KEY` | [상대경로: cloud/server/server.py <-> src/main.cpp] 금고 제어 명령 서명키 파생용 시스템 마스터 키 |
| `cloud/.env.example` | `MQTT_USER` | [상대경로: cloud/server/server.py] 클라우드 Mosquitto MQTT 브로커 접속 계정 및 비밀번호 |
| `cloud/.env.example` | `MQTT_PASS` | [상대경로: cloud/server/server.py] 클라우드 Mosquitto MQTT 브로커 접속 계정 및 비밀번호 |
| `cloud/.env.example` | `DEFAULT_TARGET_MAC` | [상대경로: cloud/server/server.py·listener] 명령을 보낼 기본 금고 — compose 가 그대로 넘기므로 비우면 빈 값이 되어 대상 금고가 정해지지 않는다 (반드시 채움) |
| `cloud/.env.example` | `DEFAULT_TARGET_DSN` | [상대경로: cloud/server/server.py·listener] 명령을 보낼 기본 금고 — compose 가 그대로 넘기므로 비우면 빈 값이 되어 대상 금고가 정해지지 않는다 (반드시 채움) |
| `cloud/.env.example` | `HMAC_SECRET` | [옛 이름] HMAC_MASTER_KEY 의 예전 이름 — 서버는 HMAC_MASTER_KEY 를 먼저 읽고 그게 없을 때만 이 값을 쓴다 (같은 값을 넣거나 비워 둠) |
| `cloud/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 연동 (2026-11-17) Developer Portal → 앱 → General Information 의 Public Key (서명 재확인용, 비밀은 아님) |
| `cloud/.env.example` | `DISCORD_ALLOWED_CHANNEL_IDS` | 금고를 다룰 수 있는 디스코드 채널 ID, 쉼표로 구분 (비어 있으면 모든 채널을 거부하고 누른 채널 ID 만 서버 기록에 남김) |
| `cloud/.env.example` | `DISCORD_WEBHOOK_URL` | 경보를 보낼 채널의 웹훅 주소 (비밀값) |
| `cloud/.env.example` | `DISCORD_BOT_TOKEN` | 디스코드 금고 채널 카드·역할 목록 읽기 — 봇 토큰(비밀값, Developer Portal → Bot → Reset Token). 금고를 다룰 수 있는 사람은 ID 를 넣지 않고 디스코드 «관리자» 권한과 «금고 사용자» 역할로 정한다 |
| `cloud/.env.example` | `DISCORD_PANEL_CHANNEL_ID` | 조작 카드를 띄울 채널 ID (허용 채널과 같은 값) |
| `cloud/.env.example` | `DISCORD_SILENT` | 비우거나 0 = 알림 켬(기본) · 1 = 무음 시험(모든 카드에 무음, 아무도 안 부름) |
| `cloud/.env.example` | `BATT_AVG_MA` | 9V 비상 배터리 추정 (선택 — 비우면 리스너 기본값: 알카라인 600mAh · 쓸 수 있는 몫 0.8 · 평균 15mA · 기준 24시간) 12단계에서 잰 잠든 동안의 평균 전류(mA)를 BATT_AVG_MA 에 넣는다 |
| `src/.env.example` | `DEVICE_MAC` | [참고용 — 빌드가 읽지 않음] eFuse 공장 출하 고유 MAC 주소 (펌웨어가 실행 중에 읽는다, esptool read_mac 으로 확인) |
| `src/.env.example` | `DEVICE_DSN` | [참고용 — 빌드가 읽지 않음] MAC 뒤 3바이트로 펌웨어가 실행 중에 만드는 단말 식별자(DSN) |
| `src/.env.example` | `HMAC_MASTER_KEY` | [상대경로: rpi/.env <-> cloud/.env] 금고 서명키 파생용 시스템 마스터 키 |
| `src/.env.example` | `DERIVED_HMAC_KEY` | [참고용 — 빌드가 읽지 않음] 펌웨어가 실행 중에 SHA256(HMAC_MASTER_KEY + MAC) 으로 계산하는 64자리 기기별 서명키 |
| `src/.env.example` | `MQTT_PASS` | [금고 브로커 계정 비밀번호] 두 브로커 passwd 의 SSPI-SAFE-XXXXXX 계정 비밀번호와 같은 값 (빌드 때 펌웨어에 들어감) |
| `src/.env.example` | `OTA_PASSWORD` | [무선 업로드 OTA 비밀번호] 펌웨어 ArduinoOTA 와 esp32_ota 업로드가 같이 쓰는 값 (없으면 펌웨어가 OTA 를 켜지 않음) |
<!-- doc-check:env-keys 끝 -->

---

## 3. 대칭 키 및 동적 파생 키(KDF) 동기화 주의사항

1. **`GATEWAY_SECRET` (내부 사원증 통행증)**:
   - `worker/.env` $\leftrightarrow$ `rpi/.env` $\leftrightarrow$ `cloud/.env`
   - 위 3개 위치의 값이 글자 하나까지 같아야 게이트웨이가 전달한 요청을 백엔드가 403 으로 막지 않고 받습니다. (`worker/.env` 는 참고본이고 실제 워커 값은 대시보드 Secret — 4장)
2. **`HMAC_MASTER_KEY` (금고 고유 서명키 파생용 마스터 키)**:
   - `rpi/.env` $\leftrightarrow$ `cloud/.env` $\leftrightarrow$ `src/.env`
   - 백엔드와 금고가 같은 마스터 키로 `SHA256(HMAC_MASTER_KEY + DEVICE_MAC)` 을 만들기 때문에, 세 곳의 마스터 키가 같아야 서명 검사를 통과합니다. 금고 쪽 값은 `src/.env` 에 두면 빌드할 때 펌웨어에 들어갑니다.
3. **`MQTT_PASS` (금고 브로커 비밀번호, `src/.env`)**:
   - 두 브로커 `passwd` 의 `SSPI-SAFE-XXXXXX` 계정 비밀번호와 같아야 금고가 브로커에 로그인합니다.
4. **`OTA_PASSWORD` (무선 업로드 비밀번호, `src/.env`)**:
   - 펌웨어의 ArduinoOTA 와 `pio run -e esp32_ota -t upload` 가 같은 값을 씁니다. 없으면 펌웨어가 OTA 를 켜지 않습니다.

---

## 4. 게이트웨이 비밀값을 대시보드에 넣는 법

게이트웨이(Cloudflare Worker `ss-gateway`)의 비밀값 `CMD_AUTH_TOKEN`·`GATEWAY_SECRET` 은 파일로 올리지 않고 **대시보드에 넣습니다**(2장 표 1행). 값은 관리자에게 따로 받습니다.

![① 프로덕션 체크 ② 키 이름 ③ 값 ④ 비밀 체크 ⑤ 변수 추가 및 배포](images/env-add-variable.png)

1. Cloudflare 대시보드에서 **Workers & Pages → `ss-gateway` → Settings → Variables and Secrets** 로 가서 추가를 누르면 위 창이 뜹니다. 경로는 공식 문서의 영어 메뉴 이름입니다. 한국어 화면에서 메뉴 이름이 어떻게 나오는지는 확인하지 않았습니다. (미검증)
2. **① 환경** — **프로덕션**만 체크합니다. 게이트웨이는 `wrangler.toml` 에 환경을 따로 나누지 않아 프로덕션 하나뿐입니다.
3. **② 키** — 변수 이름을 적습니다. 예: `GATEWAY_SECRET`
4. **③ 값** — 그 변수의 값을 붙여 넣습니다. **키와 값은 둘 다 넣어야 합니다.**
5. **④ 비밀** — 오른쪽 **비밀**을 꼭 체크합니다. 체크하지 않으면 비밀값이 일반 변수로 저장됩니다.
6. 둘 이상 넣을 때는 **+ 추가** 로 줄을 늘립니다. 창 안내대로 `.env` 내용을 키 칸에 통째로 붙여 넣어도 됩니다.
7. **⑤ 변수 추가 및 배포** 를 누릅니다. 버튼 이름대로 저장과 함께 배포됩니다.

> `GATEWAY_SECRET` 은 `rpi/.env`·`cloud/.env` 의 값과 같아야 합니다(3장).
