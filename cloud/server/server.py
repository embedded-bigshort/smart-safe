#!/usr/bin/env python3
"""
SSPI 스마트 금고 2순위 클라우드 핫스페어 제어 서버 (Secondary Cloud Node)
- 포트: 8000
- 역할:
  1. GET  /health       : 헬스체크 응답 (Cloudflare Gateway 타임아웃 감지용)
  2. POST /interactions : 디스코드 버튼·슬래시 — 서명 재확인·허용 사용자·정해 둔 명령(UNLOCK·SEAL·STATUS)만 발행
  3. POST /cmd          : 직접 제어 명령 수신 (JSON: {"action": "UNLOCK", ...})
- MQTT 브로커 연동: 내부 도커 네트워크 sscloud-mosquitto:1883 토픽 safe/cmd 발행
"""
import hashlib
import hmac
import http.server
import json
import os
import secrets
import threading
import time
import urllib.error
import urllib.request
from datetime import datetime
import paho.mqtt.client as paho_mqtt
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

def create_signed_payload(cmd, source, extra=None, target_mac=None, target_dsn=None):
    """타임스탬프, 8자리 논스, 동적 KDF 유도 서명을 결합해 무결성 패킷 생성"""
    timestamp = int(time.time())
    nonce = secrets.token_hex(4)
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
    except Exception as e:
        log(f"[이중 발행] 실패 → {REMOTE_WSS_HOST} topic={topic} mid={mid} "
            f"이유={type(e).__name__}: {e} 걸린시간={time.time() - started:.2f}s")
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
DISCORD_SLASH = {"금고": "PANEL", "열기": "UNLOCK", "잠금": "SEAL", "봉인": "SEAL", "상태": "STATUS"}
DISCORD_BUTTONS = {"safe:unlock": "CONFIRM_UNLOCK", "safe:unlock_confirm": "UNLOCK", "safe:seal": "SEAL",
                   "safe:status": "STATUS", "safe:settings": "SETTINGS", "safe:pref:warn": "PREF",
                   "safe:pref:activity": "PREF", "safe:pin": "PIN"}
# 명령마다 금고가 보내는 응답 이벤트의 detail (펌웨어 handleRemoteCommand 와 같은 값)
EXPECTED_DETAIL = {"UNLOCK": "REMOTE_VERIFIED_UNLOCK", "SEAL": "REMOTE_FORCE_SEAL", "STATUS": "STATUS_QUERY"}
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


def _settings_message(prefs, ephemeral=True):
    """알림 설정 카드 — 줄마다 설명 + 오른쪽 켜짐/꺼짐 버튼. 경보는 늘 켜짐(끌 수 없음)."""
    def row(title, sub, on, custom_id, locked=False):
        return {"type": 9, "components": [{"type": 10, "content": f"**{title}**\n-# {sub}"}],
                "accessory": {"type": 2, "style": 3 if on else 2, "label": "켜짐" if on else "꺼짐",
                              "custom_id": custom_id, "disabled": locked}}
    return {"flags": (EPHEMERAL if ephemeral else 0) | COMPONENTS_V2, "allowed_mentions": NO_MENTIONS, "components": [
        {"type": 17, "accent_color": 0x5865F2, "components": [
            {"type": 10, "content": "**🔔 알림 설정**\n-# 폰 알림 받을 항목 · 나에게만 보임"},
            {"type": 14, "divider": True, "spacing": 1},
            row("🚨 경보", "강제 개방 · 항상 받음", True, "safe:pref:alarm", locked=True),
            row("⚠️ 경고", "덜 닫힘·연결 끊김·비밀번호 5회 오류", prefs["warn"], "safe:pref:warn"),
            row("🔓 열림", "원격·키패드로 열 때 나를 부름", prefs["activity"], "safe:pref:activity")]}]}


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
    for ch in sorted(DISCORD_ALLOWED_CHANNEL_IDS):
        try:
            gid = str(_role_state.get(f"guild:{ch}") or _discord_get(f"/channels/{ch}").get("guild_id") or "")
            _role_state[f"guild:{ch}"] = gid
            ids = {r["id"] for r in _discord_get(f"/guilds/{gid}/roles") if r.get("name") == DISCORD_USER_ROLE_NAME}
        except Exception as e:
            _note_role_state(f"err:{ch}", f"채널 {ch} 의 역할 목록을 못 읽음 — 이전 값 유지 ({type(e).__name__}: {e})")
            continue
        _role_state.pop(f"err:{ch}", None)
        with _discord_lock:
            _role_ids[gid] = ids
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


def start_prefs_watch():
    """사람별 알림 설정(retained)을 로컬 브로커에서 계속 받아 둔다 — 설정 카드를 1.2초 안에 그리려고."""
    client = _new_mqtt_client("tcp")
    client.username_pw_set(MQTT_USER, MQTT_PASS)

    def on_connect(c, userdata, flags, rc, *args):
        c.subscribe(TOPIC_PANEL_PREFS.format("+"), 1)
        log(f"[알림 설정] 로컬 브로커 구독 시작 rc={getattr(rc, 'value', rc)}")

    def on_message(c, userdata, msg):
        uid = msg.topic.rsplit("/", 1)[-1]
        try:
            data = json.loads(msg.payload.decode("utf-8"))
        except Exception:
            return
        with _discord_lock:
            _prefs_cache[uid] = {k: bool(data.get(k, v)) for k, v in PREF_DEFAULT.items()}

    client.on_connect, client.on_message = on_connect, on_message
    client.reconnect_delay_set(min_delay=1, max_delay=30)
    client.connect_async(MQTT_HOST, int(MQTT_PORT), keepalive=30)
    client.loop_start()
    return client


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


def _wait_for_safe_reply(action, start_offset, sent_at):
    """리스너 기록에서 이 명령에 대한 금고 응답 이벤트를 찾는다. 찾으면 그 줄(dict), 없으면 None."""
    want = EXPECTED_DETAIL[action]
    offset = start_offset
    deadline = time.monotonic() + DISCORD_REPLY_WAIT_SEC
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
                    if row.get("device") == DEFAULT_TARGET_DSN and row.get("detail") == want:
                        return row
        except OSError:
            pass
        time.sleep(0.2)
    return None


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
    if itype == 2:
        key = f"/{data.get('name')}"
        action = DISCORD_SLASH.get(data.get("name"))
    elif itype == 3:
        key = data.get("custom_id")
        action = DISCORD_BUTTONS.get(data.get("custom_id"))
    else:
        key, action = f"type={itype}", None

    if action is None:
        log(f"[인터랙션 거부] 정해 둔 명령이 아님 {key} user_id={user_id}")
        return 200, {"type": R_MESSAGE, "data": _eph("정해 둔 명령이 아니라서 처리하지 않았어요.")}
    if channel_id not in DISCORD_ALLOWED_CHANNEL_IDS:
        # 허용 채널을 채울 때 이 줄의 channel_id 를 쓴다 (user_id 도 같이 남겨 한 번 눌러 둘 다 얻는다)
        log(f"[인터랙션 거부] 허용 안 한 채널 channel_id={channel_id} user_id={user_id} 이름={who} 명령={key}")
        return 200, {"type": R_MESSAGE, "data": _eph("이 채널에서는 금고를 다룰 수 없어요.")}
    grade = _grade(member, inter.get("guild_id"))
    if grade is None:
        log(f"[인터랙션 거부] 관리자 권한·«{DISCORD_USER_ROLE_NAME}» 역할 없음 user_id={user_id} 이름={who} 명령={key} "
            f"역할={member.get('roles')} channel_id={channel_id}")
        return 200, {"type": R_MESSAGE, "data": _eph(
            f"이 금고를 다룰 권한이 없어요. «{DISCORD_USER_ROLE_NAME}» 역할이 필요해요 — 서버 관리자에게 부탁해 주세요.")}
    with _discord_lock:
        known = user_id in _prefs_cache
    if not known:
        # 처음 다룬 사람 — 기본 알림 설정을 남겨 리스너가 경고·열림 알림 대상으로 알게 한다 (응답을 늦추지 않게 따로)
        threading.Thread(target=_set_prefs, args=(user_id, dict(PREF_DEFAULT)), daemon=True).start()
        log(f"[등록] 처음 다룬 사람 — 기본 알림 설정 저장 user_id={user_id} 이름={who} 등급={grade}")

    if action == "PANEL":
        _note("PANEL", user_id, who)
        threading.Thread(target=_delete_later, args=(app_id, token, 6), daemon=True).start()
        return 200, {"type": R_MESSAGE, "data": _eph("조작 카드를 맨 아래에 다시 띄울게요.")}
    if action == "CONFIRM_UNLOCK":
        log(f"[인터랙션] 열기 확인 물음 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _confirm_message()}
    if action == "PIN":
        log(f"[인터랙션] 임시 비밀번호 — 키패드 연결 전이라 안내만 user_id={user_id}")
        return 200, {"type": R_MESSAGE, "data": _eph("🔑 임시 비밀번호는 금고 키패드가 연결되면 쓸 수 있어요.")}
    if action == "SETTINGS":
        log(f"[인터랙션] 알림 설정 열기 user_id={user_id} 이름={who} 등급={grade}")
        return 200, {"type": R_MESSAGE, "data": _settings_message(_pref_of(user_id))}
    if action == "PREF":
        name = key.rsplit(":", 1)[-1]
        prefs = _pref_of(user_id)
        prefs[name] = not prefs[name]
        ok = _set_prefs(user_id, prefs)
        log(f"[알림 설정] {name}={prefs[name]} user_id={user_id} 이름={who} 발행={ok}")
        # 버튼 달린 메시지를 그 자리에서 고친다 (고칠 때는 «나에게만» 플래그를 다시 주지 않는다)
        return 200, {"type": R_UPDATE, "data": _settings_message(prefs, ephemeral=False)}

    mode = "confirm" if key == "safe:unlock_confirm" else ("slash" if itype == 2 else "card")
    if mode == "confirm":
        msg_id = str((inter.get("message") or {}).get("id", ""))
        if not _remember_once(_used_confirm_messages, msg_id):
            log(f"[인터랙션 거부] 이미 누른 열기 확인 버튼 message_id={msg_id} user_id={user_id}")
            return 200, {"type": R_UPDATE, "data": {"content": "이미 누른 확인이에요. 다시 열려면 조작 카드에서 열기를 눌러 주세요.",
                                                    "components": [], "allowed_mentions": NO_MENTIONS}}

    start_offset = _log_size()   # 발행 «전» 위치부터 봐야 빠른 응답을 놓치지 않는다
    sent_at = time.time()
    _note("ACTOR", user_id, who, action=action, grade=grade)          # 명령보다 먼저 — 리스너가 이름을 먼저 받게
    payload = create_signed_payload(action, "discord", dict(PAYLOAD_EXTRA_BASE, discord_user=user_id))
    log(f"[인터랙션] {key} → {action} mode={mode} nonce={payload['nonce']} user_id={user_id} 이름={who} 등급={grade}")
    if not publish_mqtt(TOPIC_CMD, json.dumps(payload)):
        fail = "명령을 보내지 못했어요. 잠시 후 다시 눌러 주세요."
        if mode == "confirm":
            return 200, {"type": R_UPDATE, "data": {"content": fail, "components": [], "allowed_mentions": NO_MENTIONS}}
        return 200, {"type": R_MESSAGE, "data": _eph(fail)}
    threading.Thread(target=_after_command, daemon=True,
                     args=(app_id, token, mode, action, start_offset, sent_at, payload["nonce"])).start()
    if mode == "confirm":
        return 200, {"type": R_UPDATE, "data": {"content": "🔓 여는 중…", "components": [],
                                                "allowed_mentions": NO_MENTIONS}}
    if mode == "card":
        return 200, {"type": R_DEFER_UPDATE}          # 카드는 리스너가 고친다 — 여기서는 받았다는 표시만
    return 200, {"type": R_DEFER_MESSAGE, "data": {"flags": EPHEMERAL}}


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

if __name__ == '__main__':
    server = http.server.ThreadingHTTPServer(('0.0.0.0', PORT), SafeRequestHandler)
    log(f"SSPI Cloud Secondary Server running on 0.0.0.0:{PORT} (이중 발행 대상 {REMOTE_WSS_HOST})")
    closed = discord_closed_reason()
    log("디스코드 인터랙션 " + (f"닫힘 — {closed}" if closed else
        f"열림 (관리자 = 디스코드 관리자 권한, 금고 사용자 = «{DISCORD_USER_ROLE_NAME}» 역할, 허용 채널 {len(DISCORD_ALLOWED_CHANNEL_IDS)}개, 응답 확인 기록 {LISTENER_EVENT_LOG})"))
    if not closed:
        start_prefs_watch()
        start_role_watch()
    server.serve_forever()
