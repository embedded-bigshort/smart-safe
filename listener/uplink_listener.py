#!/usr/bin/env python3
"""
SSPI 스마트 금고 이벤트 수신 리스너 (Uplink Listener)

금고(ESP32)가 올려 보내는 이벤트(safe/01/event)와 연결 상태(safe/01/status)를 받아 기록하고,
강제 개방·연결 끊김을 경보 등급으로 올린다. 라즈베리파이(1순위)와 sscloud(2순위) 두 노드에
같은 파일을 띄우고, 각 리스너는 «자기 노드 브로커 + 상대 노드 브로커» 두 곳을 함께 구독한다.

왜 두 브로커를 다 듣나 (2026-11-15 실측):
- 워커는 금고가 접속할 때 한 번만 1·2순위를 고르고 되돌리지 않는다. 그래서 금고는 어느 브로커에든
  오래 붙어 있을 수 있고, 한 브로커만 보면 «꺼짐» 으로 잘못 본다.
- 금고가 브로커를 옮기면 옛 브로커는 40초쯤 뒤에야 OFFLINE(LWT)을 낸다. 시간순으로만 합치면
  새 브로커의 ONLINE 뒤에 옛 OFFLINE 이 와서 꺼진 것으로 오판한다.

판정 규칙:
- 금고 상태는 «가장 최근에 실시간 ONLINE(또는 이벤트)을 보낸 브로커» 의 것을 따른다.
  retained 메시지는 시작 값으로만 쓰고 경보 판정에 쓰지 않는다.
- 그 브로커에서 OFFLINE 이 오면 OFFLINE_GRACE_SEC(기본 60초) 동안 어느 브로커에서도 ONLINE 이
  안 올 때만 WARN 으로 올린다 (같은 브로커 재접속은 1~20초 안에 다시 ONLINE 이 온다).
- 등급: FORCED_ENTRY_ALARM = ALERT · AJAR_WARNING·POWER_LOST·60초 넘은 끊김 = WARN · 나머지(POWER_RESTORED 포함) = INFO.
- 9V 비상 배터리: 펌웨어가 «batt_s=<새 배터리 뒤 비상 모드 누적 초>» 를 붙여 보내면 알카라인 9V 기준으로 쓴 양·남은 양·버틸 시간을
  추정해 전원 카드에 싣는다(BATT_* 상수). 남은 양으로 BATT_RESERVE_H 를 못 버티면 «돌아옴» 대신 «바꿔 주세요» 카드를 띄운다.
  새 배터리로 바꾸면 금고 안 관리자 메뉴 5 → BATT_REPLACED.
- 지문 틀린 횟수: FP_LOCKOUT(5·10회째)·FP_SEALED(15회째)는 경고 카드, FP_UNSEALED(키패드·디스코드로 열어 풀림)는 기록 카드.
  FP_NOMATCH 는 매번 오지만 기록만 한다 (지문은 보조 인증이라 5회마다 알린다).
- 키패드 틀린 횟수(2026-12-13 — 같은 꼴): PIN_LOCKOUT(5·10·20·25회째 5분 · 15회째 30분 «300s fails=5»)·PIN_SEALED(30회째)는
  경고 카드, PIN_UNSEALED(디스코드 원격 열기로 풀림)는 기록 카드. 틀릴 때마다는 안 온다(금고 부저·RGB 만).
- POWER_LOST(12V 끊김)·POWER_RESTORED(12V 돌아옴)는 금고 상태가 아니라 «일어난 일» 이다 — 금고 상태를 덮어쓰지 않는다.
- LOG(2026-11-28): 금고 시리얼 출력 한 줄. 금고 상태로 읽지 않고, 카드도 없이 DEVICE_LOG(EVENT_LOG 옆 safe-serial.jsonl, 2MB × 5 회전)에만
  적는다 — USB 없이 펌웨어 기록을 보려는 것(사용자 «usb 없이 가능하게 서버로 전체 보내게 펌웨어로그 부분수정해봐»). 표준 출력에도 안 찍는다.
- 경보(강제 개방·덜 닫힘·60초 넘은 끊김)와 끊김 해소는 디스코드로 보낸다.
  두 노드의 리스너가 둘 다 같은 사건을 받으므로, «금고가 붙어 있는 브로커가 자기 노드 브로커일 때만» 보낸다
  — 금고는 한 번에 한 브로커에만 붙으니 경보는 한 건만 간다. 같은 금고·같은 종류(덜 닫힘·강제 개방·연결 끊김) 경보는 ALERT_COOLDOWN_SEC 안에 한 번
  — 종류마다 따로 센다. 덜 닫힘 ↔ 닫는 중이 오가도 덜 닫힘 카드는 한 장이고, 그 직후의 강제 개방은 묻히지 않는다(2026-11-30).
- 전원 끊김·돌아옴도 같은 규칙(이벤트가 온 브로커의 노드 하나)으로 카드를 낸다. 경보 쿨다운과는 따로 센다 — 강제 개방 직후의
  단전을 묻지 않고, 전원 카드 때문에 뒤이은 경보(재부팅 뒤 경보 유지 등)가 묻히지도 않게.
- 끊김 묶기: POWER_LOST 를 받은 뒤 이어지는 OFFLINE 은 «전원 끊김으로 잠듦(예상된 끊김)» 이라 60초 끊김 경고를 울리지 않는다
  (전원 끊김 카드가 그 사건의 한 장이다). POWER_RESTORED 가 오면 풀린다. 금고가 다시 붙었는데 POWER_BACK_WAIT_SEC 안에
  POWER_RESTORED 가 안 오면(옛 펌웨어·배터리가 다 닳아 처음부터 부팅 등) 풀고 «다시 연결됨» 카드를 낸다.

디스코드 금고 채널 (DISCORD_BOT_TOKEN·DISCORD_PANEL_CHANNEL_ID 가 있을 때 — discord_panel.py):
- 금고 사건마다 채널 카드를 고친다 — 맨 아래 조작 카드 하나, 누른 카드는 기록으로 굳고, 열려 있는 동안은
  진행 중 카드, 잠기면 다시 조작 카드. 경보·경고·끊김도 이 채널 카드로 낸다(웹훅은 쓰지 않는다).
- 쓰는 쪽은 위 경보와 같은 규칙으로 한 노드뿐이다.
- 다시 붙을 때 밀려 온 사건(queued)은 카드를 따로 내지 않고 RECONNECT_SYNC 때 기록 카드 한 장으로 묶는다(2026-12-06 —
  «📡 다시 연결됨»·«🔌 전원 돌아옴» 머리 + 열림·잠김·경보·덜 닫힘·전원 끊김만 일어난 시각 순 · _bundle_flush).
- 누가 눌렀는지·사람별 알림 설정은 서버가 백엔드 전용 토픽(safe/01/panel/…)으로 두 브로커에 같이 싣는다.
- 채널 설정이 없으면 예전처럼 웹훅(DISCORD_WEBHOOK_URL)으로 경보만 보낸다.

기록:
- 사람용 한 줄은 표준 출력(라즈베리파이 = journald, sscloud = docker logs).
- 기계용 한 줄 JSON 은 EVENT_LOG(기본 ./logs/sspi-events.jsonl, 2MB × 5개 회전).
- 아무 일도 없는 폴링·하트비트는 적지 않는다.
"""
import json
import logging
import os
import re
import signal
import sys
import threading
import time
import urllib.error
import urllib.request
from collections import deque
from datetime import datetime, timedelta, timezone
from logging.handlers import RotatingFileHandler

import paho.mqtt.client as paho_mqtt

import discord_panel as dp

KST = timezone(timedelta(hours=9))

# .env 파일이 스크립트 옆에 있으면 환경변수로 읽는다 (라즈베리파이 = 제어 서버와 같은 .env)
_env_file = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".env")
if os.path.exists(_env_file):
    with open(_env_file, "r", encoding="utf-8") as _f:
        for _line in _f:
            _line = _line.strip()
            if _line and not _line.startswith("#") and "=" in _line:
                _k, _v = _line.split("=", 1)
                os.environ.setdefault(_k.strip(), _v.strip())


def require_env(name):
    """비밀값은 소스에 기본값을 두지 않는다. 없으면 바로 멈춘다."""
    value = os.environ.get(name, "").strip()
    if not value:
        raise SystemExit(f"[설정 오류] 환경변수 {name} 가 없습니다 (.env 를 확인하세요)")
    return value


NODE_NAME = os.environ.get("NODE_NAME", "sspi")
LOCAL_BROKER_NAME = os.environ.get("LOCAL_BROKER_NAME", "sspi")
LOCAL_MQTT_HOST = os.environ.get("LOCAL_MQTT_HOST", "127.0.0.1")
LOCAL_MQTT_PORT = int(os.environ.get("LOCAL_MQTT_PORT", "1883"))
REMOTE_BROKER_NAME = os.environ.get("REMOTE_BROKER_NAME", "sscloud")
REMOTE_WSS_HOST = os.environ.get("REMOTE_WSS_HOST", "sscloud-mqtt.hwaserbit.kr")
MQTT_USER = os.environ.get("MQTT_USER", "sspi_backend_server")
MQTT_PASS = require_env("MQTT_PASS")
EVENT_LOG = os.environ.get("EVENT_LOG", os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs", "sspi-events.jsonl"))
OFFLINE_GRACE_SEC = int(os.environ.get("OFFLINE_GRACE_SEC", "60"))
ALERT_COOLDOWN_SEC = int(os.environ.get("ALERT_COOLDOWN_SEC", "30"))
# 상대 노드가 살아 있는지 보는 증인 주소 — 금고가 붙어 있던 «상대» 브로커와 끊긴 채 유예가 지났을 때만 부른다.
#   200 이면 상대가 살아 있으니 그쪽이 알린다. 아니면(상대 서버가 죽었거나 인터넷이 끊김) 이 노드가 대신 알린다
#   (2026-11-28 — 핫스팟을 끄자 라즈베리파이와 금고가 함께 끊겨 아무도 «연결 끊김» 을 못 알렸다, 사용자 «페일오버가 되어야 …»)
REMOTE_HEALTH_URL = os.environ.get("REMOTE_HEALTH_URL", "").strip() or f"https://{REMOTE_BROKER_NAME}.hwaserbit.kr/health"
NOTE_MAX_AGE_SEC = 3600          # 상대가 보낸 «끊김을 알렸다» 메모가 이보다 오래됐으면 버린다 (브로커가 쌓아 둔 옛 메모)
PEER_NOTE_WAIT_SEC = 20          # 끊김을 알릴 차례가 상대일 때, 상대의 «알렸다» 메모를 기다리는 시간 — 안 오면 증인을 본다
WITNESS_EVERY_SEC = 30           # 상대가 살아 있다고 나온 뒤 다시 보는 간격 (그사이 상대도 끊길 수 있다)
AWAIT_PEER_MAX_SEC = 600         # 이만큼 기다려도 상대 메모도 금고도 없고 상대가 계속 살아 있으면 그만 본다
# 경보를 보낼 디스코드 웹훅 (비밀값 — .env 에만). 없으면 지금처럼 기록만 한다
DISCORD_WEBHOOK_URL = os.environ.get("DISCORD_WEBHOOK_URL", "").strip()
DISCORD_UA = "DiscordBot (https://safe.hwaserbit.kr, 1.0)"
COLOR_DONE, COLOR_FAIL = 0x57F287, 0xED4245
SUPPRESS_NOTIFICATIONS = 4096   # 사람이 할 일이 없는 알림(해소)은 폰 알림을 띄우지 않는다

# 디스코드 금고 채널 카드 (봇 토큰은 비밀값 — .env 에만). 둘 중 하나라도 없으면 채널 카드는 끈다
DISCORD_BOT_TOKEN = os.environ.get("DISCORD_BOT_TOKEN", "").strip()
DISCORD_PANEL_CHANNEL_ID = os.environ.get("DISCORD_PANEL_CHANNEL_ID", "").strip()
# 부를 사람 — ID 를 넣지 않는다 (사용자 2026-11-17 «막 id 넣어주고 그럴 필요 없이»): 경보 = «금고 사용자» 역할 멘션,
# 경고·열림 = 그 알림을 켜 둔 사람 중 지금도 관리자 권한이나 그 역할이 있는 사람(부르기 직전에 디스코드에 확인)
DISCORD_USER_ROLE_NAME = os.environ.get("DISCORD_USER_ROLE_NAME", "금고 사용자").strip()
DISCORD_ADMINISTRATOR = 1 << 3
ROLE_CACHE_SEC = 60
# 0(기본) = 알림 켬 · 1 = 무음 시험 — 모든 카드에 «무음» 을 붙이고 아무도 부르지 않는다
# (기본값 1 → 0: 사용자 2026-11-28 «풀어 알림가게 바꿔놔 굳이 알림 안가야 하거나 그러진 않을것 같아서»)
DISCORD_SILENT = os.environ.get("DISCORD_SILENT", "0").strip() == "1"
DISCORD_API_BASE = os.environ.get("DISCORD_API_BASE", "https://discord.com/api/v10")
DEFAULT_TARGET_DSN = os.environ.get("DEFAULT_TARGET_DSN", "SSPI-SAFE-E2DC70")

TOPIC_EVENT = "safe/01/event"
TOPIC_STATUS = "safe/01/status"
# 백엔드끼리만 쓰는 토픽 (금고는 읽지도 쓰지도 못한다 — ACL)
TOPIC_PANEL_NOTE = "safe/01/panel/note"          # 서버 → 리스너: 누가 무엇을 눌렀는지, 조작 카드 다시 띄우기
TOPIC_PANEL_PREFS = "safe/01/panel/prefs/+"      # 사람별 알림 설정 (retained)
PREF_DEFAULT = {"warn": True, "activity": False}
ACTOR_WAIT_SEC = 2.0     # 금고 사건이 «누가 눌렀는지» 보다 먼저 오면 이만큼 기다렸다 적는다
ACTOR_KEEP_SEC = 30
WINDOW_SEC = 15          # 펌웨어 WINDOW_TIMEOUT_MS 와 같은 값
PROGRESS_STATES = {"OPENING_WINDOW", "SOLENOID_ACTIVE", "OPEN", "CLOSING"}
STATE_TITLE = {"LOCKED": "🔒 잠김", "OPENING_WINDOW": "⏳ 열림", "SOLENOID_ACTIVE": "🚪 문 열림", "OPEN": "🚪 문 열림",
               "CLOSING": "🚪 닫는 중", "AJAR_WARNING": "⚠️ 덜 닫힘", "FORCED_ENTRY_ALARM": "🚨 경보 중"}
# 기록 카드 형식 (사용자 2026-11-17 «누가 열었고 뭘로 열었는지 명확하게 … 포맷맞춰서»):
#   «🔓 열림 · {방법}» / «{누가} · {시각}»  ·  «🔒 잠김 · {방법}» / «{누가} · {시각}»
# 펌웨어 changeState 사유 → 방법. 펌웨어가 쓰는 이름은 지문 FINGERPRINT_VERIFIED · 비밀번호 KEYPAD_VERIFIED ·
# 일회용 비밀번호 TEMP_PIN_VERIFIED 이고, 나머지는 예전에 같이 받던 흔한 이름이다(새 방법을 붙일 때 이 표에 한 줄).
TEMP_PIN_NAME = dp.TEMP_PIN_NAME   # 디스코드에서 발급하는 1회용 번호의 화면 이름 (조작 카드와 같은 말 — 서버 TEMP_PIN_NAME 도 같게)
OPEN_METHOD = {"REMOTE_VERIFIED_UNLOCK": "디스코드 원격", "FINGERPRINT_VERIFIED": "지문인식",
               "FINGERPRINT_AUTH": "지문인식", "KEYPAD_VERIFIED": "비밀번호", "KEYPAD_AUTH": "비밀번호",
               "PIN_VERIFIED": "비밀번호", "TEMP_PIN_VERIFIED": TEMP_PIN_NAME, "TEMP_PIN_AUTH": TEMP_PIN_NAME,
               "MANUAL_SERIAL_AUTH": "시리얼(시험)",
               "REMOTE_FORCE_PULL": "솔레노이드 강제 작동"}   # ⚠ 임시 — 디스코드 세부 설정의 강제 작동 (뺄 때 «FORCE_PULL»)
LOCK_METHOD = {"TIMEOUT_EXPIRED_AUTO_LOCK": "자동 잠금", "CLOSED_CONFIRMED": "문 닫힘",
               "REMOTE_FORCE_SEAL": "디스코드 강제 잠금", "REMOTE_LOCK_RELEASE": "디스코드 잠금 해제",
               "MANUAL_RESET": "초기화(시험)"}
# 금고 상태가 아니라 «일어난 일» 만 알리는 이벤트 — 금고 상태(d.state)를 덮어쓰지 않는다.
# 이름이 FP_ 로 시작하는 것은 다 여기에 든다(서버↔금고 지문 메시지의 FP_SLOTS·FP_DENIED 등 포함).
NON_STATE_EVENTS = {"FP_MATCH", "FP_NOMATCH", "FP_LOCKOUT", "FP_SEALED", "FP_UNSEALED", "FP_ENROLLED",
                    "FP_ENROLL_FAIL", "FP_CLEARED", "POWER_LOST", "POWER_RESTORED", "BATT_REPLACED"}
# 이름이 PIN_ 로 시작하는 것(비번 칸 목록 PIN_SLOTS · 비번 일치 PIN_MATCH «id=칸» · 일회용 비밀번호 PIN_TEMP_…)도 «일어난 일» 이다
# 12V 전원 이벤트 (펌웨어 «6-2. 12V 감지» — detail «12V_LOST mv=<IO36 mV> batt_s=<누적 초>»
#   · «12V_BACK mv=<IO36 mV> slept_s=<이번 비상 모드 초> batt_s=<누적 초>» — batt_s 는 2026-11-28 펌웨어부터)
POWER_EVENTS = {"POWER_LOST", "POWER_RESTORED"}
# 9V 비상 배터리 추정 — 사용자 2026-11-28 «근거있는 일반적인 배터리 사용량을 역산해서 알카라인 기준으로 해서 얼마나 썻고
# 얼마정도 남았고 배터리는 일정시간 사용해서 버텼으면 교체를 필수 적으로 해달라는 요청의 문구로». 값은 .env 로 바꿀 수 있다.
BATT_MAH = float(os.environ.get("BATT_MAH", "").strip() or "600")   # 비어 있으면 기본값
#   알카라인 9V 정격 — Energizer 522 데이터시트 595~625mAh(25mA 연속 방전, 4.8V 까지)의 가운데 (2026-11-28 조회)
BATT_USABLE = float(os.environ.get("BATT_USABLE", "").strip() or "0.7")   # 비어 있으면 기본값
#   정격의 70% 만 쓸 수 있다고 본다 — 사용자 2026-11-28 «좀 더 좁게 잡아서 24시간이나 28시간 정도로 잡거나 70% 수준으로 여유있게 잡는게 좋을듯?»
#   (600mAh × 0.7 ÷ 15mA = 28시간). 처음 안 0.8 의 이유(다이오드·레귤레이터 때문에 배터리 약 6V 밑은 못 씀 — 에이전트 판단)에 여유를 더 둔 값
BATT_AVG_MA = float(os.environ.get("BATT_AVG_MA", "").strip() or "15")   # 비어 있으면 기본값
#   에이전트 판단 (임시값 · 미측정) — 잠든 동안 9V 쪽 평균 전류: LM2596 대기 5mA(TI SNVS124G) + ESP32 개발 보드 딥슬립 약 4~10mA
#   (실측 사례 — 전원 LED·3.3V 레귤레이터) + LCD·지문 센서·레벨 변환기 대기(미측정). 깨어 내는 빨강·소리는 평균 1mA 안쪽(옛 30초 간격 기준 계산 — 2026-11-28 부터 5초마다).
#   12단계(9V 끼운 시험)에서 멀티미터로 잰 값을 넣는다
BATT_RESERVE_H = float(os.environ.get("BATT_RESERVE_H", "").strip() or "24")   # 비어 있으면 기본값
#   남은 양으로 이만큼 못 버티면 «바꿔 주세요» — 사용자 기준 «하루이상만 가면 되잖아»(2026-11-11)
V12_DIVIDER = (10.0 + 2.2) / 2.2   # 10k/2.2k 분압 — 펌웨어 V12_DIVIDER 와 같은 식 (입력 전압 = IO36 mV × 이 값)
POWER_BACK_WAIT_SEC = 30           # 에이전트 판단 (임시값) — 전원 끊김 뒤 다시 붙고 이만큼 POWER_RESTORED 가 없으면 끊김 묶기를 푼다
BUNDLE_WAIT_SEC = 2                # 에이전트 판단 — 다시 붙은 뒤 RECONNECT_SYNC 가 안 오면 이만큼 뒤 묶음 카드를 낸다
#   (실측 12-06 13:21:58·13:22:48 — ONLINE·밀린 사건·RECONNECT_SYNC 가 같은 초에 옴. 이 값은 RECONNECT_SYNC 를 놓쳤을 때만 쓴다)
# 지문 번호 → 이름 (선택, «1=화섭,2=민수») — 사용자 원장에 없는 번호에만 쓴다. 없으면 «주인 없는 지문 1번»
FINGER_NAMES = dict(x.split("=", 1) for x in os.environ.get("DISCORD_FINGER_NAMES", "").split(",") if "=" in x)
# 사용자 원장 (서버가 쓰는 backend 전용 retained — 서버↔금고 지문 메시지의 서버 쪽)
TOPIC_USERS = "safe/01/panel/users/+"
# 일회용 비밀번호 — 서버가 마지막으로 발급한 번호의 표식·발급한 사람·분을 retained 로 싣는다(번호는 없다).
#   금고 응답 PIN_TEMP_SET «tag=,min=,replaced=» · PIN_TEMP_USED «tag=» · PIN_TEMP_EXPIRED «tag=,min=» · PIN_TEMP_CLEARED «tag=»
#   · PIN_TEMP_GONE «tag=» (지울 번호가 아님) · PIN_TEMP_BAD «tag=,why=» (금고가 못 읽음) — 뒤의 둘은 카드 없이 기록만
TOPIC_PANEL_TEMPPIN = "safe/01/panel/temppin"
TEMP_SPAN = {"10": "10분", "30": "30분", "60": "1시간"}
ROLE_WATCH_SEC = 60      # 원장 사람의 디스코드 자격을 다시 보는 간격 (경고를 못 띄우는 경로를 알아채는 감시)
FP_MATCH_KEEP_SEC = 5    # 지문 일치(FP_MATCH) 뒤 이 안에 열리면 그 지문으로 연 것으로 본다
# 경보 카드 둘째 줄 — 제목(«강제 개방 감지»)을 되풀이하지 않고 무슨 일인지 적는다 (사용자 2026-11-17 «이대로 바꿔»).
# 금고에는 파손 감지기가 없다(뚫림 감지 판 = 발표 때 설명만) — TAMPER_DETECTED 는 펌웨어 시리얼 시험 키 `f` 에서만 난다.
ALARM_WHAT = {"ILLEGAL_OPEN_ATTEMPT": "잠긴 채로 문이 열림", "TAMPER_DETECTED": "시리얼(시험)",
              "ALARM_RESTORED_AFTER_REBOOT": "재부팅 뒤 경보 유지"}

# ---------------------------------------------------------------------------
# 기록 설정
# ---------------------------------------------------------------------------
os.makedirs(os.path.dirname(EVENT_LOG), exist_ok=True)
_jsonl = logging.getLogger("uplink.jsonl")
_jsonl.setLevel(logging.INFO)
_jsonl.propagate = False
_handler = RotatingFileHandler(EVENT_LOG, maxBytes=2 * 1024 * 1024, backupCount=5, encoding="utf-8")
_handler.setFormatter(logging.Formatter("%(message)s"))
_jsonl.addHandler(_handler)

# 금고 시리얼 기록(LOG) — 사건 기록과 섞지 않게 따로
DEVICE_LOG = os.path.join(os.path.dirname(EVENT_LOG), "safe-serial.jsonl")
_serial_log = logging.getLogger("uplink.serial")
_serial_log.setLevel(logging.INFO)
_serial_log.propagate = False
_serial_handler = RotatingFileHandler(DEVICE_LOG, maxBytes=2 * 1024 * 1024, backupCount=5, encoding="utf-8")
_serial_handler.setFormatter(logging.Formatter("%(message)s"))
_serial_log.addHandler(_serial_handler)


def now_kst():
    return datetime.now(KST)


def record(level, device, message, **fields):
    """사건 한 건 = 사람용 한 줄(표준 출력) + 기계용 JSON 한 줄(EVENT_LOG)."""
    t = now_kst()
    extra = " ".join(f"{k}={v}" for k, v in fields.items() if v not in (None, "", False))
    print(f"[{t.strftime('%Y-%m-%d %H:%M:%S')} KST] [{level:<5}] [{device}] {message}"
          + (f" ({extra})" if extra else ""), flush=True)
    _jsonl.info(json.dumps({"time": t.isoformat(timespec="seconds"), "node": NODE_NAME, "level": level,
                            "device": device, "message": message, **fields}, ensure_ascii=False))


# ---------------------------------------------------------------------------
# 상태 판정
# ---------------------------------------------------------------------------
class DeviceState:
    def __init__(self):
        self.active_broker = None     # 가장 최근에 실시간 ONLINE·이벤트를 보낸 브로커
        self.online = None            # True/False/None(모름)
        self.state = None             # 마지막으로 안 금고 상태 코드 (LOCKED 등)
        self.offline_since = None     # 그 브로커에서 OFFLINE 을 받은 시각 (유예 중, time.monotonic 기준)
        self.offline_broker = None    # 그 OFFLINE 을 보낸 브로커
        self.offline_warned = False   # 유예를 넘겨 WARN 을 올렸는지
        self.offline_alert_sent = False  # 그 WARN 을 이 노드가 디스코드로 보냈는지 (보냈으면 해소도 보낸다)
        self.alert_at = {}            # 경보 종류(FORCED·AJAR·OFFLINE)별 마지막 발송 시각 (monotonic) — 쿨다운은 종류마다 따로
        self.last_seen = None         # 금고에서 마지막으로 실시간 신호를 받은 시각 (epoch — 카드 «N초 전 확인»)
        self.offline_epoch = None     # OFFLINE 을 받은 시각 (epoch — 카드 «연결 끊김 · N분 전»)
        self.alarm_at = None          # 강제 개방 경보가 난 시각 (epoch)
        self.alarm_lock = False       # 경보 잠금 — 강제 개방 뒤 닫혀 잠겨도 디스코드로 풀기 전까지 키패드·지문·웹 열기를 안 받음 (펌웨어 alarmLock)
        self.alarm_lock_remote = False  # 그 잠금을 디스코드 «강제 잠금» 으로 건 것 (펌웨어 alarmLockByDiscord — 까닭에 REMOTE 가 들어감)
        self.alarm_lock_at = None     # 디스코드 강제 잠금을 건 시각 (epoch) — 다시 켜져 알게 된 잠금은 모름
        self.last_fp = None           # 마지막 지문 일치 (지문 번호, 받은 시각 epoch) — 지문으로 연 사람 적기
        self.last_pin = None          # 마지막 비번 일치 (비번 칸, 받은 시각 epoch) — 비번으로 연 사람 적기 (0 = 로컬 관리자)
        self.last_temp = None         # 마지막 일회용 비밀번호 사용 (표식, 받은 시각 epoch) — 열림 카드에 발급한 사람 적기
        self.temp_live = None         # 금고에 살아 있는 일회용 비밀번호 {"tag", "at", "min"} — 금고가 다시 켜져 사라졌는지 가리려고
        self.power_lost_at = None     # POWER_LOST 가 일어난 시각 (epoch) — 있는 동안 이어지는 끊김은 «예상된 끊김»
        self.power_lost_mv = None     # 그때 IO36 mV
        self.power_back_mono = None   # 전원 끊김 뒤 금고가 다시 실시간 신호를 보낸 시각 (monotonic) — POWER_RESTORED 기다림
        self.power_alerted = False    # 이 노드가 «전원 끊김» 을 사람을 불러 알렸나 — 돌아옴 카드도 같은 사람을 부른다
        # 금고가 붙어 있던 브로커와의 연결이 끊겼다 — 그 브로커가 낼 유언(OFFLINE)을 못 받을 수 있다
        self.broker_lost_since = None  # 끊긴 시각 (monotonic) — 유예가 지나도 금고가 안 보이면 알린다
        self.broker_lost_epoch = None
        self.broker_lost_name = None
        self.peer_alert_since = None   # 상대 노드가 디스코드로 알린 끊김의 시작 시각 (epoch, 메모로 받음) — 복구는 금고가 붙은 노드가 알린다
        self.took_over = False         # 상대 노드가 응답이 없어 이 노드가 대신 알렸다
        self.await_peer_since = None   # 끊김을 알릴 차례가 상대 노드다 — 상대의 메모를 기다리기 시작한 시각 (monotonic)
        self.last_witness_at = None    # 상대 노드 증인을 마지막으로 본 시각 (monotonic)
        self.last_witness_ok = None    # 그 결과 (바뀔 때만 기록)
        self.recovered_at = None       # 이 노드가 «다시 연결됨» 을 알린 시각 (epoch) — 늦게 온 메모로 두 번 알리지 않게
        self.bundle = None             # 다시 붙을 때 밀려 온 사건 묶음 (_bundle_open) — RECONNECT_SYNC 또는 BUNDLE_WAIT_SEC 뒤 카드 한 장


_lock = threading.Lock()
_devices = {}
_recent_payloads = deque(maxlen=32)   # 같은 이벤트가 두 번 오면(QoS 1 재전송 등) 한 번만 기록


def _dev(device):
    if device not in _devices:
        _devices[device] = DeviceState()
    return _devices[device]


# ---------------------------------------------------------------------------
# 디스코드 경보 (웹훅)
# ---------------------------------------------------------------------------
FORCED_FIRST_LINE = {
    "ILLEGAL_OPEN_ATTEMPT": "잠긴 채로 뚜껑이 열렸어요",
    "TAMPER_DETECTED": "억지로 연 흔적이 잡혔어요",
    "ALARM_RESTORED_AFTER_REBOOT": "재부팅 뒤에도 경보가 이어지고 있어요",
}


def _kst_hms(ts):
    if isinstance(ts, (int, float)):
        return datetime.fromtimestamp(ts, KST).strftime("%H:%M:%S")
    return "모름"


def _dur_ko(sec):
    """192 → «3분 12초» · 3720 → «1시간 2분» · 425310 → «4일 22시간»."""
    sec = int(sec)
    if sec < 60:
        return f"{sec}초"
    m, s = divmod(sec, 60)
    if m < 60:
        return f"{m}분 {s}초" if s else f"{m}분"
    h, m = divmod(m, 60)
    if h >= 24:   # 12-06 실물 — 425310초 끊김이 «118시간 8분» 으로 읽히지 않게
        dd, h = divmod(h, 24)
        return f"{dd}일 {h}시간" if h else f"{dd}일"
    return f"{h}시간 {m}분" if m else f"{h}시간"


def _batt(batt_s):
    """새 배터리 뒤 비상 모드 누적 초 → 추정 (모르면 None). 쓸 수 있는 양 = 정격 × BATT_USABLE."""
    if not isinstance(batt_s, int) or BATT_MAH <= 0 or BATT_AVG_MA <= 0:
        return None
    usable = BATT_MAH * BATT_USABLE
    used = batt_s / 3600.0 * BATT_AVG_MA
    left = max(0.0, usable - used)
    left_h = left / BATT_AVG_MA
    return {"batt_s": batt_s, "used_mah": int(round(used)), "left_pct": int(round(100 * left / usable)),
            "left_h": left_h, "full_h": usable / BATT_AVG_MA, "replace": left_h < BATT_RESERVE_H}


def _hours_ko(h):
    """추정 시간 → «약 32시간» · «약 40분» (추정이라 분 단위까지만)."""
    return f"약 {int(h)}시간" if h >= 1 else f"약 {int(h * 60)}분"


def _reserve_ko():
    return "하루" if BATT_RESERVE_H == 24 else f"{BATT_RESERVE_H:g}시간"


BATT_REPLACE_TEXT = f"비상 배터리를 바꿔 주세요. 남은 양으로는 다음 정전에 {_reserve_ko()}를 못 버텨요."
BATT_REPLACE_FIRST = "🔋 " + BATT_REPLACE_TEXT


def build_card(kind, device, broker, detail="", device_ts=None, late_sec=None, queued=False, gap_sec=None,
               volt=None, held_sec=None, batt=None):
    """카드 규칙: 보낸 이 이름(24자 안) = 제목, 본문 첫 줄(25자 안) = 부제, 임베드 = 근거·다음 행동."""
    footer = {"text": f"{device} · {NODE_NAME} 리스너"}
    route = {"name": "경로", "value": f"{broker} 브로커", "inline": True}
    stamp = datetime.fromtimestamp(device_ts, KST) if isinstance(device_ts, (int, float)) else now_kst()
    if kind == "FORCED":
        desc = []
        if late_sec:
            desc.append(f"금고가 끊겨 있던 동안 일어나 {late_sec}초 늦게 도착했어요.")
        elif queued:
            desc.append("금고가 끊겨 있던 동안 일어나 다시 붙은 뒤에 도착했어요.")
        embed = {"color": COLOR_FAIL, "title": "금고를 직접 확인해 주세요",
                 "fields": [{"name": "사유", "value": f"`{detail or '?'}`", "inline": True}, route,
                            {"name": "일어난 시각", "value": _kst_hms(device_ts), "inline": True}]}
        if desc:
            embed["description"] = " ".join(desc)
        return {"username": "금고 강제 개방 감지",
                "content": FORCED_FIRST_LINE.get(detail, "경보가 울리고 있어요"),
                "embeds": [dict(embed, footer=footer, timestamp=stamp.isoformat())]}
    if kind == "AJAR":
        return {"username": "금고 덜 닫힘", "content": "하이박스 잠금고리를 걸어 주세요",
                "embeds": [{"color": COLOR_FAIL, "title": "뚜껑이 들떠 있어요", "fields": [route],
                            "footer": footer, "timestamp": stamp.isoformat()}]}
    if kind == "OFFLINE":
        return {"username": f"금고 연결 끊김 {OFFLINE_GRACE_SEC}초", "content": "어느 서버에도 다시 붙지 않고 있어요",
                "embeds": [{"color": COLOR_FAIL, "title": "전원이나 와이파이를 봐 주세요",
                            "description": "다시 붙으면 알려 드릴게요.",
                            "fields": [dict(route, name="마지막 경로")],
                            "footer": footer, "timestamp": stamp.isoformat()}]}
    volt_field = {"name": "12V 입력", "value": f"약 {volt:.1f}V" if volt is not None else "모름", "inline": True}
    batt_field = ({"name": "9V 배터리 (알카라인 추정)",
                   "value": f"약 {batt['left_pct']}% 남음 · {_hours_ko(batt['left_h'])} 더 버팀", "inline": True}
                  if batt else None)
    if kind == "POWER_LOST":
        return {"username": "금고 전원 끊김", "content": "비상 배터리로 버티고 있어요",
                "embeds": [{"color": COLOR_FAIL, "title": "12V 어댑터를 봐 주세요",
                            "description": "잠든 동안은 원격 조작이 안 돼요.",
                            "fields": [x for x in (volt_field, batt_field, route) if x],
                            "footer": footer, "timestamp": stamp.isoformat()}]}
    if kind == "POWER_RESTORED" and batt and batt["replace"]:   # 사람이 할 일 — 폰 알림을 띄운다
        return {"username": "금고 배터리 교체 필요", "content": BATT_REPLACE_TEXT,
                "embeds": [{"color": COLOR_FAIL, "title": "새것으로 바꾼 뒤 관리자 메뉴 5번",
                            "fields": [x for x in (batt_field, volt_field, route) if x],
                            "footer": footer, "timestamp": stamp.isoformat()}]}
    # 해소(전원 돌아옴·다시 연결됨)도 폰 알림을 띄운다 — 끊김을 폰으로 받은 사람이 돌아온 것도 알아야 한다
    #   (2026-12-11 사용자 «네트워크가 끊긴건 오는데 복구는 메시지가 안 뜨던데 … 고쳐줘». 그 전까지는 무음 4096 이었다)
    if kind == "POWER_RESTORED":
        return {"username": "금고 전원 돌아옴",
                "content": f"비상 배터리로 {_dur_ko(held_sec)} 버텼어요" if held_sec else "다시 정상으로 켜졌어요",
                "embeds": [{"color": COLOR_DONE, "fields": [x for x in (volt_field, batt_field, route) if x],
                            "footer": footer, "timestamp": stamp.isoformat()}]}
    # RECOVERED — 끊김 경고를 보낸 뒤에만 온다(_announce_recovered)
    return {"username": "금고 다시 연결됨", "content": f"끊긴 지 {gap_sec}초 만에 돌아왔어요",
            "embeds": [{"color": COLOR_DONE, "fields": [route], "footer": footer, "timestamp": stamp.isoformat()}]}


def _post_webhook(card, device, kind):
    """웹훅 한 번 보내고 결과를 사건 한 줄로 남긴다 (429 면 한 번만 기다렸다 다시). 주소는 기록하지 않는다."""
    body = json.dumps(dict(card, allowed_mentions={"parse": []}), ensure_ascii=False).encode("utf-8")
    for attempt in (1, 2):
        req = urllib.request.Request(DISCORD_WEBHOOK_URL + "?wait=true", data=body, method="POST",
                                     headers={"Content-Type": "application/json", "User-Agent": DISCORD_UA})
        try:
            with urllib.request.urlopen(req, timeout=10) as res:
                msg_id = json.loads(res.read() or b"{}").get("id")
                record("INFO", device, f"디스코드 경보 보냄 {kind}", http=res.status, message_id=msg_id,
                       title=card.get("username"), attempt=attempt)
                return
        except urllib.error.HTTPError as e:
            err = e.read()[:200].decode("utf-8", "replace")
            if e.code == 429 and attempt == 1:
                try:
                    wait = min(float(json.loads(err).get("retry_after", 1)), 5.0)
                except Exception:
                    wait = 1.0
                time.sleep(wait)
                continue
            record("WARN", device, f"디스코드 경보 실패 {kind}", http=e.code, reason=err, attempt=attempt)
            return
        except Exception as e:
            record("WARN", device, f"디스코드 경보 실패 {kind}", reason=f"{type(e).__name__}: {e}", attempt=attempt)
            return


def trigger_emergency_alert(device, state, detail, level="ALERT", broker=None, card=None, retained=False,
                            panel_kind=None):
    """경보 훅. 이 노드가 보낼 차례일 때만 디스코드로 보낸다 (쿨다운 ALERT_COOLDOWN_SEC — 경보 종류마다 따로 센다).
    채널 카드가 켜져 있으면 채널 카드(panel_kind)로, 아니면 웹훅(card)으로 보낸다.
    돌려주는 값 = 이 노드가 보내기로 했는지. 판정에 쓴 값(broker·local)은 매번 기록에 남긴다."""
    if retained:
        record("INFO", device, "retained 메시지라 경보 발송 안 함 (시작 값)", state=state, broker=broker)
        return False
    if broker != LOCAL_BROKER_NAME:
        record("INFO", device, "경보 발송은 다른 노드 담당 — 금고가 그쪽 브로커에 붙어 있음",
               state=state, broker=broker, local=LOCAL_BROKER_NAME)
        return False
    d = _dev(device)
    # 쿨다운은 종류(panel_kind, 없으면 상태)마다 따로 — 하나를 같이 쓰면 덜 닫힘 카드 뒤 30초 안의 강제 개방 카드가
    # 묻혔다(2026-11-30 실물 시험 — 덜 닫힘 ↔ 닫는 중이 오가며 덜 닫힘이 짧은 간격으로 여러 번 온다)
    kind = panel_kind or state
    now = time.monotonic()
    last = d.alert_at.get(kind)
    if last is not None and now - last < ALERT_COOLDOWN_SEC:
        record("INFO", device, f"경보 쿨다운 중({kind}) — 이번 건은 발송 생략", state=state, cooldown_kind=kind,
               since_last_sec=int(now - last), cooldown_sec=ALERT_COOLDOWN_SEC)
        return False
    d.alert_at[kind] = now
    if PANEL is not None and panel_kind:
        record(level, device, "경보 — 디스코드 채널 카드로 보냄", state=state, detail=detail, broker=broker, cooldown_kind=kind,
               silent=DISCORD_SILENT)
        _panel_alert(d, panel_kind, detail)
        return True
    if not DISCORD_WEBHOOK_URL:
        record(level, device, "경보 훅 호출 (DISCORD_WEBHOOK_URL 미설정 — 발송 없이 기록만)", state=state, detail=detail)
        return False
    record(level, device, "경보 훅 호출 — 디스코드로 보냄", state=state, detail=detail, broker=broker, cooldown_kind=kind)
    # 브로커 콜백(잠금 안)을 막지 않으려고 따로 보낸다
    threading.Thread(target=_post_webhook, args=(card, device, state), daemon=True).start()
    return True


def _mark_live(d, device, broker):
    """이 브로커에서 실시간 신호가 왔다 = 금고가 지금 여기 붙어 있다."""
    recovered_gap, announce, switched_from = None, False, None
    if d.power_lost_at and d.power_back_mono is None:
        # 전원 끊김 뒤 처음 온 실시간 신호 — 곧 POWER_RESTORED 가 와야 한다 (안 오면 offline_watch 가 묶기를 푼다)
        d.power_back_mono = time.monotonic()
        record("INFO", device, f"전원 끊김 뒤 금고가 다시 붙음 — POWER_RESTORED 를 {POWER_BACK_WAIT_SEC}초 기다림",
               broker=broker, power_lost_sec=int(time.time() - d.power_lost_at))
    if d.broker_lost_since:
        record("INFO", device, f"{d.broker_lost_name} 브로커와 끊긴 뒤 금고가 다시 보임 — 대신 알리기 취소", broker=broker,
               lost_sec=int(time.monotonic() - d.broker_lost_since))
    d.broker_lost_since, d.broker_lost_epoch, d.broker_lost_name = None, None, None
    if d.offline_warned or d.peer_alert_since is not None:
        recovered_gap = (int(time.monotonic() - d.offline_since) if d.offline_since
                         else int(time.time() - d.peer_alert_since) if d.peer_alert_since else None)
        # 누군가(이 노드 또는 상대 노드 — 메모로 앎) 끊김을 알렸으면, 금고가 지금 붙은 노드가 해소를 알린다.
        # (2026-11-28 까지는 «끊김을 보낸 노드가 해소도» 였다 — 상대가 대신 알린 뒤 금고가 이쪽으로 돌아오면 아무도 안 알리거나
        #  둘 다 알리게 된다. 해소를 안 알리면 닫힌 것을 모른다)
        announce = (d.offline_alert_sent or d.peer_alert_since is not None) and broker == LOCAL_BROKER_NAME
        record("INFO", device, "연결 끊김 해소 — 다시 연결됨", broker=broker, gap_sec=recovered_gap,
               expected="전원 끊김으로 잠들었던 끊김" if d.power_lost_at else None,
               announce=("이 노드가 알림" if announce else "알리지 않음 — " + (
                   "금고가 상대 브로커에 붙음, 그쪽이 알림" if broker != LOCAL_BROKER_NAME else "아무도 끊김을 알리지 않았음")),
               alerted=("이 노드" if d.offline_alert_sent else "") + ("·상대 노드" if d.peer_alert_since else ""),
               took_over=str(d.took_over))
    elif d.active_broker and d.active_broker != broker:
        record("INFO", device, f"브로커 전환 {d.active_broker} → {broker}", broker=broker)
        switched_from = d.active_broker
    d.active_broker = broker
    d.online = True
    d.last_seen = time.time()
    d.offline_since = None
    d.offline_broker = None
    d.offline_epoch = None
    d.offline_warned = False
    d.offline_alert_sent = False
    d.peer_alert_since = None
    d.took_over = False
    d.await_peer_since, d.last_witness_at, d.last_witness_ok = None, None, None
    if switched_from and PANEL is not None and broker == LOCAL_BROKER_NAME:
        # 시연용 — 금고가 다른 브로커로 옮겨 붙었다 (새 브로커 쪽 노드 리스너가 카드를 낸다)
        PANEL.submit("브로커 전환", _flow_failover, "브로커", switched_from, broker, _control_args(d))
    if announce and PANEL is not None:
        # 채널 카드는 바로 내지 않는다 — 곧 밀려 올 사건(queued)과 함께 RECONNECT_SYNC 때 한 장으로 (_bundle_flush)
        b = _bundle_open(device, d, broker, "다시 연결됨")
        b["recovered"], b["gap"] = True, recovered_gap
        d.recovered_at = time.time()    # 늦게 온 상대 메모로 한 번 더 알리지 않게 (_on_offline_note)
    elif announce:
        _announce_recovered(device, d, broker, recovered_gap)


# ---------------------------------------------------------------------------
# 디스코드 금고 채널 카드 (discord_panel.py 가 그리고, 여기서는 «언제 무엇을» 만 정한다)
# ---------------------------------------------------------------------------
PANEL = (dp.Panel(DISCORD_BOT_TOKEN, DISCORD_PANEL_CHANNEL_ID,
                  log=lambda level, msg, **f: record(level, DEFAULT_TARGET_DSN, msg, **f),
                  silent=DISCORD_SILENT, api=DISCORD_API_BASE)
         if DISCORD_BOT_TOKEN and DISCORD_PANEL_CHANNEL_ID else None)
_prefs = {}                     # 디스코드 사용자 ID → 알림 설정 (서버가 retained 로 싣는다)
_users = {}                     # 디스코드 사용자 ID → 사용자 원장 한 줄 (서버가 retained 로 싣는다 · 역할 감시가 고친다)
CLIENTS = {}                    # 브로커 이름 → 연결 (원장을 두 브로커에 같이 쓸 때)
_actors = {}                    # 명령(UNLOCK·SEAL·REBOOT) → (누른 사람 이름, 사용자 ID, 받은 시각)
_temp_meta = {}                 # 일회용 비밀번호 표식 → 서버가 알린 발급 정보 {user_id, who, min, at} (번호는 없다)
_seen_notes = deque(maxlen=64)  # 같은 알림이 두 브로커로 두 번 오므로 한 번만 처리


def _pref(uid):
    return dict(PREF_DEFAULT, **_prefs.get(uid, {}))


_guild = {"id": None, "owner": None, "roles_at": 0.0, "user_roles": set(), "admin_roles": set(), "state": None}
_member_roles = {}              # 디스코드 사용자 ID → (읽은 시각, 역할 ID 집합)


def _ping(kind):
    """부를 사람의 종류만 정해 둔다 — 실제 대상은 카드 작업 줄에서 디스코드에 확인하며 고른다(_resolve_ping)."""
    return kind


def _guild_roles():
    """패널 채널이 속한 서버의 «금고 사용자» 역할·관리자 권한 역할을 60초마다 다시 읽는다 (카드 작업 줄에서만 부른다)."""
    g = _guild
    if time.time() - g["roles_at"] < ROLE_CACHE_SEC:
        return g
    try:
        if not g["id"]:
            _, ch = PANEL._req("GET", f"/channels/{DISCORD_PANEL_CHANNEL_ID}")
            g["id"] = str((ch or {}).get("guild_id") or "")
            _, gi = PANEL._req("GET", f"/guilds/{g['id']}")
            g["owner"] = str((gi or {}).get("owner_id") or "")
        st, roles = PANEL._req("GET", f"/guilds/{g['id']}/roles")
        if not isinstance(roles, list):
            raise RuntimeError(f"http={st}")
        g["user_roles"] = {r["id"] for r in roles if r.get("name") == DISCORD_USER_ROLE_NAME}
        g["admin_roles"] = {r["id"] for r in roles if int(r.get("permissions") or 0) & DISCORD_ADMINISTRATOR}
        g["roles_at"] = time.time()
        state = f"«{DISCORD_USER_ROLE_NAME}» 역할 {len(g['user_roles'])}개 · 관리자 권한 역할 {len(g['admin_roles'])}개"
    except Exception as e:
        state = f"역할 목록을 못 읽음 — 이전 값 유지 ({type(e).__name__}: {e})"
    if state != g["state"]:         # 바뀔 때만 한 줄
        g["state"] = state
        record("INFO", "-", f"디스코드 {state}", guild=g["id"])
    return g


def _authorized(uid, g):
    """지금도 관리자(서버 주인·관리자 권한 역할)이거나 «금고 사용자» 역할이 있는가 — 60초 동안 기억."""
    if uid and uid == g.get("owner"):
        return True
    at, roles = _member_roles.get(uid, (0.0, set()))
    if time.time() - at >= ROLE_CACHE_SEC:
        try:
            st, m = PANEL._req("GET", f"/guilds/{g['id']}/members/{uid}")
            if st == 200:
                roles = {str(r) for r in (m or {}).get("roles") or []}
            elif st == 404:            # 서버를 나갔다
                roles = set()
            _member_roles[uid] = (time.time(), roles)
        except Exception as e:
            record("WARN", "-", "디스코드 사용자 역할 확인 실패 — 이전 값으로 판단", user_id=uid, error=f"{type(e).__name__}: {e}")
    return bool(roles & (g["user_roles"] | g["admin_roles"]))


def _resolve_ping(kind):
    """경보 = «금고 사용자» 역할 멘션(역할은 «누구나 멘션 가능» 이어야 울린다) · 경고·열림 = 켜 둔 사람 중 지금도 자격 있는 사람."""
    if not kind or PANEL is None:
        return []
    g = _guild_roles()
    if kind == "alarm":
        return [f"&{r}" for r in sorted(g["user_roles"])]
    return [u for u in sorted(_prefs) if _pref(u).get(kind) and _authorized(u, g)]


def _panel_mine(d):
    """채널에 쓸 차례인가 — 금고가 붙은 브로커가 이 노드 것일 때 (아직 모르면 1순위 sspi 가 맡는다)."""
    if PANEL is None:
        return False
    if d.active_broker:
        return d.active_broker == LOCAL_BROKER_NAME
    return LOCAL_BROKER_NAME == "sspi"


def _conn_line(d):
    if d.power_lost_at:
        # 전원 끊김 — 곧 잠들어 연결도 끊기지만 «연결 끊김» 보다 이 줄이 원인을 말한다 (POWER_RESTORED 가 오면 풀린다)
        return f"🔋 전원 끊김 · {dp.ts_rel(d.power_lost_at)} · 비상 배터리"
    if d.online is False:
        return f"🔴 연결 끊김 · {dp.ts_rel(d.offline_epoch or time.time())}"
    where = dp.BROKER_KO.get(d.active_broker, d.active_broker or "?")
    if d.last_seen is None:
        # 리스너가 켜진 뒤 금고에서 실시간 신호를 아직 못 받았다 — retained ONLINE 은 옛 값일 수 있다(2026-11-17 실측:
        # 라즈베리파이가 꺼져 있던 동안의 ONLINE 이 남아 «연결됨» 으로 잘못 보였다)
        return f"⚪ 연결 확인 전 · 마지막 경로 {where}"
    # 연결된 동안엔 시각을 안 적는다 — 카드는 사건 때만 다시 그려져 «N분 전 확인» 이 계속 늘어 오래 못 본 것처럼 읽힌다.
    # 연결 여부는 금고 keepalive 10초(2026-11-30 30초에서) + 브로커 LWT + 끊김 유예가 이미 주기적으로 본다 (사용자 2026-11-17 «이렇게 하면 될듯?»)
    return f"🟢 연결됨 · {where}"


def _control_args(d):
    """조작 카드에 쓸 (상태 제목, 상태 줄, 경보 중인지)."""
    state = d.state or "?"
    if state == "FORCED_ENTRY_ALARM":
        # 경보 중 — 디스코드 «잠금 해제» 가 소리를 멈추고 잠금을 푼다. 그다음은 비밀번호·지문·원격 열기로 연다 (사용자 2026-12-15)
        return (STATE_TITLE[state],
                f"{dp.ts_short(d.alarm_at or time.time())} 강제 개방 감지 · 잠금 해제로 경보 멈춤\n{_conn_line(d)}", "alarm")
    if state == "LOCKED" and d.alarm_lock and d.alarm_lock_remote:
        # 디스코드 강제 잠금 — 디스코드 «잠금 해제»·«원격 열기»(또는 강제 작동) 전까지 키패드·지문·웹으로 못 연다
        #   (사용자 2026-12-15 «강제개방처럼 디코로만 열수 있게 셋팅 하는 그런 버튼»)
        when = f"{dp.ts_short(d.alarm_lock_at)} " if d.alarm_lock_at else ""
        return ("🔒 디스코드 잠금", f"{when}강제 잠금 · 디스코드에서 풀어야 열림\n{_conn_line(d)}", "discord")
    if state == "LOCKED" and d.alarm_lock:
        # 경보 잠금 — 닫혀 잠겼지만 디스코드 «잠금 해제»·«원격 열기» 전까지 키패드·지문·웹으로 못 연다 (사용자 2026-12-01 «닫으면 소리만 멈춤»)
        return ("🔒 경보 잠금",
                f"{dp.ts_short(d.alarm_at or time.time())} 강제 개방 감지 · 닫힘 · 디스코드에서 풀어야 열림\n{_conn_line(d)}", "alarm_lock")
    return STATE_TITLE.get(state, "❔ 상태 모름"), _conn_line(d), False


def _actor_who(action, wait):
    """누른 사람 이름 — 금고 사건이 먼저 왔으면 wait 초까지 기다린다 (패널 워커 안에서 부른다)."""
    deadline = time.monotonic() + wait
    while True:
        with _lock:
            a = _actors.get(action)
            if a and time.time() - a[2] <= ACTOR_KEEP_SEC:
                del _actors[action]
                return f"<@{a[1]}>" if str(a[1]).isdigit() else a[0]   # 디스코드 이름표 — 기록 카드는 아무도 안 부른다
        if time.monotonic() >= deadline:
            return None
        time.sleep(0.1)


def _who(action=None, fixed=None):
    """«누가» — 디스코드로 한 일은 누른 사람(늦게 오면 2초까지 기다림), 금고에서 한 일은 fixed."""
    if action:
        return _actor_who(action, ACTOR_WAIT_SEC) or "알 수 없음"
    return fixed


def _who_line(now, action=None, fixed=None):
    """«{누가} · {시각}» — 기록 카드 둘째 줄의 정해 둔 꼴 (사람은 이름표 <@ID>, 사람이 아니면 «금고 앞» 같은 글자)."""
    who = _who(action, fixed)
    return f"{who} · {dp.ts_short(now)}" if who else dp.ts_short(now)


# 마지막으로 연 «누가» (패널 워커만 쓴다) — 잠김 카드에 누가 열었던 것인지 적는다
#   (사용자 2026-11-29 «문닫힌것도 누가 열었는지를 표시하도록 해»). 잠기면 비운다
_last_open = {"who": None, "at": 0.0}
OPENER_KEEP_SEC = 1800   # 이보다 오래 열려 있었으면 붙이지 않는다 (에이전트 판단 — 엉뚱한 사람을 적지 않게)


def _flow_open(title, now, ping, action=None, fixed=None):
    who = _who(action, fixed)
    _last_open.update(who=who, at=now)
    PANEL.freeze_control(title, f"{who} · {dp.ts_short(now)}" if who else dp.ts_short(now), dp.GREEN)
    # 폰 알림 줄 = «🔓 금고 열림 — 지문인식 · @화섭» (봇 계정이라 첫 줄이 «제목 — 부제», 알림은 앞 25자쯤만 보인다)
    how = title.split(" · ", 1)[1] if " · " in title else ""
    push = "🔓 금고 열림" + (f" — {how}" if how else "") + (f" · {who}" if who else "")
    PANEL.show_progress("⏳ 열림", f"{dp.ts_rel(now + WINDOW_SEC)} 자동 잠금", dp.YELLOW, _resolve_ping(ping), push)


def _flow_locked(title, now, control, action=None, fixed=None, opener=False):
    if opener and _last_open.get("who") and now - _last_open["at"] <= OPENER_KEEP_SEC:
        fixed = _last_open["who"]
    _last_open.update(who=None, at=0.0)
    line = _who_line(now, action, fixed)
    if not PANEL.freeze_progress(title, line, dp.GRAY):
        PANEL.freeze_control(title, line, dp.GRAY)
    PANEL.show_control(*control)


def _flow_alert(first, title, detail, color, ping, control, stop_why="경보로 멈춤"):
    if PANEL.find(dp.CARD_PROGRESS):
        PANEL.freeze_progress("⏹ 진행 중단", stop_why, dp.GRAY)
    for old in PANEL.find_all(dp.CARD_CONTROL):
        PANEL.delete(old)
    PANEL.cache[dp.CARD_CONTROL] = None
    PANEL.post_alert(first, title, detail, color, _resolve_ping(ping))
    PANEL.show_control(*control)


def _flow_alarm_back(control):
    """닫는 중에 닫힘 확인이 안 돼 경보로 돌아감 — 진행 카드를 멈추고 조작 카드를 경보로 (부르기·경보 카드 없음)."""
    if PANEL.find(dp.CARD_PROGRESS):
        PANEL.freeze_progress("⏹ 진행 중단", "경보로 멈춤", dp.GRAY)
    PANEL.show_control(*control)


def _flow_failover(layer, src, dst, control):
    """페일오버 알림 카드 (시연용 — 사용자 2026-11-17 «시연으로 보여주기 위함 … 형식을 카드로 동일하게»).
    «🔁 페일오버 · 서버» / «라즈베리파이 → 클라우드 · 시각», 1순위로 돌아오면 «🔁 복귀 · …»."""
    head = "🔁 복귀" if dst == "sspi" else "🔁 페일오버"
    route = f"{dp.BROKER_KO.get(src, src)} → {dp.BROKER_KO.get(dst, dst)}"
    PANEL.post_record(f"{head} · {layer}", f"{route} · {dp.ts_short(time.time())}", dp.BLUE)
    PANEL.show_control(*control)


# 해소 카드의 폰 알림 줄 — 끊김을 사람을 불러 알렸으면 돌아온 것도 같은 사람을 불러 알린다
#   (2026-12-11 사용자 «네트워크가 끊긴건 오는데 복구는 메시지가 안 뜨던데 … 고쳐줘». 그 전까지 해소 카드는 무음 기록 카드였다)
RECOVERED_FIRST = "📡 금고 연결이 돌아왔어요."
POWER_BACK_FIRST = "🔌 금고 전원이 돌아왔어요."


def _flow_recovered(gap, where, ping, control):
    PANEL.post_record("📡 다시 연결됨", f"{_dur_ko(gap)} 끊김 · {where}" if gap is not None else where, dp.GREEN,
                      _resolve_ping(ping), RECOVERED_FIRST if ping else "")
    PANEL.show_control(*control)


def _flow_record(title, detail, color, control, ping=None, push=""):
    PANEL.post_record(title, detail, color, _resolve_ping(ping), push)
    PANEL.show_control(*control)


def _flow_bundle(title, detail, last_open, locked, control, ping=None, push=""):
    """다시 붙을 때 밀려 온 사건 묶음 — 기록 카드 한 장 (_bundle_flush 가 넣는다).
    끊기기 전에 띄운 «⏳ 열림» 진행 카드가 남아 있는데 끊긴 동안 잠겼으면, 그 카드를 멈춘 것으로 굳힌다(잠김은 묶음 카드에 있다)."""
    if locked and PANEL.find(dp.CARD_PROGRESS):
        PANEL.freeze_progress("⏹ 진행 중단", "연결 끊김 · 이후 아래 기록", dp.GRAY)
    if last_open is not None:                  # 끊긴 동안 열리고 아직 안 잠김 — 뒤이은 잠김 카드에 연 사람을 적게
        _last_open.update(who=last_open[0], at=last_open[1])
    elif locked:
        _last_open.update(who=None, at=0.0)
    PANEL.post_record(title, detail, dp.GREEN, _resolve_ping(ping), push)
    PANEL.show_control(*control)


# 관리자 기능(원격 재부팅 · 솔레노이드 강제 작동 · 디버그 모드)은 채널에 기록 카드를 올리지 않는다 — 결과는 단추를 누른 서버가
#   누른 사람에게만 보인다(sspi_server._after_command). 리스너는 누른 사람을 읽어(ACTOR 는 한 번 읽으면 지워진다) 기록 줄만 남긴다.
#   (2026-11-30 사용자 «관리자 기능은 나에게만 표시로 알림 뜨게도 하면 좋을것 같아»)
def _admin_note(title, who_line):
    record("INFO", "-", f"관리자 기능 {title} · {who_line} — 채널 카드 안 올림 (누른 사람에게만 서버가 알림)")


def _flow_reboot(now, control):
    """원격 재부팅 — 디스코드 세부 설정의 관리자 버튼으로 다시 켰을 때. 채널 카드 없이 기록 줄만."""
    _admin_note("🔁 원격 재부팅", _who_line(now, "REBOOT"))
    PANEL.show_control(*control)


# ⚠ 임시 — 디스코드 «⚡ 솔레노이드 강제 작동» (서버 FORCE_PULL · 사유 = 펌웨어 include/config.h TEMP_REMOTE_FORCE_PULL 주석).
#   뺄 때 «FORCE_PULL» 로 찾는다. 누른 사람(ACTOR)은 한 번 읽으면 지워지므로, 기록 카드에서 읽은 사람을 여기 두었다가 뒤따르는
#   열림 카드의 «연 사람» 에 쓴다 (디스코드 원격 열기와 같게). 둘 다 패널 워커가 차례대로 돌리므로 기록 카드가 먼저다.
_force_pull_by = {"who": None, "at": 0.0}


def _flow_force_pull(now, control):
    """솔레노이드 강제 작동을 금고가 받았을 때 — 채널 카드 없이 기록 줄만. 누른 사람은 뒤따르는 열림 카드의 «연 사람» 에 쓴다."""
    who = _actor_who("FORCE_PULL", ACTOR_WAIT_SEC) or "알 수 없음"
    _force_pull_by.update(who=who, at=now)
    _admin_note("⚡ 솔레노이드 강제 작동", f"{who} · {dp.ts_short(now)}")
    PANEL.show_control(*control)


def _flow_debug(on, now, control):
    """디버그 모드를 켜고 껐을 때(세부 설정 단추 · 서버 명령줄 server.py --debug) — 채널 카드 없이 기록 줄만."""
    _admin_note("🧪 디버그 모드 켬" if on else "🧪 디버그 모드 끔", _who_line(now, "DEBUG_ON" if on else "DEBUG_OFF"))
    PANEL.show_control(*control)


def _flow_force_open(title, now, ping):
    """강제 작동으로 잠김 → 열림 — 연 사람 = 바로 앞 기록 카드의 누른 사람."""
    by = _force_pull_by
    who = by["who"] if by["who"] and now - by["at"] <= ACTOR_KEEP_SEC else "누른 사람 모름"
    _flow_open(title, now, ping, None, who)


def _panel_event(d, prev, state, detail):
    """금고 사건 → 채널 카드 (_lock 안에서 부른다 — 디스코드 호출은 패널 워커가 차례대로 한다)."""
    now = time.time()
    if detail == "STATUS_QUERY" or str(detail).startswith("RECONNECT_SYNC"):
        if state not in PROGRESS_STATES:
            PANEL.submit("상태 확인 → 조작 카드 고침", PANEL.refresh_control, *_control_args(d))
        return
    if detail in ("REMOTE_DEBUG_ON", "REMOTE_DEBUG_OFF"):   # 상태는 그대로 — 디버그 모드 기록 한 장 (잠김·열림 카드로 읽지 않는다)
        PANEL.submit("디버그 모드", _flow_debug, detail == "REMOTE_DEBUG_ON", now, _control_args(d))
        return
    if detail == "REMOTE_REBOOT":            # 잠김 그대로 다시 켠다 — «잠김» 기록이 아니라 재부팅 기록 한 장
        PANEL.submit("원격 재부팅", _flow_reboot, now, _control_args(d))
        return
    if detail in ("REMOTE_REBOOT_REFUSED", "REMOTE_LOCK_RELEASE_REFUSED"):   # 금고가 거절 — 누른 사람에게만 서버가 알린다, 채널 카드는 그대로
        return
    # ⚠ 임시 — 솔레노이드 강제 작동: 금고는 지금 상태 그대로 «받았다» 를 먼저 보내고(→ 기록 카드 한 장),
    #   잠김이었으면 같은 detail 로 열림 대기가 된다(아래 OPENING_WINDOW → 열림 카드). 거절은 재부팅 거절처럼 채널에 안 올린다.
    #   «받았다» 를 prev 로만 가리면 안 된다 — 리스너를 다시 켠 뒤 첫 사건은 prev 를 몰라(None) 잠김 기록으로 잘못 갔다
    #   (2026-11-30 00:31 첫 실물 시험). 상태가 LOCKED 면 늘 «받았다» 이고, 열림 대기로 «바뀜» 은 prev 가 LOCKED 일 때뿐이다.
    if detail == "REMOTE_FORCE_PULL" and (state == "LOCKED" or prev != "LOCKED"):
        PANEL.submit("솔레노이드 강제 작동", _flow_force_pull, now, _control_args(d))
        return
    if detail == "REMOTE_FORCE_PULL_REFUSED":
        return
    if state == prev and state != "LOCKED":
        return
    if state == "OPENING_WINDOW" and detail == "REMOTE_FORCE_PULL":
        PANEL.submit("열림", _flow_force_open, f"🔓 열림 · {OPEN_METHOD[detail]}", now, _ping("activity"))
        return
    if state == "OPENING_WINDOW":
        method, action, fixed = _open_who(d, detail, now)
        PANEL.submit("열림", _flow_open, f"🔓 열림 · {method}", now, _ping("activity"), action, fixed)
    elif state in ("SOLENOID_ACTIVE", "OPEN"):
        if prev not in ("SOLENOID_ACTIVE", "OPEN"):
            PANEL.submit("문 열림", PANEL.show_progress, "🚪 문 열림", "닫으면 잠겨요", dp.YELLOW)
    elif state == "CLOSING":
        PANEL.submit("닫는 중", PANEL.show_progress, "🚪 닫는 중", "잠시 후 잠김", dp.YELLOW)
    elif state == "LOCKED":
        title = "🔒 " + _lock_text(d, prev, detail, now)
        action = {"REMOTE_FORCE_SEAL": "SEAL", "REMOTE_LOCK_RELEASE": "RELEASE"}.get(detail)
        fixed = "15초 지나" if detail == "TIMEOUT_EXPIRED_AUTO_LOCK" else None
        opener = detail in ("CLOSED_CONFIRMED", "TIMEOUT_EXPIRED_AUTO_LOCK")   # 문 닫힘·자동 잠금 = 연 사람을 적는다
        PANEL.submit("잠김", _flow_locked, title, now, _control_args(d), action, fixed, opener)


def _open_who(d, detail, now):
    """열림 사건의 (방법, 디스코드 명령, «누가») — 디스코드로 연 것은 명령 이름만(누른 사람은 패널 워커가 찾는다). _lock 안에서 부른다."""
    method = OPEN_METHOD.get(detail, "확인 안 된 방법")
    action = fixed = None
    if detail == "REMOTE_VERIFIED_UNLOCK":
        action = "UNLOCK"
    elif method == "지문인식":
        # «지문 · @이름» — 금고는 슬롯 번호만 알린다, 이름은 사용자 원장에서 붙인다
        fp = d.last_fp
        fixed = _slot_who(int(fp[0])) if fp and now - fp[1] <= FP_MATCH_KEEP_SEC else "지문 번호 모름"
    elif method == "비밀번호":
        # «비밀번호 · @이름» — 금고는 칸 번호(PIN_MATCH)만 알린다, 이름은 원장 pw 에서 붙인다
        pin = d.last_pin
        fixed = _pin_who(int(pin[0])) if pin and now - pin[1] <= FP_MATCH_KEEP_SEC else "금고 앞"
    elif method == TEMP_PIN_NAME:
        # «@발급한 사람의 10분 번호 (오후 6:29 발급)» — 누가 쳤는지는 금고가 모른다. 누가·언제 받은 번호인지는 서버가 알린다
        #   (사용자 2026-11-29 «몇분으로 발급했는지 인덱스나 구분자 같은게 있어야 하지 않을라나?» — 발급 카드와 맞춰 보게)
        t = d.last_temp
        fixed = _temp_ref(t[0]) if t and now - t[1] <= FP_MATCH_KEEP_SEC else "금고 앞"
    elif detail != "REMOTE_FORCE_PULL":
        fixed = "금고 앞"      # 시리얼은 누가 쳤는지 금고가 모른다
    return method, action, fixed


def _lock_text(d, prev, detail, now):
    """«잠김 · 문 닫힘» (+ «· 경보 멈춤»·«· 경보 잠금»·«· 디스코드 잠금») — 잠김 카드 제목과 묶음 카드 줄이 같이 쓴다. _lock 안에서 부른다.
    경보 뒤에 잠기면 소리만 멈추고 잠금은 남는다 — 디스코드 «잠금 해제» 로 풀면 «잠김 · 디스코드 잠금 해제» 카드가 온다."""
    head = f"잠김 · {LOCK_METHOD.get(detail, '기타')}"
    if prev == "FORCED_ENTRY_ALARM":
        return head + " · 경보 멈춤"
    if not d.alarm_lock or detail == "REMOTE_FORCE_SEAL":   # 디스코드 강제 잠금은 제목에 이미 들어 있다
        return head
    return head + (" · 디스코드 잠금" if d.alarm_lock_remote else " · 경보 잠금")


# ---------------------------------------------------------------------------
# 다시 붙을 때 밀려 온 사건 묶기 (사용자 2026-12-06 «이거 묶어서 네트워크 혹은 전원 연결 로 해서 핵심만 시간순서로 간추려서
#   나오게 개선하는게 좋을듯?» · «그냥 간결하게 로그 처럼 으로 하자»)
# 금고는 브로커에 안 붙은 동안 사건을 칸 8개에 모았다가, 다시 붙으면 «queued: true» 를 붙여 차례로 보내고 끝에 RECONNECT_SYNC 를
#   보낸다(펌웨어 flushPendingAndSync). 예전에는 받은 차례대로 카드를 따로 냈고 시각도 «받은 시각» 이었다 — 12-06 13:18 에 지문으로
#   열고 13:19 에 잠긴 것이 13:21:59~13:22:11 에 카드 일곱 장(다시 연결됨·열림·⏳ 열림·문 열림·닫는 중·잠김·전원 돌아옴)으로 나왔다.
# 이제 이 노드가 알릴 몫이면 기록 카드 한 장: 머리 = 📡 다시 연결됨(얼마나 끊겼나 · 어디) 또는 🔌 전원 돌아옴(비상 배터리),
#   아래 = 열림·잠김·강제 개방·덜 닫힘·전원 끊김만 «일어난 시각» 차례로. 문 열림·닫는 중 같은 중간 단계는 뺀다.
#   보관 칸이 넘쳐 열림 대기를 잃었으면 뒤따라 온 뚜껑 당김(DOOR_PULLED)으로 «열림 · 방법 유실» 줄을 채운다.
#   일어난 시각 = 사건에 금고 시각(ts)이 있으면 그것, 없으면 RECONNECT_SYNC 의 시각에서 uptime 차이만큼 거슬러 간 시각, 둘 다 없으면 받은 시각.
#   경보·덜 닫힘·배터리 교체 카드는 지금처럼 따로 바로 낸다(부르기가 걸린 알림이라 묶어서 늦추지 않는다). 웹훅 길은 그대로다.
BUNDLE_STATES = {"OPENING_WINDOW", "SOLENOID_ACTIVE", "OPEN", "CLOSING", "LOCKED"}
BUNDLE_PASS = {"REMOTE_REBOOT", "REMOTE_REBOOT_REFUSED", "REMOTE_FORCE_PULL_REFUSED", "STATUS_QUERY"}   # 묶지 않고 지금 길로


def _bundle_open(device, d, broker, why):
    """묶음을 연다(이미 열려 있으면 그것). _lock 안에서 부른다."""
    if d.bundle is None:
        d.bundle = {"opened": time.monotonic(), "broker": broker, "recovered": False, "gap": None, "power": None,
                    "items": [], "skipped": 0, "last_open": None, "locked": False}
        record("INFO", device, "다시 붙음 — 밀려 오는 사건을 카드 한 장으로 묶기 시작", why=why, broker=broker,
               wait=f"RECONNECT_SYNC 또는 {BUNDLE_WAIT_SEC}초")
    return d.bundle


def _bundle_add(device, d, broker, payload, text):
    """묶음에 한 줄 (시각은 낼 때 정한다). _lock 안에서 부른다."""
    b = _bundle_open(device, d, broker, f"밀린 사건 {payload.get('state')}")
    b["items"].append({"text": text, "ts": payload.get("ts"), "uptime": payload.get("uptime"), "arrived": time.time()})
    return b


def _bundle_take(device, d, prev, state, detail, broker, payload):
    """밀려 온 상태 사건을 묶음으로 받으면 True (그러면 카드를 따로 내지 않는다). _lock 안에서 부른다."""
    if state not in BUNDLE_STATES or detail in BUNDLE_PASS or (detail == "REMOTE_FORCE_PULL" and state == "LOCKED"):
        return False
    now = time.time()
    if state == prev and state != "LOCKED":
        _bundle_open(device, d, broker, f"밀린 사건 {state}")["skipped"] += 1
        return True
    if state == "OPENING_WINDOW":
        method, action, fixed = _open_who(d, detail, now)
        who = fixed if action is None else _actor_take(action)
        b = _bundle_add(device, d, broker, payload, f"열림 · {method}" + (f" · {who}" if who else ""))
        b["last_open"] = (who, len(b["items"]) - 1)
    elif state == "LOCKED":
        b = _bundle_add(device, d, broker, payload, _lock_text(d, prev, detail, now))
        b["last_open"], b["locked"] = None, True
    elif state == "SOLENOID_ACTIVE" and detail == "DOOR_PULLED" and prev != "OPENING_WINDOW" \
            and _bundle_open(device, d, broker, f"밀린 사건 {state}")["last_open"] is None:
        # 뚜껑 당김(DOOR_PULLED)은 열림 대기 중에만 난다 — 그런데 열림 대기를 못 받았다(금고 보관 칸이 넘쳐 맨 앞이 버려짐).
        #   12-06 16:14 실물: 열고 잠그고 강제 개방까지 10건 → dropped=2 로 열림 대기가 빠져 카드에 «열림» 줄이 없었다.
        #   어떻게 열었는지는 모르지만 열린 것은 맞으니 줄을 채운다. 시각 = 뚜껑을 당긴 때(열림 대기 몇 초 뒤).
        b = _bundle_add(device, d, broker, payload, "열림 · 방법 유실")
        b["last_open"] = (None, len(b["items"]) - 1)
        record("INFO", device, "밀린 사건 — 열림 대기를 못 받아 뚜껑 당김으로 «열림» 줄 채움", prev=prev,
               uptime=payload.get("uptime"), ts=payload.get("ts"))
    else:
        _bundle_open(device, d, broker, f"밀린 사건 {state}")["skipped"] += 1   # 문 열림·닫는 중 — 줄 없이 넘긴다
    return True


def _actor_take(action):
    """디스코드로 누른 사람(기다리지 않음 — 밀린 사건은 이미 늦었다). 없으면 None. _lock 안에서 부른다."""
    a = _actors.pop(action, None)
    if a and time.time() - a[2] <= ACTOR_KEEP_SEC:
        return f"<@{a[1]}>" if str(a[1]).isdigit() else a[0]
    return None


def _power_back_text(held, batt, volt):
    """«비상 배터리 27초 버팀 · 약 99% 남음 · 12V 입력 약 11.0V» — 전원 돌아옴 카드와 묶음 머리가 같이 쓴다."""
    parts = (f"비상 배터리 {_dur_ko(held)} 버팀" if held else None,
             f"약 {batt['left_pct']}% 남음" if batt else None,
             f"12V 입력 약 {volt:.1f}V" if volt is not None else None)
    return " · ".join(x for x in parts if x)


def _bundle_flush(device, d, why, sync=None):
    """묶음을 카드 한 장으로 낸다 (_lock 안에서 부른다). sync = RECONNECT_SYNC payload (없으면 시간 초과)."""
    b, d.bundle = d.bundle, None
    sync = sync or {}
    m = re.search(r"dropped=(\d+)", str(sync.get("detail", "")))
    dropped = int(m.group(1)) if m else 0
    if b is None:
        b = {"broker": d.active_broker, "recovered": False, "gap": None, "power": None, "items": [], "skipped": 0,
             "last_open": None, "locked": False}
    now = time.time()
    s_ts, s_up = sync.get("ts"), sync.get("uptime")
    ref = s_ts if isinstance(s_ts, (int, float)) and abs(now - s_ts) <= 30 else (now if sync else None)
    times, basis = [], []
    for it in b["items"]:
        if isinstance(it["ts"], (int, float)) and it["ts"] > 1700000000:
            times.append(it["ts"]); basis.append("금고 시각")
        elif ref is not None and isinstance(it["uptime"], (int, float)) and isinstance(s_up, (int, float)) \
                and 0 <= s_up - it["uptime"] <= 86400:
            times.append(ref - (s_up - it["uptime"])); basis.append("uptime 역산")
        else:
            times.append(it["arrived"]); basis.append("받은 시각")
    where = dp.BROKER_KO.get(b["broker"], b["broker"])
    net = " · ".join(x for x in (f"{_dur_ko(b['gap'])} 끊김" if b["recovered"] and b["gap"] is not None else None, where) if x)
    if b["power"]:   # 머리 = 전원 줄, 끊김을 알렸던 것이면 그 해소를 둘째 줄에 (12-06 실물 — 끊김 알림 뒤 전원까지 돌아옴)
        p = b["power"]
        title, label = "🔌 전원 돌아옴", "전원 돌아옴"
        head = [x for x in (_power_back_text(p["held"], p["batt"], p["volt"]), net if b["recovered"] else None) if x] or [net]
    else:
        title, label = "📡 다시 연결됨", "연결 회복"
        head = [net]
    lines = head + ([f"앞선 기록 {dropped}건 유실 · 보관 칸 넘침"] if dropped else []) \
        + [f"{dp.ts_short(t)}  {it['text']}" for t, it in zip(times, b["items"])]
    if not (b["recovered"] or b["power"] or b["items"] or dropped):
        record("INFO", device, "밀린 사건 묶음 — 보일 줄 없음, 카드 없이 조작 카드만", why=why, skipped=b["skipped"])
        if d.state not in PROGRESS_STATES:
            PANEL.submit("상태 확인 → 조작 카드 고침", PANEL.refresh_control, *_control_args(d))
        return
    lo = b["last_open"]
    last_open = (lo[0], times[lo[1]]) if lo else None
    # 해소를 폰으로도 — 전원 끊김을 «금고 사용자» 전체에 알렸으면 그 사람들을, 연결 끊김을 알렸으면(b["recovered"] 는
    #   누군가 끊김을 알렸을 때만 선다) 끊김 경고를 켜 둔 사람을 부른다. 아무도 안 불렀던 짧은 끊김은 지금처럼 무음
    if b["power"] and b["power"].get("alerted"):
        ping, push = _ping("alarm"), POWER_BACK_FIRST
    elif b["recovered"]:
        ping, push = _ping("warn"), RECOVERED_FIRST
    else:
        ping, push = None, ""
    PANEL.submit(label, _flow_bundle, title, "\n".join(lines), last_open, b["locked"], _control_args(d), ping, push)
    record("INFO", device, f"밀린 사건 묶음 → 기록 카드 한 장 «{title}»", why=why, broker=b["broker"],
           lines=len(b["items"]), skipped=b["skipped"], dropped=dropped, gap_sec=b["gap"],
           power=str(bool(b["power"])), time_basis=",".join(sorted(set(basis))) or None,
           sync_ts=s_ts, sync_uptime=s_up, ping=ping or "없음(끊김을 알리지 않았음)")


# ---------------------------------------------------------------------------
# 일회용 비밀번호 — 발급·만료·취소 기록 카드 (번호는 금고와 발급한 사람의 «나에게만» 카드에만 있다)
# ---------------------------------------------------------------------------
def on_temppin(payload):
    """서버가 알린 발급 정보 (retained) — 표식으로 기억해 둔다. 오래된 것은 2시간 뒤 버린다(가장 긴 번호가 1시간)."""
    tag = str(payload.get("tag") or "")
    if not tag.isdigit():
        return
    with _lock:
        now = time.time()
        for k in [k for k, v in _temp_meta.items() if now - float(v.get("at") or 0) > 7200]:
            del _temp_meta[k]
        _temp_meta[tag] = payload
    record("INFO", "-", "일회용 비밀번호 발급 정보 받음", tag=tag, user_id=payload.get("user_id"), min=payload.get("min"),
           server=payload.get("node"))


def _temp_issuer(tag):
    """그 표식을 발급한 사람 — 이름표 <@ID> (알림은 안 감). 모르면 None. _lock 안에서 부른다."""
    m = _temp_meta.get(str(tag)) or {}
    uid = str(m.get("user_id") or "")
    return f"<@{uid}>" if uid.isdigit() else (m.get("who") or None)


def _temp_ref(tag):
    """«@발급한 사람의 10분 번호 (오후 6:29 발급)» — 열림·만료·취소 카드가 어느 발급 카드의 번호인지 맞춰 보게.
    동시에 살아 있는 번호는 하나뿐이라 발급 시각·길이로 가려진다. _lock 안에서 부른다."""
    m = _temp_meta.get(str(tag)) or {}
    who = _temp_issuer(tag)
    span = TEMP_SPAN.get(str(m.get("min") or ""), "")
    ref = (f"{who}의 " if who else "") + (f"{span} 번호" if span else "번호")
    return ref + (f" ({dp.ts_short(m['at'])} 발급)" if m.get("at") else "")


def _temp_kv(detail):
    return dict(p.split("=", 1) for p in str(detail).split(",") if "=" in p)


def _flow_temp_record(title, line, color, state, control):
    """기록 카드 한 장 — 열려 있는 동안(진행 중 카드가 있을 때)에는 조작 카드를 다시 붙이지 않는다(잠기면 붙는다)."""
    PANEL.post_record(title, line, color)
    if state not in PROGRESS_STATES:
        PANEL.show_control(*control)


def _flow_temp_cancel(ref, now, state, control):
    """«🔑 … 취소» / «@누른 사람 · @발급한 사람의 10분 번호 (… 발급) · 시각» — 누른 사람은 서버의 ACTOR(PIN_CANCEL)로 받는다."""
    who = _actor_who("PIN_CANCEL", ACTOR_WAIT_SEC) or "누른 사람 모름"
    _flow_temp_record(f"🔑 {TEMP_PIN_NAME} 취소", f"{who} · {ref} · {dp.ts_short(now)}", dp.GRAY, state, control)


def _on_temp_pin(d, device, state, detail, broker, retained):
    """금고의 일회용 비밀번호 응답 (_lock 안에서 부른다). 서버는 이 기록 줄의 event·detail 로 «금고가 받았다» 를 확인한다."""
    kv = _temp_kv(detail)
    tag = kv.get("tag", "")
    record("WARN" if state == "PIN_TEMP_BAD" else "INFO", device, f"일회용 비밀번호 {state}", event=state, detail=detail,
           broker=broker, retained=retained)
    now = time.time()
    issuer = _temp_issuer(tag) or "발급한 사람 모름"
    mins = kv.get("min") or str((_temp_meta.get(tag) or {}).get("min") or "")
    span = TEMP_SPAN.get(mins, f"{mins}분" if mins else "")
    mine = not retained and broker == LOCAL_BROKER_NAME and PANEL is not None
    if state == "PIN_TEMP_SET":
        d.temp_live = {"tag": tag, "at": now, "min": mins}
        if mine:
            line = f"{issuer} · {dp.ts_short(now)}" + (" · 전 번호는 취소" if kv.get("replaced") == "1" else "")
            PANEL.submit("일회용 비밀번호 발급", _flow_temp_record, f"🔑 {TEMP_PIN_NAME} 발급 · {span}", line, dp.BLUE,
                         d.state, _control_args(d))
    elif state == "PIN_TEMP_USED":
        d.last_temp = (tag, now)          # 바로 뒤 열림(TEMP_PIN_VERIFIED) 카드가 발급한 사람을 적는다
        d.temp_live = None
    elif state == "PIN_TEMP_EXPIRED":
        d.temp_live = None
        if mine:
            PANEL.submit("일회용 비밀번호 만료", _flow_temp_record, f"🔑 {TEMP_PIN_NAME} 만료",
                         f"{_temp_ref(tag)} · 사용되지 않아 사라짐 · {dp.ts_short(now)}", dp.GRAY, d.state,
                         _control_args(d))
    elif state == "PIN_TEMP_CLEARED":
        d.temp_live = None
        if mine:
            PANEL.submit("일회용 비밀번호 취소", _flow_temp_cancel, _temp_ref(tag), now, d.state, _control_args(d))


def _temp_lost_on_boot(d, device, uptime, broker, retained):
    """금고가 다시 켜졌으면 RAM 에만 있던 일회용 비밀번호는 사라졌다 — 발급 뒤에 켜진 것이면 «만료» 카드 (_lock 안에서 부른다)."""
    live = d.temp_live
    if not live or not isinstance(uptime, (int, float)):
        return
    boot_at = time.time() - uptime
    if live["at"] >= boot_at - 5:          # 발급이 이번 부팅 뒤 — 그대로 살아 있다
        return
    d.temp_live = None
    record("INFO", device, "일회용 비밀번호 사라짐 — 발급 뒤 금고가 다시 켜짐", tag=live["tag"], uptime=uptime, broker=broker)
    if not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
        PANEL.submit("일회용 비밀번호 만료(다시 켜짐)", _flow_temp_record, f"🔑 {TEMP_PIN_NAME} 만료",
                     f"{_temp_ref(live['tag'])} · 금고가 다시 켜져 사라짐 · {dp.ts_short(time.time())}", dp.GRAY, d.state,
                     _control_args(d))


# ---------------------------------------------------------------------------
# 사용자 원장 — 지문 슬롯에 이름 붙이기 · 지문 카드 · 역할 감시
# ---------------------------------------------------------------------------
def lcd_name(name, handle):
    """LCD 1602 에 띄울 이름 — 서버 lcd_name 과 같은 규칙(0x20~0x7E, ':' 뺌, 16자, 비면 핸들). 고치면 두 서버도 같이."""
    def keep(s):
        s = "".join(ch for ch in str(s or "") if 0x20 <= ord(ch) <= 0x7E and ch != ":")
        return " ".join(s.split())[:16]
    return keep(name) or keep(handle) or "user"


def _slot_owner(slot):
    """슬롯 번호의 주인 원장 줄 (묶인 지문, 없으면 그 슬롯으로 등록 대기 중인 사람). 없으면 None. _lock 안에서 부른다."""
    for r in _users.values():
        if any(int(k.get("slot") or 0) == slot for k in r.get("fp") or []):
            return r
    for r in _users.values():
        if int((r.get("pending") or {}).get("slot") or 0) == slot:
            return r
    return None


def _mention(r):
    """원장 한 줄 → 카드의 «누가» = 디스코드 이름표 <@ID> (기록 카드는 allowed_mentions 를 비워 아무도 안 부른다). ID 가 없으면 «@이름»."""
    uid = str(r.get("id") or "")
    return f"<@{uid}>" if uid.isdigit() else f"@{r.get('name') or r.get('handle') or '?'}"


def _slot_who(slot):
    """카드에 적을 «누가» — 원장에 있으면 이름표, 없으면 «주인 없는 지문 N번». _lock 안에서 부른다."""
    r = _slot_owner(slot)
    if r:
        return _mention(r)
    return FINGER_NAMES.get(str(slot), f"주인 없는 지문 {slot}번")


def _pin_who(slot):
    """비번으로 연 «누가» — 0 = 로컬 관리자, 원장 pw 로 묶였으면 «@이름», 아니면 «주인 없는 비번 N번». _lock 안에서 부른다."""
    if slot == 0:
        return "로컬 관리자"
    for r in _users.values():
        if r.get("pw") and int(r["pw"]) == slot:
            return _mention(r)
    return f"주인 없는 비번 {slot}번"


def _flow_fp_limit(state, detail, now, control):
    """지문 틀린 횟수 카드 — 5·10회째 제한(FP_LOCKOUT «30s fails=5»), 15회째 봉인(FP_SEALED «fails=15»), 봉인 풀림(FP_UNSEALED <연 방법>).
    지문은 보조 인증이라 실패마다가 아니라 5회마다 알린다. 부르는 사람 = 경고를 켜 둔 사람."""
    fails = (re.search(r"fails=(\d+)", detail) or [None, "?"])[1]
    if state == "FP_LOCKOUT":
        secs = int((re.search(r"(\d+)s", detail) or [None, "0"])[1])
        span = f"{secs // 60}분" if secs >= 60 and secs % 60 == 0 else f"{secs}초"
        nxt = "10번째면 1분, 15번째면 지문 봉인" if fails == "5" else "15번째면 지문 봉인"
        _flow_alert(f"🖐 지문이 {fails}번 틀려 {span} 동안 지문 읽기를 멈췄어요.", f"🖐 지문 제한 {span}",
                    f"{dp.ts_short(now)} · {nxt}", dp.YELLOW, _ping("warn"), control, stop_why="지문 제한")
    elif state == "FP_SEALED":
        _flow_alert(f"🔒 지문이 {fails}번 틀려 지문으로는 안 열려요. 비밀번호나 디스코드로 열면 풀려요.", "🔒 지문 봉인",
                    f"{dp.ts_short(now)} · 열면 틀린 횟수도 0", dp.RED, _ping("warn"), control, stop_why="지문 봉인")
    else:
        how = OPEN_METHOD.get(detail, "다른 방법")
        _flow_record("🖐 지문 봉인 풀림", f"{how}{_ro(how)} 열어서 · {dp.ts_short(now)}", dp.GREEN, control)


# 키패드 제한 단계 — 펌웨어 src/keypad.cpp 의 pinLockoutFor·PIN_SEAL_AT 와 같은 값 (카드의 «다음 단계» 안내에만 쓴다)
PIN_LOCK_STEPS = ((5, "5분"), (10, "5분"), (15, "30분"), (20, "5분"), (25, "5분"))
PIN_SEAL_AT = 30


def _flow_pin_limit(state, detail, now, control):
    """키패드 틀린 횟수 카드 — 지문 카드(_flow_fp_limit)와 같은 꼴 (사용자 2026-12-13 «5분간 키패드가 잠겼다 … 같은 알림»).
    제한(PIN_LOCKOUT «300s fails=5»), 30회째 봉인(PIN_SEALED «fails=30»), 봉인 풀림(PIN_UNSEALED <연 방법> — 디스코드 원격 열기로만 풀린다).
    부르는 사람 = 경고를 켜 둔 사람."""
    fails = (re.search(r"fails=(\d+)", detail) or [None, "?"])[1]
    if state == "PIN_LOCKOUT":
        secs = int((re.search(r"(\d+)s", detail) or [None, "0"])[1])
        span = f"{secs // 60}분" if secs >= 60 and secs % 60 == 0 else f"{secs}초"
        n = int(fails) if fails.isdigit() else 0
        nxt = next((f"{k}번째면 {s}, " for k, s in PIN_LOCK_STEPS if k > n), "") + f"{PIN_SEAL_AT}번째면 키패드 봉인"
        _flow_alert(f"🔢 비밀번호가 {fails}번 틀려 {span} 동안 키패드 입력을 막았어요.", f"🔢 키패드 제한 {span}",
                    f"{dp.ts_short(now)} · {nxt}", dp.YELLOW, _ping("warn"), control, stop_why="키패드 제한")
    elif state == "PIN_SEALED":
        _flow_alert(f"🔒 비밀번호가 {fails}번 틀려 키패드로는 안 열려요. 디스코드로 열면 풀려요.", "🔒 키패드 봉인",
                    f"{dp.ts_short(now)} · 열면 틀린 횟수도 0", dp.RED, _ping("warn"), control, stop_why="키패드 봉인")
    else:
        how = OPEN_METHOD.get(detail, "다른 방법")
        _flow_record("🔢 키패드 봉인 풀림", f"{how}{_ro(how)} 열어서 · {dp.ts_short(now)}", dp.GREEN, control)


def _ro(word):
    """조사 «로/으로» — 받침이 없거나 ㄹ 받침이면 «로»."""
    ch = word[-1] if word else ""
    if not ("가" <= ch <= "힣"):
        return "로"
    jong = (ord(ch) - 0xAC00) % 28
    return "로" if jong in (0, 8) else "으로"


def _flow_fp_card(kind, slot, why, now, control):
    """지문 등록 완료 · 지문 거부 → 기록 카드 한 장 + 맨 아래 조작 카드 (패널 워커 안에서 돈다)."""
    with _lock:
        owner = _slot_owner(slot)
        who = _slot_who(slot)
    if kind == "enrolled":
        title = f"🖐 지문 등록 · {who}" if owner else "🖐 지문 등록 · 주인 없음"
        detail = f"{slot}번 · {dp.ts_short(now)}" + ("" if owner else " · 사용자 관리에서 사람에게 묶어 주세요")
        color = dp.BLUE
    else:
        reason = "사용 중지된 사람" if why == "OFF" else "계정에 안 묶임"
        title = "🚫 지문 거부"
        detail = f"{who} · {reason} · {dp.ts_short(now)}"
        color = dp.GRAY
    PANEL.post_record(title, detail, color)
    PANEL.show_control(*control)


def on_user(topic, raw):
    """서버·다른 리스너가 쓴 사용자 원장 한 줄 (빈 값 = 그 사람 지움)."""
    uid = topic.rsplit("/", 1)[-1]
    try:
        rec = json.loads(raw) if raw.strip() else None
    except ValueError:
        record("WARN", "-", "사용자 원장 형식 틀림 — 버림", user_id=uid, raw=raw[:80])
        return
    with _lock:
        if rec is None:
            _users.pop(uid, None)
        else:
            _users[uid] = rec


def _publish_user(uid, rec, why):
    """원장 한 줄을 두 브로커에 retained 로 (서버와 같은 토픽·같은 모양). 기록에는 판단 값(상태·등급)을 남긴다."""
    rec = dict(rec, id=uid, updated=int(time.time()))
    body = json.dumps(rec, ensure_ascii=False, sort_keys=True)
    with _lock:
        _users[uid] = rec
    sent = {}
    for name, c in CLIENTS.items():
        sent[name] = c.publish(f"safe/01/panel/users/{uid}", body, qos=1, retain=True).rc
    record("INFO", "-", f"사용자 원장 고침 — {why}", user_id=uid, state=rec.get("state"), grade=rec.get("grade"),
           off_why=rec.get("off_why"), publish=",".join(f"{k}:{v}" for k, v in sent.items()))


def _role_watch_once(people):
    """원장 사람마다 지금 디스코드 자격(서버 주인·관리자 권한 역할 → A, «금고 사용자» → U)을 본다 (패널 워커 안에서 돈다).
    자격이 없어지면 원장을 «꺼짐»(ROLE_LOST) 으로 → 금고가 붙은 노드 서버가 FP_OFF 와 표를 보낸다 · 채널에 «지우기 / 끈 채로
    두기» 카드. 돌아오면 다시 켠다. 디스코드가 404(서버 나감) 아닌 오류를 내면 그 사람은 건너뛴다 — 오류로 끄지 않는다."""
    g = _guild_roles()
    if not g.get("id") or not g.get("roles_at"):
        return                          # 역할 목록을 한 번도 못 읽었으면 아무도 판정하지 않는다
    for r in people:
        uid = str(r.get("id"))
        st, m = PANEL._req("GET", f"/guilds/{g['id']}/members/{uid}")
        if st == 404:
            grade, m, roles = None, None, set()
        elif st == 200 and isinstance(m, dict):
            roles = {str(x) for x in m.get("roles") or []}
            grade = "A" if (uid == g.get("owner") or roles & g["admin_roles"]) else ("U" if roles & g["user_roles"] else None)
        else:
            record("WARN", "-", "역할 감시 — 디스코드 응답이 이상해 이 사람은 건너뜀", user_id=uid, http=st)
            continue
        _member_roles[uid] = (time.time(), roles)        # _authorized 와 같은 기억
        new = dict(r)
        if m:
            u = m.get("user") or {}
            name = m.get("nick") or u.get("global_name") or u.get("username") or r.get("name")
            new.update(name=name, handle=u.get("username") or r.get("handle"), lcd=lcd_name(name, u.get("username")))
        who = _mention(dict(new, id=uid))
        slots = "·".join(str(k.get("slot")) for k in sorted(new.get("fp") or [], key=lambda k: int(k.get("slot") or 0)))
        now = time.time()
        if grade is None and r.get("state") == "active":
            new.update(state="off", off_why="ROLE_LOST", off_at=int(now))
            _publish_user(uid, new, "자격 없어짐(역할 빠짐·서버 나감) — 지문·비번 끔" + (" (서버 나감 404)" if st == 404 else ""))
            with _lock:
                control = _control_args(_dev(DEFAULT_TARGET_DSN))
            PANEL.post_gone(f"⚠️ {DISCORD_USER_ROLE_NAME} 역할이 빠져서 {who} 님의 지문과 비밀번호를 껐어요. 지울지 정해 주세요.",
                            f"⚠️ 사용 중지 · {who}", f"지문 {slots or '-'}번 · 비번 {new.get('pw') or '-'}번 · {dp.ts_short(now)}",
                            uid, _resolve_ping("warn"))
            PANEL.show_control(*control)
        elif grade and r.get("state") == "off" and r.get("off_why") == "ROLE_LOST":
            new.update(state="active", off_why=None, off_at=None, grade=grade, off_kept_by=None)
            _publish_user(uid, new, f"자격 돌아옴 — 지문·비번 다시 켬 (등급 {grade})")
            with _lock:
                control = _control_args(_dev(DEFAULT_TARGET_DSN))
            PANEL.post_record(f"▶ 사용 재개 · {who}", f"역할이 돌아왔어요 · {dp.ts_short(now)}", dp.GREEN)
            PANEL.show_control(*control)
        elif grade and grade != r.get("grade") and r.get("state") == "active":
            new["grade"] = grade
            _publish_user(uid, new, f"등급 바뀜 {r.get('grade')} → {grade}")
        elif new != r:
            _publish_user(uid, new, "디스코드 이름 바뀜 — LCD 이름 맞춤")


def role_watch():
    """ROLE_WATCH_SEC 마다 — 채널 카드를 맡은 노드일 때만 원장 사람의 자격을 본다 (판정은 패널 워커가 차례대로)."""
    while True:
        time.sleep(ROLE_WATCH_SEC)
        if PANEL is None:
            continue
        with _lock:
            mine = _panel_mine(_dev(DEFAULT_TARGET_DSN))
            people = [dict(r) for r in _users.values()
                      if r.get("state") == "active" or r.get("off_why") == "ROLE_LOST"]
        if mine and people:
            PANEL.submit("역할 감시", _role_watch_once, people)


def _panel_alert(d, kind, detail):
    """경보·경고·끊김 → 새 카드(사람 부름) + 맨 아래 조작 카드."""
    now = time.time()
    if kind == "FORCED":
        args = ("🚨 금고가 강제로 열렸어요. 바로 확인해 주세요.", "🚨 강제 개방 감지",
                f"{dp.ts_short(d.alarm_at or now)} · {ALARM_WHAT.get(detail, '경보')}", dp.RED, _ping("alarm"))
    elif kind == "AJAR":
        args = ("⚠️ 금고 문이 덜 닫혔어요. 잠금고리를 걸어 주세요.", "⚠️ 덜 닫힘",
                f"{dp.ts_short(now)} · 잠금고리 확인", dp.YELLOW, _ping("warn"))
    else:  # OFFLINE
        last = d.offline_broker or d.active_broker
        where = dp.BROKER_KO.get(last, last or "?")
        # 상대 노드가 응답이 없어 이 노드가 대신 알리는 경우 — 그쪽 서버도 끊겼다는 것을 같이 적는다 (원인이 금고 하나가 아님)
        also = f" · {where} 서버도 응답 없음" if d.took_over else ""
        args = ("📡 금고 연결이 끊겼어요. 전원이나 와이파이를 봐 주세요.", "📡 연결 끊김",
                f"{dp.ts_short(d.offline_epoch or now)}부터 · 마지막 경로 {where}{also}", dp.YELLOW, _ping("warn"))
    PANEL.submit(f"경보 {kind}", _flow_alert, *args, _control_args(d))


_last_server = {"node": None}   # 마지막으로 디스코드 버튼을 받은 서버 (sspi = 1순위, sscloud = 페일오버)


def _server_switch(node):
    """버튼을 받은 서버가 바뀌었으면 페일오버·복귀 카드 (_lock 안에서 부른다).
    워커는 1순위가 1.2초 안에 답하지 않을 때만 2순위로 보내므로 sscloud 가 받았다 = 서버 페일오버다."""
    if node not in ("sspi", "sscloud"):
        return
    prev = _last_server["node"]
    _last_server["node"] = node
    changed = (node == "sscloud" and prev != "sscloud") or (node == "sspi" and prev == "sscloud")
    if not changed:
        return
    d = _dev(DEFAULT_TARGET_DSN)
    mine = _panel_mine(d)
    record("INFO", DEFAULT_TARGET_DSN, f"서버 전환 {prev or '?'} → {node}", mine=str(mine))
    if mine:
        PANEL.submit("서버 전환", _flow_failover, "서버", prev or "sspi", node, _control_args(d))


def on_panel_note(broker, payload):
    """서버가 보낸 «누가 무엇을 눌렀는지»·«조작 카드 다시 띄우기»."""
    key = (payload.get("type"), payload.get("at"), payload.get("user_id"), payload.get("action"))
    with _lock:
        if key in _seen_notes:
            return
        _seen_notes.append(key)
        kind, who, uid = payload.get("type"), payload.get("who") or "?", payload.get("user_id")
        if kind == "OFFLINE_ALERT":      # 리스너끼리 — «금고 끊김을 알렸다» (서버 전환 판단과 무관)
            _on_offline_note(broker, payload)
            return
        _server_switch(payload.get("node"))
        if kind == "ACTOR":
            _actors[payload.get("action")] = (who, uid, time.time())
            record("INFO", DEFAULT_TARGET_DSN, f"디스코드 조작 {payload.get('action')}", who=who, user_id=uid,
                   via=broker, server=payload.get("node"))
        elif kind == "PANEL":
            d = _dev(DEFAULT_TARGET_DSN)
            mine = _panel_mine(d)
            record("INFO", DEFAULT_TARGET_DSN, "조작 카드 다시 띄우기 요청", who=who, user_id=uid, via=broker,
                   mine=str(mine), state=d.state)
            if mine and d.state not in PROGRESS_STATES:
                PANEL.submit("조작 카드 다시 띄움", PANEL.show_control, *_control_args(d))


def on_pref(topic, payload):
    uid = topic.rsplit("/", 1)[-1]
    with _lock:
        _prefs[uid] = {k: bool(payload.get(k, v)) for k, v in PREF_DEFAULT.items()}
        got = dict(_prefs[uid])
    record("INFO", "-", "알림 설정 받음", user_id=uid, **{k: str(v) for k, v in got.items()})


def on_status(broker, payload, retained):
    device = payload.get("device", "?")
    state = payload.get("state", "?")
    with _lock:
        d = _dev(device)
        if retained:
            # 구독 시작 때 받는 마지막 값 — 시작 값으로만 쓴다 (경보를 «올리는» 데는 안 쓴다)
            if state == "ONLINE":
                if d.online is None:
                    d.online, d.active_broker = True, broker
                elif d.online is False and d.offline_broker and d.offline_broker != broker and not d.offline_warned:
                    # 다른 브로커가 OFFLINE 을 냈어도, 이 브로커에는 금고가 ONLINE 으로 남아 있다
                    # (리스너가 막 다시 붙어 옛 OFFLINE 을 늦게 받은 경우 등) → 유예를 취소한다
                    d.online, d.active_broker = True, broker
                    d.offline_since, d.offline_broker = None, None
                    record("INFO", device, f"{broker} 의 retained ONLINE 으로 OFFLINE 유예 취소", broker=broker, retained=True)
                    return
            record("INFO", device, f"시작 값(retained) {state}", broker=broker, retained=True)
            return
        if state == "ONLINE":
            _mark_live(d, device, broker)
            record("INFO", device, "ONLINE", broker=broker)
        elif state == "OFFLINE":
            if d.active_broker and d.active_broker != broker:
                # 금고는 이미 다른 브로커에 있다 — 옛 브로커가 늦게 낸 LWT
                record("INFO", device, f"옛 브로커의 늦은 OFFLINE — 무시 (지금 브로커 {d.active_broker})", broker=broker)
                return
            d.online = False
            d.offline_since = time.monotonic()
            d.offline_epoch = time.time()
            d.offline_broker = broker
            d.offline_warned = False
            d.power_back_mono = None      # 전원 끊김 뒤 POWER_RESTORED 기다림은 다음 ONLINE 부터 다시 센다
            # 유언을 받았으니 «브로커를 잃어 소식 없음» 세기는 이 끊김으로 바뀐다 (대신 알리기 기다림도 새로)
            d.broker_lost_since, d.broker_lost_epoch, d.broker_lost_name = None, None, None
            d.await_peer_since, d.last_witness_at, d.last_witness_ok = None, None, None
            record("INFO", device, f"OFFLINE 수신 — {OFFLINE_GRACE_SEC}초 동안 다시 붙는지 지켜봄", broker=broker,
                   expected="전원 끊김(POWER_LOST) 뒤 — 끊김 경고는 묶음" if d.power_lost_at else None)
        else:
            record("INFO", device, f"알 수 없는 상태 메시지 {state}", broker=broker)


def _power_kv(detail):
    """«12V_LOST mv=312 batt_s=0» · «12V_BACK mv=2030 slept_s=192 batt_s=192» → (mV, 이번 비상 모드 초, 배터리 누적 초).
    없는 값은 None (batt_s 는 2026-11-28 펌웨어부터)."""
    mv = re.search(r"\bmv=(-?\d+)", str(detail))
    slept = re.search(r"\bslept_s=(\d+)", str(detail))
    batt = re.search(r"\bbatt_s=(\d+)", str(detail))
    return ((int(mv.group(1)) if mv else None), (int(slept.group(1)) if slept else None),
            (int(batt.group(1)) if batt else None))


def _volt(mv):
    """IO36 mV → 12V 줄 전압 (소수 한 자리). 모르면 None."""
    return round(mv * V12_DIVIDER / 1000.0, 1) if isinstance(mv, int) else None


def _on_power(d, device, state, detail, broker, retained, ts, payload=None):
    """12V 전원 이벤트 — 금고 상태(d.state)는 그대로 두고, 끊김 묶기를 걸거나 풀고, 카드를 낸다 (_lock 안에서 부른다)."""
    mv, slept, batt_s = _power_kv(detail)
    batt = _batt(batt_s)
    volt = _volt(mv)
    now = time.time()
    # 일어난 시각 — 금고 시각이 받은 시각과 30초 안이면 그것을, 아니면(시각 없음·늦게 옴) 받은 시각
    at = ts if isinstance(ts, (int, float)) and abs(now - ts) <= 30 else now
    vlog = f"{volt}V" if volt is not None else None
    if retained:
        record("INFO", device, f"retained {state} — 시작 값이라 묶기·카드 없음", detail=detail, broker=broker, retained=True)
        return
    if state == "POWER_LOST":
        d.power_lost_at, d.power_lost_mv, d.power_back_mono = at, mv, None
        record("WARN", device, "전원 끊김: POWER_LOST — 금고가 비상 배터리로 잠듦 · 이어지는 연결 끊김은 예상된 끊김으로 묶음",
               detail=detail, mv=mv, volt=vlog, broker=broker, state_kept=d.state, **_batt_log(batt))
        _power_notice(d, device, state, broker, volt, at, batt=batt, payload=payload)
        return
    lost_at = d.power_lost_at
    if slept:
        held, held_from = slept, "금고 slept_s"
    elif lost_at:
        held, held_from = int(now - lost_at), "리스너 계산(POWER_LOST 받은 뒤)"
    else:
        held, held_from = None, None
    d.power_lost_at = d.power_lost_mv = d.power_back_mono = None
    record("WARN" if batt and batt["replace"] else "INFO", device,
           "전원 돌아옴: POWER_RESTORED — 12V 끊김 해소 · 끊김 묶기 풂"
           + (f" · 배터리 교체 요청(남은 {batt['left_h']:.1f}시간 < 기준 {BATT_RESERVE_H:g}시간)" if batt and batt["replace"] else ""),
           detail=detail, mv=mv, volt=vlog, slept_s=slept, held_sec=held, held_from=held_from,
           lost_seen=str(bool(lost_at)), broker=broker, state_kept=d.state, **_batt_log(batt))
    _power_notice(d, device, state, broker, volt, at, held, batt=batt, payload=payload)


def _batt_log(batt):
    """기록 줄에 남길 배터리 추정과 그 근거 상수 (나중에 «왜 바꾸라 했나» 를 다시 계산할 수 있게)."""
    if not batt:
        return {"batt": "모름(batt_s 없음)"}
    return {"batt_s": batt["batt_s"], "batt_used_mah": batt["used_mah"], "batt_left_pct": batt["left_pct"],
            "batt_left_h": round(batt["left_h"], 1), "batt_replace": str(batt["replace"]),
            "batt_model": f"{BATT_MAH:g}mAh×{BATT_USABLE:g}@{BATT_AVG_MA:g}mA·기준{BATT_RESERVE_H:g}h"}


def _power_notice(d, device, kind, broker, volt, at, held=None, batt=None, payload=None):
    """전원 카드 — 이벤트가 온 브로커가 이 노드 것일 때만 (경보와 같은 규칙). 경보 쿨다운(alert_at)은 보지도 고치지도
    않는다 — 강제 개방 직후의 단전이 묻히지 않고, 전원 카드 때문에 뒤이은 경보가 묻히지도 않게. _lock 안에서 부른다."""
    if broker != LOCAL_BROKER_NAME:
        record("INFO", device, f"전원 카드({kind})는 다른 노드 담당 — 금고가 그쪽 브로커에 붙어 있음",
               broker=broker, local=LOCAL_BROKER_NAME)
        return
    vtxt = f"12V 입력 약 {volt:.1f}V" if volt is not None else None
    alerted = False
    if kind != "POWER_LOST":
        # 돌아옴(또는 교체 요청)이 이 끊김의 해소다 — 끊김을 사람을 불러 알렸으면 돌아옴도 부른다. 다음 끊김은 새로 센다
        alerted, d.power_alerted = d.power_alerted, False
    if PANEL is not None and (payload or {}).get("queued") and not (kind == "POWER_RESTORED" and batt and batt["replace"]):
        # 끊긴 동안 일어나 밀려 온 전원 사건 — 따로 카드를 내지 않고 다시 붙을 때의 묶음 카드에 (_bundle_flush).
        #   끊김은 이미 지난 일이라 부르지 않고 한 줄로, 돌아옴은 묶음 카드의 머리로. 배터리 교체 요청만 지금처럼 따로 바로 낸다
        if kind == "POWER_LOST":
            _bundle_add(device, d, broker, payload, "전원 끊김")
        else:
            _bundle_open(device, d, broker, "밀린 사건 POWER_RESTORED")["power"] = {"held": held, "batt": batt, "volt": volt,
                                                                                "alerted": alerted}
        record("INFO", device, f"전원 카드({kind}) — 밀려 온 사건이라 묶음 카드에 넣음", broker=broker, held_sec=held)
        return
    if PANEL is not None:
        if kind == "POWER_LOST":
            # 부르는 사람 = «금고 사용자» 역할 전체 (사용자 2026-11-28 «끊김은 전체 사용자로 해야 의도에 맞는듯?»)
            btxt = f"배터리로 {_hours_ko(batt['left_h'])} 버팀(추정)" if batt else None
            detail = " · ".join(x for x in (dp.ts_short(at), vtxt, btxt, "어댑터 확인") if x)
            PANEL.submit("전원 끊김", _flow_alert, "⚡ 금고 전원이 끊겼어요. 비상 배터리로 잠든 동안은 원격 조작이 안 돼요.",
                         "⚡ 전원 끊김", detail, dp.YELLOW, _ping("alarm"), _control_args(d), stop_why="전원 끊김으로 멈춤")
            d.power_alerted = True
        elif batt and batt["replace"]:
            # 비상 배터리라 남은 양으로 다음 정전을 못 버티면 «돌아옴» 대신 «바꿔 주세요» (켜 둔 사람을 부른다)
            parts = (f"이번에 {_dur_ko(held)} 버팀" if held else None,
                     f"약 {batt['left_pct']}% 남음(누적 약 {batt['used_mah']}mAh 씀 · 알카라인 추정)",
                     "새것으로 바꾼 뒤 관리자 메뉴 5번", dp.ts_short(at))
            PANEL.submit("배터리 교체 요청", _flow_alert, BATT_REPLACE_FIRST, "🔋 배터리 교체 필요",
                         " · ".join(x for x in parts if x), dp.YELLOW, _ping("warn"), _control_args(d),
                         stop_why="배터리 교체 요청")
        else:
            PANEL.submit("전원 돌아옴", _flow_record, "🔌 전원 돌아옴",
                         " · ".join(x for x in (_power_back_text(held, batt, volt), dp.ts_short(at)) if x), dp.GREEN,
                         _control_args(d), _ping("alarm") if alerted else None, POWER_BACK_FIRST if alerted else "")
        record("WARN" if kind == "POWER_LOST" or (batt and batt["replace"]) else "INFO", device,
               f"전원 카드({kind}) — 디스코드 채널 카드로 보냄", broker=broker, silent=DISCORD_SILENT, held_sec=held,
               ping="alarm" if kind == "POWER_LOST" or alerted else ("warn" if batt and batt["replace"] else None))
        return
    if not DISCORD_WEBHOOK_URL:
        record("INFO", device, f"전원 카드({kind}) — 디스코드 설정 없음, 기록만", broker=broker)
        return
    record("INFO", device, f"전원 카드({kind}) — 웹훅으로 보냄", broker=broker, held_sec=held)
    threading.Thread(target=_post_webhook, daemon=True,
                     args=(build_card(kind, device, broker, device_ts=at, volt=volt, held_sec=held, batt=batt),
                           device, kind)).start()


def _power_back_timeout(device, d):
    """전원 끊김 뒤 다시 붙었는데 POWER_RESTORED 가 안 옴 — 끊김 묶기를 풀고 «다시 연결됨» 으로 해소를 알린다 (_lock 안)."""
    gap = int(time.time() - d.power_lost_at)
    mine = d.active_broker == LOCAL_BROKER_NAME
    d.power_lost_at = d.power_lost_mv = d.power_back_mono = None
    d.power_alerted = False          # 배터리 확인 카드가 이 끊김의 해소 알림이다 (사람을 부른다)
    record("WARN", device, f"다시 붙은 지 {POWER_BACK_WAIT_SEC}초 동안 POWER_RESTORED 없음 — 끊김 묶기 풂 · 처음부터 다시 켜짐"
           " (비상 모드 기록이 지워짐 = 9V 도 끊겼을 수 있음) → 배터리 확인 카드", broker=d.active_broker, gap_sec=gap, mine=str(mine))
    if not mine:
        return
    if PANEL is not None:
        where = dp.BROKER_KO.get(d.active_broker, d.active_broker)
        PANEL.submit("배터리 확인", _flow_alert,
                     "🔋 비상 배터리가 다 닳았을 수 있어요. 새것으로 바꾸고 관리자 메뉴 5번을 눌러 주세요.",
                     "🔋 배터리 확인", f"전원 끊김 뒤 처음부터 다시 켜짐 · {_dur_ko(gap)} 만에 · {where}", dp.YELLOW,
                     _ping("warn"), _control_args(d), stop_why="배터리 확인")
    elif DISCORD_WEBHOOK_URL:
        threading.Thread(target=_post_webhook, daemon=True,
                         args=(build_card("RECOVERED", device, d.active_broker, gap_sec=gap), device, "RECOVERED")).start()


def on_device_log(broker, payload):
    """금고 시리얼 한 줄(LOG) — 파일에만. 금고 상태·실시간 판정·카드에는 아무 영향이 없다."""
    _serial_log.info(json.dumps({"time": now_kst().isoformat(timespec="seconds"), "node": NODE_NAME, "broker": broker,
                                 "device": payload.get("device", "?"), "uptime": payload.get("uptime"),
                                 "seq": payload.get("seq"), "line": str(payload.get("detail", ""))[:600]},
                                ensure_ascii=False))


def on_event(broker, payload, raw, retained):
    if payload.get("state") == "LOG":   # 금고 시리얼 기록 — 사건이 아니다 (맨 앞에서 거른다)
        on_device_log(broker, payload)
        return
    device = payload.get("device", "?")
    state = payload.get("state", "?")
    detail = payload.get("detail", "")
    with _lock:
        if raw in _recent_payloads:
            return
        _recent_payloads.append(raw)
        d = _dev(device)
        if not retained:
            _mark_live(d, device, broker)
        if state in POWER_EVENTS:
            _on_power(d, device, state, detail, broker, retained, payload.get("ts"), payload)
            return
        if state == "ALARM_LOCK":
            # 경보 잠금 켬·풂 — 펌웨어 alarmLockSet · detail «ON:<까닭>»(ILLEGAL_OPEN_ATTEMPT·RESTORED·SYNC 등) · «OFF:<까닭>»(REMOTE_…)
            on = str(detail).startswith("ON")
            remote = on and "REMOTE" in str(detail)   # ON:REMOTE_FORCE_SEAL · ON:REMOTE_RESTORED · ON:REMOTE_SYNC = 디스코드 강제 잠금
            was = d.alarm_lock and d.alarm_lock_remote == remote
            d.alarm_lock = on
            d.alarm_lock_remote = remote
            if str(detail) == "ON:REMOTE_FORCE_SEAL" and not retained:
                d.alarm_lock_at = time.time()
            elif not remote:
                d.alarm_lock_at = None
            record("WARN" if on else "INFO", device, "경보 잠금 " + ("켬" if on else "풂"), event=state, detail=detail,
                   broker=broker, retained=retained)
            # 다시 켜진 금고·다시 켜진 리스너 — 잠김인 채로 경보 잠금을 알게 됐으면 조작 카드를 그 자리에서 고친다
            #   (디스코드 강제 잠금은 바로 뒤에 «잠김» 사건이 와서 그쪽이 고친다 — 여기서 또 고치지 않는다)
            if (on and not was and d.state == "LOCKED" and str(detail) != "ON:REMOTE_FORCE_SEAL" and not retained
                    and broker == LOCAL_BROKER_NAME and PANEL is not None):
                PANEL.submit("경보 잠금 조작 카드", PANEL.refresh_control, *_control_args(d))
            return
        if str(state).startswith("PIN_TEMP_"):
            _on_temp_pin(d, device, state, str(detail), broker, retained)
            return
        if state in NON_STATE_EVENTS or str(state).startswith(("FP_", "PIN_")):
            # 지문 일치·불일치 같은 «일어난 일» — 금고 상태는 그대로 두고, 일치면 번호만 기억한다
            m = re.search(r"id=(\d+)", str(detail))
            if state == "FP_MATCH" and m:
                d.last_fp = (m.group(1), time.time())
            if state == "PIN_MATCH" and m:
                d.last_pin = (m.group(1), time.time())
            mine = not retained and broker == LOCAL_BROKER_NAME and PANEL is not None
            if state == "BATT_REPLACED":
                record("INFO", device, "새 9V 배터리로 바꿈 (금고 안 관리자 메뉴 5)", detail=detail, broker=broker,
                       retained=retained, batt_full_h=round(BATT_MAH * BATT_USABLE / BATT_AVG_MA, 1) if BATT_AVG_MA else None)
                if mine:
                    PANEL.submit("배터리 교체 기록", _flow_record, "🔋 비상 배터리 교체",
                                 f"금고 안 관리자 메뉴 · 새것 기준 {_hours_ko(BATT_MAH * BATT_USABLE / BATT_AVG_MA)} 버팀(추정)"
                                 f" · {dp.ts_short(time.time())}", dp.GREEN, _control_args(d))
                return
            # 서버는 «지문 이벤트 FP_» 로 시작하는 줄만 읽는다 — 비번 쪽(PIN_)은 «키패드 이벤트» 로 적는다
            record("WARN" if state in ("FP_LOCKOUT", "FP_SEALED", "PIN_LOCKOUT", "PIN_SEALED") else "INFO", device,
                   f"{'키패드' if str(state).startswith('PIN_') else '지문'} 이벤트 {state}",
                   event=state, detail=detail, broker=broker, retained=retained)   # event — 서버가 웹 관리 코드 카드를 고칠 때 이 칸으로 찾는다
            if mine and state in ("FP_LOCKOUT", "FP_SEALED", "FP_UNSEALED"):
                PANEL.submit(f"지문 카드 {state}", _flow_fp_limit, state, str(detail), time.time(), _control_args(d))
                return
            if mine and state in ("PIN_LOCKOUT", "PIN_SEALED", "PIN_UNSEALED"):
                PANEL.submit(f"키패드 카드 {state}", _flow_pin_limit, state, str(detail), time.time(), _control_args(d))
                return
            # 등록 완료·거부는 채널 기록 카드로 (쓰는 쪽은 다른 카드와 같은 규칙 — 금고가 붙은 브로커의 노드 하나)
            if m and not retained and broker == LOCAL_BROKER_NAME and PANEL is not None \
                    and state in ("FP_ENROLLED", "FP_DENIED"):
                why = (re.search(r"why=([A-Z]+)", str(detail)) or [None, None])[1]
                PANEL.submit(f"지문 카드 {state}", _flow_fp_card, "enrolled" if state == "FP_ENROLLED" else "denied",
                             int(m.group(1)), why, time.time(), _control_args(d))
            return
        prev = d.state
        d.state = state
        if str(detail).startswith("RECONNECT_SYNC"):
            _temp_lost_on_boot(d, device, payload.get("uptime"), broker, retained)
        common = dict(broker=broker, detail=detail, uptime=payload.get("uptime"),
                      device_ts=payload.get("ts"), queued=payload.get("queued", False))
        ts = payload.get("ts")
        if isinstance(ts, (int, float)) and time.time() - ts > 30:
            # 금고에서 일어난 지 30초 넘게 지나 도착함 — 이 줄의 시각은 «받은 시각» 이다
            common["late_sec"] = int(time.time() - ts)
        if detail in ("REMOTE_MQTT_FAILBACK", "REMOTE_MQTT_FAILBACK_REFUSED"):
            # 1순위로 되돌리기의 «받았다·거절» — 금고 상태는 그대로다. 기록만 하고 카드는 안 건드린다: 옮겨 붙으면 다음 ONLINE 이
            #   «브로커 전환» 흐름(_mark_live)으로 패널을 고친다. 경보·덜 닫힘 중이어도 경보 카드를 다시 띄우지 않게 여기서 가른다
            record("INFO", device, "1순위로 되돌리기 " + ("받음 — 금고가 끊었다 다시 붙음" if detail == "REMOTE_MQTT_FAILBACK"
                                                    else "거절 — 조건 안 맞음"), state=state, prev=prev, **common)
            return
        if detail in ("REMOTE_DEBUG_ON", "REMOTE_DEBUG_OFF"):
            # 디버그 모드 켬·끔의 «받았다» — 금고 상태는 그대로다. 경보·덜 닫힘 중에 눌러도 경보 카드를 다시 띄우지 않게 여기서 가른다
            record("INFO", device, "디버그 모드 " + ("켬" if detail == "REMOTE_DEBUG_ON" else "끔"), state=state, prev=prev, **common)
            if not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
                _panel_event(d, prev, state, detail)
            return
        if state == "FORCED_ENTRY_ALARM":
            d.alarm_lock = True   # 펌웨어도 경보와 함께 경보 잠금을 건다 (ALARM_LOCK ON 이 늦거나 빠져도 카드가 맞게)
            d.alarm_lock_remote = False
            if prev == "FORCED_ENTRY_ALARM":
                record("INFO", device, "강제 개방 경보 상태 지속", state=state, **common)
            elif detail == "ALARM_NOT_CLOSED":
                # 경보 → 닫는 중 → 닫힘 확인 안 됨 → 경보로 돌아감 (펌웨어 2026-11-30 · 사용자 «… 덜닫힘 판정이 아니라 그냥 강제개방으로
                #   회귀하는 그런 느낌으로 해달라고 정확하게 닫힐떄 까지»). 새 침입이 아니라 이어지는 경보라 경보 카드·부르기는 없이
                #   «🚪 닫는 중» 진행 카드를 멈추고 조작 카드만 «🚨 경보 중» 으로 — 감지 시각(alarm_at)은 처음 것 그대로
                if d.alarm_at is None:
                    d.alarm_at = time.time()
                record("WARN", device, "닫는 중에 닫힘 확인이 안 돼 강제 개방 경보로 돌아감 — 새 경보 카드 없음",
                       state=state, prev=prev, **common)
                if not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
                    PANEL.submit("경보로 돌아감", _flow_alarm_back, _control_args(d))
            else:
                d.alarm_at = ts if isinstance(ts, (int, float)) and not common.get("late_sec") else time.time()
                record("ALERT", device, "강제 개방 감지: FORCED_ENTRY_ALARM", state=state, **common)
                trigger_emergency_alert(device, state, detail, broker=broker, retained=retained, panel_kind="FORCED",
                                        card=build_card("FORCED", device, broker, detail, payload.get("ts"),
                                                        common.get("late_sec"), payload.get("queued", False)))
                if payload.get("queued") and not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
                    _bundle_add(device, d, broker, payload, "강제 개방 경보")   # 경보 카드는 위에서 바로 — 묶음엔 시각 순 한 줄
        elif state == "AJAR_WARNING":
            record("WARN", device, "덜 닫힘 경고: AJAR_WARNING", state=state, **common)
            trigger_emergency_alert(device, state, detail, level="WARN", broker=broker, retained=retained,
                                    panel_kind="AJAR",
                                    card=build_card("AJAR", device, broker, detail, payload.get("ts")))
            if payload.get("queued") and not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
                _bundle_add(device, d, broker, payload, "덜 닫힘 경고")
        else:
            record("INFO", device, f"상태 {state}", state=state, prev=prev, **common)
            # 경보·경고 말고 나머지 사건(열림·문 열림·잠김·상태 확인)은 채널 카드 흐름으로
            if not retained and broker == LOCAL_BROKER_NAME and PANEL is not None:
                if str(detail).startswith("RECONNECT_SYNC") and (d.bundle is not None or "dropped=" in str(detail)):
                    _bundle_flush(device, d, "RECONNECT_SYNC", payload)   # 밀린 사건 다 받음 — 묶음 카드 한 장(조작 카드도 같이)
                elif not (payload.get("queued") and _bundle_take(device, d, prev, state, detail, broker, payload)):
                    _panel_event(d, prev, state, detail)


def _publish_offline_note(device, d):
    """«이 노드가 금고 끊김을 디스코드로 알렸다» 를 두 브로커에 메모로 남긴다 (_lock 안에서 부른다).
    상대 노드는 이걸 보고, 금고가 자기 쪽으로 돌아오면 해소(다시 연결됨)를 알린다. 상대가 꺼져 있던 동안의 메모는
    브로커가 들고 있다가(QoS 1 · 지속 세션) 상대가 다시 붙으면 건넨다."""
    body = json.dumps({"type": "OFFLINE_ALERT", "from_node": NODE_NAME, "device": device,
                       "at": int(time.time() * 1000), "since": int(d.offline_epoch or time.time()),
                       "took_over": d.took_over}, ensure_ascii=False)
    sent = {}
    for name, c in CLIENTS.items():
        try:
            sent[name] = c.publish(TOPIC_PANEL_NOTE, body, qos=1).rc
        except Exception as e:
            sent[name] = f"{type(e).__name__}"
    record("INFO", device, "상대 노드에 «끊김을 알렸다» 메모", publish=",".join(f"{k}:{v}" for k, v in sent.items()),
           took_over=str(d.took_over))


def _announce_recovered(device, d, broker, gap):
    """«다시 연결됨» 을 이 노드가 알린다 (_lock 안에서 부른다)."""
    d.recovered_at = time.time()
    if PANEL is not None:
        PANEL.submit("연결 회복", _flow_recovered, gap, dp.BROKER_KO.get(broker, broker), _ping("warn"), _control_args(d))
    elif DISCORD_WEBHOOK_URL:
        threading.Thread(target=_post_webhook, daemon=True,
                         args=(build_card("RECOVERED", device, broker, gap_sec=gap), device, "RECOVERED")).start()


def _on_offline_note(broker, payload):
    """상대 노드가 보낸 «금고 끊김을 디스코드로 알렸다» 메모 (_lock 안에서 부른다)."""
    src, device = payload.get("from_node"), payload.get("device") or DEFAULT_TARGET_DSN
    if src == NODE_NAME:
        return                                    # 내가 보낸 메모가 두 브로커를 돌아 다시 온 것
    at, since = payload.get("at"), payload.get("since")
    if not isinstance(at, (int, float)) or time.time() - at / 1000.0 > NOTE_MAX_AGE_SEC:
        record("INFO", device, f"상대 노드({src})의 끊김 메모가 오래돼 버림", via=broker, at=at)
        return
    since = since if isinstance(since, (int, float)) else time.time()
    d = _dev(device)
    if d.online is True and d.last_seen and d.last_seen > since:
        # 그 끊김 뒤 금고가 이미 다시 보였다 — 금고가 이 노드에 붙어 있고 아직 아무도 해소를 안 알렸으면 지금 알린다
        if d.active_broker == LOCAL_BROKER_NAME and not (d.recovered_at and d.recovered_at >= since):
            gap = int(d.last_seen - since)
            record("INFO", device, f"상대 노드({src})가 알린 끊김이 이미 해소됨 — 금고가 이 노드에 붙어 있어 해소를 알림",
                   via=broker, gap_sec=gap, took_over=str(payload.get("took_over")))
            _announce_recovered(device, d, LOCAL_BROKER_NAME, gap)
        else:
            record("INFO", device, f"상대 노드({src})가 알린 끊김은 이미 해소됨 — 알리지 않음", via=broker,
                   active=d.active_broker, recovered_at=d.recovered_at)
        return
    d.peer_alert_since = since
    waited = int(time.monotonic() - d.await_peer_since) if d.await_peer_since else None
    d.await_peer_since = None                     # 상대가 알렸다 — 대신 알릴 필요 없음
    record("INFO", device, f"상대 노드({src})가 끊김을 알렸음 — 금고가 이 노드에 붙으면 해소를 이 노드가 알림",
           via=broker, took_over=str(payload.get("took_over")), waited_sec=waited)


def on_broker_lost(broker_name):
    """브로커 연결이 끊겼다. 금고가 그 브로커에 붙어 있었으면 그 브로커가 낼 유언(OFFLINE)을 못 받을 수 있으니
    따로 센다 — 유예 안에 금고가 어디서든 다시 보이면 취소, 아니면 offline_tick 이 알린다."""
    with _lock:
        for device, d in _devices.items():
            if d.online and d.active_broker == broker_name and d.broker_lost_since is None:
                d.broker_lost_since, d.broker_lost_epoch, d.broker_lost_name = time.monotonic(), time.time(), broker_name
                who = ("이 노드가 알림" if broker_name == LOCAL_BROKER_NAME
                       else f"{broker_name} 노드 생존을 확인해 죽었으면 이 노드가 대신 알림")
                record("INFO", device, f"금고가 붙어 있던 {broker_name} 브로커와 끊김 — {OFFLINE_GRACE_SEC}초 안에 "
                       f"금고가 다시 안 보이면 {who}", broker=broker_name)


def _peer_alive():
    """상대 노드 증인 — health 가 200 이면 산 것. (살았나, 사유) 를 돌려준다. _lock 밖에서 부른다."""
    try:
        req = urllib.request.Request(REMOTE_HEALTH_URL, headers={"User-Agent": DISCORD_UA})
        with urllib.request.urlopen(req, timeout=5) as res:
            return res.status == 200, f"http={res.status}"
    except urllib.error.HTTPError as e:
        return False, f"http={e.code}"
    except Exception as e:
        return False, f"{type(e).__name__}"


def _alert_offline_here(device, d, why, lost):
    """이 노드가 «연결 끊김» 을 디스코드로 알린다 (_lock 안에서 부른다). lost = 금고가 마지막에 붙어 있던 브로커."""
    if d.power_lost_at:
        d.offline_alert_sent = False
        record("INFO", device, f"끊김 경고 안 울림 — 전원 끊김(POWER_LOST)으로 잠듦, 예상된 끊김 · {why}", broker=lost)
        return
    d.active_broker = LOCAL_BROKER_NAME          # 카드를 이 노드가 맡는다 (_panel_mine · 경보 담당)
    record("WARN", device, f"금고 연결 끊김 — {why} → 이 노드가 알림", broker=lost,
           offline_sec=int(time.monotonic() - d.offline_since) if d.offline_since else None, took_over=str(d.took_over))
    d.offline_alert_sent = trigger_emergency_alert(
        device, "OFFLINE", why, level="WARN", broker=LOCAL_BROKER_NAME,
        panel_kind="OFFLINE", card=build_card("OFFLINE", device, lost))
    if d.offline_alert_sent:
        _publish_offline_note(device, d)


def _broker_lost_due(device, d):
    """금고가 붙어 있던 브로커와 끊긴 채 유예가 지났다 (_lock 안에서 부른다) — 금고를 «끊김» 으로 본다.
    내 브로커였으면 이 노드가 바로 알린다. 상대 브로커였으면 상대 노드의 «알렸다» 메모를 기다린다(안 오면 증인을 본다)."""
    lost, held = d.broker_lost_name, int(time.monotonic() - d.broker_lost_since)
    d.online = False
    d.offline_since, d.offline_epoch, d.offline_broker = d.broker_lost_since, d.broker_lost_epoch, lost
    d.broker_lost_since, d.broker_lost_epoch, d.broker_lost_name = None, None, None
    d.offline_warned = True
    if lost == LOCAL_BROKER_NAME:
        _alert_offline_here(device, d, f"이 노드의 {lost} 브로커와 끊긴 뒤 {held}초 동안 금고 소식 없음", lost)
        return
    d.await_peer_since = time.monotonic()
    record("INFO", device, f"{lost} 브로커와 끊긴 뒤 {held}초 동안 금고 소식 없음 — 알릴 차례는 {lost} 노드, "
           f"{PEER_NOTE_WAIT_SEC}초 동안 그 노드의 메모를 기다리고 안 오면 생존을 확인해 대신 알림", broker=lost)


def _await_peer_due(device, d, witness):
    """상대 노드 메모를 기다리다 증인을 봤다 (_lock 안에서 부른다)."""
    ok, why = witness
    d.last_witness_at = time.monotonic()
    waited = int(time.monotonic() - d.await_peer_since)
    if ok:
        if d.last_witness_ok is not True:
            record("INFO", device, f"상대 노드는 살아 있음 — 그쪽이 알릴 것으로 보고 기다림 ({waited}초째, "
                   f"{WITNESS_EVERY_SEC}초마다 다시 봄)", witness=f"{REMOTE_HEALTH_URL} {why}")
        d.last_witness_ok = True
        if waited >= AWAIT_PEER_MAX_SEC:
            record("WARN", device, f"{waited}초 동안 상대 메모도 금고도 없고 상대는 살아 있음 — 대신 알리기 그만 봄",
                   witness=f"{REMOTE_HEALTH_URL} {why}")
            d.await_peer_since = None
        return
    d.last_witness_ok = False
    d.await_peer_since = None
    d.took_over = True
    last = d.offline_broker or d.active_broker
    _alert_offline_here(device, d, f"금고 소식이 없고 {last} 노드도 응답 없음 (증인 {REMOTE_HEALTH_URL} {why}, "
                        f"상대 메모 {waited}초 기다림)", last)


def offline_tick():
    """offline_watch 의 한 번 (시험에서 바로 부른다)."""
    now = time.monotonic()
    witness_due = []
    with _lock:
        for device, d in _devices.items():
            if d.bundle is not None and now - d.bundle["opened"] >= BUNDLE_WAIT_SEC:
                _bundle_flush(device, d, f"RECONNECT_SYNC 가 {BUNDLE_WAIT_SEC}초 안에 안 옴")
            if d.online is True and d.power_back_mono and now - d.power_back_mono >= POWER_BACK_WAIT_SEC:
                _power_back_timeout(device, d)
            if d.online is False and d.offline_since and not d.offline_warned \
                    and now - d.offline_since >= OFFLINE_GRACE_SEC:
                d.offline_warned = True
                if d.power_lost_at:
                    # 전원 끊김 카드가 이 사건의 한 장이다 — 끊김 경고를 따로 울리지 않는다 (해소는 POWER_RESTORED 카드)
                    d.offline_alert_sent = False
                    record("INFO", device, f"끊김 경고 안 울림 — 전원 끊김(POWER_LOST)으로 잠듦, 예상된 끊김 "
                           f"({OFFLINE_GRACE_SEC}초 넘김)", broker=d.active_broker,
                           offline_sec=int(now - d.offline_since),
                           power_lost_sec=int(time.time() - d.power_lost_at), mv=d.power_lost_mv)
                    continue
                owner = d.active_broker or d.offline_broker or "sspi"   # 모르면 1순위가 맡는다 (_panel_mine 과 같은 규칙)
                if owner == LOCAL_BROKER_NAME:
                    _alert_offline_here(device, d, f"{OFFLINE_GRACE_SEC}초 동안 어느 브로커에서도 ONLINE 없음",
                                        d.offline_broker or owner)
                elif d.peer_alert_since is None:
                    # 금고가 상대 브로커에 붙어 있었다 — 상대 노드가 알릴 차례. 메모가 안 오면 상대도 끊긴 것일 수 있다
                    d.await_peer_since = now
                    record("INFO", device, f"금고 연결 끊김 — {OFFLINE_GRACE_SEC}초 동안 어느 브로커에서도 ONLINE 없음 · "
                           f"알릴 차례는 {owner} 노드, {PEER_NOTE_WAIT_SEC}초 동안 메모를 기다림", broker=owner)
            if d.online is True and d.broker_lost_since and now - d.broker_lost_since >= OFFLINE_GRACE_SEC:
                _broker_lost_due(device, d)
            if d.online is False and d.await_peer_since and d.peer_alert_since is None \
                    and now - d.await_peer_since >= PEER_NOTE_WAIT_SEC \
                    and (d.last_witness_at is None or now - d.last_witness_at >= WITNESS_EVERY_SEC):
                witness_due.append(device)
    for device in witness_due:
        witness = _peer_alive()           # 네트워크 호출이라 _lock 밖에서
        with _lock:
            d = _devices.get(device)
            if d and d.online is False and d.await_peer_since and d.peer_alert_since is None:
                _await_peer_due(device, d, witness)


def offline_watch():
    """OFFLINE 유예가 지났는지 1초마다 본다 (넘었을 때만 기록 — 평소에는 아무것도 안 남긴다).
    전원 끊김 뒤 다시 붙고 POWER_RESTORED 를 기다리는 것과, 금고가 붙어 있던 브로커를 잃은 뒤의 대신 알리기도 여기서 본다."""
    while True:
        time.sleep(1)
        try:
            offline_tick()
        except Exception as e:      # 한 번 실패로 감시가 멈추지 않게
            record("WARN", "-", "끊김 감시 한 번 실패", reason=f"{type(e).__name__}: {e}")


# ---------------------------------------------------------------------------
# 브로커 연결 (두 곳)
# ---------------------------------------------------------------------------
def make_client(broker_name, host, port, transport):
    client = paho_mqtt.Client(paho_mqtt.CallbackAPIVersion.VERSION2,
                              client_id=f"uplink-{NODE_NAME}-on-{broker_name}",
                              clean_session=False,      # 리스너가 잠깐 죽어도 QoS 1 이벤트를 브로커가 들고 있게
                              transport=transport)
    client.username_pw_set(MQTT_USER, MQTT_PASS)
    if transport == "websockets":
        client.tls_set()                       # 상대 도메인 인증서를 검증한다
        client.ws_set_options(path="/mqtt")
    client.reconnect_delay_set(min_delay=1, max_delay=30)

    def on_connect(c, userdata, flags, rc, props=None):
        if rc == 0:
            c.subscribe([(TOPIC_EVENT, 1), (TOPIC_STATUS, 1), (TOPIC_PANEL_NOTE, 1), (TOPIC_PANEL_PREFS, 1),
                         (TOPIC_USERS, 1), (TOPIC_PANEL_TEMPPIN, 1)])
            record("INFO", "-", f"브로커 연결됨 {broker_name}", host=host,
                   session_present=getattr(flags, "session_present", None))
        else:
            record("WARN", "-", f"브로커 연결 거부 {broker_name}", host=host, reason=str(rc))

    def on_disconnect(c, userdata, flags, rc, props=None):
        record("WARN", "-", f"브로커 연결 끊김 {broker_name} — 자동 재접속", host=host, reason=str(rc))
        on_broker_lost(broker_name)

    def on_message(c, userdata, msg):
        raw = msg.payload.decode("utf-8", "replace")
        if msg.topic.startswith("safe/01/panel/users/"):
            on_user(msg.topic, raw)          # 빈 값(사람 지움)도 받아야 해서 JSON 검사보다 먼저
            return
        try:
            payload = json.loads(raw)
        except Exception:
            record("WARN", "?", "JSON 이 아닌 메시지 — 버림", broker=broker_name, topic=msg.topic, raw=raw[:120])
            return
        if msg.topic == TOPIC_STATUS:
            on_status(broker_name, payload, msg.retain)
        elif msg.topic == TOPIC_PANEL_NOTE:
            on_panel_note(broker_name, payload)
        elif msg.topic.startswith("safe/01/panel/prefs/"):
            on_pref(msg.topic, payload)
        elif msg.topic == TOPIC_PANEL_TEMPPIN:
            on_temppin(payload)
        elif msg.topic == TOPIC_EVENT:
            on_event(broker_name, payload, raw, msg.retain)

    client.on_connect = on_connect
    client.on_disconnect = on_disconnect
    client.on_message = on_message
    client.connect_async(host, port, keepalive=30)
    client.loop_start()
    return client


def main():
    record("INFO", "-", "리스너 시작", node=NODE_NAME, local=f"{LOCAL_BROKER_NAME}@{LOCAL_MQTT_HOST}:{LOCAL_MQTT_PORT}",
           remote=f"{REMOTE_BROKER_NAME}@wss://{REMOTE_WSS_HOST}/mqtt", grace_sec=OFFLINE_GRACE_SEC, log=EVENT_LOG,
           discord=(f"채널 카드 켜짐 ({'무음 시험' if DISCORD_SILENT else '알림 켬'}, 경보 멘션 = «{DISCORD_USER_ROLE_NAME}» 역할)"
                    if PANEL is not None else ("웹훅 설정됨" if DISCORD_WEBHOOK_URL else "웹훅 미설정 — 기록만")))
    CLIENTS[LOCAL_BROKER_NAME] = make_client(LOCAL_BROKER_NAME, LOCAL_MQTT_HOST, LOCAL_MQTT_PORT, "tcp")
    CLIENTS[REMOTE_BROKER_NAME] = make_client(REMOTE_BROKER_NAME, REMOTE_WSS_HOST, 443, "websockets")
    clients = list(CLIENTS.values())
    threading.Thread(target=offline_watch, daemon=True).start()
    threading.Thread(target=role_watch, name="role-watch", daemon=True).start()

    stop = threading.Event()

    def _stop(signum, frame):
        record("INFO", "-", f"리스너 종료 신호 {signal.Signals(signum).name}")
        stop.set()

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    stop.wait()
    for c in clients:
        c.disconnect()
        c.loop_stop()


if __name__ == "__main__":
    sys.exit(main())
