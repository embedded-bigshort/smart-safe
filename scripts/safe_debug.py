#!/usr/bin/env python3
"""금고 전체 디버그 모드 창구 — 명령 한 번으로 켜고 끄고, 시계열 DB 에 쌓인 값을 뽑아 보고 판정한다.

펌웨어 = include/debug_telemetry.h · 수집기·DB = cloud/collector · cloud/docker-compose.yml (sscloud-tsdb·sscloud-debug-collector).
이 스크립트는 sscloud 서버에 ssh 로 들어가 일한다 — 켜기·끄기는 서버 컨테이너의 «server.py --debug on|off»(서명·발행·응답 확인),
값은 서버 안에서만 열린 DB(127.0.0.1:8428)를 curl 로 읽는다. 열기·솔레노이드처럼 부품을 움직이는 명령은 없다.

쓰는 법:
  python3 scripts/safe_debug.py on | off               디버그 모드 켜기·끄기 (금고 응답까지 기다림)
  python3 scripts/safe_debug.py status                 켜졌나 · 마지막 묶음 · 판 · 가동 시간 · 브로커 · 수집기 사건 몇 줄
  python3 scripts/safe_debug.py now [--grep lid]       가장 최근 값 전부 (묶음 종류별)
  python3 scripts/safe_debug.py stats --from -15m [--to now] [--grep mv]   구간 통계 (개수·최소·최대·평균·마지막)
  python3 scripts/safe_debug.py series lid_mv --from -5m [--csv]           값 하나의 시계열 (safe_ 는 빼고 써도 됨)
  python3 scripts/safe_debug.py fast --from -5m [--pin lid] [--edges 40]   1 kHz 고속 샘플 — 초마다 요약 · 바뀐 순간
  python3 scripts/safe_debug.py events [--from -1h]    금고 사건(상태 전이) + 수집기 사건 기록
  python3 scripts/safe_debug.py judge --from 10:30 --to 10:50 [--md]       전수 점검 — 항목마다 정상·이상·판정 불가
시각: now · -30s · -15m · -2h · -1d · 10:30 · 10:30:15 (오늘) · 2026-11-30 10:30
환경: SAFE_DEBUG_HOST (기본 s5a-tunnel.s5a) · SAFE_DEBUG_DSN (기본 SSPI-SAFE-E2DC70)
"""
import argparse
import datetime as dt
import json
import os
import re
import shlex
import subprocess
import sys
import time

HOST = os.environ.get("SAFE_DEBUG_HOST", "s5a-tunnel.s5a")
DSN = os.environ.get("SAFE_DEBUG_DSN", "SSPI-SAFE-E2DC70")
VM = "http://127.0.0.1:8428"
SERVER_CONTAINER = "sscloud-server"
COLLECTOR_CONTAINER = "sscloud-debug-collector"
COLLECTOR_LOG = "/app/logs/debug-collector.jsonl"
STATE_NAMES = ["LOCKED", "OPENING_WINDOW", "SOLENOID_ACTIVE", "OPEN", "CLOSING", "AJAR_WARNING", "FORCED_ENTRY"]
KST = dt.timezone(dt.timedelta(hours=9))


# ---------------------------------------------------------------- 바탕
def ssh(cmd, timeout=60):
    """원격 명령 하나 — 상한을 손으로 건다 (연결이 죽으면 ServerAlive 로 끊긴다)."""
    argv = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=8", "-o", "ServerAliveInterval=15",
            "-o", "ServerAliveCountMax=2", HOST, cmd]
    try:
        r = subprocess.run(argv, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        sys.exit(f"[창구] {HOST} 명령이 {timeout}초 안에 안 끝남: {cmd[:80]}")
    if r.returncode != 0 and not r.stdout:
        sys.exit(f"[창구] {HOST} 명령 실패 (코드 {r.returncode}): {r.stderr.strip()[:300]}")
    return r


def parse_time(s, now=None):
    """시각 글자 → epoch 초."""
    now = now or time.time()
    s = (s or "now").strip()
    if s == "now":
        return now
    m = re.fullmatch(r"-(\d+(?:\.\d+)?)([smhd])", s)
    if m:
        return now - float(m.group(1)) * {"s": 1, "m": 60, "h": 3600, "d": 86400}[m.group(2)]
    today = dt.datetime.fromtimestamp(now, KST).date()
    for fmt in ("%H:%M", "%H:%M:%S"):
        try:
            t = dt.datetime.strptime(s, fmt).time()
            return dt.datetime.combine(today, t, KST).timestamp()
        except ValueError:
            pass
    for fmt in ("%Y-%m-%d %H:%M", "%Y-%m-%d %H:%M:%S", "%Y-%m-%dT%H:%M", "%Y-%m-%dT%H:%M:%S"):
        try:
            return dt.datetime.strptime(s, fmt).replace(tzinfo=KST).timestamp()
        except ValueError:
            pass
    sys.exit(f"[창구] 시각을 못 읽음: {s!r} (예: now · -15m · 10:30 · 2026-11-30 10:30)")


def hhmmss(ms):
    return dt.datetime.fromtimestamp(ms / 1000, KST).strftime("%H:%M:%S.%f")[:-3]


def export(start, end, match=None):
    """DB 에서 날값을 그대로 꺼낸다 — [(이름, 표 dict, [(ms, 값)…])]."""
    match = match or '{__name__=~"safe_.*",dsn="%s"}' % DSN
    q = (f"curl -sG --max-time 50 {VM}/api/v1/export --data-urlencode {shlex.quote('match[]=' + match)} "
         f"--data-urlencode start={start:.3f} --data-urlencode end={end:.3f}")
    r = ssh(q, timeout=70)
    out = []
    for line in r.stdout.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        d = json.loads(line)
        m = d["metric"]
        name = m.pop("__name__")
        pts = sorted(zip(d.get("timestamps", []), d.get("values", [])))
        out.append((name, m, pts))
    return out


def short(name):
    return name[5:] if name.startswith("safe_") else name


def series_map(rows):
    """{짧은 이름: [(ms, 값)…]} — info·event·fast 엣지처럼 표가 갈리는 것은 따로 둔다."""
    vals, info, events, fast = {}, {}, [], {}
    for name, labels, pts in rows:
        if name == "safe_info":
            info.setdefault(labels.get("key"), []).extend((t, labels.get("value")) for t, _ in pts)
        elif name == "safe_event":
            events.extend((t, labels.get("state"), labels.get("detail")) for t, _ in pts)
        elif name in ("safe_fast_lid", "safe_fast_ot"):
            fast.setdefault(name[10:], []).extend(pts)
        else:
            k = short(name)
            if labels.get("kind"):
                k = f"{k}[{labels['kind']}]"
            vals.setdefault(k, []).extend(pts)
    for d in (vals, info, fast):
        for k in d:
            d[k].sort()
    events.sort()
    return vals, info, events, fast


def fmt(v):
    if isinstance(v, float) and v.is_integer():
        v = int(v)
    if isinstance(v, float):
        return f"{v:.2f}"
    return str(v)


# ---------------------------------------------------------------- 명령: 켜기·끄기·상태
def cmd_onoff(on):
    r = ssh(f"docker exec {SERVER_CONTAINER} python server.py --debug {'on' if on else 'off'}", timeout=40)
    line = (r.stdout.strip().splitlines() or ["{}"])[-1]
    try:
        d = json.loads(line)
    except ValueError:
        sys.exit(f"[창구] 서버 답을 못 읽음: {r.stdout[-300:]} {r.stderr[-300:]}")
    print(f"디버그 모드 {'켜기' if on else '끄기'} — 보냄 {d.get('sent')} · 금고 응답 {'있음' if d.get('replied') else '없음'}"
          f" · {d.get('took_s')}초 · 상태 {d.get('state')} · 브로커 {d.get('broker')}")
    return 0 if d.get("replied") else 1


def collector_events(n=12):
    r = ssh(f"docker exec {COLLECTOR_CONTAINER} tail -n {int(n)} {COLLECTOR_LOG}", timeout=30)
    out = []
    for line in r.stdout.splitlines():
        try:
            d = json.loads(line)
        except ValueError:
            continue
        extra = {k: v for k, v in d.items() if k not in ("time", "node", "level", "message")}
        out.append(f"  {d['time'][11:19]} [{d['level']}] {d['message']}" + (f" · {json.dumps(extra, ensure_ascii=False)}" if extra else ""))
    return out


def cmd_status():
    now = time.time()
    vals, info, _, _ = series_map(export(now - 120, now))
    up = vals.get("up_ms")
    if not up:
        print(f"최근 2분 동안 값 묶음이 없습니다 — 디버그 모드가 꺼졌거나 금고가 끊겼습니다 (dsn {DSN})")
    else:
        last_ms = up[-1][0]
        last = lambda k: fmt(vals[k][-1][1]) if k in vals else "?"
        inf = lambda k: info[k][-1][1] if k in info else "?"
        st = vals.get("st_n")
        print(f"마지막 묶음 {hhmmss(last_ms)} ({now - last_ms / 1000:.1f}초 전) · 상태 {STATE_NAMES[int(st[-1][1])] if st else '?'}"
              f" · 가동 {int(up[-1][1] / 1000)}초 · 판 {inf('fw')} ({inf('built')}) · 리셋 {inf('reset')}")
        print(f"디버그 NVS {last('nv_dbg')} · 브로커 연결 {last('mq')} · RSSI {last('rssi')} · 힙 {last('heap')} (최저 {last('heap_min')})"
              f" · 보낸 묶음 {last('dbg_sent')} · 칸 넘침 {last('q_drop')}")
    print("수집기 사건 (최근):")
    print("\n".join(collector_events()))


# ---------------------------------------------------------------- 명령: 값 보기
GROUPS = [("상태", r"^(st_|loop|up_ms|rx_lag)"), ("뚜껑 IO34", r"^lid_"), ("걸쇠 IO35", r"^ot_"), ("아날로그", r"^adc_"),
          ("12V·배터리", r"^(v12|batt)"), ("출력", r"^(sol|buz|rgb|lcd_bl|lcd_note|net_|pull_open)"),
          ("메모리·태스크", r"^(heap|stk_|cpu)"), ("연결", r"^(mq|wifi|rssi|ch$|pend|log_drop|time_ok|net_started|ota|web_ap|linked|dbg_|fast_|q_drop|boots|brownouts|em_wakes|reset_n|wifi_st)"),
          ("키패드", r"^kp_"), ("지문", r"^fp_"), ("LCD", r"^lcd_(ok|addr)"), ("NVS", r"^nv_"), ("설정 상수", r"^c_")]


def group_of(k):
    for g, rx in GROUPS:
        if re.search(rx, k):
            return g
    return "기타"


def cmd_now(grep):
    now = time.time()
    vals, info, _, _ = series_map(export(now - 90, now))
    if not vals:
        sys.exit("최근 90초 값이 없습니다 — status 로 먼저 보세요")
    by = {}
    for k, pts in vals.items():
        if grep and not re.search(grep, k):
            continue
        by.setdefault(group_of(k), []).append(f"{k}={fmt(pts[-1][1])}")
    for g, _ in GROUPS + [("기타", "")]:
        if g in by:
            print(f"[{g}] " + "  ".join(sorted(by[g])))
    txt = [f"{k}={v[-1][1]}" for k, v in sorted(info.items()) if not grep or re.search(grep, k)]
    if txt:
        print("[글자] " + "  ".join(txt))


def cmd_stats(start, end, grep):
    vals, info, events, _ = series_map(export(start, end))
    print(f"구간 {hhmmss(start * 1000)} ~ {hhmmss(end * 1000)} · 값 {len(vals)}개")
    print(f"{'이름':<22}{'개수':>6}{'최소':>10}{'최대':>10}{'평균':>11}{'마지막':>10}")
    for k in sorted(vals, key=lambda x: (group_of(x), x)):
        if grep and not re.search(grep, k):
            continue
        v = [p[1] for p in vals[k]]
        print(f"{k:<22}{len(v):>6}{fmt(min(v)):>10}{fmt(max(v)):>10}{sum(v) / len(v):>11.2f}{fmt(v[-1]):>10}")
    for k, pts in sorted(info.items()):
        if grep and not re.search(grep, k):
            continue
        seen = sorted({p[1] for p in pts})
        print(f"{k:<22} 글자 {len(seen)}가지: {', '.join(seen)[:120]}")
    if not grep and events:
        print(f"금고 사건 {len(events)}건 — events 로 보세요")


def cmd_series(name, start, end, as_csv):
    name = short(name)
    rows = export(start, end, '{__name__="safe_%s",dsn="%s"}' % (name, DSN))
    if not rows:
        rows = export(start, end, '{__name__="safe_info",key="%s",dsn="%s"}' % (name, DSN))
        pts = [(t, labels.get("value")) for _, labels, p in rows for t, _ in p]
    else:
        pts = [p for _, _, ps in rows for p in ps]
    pts.sort()
    if not pts:
        sys.exit(f"{name}: 그 구간에 값이 없습니다")
    for t, v in pts:
        print(f"{t},{fmt(v)}" if as_csv else f"{hhmmss(t)}  {fmt(v)}")


def cmd_fast(start, end, pin, edges):
    vals, _, _, fast = series_map(export(start, end))
    fl = vals.get(f"fast_{pin}_fl", [])
    if not fl:
        print(f"그 구간에 1 kHz 묶음이 없습니다 — 날값이 한 번도 안 바뀌었거나(조용한 초는 안 보냄) 디버그가 꺼져 있었습니다")
        return
    hp = dict(vals.get(f"fast_{pin}_high_pct", []))
    mh = dict(vals.get(f"fast_{pin}_maxhigh_ms", []))
    ml = dict(vals.get(f"fast_{pin}_maxlow_ms", []))
    print(f"{pin} 1초 묶음 {len(fl)}개 (바뀐 초만) — 시각 · 바뀜 · 1인 비율 · 가장 길게 이어진 1 / 0")
    for t, n in fl:
        print(f"  {hhmmss(t)}  바뀜 {int(n):>4}  1 비율 {fmt(hp.get(t, '?')):>6}%  최장 1 {fmt(mh.get(t, '?')):>4} ms  최장 0 {fmt(ml.get(t, '?')):>4} ms")
    e = fast.get(pin, [])
    if e and edges:
        print(f"바뀐 순간 (처음 {edges}개 · 각 묶음의 처음·끝 포함):")
        for t, v in e[:edges]:
            print(f"  {hhmmss(t)}  {int(v)}")


def cmd_events(start, end):
    _, _, events, _ = series_map(export(start, end))
    print(f"금고 사건 {len(events)}건 ({hhmmss(start * 1000)} ~ {hhmmss(end * 1000)}):")
    for t, st, de in events:
        print(f"  {hhmmss(t)}  {st:<20} {de}")
    print("수집기 사건 (최근 30줄):")
    print("\n".join(collector_events(30)))


# ---------------------------------------------------------------- 명령: 전수 점검
def _rows_by_stamp(vals, keys):
    """같은 묶음의 값은 시각이 같다 — 시각별로 다시 묶어 «한 장» 을 만든다."""
    rows = {}
    for k in keys:
        for t, v in vals.get(k, []):
            rows.setdefault(t, {})[k] = v
    return [rows[t] | {"_t": t} for t in sorted(rows)]


def _delta(pts):
    """쌓이는 수의 구간 증가량 — 줄어든 곳(재부팅)은 거기서 다시 센다."""
    if not pts:
        return None
    inc, prev = 0, pts[0][1]
    for _, v in pts[1:]:
        inc += v - prev if v >= prev else v
        prev = v
    return inc


OK, BAD, NA = "정상", "이상", "판정 불가"


def judge(vals, info, events, fast):
    """(번호, 묶음, 항목, 기준, 판정, 본 값) 목록. 사람이 손대야 값이 나오는 항목은 손댄 흔적이 없으면 «판정 불가»."""
    out = []
    add = lambda *a: out.append(a)
    last = lambda k: vals[k][-1][1] if vals.get(k) else None
    allv = lambda k: [p[1] for p in vals.get(k, [])]
    snaps = _rows_by_stamp(vals, ["st_n", "lid_st", "lid_raw", "ot_st", "sol", "sol_ms", "buz_duty", "rgb_r", "rgb_g", "rgb_b",
                                  "lid_mv", "lid_mv_min", "lid_mv_max", "ot_mv", "ot_mv_max", "v12", "batt", "v12_mv", "lid_fl", "net_loss"])
    locked = [r for r in snaps if r.get("st_n") == 0]
    n = len(snaps)

    def rng(no, grp, key, lo, hi, unit="", desc=None, need=1):
        v = allv(key)
        if len(v) < need:
            add(no, grp, desc or key, f"{lo}~{hi}{unit}", NA, "값 없음")
            return
        bad = [x for x in v if not (lo <= x <= hi)]
        add(no, grp, desc or key, f"{lo}~{hi}{unit}", BAD if bad else OK,
            f"{fmt(min(v))}~{fmt(max(v))}{unit} ({len(v)}개" + (f" · 벗어남 {len(bad)}" if bad else "") + ")")

    def eq(no, grp, key, want, desc=None):
        v = allv(key)
        if not v:
            add(no, grp, desc or key, f"= {want}", NA, "값 없음")
            return
        bad = [x for x in v if x != want]
        add(no, grp, desc or key, f"= {want}", BAD if bad else OK, f"{sorted({fmt(x) for x in v})} ({len(v)}개)")

    def flat(no, grp, key, desc=None):
        d = _delta(vals.get(key, []))
        if d is None:
            add(no, grp, desc or key, "구간 동안 안 늘어남", NA, "값 없음")
            return
        add(no, grp, desc or key, "구간 동안 안 늘어남", OK if d == 0 else BAD, f"+{fmt(d)} (마지막 {fmt(last(key))})")

    # ── 0. 받기 자체
    add("0-1", "받기", "snap 묶음 개수", "2초마다", OK if n else NA, f"{n}장")
    lag = allv("rx_lag_ms[snap]")
    add("0-2", "받기", "금고→DB 지연 (snap)", "≤ 3000 ms", NA if not lag else (OK if max(lag) <= 3000 else BAD),
        f"{fmt(min(lag))}~{fmt(max(lag))} ms" if lag else "값 없음")
    flat("0-3", "받기", "q_drop", "디버그 칸 넘침")
    flat("0-4", "받기", "dbg_over", "묶음 크기 넘침")
    flat("0-5", "받기", "dbg_pubfail", "디버그 발행 실패")
    flat("0-6", "받기", "fast_ovr", "고속 샘플 못 꺼냄")
    # ── 1. 상태 기계
    sts = sorted({STATE_NAMES[int(r["st_n"])] for r in snaps if "st_n" in r})
    add("1-1", "상태", "지나간 상태", "기록", OK if sts else NA, ", ".join(sts) or "값 없음")
    trans = [(t, s, d) for t, s, d in events if s in STATE_NAMES or s == "FORCED_ENTRY_ALARM"]
    add("1-2", "상태", "상태 전이 사건", "기록", OK if events else NA, f"{len(trans)}건 — " + " → ".join(f"{s}({d})" for _, s, d in trans[:8]))
    # ── 2. 뚜껑 IO34
    bad = [r for r in locked if r.get("lid_st") != 0]
    add("2-1", "뚜껑", "잠김일 때 확정값", "= 0 (눌림)", NA if not locked else (BAD if bad else OK), f"잠김 {len(locked)}장 · 어긋남 {len(bad)}")
    calm = [r for r in locked if r.get("lid_fl") == 0 and "lid_mv_max" in r]
    if calm:
        mx = max(r["lid_mv_max"] for r in calm)
        add("2-2", "뚜껑", "잠김·조용할 때 IO34 전압", "< 300 mV (레버가 GND 로)", OK if mx < 300 else BAD, f"최대 {fmt(mx)} mV ({len(calm)}장)")
    else:
        add("2-2", "뚜껑", "잠김·조용할 때 IO34 전압", "< 300 mV", NA, "값 없음")
    opened = [r for r in snaps if r.get("lid_st") == 1 and "lid_mv_min" in r and r.get("lid_fl") == 0]
    add("2-3", "뚜껑", "열림(풀림)일 때 IO34 전압", "> 2800 mV (10k 풀업)", NA if not opened else
        (OK if min(r["lid_mv_min"] for r in opened) > 2800 else BAD),
        f"최소 {fmt(min(r['lid_mv_min'] for r in opened))} mV ({len(opened)}장)" if opened else "뚜껑을 연 흔적 없음 — 사용자 조작 필요")
    mids = [r for r in snaps if "lid_mv_min" in r and (300 <= r["lid_mv_min"] <= 2800 or 300 <= r.get("lid_mv_max", 0) <= 2800)]
    add("2-4", "뚜껑", "가운데 전압(300~2800 mV)이 읽힌 장", "0장 (문턱에 머물지 않음)", OK if n and not mids else (BAD if mids else NA),
        f"{len(mids)}장" + (" — " + ", ".join(f"{hhmmss(r['_t'])} {fmt(r['lid_mv_min'])}~{fmt(r['lid_mv_max'])}" for r in mids[:5]) if mids else ""))
    lf = vals.get("fast_lid_fl", [])
    add("2-5", "뚜껑", "1 kHz 흔들림 (바뀐 초)", "잠김·안 건드림 = 0초", OK if n and not lf else (BAD if lf else NA),
        f"{len(lf)}초 · 최대 {fmt(max(p[1] for p in lf))}번/초" if lf else "흔들린 초 없음")
    # ── 3. 걸쇠 OT IO35
    bad = [r for r in locked if r.get("ot_st") != 0]
    add("3-1", "걸쇠", "잠김일 때 OT 확정값", "= 0 (걸쇠 나옴)", NA if not locked else (BAD if bad else OK), f"잠김 {len(locked)}장 · 어긋남 {len(bad)}")
    otmax = [r["ot_mv_max"] for r in locked if "ot_mv_max" in r]
    add("3-2", "걸쇠", "잠김일 때 IO35 전압", "< 300 mV", NA if not otmax else (OK if max(otmax) < 300 else BAD),
        f"최대 {fmt(max(otmax))} mV" if otmax else "값 없음")
    ret = allv("ot_ret")
    sol_rows = [r for r in snaps if r.get("st_n") == 2]
    add("3-3", "걸쇠", "통전 중 걸쇠 들어감(OT=1)", "솔레노이드 켰으면 1", NA if not sol_rows else (OK if any(x == 1 for x in ret) else BAD),
        "통전 흔적 없음 — 열어 봐야 판정" if not sol_rows else f"ot_ret 값 {sorted({fmt(x) for x in ret})}")
    # ── 4. 솔레노이드·부저·RGB·LCD
    bad = [r for r in snaps if r.get("sol") == 1 and r.get("st_n") != 2]
    add("4-1", "출력", "솔레노이드 핀이 통전 상태 밖에서 HIGH", "0장", OK if n and not bad else (BAD if bad else NA), f"{len(bad)}장")
    long_on = [x for x in allv("sol_ms") if x > 5000]
    add("4-2", "출력", "솔레노이드 켜진 시간", "≤ 5000 ms (안전 상한)", OK if not long_on and n else (BAD if long_on else NA),
        f"최대 {fmt(max(allv('sol_ms')))} ms" if allv("sol_ms") else "값 없음")
    quiet = [r for r in locked if r.get("buz_duty", 0) and r.get("net_loss") == 0]
    add("4-3", "출력", "잠김·평소에 부저가 울림", "드물게 (키 틱·성공음만)", OK if len(quiet) <= max(2, len(locked) // 20) else BAD,
        f"{len(quiet)}장 / 잠김 {len(locked)}장")
    lit = [r for r in locked if (r.get("rgb_r") or r.get("rgb_g") or r.get("rgb_b")) and not r.get("net_loss")]
    add("4-4", "출력", "잠김·평소 RGB", "꺼짐 (메뉴·잠깐 색 말고)", OK if len(lit) <= max(2, len(locked) // 20) else BAD,
        f"켜진 장 {len(lit)} / 잠김 {len(locked)}")
    eq("4-5", "출력", "lcd_bl", 1, "LCD 백라이트")
    eq("4-6", "출력", "lcd_ok", 1, "LCD 응답")
    # ── 5. 12V·배터리
    v12rows = [r for r in snaps if r.get("v12") == 1 and r.get("batt") == 0 and "v12_mv" in r]
    v = [r["v12_mv"] for r in v12rows]
    add("5-1", "전원", "12V 때 IO36", "1900~2150 mV (평소 1979~2037)", NA if not v else (OK if 1900 <= min(v) and max(v) <= 2150 else BAD),
        f"{fmt(min(v))}~{fmt(max(v))} mV ({len(v)}장)" if v else "값 없음")
    batt = [r for r in snaps if r.get("batt") == 1]
    add("5-2", "전원", "DC 잭 뽑음 → 배터리 판정", "batt=1 · IO36 1300~1750 mV", NA if not batt else
        (OK if all(1300 <= r.get("v12_mv", 0) < 1750 for r in batt) else BAD),
        f"{len(batt)}장 · IO36 {fmt(min(r.get('v12_mv', 0) for r in batt))}~{fmt(max(r.get('v12_mv', 0) for r in batt))} mV" if batt else "배터리로 간 흔적 없음 — 사용자 조작 필요")
    pl = [e for e in events if e[1] in ("POWER_LOST", "POWER_RESTORED")]
    add("5-3", "전원", "전원 끊김·돌아옴 사건", "뽑으면 POWER_LOST · 꽂으면 POWER_RESTORED", OK if len({e[1] for e in pl}) == 2 else NA,
        ", ".join(f"{hhmmss(t)} {s}" for t, s, _ in pl) or "사건 없음 — 사용자 조작 필요")
    # ── 6. 루프·메모리·태스크
    rng("6-1", "실행", "loop_max_ms", 0, 200, " ms", "loop 한 바퀴 최장 (10 ms 쉼 포함)")
    # 바퀴 수는 «평균 한 바퀴 25 ms 아래» 인지만 본다 (80 = 2000 ms / 25 ms). 평소 107~110(지문 폴링 85 ms 가 200 ms 마다 끼어 평균 18 ms).
    #   멈춤이 문제인지는 6-1(한 바퀴 최장)·6-2b(0.5초 넘은 바퀴)가 본다 — 처음 잡은 100 은 근거 없는 값이라 2026-11-30 첫 점검 뒤 바꿈
    rng("6-2", "실행", "loop_n", 80, 220, "", "2초 동안 loop 바퀴 수 (평균 한 바퀴 25 ms 아래)")
    flat("6-2b", "실행", "loop_slow", "0.5초 넘게 멈춘 바퀴 (켠 뒤 쌓임)")
    rng("6-3", "메모리", "heap", 40000, 400000, " B", "힙 여유")
    rng("6-4", "메모리", "heap_min", 20000, 400000, " B", "부팅 뒤 힙 최저")
    rng("6-5", "메모리", "heap_blk", 20000, 400000, " B", "가장 큰 연속 블록 (TLS 재접속에 ~16 KB)")
    rng("6-6", "태스크", "stk_loop", 1024, 99999, " B", "금고 태스크 스택 남은 최저")
    rng("6-7", "태스크", "stk_net", 1024, 99999, " B", "통신 태스크 스택 남은 최저")
    rng("6-8", "태스크", "stk_mqtt", 512, 99999, " B", "MQTT 태스크 스택 남은 최저")
    rng("6-9", "태스크", "stk_timer", 512, 99999, " B", "esp_timer 태스크 스택 남은 최저")
    eq("6-10", "실행", "cpu_mhz", 240, "CPU 클럭")
    # ── 7. 연결
    eq("7-1", "연결", "wifi", 1, "Wi-Fi 붙음")
    eq("7-2", "연결", "mq", 1, "브로커 붙음")
    rng("7-3", "연결", "rssi", -75, -20, " dBm", "RSSI")
    flat("7-4", "연결", "mq_disc", "MQTT 끊김 횟수")
    flat("7-5", "연결", "mq_err", "MQTT 오류 횟수")
    rng("7-6", "연결", "mq_outbox", 0, 4096, " B", "MQTT 보낼 칸에 쌓인 양")
    eq("7-7", "연결", "pend", 0, "보관 중 사건")
    flat("7-8", "연결", "log_drop", "시리얼 기록 버림")
    eq("7-9", "연결", "time_ok", 1, "시간 맞춰짐")
    eq("7-10", "연결", "web_ap", 0, "설정 모드 Wi-Fi 닫힘")
    eq("7-11", "연결", "ota", 0, "업로드 중 아님")
    brok = sorted({x[1] for x in info.get("bssid", [])})
    add("7-12", "연결", "붙은 AP·브로커", "기록", OK if info.get("ssid") else NA,
        f"SSID {sorted({x[1] for x in info.get('ssid', [])})} · BSSID {brok} · 채널 {sorted({fmt(x) for x in allv('ch')})} · IP {sorted({x[1] for x in info.get('ip', [])})}")
    # ── 8. 리셋·부팅
    rs = sorted({x[1] for x in info.get("reset", [])})
    add("8-1", "부팅", "마지막 리셋 이유", "SW·POWERON·EXT·DEEPSLEEP", NA if not rs else (BAD if set(rs) & {"PANIC", "INT_WDT", "TASK_WDT", "WDT", "BROWNOUT"} else OK), ", ".join(rs) or "값 없음")
    flat("8-2", "부팅", "brownouts", "디버그 켠 뒤 브라운아웃")
    fw = sorted({x[1] for x in info.get("fw", [])})
    add("8-3", "부팅", "펌웨어 판", "기록", OK if fw else NA, ", ".join(fw) or "값 없음")
    # ── 9. 키패드
    eq("9-1", "키패드", "kp_locked", 0, "입력 제한")
    eq("9-2", "키패드", "kp_sealed", 0, "봉인")
    eq("9-3", "키패드", "kp_factory", 0, "관리자 비번이 출고값 아님")
    rng("9-4", "키패드", "kp_acc", 2, 5, "", "저장된 계정 수 (관리자+사용자)")
    pr = _delta(vals.get("kp_press", []))
    add("9-5", "키패드", "키 눌림 (16키 시험)", "눌린 만큼 늘고 · 짧은/겹침/붙음 0", NA if not pr else
        (OK if not _delta(vals.get("kp_short", [])) and not _delta(vals.get("kp_multi", [])) and not _delta(vals.get("kp_stuck", [])) else BAD),
        f"눌림 +{fmt(pr)} · 짧음 +{fmt(_delta(vals.get('kp_short', [])))} · 겹침 +{fmt(_delta(vals.get('kp_multi', [])))} · 붙음 +{fmt(_delta(vals.get('kp_stuck', [])))}"
        if pr else "누른 흔적 없음 — 사용자 조작 필요")
    rng("9-6", "키패드", "nv_pin_fails", 0, 4, "", "NVS 틀린 횟수 (5부터 제한)")
    # ── 10. 지문
    eq("10-1", "지문", "fp_ok", 1, "센서 응답")
    eq("10-2", "지문", "fp_lost", 0, "도중 끊김")
    eq("10-3", "지문", "fp_sealed", 0, "봉인")
    flat("10-4", "지문", "fp_serr", "검색 통신 오류")
    flat("10-5", "지문", "fp_noreply", "센서 답 없음")
    tc = _delta(vals.get("fp_touch", []))
    mt = _delta(vals.get("fp_match", []))
    add("10-6", "지문", "등록한 손가락 대기", "댄 만큼 일치 (불일치 0)", NA if not tc else (OK if mt == tc else BAD),
        f"터치 +{fmt(tc)} · 일치 +{fmt(mt)} · 불일치 +{fmt(_delta(vals.get('fp_mismatch', [])))} · 특징 실패 +{fmt(_delta(vals.get('fp_feat', [])))}"
        if tc else "댄 흔적 없음 — 사용자 조작 필요")
    # ── 11. NVS·설정
    eq("11-1", "NVS", "nv_alarm", 0, "강제 개방 경보 걸림 표시")
    eq("11-2", "NVS", "nv_dbg", 1, "디버그 켬 저장")
    rng("11-3", "NVS", "nv_batt_s", 0, 36000, " 초", "배터리 누적 사용")
    same = [(a, b) for a, b in (("nv_fp_fails", "fp_fails"), ("nv_pin_fails", "kp_fails")) if last(a) is not None and last(a) != last(b)]
    add("11-4", "NVS", "NVS 값 = 메모리 값 (틀린 횟수)", "같음", NA if last("nv_fp_fails") is None else (BAD if same else OK),
        "어긋남 " + ", ".join(f"{a}={fmt(last(a))}≠{b}={fmt(last(b))}" for a, b in same) if same else "같음")
    eq("11-5", "설정", "c_sol_ms", 4000, "솔레노이드 통전")
    eq("11-6", "설정", "c_win_ms", 15000, "열림 유예")
    eq("11-7", "설정", "c_close_ms", 3000, "닫힘 확정")
    eq("11-8", "설정", "c_no_lid", 0, "스위치 없이 여는 임시 길 꺼짐")
    eq("11-9", "설정", "adc_off", 0, "아날로그 읽기 켜짐 (되돌림 정상)")
    return out


def cmd_judge(start, end, as_md):
    vals, info, events, fast = series_map(export(start, end))
    rows = judge(vals, info, events, fast)
    cnt = {OK: 0, BAD: 0, NA: 0}
    for r in rows:
        cnt[r[4]] += 1
    head = f"전수 점검 {hhmmss(start * 1000)} ~ {hhmmss(end * 1000)} — 정상 {cnt[OK]} · 이상 {cnt[BAD]} · 판정 불가 {cnt[NA]}"
    if as_md:
        print(head + "\n\n| 번호 | 묶음 | 항목 | 기준 | 판정 | 본 값 |\n|---|---|---|---|---|---|")
        for r in rows:
            print("| " + " | ".join(str(x).replace("|", "/") for x in r) + " |")
    else:
        print(head)
        for no, grp, name, crit, verdict, seen in rows:
            mark = {"정상": "  ", "이상": "✗ ", "판정 불가": "? "}[verdict]
            print(f"{mark}{no:<5} {grp:<6} {name:<30} [{crit}] {verdict} · {seen}")
    return 1 if cnt[BAD] else 0


def main():
    ap = argparse.ArgumentParser(description="금고 전체 디버그 모드 창구 (머리 주석에 쓰는 법)")
    ap.add_argument("cmd", choices=["on", "off", "status", "now", "stats", "series", "fast", "events", "judge"])
    ap.add_argument("name", nargs="?")
    ap.add_argument("--from", dest="start", default="-10m")
    ap.add_argument("--to", dest="end", default="now")
    ap.add_argument("--grep")
    ap.add_argument("--csv", action="store_true")
    ap.add_argument("--md", action="store_true")
    ap.add_argument("--pin", default="lid", choices=["lid", "ot"])
    ap.add_argument("--edges", type=int, default=40)
    a = ap.parse_args()
    now = time.time()
    start, end = parse_time(a.start, now), parse_time(a.end, now)
    if a.cmd in ("on", "off"):
        return cmd_onoff(a.cmd == "on")
    if a.cmd == "status":
        return cmd_status()
    if a.cmd == "now":
        return cmd_now(a.grep)
    if a.cmd == "stats":
        return cmd_stats(start, end, a.grep)
    if a.cmd == "series":
        if not a.name:
            sys.exit("series 뒤에 값 이름 (예: lid_mv)")
        return cmd_series(a.name, start, end, a.csv)
    if a.cmd == "fast":
        return cmd_fast(start, end, a.pin, a.edges)
    if a.cmd == "events":
        return cmd_events(start if a.start != "-10m" else now - 3600, end)
    if a.cmd == "judge":
        return cmd_judge(start, end, a.md)


if __name__ == "__main__":
    sys.exit(main() or 0)
