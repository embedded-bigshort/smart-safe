#!/usr/bin/env python3
"""디버그 수집기(cloud/collector/collector.py) 시험 — 가짜 묶음을 넣어 DB 에 갈 줄과 사건 기록을 본다.

쓰는 법 (paho-mqtt 가 있는 파이썬으로):  python3 scripts/debug_collector_test.py
마지막 줄이 «통과: N개 중 N개» 면 합격이다. 브로커·DB·인터넷에는 아무것도 보내지 않는다 (DB 쓰기는 가로챈다).
"""
import base64
import importlib.util
import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TMP = tempfile.mkdtemp(prefix="collector-test-")
os.environ["EVENT_LOG"] = os.path.join(TMP, "debug-collector.jsonl")
spec = importlib.util.spec_from_file_location("collector", os.path.join(ROOT, "cloud", "collector", "collector.py"))
col = importlib.util.module_from_spec(spec)
spec.loader.exec_module(col)

results = []


def check(name, cond, seen=""):
    results.append(bool(cond))
    print(("✔ " if cond else "✘ ") + name + (f" — {seen}" if seen and not cond else ""))


def drain():
    out = []
    while not col.WRITER.q.empty():
        out.append(json.loads(col.WRITER.q.get_nowait()))
    return out


def events():
    with open(os.environ["EVENT_LOG"], encoding="utf-8") as f:
        return [json.loads(l) for l in f if l.strip()]


NOW_MS = int(col.time.time() * 1000)
DSN = "SSPI-SAFE-TEST01"

# 1. snap — 숫자·참거짓·글자
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 1, "up": 5000, "ts": NOW_MS, "st": "LOCKED", "st_n": 0,
                         "lid_raw": 0, "lid_mv": 42, "v12": True, "batt": False})
lines = drain()
by = {l["metric"]["__name__"]: l for l in lines if l["metric"]["__name__"] != "safe_info"}
check("숫자 값 → safe_<키>", by.get("safe_lid_mv", {}).get("values") == [42])
check("참거짓 → 1·0", by.get("safe_v12", {}).get("values") == [1] and by.get("safe_batt", {}).get("values") == [0])
check("금고 시각을 쓴다", by.get("safe_lid_mv", {}).get("timestamps") == [NOW_MS])
info = [l for l in lines if l["metric"]["__name__"] == "safe_info"]
check("글자 → safe_info{key,value}", any(l["metric"].get("key") == "st" and l["metric"].get("value") == "LOCKED" for l in info))
check("표에 dsn·broker", by["safe_lid_mv"]["metric"].get("dsn") == DSN and by["safe_lid_mv"]["metric"].get("broker") == "sscloud")
check("머리 칸(t·seq·ts)은 값으로 안 넣음", "safe_seq" not in by and "safe_ts" not in by)
check("처음 들어옴 사건", any(e["message"] == "값 묶음 들어옴" for e in events()))

# 2. fast — 비트 풀기·엣지·요약
bits = [0] * 1000
for i in range(100, 150):
    bits[i] = 1
for i in range(500, 503):
    bits[i] = 1
raw = bytearray(125)
for i, b in enumerate(bits):
    if b:
        raw[i >> 3] |= 1 << (i & 7)
b64 = base64.b64encode(bytes(raw)).decode()
zero = base64.b64encode(bytes(125)).decode()
col.on_debug("sscloud", {"t": "fast", "dsn": DSN, "seq": 2, "up": 6000, "t0": NOW_MS, "n": 1000, "lid": b64, "ot": zero,
                         "lid_fl": 4, "ot_fl": 0, "skip": 10})
lines = drain()
by = {l["metric"]["__name__"]: l for l in lines}
e = by.get("safe_fast_lid", {})
want_t = [NOW_MS, NOW_MS + 100, NOW_MS + 150, NOW_MS + 500, NOW_MS + 503, NOW_MS + 999]
check("엣지 = 처음·바뀐 순간·끝", e.get("timestamps") == want_t and e.get("values") == [0, 1, 0, 1, 0, 0], str(e)[:200])
check("1 인 비율", by.get("safe_fast_lid_high_pct", {}).get("values") == [5.3])
check("가장 길게 이어진 1·0", by.get("safe_fast_lid_maxhigh_ms", {}).get("values") == [50]
      and by.get("safe_fast_lid_maxlow_ms", {}).get("values") == [497])
check("안 바뀐 핀은 처음·끝만", by.get("safe_fast_ot", {}).get("values") == [0, 0])
check("요약 칸", by.get("safe_fast_skip", {}).get("values") == [10])

# 3. 순번 — 빠짐은 모아서, 처음부터면 사건
col._track(DSN).lost_since -= 120
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 7, "up": 7000, "ts": NOW_MS + 2000})
drain()
check("순번 빠짐 4개를 한 줄로", any(e["message"] == "값 묶음 빠짐" and e.get("lost") == 4 for e in events()))
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 1, "up": 800, "ts": NOW_MS + 9000})
drain()
check("순번이 처음부터 = 다시 켜짐 사건", any("순번이 처음부터" in e["message"] for e in events()))

# 4. 금고 카운터가 늘면 사건 (같은 값이면 안 적음)
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 2, "up": 2800, "q_drop": 0})
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 3, "up": 4800, "q_drop": 0})
col.on_debug("sscloud", {"t": "snap", "dsn": DSN, "seq": 4, "up": 6800, "q_drop": 3})
drain()
ev = [e for e in events() if e["message"] == "금고 카운터 늘어남 q_drop"]
check("카운터 늘어남 한 번만", len(ev) == 1 and ev[0].get("now") == 3, str(ev))

# 5. 금고 사건 — LOG 는 빼고, 디버그 켬은 기록
col.on_event("sscloud", {"device": DSN, "state": "LOG", "detail": "[뚜껑] 닫힘"})
col.on_event("sscloud", {"device": DSN, "state": "LOCKED", "detail": "REMOTE_DEBUG_ON", "ts": NOW_MS // 1000})
col.on_event("sscloud", {"device": DSN, "state": "POWER_LOST", "detail": "12V_LOST mv=1520 batt_s=30"})
lines = drain()
st = [(l["metric"]["state"], l["metric"]["detail"]) for l in lines if l["metric"]["__name__"] == "safe_event"]
check("사건 → safe_event (LOG 뺌 · detail 첫 낱말)", st == [("LOCKED", "REMOTE_DEBUG_ON"), ("POWER_LOST", "12V_LOST")], str(st))
check("디버그 켬 사건 기록", any(e["message"].startswith("디버그 모드 켬") for e in events()))

# 6. 끊김 — 브로커 상태는 바뀔 때만
col._broker_note("sspi", False, reason="connect_fail")
col._broker_note("sspi", False, reason="connect_fail")
check("못 붙는 브로커는 한 줄만", sum(1 for e in events() if e["message"].startswith("브로커 끊김·못 붙음 sspi")) == 1)

print(f"\n통과: {sum(results)}개 중 {len(results)}개" if all(results) else f"\n실패: {len(results) - sum(results)}개 (통과 {sum(results)}/{len(results)})")
sys.exit(0 if all(results) else 1)
