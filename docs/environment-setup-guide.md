# SSPI 스마트 금고 서비스별 환경변수 및 시크릿 셋팅 가이드

이 문서는 스마트 금고를 이루는 서비스와 기기마다 환경변수(비밀번호, 토큰 같은 설정값)를 어디에 어떻게 두는지 설명합니다. 비밀값을 한곳에 모으지 않고 서비스마다 나누어 두는 이유도 함께 적었습니다.

- **최종 수정일**: 2026-11-28
- **보안 원칙**: 각 서비스에는 그 서비스가 실제로 쓰는 비밀값만 줍니다(최소 권한 원칙, PoLP). 그래서 한 곳이 뚫려도 피해가 그곳에서 그칩니다(피해 범위 줄이기).

---

## 1. 왜 저장소 최상위에 `.env` 하나만 두지 않는가

모든 비밀값을 저장소 최상위의 `.env` 하나에 모으고 모든 서비스가 그것을 함께 쓰는 방식(심볼릭 링크 등)은, 보안에서 피해야 할 대표적인 방식으로 꼽힙니다. 이 프로젝트는 그 대신 서비스마다 자기 `.env` 를 따로 둡니다. 이유는 세 가지입니다.

1. **최소 권한 원칙 (PoLP)**: 각 서비스에는 꼭 필요한 비밀값만 줍니다.
   - 인터넷과 바로 맞닿은 게이트웨이(Cloudflare Worker)는 라즈베리파이 안의 MQTT 브로커 비밀번호나 금고 서명 키를 알 필요가 없습니다.
   - 라즈베리파이도 외부 관리자가 쓰는 접근 토큰을 가지고 있을 필요가 없습니다.
2. **피해 범위 줄이기**:
   - 게이트웨이가 뚫리더라도 금고 명령 서명용 마스터 키(`HMAC_MASTER_KEY`)와 브로커 계정은 다른 기계, 다른 폴더에 따로 있으므로 공격이 시스템 전체로 번지지 않습니다.
3. **실행 환경이 물리적으로 다름**:
   - 게이트웨이는 Cloudflare 네트워크에서 도는 서버리스 코드이고, 라즈베리파이는 팀이 직접 둔 기기이며, RackNerd VPS 는 클라우드 서버입니다. 세 곳은 완전히 떨어져 있으므로 각자 자기 환경변수를 따로 받습니다.

---

## 2. 서비스별 환경변수 파일

아래 표는 서비스마다 예시 파일(템플릿)과 실제 값을 넣는 파일이 어디 있는지 보여 줍니다. 실제 값 파일(`.env`)은 `.gitignore` 에 들어 있어 저장소에 올라가지 않습니다.

| 구성 요소 | 실행 위치 | 템플릿 파일 | 실제 환경변수 파일 |
| :--- | :--- | :--- | :--- |
| **1. 게이트웨이** | Cloudflare Worker (`ss-gateway`) | [`worker/.env.example`](../worker/.env.example) | [`worker/.env`](../worker/.env)<br>(실제 값은 대시보드에 넣음 — [«게이트웨이 비밀값을 대시보드에 넣는 법»](#4-게이트웨이-비밀값을-대시보드에-넣는-법)) |
| **2. 1순위 서버** | 라즈베리파이 4 (`sspi`) | [`rpi/.env.example`](../rpi/.env.example) | `/home/bigshort/app/.env`<br>([`rpi/.env`](../rpi/.env)) |
| **3. 2순위 서버 (예비)** | RackNerd VPS (`sscloud`) | [`cloud/.env.example`](../cloud/.env.example) | `/mnt/work/.../.env`<br>([`cloud/.env`](../cloud/.env)) |
| **4. 금고** | ESP32 Board | [`src/.env.example`](../src/.env.example) | [`src/.env`](../src/.env) |

### 2-1. 템플릿 키 목록 (자동 생성)

아래 표는 `python3 scripts/doc_check.py --write` 가 각 `.env.example` 의 키와 그 바로 위 주석을 그대로 옮겨 만든 것입니다. 설명을 고치려면 이 표가 아니라 `.env.example` 의 주석을 고친 뒤 같은 명령으로 다시 만듭니다. 이 표가 예시 파일과 다르면 깃허브 액션의 문서 검사가 실패합니다.

<!-- doc-check:env-keys 시작 — scripts/doc_check.py --write 가 각 .env.example 에서 다시 그린다. 손으로 고치지 말 것 -->
| 템플릿 | 키 | 설명 (템플릿 주석) |
|---|---|---|
| `worker/.env.example` | `CMD_AUTH_TOKEN` | 관리자가 /cmd 로 금고에 직접 명령할 때 쓰는 접근 토큰(Bearer). 읽는 코드: worker/src/index.js |
| `worker/.env.example` | `GATEWAY_SECRET` | 게이트웨이가 서버로 요청을 넘길 때 붙이는 비밀 헤더(x-gateway-secret) 값. rpi/.env, cloud/.env 와 같은 값이어야 한다. 읽는 코드: worker/src/index.js |
| `worker/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 앱 (2026-11-17). DISCORD_PUBLIC_KEY 는 Cloudflare 대시보드의 비밀값(Secret)에도 같은 값으로 등록한다 |
| `worker/.env.example` | `DISCORD_APP_ID` | 아래 둘은 슬래시 명령 등록(scripts/register_discord_commands.py)에만 쓰고, 대시보드에는 넣지 않는다 |
| `worker/.env.example` | `DISCORD_BOT_TOKEN` | 아래 둘은 슬래시 명령 등록(scripts/register_discord_commands.py)에만 쓰고, 대시보드에는 넣지 않는다 |
| `rpi/.env.example` | `GATEWAY_SECRET` | 게이트웨이가 붙여 보내는 비밀 헤더 값. worker/.env 와 같은 값이어야 한다. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `HMAC_MASTER_KEY` | 기기별 명령 서명 키를 계산하는 마스터 키. 금고(src/.env)와 같은 값이어야 한다. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `MQTT_USER` | 서버가 이 라즈베리파이의 Mosquitto 브로커에 접속할 계정과 비밀번호. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `MQTT_PASS` | 서버가 이 라즈베리파이의 Mosquitto 브로커에 접속할 계정과 비밀번호. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `DEFAULT_TARGET_MAC` | 명령을 보낼 기본 금고의 MAC 주소와 기기 일련번호(DSN). 비우면 서버 코드의 기본값을 쓴다. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `DEFAULT_TARGET_DSN` | 명령을 보낼 기본 금고의 MAC 주소와 기기 일련번호(DSN). 비우면 서버 코드의 기본값을 쓴다. 읽는 코드: rpi/sspi_server.py |
| `rpi/.env.example` | `HMAC_SECRET` | HMAC_MASTER_KEY 의 옛 이름. 서버는 HMAC_MASTER_KEY 를 먼저 읽고, 그게 없을 때만 이 값을 쓴다 (같은 값을 넣거나 비워 둔다) |
| `rpi/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 연동 (2026-11-17). Developer Portal → 앱 → General Information 의 Public Key. 디스코드 서명을 다시 확인할 때 쓰며, 비밀값은 아니다 |
| `rpi/.env.example` | `DISCORD_ALLOWED_CHANNEL_IDS` | 금고를 다룰 수 있는 디스코드 채널 ID, 쉼표로 구분. 비워 두면 모든 채널을 거부하고, 버튼을 누른 채널의 ID 만 서버 기록에 남긴다 |
| `rpi/.env.example` | `DISCORD_WEBHOOK_URL` | 경보를 보낼 채널의 웹훅 주소 (비밀값) |
| `rpi/.env.example` | `DISCORD_BOT_TOKEN` | 디스코드 봇 토큰(비밀값, Developer Portal → Bot → Reset Token). 금고 채널에 카드를 올리고 역할 목록을 읽는 데 쓴다. 금고를 다룰 수 있는 사람은 ID 로 적지 않고, 디스코드 «관리자» 권한과 «금고 사용자» 역할로 정한다 |
| `rpi/.env.example` | `DISCORD_PANEL_CHANNEL_ID` | 조작 카드를 띄울 채널 ID (허용 채널과 같은 값) |
| `rpi/.env.example` | `DISCORD_SILENT` | 비우거나 0 이면 알림을 켠다(기본). 1 이면 무음 시험으로, 모든 카드를 알림 없이 보내고 아무도 부르지 않는다 |
| `rpi/.env.example` | `BATT_AVG_MA` | 9V 비상 배터리 추정 (선택). 비우면 리스너 기본값을 쓴다: 알카라인 600mAh, 쓸 수 있는 몫 0.7, 평균 15mA, 기준 24시간. 보드 시험에서 잰, 잠든 동안의 평균 전류(mA)를 BATT_AVG_MA 에 넣는다 |
| `rpi/.env.example` | `BATT_RESERVE_H` | 배터리 교체를 요청하는 기준 — 남은 시간이 이 시간(시간 단위)보다 적으면 요청한다. 비우면 24 |
| `cloud/.env.example` | `TUNNEL_TOKEN` | Cloudflare Zero Trust 대시보드에서 받은 터널 연결 토큰. 읽는 곳: cloud/docker-compose.yml |
| `cloud/.env.example` | `GATEWAY_SECRET` | 게이트웨이가 붙여 보내는 비밀 헤더 값. worker/.env 와 같은 값이어야 한다. 읽는 코드: cloud/server/server.py |
| `cloud/.env.example` | `HMAC_MASTER_KEY` | 기기별 명령 서명 키를 계산하는 마스터 키. 금고(src/.env)와 같은 값이어야 한다. 읽는 코드: cloud/server/server.py |
| `cloud/.env.example` | `MQTT_USER` | 서버가 클라우드의 Mosquitto 브로커에 접속할 계정과 비밀번호. 읽는 코드: cloud/server/server.py |
| `cloud/.env.example` | `MQTT_PASS` | 서버가 클라우드의 Mosquitto 브로커에 접속할 계정과 비밀번호. 읽는 코드: cloud/server/server.py |
| `cloud/.env.example` | `DEFAULT_TARGET_MAC` | 명령을 보낼 기본 금고의 MAC 주소와 기기 일련번호(DSN). 반드시 채운다. compose 가 값을 그대로 넘기므로, 비우면 빈 값이 되어 대상 금고가 정해지지 않는다. 읽는 코드: cloud/server/server.py, listener |
| `cloud/.env.example` | `DEFAULT_TARGET_DSN` | 명령을 보낼 기본 금고의 MAC 주소와 기기 일련번호(DSN). 반드시 채운다. compose 가 값을 그대로 넘기므로, 비우면 빈 값이 되어 대상 금고가 정해지지 않는다. 읽는 코드: cloud/server/server.py, listener |
| `cloud/.env.example` | `HMAC_SECRET` | HMAC_MASTER_KEY 의 옛 이름. 서버는 HMAC_MASTER_KEY 를 먼저 읽고, 그게 없을 때만 이 값을 쓴다 (같은 값을 넣거나 비워 둔다) |
| `cloud/.env.example` | `DISCORD_PUBLIC_KEY` | 디스코드 연동 (2026-11-17). Developer Portal → 앱 → General Information 의 Public Key. 디스코드 서명을 다시 확인할 때 쓰며, 비밀값은 아니다 |
| `cloud/.env.example` | `DISCORD_ALLOWED_CHANNEL_IDS` | 금고를 다룰 수 있는 디스코드 채널 ID, 쉼표로 구분. 비워 두면 모든 채널을 거부하고, 버튼을 누른 채널의 ID 만 서버 기록에 남긴다 |
| `cloud/.env.example` | `DISCORD_WEBHOOK_URL` | 경보를 보낼 채널의 웹훅 주소 (비밀값) |
| `cloud/.env.example` | `DISCORD_BOT_TOKEN` | 디스코드 봇 토큰(비밀값, Developer Portal → Bot → Reset Token). 금고 채널에 카드를 올리고 역할 목록을 읽는 데 쓴다. 금고를 다룰 수 있는 사람은 ID 로 적지 않고, 디스코드 «관리자» 권한과 «금고 사용자» 역할로 정한다 |
| `cloud/.env.example` | `DISCORD_PANEL_CHANNEL_ID` | 조작 카드를 띄울 채널 ID (허용 채널과 같은 값) |
| `cloud/.env.example` | `DISCORD_SILENT` | 비우거나 0 이면 알림을 켠다(기본). 1 이면 무음 시험으로, 모든 카드를 알림 없이 보내고 아무도 부르지 않는다 |
| `cloud/.env.example` | `BATT_AVG_MA` | 9V 비상 배터리 추정 (선택). 비우면 리스너 기본값을 쓴다: 알카라인 600mAh, 쓸 수 있는 몫 0.7, 평균 15mA, 기준 24시간. 보드 시험에서 잰, 잠든 동안의 평균 전류(mA)를 BATT_AVG_MA 에 넣는다 |
| `cloud/.env.example` | `BATT_RESERVE_H` | 배터리 교체를 요청하는 기준 — 남은 시간이 이 시간(시간 단위)보다 적으면 요청한다. 비우면 24 |
| `src/.env.example` | `DEVICE_MAC` | 참고용(빌드가 읽지 않음). 공장에서 칩(eFuse)에 새겨진 고유 MAC 주소. 펌웨어가 실행 중에 읽으며, esptool read_mac 으로 확인할 수 있다 |
| `src/.env.example` | `DEVICE_DSN` | 참고용(빌드가 읽지 않음). 펌웨어가 실행 중에 MAC 뒤 3바이트로 만드는 기기 일련번호(DSN) |
| `src/.env.example` | `HMAC_MASTER_KEY` | 기기별 명령 서명 키를 계산하는 마스터 키. rpi/.env, cloud/.env 와 같은 값이어야 한다 (빌드 때 펌웨어에 들어감) |
| `src/.env.example` | `DERIVED_HMAC_KEY` | 참고용(빌드가 읽지 않음). 펌웨어가 실행 중에 SHA256(HMAC_MASTER_KEY + MAC) 으로 계산하는 64자리 기기별 서명 키 |
| `src/.env.example` | `MQTT_PASS` | 금고의 브로커 계정 비밀번호. 두 브로커 passwd 의 SSPI-SAFE-XXXXXX 계정 비밀번호와 같은 값 (빌드 때 펌웨어에 들어감) |
| `src/.env.example` | `OTA_PASSWORD` | 무선 업로드(OTA) 비밀번호. 펌웨어의 ArduinoOTA 와 esp32_ota 업로드가 같이 쓴다 (없으면 펌웨어가 OTA 를 켜지 않음) |
| `src/.env.example` | `SETUP_AP_PASS` | 설정 모드 Wi-Fi(Smart-Safe-<기기 번호 끝 6자리>-Setup) 비밀번호, 8자 이상. 없으면 비밀번호 없이 열리고 설정은 관리자 로그인 뒤에만 된다 (빌드 때 펌웨어에 들어감) |
<!-- doc-check:env-keys 끝 -->

---

## 3. 여러 곳에 같은 값을 넣어야 하는 키

아래 키들은 서로 다른 서비스가 같은 값을 써야 동작합니다. 한 곳만 바꾸면 요청이 거절되거나 서명 검사가 실패하므로, 바꿀 때는 적힌 곳을 모두 함께 바꿉니다.

1. **`GATEWAY_SECRET` (게이트웨이가 보낸 요청이라는 표시)**
   - 같은 값을 넣는 곳: `worker/.env`, `rpi/.env`, `cloud/.env`
   - 세 곳의 값이 글자 하나까지 같아야, 게이트웨이가 넘긴 요청을 서버가 403 으로 막지 않고 받습니다. `worker/.env` 는 참고용 사본이고, 실제 워커가 쓰는 값은 대시보드에 넣은 비밀값입니다(아래 «게이트웨이 비밀값을 대시보드에 넣는 법» 절).
2. **`HMAC_MASTER_KEY` (기기별 서명 키를 계산하는 마스터 키)**
   - 같은 값을 넣는 곳: `rpi/.env`, `cloud/.env`, `src/.env`
   - 서버와 금고가 같은 마스터 키로 `SHA256(HMAC_MASTER_KEY + DEVICE_MAC)` 을 계산해 기기별 서명 키를 만들기 때문에, 세 곳의 마스터 키가 같아야 서명 검사를 통과합니다. 금고 쪽 값은 `src/.env` 에 두면 빌드할 때 펌웨어에 들어갑니다.
3. **`MQTT_PASS` (금고의 브로커 비밀번호, `src/.env`)**
   - 두 브로커의 `passwd` 파일에 있는 `SSPI-SAFE-XXXXXX` 계정 비밀번호와 같아야 금고가 브로커에 로그인할 수 있습니다.
4. **`OTA_PASSWORD` (무선 업로드 비밀번호, `src/.env`)**
   - 펌웨어의 ArduinoOTA 와 `pio run -e esp32_ota -t upload` 명령이 같은 값을 씁니다. 값이 없으면 펌웨어가 무선 업로드(OTA)를 켜지 않습니다.

---

## 4. 게이트웨이 비밀값을 대시보드에 넣는 법

게이트웨이(Cloudflare Worker `ss-gateway`)의 비밀값 `CMD_AUTH_TOKEN` 과 `GATEWAY_SECRET` 은 파일로 올리지 않고 **Cloudflare 대시보드에 넣습니다**(위 «서비스별 환경변수 파일» 표의 첫 줄). 값은 관리자에게 따로 받습니다.

![① 프로덕션 체크 ② 키 이름 ③ 값 ④ 비밀 체크 ⑤ 변수 추가 및 배포](images/env-add-variable.png)

1. Cloudflare 대시보드에서 **Workers & Pages → `ss-gateway` → Settings → Variables and Secrets** 로 가서 추가를 누르면 위 창이 뜹니다. 경로는 공식 문서의 영어 메뉴 이름입니다. 한국어 화면에서 메뉴 이름이 어떻게 나오는지는 확인하지 않았습니다. (미검증)
2. **① 환경** — **프로덕션**만 체크합니다. 게이트웨이는 `wrangler.toml` 에서 환경을 따로 나누지 않아 프로덕션 하나뿐입니다.
3. **② 키** — 변수 이름을 적습니다. 예: `GATEWAY_SECRET`
4. **③ 값** — 그 변수의 값을 붙여 넣습니다. 키와 값은 둘 다 넣어야 합니다.
5. **④ 비밀** — 오른쪽 **비밀**을 꼭 체크합니다. 체크하지 않으면 비밀값이 일반 변수로 저장됩니다.
6. 둘 이상 넣을 때는 **+ 추가** 로 줄을 늘립니다. 창의 안내대로 `.env` 내용을 키 칸에 통째로 붙여 넣어도 됩니다.
7. **⑤ 변수 추가 및 배포** 를 누릅니다. 버튼 이름대로 저장과 함께 배포됩니다.

> `GATEWAY_SECRET` 은 `rpi/.env`, `cloud/.env` 의 값과 같아야 합니다(위 «여러 곳에 같은 값을 넣어야 하는 키» 절).
