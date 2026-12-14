#!/usr/bin/env python3
"""
SSPI 스마트 금고 2순위 클라우드 핫스페어 제어 서버 (Secondary Cloud Node)
- 포트: 8000
- 역할:
  1. GET  /health       : 헬스체크 응답 (Cloudflare Gateway 타임아웃 감지용)
  2. POST /interactions : 디스코드 버튼·슬래시 — 서명 재확인·허용 사용자·정해 둔 명령(UNLOCK·SEAL·RELEASE·STATUS, 관리자만 REBOOT)만 발행
  3. POST /cmd          : 직접 제어 명령 수신 (JSON: {"action": "UNLOCK", ...})
- MQTT 브로커 연동: 내부 도커 네트워크 sscloud-mosquitto:1883 토픽 safe/cmd 발행
"""
import hashlib
import hmac
import http.server
import json
import os
import sys
import secrets
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timedelta, timezone
import paho.mqtt.client as paho_mqtt
import safe_link                  # 금고 ↔ 디코 서버 연결 규칙 (같은 폴더 · 두 서버 같은 파일)
import paho.mqtt.publish as publish

# .env 파일이 존재하면 환경변수로 자동 로드 (외부 패키지 없이 경량 처리)
_env_file = os.path.join(os.path.dirname(__file__), ".env")
if os.path.exists(_env_file):
    try:
        with open(_env_file, "r", encoding="utf-8") as _f:
            for _line in _f:
                _line = _line.strip()
                if _line and not _line.startswith("#") and "=" in _line:
                    _k, _v = _line.split("=", 1)
                    os.environ.setdefault(_k.strip(), _v.strip())
    except Exception as _e:
        print(f"[WARN] .env 로드 실패: {_e}")

PORT = int(os.environ.get("PORT", "8000"))
MQTT_HOST = os.environ.get("MQTT_HOST", "sscloud-mosquitto")
MQTT_PORT = int(os.environ.get("MQTT_PORT", "1883"))
TOPIC_CMD = "safe/cmd"
ALLOWED_ACTIONS = ("UNLOCK", "SEAL", "STATUS")
ROLE = os.environ.get("ROLE", "secondary-cloud")
NODE_NAME = os.environ.get("NODE_NAME", "racknerd-sscloud")
REMOTE_WSS_HOST = "sspi-mqtt.hwaserbit.kr"
REMOTE_PUBLISH_TIMEOUT = 8  # 이중 발행 한 번에 기다리는 상한(초)


def log(msg):
    """docker logs 에 바로 남도록 시각을 붙여 즉시 출력한다."""
    print(f"[{datetime.now().strftime('%Y-%m-%d %H:%M:%S')}] {msg}", flush=True)


def require_env(*names):
    """비밀값은 소스에 기본값을 두지 않고 .env(환경변수)에서만 읽는다. 없으면 바로 멈춘다."""
    for name in names:
        value = os.environ.get(name, "").strip()
        if value:
            return value
    raise SystemExit(f"[설정 오류] 환경변수 {names[0]} 가 없습니다 (.env 를 확인하세요)")


# 게이트웨이(워커) → 이 서버 전용 비밀 헤더
GATEWAY_SECRET = require_env("GATEWAY_SECRET")

# 브로커 인증용 백엔드 계정 정보 (방어선 1 - 클라우드 핫스페어 전용 계정)
MQTT_USER = os.environ.get("MQTT_USER", "sscloud_backend_server")
MQTT_PASS = require_env("MQTT_PASS")

# 페이로드 무결성 및 리플레이 공격 방어용 시스템 마스터 키 (KDF 파생 원본)
HMAC_MASTER_KEY = require_env("HMAC_MASTER_KEY", "HMAC_SECRET")

# 실물 ESP32 단말 하드웨어 eFuse 실측 식별 정보
DEFAULT_TARGET_MAC = os.environ.get("DEFAULT_TARGET_MAC", "b0:cb:d8:e2:dc:70")
DEFAULT_TARGET_DSN = os.environ.get("DEFAULT_TARGET_DSN", "SSPI-SAFE-E2DC70")

def derive_device_hmac_key(master_key: str, device_mac: str) -> str:
    """마스터 키와 금고 하드웨어 MAC 주소를 결합해 해당 금고만의 64자리 전용 서명키 도출 (KDF)"""
    seed = f"{master_key}:{device_mac.lower()}"
    return hashlib.sha256(seed.encode("utf-8")).hexdigest()

def create_signed_payload(cmd, source, extra=None, target_mac=None, target_dsn=None, timestamp=None, nonce=None):
    """타임스탬프, 8자리 논스, 동적 KDF 유도 서명을 결합해 무결성 패킷 생성.
    timestamp·nonce 는 보통 비워 둔다 — 일회용 비밀번호처럼 cmd 를 만들 때 미리 알아야 하는 명령만 넘긴다."""
    timestamp = int(time.time()) if timestamp is None else int(timestamp)
    nonce = nonce or secrets.token_hex(4)
    msg_to_sign = f"{cmd}:{timestamp}:{nonce}"

    mac = target_mac or DEFAULT_TARGET_MAC
    dsn = target_dsn or DEFAULT_TARGET_DSN

    # 타겟 단말의 MAC 주소에 결속된 고유 서명키 동적 유도
    device_hmac_key = derive_device_hmac_key(HMAC_MASTER_KEY, mac)
    sig = hmac.new(device_hmac_key.encode("utf-8"), msg_to_sign.encode("utf-8"), hashlib.sha256).hexdigest()
    
    payload = {
        "cmd": cmd,
        "device": dsn,
        "timestamp": timestamp,
        "nonce": nonce,
        "sig": sig,
        "source": source
    }
    if extra:
        payload.update(extra)
    return payload

def _new_mqtt_client(transport="tcp"):
    """paho-mqtt 1.x(클라우드 컨테이너)와 2.x(라즈베리파이) 양쪽에서 같은 코드로 클라이언트를 만든다."""
    if hasattr(paho_mqtt, "CallbackAPIVersion"):
        return paho_mqtt.Client(paho_mqtt.CallbackAPIVersion.VERSION2, transport=transport)
    return paho_mqtt.Client(transport=transport)


def _dual_publish_remote(topic, payload_str, retain=False):
    """같은 명령을 상대 노드 브로커에도 넣는다 — 금고가 어느 브로커에 붙어 있든 받게 하려는 것.

    예전에는 인증서 검증을 끈 채 0.5초 뒤 결과를 보지 않고 끝내서,
    상대 브로커가 로그인을 거부해도 아무 기록이 남지 않았다(2026-11-15 실측).
    지금은 접속 응답(connack)과 PUBACK(QoS 1)까지 확인하고 성공·실패를 모두 남긴다.
    """
    started = time.time()
    result = {"connack": None}
    connected = threading.Event()
    client = _new_mqtt_client("websockets")
    mid = None
    try:
        client.tls_set()  # 시스템 루트 인증서로 상대 도메인 인증서를 검증한다
        client.ws_set_options(path="/mqtt")
        client.username_pw_set(MQTT_USER, MQTT_PASS)

        def on_connect(c, userdata, flags, rc, *args):
            result["connack"] = getattr(rc, "value", rc)
            connected.set()

        client.on_connect = on_connect
        client.connect(REMOTE_WSS_HOST, 443, keepalive=10)
        client.loop_start()
        if not connected.wait(REMOTE_PUBLISH_TIMEOUT):
            raise TimeoutError("접속 응답(connack) 없음")
        if result["connack"] != 0:
            raise ConnectionRefusedError(f"상대 브로커가 거부함 (connack={result['connack']})")
        info = client.publish(topic, payload_str, qos=1, retain=retain)
        mid = info.mid
        info.wait_for_publish(timeout=REMOTE_PUBLISH_TIMEOUT)
        if not info.is_published():
            raise TimeoutError("PUBACK 없음")
        log(f"[이중 발행] 성공 → {REMOTE_WSS_HOST} topic={topic} mid={mid} 걸린시간={time.time() - started:.2f}s")
        return True
    except Exception as e:
        log(f"[이중 발행] 실패 → {REMOTE_WSS_HOST} topic={topic} mid={mid} "
            f"이유={type(e).__name__}: {e} 걸린시간={time.time() - started:.2f}s")
        return False
    finally:
        try:
            client.disconnect()
        except Exception:
            pass
        client.loop_stop()

def publish_mqtt(topic, payload_str, retain=False):
    success = False
    try:
        publish.single(
            topic,
            payload=payload_str,
            hostname=MQTT_HOST,
            port=MQTT_PORT,
            auth={"username": MQTT_USER, "password": MQTT_PASS},
            keepalive=5,
            retain=retain
        )
        success = True
    except Exception as e:
        log(f"[로컬 발행] 실패 → {MQTT_HOST}:{MQTT_PORT} topic={topic} 이유={type(e).__name__}: {e}")

    # 상대 노드 브로커로도 백그라운드 발행 (워커의 2순위 응답 상한 1.2초를 넘기지 않으려고 기다리지 않는다)
    threading.Thread(target=_dual_publish_remote, args=(topic, payload_str, retain), daemon=True).start()
    return success

# 디스코드 결과 메시지의 «경로» 칸에 찍는 이 노드 이름, 디스코드로 낸 명령에 붙이는 값
NODE_LABEL = "sscloud"
PAYLOAD_EXTRA_BASE = {"failover_active": True}

# ---------------------------------------------------------------------------
# 디스코드 인터랙션 (/interactions) — 금고 채널 조작 카드의 버튼·슬래시
# ---------------------------------------------------------------------------
# 워커가 디스코드 서명(Ed25519)을 확인해 넘기지만, 게이트웨이 비밀값만 가진 쪽이 워커를 건너뛰고
# 여기로 바로 넣는 길도 막으려고 서명을 한 번 더 확인한다. 공개키가 없으면 /interactions 는 닫힌 채(503)다.
#
# 채널 카드를 그리는 것은 리스너(listener/discord_panel.py)다. 여기서는 받은 버튼을 확인해 금고에 명령을 보내고
# «누가 무엇을 눌렀는지» 를 백엔드 전용 토픽으로 리스너에 알린다(두 브로커에 같이 — 어느 노드 리스너가
# 채널을 맡든 받게). 누른 사람에게만 필요한 확인·설정·실패 안내는 «나에게만 보이는» 메시지로 하고,
# 조작 한 번에 메시지 하나 — 그 자리에서 고치고, 끝나면 지운다.
#
# ⚠ 워커는 1순위 응답을 1.2초까지만 기다리고 2순위로 넘긴다. 여기서 1.2초를 넘기면 같은 버튼이 두 서버에서
# 두 번 처리되므로, 응답은 늘 바로 돌려주고 금고 응답 기다리기·메시지 고치기는 뒤(스레드)에서 한다.
try:
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
except ImportError:  # 패키지가 없으면 디스코드만 닫고 /cmd 는 그대로 돈다
    Ed25519PublicKey = None
    InvalidSignature = Exception

DISCORD_PUBLIC_KEY = os.environ.get("DISCORD_PUBLIC_KEY", "").strip()
# 금고를 다룰 수 있는 사람 — ID 를 넣지 않는다 (사용자 2026-11-17 «막 id 넣어주고 그럴 필요 없이»)
#   관리자     = 그 채널에서 디스코드 «관리자» 권한이 있는 사람(서버 주인 포함) — 인터랙션의 member.permissions
#   금고 사용자 = 이름이 DISCORD_USER_ROLE_NAME 인 역할을 가진 사람 — 인터랙션의 member.roles 를 서버 역할 목록과 맞춘다
DISCORD_USER_ROLE_NAME = os.environ.get("DISCORD_USER_ROLE_NAME", "금고 사용자").strip()
DISCORD_BOT_TOKEN = os.environ.get("DISCORD_BOT_TOKEN", "").strip()   # 서버 역할 목록을 읽는 데만 쓴다
DISCORD_ADMINISTRATOR = 1 << 3
DISCORD_ROLE_REFRESH_SEC = 60   # 역할을 만들거나 이름을 바꾼 뒤 이 안에 반영된다
# 금고를 다룰 수 있는 디스코드 채널 ID (쉼표로 구분). 비어 있으면 모든 채널을 거부하고 누른 채널 ID 만 기록한다
DISCORD_ALLOWED_CHANNEL_IDS = {x.strip() for x in os.environ.get("DISCORD_ALLOWED_CHANNEL_IDS", "").split(",") if x.strip()}
DISCORD_TIMESTAMP_TOLERANCE_SEC = 300   # 워커와 같은 기준 — 가로챈 요청을 나중에 다시 보내는 것을 줄인다
DISCORD_REPLY_WAIT_SEC = 8              # 금고 응답(리스너 기록)을 기다리는 상한
DISCORD_API = os.environ.get("DISCORD_API_BASE", "https://discord.com/api/v10")
DISCORD_UA = "DiscordBot (https://safe.hwaserbit.kr, 1.0)"
# 같은 노드의 리스너가 남기는 한 줄 JSON — 명령을 보낸 뒤 금고가 실제로 바뀌었는지 여기서 확인한다
LISTENER_EVENT_LOG = os.environ.get(
    "LISTENER_EVENT_LOG", os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs", "sspi-events.jsonl"))

# 백엔드끼리만 쓰는 토픽 (금고는 읽지도 쓰지도 못한다 — ACL)
TOPIC_PANEL_NOTE = "safe/01/panel/note"          # 누가 무엇을 눌렀는지 → 채널을 맡은 리스너가 카드에 적는다
TOPIC_PANEL_PREFS = "safe/01/panel/prefs/{}"     # 사람별 알림 설정 (retained)
PREF_DEFAULT = {"warn": True, "activity": False}

# 받는 명령은 이 두 표에 있는 것뿐이다 (그 밖은 아무것도 발행하지 않는다)
# «봉인» 은 «잠금» 으로 바뀌었다(2026-11-17) — 명령을 다시 등록하기 전 옛 이름도 받는다
DISCORD_SLASH = {"금고": "PANEL", "열기": "UNLOCK", "잠금": "SEAL", "봉인": "SEAL", "상태": "STATUS",
                 "권한": "USER_ROLE_CMD", "연결": "LINK"}
DISCORD_BUTTONS = {"safe:unlock": "CONFIRM_UNLOCK", "safe:unlock_confirm": "UNLOCK", "safe:seal": "SEAL",
                   "safe:release": "RELEASE",   # 🔓 잠금 해제 — 조작 카드는 잠금이 걸려 있을 때만 단다 (사용자 2026-12-15)
                   "safe:status": "STATUS", "safe:settings": "SETTINGS", "safe:pref:warn": "PREF",
                   "safe:pref:activity": "PREF", "safe:pin": "PIN",
                   # 🔑 일회용 비밀번호 — «safe:pin:» 뒤 = 분(10·30·60), «safe:pin:cancel:» 뒤 = 그 번호의 표식(숫자 8자리)
                   "safe:pin:": "PIN_ISSUE", "safe:pin:cancel:": "PIN_CANCEL",
                   # ⚙️ 세부 설정 (관리자만) — 금고 재부팅: 세부 설정 → 재부팅 → 확인
                   "safe:adv": "ADV_SETTINGS", "safe:reboot": "CONFIRM_REBOOT", "safe:reboot_confirm": "REBOOT",
                   # ⚠ 임시 — 솔레노이드 강제 작동: 세부 설정 → 작동 → 확인 (뺄 때 «forcepull» 로 찾는다)
                   "safe:forcepull": "CONFIRM_FORCE_PULL", "safe:forcepull_confirm": "FORCE_PULL",
                   # 🧪 전체 디버그 모드 켜기·끄기 (관리자만 · 확인 없음 — 부품을 안 움직인다): 세부 설정 → 켜기 / 끄기
                   "safe:debug:on": "DEBUG_ON", "safe:debug:off": "DEBUG_OFF",
                   # 👥 사용자 관리 (관리자만) — 아래 «…:» 로 끝나는 이름은 뒤에 디스코드 숫자 ID 가 붙는다
                   "safe:users": "USER_LIST", "safe:users:back": "USER_LIST", "safe:users:pick": "USER_PICK",
                   "safe:fp:enroll:": "USER_ENROLL", "safe:fp:bind:": "USER_BIND", "safe:pw:bind:": "USER_PW_BIND",
                   "safe:role:add:": "USER_ROLE_ADD", "safe:role:rm:": "USER_ROLE_ASK",
                   "safe:role:rmok:": "USER_ROLE_RM",
                   "safe:gone:del:": "USER_GONE_DEL", "safe:gone:keep:": "USER_GONE_KEEP",
                   # 🌐 웹 관리 코드 (관리자만) — 받기 → 범위 고르기
                   "safe:webcode": "WEB_CODE_ASK", "safe:webcode:set": "WEB_CODE", "safe:webcode:all": "WEB_CODE"}
# 명령마다 금고가 보내는 응답 이벤트의 detail (펌웨어 handleRemoteCommand 와 같은 값)
EXPECTED_DETAIL = {"UNLOCK": "REMOTE_VERIFIED_UNLOCK", "SEAL": "REMOTE_FORCE_SEAL", "STATUS": "STATUS_QUERY",
                   "RELEASE": ("REMOTE_LOCK_RELEASE", "REMOTE_LOCK_RELEASE_REFUSED"),   # 걸린 잠금이 없으면 거절 응답
                   "REBOOT": ("REMOTE_REBOOT", "REMOTE_REBOOT_REFUSED"),   # 재부팅은 잠김일 때만 — 아니면 거절 응답
                   "FORCE_PULL": ("REMOTE_FORCE_PULL", "REMOTE_FORCE_PULL_REFUSED"),   # ⚠ 임시 — 잠김·열림 대기일 때만
                   "DEBUG_ON": "REMOTE_DEBUG_ON", "DEBUG_OFF": "REMOTE_DEBUG_OFF"}      # 디버그 모드 — 상태와 상관없이 받음
REBOOT_BACK_WAIT_SEC = 60      # 재부팅 뒤 금고가 다시 붙기(RECONNECT_SYNC)를 기다리는 상한
STATE_KO = {"LOCKED": "🔒 잠김", "OPENING_WINDOW": "⏳ 열림 · 곧 자동 잠금", "SOLENOID_ACTIVE": "🚪 문 열림",
            "OPEN": "🚪 문 열림", "CLOSING": "🚪 닫는 중", "AJAR_WARNING": "⚠️ 덜 닫힘", "FORCED_ENTRY_ALARM": "🚨 경보 중"}
BROKER_KO = {"sspi": "라즈베리파이", "sscloud": "클라우드"}
EPHEMERAL = 1 << 6
COMPONENTS_V2 = 1 << 15
NO_MENTIONS = {"parse": []}
# 인터랙션 응답 종류 (디스코드 공식): 메시지 · «생각 중» · 버튼 확인만 · 버튼 달린 메시지 고치기
R_MESSAGE, R_DEFER_MESSAGE, R_DEFER_UPDATE, R_UPDATE = 4, 5, 6, 7

_discord_lock = threading.Lock()
_seen_interactions = {}      # 인터랙션 id → 받은 시각 (같은 요청이 두 번 오면 한 번만 처리)
_used_confirm_messages = {}  # «열기» 확인 버튼이 달린 메시지 id → 누른 시각 (한 번만 쓰게)
_role_ids = {}               # 디스코드 서버 ID → «금고 사용자» 역할 ID 들 (역할 감시가 채운다 — 인터랙션 중엔 디스코드에 묻지 않는다)
_admin_role_ids = {}         # 디스코드 서버 ID → 관리자 권한이 있는 역할 ID 들 (사용자 관리의 자격 판정 — 같은 감시가 채운다)
_guild_owner = {}            # 디스코드 서버 ID → 서버 주인 ID
_role_state = {}             # 기록용 — 바뀔 때만 한 줄 남긴다
_prefs_cache = {}            # 사람별 알림 설정 — 로컬 브로커 retained 를 계속 받아 둔다(설정 카드를 바로 그리려고)


def discord_closed_reason():
    """디스코드 인터랙션을 열 수 없는 이유. 열 수 있으면 빈 문자열."""
    if Ed25519PublicKey is None:
        return "파이썬 cryptography 패키지 없음"
    if not DISCORD_PUBLIC_KEY:
        return "DISCORD_PUBLIC_KEY 미설정"
    try:
        Ed25519PublicKey.from_public_bytes(bytes.fromhex(DISCORD_PUBLIC_KEY))
    except Exception:
        return "DISCORD_PUBLIC_KEY 형식 틀림 (32바이트 16진수여야 함)"
    return ""


def verify_discord_signature(raw_bytes, signature, timestamp):
    """서명 대상 = X-Signature-Timestamp 값 + 본문 원문 (디스코드 공식 문서). 통과하면 빈 문자열, 아니면 이유."""
    if not signature or not timestamp:
        return "서명 헤더 없음"
    try:
        ts = float(timestamp)
    except ValueError:
        return "타임스탬프 형식 틀림"
    if abs(time.time() - ts) > DISCORD_TIMESTAMP_TOLERANCE_SEC:
        return "타임스탬프가 허용 범위 밖"
    try:
        key = Ed25519PublicKey.from_public_bytes(bytes.fromhex(DISCORD_PUBLIC_KEY))
        key.verify(bytes.fromhex(signature), timestamp.encode("utf-8") + raw_bytes)
    except (InvalidSignature, ValueError):
        return "서명 불일치"
    return ""


def _remember_once(table, key, keep_sec=900):
    """처음 보는 key 면 기록하고 True, 이미 본 것이면 False. 15분 지난 것은 지운다."""
    now = time.time()
    with _discord_lock:
        for k in [k for k, t in table.items() if now - t > keep_sec]:
            del table[k]
        if key in table:
            return False
        table[key] = now
        return True


# --- 나에게만 보이는 메시지 ----------------------------------------------------
def _eph(text, components=None):
    data = {"content": text, "flags": EPHEMERAL, "allowed_mentions": NO_MENTIONS}
    if components is not None:
        data["components"] = components
    return data


def _confirm_message():
    return _eph("원격으로 열까요? 15초 후 자동으로 잠겨요.", [{"type": 1, "components": [
        {"type": 2, "style": 1, "label": "열기", "emoji": {"name": "🔓"}, "custom_id": "safe:unlock_confirm"}]}])


def _settings_message(prefs, ephemeral=True, admin=False):
    """알림 설정 카드 — 줄마다 설명 + 오른쪽 켜짐/꺼짐 버튼. 경보는 늘 켜짐(끌 수 없음).
    관리자에게만 맨 아래 «👥 사용자 관리» 줄."""
    def row(title, sub, on, custom_id, locked=False):
        return {"type": 9, "components": [{"type": 10, "content": f"**{title}**\n-# {sub}"}],
                "accessory": {"type": 2, "style": 3 if on else 2, "label": "켜짐" if on else "꺼짐",
                              "custom_id": custom_id, "disabled": locked}}
    return {"flags": (EPHEMERAL if ephemeral else 0) | COMPONENTS_V2, "allowed_mentions": NO_MENTIONS, "components": [
        {"type": 17, "accent_color": 0x5865F2, "components": [
            {"type": 10, "content": "**🔔 알림 설정**\n-# 폰 알림 받을 항목 · 나에게만 보임"},
            {"type": 14, "divider": True, "spacing": 1},
            row("🚨 경보", "강제 개방 · 항상 받음", True, "safe:pref:alarm", locked=True),
            row("⚠️ 경고", "덜 닫힘·연결 끊김·지문 제한", prefs["warn"], "safe:pref:warn"),
            row("🔓 열림", "열릴 때마다 나를 부름", prefs["activity"], "safe:pref:activity")]
            + ([{"type": 14, "divider": True, "spacing": 1},
                {"type": 9, "components": [{"type": 10, "content": "**👥 사용자 관리**\n-# 관리자만 · 역할·지문 등록"}],
                 "accessory": {"type": 2, "style": 1, "label": "관리", "custom_id": "safe:users"}},
                {"type": 9, "components": [{"type": 10, "content": "**🌐 웹 관리 코드**\n-# 관리자만 · 웹 관리 화면 로그인용 6자리"}],
                 "accessory": {"type": 2, "style": 2, "label": "받기", "custom_id": "safe:webcode"}},
                {"type": 9, "components": [{"type": 10, "content": "**⚙️ 세부 설정**\n-# 관리자만 · 금고 재부팅 · 강제 작동 · 디버그 모드"}],
                 "accessory": {"type": 2, "style": 2, "label": "열기", "custom_id": "safe:adv"}}] if admin else [])}]}


def _adv_message(ephemeral=True):
    """⚙️ 세부 설정 카드 (관리자만 · 나에게만 보임) — 금고 재부팅 · ⚠ 임시 솔레노이드 강제 작동 · 🧪 디버그 모드.
    알림 설정 카드의 «열기» 로 그 카드를 제자리에서 바꿀 때는 ephemeral=False (고칠 때는 «나에게만» 플래그를 다시 주지 않는다)."""
    return {"flags": (EPHEMERAL if ephemeral else 0) | COMPONENTS_V2, "allowed_mentions": NO_MENTIONS, "components": [
        {"type": 17, "accent_color": 0x99AAB5, "components": [
            {"type": 10, "content": "**⚙️ 세부 설정**\n-# 관리자만 · 나에게만 보임"},
            {"type": 14, "divider": True, "spacing": 1},
            {"type": 9, "components": [{"type": 10, "content": "**🔁 금고 재부팅**\n-# 잠김일 때만 · 10초쯤 연결이 끊겨요"}],
             "accessory": {"type": 2, "style": 4, "label": "재부팅", "custom_id": "safe:reboot"}},
            # ⚠ 임시 — 솔레노이드 강제 작동 (사용자 2026-11-30 «임시로 디코에 강제 재부팅 밑에 강제 솔레노이드 작동 하는걸로 넣어둬줘»)
            {"type": 9, "components": [{"type": 10, "content": "**⚡ 솔레노이드 강제 작동 (임시)**\n"
                                                               "-# 뚜껑 스위치가 말을 안 들을 때만 · 잠김일 때만 · 걸쇠가 4초 풀려요"}],
             "accessory": {"type": 2, "style": 4, "label": "작동", "custom_id": "safe:forcepull"}},
            # 🧪 전체 디버그 모드 (사용자 2026-11-30 «디코에 강제 솔레노이드 구동 밑에 모드 켜고 끄고 하는 거 넣어주고»)
            #   켜면 금고가 값 묶음을 safe/01/debug 로 보내고 수집기가 시계열 DB 에 넣는다 — 펌웨어 include/debug_telemetry.h
            {"type": 10, "content": "**🧪 디버그 모드**\n-# 금고 값을 2초마다 서버 기록으로 보내요 · 재부팅해도 켜진 채예요"},
            {"type": 1, "components": [
                {"type": 2, "style": 1, "label": "켜기", "custom_id": "safe:debug:on"},
                {"type": 2, "style": 2, "label": "끄기", "custom_id": "safe:debug:off"}]}]}]}


def _reboot_confirm_message():
    return _eph("금고를 다시 켤까요? 잠김일 때만 되고, 10초쯤 연결이 끊겨요.", [{"type": 1, "components": [
        {"type": 2, "style": 4, "label": "다시 켜기", "emoji": {"name": "🔁"}, "custom_id": "safe:reboot_confirm"}]}])


def _forcepull_confirm_message():
    """⚠ 임시 — 솔레노이드 강제 작동 확인 (재부팅 확인과 같은 꼴)."""
    return _eph("뚜껑 스위치와 상관없이 솔레노이드를 4초 켜서 걸쇠를 풀어요. 잠김일 때만 돼요.", [{"type": 1, "components": [
        {"type": 2, "style": 4, "label": "지금 작동", "emoji": {"name": "⚡"}, "custom_id": "safe:forcepull_confirm"}]}])


# --- 사람별 알림 설정 (retained) -------------------------------------------------
def _pref_of(user_id):
    with _discord_lock:
        return dict(PREF_DEFAULT, **_prefs_cache.get(user_id, {}))


def _set_prefs(user_id, prefs):
    with _discord_lock:
        _prefs_cache[user_id] = dict(prefs)
    return publish_mqtt(TOPIC_PANEL_PREFS.format(user_id), json.dumps(prefs), retain=True)


def _discord_get(path):
    req = urllib.request.Request(f"{DISCORD_API}{path}",
                                 headers={"Authorization": f"Bot {DISCORD_BOT_TOKEN}", "User-Agent": DISCORD_UA})
    with urllib.request.urlopen(req, timeout=10) as res:
        return json.loads(res.read().decode("utf-8"))


def _note_role_state(key, text):
    """역할 감시의 상태 한 줄 — 같은 내용이면 다시 적지 않는다 (60초마다 같은 줄이 쌓이지 않게)."""
    if _role_state.get(key) != text:
        _role_state[key] = text
        log(f"[역할] {text}")


def _refresh_roles():
    """허용 채널이 속한 디스코드 서버마다 «금고 사용자» 역할 ID 를 읽어 둔다. 못 읽으면 이전 값을 그대로 쓴다."""
    for ch in sorted(DISCORD_ALLOWED_CHANNEL_IDS | LINKS.channels()):   # 연결된 금고 채널도
        try:
            gid = str(_role_state.get(f"guild:{ch}") or _discord_get(f"/channels/{ch}").get("guild_id") or "")
            _role_state[f"guild:{ch}"] = gid
            roles = _discord_get(f"/guilds/{gid}/roles")
            ids = {r["id"] for r in roles if r.get("name") == DISCORD_USER_ROLE_NAME}
            admin_ids = {r["id"] for r in roles if int(r.get("permissions") or 0) & DISCORD_ADMINISTRATOR}
            owner = str(_discord_get(f"/guilds/{gid}").get("owner_id") or "")
        except Exception as e:
            _note_role_state(f"err:{ch}", f"채널 {ch} 의 역할 목록을 못 읽음 — 이전 값 유지 ({type(e).__name__}: {e})")
            continue
        _role_state.pop(f"err:{ch}", None)
        with _discord_lock:
            _role_ids[gid] = ids
            _admin_role_ids[gid] = admin_ids
            _guild_owner[gid] = owner
        _note_role_state(f"ids:{gid}", f"«{DISCORD_USER_ROLE_NAME}» 역할 {len(ids)}개 (서버 {gid})"
                         + ("" if ids else " — 그 역할이 없어 관리자만 금고를 다룬다"))


def start_role_watch():
    """역할 목록을 60초마다 다시 읽는다 — 관리자가 역할을 만들거나 사람을 넣고 빼면 그대로 따라간다."""
    if not DISCORD_BOT_TOKEN:
        log("[역할] 봇 토큰(DISCORD_BOT_TOKEN)이 없어 역할을 못 읽는다 — 관리자만 금고를 다룬다")
        return

    def loop():
        while True:
            _refresh_roles()
            time.sleep(DISCORD_ROLE_REFRESH_SEC)
    threading.Thread(target=loop, name="role-watch", daemon=True).start()


def _grade(member, guild_id):
    """«관리자» / «금고 사용자» / None — 인터랙션에 같이 온 권한·역할만 본다(디스코드에 다시 묻지 않음)."""
    try:
        perms = int(member.get("permissions") or 0)
    except (TypeError, ValueError):
        perms = 0
    if perms & DISCORD_ADMINISTRATOR:
        return "관리자"
    with _discord_lock:
        ids = set(_role_ids.get(str(guild_id or ""), set()))
    if {str(r) for r in member.get("roles") or []} & ids:
        return "금고 사용자"
    return None


# --- 리스너에 알리기 ---------------------------------------------------------------
def _note(kind, user_id, who, **fields):
    """누가 무엇을 눌렀는지 — 채널 카드를 맡은 리스너가 기록 카드에 이름을 적는다."""
    body = dict(type=kind, at=round(time.time(), 3), node=NODE_LABEL, user_id=user_id, who=who, **fields)
    ok = publish_mqtt(TOPIC_PANEL_NOTE, json.dumps(body, ensure_ascii=False))
    log(f"[패널 알림] {kind} " + " ".join(f"{k}={v}" for k, v in fields.items()) + f" user_id={user_id} 발행={ok}")
    return ok


# --- 금고 응답 확인 · 메시지 고치기 -------------------------------------------------
def _log_size():
    try:
        return os.path.getsize(LISTENER_EVENT_LOG)
    except OSError:
        return 0


def _follow_log(start_offset, wait_sec, on_row):
    """리스너 기록(한 줄 JSON)을 start_offset 부터 따라가며 이 금고 줄마다 on_row(줄) 을 부른다.
    on_row 가 True 를 돌려주면 True, wait_sec 이 지나면 False."""
    offset = start_offset
    deadline = time.monotonic() + wait_sec
    while time.monotonic() < deadline:
        try:
            size = os.path.getsize(LISTENER_EVENT_LOG)
            if size < offset:      # 그사이 로그가 회전됐다 — 새 파일 처음부터 본다
                offset = 0
            if size > offset:
                with open(LISTENER_EVENT_LOG, "rb") as f:
                    f.seek(offset)
                    chunk = f.read()
                complete = chunk.rfind(b"\n") + 1     # 다 쓰인 줄까지만 읽는다
                offset += complete
                for line in chunk[:complete].splitlines():
                    try:
                        row = json.loads(line)
                    except ValueError:
                        continue
                    if row.get("device") == DEFAULT_TARGET_DSN and on_row(row):
                        return True
        except OSError:
            pass
        time.sleep(0.2)
    return False


def _wait_for_safe_reply(action, start_offset, sent_at):
    """리스너 기록에서 이 명령에 대한 금고 응답 이벤트를 찾는다. 찾으면 그 줄(dict), 없으면 None."""
    want, found = EXPECTED_DETAIL[action], []
    want = (want,) if isinstance(want, str) else want

    def on_row(row):
        if row.get("detail") in want:
            found.append(row)
            return True
        return False
    _follow_log(start_offset, DISCORD_REPLY_WAIT_SEC, on_row)
    return found[0] if found else None


def _webhook(method, app_id, token, suffix="/messages/@original", data=None):
    """인터랙션 토큰으로 응답 메시지를 고치거나 지우거나 덧붙인다 (토큰은 15분 유효)."""
    req = urllib.request.Request(
        f"{DISCORD_API}/webhooks/{app_id}/{token}{suffix}",
        data=json.dumps(data).encode("utf-8") if data is not None else None, method=method,
        headers={"Content-Type": "application/json", "User-Agent": DISCORD_UA})
    try:
        with urllib.request.urlopen(req, timeout=10) as res:
            return res.status, ""
    except urllib.error.HTTPError as e:
        return e.code, e.read()[:200].decode("utf-8", "replace")
    except Exception as e:
        return None, f"{type(e).__name__}: {e}"


def _delete_later(app_id, token, after_sec):
    time.sleep(after_sec)
    _webhook("DELETE", app_id, token)


def _after_command(app_id, token, mode, action, start_offset, sent_at, nonce):
    """금고 응답을 기다렸다가 누른 사람에게만 보이는 메시지를 정리한다. 채널 카드는 리스너가 고친다.
    mode: confirm(열기 확인 버튼) · card(조작 카드 버튼) · slash(슬래시 명령)."""
    row = _wait_for_safe_reply(action, start_offset, sent_at)
    took = time.time() - sent_at
    st, err = None, ""
    if row and mode == "reboot":
        _after_reboot(app_id, token, row, start_offset, sent_at, nonce)
        return
    if row and mode == "forcepull":   # ⚠ 임시 — 솔레노이드 강제 작동
        state = row.get("state", "?")
        if row.get("detail") == "REMOTE_FORCE_PULL":
            text, result = "⚡ 솔레노이드를 켰어요. 4초 동안 걸쇠가 풀려 있으니 지금 뚜껑을 당기세요.", "금고가 받음"
        else:
            text, result = f"잠김일 때만 돼요 (지금 {STATE_KO.get(state, state)}).", f"거절 — 금고 상태 {state}"
        st, err = _webhook("PATCH", app_id, token, data={"content": text, "components": [], "allowed_mentions": NO_MENTIONS})
        log(f"[인터랙션 결과] action=FORCE_PULL {result} broker={row.get('broker')} nonce={nonce} 걸린시간={took:.1f}s "
            f"디스코드={st}" + (f" 이유={err}" if err else ""))
        return
    if row and action == "RELEASE" and row.get("detail") == "REMOTE_LOCK_RELEASE_REFUSED":
        # 걸린 잠금이 없어 금고가 거절 — 채널 카드는 그대로 두고 누른 사람에게만 알린다
        st, err = _webhook("POST", app_id, token, suffix="", data=_eph("지금은 걸린 잠금이 없어요."))
        log(f"[인터랙션 결과] action=RELEASE 거절 — 걸린 잠금 없음 broker={row.get('broker')} nonce={nonce} 걸린시간={took:.1f}s "
            f"디스코드={st}" + (f" 이유={err}" if err else ""))
        return
    if row and mode == "debug":   # 🧪 디버그 모드 — 누른 사람에게만 결과 한 줄 (관리자 기능이라 채널 카드는 없음 — 리스너는 기록 줄만)
        on = row.get("detail") == "REMOTE_DEBUG_ON"
        text = ("🧪 디버그 모드를 켰어요. 금고 값이 2초마다 서버 기록에 쌓여요. 다 보면 끄기를 눌러 주세요." if on
                else "🧪 디버그 모드를 껐어요.")
        st, err = _webhook("PATCH", app_id, token, data={"content": text, "components": [], "allowed_mentions": NO_MENTIONS})
        log(f"[인터랙션 결과] action={action} 금고가 받음 broker={row.get('broker')} nonce={nonce} 걸린시간={took:.1f}s "
            f"디스코드={st}" + (f" 이유={err}" if err else ""))
        return
    if row:
        result = f"금고 응답 {row.get('state')} broker={row.get('broker')}"
        if mode == "confirm" or (mode == "slash" and action != "STATUS"):
            st, err = _webhook("DELETE", app_id, token)          # 할 일 끝 — 확인 창을 지운다
        elif mode == "slash":
            state = row.get("state", "?")
            st, err = _webhook("PATCH", app_id, token, data={
                "content": f"{STATE_KO.get(state, state)} · {BROKER_KO.get(row.get('broker'), row.get('broker'))} · "
                           f"{took:.1f}초", "allowed_mentions": NO_MENTIONS})
    else:
        result = f"금고 응답 없음 ({DISCORD_REPLY_WAIT_SEC}s)"
        text = f"금고가 {DISCORD_REPLY_WAIT_SEC}초 안에 답하지 않았어요. 전원과 연결을 확인해 주세요."
        if mode == "card":
            st, err = _webhook("POST", app_id, token, suffix="", data=_eph(text))
        else:
            st, err = _webhook("PATCH", app_id, token, data={"content": text, "components": [],
                                                             "allowed_mentions": NO_MENTIONS})
    log(f"[인터랙션 결과] action={action} mode={mode} nonce={nonce} {result} 걸린시간={took:.1f}s "
        f"디스코드={st}" + (f" 이유={err}" if err else ""))


def _after_reboot(app_id, token, row, start_offset, sent_at, nonce):
    """재부팅 응답을 받은 뒤 — 거절이면 이유를, 받았으면 다시 붙을 때까지 기다렸다 걸린 시간을 누른 사람에게만 보인다."""
    def say(text):
        return _webhook("PATCH", app_id, token, data={"content": text, "components": [], "allowed_mentions": NO_MENTIONS})
    if row.get("detail") != "REMOTE_REBOOT":
        state = row.get("state", "?")
        st, err = say(f"잠김일 때만 다시 켤 수 있어요 (지금 {STATE_KO.get(state, state)}).")
        log(f"[인터랙션 결과] action=REBOOT 거절 — 금고 상태 {state} nonce={nonce} 디스코드={st}" + (f" 이유={err}" if err else ""))
        return
    st, err = say("🔁 금고를 다시 켜는 중이에요. 10초쯤 뒤 다시 연결돼요.")
    log(f"[인터랙션 결과] action=REBOOT 금고가 받음 broker={row.get('broker')} nonce={nonce} 디스코드={st}"
        + (f" 이유={err}" if err else ""))
    back = []

    def on_row(r):
        if str(r.get("detail", "")).startswith("RECONNECT_SYNC"):
            back.append(r)
            return True
        return False
    _follow_log(start_offset, REBOOT_BACK_WAIT_SEC, on_row)
    took = time.time() - sent_at
    if back:
        st, err = say(f"🔁 다시 켰어요 · {took:.0f}초 만에 다시 연결됐어요 ({BROKER_KO.get(back[0].get('broker'), back[0].get('broker'))}).")
        result = f"다시 붙음 {took:.1f}s broker={back[0].get('broker')}"
    else:
        st, err = say(f"다시 켜라고 보냈는데 {REBOOT_BACK_WAIT_SEC}초 안에 다시 연결되지 않았어요. 전원과 와이파이를 봐 주세요.")
        result = f"다시 붙지 않음 ({REBOOT_BACK_WAIT_SEC}s)"
    log(f"[인터랙션 결과] action=REBOOT {result} nonce={nonce} 디스코드={st}" + (f" 이유={err}" if err else ""))


# ---------------------------------------------------------------------------
# 🔑 일회용 비밀번호 — 1회용 6자리 · 10분·30분·1시간 · 동시에 하나 (새로 받으면 전 번호는 금고가 지운다)
# ---------------------------------------------------------------------------
# 화면에 보이는 이름은 TEMP_PIN_NAME 하나에서 온다 (리스너 TEMP_PIN_NAME 과 같게). 코드·이벤트 이름(PIN_TEMP_…)은 그대로 둔다.
# 번호는 이 서버가 무작위로 만들어 누른 사람에게만 보이는 카드에만 띄운다. 서버 기록·MQTT·금고 시리얼 어디에도 원문을 남기지 않는다.
# 금고로는 기기 전용 키로 암호화해 보낸다 — 명령 서명 키와 같은 유도(SHA256(마스터:MAC)) 위에서 암호 전용 키를 한 번 더 갈라 낸다:
#   암호 키 = HMAC-SHA256(기기 키, TEMP_PIN_ENC_LABEL) · 키 흐름 = HMAC-SHA256(암호 키, "<timestamp>:<nonce>") 앞 6바이트
#   암호문 = 번호 6글자(ASCII) XOR 키 흐름 → 16진수 12자 (펌웨어 src/security.cpp tempPinDecrypt 와 같은 식).
#   timestamp·nonce 는 그 명령 자신의 것이고 금고는 같은 논스를 두 번 받지 않으므로 키 흐름이 겹치지 않는다.
#   서명이 암호문까지 덮어 바꿔치기도 안 된다. 해시만 보내는 안은 6자리(100만 가지)라 금방 풀려서 뺐다.
# 명령 꼴(서명 대상 안 — FP_CMD_MAX_LEN 안): PIN_TEMP_SET:<분>:<표식 8자리>:<암호문 12자> · PIN_TEMP_CLEAR:<표식>
# 금고 응답(전부 PIN_ 로 시작 — 리스너가 금고 상태로 읽지 않게): PIN_TEMP_SET «tag=,min=,replaced=» · PIN_TEMP_BAD «tag=,why=»
#   · PIN_TEMP_CLEARED «tag=» · PIN_TEMP_GONE «tag=» (그 표식이 지금 번호가 아님) · PIN_TEMP_USED «tag=» · PIN_TEMP_EXPIRED «tag=,min=»
# 채널 기록 카드(발급·열림·만료·취소)는 리스너가 금고 응답을 보고 쓴다. 발급한 사람은 아래 retained 토픽으로 알린다(번호는 없다).
# 번호 카드: 번호는 스포일러(눌러야 보임)로 싣고, 카드에는 10분까지만 둔다 — 30분·1시간 번호도 10분이 지나면 카드에서 번호를
#   지우고 «금고에서는 ○시까지 열린다» 만 남긴다 (사용자 2026-11-29 «표시는 10분 까지만 하고 이후에는 지워진다고 적어둬»
#   · «스포일러 넣는거 괜찮은듯함»). 디스코드가 «나에게만» 카드를 고치게 두는 것이 버튼을 누른 뒤 15분까지라(인터랙션 토큰)
#   번호가 그보다 오래 화면에 남지 않게 한 것이다. 그 안에서 번호가 쓰이거나·시간이 지나거나·새 번호로 바뀌면 그 이유를 적어 고친다.
TEMP_PIN_NAME = "일회용 비밀번호"   # 사용자 2026-11-29 «일회용으로해» (처음 이름 «임시 비밀번호»)
TEMP_PIN_MINUTES = {10: "10분", 30: "30분", 60: "1시간"}
TEMP_PIN_LEN = 6
TEMP_PIN_ENC_LABEL = "SSPI-TEMP-PIN-v1"
TEMP_PIN_CARD_EDIT_SEC = 14 * 60                 # 번호 카드를 지켜보는 상한 — 인터랙션 토큰 15분보다 조금 짧게
TEMP_PIN_SHOW_SEC = 10 * 60                      # 번호를 카드에 두는 시간 — 지나면 카드에서 번호를 지운다 (위 사용자 지시)
TOPIC_PANEL_TEMPPIN = "safe/01/panel/temppin"   # 마지막으로 발급한 번호의 표식·발급한 사람·분 (retained, 두 브로커)


def temp_pin_xor(data, timestamp, nonce, target_mac=None):
    """암호화와 복호화가 같은 식이다(XOR). data = 번호 6글자 bytes 또는 암호문 bytes."""
    dev_key = derive_device_hmac_key(HMAC_MASTER_KEY, target_mac or DEFAULT_TARGET_MAC)
    enc_key = hmac.new(dev_key.encode("utf-8"), TEMP_PIN_ENC_LABEL.encode("utf-8"), hashlib.sha256).digest()
    stream = hmac.new(enc_key, f"{timestamp}:{nonce}".encode("utf-8"), hashlib.sha256).digest()
    return bytes(a ^ b for a, b in zip(data, stream))


def _pin_card(title, sub, body=None, buttons=None, color=0x5865F2, ephemeral=True):
    """번호 카드 (나에게만 보임) — 같은 메시지를 그 자리에서 고쳐 «시간 고르기 → 보내는 중 → 번호 보기 → 사라짐» 으로 바꾼다.
    title 은 이름 뒤에 붙는 말(«· 10분» 등) — 앞의 «🔑 이름» 은 여기서 붙인다."""
    parts = [{"type": 10, "content": f"**🔑 {TEMP_PIN_NAME}{title}**\n-# {sub}"}]
    if body:
        parts += [{"type": 14, "divider": True, "spacing": 1}, {"type": 10, "content": body}]
    if buttons:
        parts.append({"type": 1, "components": buttons})
    return {"flags": (EPHEMERAL if ephemeral else 0) | COMPONENTS_V2, "allowed_mentions": NO_MENTIONS,
            "components": [{"type": 17, "accent_color": color, "components": parts}]}


def _pin_choose_message():
    buttons = [{"type": 2, "style": 2, "label": label, "custom_id": f"safe:pin:{m}"} for m, label in TEMP_PIN_MINUTES.items()]
    return _pin_card("", "나에게만 보임",
                     "쓸 시간을 고르세요. 한 번 열면 사라지고, 새로 받으면 전 번호로는 안 열려요.", buttons=buttons)


def _temp_pin_wait(start_offset, want, tag):
    """리스너 기록에서 이 표식의 금고 응답(PIN_TEMP_…)을 찾는다. 찾으면 (이벤트 이름, 줄), 없으면 (None, None)."""
    found = []

    def on_row(row):
        if row.get("event") in want and _kv(row.get("detail")).get("tag") == tag:
            found.append((row.get("event"), row))
            return True
        return False
    _follow_log(start_offset, DISCORD_REPLY_WAIT_SEC, on_row)
    return found[0] if found else (None, None)


def _send_temp_pin_cmd(cmd, timestamp=None, nonce=None):
    """번호 명령 한 건을 두 브로커로. 돌려주는 값 = 논스(못 보냈으면 None).
    cmd 에 암호문이 들어 있어 기록에는 cmd 를 남기지 않는다 — 부르는 쪽이 표식만 적는다."""
    if len(cmd) > FP_CMD_MAX_LEN:
        log(f"[일회용 비밀번호] 안 보냄 — 명령이 {FP_CMD_MAX_LEN}자를 넘음 ({len(cmd)}자)")
        return None
    payload = create_signed_payload(cmd, "discord", dict(PAYLOAD_EXTRA_BASE), timestamp=timestamp, nonce=nonce)
    return payload["nonce"] if publish_mqtt(TOPIC_CMD, json.dumps(payload, separators=(",", ":"))) else None


def _after_pin_issue(app_id, token, minutes, user_id, who, grade):
    """번호를 만들어 금고로 보내고, 금고가 받았다고 답하면 그때 누른 사람에게만 번호를 보인다 (뒤 스레드)."""
    issued_at = time.time()
    pin = "".join(secrets.choice("0123456789") for _ in range(TEMP_PIN_LEN))
    tag = f"{secrets.randbelow(10 ** 8):08d}"
    timestamp, nonce = int(time.time()), secrets.token_hex(4)
    cipher = temp_pin_xor(pin.encode("ascii"), timestamp, nonce).hex()
    # 발급한 사람을 명령보다 먼저 알린다 — 리스너가 금고 응답(PIN_TEMP_SET)을 받았을 때 «누가» 를 적을 수 있게 (번호는 없다)
    meta = {"tag": tag, "user_id": user_id, "who": who, "min": minutes, "at": int(time.time()), "node": NODE_LABEL}
    publish_mqtt(TOPIC_PANEL_TEMPPIN, json.dumps(meta, ensure_ascii=False), retain=True)
    start_offset = _log_size()   # 발행 «전» 위치부터 봐야 빠른 응답을 놓치지 않는다
    sent = _send_temp_pin_cmd(f"PIN_TEMP_SET:{minutes}:{tag}:{cipher}", timestamp, nonce)
    log(f"[일회용 비밀번호] 발급 보냄 tag={tag} {minutes}분 nonce={nonce} user_id={user_id} 이름={who} 등급={grade} "
        f"발행={bool(sent)}")
    ev, row = _temp_pin_wait(start_offset, ("PIN_TEMP_SET", "PIN_TEMP_BAD"), tag) if sent else (None, None)
    span = TEMP_PIN_MINUTES[minutes]
    if ev == "PIN_TEMP_SET":
        shown_at = int(time.time())
        until = shown_at + minutes * 60    # 금고는 받은 때부터 잰다 (millis)
        hide = ("" if minutes * 60 <= TEMP_PIN_SHOW_SEC else
                f"\n-# 번호는 <t:{shown_at + TEMP_PIN_SHOW_SEC}:t> 까지만 여기 보이고 그 뒤엔 지워져요")
        card = _pin_card(f" · {span}", "나에게만 보임",
                         f"# ||{pin}||\n번호를 눌러 보고, 금고 키패드에 숫자 6개를 치고 **#** 을 누르세요.\n"
                         f"-# <t:{until}:t> 까지 (<t:{until}:R>) · 한 번 열면 사라져요{hide}",
                         buttons=_pin_cancel_button(tag), color=0x57F287, ephemeral=False)
        result = f"금고가 받음 broker={row.get('broker')} 전번호지움={_kv(row.get('detail')).get('replaced', '?')}"
    else:
        if sent and ev is None:
            # 늦게라도 금고에 닿으면 아무도 모르는 번호가 남는다 — 그 표식만 지우라고 한 번 더 보낸다
            _send_temp_pin_cmd(f"PIN_TEMP_CLEAR:{tag}")
        why = ("명령을 보내지 못했어요. 잠시 후 다시 눌러 주세요." if not sent else
               "금고가 번호를 읽지 못했어요. 다시 받아 주세요." if ev == "PIN_TEMP_BAD" else
               f"금고가 {DISCORD_REPLY_WAIT_SEC}초 안에 답하지 않았어요. 전원과 연결을 확인해 주세요.")
        card = _pin_card(" · 못 만듦", why, color=0xED4245, ephemeral=False)
        result = ("발행 실패" if not sent else f"금고 거부 why={_kv(row.get('detail')).get('why')}" if ev
                  else f"금고 응답 없음 ({DISCORD_REPLY_WAIT_SEC}s) — 그 표식 지우기 보냄")
    pin = None   # 번호는 이 함수 밖으로 나가지 않는다 (카드 한 장에만)
    st, err = _webhook("PATCH", app_id, token, data=card)
    card = None
    log(f"[일회용 비밀번호] 발급 결과 tag={tag} {result} 디스코드={st}" + (f" 이유={err}" if err else ""))
    if ev == "PIN_TEMP_SET":
        _watch_pin_card(app_id, token, tag, minutes, until, start_offset, issued_at, shown_at)


def _pin_cancel_button(tag):
    return [{"type": 2, "style": 4, "label": "취소", "custom_id": f"safe:pin:cancel:{tag}"}]


def _pin_card_event(start_offset, tag, wait_sec):
    """번호 카드를 고칠 일 — 이 표식이 쓰임·지남·취소됨, 또는 다른 표식이 새로 발급됨(REPLACED). 없으면 None."""
    found = []

    def on_row(row):
        ev, kv = row.get("event"), _kv(row.get("detail"))
        if ev in ("PIN_TEMP_USED", "PIN_TEMP_EXPIRED", "PIN_TEMP_CLEARED") and kv.get("tag") == tag:
            found.append(ev)
            return True
        if ev == "PIN_TEMP_SET" and kv.get("tag") != tag:
            found.append("REPLACED")
            return True
        return False
    _follow_log(start_offset, max(0.0, wait_sec), on_row)
    return found[0] if found else None


def _watch_pin_card(app_id, token, tag, minutes, until, start_offset, issued_at, shown_at):
    """번호 카드를 띄운 뒤 (토큰이 사는 15분 안에서만):
    ① 번호가 쓰이거나·지나거나·새 번호로 바뀌면 번호를 지우고 그 이유를 적는다.
    ② 10분이 넘는 번호는 10분이 되면 번호만 지우고 «금고에서는 ○시까지» 와 [취소] 를 남긴다 — 그 뒤에도 ① 을 지켜본다.
    취소는 [취소] 버튼 쪽(_after_pin_cancel)이 카드를 고치므로 여기서는 지켜보기만 끝낸다."""
    span = TEMP_PIN_MINUTES[minutes]
    edit_end = issued_at + TEMP_PIN_CARD_EDIT_SEC
    hide_at = shown_at + TEMP_PIN_SHOW_SEC if minutes * 60 > TEMP_PIN_SHOW_SEC else None
    ev = _pin_card_event(start_offset, tag, (hide_at or edit_end) - time.time())
    if ev is None and hide_at:
        st, err = _webhook("PATCH", app_id, token, data=_pin_card(
            f" · {span}", "나에게만 보임",
            f"10분이 지나 번호는 화면에서 지웠어요.\n-# 금고에서는 <t:{until}:t> 까지 (<t:{until}:R>) 열려요 · 한 번 열면 사라져요",
            buttons=_pin_cancel_button(tag), color=0x57F287, ephemeral=False))
        log(f"[일회용 비밀번호] 번호 카드에서 번호 가림 tag={tag} 10분 지남 (번호는 금고에 그대로) 디스코드={st}"
            + (f" 이유={err}" if err else ""))
        ev = _pin_card_event(start_offset, tag, edit_end - time.time())
    now = f"<t:{int(time.time())}:t>"
    text = {"PIN_TEMP_USED": f"{now}에 사용되어 사라졌어요.",
            "PIN_TEMP_EXPIRED": f"{span} 동안 사용되지 않아 사라졌어요.",
            "REPLACED": "새 번호를 받아서 이 번호는 사라졌어요."}.get(ev)
    if not text:
        log(f"[일회용 비밀번호] 번호 카드 지켜보기 끝 tag={tag} 이유={'취소' if ev else '15분 지남 — 더는 못 고침'}")
        return
    st, err = _webhook("PATCH", app_id, token, data=_pin_card(f" · {span}", "나에게만 보임", text,
                                                              color=0x99AAB5, ephemeral=False))
    log(f"[일회용 비밀번호] 번호 카드에서 번호 지움 tag={tag} 이유={ev} 디스코드={st}" + (f" 이유={err}" if err else ""))


def _after_pin_cancel(app_id, token, tag, user_id, who, grade):
    """[취소] — 그 표식이 금고의 지금 번호일 때만 금고가 지운다 (남이 새로 받은 번호를 옛 카드로 지우지 못하게)."""
    start_offset = _log_size()
    _note("ACTOR", user_id, who, action="PIN_CANCEL", grade=grade)   # 명령보다 먼저 — 채널 «취소» 카드에 누른 사람을 적게
    sent = _send_temp_pin_cmd(f"PIN_TEMP_CLEAR:{tag}")
    ev, row = _temp_pin_wait(start_offset, ("PIN_TEMP_CLEARED", "PIN_TEMP_GONE"), tag) if sent else (None, None)
    if ev == "PIN_TEMP_CLEARED":
        card = _pin_card(" · 취소함", "이 번호로는 이제 안 열려요", color=0x99AAB5, ephemeral=False)
    elif ev == "PIN_TEMP_GONE":
        card = _pin_card(" · 이미 끝남", "이미 사용되었거나, 시간이 지났거나, 새 번호로 바뀌었어요",
                         color=0x99AAB5, ephemeral=False)
    else:
        card = _pin_card(" · 취소 못 함",
                         "명령을 보내지 못했어요" if not sent else f"금고가 {DISCORD_REPLY_WAIT_SEC}초 안에 답하지 않았어요",
                         buttons=[{"type": 2, "style": 4, "label": "다시 취소", "custom_id": f"safe:pin:cancel:{tag}"}],
                         color=0xED4245, ephemeral=False)
    st, err = _webhook("PATCH", app_id, token, data=card)
    log(f"[일회용 비밀번호] 취소 결과 tag={tag} 금고={ev or ('응답 없음' if sent else '발행 실패')} user_id={user_id} "
        f"디스코드={st}" + (f" 이유={err}" if err else ""))

def _component_action(custom_id):
    """버튼·선택 메뉴 이름 → (동작, 인자). 똑같은 이름이 먼저, 없으면 «…:» 로 끝나는 이름 + 숫자 ID."""
    if custom_id in DISCORD_BUTTONS:
        return DISCORD_BUTTONS[custom_id], ""
    for name, action in DISCORD_BUTTONS.items():
        rest = custom_id[len(name):]
        if name.endswith(":") and custom_id.startswith(name) and rest.isdigit():
            return action, rest
    return None, ""


def handle_discord_interaction(raw_bytes, headers):
    """돌려주는 값: (HTTP 상태 코드, 응답 JSON). 명령 발행은 허용 사용자·허용 채널·정해 둔 명령일 때만 한다."""
    closed = discord_closed_reason()
    if closed:
        log(f"[인터랙션 거부] 디스코드 연동 닫힘 — {closed}")
        return 503, {"error": "Discord interactions disabled", "message": closed}

    reason = verify_discord_signature(raw_bytes, headers.get("x-signature-ed25519", ""),
                                      headers.get("x-signature-timestamp", ""))
    if reason:
        log(f"[인터랙션 거부] 디스코드 서명 확인 실패 — {reason}")
        return 401, {"error": "invalid request signature"}

    try:
        inter = json.loads(raw_bytes.decode("utf-8"))
    except Exception:
        return 400, {"error": "Invalid JSON"}

    itype = inter.get("type")
    if itype == 1:
        return 200, {"type": 1}
    if not _remember_once(_seen_interactions, str(inter.get("id"))):
        log(f"[인터랙션 거부] 이미 처리한 인터랙션 id={inter.get('id')}")
        return 409, {"error": "duplicate interaction"}

    data = inter.get("data") or {}
    member = inter.get("member") or {}
    user = member.get("user") or inter.get("user") or {}
    user_id = str(user.get("id", ""))
    who = member.get("nick") or user.get("global_name") or user.get("username") or user_id
    channel_id = str(inter.get("channel_id") or (inter.get("channel") or {}).get("id") or "")
    app_id, token = inter.get("application_id"), inter.get("token")
    arg = ""
    if itype == 2:
        key = f"/{data.get('name')}"
        action = DISCORD_SLASH.get(data.get("name"))
    elif itype == 3:
        key = data.get("custom_id") or ""
        action, arg = _component_action(key)
    else:
        key, action = f"type={itype}", None

    if action is None:
        log(f"[인터랙션 거부] 정해 둔 명령이 아님 {key} user_id={user_id}")
        return 200, {"type": R_MESSAGE, "data": _eph("모르는 명령이라 실행하지 않았어요.")}
    if action == "LINK":                 # 아직 연결 전 — 허용 채널·역할을 보기 전에 처리한다
        return _link_interaction(inter, data, member, user_id, who, channel_id, app_id, token)
    if channel_id not in DISCORD_ALLOWED_CHANNEL_IDS and not LINKS.for_channel(channel_id):
        # 허용 채널을 채울 때 이 줄의 channel_id 를 쓴다 (user_id 도 같이 남겨 한 번 눌러 둘 다 얻는다)
        log(f"[인터랙션 거부] 허용 안 한 채널 channel_id={channel_id} user_id={user_id} 이름={who} 명령={key}")
        return 200, {"type": R_MESSAGE, "data": _eph("이 채널에서는 금고를 다룰 수 없어요.")}
    grade = _grade(member, inter.get("guild_id"))
    if grade is None:
        log(f"[인터랙션 거부] 관리자 권한·«{DISCORD_USER_ROLE_NAME}» 역할 없음 user_id={user_id} 이름={who} 명령={key} "
            f"역할={member.get('roles')} channel_id={channel_id}")
        return 200, {"type": R_MESSAGE, "data": _eph(
            f"이 금고를 다룰 권한이 없어요. **{DISCORD_USER_ROLE_NAME}** 역할이 필요하니 서버 관리자에게 부탁해 주세요.")}
    with _discord_lock:
        known = user_id in _prefs_cache
    if not known:
        # 처음 다룬 사람 — 기본 알림 설정을 남겨 리스너가 경고·열림 알림 대상으로 알게 한다 (응답을 늦추지 않게 따로)
        threading.Thread(target=_set_prefs, args=(user_id, dict(PREF_DEFAULT)), daemon=True).start()
        log(f"[등록] 처음 다룬 사람 — 기본 알림 설정 저장 user_id={user_id} 이름={who} 등급={grade}")

    if action in USER_ADMIN_ACTIONS:
        return handle_user_admin(action, arg, inter, grade, user_id, who)
    if action in ("WEB_CODE_ASK", "WEB_CODE"):
        return _web_code_interaction(action, key, grade, channel_id, user_id, who, app_id, token)
    if action == "PANEL":
        _note("PANEL", user_id, who)
        threading.Thread(target=_delete_later, args=(app_id, token, 6), daemon=True).start()
        return 200, {"type": R_MESSAGE, "data": _eph("조작 카드를 맨 아래에 다시 띄울게요.")}
    if action == "CONFIRM_UNLOCK":
        log(f"[인터랙션] 열기 확인 물음 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _confirm_message()}
    if action == "PIN":
        log(f"[일회용 비밀번호] 시간 고르기 열기 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _pin_choose_message()}
    if action == "PIN_ISSUE":
        minutes = int(arg) if arg.isdigit() else 0
        if minutes not in TEMP_PIN_MINUTES:
            log(f"[일회용 비밀번호] 거부 — 정해 둔 시간이 아님 {key} user_id={user_id}")
            return 200, {"type": R_MESSAGE, "data": _eph("정해 둔 시간(10분·30분·1시간)이 아니에요.")}
        msg_id = str((inter.get("message") or {}).get("id", ""))
        if not _remember_once(_used_confirm_messages, msg_id):    # 한 카드에서 두 번 눌러 번호가 둘 생기지 않게
            log(f"[일회용 비밀번호] 거부 — 이미 고른 카드 message_id={msg_id} user_id={user_id}")
            return 200, {"type": R_UPDATE, "data": _pin_card(
                "", "이미 고른 카드예요. 조작 카드에서 다시 발급을 눌러 주세요.", ephemeral=False)}
        # 응답은 바로 — 발행·금고 응답 기다리기는 뒤에서 (워커 1.2초 상한 · 위 «⚠ 워커는» 주석)
        threading.Thread(target=_after_pin_issue, daemon=True, args=(app_id, token, minutes, user_id, who, grade)).start()
        return 200, {"type": R_UPDATE, "data": _pin_card(
            f" · {TEMP_PIN_MINUTES[minutes]}", "금고에 보내는 중…", ephemeral=False)}
    if action == "PIN_CANCEL":
        log(f"[일회용 비밀번호] 취소 누름 tag={arg} user_id={user_id} 이름={who} 등급={grade}")
        threading.Thread(target=_after_pin_cancel, daemon=True, args=(app_id, token, arg, user_id, who, grade)).start()
        return 200, {"type": R_UPDATE, "data": _pin_card("", "취소하는 중…", ephemeral=False)}
    if action == "SETTINGS":
        log(f"[인터랙션] 알림 설정 열기 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _settings_message(_pref_of(user_id), admin=(grade == "관리자"))}
    if action == "PREF":
        name = key.rsplit(":", 1)[-1]
        prefs = _pref_of(user_id)
        prefs[name] = not prefs[name]
        ok = _set_prefs(user_id, prefs)
        log(f"[알림 설정] {name}={prefs[name]} user_id={user_id} 이름={who} 발행={ok}")
        # 버튼 달린 메시지를 그 자리에서 고친다 (고칠 때는 «나에게만» 플래그를 다시 주지 않는다)
        return 200, {"type": R_UPDATE, "data": _settings_message(prefs, ephemeral=False, admin=(grade == "관리자"))}
    if action in ("ADV_SETTINGS", "CONFIRM_REBOOT", "REBOOT", "CONFIRM_FORCE_PULL", "FORCE_PULL", "DEBUG_ON", "DEBUG_OFF") \
            and grade != "관리자":
        log(f"[세부 설정] 거부 — 관리자 아님 action={action} user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _eph("세부 설정은 디스코드 관리자 권한이 있는 사람만 쓸 수 있어요.")}
    if action == "ADV_SETTINGS":
        log(f"[세부 설정] 열기 user_id={user_id} 이름={who}")
        # 누른 알림 설정 카드를 그 자리에서 세부 설정으로 바꾼다 — 새 메시지를 띄우지 않는다 (사용자 2026-12-01 «발급하면 그 카드는
        #   사라져야 하는게 우리 기본 틀 아니야?» → «세부 설정까지 같은 틀» · 기준은 2026-11-17 H3 «누르면 … 카드만 남고»)
        return 200, {"type": R_UPDATE, "data": _adv_message(ephemeral=False)}
    if action == "CONFIRM_REBOOT":
        log(f"[세부 설정] 재부팅 확인 물음 user_id={user_id} 이름={who}")
        return 200, {"type": R_MESSAGE, "data": _reboot_confirm_message()}
    if action == "CONFIRM_FORCE_PULL":   # ⚠ 임시 — 솔레노이드 강제 작동
        log(f"[세부 설정] 강제 작동 확인 물음 user_id={user_id} 이름={who}")
        return 200, {"type": R_MESSAGE, "data": _forcepull_confirm_message()}

    mode = ("confirm" if key == "safe:unlock_confirm" else "reboot" if key == "safe:reboot_confirm"
            else "forcepull" if key == "safe:forcepull_confirm" else "debug" if key.startswith("safe:debug:")
            else ("slash" if itype == 2 else "card"))
    if mode in ("confirm", "reboot", "forcepull"):
        msg_id = str((inter.get("message") or {}).get("id", ""))
        if not _remember_once(_used_confirm_messages, msg_id):
            log(f"[인터랙션 거부] 이미 누른 확인 버튼 action={action} message_id={msg_id} user_id={user_id}")
            again = {"confirm": "다시 열려면 조작 카드에서 열기를", "reboot": "다시 켜려면 세부 설정에서 재부팅을",
                     "forcepull": "다시 하려면 세부 설정에서 강제 작동을"}[mode]
            return 200, {"type": R_UPDATE, "data": {"content": f"이미 누른 확인이에요. {again} 눌러 주세요.",
                                                    "components": [], "allowed_mentions": NO_MENTIONS}}

    start_offset = _log_size()   # 발행 «전» 위치부터 봐야 빠른 응답을 놓치지 않는다
    sent_at = time.time()
    _note("ACTOR", user_id, who, action=action, grade=grade)          # 명령보다 먼저 — 리스너가 이름을 먼저 받게
    payload = create_signed_payload(action, "discord", dict(PAYLOAD_EXTRA_BASE, discord_user=user_id), *_target_of(channel_id))
    log(f"[인터랙션] {key} → {action} mode={mode} nonce={payload['nonce']} user_id={user_id} 이름={who} 등급={grade}")
    if not publish_mqtt(TOPIC_CMD, json.dumps(payload)):
        fail = "명령을 보내지 못했어요. 잠시 후 다시 눌러 주세요."
        if mode in ("confirm", "reboot", "forcepull"):
            return 200, {"type": R_UPDATE, "data": {"content": fail, "components": [], "allowed_mentions": NO_MENTIONS}}
        return 200, {"type": R_MESSAGE, "data": _eph(fail)}
    threading.Thread(target=_after_command, daemon=True,
                     args=(app_id, token, mode, action, start_offset, sent_at, payload["nonce"])).start()
    if mode in ("confirm", "reboot", "forcepull"):
        sending = {"confirm": "🔓 여는 중…", "reboot": "🔁 다시 켜라고 보내는 중…", "forcepull": "⚡ 솔레노이드를 켜라고 보내는 중…"}[mode]
        return 200, {"type": R_UPDATE, "data": {"content": sending, "components": [], "allowed_mentions": NO_MENTIONS}}
    if mode == "card":
        return 200, {"type": R_DEFER_UPDATE}          # 카드는 리스너가 고친다 — 여기서는 받았다는 표시만
    return 200, {"type": R_DEFER_MESSAGE, "data": {"flags": EPHEMERAL}}


# ---------------------------------------------------------------------------
# 사용자 원장 · 지문 연동 — 서버↔금고 지문 메시지 규격
# ---------------------------------------------------------------------------
# 사람의 기준은 디스코드 숫자 ID 하나다. 원장 = ID → 이름·핸들·LCD 이름·등급·지문 슬롯, 두 브로커에 retained.
# 권한의 원본은 디스코드 역할이고 원장의 grade 는 그 사본이다(리스너가 60초마다 맞춘다).
# 금고는 슬롯 번호만 알린다 — 이름은 서버·리스너가 붙인다. 금고에 내려보내는 표 = 슬롯 → 등급·켜짐·ID·LCD 이름.
#
# 누가 무엇을 하나:
#   - 디스코드 «👥 사용자 관리»·/권한 을 받은 서버: 사람 고르기·지문 등록 시작·주인 없는 지문 묶기·역할 주기/빼기
#     → 원장을 두 브로커에 쓰고, 명령은 두 브로커로(금고가 어디 붙어 있든 받게 — 지금 UNLOCK 과 같다)
#   - 금고가 붙어 있는 브로커의 노드 서버(자기 브로커로 금고 신호가 오는 쪽): FP_SLOTS·FP_ENROLLED 등으로 원장·슬롯
#     목록을 맞추고, 원장이 금고 표와 다르면 표를 자기 브로커에만 보낸다 — 금고는 한 브로커에만 붙으므로 한 벌만 간다
#   - 리스너(채널 카드를 맡은 노드): 60초마다 원장 사람의 역할을 보고, 자격이 빠지면 원장을 «꺼짐» 으로 바꾸고 카드를 올린다
TOPIC_EVENT = "safe/01/event"
TOPIC_STATUS = "safe/01/status"
TOPIC_USERS = "safe/01/panel/users/{}"     # 사람별 원장 (retained, 두 브로커) — 빈 값 = 그 사람 지움
TOPIC_FPINV = "safe/01/panel/fpinv"        # 금고가 알린 지문 슬롯 목록 (retained, 두 브로커)
TOPIC_LINKS = "safe/01/panel/links/{}"     # 금고 ↔ 디코 서버·채널 (retained, 두 브로커) — 빈 값 = 그 연결 지움
TOPIC_PININV = "safe/01/panel/pininv"      # 금고가 알린 사용자 비번 칸 목록 (retained, 두 브로커) — 사람과 묶는 것은 원장의 pw
FP_CMD_GAP_SEC = 0.3          # 명령 사이 간격 — 금고 수신 큐가 4칸이다
FP_CMD_MAX_LEN = 72           # 서명 대상이 금고 버퍼 msgToSign[128] 에 들어가게
FP_CMD_MAX_BYTES = 511        # 금고가 받는 명령 JSON 한도
FP_ENROLL_PENDING_SEC = 120   # 원격 등록 대기 상한 = 관리자 인증 30초 + 등록 3단계 × 15초 + 여유
FP_PUSH_DEBOUNCE_SEC = 2      # 원장이 잇따라 바뀌면 마지막 것 뒤 2초에 표를 한 번만 보낸다
FP_PUSH_MAX_TRY = 3           # 같은 표를 보내도 금고 ver 가 안 맞을 때 다시 보내는 상한
FP_SYNC_MIN_GAP_SEC = 60      # 금고 표 ver 를 모를 때 FP_SYNC 를 이보다 자주 보내지 않는다
KST = timezone(timedelta(hours=9))
GRADE_KO = {"A": "관리자", "U": "금고 사용자"}
FP_FAIL_KO = {"NO_SENSOR": "지문 센서가 응답하지 않아요", "NOT_LOCKED": "금고가 잠긴 상태가 아니에요",
              "BUSY": "금고가 다른 등록을 하고 있어요", "BAD_SLOT": "슬롯 번호가 센서 용량 밖이에요",
              "SLOT_USED": "그 칸에 이미 지문이 있어요", "ADMIN_TIMEOUT": "30초 안에 관리자 인증이 없었어요",
              "IMAGE": "지문을 제대로 못 읽었어요", "MISMATCH": "두 번 댄 손가락이 달라요",
              "STORE": "센서에 저장하지 못했어요", "TIMEOUT": "손가락을 15초 안에 대지 않았어요",
              "FULL": "센서가 가득 찼어요"}
CARD_HEAD = "-# 🔐 Smart Safe · 금고 1호" + "⠀" * 18   # 리스너 카드 머리글과 같게 (listener/discord_panel.py HEAD)

_users_lock = threading.Lock()
_users = {}           # 디스코드 ID → 원장 한 줄 (로컬 브로커 retained 를 계속 받아 둔다)
_fpinv = {}           # 금고 지문 슬롯 목록 (retained)
_pininv = {}          # 금고 비번 칸 목록 (retained) — {"ids": [1, 3], "n": 2, "at": …}
_fp_sync = {"attached": False, "ver": None, "parts": {}, "sync_at": 0.0, "timer": None, "tries": {}}
_fp_push_lock = threading.Lock()
_backend = {"client": None}


def now_iso():
    return datetime.now(KST).isoformat(timespec="seconds")


def lcd_name(name, handle):
    """LCD 1602 에 띄울 이름 — 띄울 수 있는 글자(0x20~0x7E, ':' 뺌)만 남겨 16자, 비면 핸들."""
    def keep(s):
        s = "".join(ch for ch in str(s or "") if 0x20 <= ord(ch) <= 0x7E and ch != ":")
        return " ".join(s.split())[:16]
    return keep(name) or keep(handle) or "user"


def _kv(detail):
    """«id=3,conf=50» → {"id": "3", "conf": "50"}"""
    out = {}
    for part in str(detail or "").split(","):
        if "=" in part:
            k, v = part.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def _md(s):
    """디스코드 글자 꾸밈 기호를 글자 그대로 보이게."""
    return "".join("\\" + ch if ch in "\\*_`~|" else ch for ch in str(s or ""))


def _slot_list(slots):
    return "·".join(str(n) for n in sorted(slots))


def _live_pending(rec):
    """아직 유효한 원격 등록 대기 (120초 안) — 없으면 None."""
    p = (rec or {}).get("pending") or None
    if p and time.time() - float(p.get("at") or 0) < FP_ENROLL_PENDING_SEC:
        return p
    return None


def fp_rows():
    """금고에 내려보낼 표 — (슬롯, 등급, 켜짐, 디스코드 ID, LCD 이름), 슬롯 오름차순. 같은 슬롯이 둘이면 앞의 것만."""
    with _users_lock:
        recs = [dict(r) for r in _users.values()]
    rows, seen = [], set()
    for r in sorted(recs, key=lambda r: str(r.get("id"))):
        on = "1" if r.get("state") == "active" else "0"
        for k in r.get("fp") or []:
            n = int(k.get("slot") or 0)
            if n < 1:
                continue
            if n in seen:
                log(f"[지문 동기화] 경고 — {n}번 슬롯이 원장 두 사람에게 묶여 있음, 앞의 것만 보냄 user_id={r.get('id')}")
                continue
            seen.add(n)
            rows.append((n, r.get("grade") if r.get("grade") in GRADE_KO else "U", on, str(r.get("id")),
                         lcd_name(r.get("lcd"), r.get("handle"))))
    return sorted(rows)


def fp_table_ver(rows):
    """표 ver = 행(«슬롯:등급:켜짐:ID:LCD», 줄바꿈으로 이음)의 SHA-256 앞 8자 — 두 노드가 같은 원장이면 같은 값."""
    text = "\n".join(f"{n}:{g}:{on}:{uid}:{lcd}" for n, g, on, uid, lcd in rows)
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:8]


def publish_local(topic, payload_str, retain=False):
    """이 노드 브로커에만 (백엔드 구독 연결로) — 금고가 이 브로커에 붙어 있을 때 표·끄기 명령에 쓴다."""
    c = _backend["client"]
    if c is None or not c.is_connected():
        log(f"[로컬 발행] 실패 → 백엔드 구독 연결이 없음 topic={topic}")
        return False
    return c.publish(topic, payload_str, qos=1, retain=retain).rc == 0


def send_fp_cmd(cmd, local_only=False, source="sync"):
    """지문 명령 한 건. 서명은 지금 원격 명령과 같다 — 인자는 cmd 안에 있어야 서명이 덮는다.
    local_only = 금고가 붙은 이 노드 브로커에만 (표·끄기), 아니면 두 브로커 (디스코드에서 시작한 명령)."""
    if len(cmd) > FP_CMD_MAX_LEN:
        log(f"[지문 명령] 안 보냄 — cmd 가 {FP_CMD_MAX_LEN}자를 넘음 ({len(cmd)}자) 앞부분={cmd[:24]}")
        return False
    payload = create_signed_payload(cmd, source, dict(PAYLOAD_EXTRA_BASE))
    body = json.dumps(payload, separators=(",", ":"))
    if len(body.encode("utf-8")) > FP_CMD_MAX_BYTES:
        log(f"[지문 명령] 안 보냄 — 명령이 {FP_CMD_MAX_BYTES}바이트를 넘음 ({len(body)}B) 앞부분={cmd[:24]}")
        return False
    ok = publish_local(TOPIC_CMD, body) if local_only else publish_mqtt(TOPIC_CMD, body)
    log(f"[지문 명령] {cmd} nonce={payload['nonce']} 경로={'이 노드 브로커' if local_only else '두 브로커'} "
        f"크기={len(body)}B 발행={ok}")
    return ok


def write_user(uid, rec, why):
    """원장 한 줄을 두 브로커에 retained 로 쓴다. rec=None 이면 그 사람을 지운다(빈 retained). 이 노드 기억도 바로 바꾼다."""
    uid = str(uid)
    if rec is not None:
        rec = dict(rec, id=uid, updated=int(time.time()))
    with _users_lock:
        old = _users.get(uid)
        if rec is None:
            _users.pop(uid, None)
        else:
            _users[uid] = rec
    body = json.dumps(rec, ensure_ascii=False, sort_keys=True) if rec is not None else ""
    ok = publish_mqtt(TOPIC_USERS.format(uid), body, retain=True)
    slots = _slot_list(int(k.get("slot") or 0) for k in (rec or old or {}).get("fp") or [])
    log(f"[원장] {why} user_id={uid} 상태={(rec or {}).get('state', '지움')} 지문={slots or '-'} "
        f"비번={(rec or {}).get('pw') or '-'} 발행={ok}")
    _user_changed(uid, old, rec)
    return ok


def _user_changed(uid, old, new):
    """원장 한 줄이 바뀌었다 — 금고가 이 노드에 붙어 있으면, 켜짐→꺼짐 슬롯에 FP_OFF 를 먼저 보내고 표를 다시 맞춘다."""
    if not _fp_sync["attached"]:
        return
    if old and new and old.get("state") == "active" and new.get("state") == "off":
        why = "ROLE" if new.get("off_why") == "ROLE_LOST" else "ADMIN"
        slots = [int(k.get("slot") or 0) for k in new.get("fp") or []]
        if slots:
            threading.Thread(target=_send_fp_off, args=(uid, slots, why), daemon=True).start()
    schedule_fp_push("원장 바뀜")


def _send_fp_off(uid, slots, why):
    with _fp_push_lock:
        for i, n in enumerate(slots):
            if i:
                time.sleep(FP_CMD_GAP_SEC)
            send_fp_cmd(f"FP_OFF:{n}:{why}", local_only=True)
    log(f"[지문 동기화] 열쇠 끄기 보냄 user_id={uid} 슬롯={_slot_list(slots)} 이유={why}")


def _later(delay, fn, *args):
    t = threading.Timer(delay, fn, args=args)
    t.daemon = True
    t.start()
    return t


def schedule_fp_push(reason, delay=FP_PUSH_DEBOUNCE_SEC):
    old = _fp_sync.get("timer")
    if old:
        old.cancel()
    _fp_sync["timer"] = _later(delay, fp_push_if_needed, reason)


def request_fp_sync(reason):
    """금고에 FP_SLOTS 를 다시 달라고 한다 (이 노드 브로커에만, 60초에 한 번까지)."""
    if not _fp_sync["attached"] or time.time() - _fp_sync["sync_at"] < FP_SYNC_MIN_GAP_SEC:
        return
    _fp_sync["sync_at"] = time.time()
    log(f"[지문 동기화] 금고 표 ver 를 몰라 FP_SYNC 요청 — 이유={reason}")
    send_fp_cmd("FP_SYNC", local_only=True)


def fp_push_if_needed(reason):
    """금고 표가 원장과 다르면 표 한 벌(FP_ROW × n → FP_ROWS_END)을 이 노드 브로커에만 보낸다."""
    with _fp_push_lock:
        if not _fp_sync["attached"]:
            return
        safe_ver = _fp_sync["ver"]
        if safe_ver is None:
            request_fp_sync(reason)
            return
        rows = fp_rows()
        ver = fp_table_ver(rows)
        if ver == safe_ver:
            return
        if safe_ver == "0" and not rows:
            log("[지문 동기화] 금고는 표를 받은 적 없고(ver 0) 원장도 비어 있음 — 보내지 않음 (USB 등록 시험 단계 유지)")
            return
        tries = _fp_sync["tries"].get(ver, 0)
        if tries >= FP_PUSH_MAX_TRY:
            log(f"[지문 동기화] 경고 — 표 ver={ver} 를 {tries}번 보냈는데 금고가 ver={safe_ver} 로 답함, 더 보내지 않음 (금고 로그 확인)")
            return
        _fp_sync["tries"] = {ver: tries + 1}
        log(f"[지문 동기화] 표 보냄 ({tries + 1}번째) — 이유={reason} 금고 ver={safe_ver} → 원장 ver={ver} 행 {len(rows)}개")
        for n, g, on, uid, lcd in rows:
            send_fp_cmd(f"FP_ROW:{ver}:{n}:{g}:{on}:{uid}:{lcd}", local_only=True)
            time.sleep(FP_CMD_GAP_SEC)
        send_fp_cmd(f"FP_ROWS_END:{ver}:{len(rows)}", local_only=True)


# --- 로컬 브로커 구독 (알림 설정·원장·슬롯 목록 + 금고 상태·지문 이벤트) ---------------------
def start_backend_watch():
    """로컬 브로커 구독 하나로 알림 설정·원장·슬롯 목록(retained)과 금고 상태·이벤트를 받는다.
    금고 신호는 금고가 이 노드 브로커에 붙어 있을 때만 여기로 온다 → 그때만 이 서버가 금고 표를 맞춘다."""
    client = _new_mqtt_client("tcp")
    client.username_pw_set(MQTT_USER, MQTT_PASS)

    def on_connect(c, userdata, flags, rc, *args):
        c.subscribe([(TOPIC_PANEL_PREFS.format("+"), 1), (TOPIC_USERS.format("+"), 1), (TOPIC_FPINV, 1),
                     (TOPIC_PININV, 1), (TOPIC_STATUS, 1), (TOPIC_EVENT, 1), (TOPIC_LINKS.format("+"), 1)])
        log(f"[백엔드 구독] 로컬 브로커 구독 시작 rc={getattr(rc, 'value', rc)} (알림 설정·원장·지문 슬롯·금고 상태·이벤트)")

    def on_message(c, userdata, msg):
        try:
            on_backend_message(msg.topic, msg.payload.decode("utf-8", "replace"), msg.retain)
        except Exception as e:
            log(f"[백엔드 구독] 처리 실패 topic={msg.topic} 이유={type(e).__name__}: {e}")

    client.on_connect, client.on_message = on_connect, on_message
    client.reconnect_delay_set(min_delay=1, max_delay=30)
    client.connect_async(MQTT_HOST, int(MQTT_PORT), keepalive=30)
    client.loop_start()
    _backend["client"] = client
    return client


def on_backend_message(topic, text, retained):
    if topic.startswith("safe/01/panel/prefs/"):
        try:
            data = json.loads(text)
        except ValueError:
            return
        with _discord_lock:
            _prefs_cache[topic.rsplit("/", 1)[-1]] = {k: bool(data.get(k, v)) for k, v in PREF_DEFAULT.items()}
    elif topic.startswith("safe/01/panel/links/"):
        LINKS.on_record(topic.rsplit("/", 1)[-1], json.loads(text) if text.strip() else None)
    elif topic.startswith("safe/01/panel/users/"):
        on_user_record(topic.rsplit("/", 1)[-1], json.loads(text) if text.strip() else None, retained)
    elif topic == TOPIC_FPINV:
        with _users_lock:
            _fpinv.clear()
            _fpinv.update(json.loads(text) if text.strip() else {})
    elif topic == TOPIC_PININV:
        with _users_lock:
            _pininv.clear()
            _pininv.update(json.loads(text) if text.strip() else {})
    elif topic == TOPIC_STATUS:
        on_safe_status(json.loads(text), retained)
    elif topic == TOPIC_EVENT and not retained:
        on_safe_event(json.loads(text))


def on_user_record(uid, rec, retained):
    with _users_lock:
        old = _users.get(uid)
        if old == rec:
            return              # 이 노드가 쓴 것이 되돌아왔다
        if rec is None:
            _users.pop(uid, None)
        else:
            _users[uid] = rec
    if not retained:            # retained = 구독 시작 값 — 바뀐 것이 아니다
        _user_changed(uid, old, rec)


def on_safe_status(p, retained):
    if p.get("device") != DEFAULT_TARGET_DSN:
        return
    state = p.get("state")
    if state == "ONLINE":
        was = _fp_sync["attached"]
        _fp_sync["attached"] = True
        if not retained:
            _fp_sync["ver"] = None      # 다시 붙었다 — 금고가 곧 FP_SLOTS 로 표 ver 를 알린다
        if not was:
            log(f"[지문 동기화] 금고가 이 노드 브로커에 붙어 있음 ({'시작 값' if retained else '실시간'}) — 이 서버가 금고 표를 맞춘다")
        if retained:
            _later(3, request_fp_sync, "서버 시작 — 금고 표 ver 모름")
    elif state == "OFFLINE":
        if _fp_sync["attached"]:
            log("[지문 동기화] 금고가 이 노드 브로커에서 떨어짐 — 표 맞추기를 멈춘다")
        _fp_sync["attached"] = False
        _fp_sync["ver"] = None


def on_safe_event(p):
    if LINKS.on_event(str(p.get("device") or ""), str(p.get("state") or ""), str(p.get("detail") or "")):
        return                          # 연결 요청은 어느 금고에서 와도 받는다 (아직 기본 금고가 아닐 수 있다)
    if p.get("device") != DEFAULT_TARGET_DSN:
        return
    if not _fp_sync["attached"]:
        _fp_sync["attached"] = True
        log("[지문 동기화] 금고 이벤트가 이 노드 브로커로 옴 — 이 서버가 금고 표를 맞춘다")
    kind, detail = str(p.get("state") or ""), str(p.get("detail") or "")
    if kind == "PIN_SLOTS":
        threading.Thread(target=on_pin_slots, args=(_kv(detail),), daemon=True).start()
        return
    if not kind.startswith("FP_"):
        return
    kv = _kv(detail)
    slot = int(kv["id"]) if kv.get("id", "").isdigit() else None
    if kind == "FP_SLOTS":
        on_fp_slots(kv)
    elif kind == "FP_ENROLLED" and slot:
        threading.Thread(target=on_fp_enrolled, args=(slot,), daemon=True).start()
    elif kind == "FP_ENROLL_FAIL":
        threading.Thread(target=on_fp_enroll_fail, args=(detail,), daemon=True).start()
    elif kind == "FP_DELETED" and slot:
        threading.Thread(target=on_fp_deleted, args=(slot,), daemon=True).start()
    elif kind == "FP_CLEARED":
        threading.Thread(target=on_fp_cleared, daemon=True).start()


def on_fp_slots(kv):
    """FP_SLOTS 조각을 모아 다 오면 슬롯 목록을 두 브로커에 싣고 표를 맞춘다."""
    try:
        k, m = (int(x) for x in kv.get("part", "1/1").split("/", 1))
        cap, n = int(kv.get("cap", "0")), int(kv.get("n", "0"))
    except ValueError:
        log(f"[지문 동기화] FP_SLOTS 형식 틀림 — 버림 {kv}")
        return
    ver = kv.get("ver", "")
    ids = [int(x) for x in kv.get("ids", "").split(".") if x.isdigit()]
    parts = _fp_sync["parts"]
    if k == 1:
        parts.clear()
    parts.setdefault((ver, m), {})[k] = ids
    got = parts.get((ver, m), {})
    if len(got) < m:
        return
    parts.clear()
    all_ids = sorted({i for p in got.values() for i in p})
    _fp_sync["ver"] = ver
    log(f"[지문 동기화] 금고 FP_SLOTS ver={ver} 용량={cap} 등록={n} 슬롯={_slot_list(all_ids) or '-'}"
        + ("" if n == len(all_ids) else f" (n 과 슬롯 수가 다름 {len(all_ids)})"))
    inv = {"ver": ver, "cap": cap, "n": n, "ids": all_ids, "at": int(time.time()), "node": NODE_LABEL}
    threading.Thread(target=write_inventory, args=(inv,), daemon=True).start()
    schedule_fp_push("금고 FP_SLOTS", delay=0.5)


def write_inventory(inv):
    with _users_lock:
        _fpinv.clear()
        _fpinv.update(inv)
    return publish_mqtt(TOPIC_FPINV, json.dumps(inv), retain=True)


def _inv_change(add=(), remove=(), clear=False):
    """금고 사건으로 슬롯 목록을 고친다 — 금고가 목록을 알린 적이 없으면 고칠 바탕이 없어 그대로 둔다."""
    with _users_lock:
        inv = dict(_fpinv)
    if not inv:
        return
    ids = set() if clear else set(inv.get("ids") or [])
    ids = (ids | set(add)) - set(remove)
    inv.update(ids=sorted(ids), n=len(ids), at=int(time.time()), node=NODE_LABEL)
    write_inventory(inv)


def on_pin_slots(kv):
    """PIN_SLOTS «n=2,ids=1.3» — 금고의 사용자 비번 칸 목록. 두 브로커에 싣고, 금고에 없는 칸에 묶인 원장은 풀어 준다.
    (금고는 칸 번호만 안다 — 사람은 원장 pw 로 묶는다. 사용자 2026-11-29 «… 디코 안에서 이거는 누구꺼다 …» → «그렇게 판단대로 해»)"""
    ids = sorted({int(x) for x in kv.get("ids", "").split(".") if x.isdigit()})
    inv = {"ids": ids, "n": len(ids), "at": int(time.time()), "node": NODE_LABEL}
    with _users_lock:
        old = dict(_pininv)
        _pininv.clear()
        _pininv.update(inv)
        gone = [(uid, dict(r)) for uid, r in _users.items() if r.get("pw") and int(r["pw"]) not in ids]
    ok = publish_mqtt(TOPIC_PININV, json.dumps(inv), retain=True)
    log(f"[비번 동기화] 금고 비번 칸 {_slot_list(ids) or '-'} (전 {_slot_list(old.get('ids') or []) or '모름'}) 발행={ok}")
    for uid, rec in gone:
        n = rec.get("pw")
        rec.update(pw=None, pw_at=None, pw_by=None, pw_by_name=None)
        write_user(uid, rec if (rec.get("fp") or _live_pending(rec)) else None, f"금고에 비번 {n}번이 없어 묶음 풂")


def _find_slot(n):
    """슬롯 n 의 주인 — (ID, 원장 줄 사본, "fp"|"pending") 또는 (None, None, None)."""
    with _users_lock:
        for uid, r in _users.items():
            if any(int(k.get("slot") or 0) == n for k in r.get("fp") or []):
                return uid, dict(r), "fp"
        for uid, r in _users.items():
            if int((r.get("pending") or {}).get("slot") or 0) == n:
                return uid, dict(r), "pending"
    return None, None, None


def on_fp_enrolled(n):
    _inv_change(add=[n])
    uid, rec, how = _find_slot(n)
    if how != "pending":
        log(f"[지문 동기화] 등록 완료 {n}번 — " + (f"이미 묶여 있음 user_id={uid}" if uid else
                                              "대기 중인 원격 등록이 없어 주인 없는 지문으로 둔다 (USB 등록이면 정상)"))
        return
    p = rec.get("pending") or {}
    rec["fp"] = list(rec.get("fp") or []) + [{"slot": n, "at": now_iso(), "by": p.get("by"),
                                               "by_name": p.get("by_name"), "how": "enroll"}]
    rec.update(pending=None, state="active", off_why=None)
    write_user(uid, rec, f"원격 등록 완료 {n}번")


def on_fp_enroll_fail(reason):
    with _users_lock:
        waiting = [(uid, dict(r)) for uid, r in _users.items() if r.get("pending")]
    if not waiting:
        log(f"[지문 동기화] 등록 실패 이유={reason} — 대기 중인 원격 등록 없음 (USB 등록이면 정상)")
        return
    uid, rec = max(waiting, key=lambda x: float((x[1].get("pending") or {}).get("at") or 0))
    slot = (rec.get("pending") or {}).get("slot")
    rec["pending"] = None
    write_user(uid, rec if (rec.get("fp") or rec.get("pw")) else None, f"원격 등록 실패 {slot}번 이유={reason}")


def on_fp_deleted(n):
    _inv_change(remove=[n])
    uid, rec, how = _find_slot(n)
    if how != "fp":
        return
    rec["fp"] = [k for k in rec.get("fp") or [] if int(k.get("slot") or 0) != n]
    write_user(uid, rec if (rec["fp"] or _live_pending(rec) or rec.get("pw")) else None, f"금고에서 {n}번 지움")


def on_fp_cleared():
    _inv_change(clear=True)
    with _users_lock:
        owners = [(uid, dict(r)) for uid, r in _users.items() if r.get("fp")]
    for uid, rec in owners:
        rec["fp"] = []
        write_user(uid, rec if (_live_pending(rec) or rec.get("pw")) else None, "금고에서 지문 전부 삭제")


def choose_slot():
    """금고 슬롯 목록·원장 슬롯·대기 중 슬롯 어디에도 없는 가장 작은 번호 (용량을 알면 그 이하). 없으면 None."""
    with _users_lock:
        used = set(_fpinv.get("ids") or [])
        cap = int(_fpinv.get("cap") or 0)
        for r in _users.values():
            used |= {int(k.get("slot") or 0) for k in r.get("fp") or []}
            p = _live_pending(r)
            if p:
                used.add(int(p.get("slot") or 0))
    n = 1
    while n in used:
        n += 1
    return None if (cap and n > cap) else n


# --- 디스코드 «👥 사용자 관리» · /권한 · «열쇠 꺼짐» 카드 ------------------------------------
USER_ADMIN_ACTIONS = {"USER_LIST", "USER_PICK", "USER_ROLE_CMD", "USER_ENROLL", "USER_BIND", "USER_PW_BIND", "USER_ROLE_ADD",
                      "USER_ROLE_ASK", "USER_ROLE_RM", "USER_GONE_DEL", "USER_GONE_KEEP"}


def _discord_req(method, path, body=None, reason=""):
    """봇 토큰으로 디스코드 REST 한 번 — (상태 코드, JSON·오류 글자). 실패도 상태 코드로 돌려준다."""
    headers = {"Authorization": f"Bot {DISCORD_BOT_TOKEN}", "User-Agent": DISCORD_UA}
    data = None
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    elif method in ("PUT", "POST", "PATCH"):
        data = b""                      # 본문 없는 PUT 에도 Content-Length: 0 을 붙인다
    if reason:
        headers["X-Audit-Log-Reason"] = urllib.parse.quote(reason)
    req = urllib.request.Request(f"{DISCORD_API}{path}", data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=10) as res:
            raw = res.read()
            return res.status, (json.loads(raw) if raw else None)
    except urllib.error.HTTPError as e:
        return e.code, e.read()[:200].decode("utf-8", "replace")
    except Exception as e:
        return None, f"{type(e).__name__}: {e}"


def _member_info(gid, uid, member=None, user=None):
    """디스코드 멤버 → {name·handle·grade(A/U/None)·admin·has_role}. member 가 없으면 디스코드에 묻는다(못 읽으면 None)."""
    if member is None:
        st, m = _discord_req("GET", f"/guilds/{gid}/members/{uid}")
        if st != 200 or not isinstance(m, dict):
            log(f"[사용자 관리] 멤버를 못 읽음 user_id={uid} 디스코드={st}")
            return None
        member = m
    user = user or member.get("user") or {}
    roles = {str(r) for r in member.get("roles") or []}
    try:
        perms = int(member.get("permissions") or 0)
    except (TypeError, ValueError):
        perms = 0
    with _discord_lock:
        owner = _guild_owner.get(str(gid))
        admin_ids = set(_admin_role_ids.get(str(gid), set()))
        user_ids = set(_role_ids.get(str(gid), set()))
    admin = bool(perms & DISCORD_ADMINISTRATOR) or uid == owner or bool(roles & admin_ids)
    has_role = bool(roles & user_ids)
    name = member.get("nick") or user.get("global_name") or user.get("username") or uid
    return {"name": name, "handle": user.get("username") or uid, "admin": admin, "has_role": has_role,
            "grade": "A" if admin else ("U" if has_role else None)}


def _ui_text(s):
    return {"type": 10, "content": s}


_UI_SEP = {"type": 14, "divider": True, "spacing": 1}


def _ui_btn(label, style, custom_id, disabled=False):
    return {"type": 2, "style": style, "label": label, "custom_id": custom_id, "disabled": disabled}


def _ui_box(children, ephemeral=True, color=0x5865F2, card_id=None):
    box = {"type": 17, "accent_color": color, "components": children}
    if card_id:
        box["id"] = card_id
    return {"flags": (EPHEMERAL if ephemeral else 0) | COMPONENTS_V2, "allowed_mentions": NO_MENTIONS,
            "components": [box]}


def users_view(note="", ephemeral=True):
    """사용자 관리 첫 화면 — 원장 목록 · 주인 없는 지문 · 사람 고르기."""
    with _users_lock:
        recs = [dict(r) for r in _users.values()]
        inv = dict(_fpinv)
        pinv = dict(_pininv)
    bound, lines = set(), []
    for r in sorted(recs, key=lambda r: (min([int(k.get("slot") or 0) for k in r.get("fp") or []] or [9999]),
                                         str(r.get("name")))):
        slots = [int(k.get("slot") or 0) for k in r.get("fp") or []]
        bound |= set(slots)
        bits = [f"**{_md(r.get('name'))}** `@{r.get('handle')}`", GRADE_KO.get(r.get("grade"), "?"),
                f"지문 {_slot_list(slots)}번" if slots else "지문 없음",
                f"비번 {r.get('pw')}번" if r.get("pw") else "비번 없음"]
        if r.get("state") == "off":
            bits.append("⏸ 꺼짐")
        p = _live_pending(r)
        if p:
            bits.append(f"⏳ {p.get('slot')}번 등록 대기")
        lines.append("• " + " · ".join(bits))
    body = "\n".join(lines) or "-# 아직 지문·비번을 묶은 사람이 없어요."
    if inv:
        ids = set(inv.get("ids") or [])
        unbound, missing = sorted(ids - bound), sorted(bound - ids)
        inv_text = "**주인 없는 지문** " + (f"{_slot_list(unbound)}번" if unbound else "없음")
        if missing:
            inv_text += f" · **금고에 없는 슬롯** {_slot_list(missing)}번"
        inv_text += f"\n-# 금고가 알린 슬롯 목록 · <t:{int(inv.get('at') or 0)}:R> · 용량 {inv.get('cap')}"
    else:
        inv_text = "-# 금고에서 지문 목록을 아직 못 받았어요. 금고가 켜지거나 다시 연결되면 채워져요."
    if pinv:
        pw_bound = {int(r.get("pw")) for r in recs if r.get("pw")}
        pw_free = sorted(set(pinv.get("ids") or []) - pw_bound)
        inv_text += ("\n**주인 없는 비번** " + (f"{_slot_list(pw_free)}번" if pw_free else "없음")
                     + f"\n-# 금고가 알린 비번 칸 · <t:{int(pinv.get('at') or 0)}:R> · 0번(로컬 관리자)은 묶지 않아요")
    else:
        inv_text += "\n-# 금고에서 비번 목록을 아직 못 받았어요. 금고가 켜지거나 다시 연결되면 채워져요."
    children = [_ui_text("### 👥 사용자 관리\n-# 관리자만 · 나에게만 보임")]
    if note:
        children.append(_ui_text(note))
    children += [_UI_SEP, _ui_text(body), _UI_SEP, _ui_text(inv_text),
                 {"type": 1, "components": [{"type": 5, "custom_id": "safe:users:pick", "min_values": 1,
                                             "max_values": 1, "placeholder": "사람 고르기 (역할 주기·지문 등록)"}]}]
    return _ui_box(children, ephemeral=ephemeral)


def person_view(uid, info, note="", ephemeral=True):
    """한 사람 화면 — 자격·묶인 지문·지문 등록·역할 주기/빼기·주인 없는 지문 묶기."""
    with _users_lock:
        rec = dict(_users.get(uid) or {})
        inv_ids = set(_fpinv.get("ids") or [])
        bound = {int(k.get("slot") or 0) for r in _users.values() for k in r.get("fp") or []}
        busy = any(_live_pending(r) for r in _users.values())
        pw_ids = set(_pininv.get("ids") or [])
        pw_bound = {int(r.get("pw")) for r in _users.values() if r.get("pw")}
    grade = info.get("grade")
    grade_text = GRADE_KO[grade] if grade else f"자격 없음 · {DISCORD_USER_ROLE_NAME} 역할 필요"
    keys = sorted(rec.get("fp") or [], key=lambda k: int(k.get("slot") or 0))
    lines = [f"• 지문 {k.get('slot')}번 · {str(k.get('at') or '')[5:10]} · "
             f"{'묶음' if k.get('how') == 'bind' else '등록'} {_md(k.get('by_name') or '?')}" for k in keys] or ["• 지문 없음"]
    lines.append(f"• 비번 {rec.get('pw')}번 · {str(rec.get('pw_at') or '')[5:10]} · 묶음 {_md(rec.get('pw_by_name') or '?')}"
                 if rec.get("pw") else "• 비번 없음")
    if rec.get("state") == "off":
        lines.append("⏸ 사용 중지" + (" · 역할이 빠짐" if rec.get("off_why") == "ROLE_LOST" else ""))
    p = _live_pending(rec)
    if p:
        lines.append(f"⏳ {p.get('slot')}번 등록 대기 · <t:{int(float(p.get('at')) + FP_ENROLL_PENDING_SEC)}:R> 취소")
    children = [_ui_text(f"### 👤 {_md(info.get('name'))}\n`@{info.get('handle')}` · {grade_text}"), _UI_SEP,
                _ui_text("\n".join(lines))]
    if note:
        children += [_UI_SEP, _ui_text(note)]
    role_btn = (_ui_btn("역할 빼기", 4, f"safe:role:rm:{uid}") if info.get("has_role")
                else _ui_btn("역할 주기", 3, f"safe:role:add:{uid}"))
    children.append({"type": 1, "components": [
        _ui_btn("지문 등록", 1, f"safe:fp:enroll:{uid}", disabled=(grade is None or busy)), role_btn,
        _ui_btn("목록", 2, "safe:users:back")]})
    unbound = sorted(inv_ids - bound)
    if unbound and grade:
        children.append({"type": 1, "components": [{
            "type": 3, "custom_id": f"safe:fp:bind:{uid}", "placeholder": "주인 없는 지문을 이 사람에게 묶기",
            "options": [{"label": f"{n}번 지문", "value": str(n)} for n in unbound[:25]]}]})
    pw_free = sorted(pw_ids - pw_bound)
    if pw_free and grade and not rec.get("pw"):     # 한 사람에 비번 칸 하나 (원장의 «비번 칸 번호»)
        children.append({"type": 1, "components": [{
            "type": 3, "custom_id": f"safe:pw:bind:{uid}", "placeholder": "주인 없는 비번을 이 사람에게 묶기",
            "options": [{"label": f"{n}번 비번", "value": str(n)} for n in pw_free[:25]]}]})
    return _ui_box(children, ephemeral=ephemeral)


def role_rm_view(uid, info, ephemeral=True):
    """역할 빼기 전 경고 — «지워진다» 가 먼저 나와야 한다 (사용자 2026-11-20 결정)."""
    with _users_lock:
        rec = dict(_users.get(uid) or {})
    slots = sorted(int(k.get("slot") or 0) for k in rec.get("fp") or [])
    pw = rec.get("pw")
    head = f"### ⚠️ {_md(info.get('name'))} 님의 **{DISCORD_USER_ROLE_NAME}** 역할을 뺄까요?"
    if info.get("admin"):
        body, label = "관리자 권한이 있어서 역할을 빼도 지문과 비밀번호는 그대로 쓸 수 있어요.", "역할 빼기"
    elif slots or pw:
        keys = " · ".join(([f"지문 {_slot_list(slots)}번"] if slots else []) + ([f"비번 {pw}번 묶음"] if pw else []))
        body = (f"빼면 이 사람의 **{keys}과 사용자 정보가 지워져요.** 되돌릴 수 없어서 "
                f"다시 쓰려면 지문을 새로 등록해야 해요."
                + (f" 비번 {pw}번 자체는 금고에 남으니 금고 관리자 메뉴 4 로 지워 주세요." if pw else ""))
        label = "역할 빼고 지우기"
    else:
        body, label = "묶인 지문이 없어 역할만 빠져요.", "역할 빼기"
    return _ui_box([_ui_text(f"{head}\n{body}"), {"type": 1, "components": [
        _ui_btn(label, 4, f"safe:role:rmok:{uid}"), _ui_btn("취소", 2, "safe:users:back")]}],
        ephemeral=ephemeral, color=0xFEE75C)


def _record_card(title, detail):
    """채널 카드를 조작부 없는 기록으로 굳힌다 (리스너 record_card 와 같은 모양·번호표 1003)."""
    return _ui_box([_ui_text(f"{CARD_HEAD}\n**{title}**\n{detail}")], ephemeral=False, color=0x99AAB5, card_id=1003)


def _patch(app_id, token, view, what):
    st, err = _webhook("PATCH", app_id, token, data=view)
    log(f"[사용자 관리] 화면 고침 {what} 디스코드={st}" + (f" 이유={err}" if err else ""))


def _role_change(gid, uid, method, admin):
    """«금고 사용자» 역할 주기(PUT)·빼기(DELETE) — (성공했는지, 실패 안내)."""
    with _discord_lock:
        ids = sorted(_role_ids.get(gid, set()))
    if not ids:
        return False, f"❌ **{DISCORD_USER_ROLE_NAME}** 역할이 서버에 없어요. 서버 설정의 역할 메뉴에서 만들어 주세요."
    st, body = _discord_req(method, f"/guilds/{gid}/members/{uid}/roles/{ids[0]}",
                            reason=f"스마트 금고 사용자 관리 · {admin['name']}")
    log(f"[사용자 관리] 역할 {'주기' if method == 'PUT' else '빼기'} user_id={uid} 관리자={admin['id']} 디스코드={st}"
        + ("" if st == 204 else f" 이유={body}"))
    if st == 204:
        return True, ""
    if st == 403:
        return False, ("❌ 봇에 **역할 관리** 권한이 없어요. 서버 설정 > 역할 > Smart Safe 에서 **역할 관리**를 켜 주세요. "
                       f"봇 역할이 **{DISCORD_USER_ROLE_NAME}** 역할보다 위에 있어야 해요.")
    return False, f"❌ 역할을 바꾸지 못했어요 (디스코드 {st})."


def _delete_keys(uid, slots, why):
    """그 사람 지문을 금고에서 지우고(두 브로커로 FP_DELETE) 원장에서 사람을 지운다."""
    for i, n in enumerate(slots):
        if i:
            time.sleep(FP_CMD_GAP_SEC)
        send_fp_cmd(f"FP_DELETE:{n}", source="discord")
    write_user(uid, None, why)


def _do_role_add(app_id, token, gid, uid, admin):
    ok, note = _role_change(gid, uid, "PUT", admin)
    info = _member_info(gid, uid) or {"name": uid, "handle": uid, "grade": None, "admin": False, "has_role": False}
    _patch(app_id, token, person_view(uid, info, note=note or "✅ 역할을 줬어요. 이제 지문을 등록할 수 있어요.",
                                      ephemeral=False), "역할 주기")


def _do_role_rm(app_id, token, gid, uid, admin):
    with _users_lock:
        rec = dict(_users.get(uid) or {})
    if rec.get("state") == "active":
        # 역할을 빼는 동안 리스너 역할 감시가 «역할 빠짐» 카드를 따로 올리지 않게 먼저 끈다 (실패하면 되돌린다)
        write_user(uid, dict(rec, state="off", off_why="ADMIN_REMOVING"), f"역할 빼기 시작 (관리자 {admin['id']})")
    ok, note = _role_change(gid, uid, "DELETE", admin)
    if not ok:
        if rec:
            write_user(uid, rec, "역할 빼기 실패 — 원래대로")
        info = _member_info(gid, uid) or {"name": uid, "handle": uid, "grade": None, "admin": False, "has_role": True}
        _patch(app_id, token, person_view(uid, info, note=note, ephemeral=False), "역할 빼기 실패")
        return
    info = _member_info(gid, uid)
    slots = sorted(int(k.get("slot") or 0) for k in rec.get("fp") or [])
    if info and info.get("admin"):
        if rec:
            write_user(uid, dict(rec, grade="A"), "역할 뺌 — 관리자 권한이 있어 열쇠는 그대로")
        note = "✅ 역할을 뺐어요. 관리자 권한이 있어서 지문과 비밀번호는 그대로예요."
    elif rec:
        _delete_keys(uid, slots, f"역할 뺌 — 지문·사용자 정보 지움 (관리자 {admin['id']})")
        keys = " · ".join(([f"지문 {_slot_list(slots)}번"] if slots else []) + ([f"비번 {rec['pw']}번 묶음"] if rec.get("pw") else []))
        note = (f"✅ {_md(rec.get('name'))} 님의 역할을 빼고 {keys}과 사용자 정보를 지웠어요."
                + (f" 비번 {rec['pw']}번은 금고 관리자 메뉴 4 로 지워 주세요." if rec.get("pw") else "")
                if keys else f"✅ {_md(rec.get('name'))} 님의 역할을 뺐어요.")
    else:
        note = "✅ 역할을 뺐어요. 묶인 지문은 없었어요."
    _patch(app_id, token, users_view(note=note, ephemeral=False), "역할 빼기")


def _do_role_ask(app_id, token, gid, uid):
    info = _member_info(gid, uid)
    if not info:
        _patch(app_id, token, users_view(note="❌ 디스코드에서 그 사람을 못 찾았어요.", ephemeral=False), "역할 빼기 경고")
        return
    _patch(app_id, token, role_rm_view(uid, info, ephemeral=False), "역할 빼기 경고")


def _do_bind(app_id, token, gid, uid, slot, admin):
    info = _member_info(gid, uid)
    if not info or not info.get("grade"):
        _patch(app_id, token, users_view(note=f"❌ 묶을 수 없어요. **{DISCORD_USER_ROLE_NAME}** 역할부터 주세요.",
                                         ephemeral=False), "지문 묶기")
        return
    with _users_lock:
        inv_ids = set(_fpinv.get("ids") or [])
        bound = {int(k.get("slot") or 0) for r in _users.values() for k in r.get("fp") or []}
        rec = dict(_users.get(uid) or {})
    if slot not in inv_ids or slot in bound:
        _patch(app_id, token, person_view(uid, info, note="❌ 그 지문은 이미 묶였거나 금고에 없어요.", ephemeral=False),
               "지문 묶기")
        return
    rec.update(handle=info["handle"], name=info["name"], lcd=lcd_name(info["name"], info["handle"]),
               grade=info["grade"], state="active", off_why=None)
    rec.setdefault("pw", None)
    rec["fp"] = list(rec.get("fp") or []) + [{"slot": slot, "at": now_iso(), "by": admin["id"],
                                               "by_name": admin["name"], "how": "bind"}]
    write_user(uid, rec, f"주인 없는 지문 {slot}번 묶음 (관리자 {admin['id']})")
    _patch(app_id, token, person_view(uid, info, note=f"🔗 {slot}번 지문을 {_md(info['name'])} 님에게 묶었어요. 금고에도 곧 반영돼요.",
                                      ephemeral=False), "지문 묶기")


def _do_pw_bind(app_id, token, gid, uid, slot, admin):
    """주인 없는 비번 칸을 이 사람에게 묶는다 — 금고는 그대로(칸 번호만 안다), 원장 pw 만 적는다."""
    info = _member_info(gid, uid)
    if not info or not info.get("grade"):
        _patch(app_id, token, users_view(note=f"❌ 묶을 수 없어요. **{DISCORD_USER_ROLE_NAME}** 역할부터 주세요.",
                                         ephemeral=False), "비번 묶기")
        return
    with _users_lock:
        pw_ids = set(_pininv.get("ids") or [])
        pw_bound = {int(r.get("pw")) for r in _users.values() if r.get("pw")}
        rec = dict(_users.get(uid) or {})
    if slot not in pw_ids or slot in pw_bound or rec.get("pw"):
        _patch(app_id, token, person_view(uid, info, note="❌ 그 비번은 이미 묶였거나 금고에 없어요 (한 사람에 비번 하나).",
                                          ephemeral=False), "비번 묶기")
        return
    rec.update(handle=info["handle"], name=info["name"], lcd=lcd_name(info["name"], info["handle"]),
               grade=info["grade"], state="active", off_why=None)
    rec.setdefault("fp", [])
    rec.update(pw=slot, pw_at=now_iso(), pw_by=admin["id"], pw_by_name=admin["name"])
    write_user(uid, rec, f"주인 없는 비번 {slot}번 묶음 (관리자 {admin['id']})")
    _patch(app_id, token, person_view(uid, info, note=f"🔗 {slot}번 비번을 {_md(info['name'])} 님에게 묶었어요. 이 비번으로 열면 기록에 이름이 나와요.",
                                      ephemeral=False), "비번 묶기")


def _do_enroll(app_id, token, gid, uid, admin):
    """원격 등록 시작 — 빈 슬롯을 골라 원장에 «대기» 로 적고 FP_ENROLL 을 보낸 뒤 금고 응답을 리스너 기록에서 따라간다."""
    info = _member_info(gid, uid)
    if not info:
        _patch(app_id, token, users_view(note="❌ 디스코드에서 그 사람을 못 찾았어요.", ephemeral=False), "지문 등록")
        return
    if not info.get("grade"):
        _patch(app_id, token, person_view(uid, info, note=f"❌ **{DISCORD_USER_ROLE_NAME}** 역할부터 주세요.",
                                          ephemeral=False), "지문 등록")
        return
    with _users_lock:
        busy = [(u, _live_pending(r)) for u, r in _users.items() if _live_pending(r)]
        inv = dict(_fpinv)
        rec = dict(_users.get(uid) or {})
    if busy:
        _patch(app_id, token, person_view(uid, info, note=f"⏳ {busy[0][1].get('slot')}번 지문을 등록하는 중이에요. "
                                                          "끝나거나 2분이 지나면 다시 눌러 주세요.", ephemeral=False), "지문 등록")
        return
    if inv and int(inv.get("cap") or 0) == 0:
        _patch(app_id, token, person_view(uid, info, note="❌ 금고 지문 센서가 응답하지 않아요 (용량 0).", ephemeral=False),
               "지문 등록")
        return
    slot = choose_slot()
    if slot is None:
        _patch(app_id, token, person_view(uid, info, note="❌ 센서에 빈 칸이 없어요.", ephemeral=False), "지문 등록")
        return
    lcd = lcd_name(info["name"], info["handle"])
    rec.update(handle=info["handle"], name=info["name"], lcd=lcd, grade=info["grade"])
    rec.setdefault("state", "active")
    rec.setdefault("off_why", None)
    rec.setdefault("fp", [])
    rec.setdefault("pw", None)
    rec["pending"] = {"slot": slot, "at": time.time(), "by": admin["id"], "by_name": admin["name"]}
    write_user(uid, rec, f"원격 등록 시작 {slot}번 (관리자 {admin['id']})")
    start_offset = _log_size()
    if not send_fp_cmd(f"FP_ENROLL:{slot}:{lcd}", source="discord"):
        rec["pending"] = None
        write_user(uid, rec if (rec.get("fp") or rec.get("pw")) else None, "원격 등록 명령 발행 실패 — 대기 취소")
        _patch(app_id, token, person_view(uid, info, note="❌ 금고에 명령을 보내지 못했어요. 잠시 후 다시 눌러 주세요.",
                                          ephemeral=False), "지문 등록")
        return
    hint = "" if inv else "\n-# 금고에서 지문 목록을 아직 못 받았어요. 2분 안에 금고가 답하지 않으면 취소돼요."
    name = _md(info["name"])
    _patch(app_id, token, person_view(uid, info, note=f"🖐 {slot}번 칸에 등록해요. 금고에서 관리자 지문(또는 관리자 비번)으로 "
                                                      f"인증한 뒤 **{name}** 님이 같은 손가락을 두 번 대 주세요.{hint}",
                                      ephemeral=False), "지문 등록 시작")
    steps = {"FP_ENROLL_WAIT": "🔐 금고가 관리자 인증을 기다려요 (30초).",
             "FP_ENROLL_START": f"🖐 관리자 확인이 끝났어요. **{name}** 님, 손가락을 댔다가 안내에 따라 떼고 다시 대 주세요."}
    result = {}

    def on_row(row):
        msg = str(row.get("message") or "")
        if not msg.startswith("지문 이벤트 FP_"):
            return False
        kind, kv = msg.split()[-1], _kv(row.get("detail"))
        if kind in steps and kv.get("id") == str(slot):
            _patch(app_id, token, person_view(uid, info, note=steps[kind], ephemeral=False), kind)
        elif kind == "FP_ENROLLED" and kv.get("id") == str(slot):
            result["note"] = f"✅ 지문 {slot}번을 등록했어요 · {name}"
            return True
        elif kind == "FP_ENROLL_FAIL":
            reason = str(row.get("detail") or "")
            result["note"] = f"❌ 등록하지 못했어요. {FP_FAIL_KO.get(reason, reason)}"
            return True
        return False

    if _follow_log(start_offset, FP_ENROLL_PENDING_SEC, on_row):
        time.sleep(1.5)     # 금고가 붙은 노드 서버가 원장을 고쳐 이 노드에 닿을 시간
        _patch(app_id, token, person_view(uid, info, note=result["note"], ephemeral=False), "지문 등록 결과")
        return
    with _users_lock:
        cur = dict(_users.get(uid) or {})
    if int((cur.get("pending") or {}).get("slot") or 0) == slot:
        cur["pending"] = None
        write_user(uid, cur if (cur.get("fp") or cur.get("pw")) else None, f"원격 등록 {slot}번 — {FP_ENROLL_PENDING_SEC}초 안에 금고 답 없음, 대기 취소")
    _patch(app_id, token, person_view(uid, info, note=f"⌛ {FP_ENROLL_PENDING_SEC // 60}분 안에 금고에서 답이 없어 취소했어요.",
                                      ephemeral=False), "지문 등록 상한")


def handle_user_admin(action, arg, inter, grade, user_id, who):
    """👥 사용자 관리 · /권한 · «열쇠 꺼짐» 카드 — 관리자만. 1.2초 안에 답하고 디스코드·금고에 묻는 일은 뒤(스레드)에서 한다."""
    data = inter.get("data") or {}
    gid = str(inter.get("guild_id") or "")
    app_id, token = inter.get("application_id"), inter.get("token")
    if grade != "관리자":
        log(f"[사용자 관리] 거부 — 관리자 아님 action={action} user_id={user_id}")
        return 200, {"type": R_MESSAGE, "data": _eph("사용자 관리는 디스코드 관리자 권한이 있는 사람만 할 수 있어요.")}
    admin = {"id": user_id, "name": who}

    if action == "USER_LIST":
        log(f"[사용자 관리] 목록 user_id={user_id}")
        return 200, {"type": R_UPDATE, "data": users_view(ephemeral=False)}

    if action in ("USER_PICK", "USER_ROLE_CMD"):
        if action == "USER_PICK":
            target, act = str((data.get("values") or [""])[0]), ""
        else:
            opts = {o.get("name"): o.get("value") for o in data.get("options") or []}
            target, act = str(opts.get("대상") or ""), str(opts.get("작업") or "")
        res = data.get("resolved") or {}
        user = (res.get("users") or {}).get(target)
        member = (res.get("members") or {}).get(target)
        rtype, eph = (R_UPDATE, False) if action == "USER_PICK" else (R_MESSAGE, True)
        if not target.isdigit() or user is None or member is None:
            return 200, {"type": R_MESSAGE, "data": _eph("고른 사람을 이 서버 멤버로 읽지 못했어요.")}
        if user.get("bot"):
            return 200, {"type": R_MESSAGE, "data": _eph("봇은 금고 사용자로 둘 수 없어요.")}
        info = _member_info(gid, target, member, user)
        log(f"[사용자 관리] 사람 고름 대상={target} 등급={info['grade']} 작업={act or '-'} 관리자={user_id}")
        if act == "remove":
            return 200, {"type": rtype, "data": role_rm_view(target, info, ephemeral=eph)}
        if act == "add":
            threading.Thread(target=_do_role_add, args=(app_id, token, gid, target, admin), daemon=True).start()
            return 200, {"type": rtype, "data": person_view(target, info, note="⏳ 역할을 주는 중…", ephemeral=eph)}
        return 200, {"type": rtype, "data": person_view(target, info, ephemeral=eph)}

    if action in ("USER_GONE_DEL", "USER_GONE_KEEP"):
        with _users_lock:
            rec = dict(_users.get(arg) or {})
        who_line = f"{who} · <t:{int(time.time())}:t>"
        name = f"@{rec.get('name') or rec.get('handle') or arg}"
        if not rec or rec.get("state") != "off":
            log(f"[사용자 관리] 사용 중지 카드 — 이미 정리됨 대상={arg} 관리자={user_id}")
            return 200, {"type": R_UPDATE, "data": _record_card(f"ℹ️ 이미 정리된 카드 · {name}", who_line)}
        slots = sorted(int(k.get("slot") or 0) for k in rec.get("fp") or [])
        if action == "USER_GONE_DEL":
            threading.Thread(target=_delete_keys, daemon=True,
                             args=(arg, slots, f"역할 빠짐 카드에서 지움 (관리자 {user_id})")).start()
            return 200, {"type": R_UPDATE, "data": _record_card(f"🗑 지문·사용자 정보 지움 · {name}",
                                                                f"지문 {_slot_list(slots) or '-'}번 · {who_line}")}
        threading.Thread(target=write_user, daemon=True,
                         args=(arg, dict(rec, off_kept_by=user_id), f"역할 빠짐 카드 — 끈 채로 둠 (관리자 {user_id})")).start()
        return 200, {"type": R_UPDATE, "data": _record_card(f"⏸ 끈 채로 둠 · {name}",
                                                            f"{who_line}\n-# 역할이 돌아오면 다시 켜져요")}

    if not arg.isdigit():
        return 200, {"type": R_MESSAGE, "data": _eph("잘못된 버튼이에요.")}
    if action == "USER_ENROLL":
        job = (_do_enroll, (app_id, token, gid, arg, admin))
    elif action == "USER_BIND":
        values = data.get("values") or [""]
        if not str(values[0]).isdigit():
            return 200, {"type": R_MESSAGE, "data": _eph("잘못된 슬롯이에요.")}
        job = (_do_bind, (app_id, token, gid, arg, int(values[0]), admin))
    elif action == "USER_PW_BIND":
        values = data.get("values") or [""]
        if not str(values[0]).isdigit():
            return 200, {"type": R_MESSAGE, "data": _eph("잘못된 비번 칸이에요.")}
        job = (_do_pw_bind, (app_id, token, gid, arg, int(values[0]), admin))
    elif action == "USER_ROLE_ADD":
        job = (_do_role_add, (app_id, token, gid, arg, admin))
    elif action == "USER_ROLE_ASK":
        job = (_do_role_ask, (app_id, token, gid, arg))
    else:  # USER_ROLE_RM
        job = (_do_role_rm, (app_id, token, gid, arg, admin))
    log(f"[사용자 관리] {action} 대상={arg} 관리자={user_id}")
    threading.Thread(target=job[0], args=job[1], daemon=True).start()
    return 200, {"type": R_DEFER_UPDATE}


LINKS = safe_link.SafeLinks(lambda mac: derive_device_hmac_key(HMAC_MASTER_KEY, mac),
                            lambda dsn, text: publish_mqtt(TOPIC_LINKS.format(dsn), text, retain=True), log)
# --- 금고 ↔ 디코 서버 연결 («/연결» — 처음 받은 사람 기준 처음 설정 · 규칙은 safe_link.py) ---------------------
def _link_interaction(inter, data, member, user_id, who, channel_id, app_id, token):
    """«/연결 ######» — 허용 채널·«금고 사용자» 역할을 보지 않는다(아직 연결 전이라 없다). «서버 관리» 권한만 본다."""
    gid = str(inter.get("guild_id") or "")
    if not gid:
        return 200, {"type": R_MESSAGE, "data": _eph("디코 서버 채널에서 쳐 주세요.")}
    if not safe_link.can_link(member.get("permissions")):
        log(f"[연결] 거부 — «서버 관리» 권한 없음 guild={gid} user_id={user_id} 이름={who}")
        return 200, {"type": R_MESSAGE, "data": _eph("**서버 관리** 권한이 있는 사람만 금고를 이 서버에 연결할 수 있어요.")}
    code = ""
    for opt in data.get("options") or []:
        if opt.get("name") == "코드":
            code = str(opt.get("value") or "")
    r = LINKS.try_code(gid, code)
    if not r["ok"]:
        log(f"[연결] 안 맞음 why={r['why']} guild={gid} user_id={user_id} 이름={who} 남은 시도={r.get('left')} "
            f"대기 요청={r.get('pending')} 기다림={r.get('wait')}")
        text = {"form": "연결 코드는 숫자 6자리예요. 금고 LCD 나 웹 화면에 뜬 숫자를 그대로 넣어 주세요.",
                "slow": f"여러 번 틀려서 잠시 막혔어요. {max(1, (r.get('wait') or 60) // 60)}분 뒤에 다시 해 주세요.",
                "nomatch": "코드가 맞지 않아요. 금고 LCD 나 웹 화면의 숫자를 다시 봐 주세요. 10분이 지났으면 웹의 **기기 설정**에서 새로 받아 주세요."
                }.get(r["why"], "코드를 확인하지 못했어요.")
        return 200, {"type": R_MESSAGE, "data": _eph(text)}
    log(f"[연결] 코드 맞음 dsn={r['dsn']} guild={gid} user_id={user_id} 이름={who} — 채널·역할을 만들고 금고에 알린다")
    threading.Thread(target=_link_finish, args=(app_id, token, gid, channel_id, r["dsn"], r["mac"], user_id, who),
                     daemon=True).start()
    return 200, {"type": R_DEFER_MESSAGE, "data": {"flags": 64}}


def _link_finish(app_id, token, gid, channel_id, dsn, mac, user_id, who):
    st, guild = _discord_req("GET", f"/guilds/{gid}")
    name = guild.get("name", "") if st == 200 and isinstance(guild, dict) else ""
    st, roles = _discord_req("GET", f"/guilds/{gid}/roles")
    if st == 200 and not any(r.get("name") == DISCORD_USER_ROLE_NAME for r in roles):
        st2, made = _discord_req("POST", f"/guilds/{gid}/roles", {"name": DISCORD_USER_ROLE_NAME, "mentionable": False},
                                 reason="금고 연결 · 금고를 다룰 사람 역할")
        log(f"[연결] «{DISCORD_USER_ROLE_NAME}» 역할 만들기 guild={gid} → {st2}")
    elif st != 200:
        log(f"[연결] 역할 목록을 못 읽음 guild={gid} → {st} {roles} — 역할은 관리자가 손으로 만든다")
    ch = ""
    st, chans = _discord_req("GET", f"/guilds/{gid}/channels")
    if st == 200:
        ch = next((c["id"] for c in chans if c.get("type") == 0 and c.get("name") == safe_link.CHANNEL_NAME), "")
        if not ch:
            st2, made = _discord_req("POST", f"/guilds/{gid}/channels", {"name": safe_link.CHANNEL_NAME, "type": 0},
                                     reason="금고 연결 · 금고 알림·조작 채널")
            ch = made.get("id", "") if st2 in (200, 201) and isinstance(made, dict) else ""
            log(f"[연결] #{safe_link.CHANNEL_NAME} 채널 만들기 guild={gid} → {st2}")
    ch = ch or channel_id              # 채널을 못 만들면 «/연결» 을 친 채널을 쓴다
    LINKS.bind(dsn, mac, gid, name, ch, user_id)
    payload = create_signed_payload("LINK_OK:" + safe_link.cut_name(name), "discord",
                                    dict(PAYLOAD_EXTRA_BASE, discord_user=user_id), target_mac=mac, target_dsn=dsn)
    sent = publish_mqtt(TOPIC_CMD, json.dumps(payload))
    log(f"[연결] 금고에 LINK_OK 보냄 dsn={dsn} 서버 이름={name!r} 발행={sent} nonce={payload['nonce']}")
    text = (f"연결했어요. 이제 <#{ch}> 채널에서 금고를 다루면 돼요. 금고 LCD에 DISCORD LINKED가 뜨면 끝이에요."
            if sent else "연결은 적어 뒀지만 금고에 알리지 못했어요. 금고가 서버에 붙어 있는지 보고 `/연결`을 다시 해 주세요.")
    _webhook("PATCH", app_id, token, data={"content": text, "allowed_mentions": NO_MENTIONS})


def _target_of(channel_id):
    """연결된 채널이면 그 금고 (mac, dsn) — 아니면 (None, None) = 기본 금고(DEFAULT_TARGET_*)."""
    hit = LINKS.for_channel(channel_id)
    return (hit[1], hit[0]) if hit else (None, None)

def _webcode_card(title, sub, body=None, buttons=None, color=0x5865F2):
    """🌐 웹 관리 코드 카드 — 누른 알림 설정 카드를 그 자리에서 «범위 고르기 → 코드 → 사라짐» 으로 바꾼다 (일회용 비밀번호 카드와 같은 틀).
    알림 설정 카드가 Components V2 라 이 카드도 V2 다 (V2 메시지는 content 로 고칠 수 없다). «나에게만» 은 처음 카드의 것이 그대로 간다."""
    parts = [{"type": 10, "content": f"**🌐 웹 관리 코드{title}**\n-# {sub}"}]
    if body:
        parts += [{"type": 14, "divider": True, "spacing": 1}, {"type": 10, "content": body}]
    if buttons:
        parts.append({"type": 1, "components": buttons})
    return {"flags": COMPONENTS_V2, "allowed_mentions": NO_MENTIONS,
            "components": [{"type": 17, "accent_color": color, "components": parts}]}


def _webcode_card_event(start_offset, tag, wait_sec):
    """코드 카드를 고칠 일 — 이 표식이 로그인에 쓰임·시간 다 됨·3번 틀려 지움·금고가 못 읽음, 또는 다른 표식이 새로 옴(REPLACED). 없으면 None."""
    found = []

    def on_row(row):
        ev, kv = row.get("event"), _kv(row.get("detail"))
        if ev in ("PIN_WEB_LOGIN", "PIN_WEB_CODE_EXPIRED", "PIN_WEB_CODE_BURNED", "PIN_WEB_CODE_BAD") and kv.get("tag") == tag:
            found.append(ev)
            return True
        if ev == "PIN_WEB_CODE_SET" and kv.get("tag") not in (None, tag):
            found.append("REPLACED")
            return True
        return False
    _follow_log(start_offset, max(0.0, wait_sec), on_row)
    return found[0] if found else None


def _watch_webcode_card(app_id, token, tag, scope_ko, until, start_offset, issued_at):
    """코드 카드를 띄운 뒤 (토큰이 사는 15분 안에서만) 코드가 쓰이거나·지나거나·지워지거나·새 코드로 바뀌면 숫자를 지우고 그 까닭을 적는다.
    금고가 끊겨 사건이 안 와도 코드가 사는 시간이 지나면 «시간이 지나 사라졌어요» 로 바꾼다 — 그 뒤엔 어차피 못 쓰는 코드다."""
    edit_end = issued_at + TEMP_PIN_CARD_EDIT_SEC
    ev = _webcode_card_event(start_offset, tag, min(until + 60, edit_end) - time.time())
    now = f"<t:{int(time.time())}:t>"
    text = {"PIN_WEB_LOGIN": f"{now}에 로그인에 쓰여 사라졌어요.",
            "PIN_WEB_CODE_EXPIRED": f"{safe_link.WEB_CODE_MINUTES}분 동안 쓰이지 않아 사라졌어요.",
            "PIN_WEB_CODE_BURNED": "같은 코드로 3번 틀려 금고가 지웠어요. 새로 받아 주세요.",
            "PIN_WEB_CODE_BAD": "금고가 코드를 읽지 못했어요. 새로 받아 주세요.",
            "REPLACED": "새 코드를 받아서 이 코드는 사라졌어요.",
            None: f"{safe_link.WEB_CODE_MINUTES}분이 지나 사라졌어요."}[ev]
    st, err = _webhook("PATCH", app_id, token, data=_webcode_card(
        f" · {scope_ko}", "나에게만 보임", text, color=0x99AAB5 if ev != "PIN_WEB_CODE_BURNED" else 0xED4245))
    log(f"[웹 관리 코드] 코드 카드에서 숫자 지움 표식={tag} 까닭={ev or '시간 지남(사건 없음)'} 디스코드={st}" + (f" 이유={err}" if err else ""))


# --- 웹 관리 코드 («🔔 알림 설정 › 🌐 웹 관리 코드» — 관리자만 · 식은 safe_link.py) -------------------------
#   누르면 알림 설정 카드가 그 자리에서 «범위 고르기» → «코드» 로 바뀌고, 코드가 쓰이면 숫자를 지우고 까닭을 적는다
#   (사용자 2026-12-01 «저 6자리 값이 사용되어서 로그인 되었으면 로그인을 했다는 식으로 변경하거나 삭제 하는게 일반적이지 않아?»)
def _web_code_interaction(action, key, grade, channel_id, user_id, who, app_id, token):
    if grade != "관리자":
        log(f"[웹 관리 코드] 거부 — 관리자 아님 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _eph("웹 관리 코드는 디스코드 관리자만 받을 수 있어요.")}
    if action == "WEB_CODE_ASK":
        return 200, {"type": R_UPDATE, "data": _webcode_card(
            "", "관리자만 · 나에게만 보임",
            "어디까지 쓸 코드인가요? **열기 포함**을 골라야 웹에서 금고를 열고 펌웨어를 올릴 수 있어요.",
            buttons=[{"type": 2, "style": 2, "label": "설정만", "custom_id": "safe:webcode:set"},
                     {"type": 2, "style": 4, "label": "열기 포함", "custom_id": "safe:webcode:all"}])}
    scope = "a" if key.endswith(":all") else "s"
    scope_ko = "열기 포함" if scope == "a" else "설정만"
    mac, dsn = _target_of(channel_id)
    mac, dsn = mac or DEFAULT_TARGET_MAC, dsn or DEFAULT_TARGET_DSN
    payload, code, tag = safe_link.web_code_payload(derive_device_hmac_key(HMAC_MASTER_KEY, mac), dsn, scope, "discord",
                                                     dict(PAYLOAD_EXTRA_BASE, discord_user=user_id))
    issued_at = time.time()
    start_offset = _log_size()   # 발행 «전» 위치부터 봐야 빠른 사건을 놓치지 않는다
    sent = publish_mqtt(TOPIC_CMD, json.dumps(payload))
    log(f"[웹 관리 코드] 보냄 dsn={dsn} 범위={scope_ko} 표식={tag} "
        f"{safe_link.WEB_CODE_MINUTES}분 발행={sent} nonce={payload['nonce']} user_id={user_id} 이름={who} (코드 값은 찍지 않음)")
    if not sent:
        return 200, {"type": R_UPDATE, "data": _webcode_card(
            f" · {scope_ko}", "못 만듦", "금고에 코드를 보내지 못했어요. 잠시 후 다시 눌러 주세요.", color=0xED4245)}
    until = int(issued_at) + safe_link.WEB_CODE_MINUTES * 60
    threading.Thread(target=_watch_webcode_card, daemon=True,
                     args=(app_id, token, tag, scope_ko, until, start_offset, issued_at)).start()
    return 200, {"type": R_UPDATE, "data": _webcode_card(
        f" · {scope_ko}", "나에게만 보임",
        f"# `{code}`\n{safe_link.WEB_CODE_MINUTES}분 안에 한 번 · 같은 Wi-Fi 에서 smart-safe-{dsn[-6:].lower()}.local 을 열고 "
        f"관리자 비번과 함께 넣어요\n-# <t:{until}:t> 까지 · 표식 {tag}", color=0x57F287)}


class SafeRequestHandler(http.server.BaseHTTPRequestHandler):
    def _send_json(self, status_code, data):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(status_code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path == "/health" or self.path == "/":
            self._send_json(200, {
                "status": "ok",
                "role": ROLE,
                "node": NODE_NAME,
                "timestamp": int(time.time()),
                "time_str": datetime.now().isoformat()
            })
        else:
            self._send_json(404, {"error": "Not Found"})

    def do_POST(self):
        # 게이트웨이 전용 보안 헤더 검증 (게이트웨이 외 직접 호출 차단)
        client_secret = self.headers.get("x-gateway-secret", "")
        if not hmac.compare_digest(client_secret.encode("utf-8"), GATEWAY_SECRET.encode("utf-8")):
            self._send_json(403, {
                "error": "Forbidden: Direct access not allowed.",
                "message": "This node can only be accessed via the Cloudflare Gateway."
            })
            return

        content_length = int(self.headers.get("Content-Length", 0))
        raw_bytes = self.rfile.read(content_length) if content_length > 0 else b"{}"

        if self.path == "/interactions":
            # 디스코드 서명은 본문 원문 바이트로 확인해야 하므로 글자로 바꾸기 전에 넘긴다
            status, body = handle_discord_interaction(raw_bytes, self.headers)
            self._send_json(status, body)
            return

        try:
            req_data = json.loads(raw_bytes.decode("utf-8"))
        except Exception:
            req_data = {}

        if self.path == "/cmd":
            action = str(req_data.get("action", req_data.get("cmd", ""))).upper()
            if action not in ALLOWED_ACTIONS:
                log(f"[명령 거부] 허용되지 않은 명령 action={action!r}")
                self._send_json(400, {"success": False, "error": f"허용 명령은 {', '.join(ALLOWED_ACTIONS)} 뿐입니다"})
                return
            payload = create_signed_payload(action, req_data.get("source", "api"), extra={"failover_active": True, "raw": req_data})
            log(f"[명령 접수] action={action} nonce={payload['nonce']} source={payload['source']}")
            success = publish_mqtt(TOPIC_CMD, json.dumps(payload))
            if success:
                self._send_json(200, {
                    "success": True,
                    "message": f"Command {action} signed & published to Cloud Mosquitto (Failover)",
                    "payload": payload
                })
            else:
                self._send_json(500, {"success": False, "error": "MQTT publish failed"})

        else:
            self._send_json(404, {"error": "Not Found"})

    def log_message(self, format, *args):
        # 요청 한 줄 (journald 에 바로 남게 flush)
        log(" - ".join(str(a) for a in args[:3]))

# ---------------------------------------------------------------------------
# 1순위로 되돌리기 (MQTT_FAILBACK) — 두 서버 코드는 같고, 보내는 것은 1순위 노드(FAILBACK_PRIMARY)뿐이다
# ---------------------------------------------------------------------------
# 금고는 wss://safe.hwaserbit.kr/mqtt 하나로 붙고, 워커는 접속을 맺는 순간에만 1순위·2순위를 고른다. 한 번 2순위에 붙은 연결은 끊기기
# 전까지 2순위에 남아, 1순위가 살아나도 돌아오지 않았다(2026-11-30 16:30 «🔁 복귀 · 서버» 카드 밑 패널이 «연결됨 · 클라우드»).
# 1순위 서버는 같은 노드 리스너의 기록(LISTENER_EVENT_LOG — 패널의 «연결됨 · ○○» 과 같은 근거: 실시간 ONLINE·사건이 온 브로커)을 따라가다,
# 금고가 2순위 브로커에 FAILBACK_AFTER_SEC 넘게 있고 잠김이면 그 브로커로 서명된 MQTT_FAILBACK 을 한 번 보낸다. 금고는 «받았다» 를 보내고
# 연결을 끊었다 다시 붙는다(펌웨어 processIncomingCommand) → 워커가 1순위로 넘긴다. 다시 붙는 동안 금고 태스크가 1~4초 멈출 수 있어
# 잠김일 때만 보낸다. 보낸 뒤 FAILBACK_GAP_SEC 동안은 다시 안 보낸다 (값은 에이전트 판단 — 사용자가 뒤집을 수 있음).
# 기록: 보냄(왜 · 값) · 결과(옮겨 붙음 / 그대로) · 안 보내는 이유가 바뀔 때 한 줄 (같은 이유는 되풀이하지 않는다).
FAILBACK_PRIMARY = "sspi"          # 되돌림을 보내는 노드 (NODE_LABEL)
FAILBACK_AFTER_SEC = 60            # 2순위에 이만큼 이어서 있으면 보낸다
FAILBACK_GAP_SEC = 600             # 보낸 뒤 다시 보내지 않는 시간
FAILBACK_RESULT_SEC = 60           # 보낸 뒤 이 안에 1순위로 안 오면 «그대로» 한 줄
FAILBACK_CHECK_SEC = 5             # 리스너 기록을 다시 보는 간격
FAILBACK_SEED_BYTES = 256 * 1024   # 시작할 때 리스너 기록 끝에서 읽는 양 (지금 금고가 어디 있는지 알려고)
_failback = {"where": None, "where_since": 0.0, "state": None, "sent_at": 0.0, "nonce": None, "result_logged": True,
             "why": None}


def _row_epoch(row, default):
    try:
        return datetime.fromisoformat(str(row.get("time"))).timestamp()
    except (TypeError, ValueError):
        return default


def _failback_row(row, now):
    """리스너 기록 한 줄 → 금고가 지금 붙은 브로커·상태. 시작 값(retained)과 옛 브로커의 늦은 OFFLINE 은 안 본다."""
    if row.get("device") != DEFAULT_TARGET_DSN:
        return
    fb = _failback
    if row.get("state") in STATE_KO:
        fb["state"] = row["state"]
    detail = row.get("detail")
    if detail in ("REMOTE_MQTT_FAILBACK", "REMOTE_MQTT_FAILBACK_REFUSED"):
        log(f"[되돌림] 금고 응답 {detail} 상태={row.get('state')} broker={row.get('broker')} (보낸 nonce={fb['nonce']})")
    broker = row.get("broker")
    if not broker or row.get("retained") in (True, "True", "true"):
        return
    msg = str(row.get("message", ""))
    if msg.startswith("옛 브로커의 늦은 OFFLINE"):
        return
    where = None if msg.startswith("OFFLINE 수신") else broker
    if where != fb["where"]:
        fb["where"], fb["where_since"] = where, _row_epoch(row, now)


def _failback_decide(now, local_ok):
    """보낼지 정한다 — 보냈으면 True. local_ok = 이 노드 브로커에 붙어 있음(금고가 옮겨 올 자리가 살아 있음)."""
    fb = _failback
    where, state = fb["where"], fb["state"]
    if fb["sent_at"] and not fb["result_logged"]:
        if where == FAILBACK_PRIMARY:
            log(f"[되돌림] 결과 — 금고가 1순위로 옮겨 붙음 ({now - fb['sent_at']:.0f}초 만에 · nonce={fb['nonce']})")
            fb["result_logged"] = True
        elif now - fb["sent_at"] >= FAILBACK_RESULT_SEC:
            log(f"[되돌림] 결과 — {FAILBACK_RESULT_SEC}초가 지나도 그대로 {where or '연결 없음'} (상태 {state} · nonce={fb['nonce']}) "
                f"— {FAILBACK_GAP_SEC // 60}분 안에는 다시 안 보냄")
            fb["result_logged"] = True
    stay = now - fb["where_since"] if fb["where_since"] else 0
    # 안 보내는 이유 = (이유 열쇠, 기록할 글) — 같은 열쇠면 다시 적지 않는다 (글 속 초는 매번 바뀌므로 열쇠로 가른다)
    if where is None or where == FAILBACK_PRIMARY:
        why = None                                   # 1순위에 있거나 연결 없음 — 할 일 없음 (기록 안 함)
    elif stay < FAILBACK_AFTER_SEC:
        why = None                                   # 막 옮겨 갔다 — 기다리는 중 (기록 안 함)
    elif state != "LOCKED":
        why = (f"state:{state}", f"금고 상태 {state} — 잠김일 때만 (2순위 {stay:.0f}초째)")
    elif fb["sent_at"] and now - fb["sent_at"] < FAILBACK_GAP_SEC:
        why = ("gap", None)                          # 보낸 뒤 기다림 — 보냄·결과 줄로 충분하다 (기록 안 함)
    elif not local_ok:
        why = ("local", "이 노드 브로커에 안 붙어 있음 — 금고가 옮겨 올 자리가 없음")
    else:
        payload = create_signed_payload("MQTT_FAILBACK", "failback", dict(PAYLOAD_EXTRA_BASE), *_target_of(None))
        fb["sent_at"], fb["nonce"], fb["result_logged"], fb["why"] = now, payload["nonce"], False, None
        ok = _dual_publish_remote(TOPIC_CMD, json.dumps(payload))
        log(f"[되돌림] 보냄 — 금고가 2순위({where})에 {stay:.0f}초째 · 상태 {state} · 기준 {FAILBACK_AFTER_SEC}초 · "
            f"그 브로커로 발행={ok} nonce={payload['nonce']}")
        return True
    key = why[0] if why else None
    if why and why[1] and key != fb["why"]:
        log(f"[되돌림] 안 보냄 — 금고가 2순위({where})에 있지만 {why[1]}")
    fb["why"] = key
    return False


def _failback_watch():
    """1순위 노드에서만 — 리스너 기록을 따라가며 _failback_decide 를 부른다 (데몬 스레드)."""
    if NODE_LABEL != FAILBACK_PRIMARY:
        return
    try:
        offset = max(0, os.path.getsize(LISTENER_EVENT_LOG) - FAILBACK_SEED_BYTES)
    except OSError:
        offset = 0
    seeded = False
    log(f"[되돌림] 지켜보기 시작 — 리스너 기록 {LISTENER_EVENT_LOG} · 2순위 {FAILBACK_AFTER_SEC}초 · 잠김일 때 · "
        f"다시 보내기 {FAILBACK_GAP_SEC}초 뒤")
    while True:
        now = time.time()
        try:
            if os.path.getsize(LISTENER_EVENT_LOG) < offset:   # 회전됨 — 새 파일 처음부터
                offset = 0
            with open(LISTENER_EVENT_LOG, "rb") as f:
                f.seek(offset)
                data = f.read()
            cut = data.rfind(b"\n") + 1
            for line in data[:cut].splitlines():
                try:
                    _failback_row(json.loads(line), now)
                except ValueError:
                    continue
            offset += cut
        except OSError:
            pass
        if not seeded:
            seeded = True
            fb = _failback
            log(f"[되돌림] 시작 값 — 금고 {fb['where'] or '모름'} · 상태 {fb['state'] or '모름'}")
        client = _backend.get("client")
        _failback_decide(now, bool(client and client.is_connected()))
        time.sleep(FAILBACK_CHECK_SEC)


def cli_debug(on):
    """명령줄 창구 — «python server.py --debug on|off» : 디버그 모드 명령을 서명해 보내고 금고 응답을 기다려 한 줄 JSON 으로 찍는다.
    디스코드 «🧪 디버그 모드» 단추와 같은 길(같은 명령·같은 응답 확인)이다. 컨테이너 안에서 돌린다 (서명키·브로커 계정이 거기 있다).
    부품을 움직이는 명령(열기·강제 작동)은 이 창구에 없다. 종료 코드 0 = 금고가 받음 · 1 = 못 보냄·응답 없음."""
    action = "DEBUG_ON" if on else "DEBUG_OFF"
    start_offset, sent_at = _log_size(), time.time()
    _note("ACTOR", "cli", "명령줄 창구", action=action, grade="관리자")   # 리스너 기록 카드의 «누가»
    payload = create_signed_payload(action, "cli", dict(PAYLOAD_EXTRA_BASE), *_target_of(None))
    log(f"[명령줄] {action} nonce={payload['nonce']}")
    sent = publish_mqtt(TOPIC_CMD, json.dumps(payload))
    row = _wait_for_safe_reply(action, start_offset, sent_at) if sent else None
    took = round(time.time() - sent_at, 1)
    out = {"action": action, "sent": sent, "replied": bool(row), "took_s": took,
           "state": row.get("state") if row else None, "broker": row.get("broker") if row else None}
    log(f"[명령줄 결과] {action} 보냄={sent} 응답={'있음' if row else '없음'} 걸린시간={took}s")
    print(json.dumps(out, ensure_ascii=False), flush=True)
    time.sleep(1.5)   # 상대 브로커 이중 발행(백그라운드)이 나갈 틈
    return 0 if row else 1


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == "--debug" and sys.argv[2] in ("on", "off"):
        sys.exit(cli_debug(sys.argv[2] == "on"))
    server = http.server.ThreadingHTTPServer(('0.0.0.0', PORT), SafeRequestHandler)
    log(f"SSPI Cloud Secondary Server running on 0.0.0.0:{PORT} (이중 발행 대상 {REMOTE_WSS_HOST})")
    closed = discord_closed_reason()
    log("디스코드 인터랙션 " + (f"닫힘 — {closed}" if closed else
        f"열림 (관리자 = 디스코드 관리자 권한, 금고 사용자 = «{DISCORD_USER_ROLE_NAME}» 역할, 허용 채널 {len(DISCORD_ALLOWED_CHANNEL_IDS)}개, 응답 확인 기록 {LISTENER_EVENT_LOG})"))
    start_backend_watch()      # 알림 설정·사용자 원장·금고 지문 표 맞추기 — 디스코드가 닫혀 있어도 금고 표는 맞춘다
    threading.Thread(target=_failback_watch, name="failback", daemon=True).start()   # 1순위 노드만 실제로 돈다
    if not closed:
        start_role_watch()
    server.serve_forever()
