"""
금고 ↔ 디스코드 서버 연결 (처음 받은 사람 기준의 처음 설정)과 웹 관리 코드 — 1순위 rpi/sspi_server.py 와 2순위 cloud/server/server.py 가 같이 쓴다.
rpi/safe_link.py 와 cloud/server/safe_link.py 는 같은 파일이어야 한다 (scripts/doc_check.py 가 본다). 시험 = scripts/safe_link_test.py

흐름
  1. 금고가 처음 설정을 마치면 연결 코드 6자리를 LCD·웹 화면에 띄우고 사건 PIN_WEB_LINK_REQ 를 보낸다.
     detail = "h=<32자>,min=<분>,mac=<aa:bb:..>" · h = HMAC-SHA256(기기 키, "SSPI-LINK-v1|" + 코드) 앞 16바이트.
     코드 자체는 서버로 오지 않는다 — 기기 키가 있어야 같은 h 를 만들 수 있다.
  2. 금고 주인이 봇을 초대하고 «/연결 ######» 을 치면 서버가 기다리는 요청들과 대조한다 (try_code).
  3. 맞으면 그 디코 서버·채널을 이 금고에 묶어 두 브로커에 남기고(retained), 서명된 명령 LINK_OK:<서버 이름> 을 보낸다.
     그 뒤로 그 채널에서 누른 명령은 이 금고로 간다 (for_channel).

웹 관리 코드 («🔔 알림 설정 › 🌐 웹 관리 코드», 관리자만)
  서버가 6자리를 만들어 기기 키로 가린 뒤 서명된 명령 WEB_CODE_SET:<분>:<s|a>:<표식 8자리>:<암호문 12자> 로 보내고,
  누른 사람에게만 코드를 보여 준다. 가리는 식은 금고 src/web_admin.cpp codeDecrypt 와 같다:
  암호 키 = HMAC(기기 키, "SSPI-WEB-CODE-v1") · 키 흐름 = HMAC(암호 키, "<timestamp>:<nonce>") 앞 6바이트 · 코드 숫자와 XOR.
  timestamp·nonce 는 그 명령 자신의 값이라 서명과 같이 만든다 (web_code_payload).

막는 것
  - 코드는 한 번만 맞힐 수 있다 (맞으면 대기 요청을 지운다) · 금고가 정한 시간(최대 15분)이 지나면 버린다.
  - 한 디코 서버에서 10분에 5번, 모든 서버 합쳐 10분에 30번 틀리면 잠시 막는다 — 서버를 여러 개 만들어 대입하는 것도 막는다.
  - 연결은 «서버 관리» 나 «관리자» 권한이 있는 사람만 한다 (can_link).
"""
import hashlib
import hmac
import json
import secrets
import threading
import time

LINK_LABEL = "SSPI-LINK-v1|"   # 금고 src/web_admin.cpp LINK_LABEL 과 같은 값
CODE_LABEL = "SSPI-WEB-CODE-v1"  # 금고 src/web_admin.cpp CODE_LABEL 과 같은 값
WEB_CODE_MINUTES = 5            # 금고가 받는 값: 3 · 5 · 10
CODE_LIFE_MAX = 15 * 60        # 금고가 min 을 크게 보내도 이 이상은 믿지 않는다
TRY_WINDOW = 10 * 60
GUILD_TRIES = 5
GLOBAL_TRIES = 30
NAME_MAX_BYTES = 30            # LINK_OK 에 싣는 서버 이름 (금고 NVS 칸이 32바이트)
CHANNEL_NAME = "금고"

ADMINISTRATOR = 1 << 3
MANAGE_GUILD = 1 << 5
# 봇 초대 권한 = 채널 보기·메시지 보내기·링크 첨부·기록 보기(84992 — 원래 카드에 쓰던 것) + 채널 관리(16) + 역할 관리(1<<28)
#   채널 관리·역할 관리는 «/연결» 때 #금고 채널과 «금고 사용자» 역할을 만드는 데만 쓴다
INVITE_PERMISSIONS = 84992 | 16 | (1 << 28)


def link_hash(device_key_hex, code):
    """금고와 같은 식 — 기기 키(64자 16진 문자열 그대로)를 HMAC 열쇠로 쓴다."""
    return hmac.new(device_key_hex.encode("utf-8"), (LINK_LABEL + code).encode("utf-8"), hashlib.sha256).digest()[:16].hex()


def invite_url(app_id):
    return (f"https://discord.com/oauth2/authorize?client_id={app_id}&scope=bot+applications.commands"
            f"&permissions={INVITE_PERMISSIONS}&integration_type=0")


def can_link(member_permissions):
    try:
        perms = int(member_permissions or 0)
    except (TypeError, ValueError):
        return False
    return bool(perms & (ADMINISTRATOR | MANAGE_GUILD))


def cut_name(name, limit=NAME_MAX_BYTES):
    """제어 문자를 빼고 UTF-8 로 limit 바이트 안에서 글자 경계로 자른다."""
    clean = "".join(ch for ch in str(name or "") if ch >= " ")
    out = b""
    for ch in clean:
        b = ch.encode("utf-8")
        if len(out) + len(b) > limit:
            break
        out += b
    return out.decode("utf-8")


def sign(device_key_hex, cmd, timestamp, nonce):
    """금고 security.cpp verifyHmacSha256 과 같은 식 — HMAC(기기 키, "cmd:timestamp:nonce")."""
    return hmac.new(device_key_hex.encode("utf-8"), f"{cmd}:{timestamp}:{nonce}".encode("utf-8"), hashlib.sha256).hexdigest()


def web_code_cipher(device_key_hex, code, timestamp, nonce):
    enc = hmac.new(device_key_hex.encode("utf-8"), CODE_LABEL.encode("utf-8"), hashlib.sha256).digest()
    stream = hmac.new(enc, f"{timestamp}:{nonce}".encode("utf-8"), hashlib.sha256).digest()[:6]
    return bytes(a ^ b for a, b in zip(code.encode("ascii"), stream)).hex()


def web_code_payload(device_key_hex, dsn, scope, source, extra=None, minutes=WEB_CODE_MINUTES, now=time.time):
    """(금고에 보낼 서명된 명령, 코드 6자리, 표식 8자리). scope = "s"(설정만) · "a"(열기 포함)."""
    if scope not in ("s", "a"):
        raise ValueError("scope")
    code = f"{secrets.randbelow(1_000_000):06d}"
    tag = f"{secrets.randbelow(100_000_000):08d}"
    timestamp, nonce = int(now()), secrets.token_hex(4)
    cmd = f"WEB_CODE_SET:{minutes}:{scope}:{tag}:{web_code_cipher(device_key_hex, code, timestamp, nonce)}"
    payload = {"cmd": cmd, "device": dsn, "timestamp": timestamp, "nonce": nonce,
               "sig": sign(device_key_hex, cmd, timestamp, nonce), "source": source}
    payload.update(extra or {})
    return payload, code, tag


def _kv(detail):
    out = {}
    for part in str(detail or "").split(","):
        if "=" in part:
            k, v = part.split("=", 1)
            out[k.strip()] = v.strip()
    return out


class SafeLinks:
    """대기 중인 연결 요청과 «금고 ↔ 디코 서버·채널» 표.

    derive_key(mac) → 기기 키(16진 문자열) · publish(dsn, text) → 두 브로커에 retained 로 남김(빈 text = 지움) · log(msg)
    """

    def __init__(self, derive_key, publish, log, now=time.time):
        self._derive, self._publish, self._log, self._now = derive_key, publish, log, now
        self._lock = threading.Lock()
        self._pending = {}     # dsn → {"h", "mac", "exp"}
        self._links = {}       # dsn → {"mac", "guild_id", "guild_name", "channel_id", "by", "at"}
        self._tries = {}       # guild_id → [틀린 시각]
        self._all_tries = []

    # --- 금고에서 온 것 ------------------------------------------------------
    def on_event(self, dsn, kind, detail):
        """처리한 사건이면 True (PIN_WEB_LINK_REQ 만 다룬다)."""
        if kind != "PIN_WEB_LINK_REQ":
            return False
        kv = _kv(detail)
        h, mac = kv.get("h", "").lower(), kv.get("mac", "").lower()
        try:
            minutes = max(1, int(kv.get("min", "10")))
        except ValueError:
            minutes = 10
        if len(h) != 32 or any(c not in "0123456789abcdef" for c in h) or len(mac) != 17 or not dsn:
            self._log(f"[연결] 요청 꼴이 틀려 버렸다 dsn={dsn} detail={detail!r}")
            return True
        life = min(minutes * 60, CODE_LIFE_MAX)
        with self._lock:
            replaced = dsn in self._pending
            self._pending[dsn] = {"h": h, "mac": mac, "exp": self._now() + life}
        self._log(f"[연결] 연결 요청 받음 dsn={dsn} mac={mac} {life // 60}분" + (" — 옛 요청은 지움" if replaced else ""))
        return True

    def on_record(self, dsn, rec):
        """브로커에 남은 표 한 줄 (구독 시작 값 포함). rec=None 이면 그 금고 연결을 지운다."""
        with self._lock:
            if rec:
                self._links[dsn] = dict(rec)
            else:
                self._links.pop(dsn, None)

    # --- «/연결» -------------------------------------------------------------
    def try_code(self, guild_id, code):
        """{"ok": True, "dsn", "mac"} 또는 {"ok": False, "why": form|slow|nomatch, "wait"(초)}."""
        code = str(code or "").strip()
        if len(code) != 6 or not code.isdigit():
            return {"ok": False, "why": "form"}
        now = self._now()
        with self._lock:
            for dsn in [d for d, p in self._pending.items() if p["exp"] <= now]:
                self._pending.pop(dsn)
                self._log(f"[연결] 연결 요청이 쓰이지 않고 시간이 다 돼 지웠다 dsn={dsn}")
            mine = [t for t in self._tries.get(guild_id, []) if now - t < TRY_WINDOW]
            self._all_tries = [t for t in self._all_tries if now - t < TRY_WINDOW]
            self._tries[guild_id] = mine
            if len(mine) >= GUILD_TRIES or len(self._all_tries) >= GLOBAL_TRIES:
                oldest = min(mine) if len(mine) >= GUILD_TRIES else min(self._all_tries)
                return {"ok": False, "why": "slow", "wait": int(TRY_WINDOW - (now - oldest)) + 1}
            pending = list(self._pending.items())
        for dsn, p in pending:
            want = link_hash(self._derive(p["mac"]), code)
            if hmac.compare_digest(want, p["h"]):
                with self._lock:
                    if self._pending.get(dsn) is not p:
                        continue            # 그사이 다른 요청이 썼다
                    self._pending.pop(dsn)
                return {"ok": True, "dsn": dsn, "mac": p["mac"]}
        with self._lock:
            self._tries.setdefault(guild_id, []).append(now)
            self._all_tries.append(now)
            left = GUILD_TRIES - len(self._tries[guild_id])
        return {"ok": False, "why": "nomatch", "left": max(0, left), "pending": len(pending)}

    def bind(self, dsn, mac, guild_id, guild_name, channel_id, by):
        rec = {"mac": mac, "guild_id": str(guild_id), "guild_name": cut_name(guild_name, 100),
               "channel_id": str(channel_id), "by": str(by), "at": int(self._now())}
        with self._lock:
            old = self._links.get(dsn)
            self._links[dsn] = rec
        ok = self._publish(dsn, json.dumps(rec, ensure_ascii=False))
        self._log(f"[연결] 금고 {dsn} ↔ 디코 서버 {guild_id}({rec['guild_name']}) #{channel_id} by={by} 저장={ok}"
                  + (f" — 옛 연결 {old.get('guild_id')} 는 덮음" if old else ""))
        return ok

    # --- 조회 ----------------------------------------------------------------
    def for_channel(self, channel_id):
        """그 채널에 묶인 금고 (dsn, mac) — 없으면 None."""
        channel_id = str(channel_id or "")
        with self._lock:
            for dsn, rec in self._links.items():
                if rec.get("channel_id") == channel_id:
                    return dsn, rec.get("mac")
        return None

    def channels(self):
        with self._lock:
            return {rec.get("channel_id") for rec in self._links.values() if rec.get("channel_id")}

    def pending_count(self):
        with self._lock:
            return len(self._pending)
