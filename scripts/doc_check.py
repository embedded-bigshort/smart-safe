#!/usr/bin/env python3
"""문서·코드 일치 검사 — 결과가 갈리지 않는 것만 본다.

쓰는 법
    python3 scripts/doc_check.py           # 검사만 (어긋나면 종료코드 1)
    python3 scripts/doc_check.py --write   # 자동 생성 구간(환경변수 키 표)을 다시 그린 뒤 검사

깃허브 액션 .github/workflows/doc-check.yml 이 푸시·PR 마다 같은 명령을 돌린다. 외부 패키지 없음.

무엇을 보나 (전부 «같다/다르다» 로만 판정 — 문장이 낡았는지 같은 애매한 판단은 일부러 뺐다)
    1. 환경변수 키 표   docs/environment-setup-guide.md 의 자동 생성 구간 = 네 .env.example 의 키·주석
    2. 예시 키 쓰임     .env.example 의 키를 그 서비스 코드가 실제로 읽는다 (안 읽는 키는 사유를 적어 면제)
    3. 필수 키 있음     코드가 기본값 없이 요구하는 키가 .env.example 에 있다
    4. 엔드포인트       문서에 적힌 «GET/POST /경로» 가 코드에 있다
    5. 시리얼 명령      README·esp32 문서의 시리얼 명령 표 = 펌웨어 case 문자
    6. 숫자             README·esp32 문서의 시간 값(1.2초·15초 등) = 코드 상수
                        (펌웨어 상수는 src/·include/ 어느 파일로 옮겨도 따라 찾는다 — 같은 이름이 다른 값이면 실패)
    7. 두 서버          rpi/sspi_server.py 와 cloud/server/server.py 의 같은 이름 정의가 같다 (노드별 값은 사유를 적어 면제)
    8. 두 브로커 ACL    rpi/mosquitto/acl = cloud/mosquitto/acl
    9. 디스코드         등록한 슬래시 명령·카드 버튼을 두 서버가 다 처리한다
   10. 도커 이미지      Dockerfile 이 진입 파일이 불러오는 같은 폴더 모듈을 다 복사한다
"""
import argparse
import ast
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ---------------------------------------------------------------------------
# 면제 — 사유는 «대상이 그 일을 하지 않는다» 여야 한다
# ---------------------------------------------------------------------------
UNUSED_KEY_OK = {
    ("src/.env.example", "DEVICE_MAC"): "참고용 — 펌웨어는 eFuse MAC 을 실행 중에 읽고, 빌드 스크립트는 이 키를 읽지 않는다",
    ("src/.env.example", "DEVICE_DSN"): "참고용 — 펌웨어가 MAC 뒤 3바이트로 실행 중에 만든다",
    ("src/.env.example", "DERIVED_HMAC_KEY"): "참고용 — 펌웨어가 HMAC_MASTER_KEY 와 MAC 으로 실행 중에 계산한다",
}
SERVER_DIFF_OK = {
    "MQTT_HOST": "노드마다 자기 브로커 주소가 다르다",
    "MQTT_PORT": "노드마다 자기 브로커 포트 읽는 법이 다르다",
    "MQTT_USER": "노드마다 백엔드 브로커 계정이 다르다",
    "NODE_LABEL": "노드 이름표",
    "PAYLOAD_EXTRA_BASE": "2순위는 명령에 failover 표시를 붙인다",
    "PORT": "라즈베리파이는 127.0.0.1:8000 고정, 클라우드는 컨테이너 PORT",
    "REMOTE_WSS_HOST": "이중 발행 상대 브로커가 서로 반대다",
    "SafeRequestHandler": "/health 의 role·node 와 /cmd 응답 문구가 노드별",
    "log": "기록 머리표가 노드별",
    "publish_mqtt": "라즈베리파이는 mosquitto_pub, 클라우드는 paho — 발행 수단이 다르다",
    "BIND_HOST": "라즈베리파이만 — 터널로만 들어오게 127.0.0.1 에 묶는다",
    "NODE_NAME": "클라우드만 — 컨테이너 환경변수로 노드 이름을 받는다",
    "ROLE": "클라우드만 — /health 의 role 을 환경변수로 받는다",
}

# 코드 자리에 FIRMWARE 를 쓰면 한 파일이 아니라 펌웨어 전체(src/·include/ 의 .cpp·.h)에서 찾는다.
# main.cpp 에 있던 상수를 모듈로 옮겨도(이슈 #2~#4) 검사기 경로를 안 고쳐도 되게 하려는 것이다.
# 기반 헤더(include/config.h·pins.h)에 둔 값은 자리가 고정이라 파일 이름을 그대로 쓴다.
FIRMWARE = "펌웨어(src·include)"
FIRMWARE_FILES = ["src/**/*.cpp", "src/**/*.h", "include/**/*.h"]

# 문서 숫자 ↔ 코드 상수 (문서 정규식의 숫자 × 배수 = 코드 숫자)
CONSTANTS = [
    ("README.md", r"1순위가 ([\d.]+)초 안에", "worker/src/index.js", r"PRIMARY_TIMEOUT_MS = (\d+)", 1000),
    ("README.md", r"열림 유예 ([\d.]+)초", "include/config.h", r"WINDOW_TIMEOUT_MS = (\d+)", 1000),
    ("README.md", r"\(([\d.]+)초 열림 유예\)", "include/config.h", r"WINDOW_TIMEOUT_MS = (\d+)", 1000),
    ("README.md", r"솔레노이드 ([\d.]+)초", "include/config.h", r"SOLENOID_PULSE_MS = (\d+)", 1000),
    ("README.md", r"닫힘 확인 ([\d.]+)초", "include/config.h", r"CLOSE_HOLD_MS = (\d+)", 1000),
    ("README.md", r"([\d.]+)초 뒤 잠김", "include/config.h", r"CLOSE_HOLD_MS = (\d+)", 1000),
    # 덜 닫힘 판정 (2026-11-30 — 덜 닫힘 15초 → 5초를 바꿀 때 이 값을 보는 줄이 없어 문서 세 곳이 따로 남을 뻔했다)
    ("README.md", r"\(([\d.]+)초 안에 안 되면\)", FIRMWARE, r"AJAR_AFTER_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"걸쇠가 체결된 뒤 ([\d.]+)초 안에", FIRMWARE, r"AJAR_AFTER_MS\s*=\s*(\d+)", 1000),
    ("docs/user-guide.md", r"닫은 뒤 ([\d.]+)초 안에", FIRMWARE, r"AJAR_AFTER_MS\s*=\s*(\d+)", 1000),
    ("docs/esp32-development.md", r"([\d.]+)초 안에 안 되면 `STATE_AJAR_WARNING`", FIRMWARE, r"AJAR_AFTER_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"시각\(([\d.]+)초\)", FIRMWARE, r"if \(diff > (\d+)\)", 1),
    ("README.md", r"OFFLINE\(LWT\)을 받으면 ([\d.]+)초", "listener/uplink_listener.py", r'"OFFLINE_GRACE_SEC", "(\d+)"', 1),
    ("README.md", r"([\d.]+)초 넘은 끊김", "listener/uplink_listener.py", r'"OFFLINE_GRACE_SEC", "(\d+)"', 1),
    ("docs/esp32-development.md", r"\(([\d.]+)초 카운트다운", "include/config.h", r"WINDOW_TIMEOUT_MS = (\d+)", 1000),
    ("docs/esp32-development.md", r"솔레노이드 ([\d.]+)초 통전", "include/config.h", r"SOLENOID_PULSE_MS = (\d+)", 1000),
    ("docs/esp32-development.md", r"\(([\d.]+)초간 유지", "include/config.h", r"CLOSE_HOLD_MS = (\d+)", 1000),
    # 2026-11-29 추가 — 비상 전원·네트워크 끊김·안전 상한·Wi-Fi 재시도 시간, 핀 번호(문서 ↔ include/pins.h)
    ("README.md", r"([\d.]+)초마다 깨어 12V", FIRMWARE, r"EMERGENCY_CHECK_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"([\d.]+)초마다 RGB 빨강", FIRMWARE, r"EMERGENCY_INDICATE_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"RGB 빨강\(([\d.]+)초\)", FIRMWARE, r"EMERGENCY_RED_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"짧은 소리\(([\d.]+)초\)", FIRMWARE, r"EMERGENCY_BEEP_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"([\d.]+)초 넘게 끊기면", FIRMWARE, r"NET_LOSS_GRACE_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"끊기면 ([\d.]+)초마다", FIRMWARE, r"NET_LOSS_EVERY_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"켜졌든 ([\d.]+)초를 넘기면", FIRMWARE, r"SOLENOID_MAX_ON_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"닫힌 뒤에는 ([\d.]+)초마다 다시 연결", FIRMWARE, r"WIFI_RETRY_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"열려 있는 동안에도 ([\d.]+)초마다 저장된 Wi-Fi 에 직접 붙어", FIRMWARE, r"WIFI_PORTAL_TRY_MS\s*=\s*(\d+)", 1000),
    ("docs/user-guide.md", r"금고는 ([\d.]+)초마다 저장된 Wi-Fi 에 붙어 보고", FIRMWARE, r"WIFI_PORTAL_TRY_MS\s*=\s*(\d+)", 1000),
    ("docs/user-guide.md", r"떨어진 뒤 ([\d.]+)초가 지나면 저절로 닫힙니다", FIRMWARE, r"WIFI_PORTAL_SEC\s*=\s*(\d+)", 1),
    ("docs/user-guide.md", r"다시 붙어 보는 것은 ([\d.]+)초 뒤부터", FIRMWARE, r"WIFI_PORTAL_KEYPAD_HOLD_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"다시 붙어 보는 것은 ([\d.]+)초 뒤부터", FIRMWARE, r"WIFI_PORTAL_KEYPAD_HOLD_MS\s*=\s*(\d+)", 1000),
    ("README.md", r"솔레노이드\(IO(\d+)\)", "include/pins.h", r"PIN_SOLENOID\s*=\s*(\d+)", 1),
    ("README.md", r"걸쇠 신호\(OT, IO(\d+)\)", "include/pins.h", r"PIN_OT\s*=\s*(\d+)", 1),
    ("README.md", r"12V 감지\(IO(\d+)\)", "include/pins.h", r"PIN_12V_SENSE\s*=\s*(\d+)", 1),
    ("README.md", r"뚜껑 스위치\(IO(\d+)", "include/pins.h", r"PIN_LID\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"솔레노이드 제어[^`\n]*`GPIO (\d+)`", "include/pins.h", r"PIN_SOLENOID\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"뚜껑 힌지[^`\n]*`GPIO (\d+)`", "include/pins.h", r"PIN_LID\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"걸쇠 체결 신호[^`\n]*`GPIO (\d+)`", "include/pins.h", r"PIN_OT\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"부저 \(IRLZ44N 경유\)\*\*: `GPIO (\d+)`", "include/pins.h", r"PIN_BUZZER\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"`SDA (\d+)`", "include/pins.h", r"PIN_LCD_SDA\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"`SCL (\d+)`", "include/pins.h", r"PIN_LCD_SCL\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"`R (\d+)`", "include/pins.h", r"PIN_RGB_R\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"`G (\d+)`", "include/pins.h", r"PIN_RGB_G\s*=\s*(\d+)", 1),
    ("docs/esp32-development.md", r"`B (\d+)`", "include/pins.h", r"PIN_RGB_B\s*=\s*(\d+)", 1),
]

# 목록 값 (문서 정규식 목록 = 코드 정규식 목록, 쉼표로 나눈 숫자)
LISTS = [
    ("docs/esp32-development.md", r"행 `([\d, ]+)`", "include/pins.h", r"KEYPAD_ROW_PINS\[4\]\s*=\s*\{([\d, ]+)\}"),
    ("docs/esp32-development.md", r"열 `([\d, ]+)`", "include/pins.h", r"KEYPAD_COL_PINS\[4\]\s*=\s*\{([\d, ]+)\}"),
]

# 은퇴한 값 — 바꾼 값이 문구만 달리해 남는 것을 잡는다 (2026-11-29: «솔레노이드 2.5초» 를 정해 둔 문구로만 잡아 세 번 고쳤다)
# (맥락 정규식, 옛 값 정규식, 무엇으로 바뀌었나). 한 줄에 둘 다 있으면 걸린다. «→»·«옛 값»·«때는 <옛 값>» 이 있는 줄은 이력이라 뺀다.
# 점검 보고서(docs/audit-*.md)의 코드 상자는 그 시점 실측 출력이라 뺀다.
RETIRED = [
    (r"솔레노이드|통전|SOLENOID", r"2\.5 ?(?:초|s\b)", "include/config.h 의 SOLENOID_PULSE_MS(4초) — 2026-11-28 에 2.5초에서 바뀜"),
    (r"뚜껑|IO34|lid|스위치|AJAR|덜 닫힘", r"실측 전", "뚜껑 스위치는 2026-11-28 조립 뒤 실물로 확인함"),
    (r"덜 ?닫힘|AJAR", r"15 ?초 안에 (?:안 되면|잠기지|그렇게 되지)|15 ?초를 넘겨|15 ?초\(AJAR", "덜 닫힘 판정 5초 — src/main.cpp AJAR_AFTER_MS (2026-11-30 에 15초에서 바뀜)"),
    (r"덜 ?닫힘|AJAR|HOOK", r"LID NOT CLOSED", "덜 닫힘 LCD 문구 HOOK THE CLASP — src/lcd.cpp (2026-11-30)"),
    (r"깨어|깨는|비상|딥슬립|잠자기|빨강·소리", r"30 ?초마다|간격 30 ?초", "비상 표시 5초·확인 2초 — src/main.cpp EMERGENCY_INDICATE_MS·EMERGENCY_CHECK_MS (2026-11-28)"),
    (r"다시 (?:붙|연결)|재시도|재접속", r"30 ?초마다", "Wi-Fi 재시도 15초 — src/main.cpp WIFI_RETRY_MS (2026-11-28)"),
    (r"", r"SSPI-SAFE-2026-01", "옛 고정 DSN — 지금 SSPI-SAFE-E2DC70 (2026-11-15)"),
    (r"", r"PubSubClient|WebSocketsClient", "옛 MQTT 구현 — 지금 esp-mqtt (2026-11-13)"),
    (r"", r"컨테이너 ?3 ?개", "2순위 스택 컨테이너는 4개 (리스너 추가 2026-11-28)"),
]
RETIRED_FILES = ["README.md", "docs/*.md", ".github/**/*.md", ".github/**/*.yml", "src/*.cpp", "include/*.h",
                 "listener/*.py", "rpi/*.py", "cloud/**/*.py", "worker/src/*.js"]
RETIRED_HISTORY = r"→|옛 |예전|때는 |그때|\(지금 |처음 계획|대신|로 바꾸|로 바꿨|걷어냈"

ENV_EXAMPLES = ["worker/.env.example", "rpi/.env.example", "cloud/.env.example", "src/.env.example"]
ENV_DOC = "docs/environment-setup-guide.md"
BLOCK_START = "<!-- doc-check:env-keys 시작 — scripts/doc_check.py --write 가 각 .env.example 에서 다시 그린다. 손으로 고치지 말 것 -->"
BLOCK_END = "<!-- doc-check:env-keys 끝 -->"


def path(rel):
    return os.path.join(ROOT, rel)


def read(rel):
    with open(path(rel), encoding="utf-8") as f:
        return f.read()


def line_no(text, idx):
    return text.count("\n", 0, idx) + 1


# ---------------------------------------------------------------------------
# 환경변수 읽기
# ---------------------------------------------------------------------------
def example_keys(rel):
    """[(키, 설명)] — 설명 = 키 바로 위에 붙은 주석 줄. 바로 위가 다른 키면 그 키의 설명을 같이 쓴다."""
    out, comment, prev_desc = [], [], ""
    for raw in read(rel).splitlines():
        s = raw.strip()
        if not s:
            comment, prev_desc = [], ""
        elif s.startswith("#"):
            comment.append(s.lstrip("#").strip())
        elif re.match(r"^[A-Z_][A-Z0-9_]*=", s):
            key = s.split("=", 1)[0]
            desc = " ".join(comment) if comment else prev_desc
            out.append((key, desc))
            comment, prev_desc = [], desc
    return out


def py_env_reads(rel):
    """파이썬 파일이 읽는 환경변수: (전부, 기본값 없이 요구하는 묶음 목록)."""
    s = read(rel)
    every = set(re.findall(r'os\.environ(?:\.get)?\(\s*["\']([A-Z_][A-Z0-9_]*)', s))
    every |= set(re.findall(r'os\.environ\[\s*["\']([A-Z_][A-Z0-9_]*)', s))
    required = [[x] for x in re.findall(r'os\.environ\[\s*["\']([A-Z_][A-Z0-9_]*)', s)]
    for args in re.findall(r"require_env\(([^)]*)\)", s):
        names = re.findall(r'["\']([A-Z_][A-Z0-9_]*)["\']', args)
        if names:
            every |= set(names)
            required.append(names)
    return every, required


def env_readers():
    """예시 파일 → (그 서비스가 읽는 키 전부, 기본값 없이 요구하는 묶음 목록, 읽는 쪽 설명)."""
    readers = {}
    a, ra = py_env_reads("rpi/sspi_server.py")
    b, rb = py_env_reads("listener/uplink_listener.py")
    readers["rpi/.env.example"] = (a | b, ra, "rpi/sspi_server.py·listener/uplink_listener.py (라즈베리파이는 둘이 같은 .env)")

    compose = read("cloud/docker-compose.yml")
    every = set(re.findall(r"\$\{([A-Z_][A-Z0-9_]*)", compose))
    required = [[x] for x in sorted(set(re.findall(r"\$\{([A-Z_][A-Z0-9_]*)\}", compose)))]  # :- 기본값 없는 것만
    readers["cloud/.env.example"] = (every, required, "cloud/docker-compose.yml 의 ${…}")

    js = read("worker/src/index.js")
    js_keys = set(re.findall(r"\benv\.([A-Z_][A-Z0-9_]*)", js))
    reg = read("scripts/register_discord_commands.py")
    reg_keys = set(re.findall(r'env\.get\(\s*["\']([A-Z_][A-Z0-9_]*)', reg))
    readers["worker/.env.example"] = (js_keys | reg_keys, [[k] for k in sorted(js_keys | reg_keys)],
                                      "worker/src/index.js 의 env.… · scripts/register_discord_commands.py")

    fw = read("scripts/load_firmware_secrets.py")
    fw_keys = set(re.findall(r'"([A-Z_][A-Z0-9_]*)":\s*"SECRET_', fw))
    readers["src/.env.example"] = (fw_keys, [[k] for k in sorted(fw_keys)], "scripts/load_firmware_secrets.py 의 KEYS")
    return readers


def render_env_table():
    rows = ["| 템플릿 | 키 | 설명 (템플릿 주석) |", "|---|---|---|"]
    for rel in ENV_EXAMPLES:
        for key, desc in example_keys(rel):
            rows.append(f"| `{rel}` | `{key}` | {desc.replace('|', '¦')} |")
    return "\n".join(rows)


# ---------------------------------------------------------------------------
# 검사들 — 각자 실패 문장 목록을 돌려준다 (빈 목록 = 통과)
# ---------------------------------------------------------------------------
def check_env_table(write):
    doc = read(ENV_DOC)
    if BLOCK_START not in doc or BLOCK_END not in doc:
        return [f"{ENV_DOC}: 자동 생성 구간 표시가 없다 — «{BLOCK_START[:30]}…» 와 «{BLOCK_END}» 두 줄을 넣는다"]
    head, rest = doc.split(BLOCK_START, 1)
    _, tail = rest.split(BLOCK_END, 1)
    want = f"{head}{BLOCK_START}\n{render_env_table()}\n{BLOCK_END}{tail}"
    if want == doc:
        return []
    if write:
        with open(path(ENV_DOC), "w", encoding="utf-8") as f:
            f.write(want)
        print(f"  ↻ {ENV_DOC} 의 환경변수 키 표를 다시 그렸다")
        return []
    return [f"{ENV_DOC}:{line_no(doc, doc.index(BLOCK_START))}: 환경변수 키 표가 .env.example 과 다르다 → python3 scripts/doc_check.py --write"]


def check_env_used():
    bad = []
    for rel, (every, _, who) in env_readers().items():
        for key, _ in example_keys(rel):
            if key not in every and (rel, key) not in UNUSED_KEY_OK:
                bad.append(f"{rel}: `{key}` 를 읽는 코드가 없다 ({who}) → 키를 지우거나, 참고용이면 doc_check.py UNUSED_KEY_OK 에 사유와 함께 넣는다")
    return bad


def check_env_required():
    bad = []
    for rel, (_, required, who) in env_readers().items():
        have = {k for k, _ in example_keys(rel)}
        for names in required:
            if not have & set(names):
                bad.append(f"{rel}: {who} 가 기본값 없이 요구하는 `{' 또는 '.join(names)}` 가 예시에 없다 → 설명 문구로 키를 추가한다")
    return bad


def check_endpoints():
    code = "".join(read(f) for f in ("worker/src/index.js", "rpi/sspi_server.py", "cloud/server/server.py"))
    routes = set(re.findall(r"[\"'](/[a-z][a-z0-9_/-]*)[\"']", code))
    bad = []
    for rel in ["README.md"] + sorted(os.path.relpath(p, ROOT) for p in glob.glob(path("docs/*.md"))):
        text = read(rel)
        for m in re.finditer(r"(?<![A-Za-z])(GET|POST|PUT|DELETE|PATCH)\s+(/[A-Za-z0-9_./-]*)", text):
            if m.group(2).rstrip(".") not in routes:
                bad.append(f"{rel}:{line_no(text, m.start())}: `{m.group(1)} {m.group(2)}` 가 코드에 없다 (코드 경로 {sorted(routes)})")
    return bad


def serial_table(rel, heading_word, row_re):
    text = read(rel)
    m = re.search(rf"^#+ .*{heading_word}.*$", text, re.M)
    if not m:
        return None, text
    body = text[m.end():]
    nxt = re.search(r"^#+ ", body, re.M)
    body = body[: nxt.start()] if nxt else body
    return set(re.findall(row_re, body, re.M)), text


def check_serial():
    fw = set(re.findall(r"case '(.)':", read("src/main.cpp")))
    bad = []
    for rel, word, row in (("README.md", r"5\.10 시리얼 명령", r"^\| `(.)` \|"),
                           ("docs/esp32-development.md", "시리얼 목업 명령어", r"^\| `'(.)'` \|")):
        keys, _ = serial_table(rel, word, row)
        if keys is None:
            bad.append(f"{rel}: «{word}» 절을 못 찾았다 — 제목을 바꿨으면 doc_check.py check_serial 도 같이 고친다")
        elif keys != fw:
            bad.append(f"{rel}: 시리얼 명령 표 {sorted(keys)} ≠ 펌웨어 case {sorted(fw)} (문서에만 {sorted(keys - fw)}, 펌웨어에만 {sorted(fw - keys)})")
    return bad


def code_matches(code_rel, code_re):
    """[(찾은 파일, 맞은 것)] — FIRMWARE 면 펌웨어 파일 전체에서, 아니면 그 파일에서 첫 번째 것만."""
    if code_rel != FIRMWARE:
        m = re.search(code_re, read(code_rel))
        return [(code_rel, m)] if m else []
    files = sorted({p for g in FIRMWARE_FILES for p in glob.glob(path(g), recursive=True)})
    return [(os.path.relpath(f, ROOT), m) for f in files for m in re.finditer(code_re, read(os.path.relpath(f, ROOT)))]


def check_constants():
    bad = []
    for doc_rel, doc_re, code_rel, code_re, scale in CONSTANTS:
        text = read(doc_rel)
        found = code_matches(code_rel, code_re)
        hits = list(re.finditer(doc_re, text))
        if not found:
            bad.append(f"{code_rel}: 상수 «{code_re}» 를 못 찾았다 — 이름을 바꿨으면 doc_check.py CONSTANTS 도 같이 고친다")
            continue
        if len({int(m.group(1)) for _, m in found}) > 1:
            where = ", ".join(f"{r}:{line_no(read(r), m.start())} {m.group(0)}" for r, m in found)
            bad.append(f"{code_rel}: 상수 «{code_re}» 가 여러 곳에 다른 값으로 있다 — {where} (한 곳에만 두거나 값을 맞춘다)")
            continue
        if not hits:
            bad.append(f"{doc_rel}: 문장 «{doc_re}» 를 못 찾았다 — 문장을 바꿨으면 doc_check.py CONSTANTS 도 같이 고친다")
            continue
        cm_rel, cm = found[0]
        want = int(cm.group(1))
        for h in hits:
            if round(float(h.group(1)) * scale) != want:
                bad.append(f"{doc_rel}:{line_no(text, h.start())}: «{h.group(0)}» ≠ {cm_rel} 의 {cm.group(0)}")
    for doc_rel, doc_re, code_rel, code_re in LISTS:
        text, code = read(doc_rel), read(code_rel)
        dm, cm = re.search(doc_re, text), re.search(code_re, code)
        if not dm or not cm:
            bad.append(f"{doc_rel if not dm else code_rel}: 목록 «{doc_re if not dm else code_re}» 를 못 찾았다 — 문장·이름을 바꿨으면 doc_check.py LISTS 도 같이 고친다")
            continue
        norm = lambda s: [x.strip() for x in s.split(",") if x.strip()]
        if norm(dm.group(1)) != norm(cm.group(1)):
            bad.append(f"{doc_rel}:{line_no(text, dm.start())}: «{dm.group(0)}» ≠ {code_rel} 의 {cm.group(0)}")
    bad += check_retired()
    return bad


def check_retired():
    import glob
    bad, root = [], path("")
    files = sorted({p for g in RETIRED_FILES for p in glob.glob(os.path.join(root, g), recursive=True)})
    for f in files:
        rel = os.path.relpath(f, root)
        fence = False
        for i, line in enumerate(open(f, encoding="utf-8"), 1):
            if line.lstrip().startswith(("```", "~~~")):
                fence = not fence
            if fence and os.path.basename(rel).startswith("audit-"):
                continue
            if re.search(RETIRED_HISTORY, line):
                continue
            for ctx, old, why in RETIRED:
                m = re.search(old, line)
                if m and re.search(ctx, line):
                    bad.append(f"{rel}:{i}: 옛 값 «{m.group(0)}» — {why}")
    return bad


def top_defs(rel):
    out = {}
    for n in ast.parse(read(rel)).body:
        if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            out[n.name] = ast.dump(n)
        elif isinstance(n, ast.Assign):
            for t in n.targets:
                if isinstance(t, ast.Name):
                    out[t.id] = ast.dump(n)
    return out


def check_servers():
    a, b = top_defs("rpi/sspi_server.py"), top_defs("cloud/server/server.py")
    bad = []
    if read("rpi/safe_link.py") != read("cloud/server/safe_link.py"):
        bad.append("rpi/safe_link.py 와 cloud/server/safe_link.py 가 다르다 → 두 서버의 연결 규칙은 같은 파일이어야 한다")
    for name in sorted(set(a) | set(b)):
        if name in SERVER_DIFF_OK:
            continue
        if name not in a or name not in b:
            side = "rpi/sspi_server.py" if name in a else "cloud/server/server.py"
            bad.append(f"`{name}` 가 {side} 에만 있다 → 다른 서버에도 넣거나, 노드별이면 doc_check.py SERVER_DIFF_OK 에 사유와 함께")
        elif a[name] != b[name]:
            bad.append(f"`{name}` 가 두 서버에서 다르다 → 한쪽만 고쳤는지 본다 (노드별이면 SERVER_DIFF_OK 에 사유와 함께)")
    return bad


def check_acl():
    if read("rpi/mosquitto/acl") != read("cloud/mosquitto/acl"):
        return ["rpi/mosquitto/acl 과 cloud/mosquitto/acl 이 다르다 → 두 브로커 권한은 같아야 한다"]
    return []


def dict_literal(rel, name):
    for n in ast.parse(read(rel)).body:
        if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id == name for t in n.targets):
            return ast.literal_eval(n.value)
    return None


def check_discord():
    registered = set(re.findall(r'name="([^"]+)"', read("scripts/register_discord_commands.py")))
    buttons = set(re.findall(r'"(safe:[a-z:_]+)"', read("listener/discord_panel.py")))
    bad = []
    for rel in ("rpi/sspi_server.py", "cloud/server/server.py"):
        slash, btn = dict_literal(rel, "DISCORD_SLASH") or {}, dict_literal(rel, "DISCORD_BUTTONS") or {}
        if registered - set(slash):
            bad.append(f"{rel}: 등록한 슬래시 명령 {sorted(registered - set(slash))} 를 처리하지 않는다 (DISCORD_SLASH)")
        if buttons - set(btn):
            bad.append(f"{rel}: 카드 버튼 {sorted(buttons - set(btn))} 를 처리하지 않는다 (DISCORD_BUTTONS) — 누르면 «상호작용 실패»")
    return bad


def check_docker():
    bad = []
    for docker in ("listener/Dockerfile", "cloud/server/Dockerfile"):
        folder = os.path.dirname(docker)
        copied = set()
        for line in read(docker).splitlines():
            if line.strip().upper().startswith("COPY "):
                copied |= set(line.split()[1:-1])
        local = {os.path.splitext(os.path.basename(p))[0] for p in glob.glob(path(f"{folder}/*.py"))}
        for entry in sorted(c for c in copied if c.endswith(".py")):
            for mod in re.findall(r"^\s*(?:import|from)\s+([A-Za-z_][A-Za-z0-9_]*)", read(f"{folder}/{entry}"), re.M):
                if mod in local and f"{mod}.py" not in copied:
                    bad.append(f"{docker}: {entry} 가 불러오는 {mod}.py 를 COPY 하지 않는다 — 이미지에서 바로 죽는다")
    return bad


CHECKS = [
    ("환경변수 키 표 (자동 생성)", None),
    ("예시 env 키를 코드가 읽는다", check_env_used),
    ("코드가 요구하는 키가 예시에 있다", check_env_required),
    ("문서 엔드포인트가 코드에 있다", check_endpoints),
    ("시리얼 명령 표 = 펌웨어", check_serial),
    ("문서 숫자 = 코드 상수", check_constants),
    ("두 서버 같은 정의", check_servers),
    ("두 브로커 ACL 같음", check_acl),
    ("디스코드 명령·버튼을 두 서버가 처리", check_discord),
    ("Dockerfile 이 불러오는 모듈을 복사", check_docker),
]


def main():
    ap = argparse.ArgumentParser(description="문서·코드 일치 검사")
    ap.add_argument("--write", action="store_true", help="자동 생성 구간을 다시 그린 뒤 검사")
    args = ap.parse_args()
    failed = 0
    for title, fn in CHECKS:
        try:
            bad = check_env_table(args.write) if fn is None else fn()
        except Exception as e:  # 검사기 자체가 깨지면 그것도 실패로 드러낸다
            bad = [f"검사 중 오류 {type(e).__name__}: {e}"]
        mark = "✔" if not bad else "✘"
        print(f"{mark} {title}" + (f" — {len(bad)}건" if bad else ""))
        for b in bad:
            print(f"    · {b}")
        failed += bool(bad)
    print(f"\n{'통과' if not failed else '실패'}: 검사 {len(CHECKS)}개 중 {len(CHECKS) - failed}개 통과")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
