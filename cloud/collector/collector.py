#!/usr/bin/env python3
"""금고 전체 디버그 모드 수집기 — safe/01/debug 값 묶음을 받아 시계열 DB(VictoriaMetrics)에 넣는다.

금고가 디버그 모드일 때 보내는 묶음(펌웨어 include/debug_telemetry.h):
  snap(2초) · info(10초) · mod·fpnv(30초) — 키 하나 = 값 하나. 숫자·참거짓은 시계열 safe_<키>{dsn,broker} 로,
  글자(Wi-Fi 이름·IP·펌웨어 판·리셋 이유 등)는 safe_info{dsn,broker,key,value} = 1 로 넣는다.
  fast(1 kHz 뚜껑·걸쇠 비트, 바뀐 초만) — 날값이 바뀐 순간(엣지)만 safe_fast_lid·safe_fast_ot 로 넣고(앞뒤 끝 포함),
  묶음마다 요약(바뀜 수·1 인 비율·가장 길게 이어진 1·0)을 safe_fast_* 로 넣는다.
금고 사건(safe/01/event, 시리얼 기록 LOG 는 뺌)도 safe_event{dsn,broker,state,detail} = 1 로 넣는다 — 값과 상태 전이를 한 시간축에서 보려고.
어느 브로커로 들어왔는지가 곧 금고가 붙은 브로커다(broker 표).

기록(사건 단위 — 아무 일 없는 묶음은 적지 않는다): EVENT_LOG(한 줄 JSON, 2MB × 5 회전) + 표준 출력 한 줄.
  수집기 시작 · 브로커 붙음/끊김/거부(같은 상태는 한 번만) · 값 묶음 들어오기 시작/끊김(SILENCE_SEC)/다시 들어옴 ·
  금고 순번이 처음부터(다시 켜짐·디버그 다시 켬) · 순번 빠짐(분마다 모아서 한 줄) · 금고 카운터가 늘어남(칸 넘침·크기 넘침·
  아날로그 끔 등) · 디버그 켬/끔 사건 · DB 쓰기 실패/회복(실패 동안 쌓인 줄·버린 줄).
"""
import base64
import datetime as dt
import json
import logging
import os
import queue
import re
import signal
import threading
import time
import urllib.error
import urllib.request
from logging.handlers import RotatingFileHandler

import paho.mqtt.client as paho_mqtt

NODE_NAME = os.environ.get("NODE_NAME", "sscloud")
LOCAL_BROKER_NAME = os.environ.get("LOCAL_BROKER_NAME", "sscloud")
LOCAL_MQTT_HOST = os.environ.get("LOCAL_MQTT_HOST", "sscloud-mosquitto")
LOCAL_MQTT_PORT = int(os.environ.get("LOCAL_MQTT_PORT", "1883"))
REMOTE_BROKER_NAME = os.environ.get("REMOTE_BROKER_NAME", "sspi")
REMOTE_WSS_HOST = os.environ.get("REMOTE_WSS_HOST", "")          # 비우면 상대 브로커는 안 붙는다
MQTT_USER = os.environ.get("MQTT_USER", "")
MQTT_PASS = os.environ.get("MQTT_PASS", "")
VM_URL = os.environ.get("VM_URL", "http://sscloud-tsdb:8428").rstrip("/")
EVENT_LOG = os.environ.get("EVENT_LOG", os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs", "debug-collector.jsonl"))

KST = dt.timezone(dt.timedelta(hours=9))
TOPIC_DEBUG = "safe/01/debug"
TOPIC_EVENT = "safe/01/event"
SILENCE_SEC = 20          # 값 묶음이 이만큼 안 오면 «끊김» 한 줄 (snap 이 2초마다라 열 장 넘게 빠진 것)
FLUSH_SEC = 1.0           # DB 에 모아 쓰는 간격
FLUSH_LINES = 3000        # 이만큼 모이면 간격을 안 기다리고 쓴다
PENDING_MAX = 200000      # DB 가 죽은 동안 들고 있는 줄 상한 (넘으면 오래된 것부터 버리고 센다)
SEQ_LOG_SEC = 60          # 순번 빠짐은 이 간격으로 모아 한 줄
COUNTERS_WATCH = ("q_drop", "dbg_over", "dbg_pubfail", "fast_ovr", "adc_bad", "log_drop", "pend_drop", "mq_disc", "mq_err")
HEAD_KEYS = {"t", "dsn", "seq", "up", "ts"}
FAST_KEYS = {"lid", "ot"}

# ---------------------------------------------------------------- 기록
os.makedirs(os.path.dirname(EVENT_LOG), exist_ok=True)
_log = logging.getLogger("debug-collector")
_log.setLevel(logging.INFO)
_h = RotatingFileHandler(EVENT_LOG, maxBytes=2 * 1024 * 1024, backupCount=5, encoding="utf-8")
_h.setFormatter(logging.Formatter("%(message)s"))
_log.addHandler(_h)


def record(level, message, **fields):
    """사건 한 건 = 사람용 한 줄(표준 출력) + 기계용 JSON 한 줄(EVENT_LOG)."""
    now = dt.datetime.now(KST).isoformat(timespec="seconds")   # 리스너 기록과 같은 한국 시각 (컨테이너는 UTC)
    row = {"time": now, "node": NODE_NAME, "level": level, "message": message, **fields}
    _log.info(json.dumps(row, ensure_ascii=False))
    extra = " ".join(f"{k}={v}" for k, v in fields.items())
    print(f"[{now}] [{level}] {message}" + (f" · {extra}" if extra else ""), flush=True)


# ---------------------------------------------------------------- DB 쓰기
class Writer:
    """VictoriaMetrics /api/v1/import (한 줄 = 시계열 하나의 값·시각 배열) 로 모아 쓴다."""

    def __init__(self):
        self.q = queue.Queue()
        self.pending = []
        self.failing = False
        self.fail_since = 0.0
        self.dropped = 0
        self.written = 0

    def add(self, name, labels, values, stamps):
        if not values:
            return
        m = {"__name__": name}
        m.update(labels)
        self.q.put(json.dumps({"metric": m, "values": values, "timestamps": stamps}, separators=(",", ":")))

    def run(self, stop):
        last = time.monotonic()
        while not stop.is_set():
            try:
                self.pending.append(self.q.get(timeout=0.2))
                while len(self.pending) < FLUSH_LINES:
                    self.pending.append(self.q.get_nowait())
            except queue.Empty:
                pass
            if self.pending and (time.monotonic() - last >= FLUSH_SEC or len(self.pending) >= FLUSH_LINES):
                last = time.monotonic()
                self.flush()
        self.flush()

    def flush(self):
        if not self.pending:
            return
        if len(self.pending) > PENDING_MAX:
            cut = len(self.pending) - PENDING_MAX
            self.pending = self.pending[cut:]
            self.dropped += cut
        body = ("\n".join(self.pending) + "\n").encode("utf-8")
        try:
            req = urllib.request.Request(f"{VM_URL}/api/v1/import", data=body, method="POST")
            with urllib.request.urlopen(req, timeout=10) as res:
                ok = 200 <= res.status < 300
                why = f"HTTP {res.status}"
        except urllib.error.HTTPError as e:
            ok, why = False, f"HTTP {e.code} {e.read()[:160].decode('utf-8', 'replace')}"
        except Exception as e:
            ok, why = False, f"{type(e).__name__}: {e}"
        if ok:
            if self.failing:
                record("INFO", "DB 쓰기 회복", down_sec=round(time.time() - self.fail_since, 1),
                       lines=len(self.pending), dropped_while_down=self.dropped)
                self.failing = False
                self.dropped = 0
            self.written += len(self.pending)
            self.pending = []
        elif not self.failing:
            self.failing = True
            self.fail_since = time.time()
            record("WARN", "DB 쓰기 실패 — 들고 있다가 다시 씀", url=VM_URL, why=why, lines=len(self.pending))


WRITER = Writer()


# ---------------------------------------------------------------- 금고별 상태 (끊김·순번·카운터)
class DeviceTrack:
    def __init__(self):
        self.last_rx = 0.0
        self.active = False
        self.seq = None
        self.lost = 0
        self.lost_since = time.time()
        self.counters = {}
        self.broker = None
        self.boots = None
        self.adc_off = None


_tracks = {}
_tlock = threading.Lock()


def _track(dsn):
    with _tlock:
        return _tracks.setdefault(dsn, DeviceTrack())


def _num(v):
    if isinstance(v, bool):
        return 1 if v else 0
    if isinstance(v, (int, float)):
        return v
    return None


def _stamp_ms(payload, now_ms):
    """금고 시각(ts · epoch ms)이 받은 시각에서 1시간 안이면 그것을, 아니면 받은 시각을 쓴다."""
    ts = payload.get("ts")
    if isinstance(ts, (int, float)) and abs(now_ms - ts) < 3600 * 1000:
        return int(ts)
    return now_ms


def _bits(b64, n):
    raw = base64.b64decode(b64)
    return [(raw[i >> 3] >> (i & 7)) & 1 for i in range(min(n, len(raw) * 8))]


def _runs(bits):
    """가장 길게 이어진 1·0 (샘플 수 = ms)."""
    best = {0: 0, 1: 0}
    cur, run = None, 0
    for b in bits:
        run = run + 1 if b == cur else 1
        cur = b
        if run > best[b]:
            best[b] = run
    return best


def _edges(bits, t0):
    """처음 · 바뀐 순간마다 · 끝 — (값들, 시각들)."""
    if not bits:
        return [], []
    vals, stamps = [bits[0]], [t0]
    for i in range(1, len(bits)):
        if bits[i] != bits[i - 1]:
            vals.append(bits[i])
            stamps.append(t0 + i)
    if stamps[-1] != t0 + len(bits) - 1:
        vals.append(bits[-1])
        stamps.append(t0 + len(bits) - 1)
    return vals, stamps


def on_debug(broker, payload):
    dsn = str(payload.get("dsn") or "?")
    kind = str(payload.get("t") or "?")
    now = time.time()
    now_ms = int(now * 1000)
    tr = _track(dsn)
    # 들어오기 시작 · 다시 들어옴
    if not tr.active:
        gap = round(now - tr.last_rx, 1) if tr.last_rx else None
        record("INFO", "값 묶음 들어옴" if gap is None else "값 묶음 다시 들어옴", dsn=dsn, broker=broker, kind=kind,
               seq=payload.get("seq"), up_ms=payload.get("up"), gap_sec=gap)
        tr.active = True
    if tr.broker and tr.broker != broker:
        record("INFO", "값 묶음이 다른 브로커로 옴", dsn=dsn, before=tr.broker, now=broker)
    tr.broker = broker
    tr.last_rx = now
    # 순번 — 처음부터면 금고가 다시 켜졌거나 디버그를 다시 켰다. 빈 것은 모아 센다
    seq = payload.get("seq")
    if isinstance(seq, int):
        if tr.seq is not None and seq <= tr.seq:
            record("INFO", "금고 순번이 처음부터 — 다시 켜졌거나 디버그를 다시 켬", dsn=dsn, before=tr.seq, now=seq,
                   up_ms=payload.get("up"))
            tr.counters = {}
        elif tr.seq is not None and seq > tr.seq + 1:
            tr.lost += seq - tr.seq - 1
        tr.seq = seq
    if tr.lost and now - tr.lost_since >= SEQ_LOG_SEC:
        record("WARN", "값 묶음 빠짐", dsn=dsn, lost=tr.lost, window_sec=round(now - tr.lost_since))
        tr.lost = 0
        tr.lost_since = now
    elif not tr.lost:
        tr.lost_since = now

    labels = {"dsn": dsn, "broker": broker}
    stamp = _stamp_ms(payload, now_ms)
    if kind == "fast":
        n = int(payload.get("n") or 0)
        t0 = payload.get("t0")
        t0 = int(t0) if isinstance(t0, (int, float)) and abs(now_ms - t0) < 3600 * 1000 else now_ms - n
        for pin in ("lid", "ot"):
            b64 = payload.get(pin)
            if not isinstance(b64, str):
                continue
            try:
                bits = _bits(b64, n)
            except Exception as e:
                record("WARN", "고속 묶음 비트를 못 풂", dsn=dsn, pin=pin, why=str(e))
                continue
            vals, stamps = _edges(bits, t0)
            WRITER.add(f"safe_fast_{pin}", labels, vals, stamps)
            runs = _runs(bits)
            WRITER.add(f"safe_fast_{pin}_high_pct", labels, [round(100.0 * sum(bits) / len(bits), 2)], [t0])
            WRITER.add(f"safe_fast_{pin}_maxhigh_ms", labels, [runs[1]], [t0])
            WRITER.add(f"safe_fast_{pin}_maxlow_ms", labels, [runs[0]], [t0])
        for k in ("lid_fl", "ot_fl", "skip"):
            v = _num(payload.get(k))
            if v is not None:
                WRITER.add(f"safe_fast_{k}", labels, [v], [t0])
        return

    WRITER.add("safe_rx_lag_ms", dict(labels, kind=kind), [now_ms - stamp], [now_ms])
    for k, v in payload.items():
        if k in HEAD_KEYS or k in FAST_KEYS:
            continue
        nv = _num(v)
        if nv is not None:
            WRITER.add(f"safe_{k}", labels, [nv], [stamp])
        elif isinstance(v, str):
            WRITER.add("safe_info", dict(labels, key=k, value=v[:80]), [1], [stamp])
    WRITER.add("safe_up_ms", labels, [payload.get("up") or 0], [stamp])

    # 금고 카운터가 늘어남 — 사람이 볼 일 (같은 키는 늘 때만)
    for k in COUNTERS_WATCH:
        v = payload.get(k)
        if isinstance(v, int) and not isinstance(v, bool):
            before = tr.counters.get(k)
            if before is not None and v > before:
                record("WARN", f"금고 카운터 늘어남 {k}", dsn=dsn, before=before, now=v, kind=kind)
            tr.counters[k] = v
    if "adc_off" in payload and payload["adc_off"] != tr.adc_off:
        if payload["adc_off"]:
            record("WARN", "금고가 아날로그 읽기를 껐음 (IO34 되돌림 어긋남)", dsn=dsn, adc_bad=payload.get("adc_bad"))
        tr.adc_off = payload["adc_off"]
    if kind == "info" and payload.get("boots") != tr.boots:
        if tr.boots is not None:
            record("INFO", "금고가 디버그 켠 채 다시 부팅", dsn=dsn, boots=payload.get("boots"), reset=payload.get("reset"),
                   brownouts=payload.get("brownouts"), fw=payload.get("fw"))
        tr.boots = payload.get("boots")


_DETAIL_KEY = re.compile(r"[ =(:,]")


def on_event(broker, payload):
    state = str(payload.get("state") or "?")
    if state == "LOG":
        return
    dsn = str(payload.get("dsn") or payload.get("device") or "?")
    detail = str(payload.get("detail") or "")
    now_ms = int(time.time() * 1000)
    key = _DETAIL_KEY.split(detail, 1)[0][:40] or "-"
    WRITER.add("safe_event", {"dsn": dsn, "broker": broker, "state": state[:40], "detail": key}, [1],
               [_stamp_ms({"ts": payload.get("ts") * 1000 if isinstance(payload.get("ts"), (int, float)) else None}, now_ms)])
    if detail in ("REMOTE_DEBUG_ON", "REMOTE_DEBUG_OFF"):
        record("INFO", "디버그 모드 " + ("켬" if detail == "REMOTE_DEBUG_ON" else "끔") + " (금고 응답)", dsn=dsn,
               broker=broker, state=state)


# ---------------------------------------------------------------- 브로커
_broker_state = {}


def _broker_note(name, ok, **fields):
    """같은 상태는 한 번만 적는다 (붙지 못하는 상대 브로커가 30초마다 줄을 쌓지 않게)."""
    if _broker_state.get(name) == ok:
        return
    _broker_state[name] = ok
    record("INFO" if ok else "WARN", f"브로커 {'붙음' if ok else '끊김·못 붙음'} {name}", **fields)


def make_client(broker_name, host, port, transport):
    c = paho_mqtt.Client(paho_mqtt.CallbackAPIVersion.VERSION2, client_id=f"debug-collector-{NODE_NAME}-on-{broker_name}",
                         clean_session=True, transport=transport)
    c.username_pw_set(MQTT_USER, MQTT_PASS)
    if transport == "websockets":
        c.tls_set()
        c.ws_set_options(path="/mqtt")
    c.reconnect_delay_set(min_delay=1, max_delay=30)

    def on_connect(cl, userdata, flags, rc, props=None):
        if rc == 0:
            cl.subscribe([(TOPIC_DEBUG, 0), (TOPIC_EVENT, 1)])
            _broker_note(broker_name, True, host=host)
        else:
            _broker_note(broker_name, False, host=host, reason=str(rc))

    def on_disconnect(cl, userdata, flags, rc, props=None):
        _broker_note(broker_name, False, host=host, reason=str(rc))

    def on_connect_fail(cl, userdata):
        _broker_note(broker_name, False, host=host, reason="connect_fail")

    def on_message(cl, userdata, msg):
        try:
            payload = json.loads(msg.payload.decode("utf-8", "replace"))
        except Exception:
            return
        if not isinstance(payload, dict):
            return
        try:
            if msg.topic == TOPIC_DEBUG:
                on_debug(broker_name, payload)
            elif msg.topic == TOPIC_EVENT and not msg.retain:
                on_event(broker_name, payload)
        except Exception as e:   # 묶음 하나가 이상해도 수집기는 계속
            record("WARN", "묶음 처리 오류 — 버림", broker=broker_name, topic=msg.topic, why=f"{type(e).__name__}: {e}")

    c.on_connect = on_connect
    c.on_disconnect = on_disconnect
    c.on_connect_fail = on_connect_fail
    c.on_message = on_message
    c.connect_async(host, port, keepalive=30)
    c.loop_start()
    return c


def silence_watch(stop):
    while not stop.wait(5):
        now = time.time()
        with _tlock:
            items = list(_tracks.items())
        for dsn, tr in items:
            if tr.active and now - tr.last_rx >= SILENCE_SEC:
                tr.active = False
                record("WARN", "값 묶음 끊김 — 디버그를 껐거나 금고가 끊김", dsn=dsn, broker=tr.broker,
                       last_seq=tr.seq, silent_sec=round(now - tr.last_rx, 1))


def main():
    record("INFO", "수집기 시작", local=f"{LOCAL_BROKER_NAME}@{LOCAL_MQTT_HOST}:{LOCAL_MQTT_PORT}",
           remote=f"{REMOTE_BROKER_NAME}@wss://{REMOTE_WSS_HOST}/mqtt" if REMOTE_WSS_HOST else "없음", db=VM_URL, log=EVENT_LOG)
    stop = threading.Event()
    threading.Thread(target=WRITER.run, args=(stop,), name="writer", daemon=True).start()
    threading.Thread(target=silence_watch, args=(stop,), name="silence", daemon=True).start()
    clients = [make_client(LOCAL_BROKER_NAME, LOCAL_MQTT_HOST, LOCAL_MQTT_PORT, "tcp")]
    if REMOTE_WSS_HOST:
        clients.append(make_client(REMOTE_BROKER_NAME, REMOTE_WSS_HOST, 443, "websockets"))

    def _stop(signum, frame):
        record("INFO", f"수집기 종료 신호 {signal.Signals(signum).name}", written=WRITER.written)
        stop.set()

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    stop.wait()
    for c in clients:
        c.disconnect()
        c.loop_stop()
    time.sleep(0.5)


if __name__ == "__main__":
    main()
