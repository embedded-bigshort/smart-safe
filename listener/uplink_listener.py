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
- 등급: FORCED_ENTRY_ALARM = ALERT · AJAR_WARNING·60초 넘은 끊김 = WARN · 나머지 = INFO.
- 경보 훅(trigger_emergency_alert)은 자리만 두었다. 디스코드 연동이 보류 중이라 지금은 기록만 한다.

기록:
- 사람용 한 줄은 표준 출력(라즈베리파이 = journald, sscloud = docker logs).
- 기계용 한 줄 JSON 은 EVENT_LOG(기본 ./logs/sspi-events.jsonl, 2MB × 5개 회전).
- 아무 일도 없는 폴링·하트비트는 적지 않는다.
"""
import json
import logging
import os
import signal
import sys
import threading
import time
from collections import deque
from datetime import datetime, timedelta, timezone
from logging.handlers import RotatingFileHandler

import paho.mqtt.client as paho_mqtt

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

TOPIC_EVENT = "safe/01/event"
TOPIC_STATUS = "safe/01/status"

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
        self.last_alert_at = 0.0


_lock = threading.Lock()
_devices = {}
_recent_payloads = deque(maxlen=32)   # 같은 이벤트가 두 번 오면(QoS 1 재전송 등) 한 번만 기록


def _dev(device):
    if device not in _devices:
        _devices[device] = DeviceState()
    return _devices[device]


def trigger_emergency_alert(device, state, detail, level="ALERT"):
    """경보 훅 자리. 디스코드 연동이 보류 중이라 지금은 기록만 한다 (쿨다운 ALERT_COOLDOWN_SEC).
    level 은 경보를 부른 사건의 등급을 그대로 따른다 (끊김 = WARN, 강제 개방 = ALERT)."""
    d = _dev(device)
    if d.last_alert_at and time.monotonic() - d.last_alert_at < ALERT_COOLDOWN_SEC:
        record("INFO", device, "경보 훅 쿨다운 중 — 이번 건은 발송 생략", state=state)
        return
    d.last_alert_at = time.monotonic()
    record(level, device, "경보 훅 호출 (디스코드 연동 보류 중 — 발송 없이 기록만)", state=state, detail=detail)


def _mark_live(d, device, broker):
    """이 브로커에서 실시간 신호가 왔다 = 금고가 지금 여기 붙어 있다."""
    if d.offline_warned:
        gap = int(time.monotonic() - d.offline_since) if d.offline_since else None
        record("INFO", device, f"연결 끊김 해소 — 다시 연결됨", broker=broker, gap_sec=gap)
    elif d.active_broker and d.active_broker != broker:
        record("INFO", device, f"브로커 전환 {d.active_broker} → {broker}", broker=broker)
    d.active_broker = broker
    d.online = True
    d.offline_since = None
    d.offline_broker = None
    d.offline_warned = False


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
            d.offline_broker = broker
            d.offline_warned = False
            record("INFO", device, f"OFFLINE 수신 — {OFFLINE_GRACE_SEC}초 동안 다시 붙는지 지켜봄", broker=broker)
        else:
            record("INFO", device, f"알 수 없는 상태 메시지 {state}", broker=broker)


def on_event(broker, payload, raw, retained):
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
        prev = d.state
        d.state = state
        common = dict(broker=broker, detail=detail, uptime=payload.get("uptime"),
                      device_ts=payload.get("ts"), queued=payload.get("queued", False))
        ts = payload.get("ts")
        if isinstance(ts, (int, float)) and time.time() - ts > 30:
            # 금고에서 일어난 지 30초 넘게 지나 도착함 — 이 줄의 시각은 «받은 시각» 이다
            common["late_sec"] = int(time.time() - ts)
        if state == "FORCED_ENTRY_ALARM":
            if prev == "FORCED_ENTRY_ALARM":
                record("INFO", device, "강제 개방 경보 상태 지속", state=state, **common)
            else:
                record("ALERT", device, "침입 감지: FORCED_ENTRY_ALARM", state=state, **common)
                trigger_emergency_alert(device, state, detail)
        elif state == "AJAR_WARNING":
            record("WARN", device, "덜 닫힘 경고: AJAR_WARNING", state=state, **common)
            trigger_emergency_alert(device, state, detail, level="WARN")
        else:
            record("INFO", device, f"상태 {state}", state=state, prev=prev, **common)


def offline_watch():
    """OFFLINE 유예가 지났는지 1초마다 본다 (넘었을 때만 기록 — 평소에는 아무것도 안 남긴다)."""
    while True:
        time.sleep(1)
        with _lock:
            for device, d in _devices.items():
                if d.online is False and d.offline_since and not d.offline_warned \
                        and time.monotonic() - d.offline_since >= OFFLINE_GRACE_SEC:
                    d.offline_warned = True
                    record("WARN", device, f"금고 연결 끊김 — {OFFLINE_GRACE_SEC}초 동안 어느 브로커에서도 ONLINE 없음",
                           broker=d.active_broker, offline_sec=int(time.monotonic() - d.offline_since))
                    trigger_emergency_alert(device, "OFFLINE", "no ONLINE within grace", level="WARN")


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
            c.subscribe([(TOPIC_EVENT, 1), (TOPIC_STATUS, 1)])
            record("INFO", "-", f"브로커 연결됨 {broker_name}", host=host,
                   session_present=getattr(flags, "session_present", None))
        else:
            record("WARN", "-", f"브로커 연결 거부 {broker_name}", host=host, reason=str(rc))

    def on_disconnect(c, userdata, flags, rc, props=None):
        record("WARN", "-", f"브로커 연결 끊김 {broker_name} — 자동 재접속", host=host, reason=str(rc))

    def on_message(c, userdata, msg):
        raw = msg.payload.decode("utf-8", "replace")
        try:
            payload = json.loads(raw)
        except Exception:
            record("WARN", "?", "JSON 이 아닌 메시지 — 버림", broker=broker_name, topic=msg.topic, raw=raw[:120])
            return
        if msg.topic == TOPIC_STATUS:
            on_status(broker_name, payload, msg.retain)
        else:
            on_event(broker_name, payload, raw, msg.retain)

    client.on_connect = on_connect
    client.on_disconnect = on_disconnect
    client.on_message = on_message
    client.connect_async(host, port, keepalive=30)
    client.loop_start()
    return client


def main():
    record("INFO", "-", "리스너 시작", node=NODE_NAME, local=f"{LOCAL_BROKER_NAME}@{LOCAL_MQTT_HOST}:{LOCAL_MQTT_PORT}",
           remote=f"{REMOTE_BROKER_NAME}@wss://{REMOTE_WSS_HOST}/mqtt", grace_sec=OFFLINE_GRACE_SEC, log=EVENT_LOG)
    clients = [
        make_client(LOCAL_BROKER_NAME, LOCAL_MQTT_HOST, LOCAL_MQTT_PORT, "tcp"),
        make_client(REMOTE_BROKER_NAME, REMOTE_WSS_HOST, 443, "websockets"),
    ]
    threading.Thread(target=offline_watch, daemon=True).start()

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
