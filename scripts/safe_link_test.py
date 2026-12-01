#!/usr/bin/env python3
"""
금고 ↔ 디코 서버 연결(«/연결») 시험 — 실제 금고·디스코드 없이 돈다.

  1부 rpi/safe_link.py 규칙: 금고와 같은 식으로 만든 연결 요청 → 틀린 코드 · 맞는 코드 · 다시 쓰기 · 시간 지남 ·
     서버별·전체 시도 제한 · 꼴 검사 · 표 저장과 다시 읽기 · 서버 이름 자르기 · 권한 · 초대 주소 ·
     웹 관리 코드(금고 codeDecrypt 와 같은 식으로 풀어 코드가 같은지 · 서명 · 명령 꼴)
  2부 두 서버(rpi/sspi_server.py · cloud/server/server.py)의 «/연결» 길을 가짜 디스코드·가짜 브로커로 끝까지:
     금고 사건 PIN_WEB_LINK_REQ → «/연결» 응답 → 채널·역할 만들기 → 표 저장 → 서명된 LINK_OK 를 금고와 같은 식으로 검증
     → 그 채널에서 누른 명령이 이 금고로 가는지 · «🌐 웹 관리 코드» 단추(관리자만 · 범위 · 연결된 금고 앞으로). paho-mqtt 가 없으면 2부는 건너뛴다(서버 requirements.txt).
  3부 두 서버의 «⚙️ 세부 설정 → 🧪 디버그 모드» 켜기·끄기 단추(디스코드 서명·역할은 가짜로 통과시킴)와 명령줄 «server.py --debug on|off»:
     자리(강제 작동 바로 밑) · 관리자만 · 서명된 DEBUG_ON·DEBUG_OFF 를 기본 금고 앞으로 · 금고 응답이면 누른 사람에게만 결과 · 명령줄 종료 코드.
  4부 두 서버의 «1순위로 되돌리기»(MQTT_FAILBACK): 1순위 노드만 지켜봄 · 리스너 기록 줄로 금고 자리·상태 · 2순위 60초 넘고 잠김이면
     그 브로커로 서명된 명령 한 번 · 10분 안에는 다시 안 보냄 · 결과 한 줄 · 안 보내는 이유는 바뀔 때만 · retained·늦은 OFFLINE 무시.

  python3 scripts/safe_link_test.py
"""
import hashlib
import hmac
import importlib.util
import json
import os
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "rpi"))
import safe_link  # noqa: E402

MASTER = "test-master-key-not-real"
MAC = "b0:cb:d8:12:34:56"
DSN = "SSPI-SAFE-123456"
fails = []


def check(name, ok, info=""):
    print(("  ✔ " if ok else "  ✘ ") + name + (f" — {info}" if info and not ok else ""))
    if not ok:
        fails.append(name)


def device_key(mac):
    """금고 main.cpp initDeviceIdentity 와 같은 식: SHA256(마스터:mac) 의 소문자 16진."""
    return hashlib.sha256(f"{MASTER}:{mac.lower()}".encode()).hexdigest()


def device_link_req(code, minutes=10, mac=MAC):
    """금고 web_admin.cpp WEB_JOB_LINK_CODE 와 같은 식: HMAC(기기 키 문자열, "SSPI-LINK-v1|"+코드) 앞 16바이트."""
    h = hmac.new(device_key(mac).encode(), ("SSPI-LINK-v1|" + code).encode(), hashlib.sha256).digest()[:16].hex()
    return f"h={h},min={minutes},mac={mac}"


def device_decrypt(cmd, timestamp, nonce, mac=MAC):
    """금고 web_admin.cpp webCodeSetCommand·codeDecrypt 와 같은 식 — (분, 범위, 표식, 코드) 또는 None."""
    head, _, rest = cmd.partition(":")
    if head != "WEB_CODE_SET":
        return None
    minutes, scope, tag, cipher = rest.split(":")
    enc = hmac.new(device_key(mac).encode(), b"SSPI-WEB-CODE-v1", hashlib.sha256).digest()
    stream = hmac.new(enc, f"{timestamp}:{nonce}".encode(), hashlib.sha256).digest()[:6]
    code = bytes(a ^ b for a, b in zip(bytes.fromhex(cipher), stream)).decode("ascii", "replace")
    return int(minutes), scope, tag, code


def device_sig_ok(payload, mac=MAC):
    want = hmac.new(device_key(mac).encode(), f"{payload['cmd']}:{payload['timestamp']}:{payload['nonce']}".encode(),
                    hashlib.sha256).hexdigest()
    return hmac.compare_digest(want, payload["sig"])


class Clock:
    def __init__(self):
        self.t = 1_000_000.0

    def __call__(self):
        return self.t


def part1():
    print("1부 — 연결 규칙 (rpi/safe_link.py)")
    clock, saved, logs = Clock(), {}, []
    links = safe_link.SafeLinks(device_key, lambda dsn, text: saved.__setitem__(dsn, text) or True, logs.append, now=clock)

    check("다른 사건은 안 다룸", links.on_event(DSN, "PIN_OK", "x") is False)
    check("꼴이 틀린 요청은 버림", links.on_event(DSN, "PIN_WEB_LINK_REQ", "h=zz,min=10,mac=b0") and links.pending_count() == 0)
    links.on_event(DSN, "PIN_WEB_LINK_REQ", device_link_req("482913"))
    check("요청을 기다림", links.pending_count() == 1)
    r = links.try_code("G1", "12345")
    check("6자리가 아니면 form", r == {"ok": False, "why": "form"}, r)
    r = links.try_code("G1", "111111")
    check("틀린 코드는 nomatch · 남은 시도 4", r["why"] == "nomatch" and r["left"] == 4, r)
    r = links.try_code("G1", "482913")
    check("맞는 코드는 ok · 기기 번호·MAC", r == {"ok": True, "dsn": DSN, "mac": MAC}, r)
    r = links.try_code("G1", "482913")
    check("같은 코드를 다시 쓰면 nomatch (한 번만)", r["why"] == "nomatch", r)

    links.on_event(DSN, "PIN_WEB_LINK_REQ", device_link_req("700001", minutes=10))
    clock.t += 10 * 60 + 1
    r = links.try_code("G2", "700001")
    check("10분 지난 코드는 nomatch · 요청 지움", r["why"] == "nomatch" and links.pending_count() == 0, r)
    links.on_event(DSN, "PIN_WEB_LINK_REQ", device_link_req("700002", minutes=999))
    clock.t += safe_link.CODE_LIFE_MAX + 1
    r = links.try_code("G2b", "700002")
    check("금고가 시간을 크게 보내도 15분까지만", r["why"] == "nomatch", r)

    clock.t += 3600
    links.on_event(DSN, "PIN_WEB_LINK_REQ", device_link_req("246810"))
    for _ in range(safe_link.GUILD_TRIES):
        links.try_code("G3", "000000")
    r = links.try_code("G3", "246810")
    check("한 서버에서 5번 틀리면 맞는 코드도 잠시 막음", r["why"] == "slow" and r["wait"] > 0, r)
    r = links.try_code("G4", "246810")
    check("다른 서버는 막히지 않음", r["ok"], r)

    clock.t += 3600
    links.on_event(DSN, "PIN_WEB_LINK_REQ", device_link_req("135791"))
    for i in range(safe_link.GLOBAL_TRIES):
        links.try_code(f"X{i}", "000000")
    r = links.try_code("G5", "135791")
    check("모든 서버 합쳐 30번 틀리면 잠시 막음 (서버 여러 개로 대입 막기)", r["why"] == "slow", r)

    ok = links.bind(DSN, MAC, "G4", "우리 집\n금고방", "C4", "U1")
    rec = json.loads(saved.get(DSN, "{}"))
    check("표 저장 — 두 브로커에 남길 내용", ok and rec.get("guild_id") == "G4" and rec.get("channel_id") == "C4"
          and rec.get("guild_name") == "우리 집금고방", rec)
    check("채널로 금고 찾기", links.for_channel("C4") == (DSN, MAC) and links.for_channel("C9") is None)
    other = safe_link.SafeLinks(device_key, lambda *a: True, logs.append, now=clock)
    other.on_record(DSN, rec)
    check("다른 노드가 표를 받아 같은 답", other.for_channel("C4") == (DSN, MAC) and other.channels() == {"C4"})
    other.on_record(DSN, None)
    check("빈 값이면 연결 지움", other.for_channel("C4") is None)

    name = safe_link.cut_name("가나다라마바사아자차카타파하" + "\x07")
    check("서버 이름은 30바이트 안 · 글자 경계", len(name.encode()) <= 30 and name == "가나다라마바사아자차", name)
    check("«서버 관리»·관리자만 연결", safe_link.can_link(32) and safe_link.can_link(8) and not safe_link.can_link(1024)
          and not safe_link.can_link("x"))
    pl, code, tag = safe_link.web_code_payload(device_key(MAC), DSN, "a", "discord", {"discord_user": "U1"})
    got = device_decrypt(pl["cmd"], pl["timestamp"], pl["nonce"])
    check("웹 관리 코드 — 금고 식으로 풀면 같은 코드 · 5분 · 열기 포함 · 표식",
          got == (5, "a", tag, code) and code.isdigit() and len(code) == 6 and len(tag) == 8, (got, code, tag))
    check("웹 관리 코드 — 금고 식 서명 확인 · 기기 번호", device_sig_ok(pl) and pl["device"] == DSN and pl["discord_user"] == "U1", pl)
    check("웹 관리 코드 — 명령 길이가 금고 서명 칸(128바이트) 안", len(f"{pl['cmd']}:{pl['timestamp']}:{pl['nonce']}".encode()) < 128)
    url = safe_link.invite_url("123456789012345678")
    check("초대 주소 권한 = 84992+16+268435456", "permissions=268520464" in url and "client_id=123456789012345678" in url, url)


def load_server(rel):
    env = {"GATEWAY_SECRET": "g", "MQTT_PASS": "m", "HMAC_MASTER_KEY": MASTER, "DISCORD_BOT_TOKEN": "t",
           "DISCORD_ALLOWED_CHANNEL_IDS": "MAIN-CH", "DISCORD_PUBLIC_KEY": ""}
    os.environ.update(env)
    folder = os.path.dirname(os.path.join(ROOT, rel))
    sys.path.insert(0, folder)
    sys.modules.pop("safe_link", None)
    spec = importlib.util.spec_from_file_location("srv_" + rel.replace("/", "_").replace(".", "_"), os.path.join(ROOT, rel))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    sys.path.remove(folder)
    return mod


def part2(rel):
    print(f"2부 — 서버 «/연결» 길 ({rel})")
    try:
        srv = load_server(rel)
    except ModuleNotFoundError as e:
        print(f"  … 건너뜀 — {e.name} 가 없다 (pip install -r cloud/server/requirements.txt)")
        return
    sent, rest, hooks = [], [], []

    def fake_req(method, path, body=None, reason=""):
        rest.append((method, path, body))
        if path == "/guilds/G7" and method == "GET":
            return 200, {"name": "새 금고 시험 서버", "owner_id": "U7"}
        if path.endswith("/roles") and method == "GET":
            return 200, [{"id": "R0", "name": "@everyone", "permissions": "0"}]
        if path.endswith("/channels") and method == "GET":
            return 200, [{"id": "C-general", "type": 0, "name": "일반"}]
        if path.endswith("/channels") and method == "POST":
            return 201, {"id": "C-safe", "name": body["name"]}
        if path.endswith("/roles") and method == "POST":
            return 200, {"id": "R-safe", "name": body["name"]}
        return 404, "nf"

    srv._discord_req = fake_req
    srv.publish_mqtt = lambda topic, text, retain=False: sent.append((topic, text, retain)) or True
    srv._webhook = lambda method, app_id, token, suffix="/messages/@original", data=None: hooks.append(data) or (200, "")

    class Inline(threading.Thread):      # «/연결» 뒤 일을 기다리지 않고 바로 끝까지 돌린다
        def start(self):
            self.run()
    srv.threading.Thread = Inline

    srv.on_safe_event({"device": DSN, "state": "PIN_WEB_LINK_REQ", "detail": device_link_req("731846")})
    check("다른 기기 번호의 연결 요청도 받음", srv.LINKS.pending_count() == 1)

    def inter(code, perms="32", ch="C-general"):
        return ({"type": 2, "guild_id": "G7", "channel_id": ch, "application_id": "A", "token": "T",
                 "data": {"name": "연결", "options": [{"name": "코드", "value": code}]},
                 "member": {"permissions": perms, "user": {"id": "U7", "username": "주인"}}},
                {"name": "연결", "options": [{"name": "코드", "value": code}]},
                {"permissions": perms, "user": {"id": "U7"}})

    i, d, m = inter("731846", perms="1024")
    code, res = srv._link_interaction(i, d, m, "U7", "주인", "C-general", "A", "T")
    check("«서버 관리» 권한 없으면 거절", "서버 관리" in json.dumps(res, ensure_ascii=False) and srv.LINKS.pending_count() == 1, res)
    i, d, m = inter("000000")
    code, res = srv._link_interaction(i, d, m, "U7", "주인", "C-general", "A", "T")
    check("틀린 코드는 «맞지 않아요»", "맞지 않아요" in json.dumps(res, ensure_ascii=False), res)
    i, d, m = inter("731846")
    code, res = srv._link_interaction(i, d, m, "U7", "주인", "C-general", "A", "T")
    check("맞는 코드는 나에게만 보이는 «생각 중» 응답", res == {"type": 5, "data": {"flags": 64}}, res)
    made = [(mt, p) for mt, p, _ in rest if mt == "POST"]
    check("#금고 채널과 «금고 사용자» 역할을 만듦", ("POST", "/guilds/G7/channels") in made and ("POST", "/guilds/G7/roles") in made, made)

    links = [(t, x) for t, x, r in sent if t.startswith("safe/01/panel/links/") and r]
    check("연결 표를 retained 로 남김", links and json.loads(links[0][1])["channel_id"] == "C-safe", links)
    cmds = [json.loads(x) for t, x, r in sent if t == srv.TOPIC_CMD]
    ok_cmd = cmds[0] if cmds else {}
    want = hmac.new(device_key(MAC).encode(), f"{ok_cmd.get('cmd')}:{ok_cmd.get('timestamp')}:{ok_cmd.get('nonce')}".encode(),
                    hashlib.sha256).hexdigest()
    check("LINK_OK:<서버 이름> 을 그 금고 앞으로 · 금고와 같은 식으로 서명 확인",
          ok_cmd.get("cmd") == "LINK_OK:새 금고 시험 서버" and ok_cmd.get("device") == DSN and ok_cmd.get("sig") == want, ok_cmd)
    check("끝나면 채널을 알려 줌", hooks and "<#C-safe>" in hooks[-1]["content"], hooks)
    check("그 채널의 명령은 이 금고로", srv._target_of("C-safe") == (MAC, DSN) and srv._target_of("MAIN-CH") == (None, None))
    check("연결된 채널은 허용 채널로 봄", "C-safe" in srv.LINKS.channels())

    sent.clear()
    code, res = srv._web_code_interaction("WEB_CODE", "safe:webcode:all", "금고 사용자", "C-safe", "U8", "가족", "A1", "T1")
    check("웹 관리 코드 — 관리자 아니면 거절 · 안 보냄", "관리자만" in json.dumps(res, ensure_ascii=False) and not sent, res)
    code, res = srv._web_code_interaction("WEB_CODE_ASK", "safe:webcode", "관리자", "C-safe", "U7", "주인", "A1", "T1")
    def walk(cs):   # Components V2 카드 안의 단추·글을 다 꺼낸다
        for c in cs or []:
            yield c
            yield from walk(c.get("components"))
    ids = [c["custom_id"] for c in walk(res["data"].get("components")) if c.get("type") == 2]
    check("웹 관리 코드 — 받기 누르면 알림 설정 카드 자리에서(R_UPDATE) «설정만 / 열기 포함» 고르기",
          res["type"] == srv.R_UPDATE and ids == ["safe:webcode:set", "safe:webcode:all"], (res["type"], ids))
    watch = []
    real_thread = srv.threading.Thread
    srv.threading.Thread = lambda target=None, args=(), daemon=None, **kw: type("T", (), {"start": lambda self: watch.append((target, args))})()
    code, res = srv._web_code_interaction("WEB_CODE", "safe:webcode:set", "관리자", "C-safe", "U7", "주인", "A1", "T1")
    srv.threading.Thread = real_thread
    cmds = [json.loads(x) for t, x, r in sent if t == srv.TOPIC_CMD]
    pl = cmds[0] if cmds else {}
    got = device_decrypt(pl.get("cmd", ""), pl.get("timestamp"), pl.get("nonce")) if pl else None
    shown = " ".join(c.get("content", "") for c in walk(res["data"].get("components")) if c.get("type") == 10)
    check("웹 관리 코드 — 연결된 금고 앞으로 · 금고가 푼 코드 = 보여 준 코드 · 설정만",
          pl.get("device") == DSN and device_sig_ok(pl) and got and got[1] == "s" and f"`{got[3]}`" in shown, (pl, got, shown))
    # 코드가 로그인에 쓰이면 카드에서 숫자를 지우고 까닭을 적는다 — 리스너 기록 줄(event·detail)을 흉내 낸다
    tag = got[2] if got else ""
    edits = []
    srv._follow_log = lambda off, wait, on_row: on_row({"event": "PIN_WEB_LOGIN", "detail": f"tag={tag},scope=set,ip=10.0.0.2"})
    srv._webhook = lambda method, app_id, token, suffix="/messages/@original", data=None: edits.append((method, data)) or (200, "")
    if watch:
        watch[0][0](*watch[0][1])
    after = json.dumps(edits[-1][1], ensure_ascii=False) if edits else ""
    check("웹 관리 코드 — 로그인에 쓰이면 그 카드를 고쳐 숫자를 지우고 «로그인에 쓰여 사라졌어요»",
          len(watch) == 1 and edits and edits[-1][0] == "PATCH" and "로그인에 쓰여 사라졌어요" in after and f"`{got[3]}`" not in after,
          (watch, edits))
    check("웹 관리 코드 — 모든 서버 단추 표에 있음", all(k in srv.DISCORD_BUTTONS for k in ("safe:webcode", "safe:webcode:set", "safe:webcode:all")))


def part3(rel):
    print(f"3부 — 세부 설정 «🧪 디버그 모드» · 명령줄 ({rel})")
    try:
        srv = load_server(rel)
    except ModuleNotFoundError as e:
        print(f"  … 건너뜀 — {e.name} 가 없다 (pip install -r cloud/server/requirements.txt)")
        return
    sent, hooks = [], []
    srv.publish_mqtt = lambda topic, text, retain=False: sent.append((topic, text, retain)) or True
    srv._webhook = lambda method, app_id, token, suffix="/messages/@original", data=None: hooks.append((method, data)) or (200, "")
    srv.verify_discord_signature = lambda raw, sig, ts: ""          # 디스코드 서명은 가짜로 통과
    srv.discord_closed_reason = lambda: ""                           # 공개키 없이도 인터랙션을 받게
    srv.DEFAULT_TARGET_MAC, srv.DEFAULT_TARGET_DSN = MAC, DSN
    reply = {"detail": None}
    srv._wait_for_safe_reply = lambda action, off, at: ({"detail": reply["detail"], "state": "LOCKED", "broker": "sscloud"}
                                                         if reply["detail"] else None)

    class Inline(threading.Thread):
        def start(self):
            self.run()
    srv.threading.Thread = Inline

    comps = srv._adv_message()["components"][0]["components"]
    ids = [c.get("accessory", {}).get("custom_id") or [b["custom_id"] for b in c.get("components", [])] for c in comps
           if c.get("type") in (1, 9)]
    check("세부 설정 — 강제 작동 바로 밑에 켜기·끄기", ids[-2:] == ["safe:forcepull", ["safe:debug:on", "safe:debug:off"]], ids)
    check("단추 표·응답 표에 있음", srv.DISCORD_BUTTONS.get("safe:debug:on") == "DEBUG_ON" and srv.DISCORD_BUTTONS.get("safe:debug:off") == "DEBUG_OFF"
          and srv.EXPECTED_DETAIL.get("DEBUG_ON") == "REMOTE_DEBUG_ON" and srv.EXPECTED_DETAIL.get("DEBUG_OFF") == "REMOTE_DEBUG_OFF")

    seq = [0]

    def press(custom_id, perms):
        seq[0] += 1
        body = {"type": 3, "id": f"I{seq[0]}", "guild_id": "G1", "channel_id": "MAIN-CH", "application_id": "A", "token": "T",
                "message": {"id": f"M{seq[0]}"}, "data": {"custom_id": custom_id, "component_type": 2},
                "member": {"permissions": perms, "roles": [], "user": {"id": "U9", "username": "시험"}}}
        return srv.handle_discord_interaction(json.dumps(body).encode(), {"x-signature-ed25519": "00", "x-signature-timestamp": "1"})

    srv._grade = lambda member, guild_id: "금고 사용자"
    code, res = press("safe:debug:on", "0")
    check("관리자 아니면 거절 · 안 보냄", "관리자 권한" in json.dumps(res, ensure_ascii=False)
          and not [t for t, _, _ in sent if t == srv.TOPIC_CMD], res)
    srv._grade = lambda member, guild_id: "관리자"
    for cid, act, detail, word in (("safe:debug:on", "DEBUG_ON", "REMOTE_DEBUG_ON", "켰어요"),
                                   ("safe:debug:off", "DEBUG_OFF", "REMOTE_DEBUG_OFF", "껐어요")):
        sent.clear()
        hooks.clear()
        reply["detail"] = detail
        code, res = press(cid, "8")
        cmds = [json.loads(x) for t, x, r in sent if t == srv.TOPIC_CMD]
        pl = cmds[0] if cmds else {}
        check(f"{act} — 서명된 명령을 기본 금고 앞으로", pl.get("cmd") == act and pl.get("device") == DSN and device_sig_ok(pl), pl)
        check(f"{act} — 나에게만 «생각 중» 뒤 결과 «{word}»", res.get("type") == 5 and res["data"].get("flags") == 64
              and hooks and hooks[-1][0] == "PATCH" and word in hooks[-1][1]["content"], (res, hooks))
        notes = [json.loads(x) for t, x, r in sent if t == srv.TOPIC_PANEL_NOTE]
        check(f"{act} — 리스너에 누른 사람(ACTOR)", any(n.get("type") == "ACTOR" and n.get("action") == act for n in notes), notes)
    sent.clear()
    reply["detail"] = None
    hooks.clear()
    code, res = press("safe:debug:on", "8")
    check("금고 응답 없으면 «답하지 않았어요»", hooks and "답하지 않았어요" in hooks[-1][1]["content"], hooks)

    # 명령줄 창구
    sent.clear()
    reply["detail"] = "REMOTE_DEBUG_ON"
    srv.time.sleep = lambda s: None
    rc = srv.cli_debug(True)
    cmds = [json.loads(x) for t, x, r in sent if t == srv.TOPIC_CMD]
    check("명령줄 on — DEBUG_ON 서명·발행 · 응답이면 종료 코드 0", rc == 0 and cmds and cmds[0]["cmd"] == "DEBUG_ON"
          and cmds[0]["source"] == "cli" and device_sig_ok(cmds[0]), (rc, cmds))
    reply["detail"] = None
    check("명령줄 — 응답 없으면 종료 코드 1", srv.cli_debug(False) == 1)


def part4(rel):
    print(f"4부 — 1순위로 되돌리기 ({rel})")
    try:
        srv = load_server(rel)
    except ModuleNotFoundError as e:
        print(f"  … 건너뜀 — {e.name} 가 없다 (pip install -r cloud/server/requirements.txt)")
        return
    logs, sent = [], []
    srv.log = lambda msg: logs.append(msg)
    srv._dual_publish_remote = lambda topic, text, retain=False: sent.append((topic, text)) or True
    srv.DEFAULT_TARGET_MAC, srv.DEFAULT_TARGET_DSN = MAC, DSN
    if srv.NODE_LABEL != srv.FAILBACK_PRIMARY:
        t0 = srv.time.monotonic()
        srv._failback_watch()
        check("2순위 노드는 지켜보지 않고 바로 끝남", srv.time.monotonic() - t0 < 1 and not logs and not sent, logs)
        return
    import datetime as _dt
    T = 1_800_000_000.0

    def row(at, **kw):
        kw.setdefault("device", DSN)
        kw["time"] = _dt.datetime.fromtimestamp(T + at, _dt.timezone(_dt.timedelta(hours=9))).isoformat(timespec="seconds")
        srv._failback_row(kw, T + at)

    def reset():
        srv._failback.update(where=None, where_since=0.0, state=None, sent_at=0.0, nonce=None, result_logged=True, why=None)
        logs.clear()
        sent.clear()

    reset()
    row(0, message="ONLINE", broker="sscloud")
    row(1, message="상태 LOCKED", state="LOCKED", broker="sscloud", detail="RECONNECT_SYNC")
    check("2순위 30초째는 안 보냄", not srv._failback_decide(T + 30, True) and not sent)
    check("2순위 61초 · 잠김 → 보냄", srv._failback_decide(T + 61, True) and len(sent) == 1, logs)
    pl = json.loads(sent[0][1]) if sent else {}
    check("서명된 MQTT_FAILBACK 을 기본 금고 앞으로 · 명령 토픽", sent and sent[0][0] == srv.TOPIC_CMD and pl.get("cmd") == "MQTT_FAILBACK"
          and pl.get("device") == DSN and device_sig_ok(pl), pl)
    check("보낸 줄에 왜(머문 초·상태·기준)", any("[되돌림] 보냄" in m and "61초째" in m and "LOCKED" in m for m in logs), logs)
    check("10분 안에는 다시 안 보냄", not srv._failback_decide(T + 90, True) and len(sent) == 1)
    srv._failback_decide(T + 125, True)
    check("60초 뒤에도 그대로면 결과 한 줄", sum("그대로 sscloud" in m for m in logs) == 1, logs)
    check("10분 지나면 다시 보냄", srv._failback_decide(T + 61 + 601, True) and len(sent) == 2)
    row(61 + 605, message="ONLINE", broker="sspi")
    srv._failback_decide(T + 61 + 606, True)
    check("1순위로 옮겨 붙으면 결과 한 줄", any("1순위로 옮겨 붙음" in m for m in logs), logs)

    reset()
    row(0, message="ONLINE", broker="sscloud")
    row(1, message="상태 OPEN", state="OPEN", broker="sscloud", detail="SOLENOID_CUTOFF")
    srv._failback_decide(T + 70, True)
    srv._failback_decide(T + 75, True)
    check("잠김 아니면 안 보냄 · 이유는 한 번만", not sent and sum("금고 상태 OPEN" in m for m in logs) == 1, logs)
    row(80, message="상태 LOCKED", state="LOCKED", broker="sscloud", detail="CLOSED_CONFIRMED")
    srv._failback_decide(T + 81, False)
    check("이 노드 브로커가 안 붙어 있으면 안 보냄", not sent and any("옮겨 올 자리가 없음" in m for m in logs), logs)
    check("잠기고 이 노드가 붙으면 보냄", srv._failback_decide(T + 82, True) and len(sent) == 1)

    reset()
    row(0, message="ONLINE", broker="sscloud")
    row(1, message="상태 LOCKED", state="LOCKED", broker="sscloud")
    row(2, message="시작 값(retained) ONLINE", broker="sspi", retained=True)
    row(3, message="옛 브로커의 늦은 OFFLINE — 무시", broker="sspi")
    check("retained·늦은 OFFLINE 은 자리를 안 바꿈", srv._failback["where"] == "sscloud")
    row(4, message="OFFLINE 수신 — 60초 동안 다시 붙는지 지켜봄", broker="sscloud")
    check("OFFLINE 이면 연결 없음 → 안 보냄", srv._failback["where"] is None and not srv._failback_decide(T + 200, True) and not sent)
    row(5, message="상태 LOCKED", state="LOCKED", broker="sscloud", device="SSPI-SAFE-OTHER1")
    check("다른 금고 줄은 안 봄", srv._failback["where"] is None)


if __name__ == "__main__":
    part1()
    for rel in ("rpi/sspi_server.py", "cloud/server/server.py"):
        part2(rel)
    for rel in ("rpi/sspi_server.py", "cloud/server/server.py"):
        part3(rel)
    for rel in ("rpi/sspi_server.py", "cloud/server/server.py"):
        part4(rel)
    print(f"\n{'통과' if not fails else '실패'}: 틀린 것 {len(fails)}개" + (f" — {fails}" if fails else ""))
    sys.exit(1 if fails else 0)
