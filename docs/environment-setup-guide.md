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

| 컴포넌트 | 실행 위치 | 템플릿 파일 | 실제 환경변수 파일 | 보유 시크릿 목록 |
| :--- | :--- | :--- | :--- | :--- |
| **1. 게이트웨이** | Cloudflare Worker (`ss-gateway`) | [`worker/.env.example`](../worker/.env.example) | [`worker/.env`](../worker/.env)<br>(대시보드 Secret — [4장](#4-게이트웨이-비밀값을-대시보드에-넣는-법)) | `CMD_AUTH_TOKEN`<br>`GATEWAY_SECRET` |
| **2. 온프레미스 노드** | 라즈베리파이 4 (`sspi`) | [`rpi/.env.example`](../rpi/.env.example) | `/home/bigshort/app/.env`<br>([`rpi/.env`](../rpi/.env)) | `GATEWAY_SECRET`<br>`HMAC_SECRET`<br>`MQTT_USER`, `MQTT_PASS` |
| **3. 클라우드 핫스페어** | RackNerd VPS (`sscloud`) | [`cloud/.env.example`](../cloud/.env.example) | `/mnt/work/.../.env`<br>([`cloud/.env`](../cloud/.env)) | `TUNNEL_TOKEN`<br>`GATEWAY_SECRET`<br>`HMAC_SECRET`<br>`MQTT_USER`, `MQTT_PASS` |
| **4. 금고 단말** | ESP32 Board | [`src/.env.example`](../src/.env.example) | [`src/.env`](../src/.env) | `MQTT_PASS`·`HMAC_MASTER_KEY`·`OTA_PASSWORD` (빌드 때 펌웨어에 들어감 — `scripts/load_firmware_secrets.py`)<br>`DEVICE_MAC`·`DEVICE_DSN`·`DERIVED_HMAC_KEY` (참고용) |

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
