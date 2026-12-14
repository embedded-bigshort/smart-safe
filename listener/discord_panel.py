"""
스마트 금고 디스코드 채널 카드 (리스너가 쓴다)

채널 구성:
- 맨 아래 카드 하나에만 조작부(열기·잠금·일회용 비밀번호·상태 확인·알림 설정)가 붙는다.
- 누가 무엇을 하면 그 조작 카드는 조작부가 빠진 «기록 카드» 로 굳고, 다음 카드가 아래에 붙는다.
- 열려 있는 동안(15초 유예·문 열림·닫는 중)은 조작부 없는 «진행 중 카드» 하나가 그 자리에서 바뀌다가,
  잠기면 «자동 잠김 / 닫혀 잠김 / 강제 잠금» 기록으로 굳고 맨 아래에 조작 카드가 다시 붙는다.
- 경보·경고는 새 카드로 올린다(고친 메시지는 알림을 보내지 않을 수 있어서) — 경보는 등록된 모두를 부른다.

누가 쓰나: 채널에 쓰는 쪽은 «금고가 지금 붙어 있는 브로커의 노드» 리스너 하나다(부르는 쪽이 판정한다).
어느 메시지가 조작·진행 중 카드인지는 따로 저장하지 않고, 채널 최근 메시지의 카드 번호표(컨테이너 id)로
찾는다 — 노드가 바뀌어도(페일오버) 이어서 고칠 수 있게.

모든 메시지는 디스코드 새 레이아웃(Components V2, 플래그 1<<15)이다. 이 플래그는 한 번 붙이면 뗄 수 없어서
«누른 카드가 기록으로 굳는» 흐름을 위해 기록·경보까지 같은 레이아웃으로 만든다.

폰 알림 본문(2026-12-06): 새 레이아웃 메시지는 평문 본문(content)을 못 가져서, 폰 알림에 «Smart Safe» 이름만 뜨고
본문이 빈다(실측 — 갤럭시 폰·워치 캡처). 그래서 사람을 부르는 카드만 «평문 한 줄로 먼저 보내고 곧바로 카드로 고친다».
폰 알림은 보낼 때의 평문 줄을 보여 주고, 채널에는 카드 한 장만 남는다. 평문 → 새 레이아웃 고치기는 된다
(플래그는 «붙이기만» 되고 떼기가 안 된다 — 디스코드 메시지 문서 «Edit Message»).

무음 시험(DISCORD_SILENT=1 — 기본값은 0 = 알림 켬, 2026-11-28 부터): 모든 메시지에 «무음»(1<<12)을 붙이고 아무도 부르지 않는다
— 실채널 시험 때 누구에게도 알림이 가지 않게(AGENTS §0-1 «디스코드 시험 알림»).
"""
import json
import queue
import threading
import time
import urllib.error
import urllib.request

UA = "DiscordBot (https://safe.hwaserbit.kr, 1.0)"
V2 = 1 << 15
SILENT = 1 << 12
EPHEMERAL = 1 << 6

# 카드 번호표 (컨테이너 id) — 채널에서 지금 카드를 다시 찾을 때 쓴다
CARD_CONTROL, CARD_PROGRESS, CARD_RECORD, CARD_ALERT = 1001, 1002, 1003, 1004

GRAY, GREEN, YELLOW, RED, BLUE = 0x99AAB5, 0x57F287, 0xFEE75C, 0xED4245, 0x5865F2
BROKER_KO = {"sspi": "라즈베리파이", "sscloud": "클라우드"}
TEMP_PIN_NAME = "일회용 비밀번호"   # 디스코드에서 발급하는 1회용 번호의 화면 이름 (사용자 2026-11-29 «일회용으로해») — 리스너·서버가 같은 말을 쓴다


# ---------------------------------------------------------------------------
# 컴포넌트 조각
# ---------------------------------------------------------------------------
def text(s):
    return {"type": 10, "content": s}


def sep():
    return {"type": 14, "divider": True, "spacing": 1}


def button(label, style, custom_id, disabled=False):
    return {"type": 2, "style": style, "label": label, "custom_id": custom_id, "disabled": disabled}


def section(s, accessory):
    return {"type": 9, "components": [text(s)], "accessory": accessory}


def container(card_id, color, children):
    return {"type": 17, "id": card_id, "accent_color": color, "components": children}


def ts_short(t):
    """보는 사람 시간대·언어로 «오후 4:41» 처럼 그려지는 디스코드 시각 표시."""
    return f"<t:{int(t)}:t>"


def ts_rel(t):
    """«13초 후»·«2분 전» 처럼 화면에서 저절로 바뀌는 디스코드 상대 시각 표시."""
    return f"<t:{int(t)}:R>"


# ---------------------------------------------------------------------------
# 카드
# ---------------------------------------------------------------------------
# 카드 폭 고정 — 디스코드 카드는 가장 긴 줄만큼 넓어져 «3분 전»·«12초 후» 같은 숫자 길이에 따라 폭이 흔들린다.
# 머리글 줄 끝에 보이지 않는 점자 공백(U+2800)을 붙여 최소 폭을 둔다. 공백 문자가 아니라서 디스코드가 지우지 않는다.
# 데스크톱 실측(2026-11-17): 작은 글씨(-#) 한 자 ≈ 8.2px, 머리글 118px → 18자면 ≈ 266px (지금 가장 긴 줄 262px).
# 폰 화면에서 이 줄이 넘쳐 빈 줄이 생기지 않도록 이보다 넓히지 않는다.
PAD = "\u2800"
HEAD = "-# 🔐 Smart Safe · 금고 1호" + PAD * 18
CONTROL_PAD = 13   # 조작 카드 머리글(아이콘 옆 글씨)은 글씨 크기가 달라 따로 맞춘다 — 실측 14자 309px·6자 236px, 13자+공백 하나 ≈ 304px
def control_card(status_title, status_line, icon_url="", alarm=False):
    """맨 아래 조작 카드 — 줄마다 설명 + 오른쪽 버튼(글자 두 자로 폭을 맞춤).
    alarm = 잠금 종류 — False(보통) · "alarm"(경보 중) · "alarm_lock"(경보 뒤 닫힘) · "discord"(디스코드 강제 잠금).
    강제 잠금은 잠그고 디스코드로만 열리게 건다. 잠금이 걸려 있는 동안(경보 중 포함)에는 그 줄이 «잠금 해제» 로 바뀐다 —
    누르면 경보를 멈추고 잠금만 풀어, 그다음은 비밀번호·지문·원격 열기 어느 것으로든 연다 (사용자 2026-12-15)."""
    head = "### 🔐 Smart Safe\n금고 1호 " + PAD * CONTROL_PAD
    rows = [section(head, {"type": 11, "media": {"url": icon_url}}) if icon_url else text(head), sep(),
            text(f"## {status_title}\n{status_line}"), sep(),
            section("**🔓 원격 열기**\n-# 15초 후 자동 잠금" + (" · 디스코드 잠금 풀림" if alarm in ("alarm_lock", "discord") else ""),
                    button("열기", 1, "safe:unlock")),
            (section("**🔓 잠금 해제**\n-# " + ("경보 멈춤 · 그다음 비밀번호·지문으로도 열림" if alarm == "alarm"
                                                else "비밀번호·지문으로도 열리게 풂"), button("해제", 3, "safe:release"))
             if alarm else section("**🔒 강제 잠금**\n-# 디스코드로만 열리게 잠금", button("잠금", 4, "safe:seal"))),
            section(f"**🔑 {TEMP_PIN_NAME}**\n-# 10분·30분·1시간 · 나에게만 보임", button("발급", 2, "safe:pin")),
            section("**🔄 상태 확인**\n-# 금고 상태 새로고침", button("확인", 2, "safe:status")),
            section("**🔔 알림 설정**\n-# 나에게만 보임", button("설정", 2, "safe:settings"))]
    return [container(CARD_CONTROL, RED if alarm in ("alarm", "alarm_lock") else YELLOW if alarm == "discord" else GRAY, rows)]


def record_card(title, detail, color, mention_line=""):
    body = f"{HEAD}\n**{title}**\n{detail}"
    if mention_line:
        body = f"{mention_line}\n{body}"
    return [container(CARD_RECORD, color, [text(body)])]


def progress_card(title, detail, color, mention_line=""):
    body = f"{HEAD}\n**{title}**\n{detail}"
    if mention_line:
        body = f"{mention_line}\n{body}"
    return [container(CARD_PROGRESS, color, [text(body)])]


# 경보·경고 카드 첫 칸 = «부르는 사람 줄» 다음 줄에 문장 (사용자 2026-12-06 «줄바꿈을 넣어서 따로따로 적히게» — 한 줄에 붙이면
#   여러 명을 부를 때 문장이 밀려 보였다). 폰 알림 줄은 반대로 문장이 먼저다(push_text — 알림은 앞 25자쯤만 보인다).
def alert_card(first_line, title, detail, color):
    return [container(CARD_ALERT, color, [text(first_line), sep(),
                                          text(f"{HEAD}\n**{title}**\n{detail}")])]


def gone_card(first_line, title, detail, uid):
    """역할이 빠져 지문·비번을 끈 사람 — 관리자가 «지우기 / 끈 채로 두기» 를 고른다 (서버가 버튼을 받아 기록으로 굳힌다)."""
    return [container(CARD_ALERT, YELLOW, [
        text(first_line), sep(), text(f"{HEAD}\n**{title}**\n{detail}"),
        {"type": 1, "components": [button("지우기", 4, "safe:gone:del:" + str(uid)),
                                   button("끈 채로 두기", 2, "safe:gone:keep:" + str(uid))]}])]


def mentions(ids):
    """사람 ID 는 <@ID>, 앞에 & 를 붙인 역할 ID 는 <@&ID> 로."""
    return " ".join(f"<@&{i[1:]}>" if str(i).startswith("&") else f"<@{i}>" for i in ids)


def push_text(push_line, ids):
    """폰 알림에 뜰 평문 한 줄 — 무슨 일이 먼저(알림은 앞 25자쯤만 보인다), 부르는 사람은 뒤에.
    줄에 이미 이름표가 있는 사람(연 사람 = 부를 사람)은 한 번만 적는다."""
    rest = [i for i in ids if mentions([i]) not in push_line]
    return f"{push_line} {mentions(rest)}" if rest else push_line


# ---------------------------------------------------------------------------
# 채널에 쓰는 쪽
# ---------------------------------------------------------------------------
class Panel:
    """디스코드 REST 호출을 한 줄로 차례대로 처리한다(카드 순서가 섞이지 않게)."""

    def __init__(self, token, channel_id, log, silent=True, api="https://discord.com/api/v10", timeout=10):
        self.token, self.channel, self.log, self.silent = token, channel_id, log, silent
        self.api, self.timeout = api.rstrip("/"), timeout
        self.cache = {CARD_CONTROL: None, CARD_PROGRESS: None}
        self._bot_id = None
        self._icon = None
        self.q = queue.Queue()
        threading.Thread(target=self._worker, daemon=True).start()

    # -- 차례대로 처리 ------------------------------------------------------
    def submit(self, label, fn, *args, **kwargs):
        self.q.put((label, fn, args, kwargs))

    def _worker(self):
        while True:
            label, fn, args, kwargs = self.q.get()
            try:
                fn(*args, **kwargs)
            except Exception as e:  # 한 건이 실패해도 다음 건은 계속한다
                self.log("WARN", f"디스코드 카드 처리 실패 — {label}", reason=f"{type(e).__name__}: {e}")
            finally:
                self.q.task_done()

    def wait_idle(self):
        self.q.join()

    # -- REST --------------------------------------------------------------
    def _req(self, method, path, body=None):
        data = json.dumps(body, ensure_ascii=False).encode("utf-8") if body is not None else None
        for attempt in (1, 2):
            req = urllib.request.Request(self.api + path, data=data, method=method, headers={
                "Authorization": f"Bot {self.token}", "Content-Type": "application/json", "User-Agent": UA})
            try:
                with urllib.request.urlopen(req, timeout=self.timeout) as res:
                    raw = res.read()
                    return res.status, (json.loads(raw) if raw else None)
            except urllib.error.HTTPError as e:
                err = e.read()[:300].decode("utf-8", "replace")
                if e.code == 429 and attempt == 1:
                    try:
                        wait = min(float(json.loads(err).get("retry_after", 1)), 5.0)
                    except Exception:
                        wait = 1.0
                    time.sleep(wait)
                    continue
                self.log("WARN", f"디스코드 {method} {path.split('?')[0]} 실패", http=e.code, reason=err)
                return e.code, None
        return 429, None

    def bot_id(self):
        if self._bot_id is None:
            st, me = self._req("GET", "/users/@me")
            self._bot_id = (me or {}).get("id", "")
        return self._bot_id

    def icon_url(self):
        if self._icon is None:
            st, app = self._req("GET", "/applications/@me")
            app = app or {}
            self._icon = (f"https://cdn.discordapp.com/app-icons/{app['id']}/{app['icon']}.png"
                          if app.get("id") and app.get("icon") else "")
        return self._icon

    def _flags(self, ping):
        return V2 | (SILENT if (self.silent or not ping) else 0)

    def _allowed(self, ids):
        if self.silent or not ids:
            return {"parse": []}
        return {"parse": [], "users": [i for i in ids if not str(i).startswith("&")],
                "roles": [str(i)[1:] for i in ids if str(i).startswith("&")]}

    def post(self, components, ping_ids=(), push_line=""):
        """카드를 붙이고 메시지 ID 를 돌려준다. 부를 사람과 푸시 줄이 있으면 평문 → 카드 두 단계로 보낸다."""
        if ping_ids and push_line and not self.silent:
            return self._post_pushed(components, ping_ids, push_line)
        st, msg = self._req("POST", f"/channels/{self.channel}/messages", {
            "flags": self._flags(bool(ping_ids)), "components": components, "allowed_mentions": self._allowed(ping_ids)})
        return (msg or {}).get("id")

    def _post_pushed(self, components, ping_ids, push_line):
        """평문 한 줄로 먼저 보내(폰 알림 본문이 이 줄) 곧바로 같은 메시지를 카드로 고친다."""
        path = f"/channels/{self.channel}/messages"
        st, msg = self._req("POST", path, {"content": push_text(push_line, ping_ids),
                                           "allowed_mentions": self._allowed(ping_ids)})
        mid = (msg or {}).get("id")
        if not mid:   # 평문이 안 나갔다 → 예전처럼 카드로 바로 (알림 본문은 비지만 부르기는 된다)
            self.log("WARN", "디스코드 알림 줄 못 보냄 — 카드로 바로 보냄", http=st, push=push_line)
            st, msg = self._req("POST", path, {"flags": self._flags(True), "components": components,
                                               "allowed_mentions": self._allowed(ping_ids)})
            return (msg or {}).get("id")
        st, _ = self._req("PATCH", f"{path}/{mid}", {"flags": V2, "content": None, "embeds": [],
                                                    "components": components, "allowed_mentions": self._allowed(ping_ids)})
        if st == 200:
            self.log("INFO", "디스코드 알림 줄 → 카드로 고침", message_id=mid, push=push_line)
            return mid
        # 카드로 못 고쳤다 → 평문 줄은 그대로 두고(이미 부른 기록) 카드는 무음으로 따로 붙인다
        self.log("WARN", "디스코드 알림 줄을 카드로 못 고침 — 카드는 무음으로 따로 붙임", message_id=mid, http=st)
        st, msg = self._req("POST", path, {"flags": V2 | SILENT, "components": components,
                                           "allowed_mentions": {"parse": []}})
        return (msg or {}).get("id")

    def edit(self, msg_id, components):
        st, msg = self._req("PATCH", f"/channels/{self.channel}/messages/{msg_id}", {
            "components": components, "allowed_mentions": {"parse": []}})
        return st == 200

    def delete(self, msg_id):
        st, _ = self._req("DELETE", f"/channels/{self.channel}/messages/{msg_id}")
        return st in (200, 204, 404)

    # -- 지금 카드 찾기 -----------------------------------------------------
    def find_all(self, card_id):
        """채널 최근 30개에서 이 봇이 쓴 그 번호표 카드를 최신순으로 전부 찾는다."""
        st, msgs = self._req("GET", f"/channels/{self.channel}/messages?limit=30")
        me = self.bot_id()
        return [m["id"] for m in msgs or []      # 최신순으로 온다
                if (m.get("author") or {}).get("id") == me and (m.get("components") or [{}])[0].get("type") == 17
                and m["components"][0].get("id") == card_id]

    def find(self, card_id):
        """그 번호표의 가장 최근 카드 (없으면 None). 기억해 둔 번호를 쓰지 않고 매번 채널을 훑는다 —
        페일오버 동안 다른 노드가 그 카드를 지우거나 기록으로 굳히면 기억이 낡는다. 낡은 번호로 고치면
        기록이 조작 카드로 되살아나고, 지우면 404 가 나서 조작 카드가 두 장 남는다(2026-11-17 실측)."""
        ids = self.find_all(card_id)
        self.cache[card_id] = ids[0] if ids else None
        return self.cache[card_id]

    # -- 흐름 단위 동작 (워커 안에서 돈다) ------------------------------------
    def show_control(self, status_title, status_line, alarm=False):
        """지금 조작 카드를 지우고 맨 아래에 새로 붙인다. 두 노드가 번갈아 써서 여러 장 남았으면 전부 지운다."""
        olds = self.find_all(CARD_CONTROL)
        for old in olds:
            self.delete(old)
        self.cache[CARD_CONTROL] = self.post(control_card(status_title, status_line, self.icon_url(), alarm))
        self.log("INFO", "디스코드 조작 카드 붙임", title=status_title, message_id=self.cache[CARD_CONTROL],
                 replaced=",".join(olds) or None)

    def refresh_control(self, status_title, status_line, alarm=False):
        """조작 카드를 그 자리에서 고친다 (없으면 새로 붙인다). 조작 카드가 여러 장이면 맨 아래 것만 남긴다."""
        ids = self.find_all(CARD_CONTROL)
        for extra in ids[1:]:
            self.delete(extra)
            self.log("INFO", "디스코드 겹친 조작 카드 지움", message_id=extra)
        cur = self.cache[CARD_CONTROL] = ids[0] if ids else None
        if cur and self.edit(cur, control_card(status_title, status_line, self.icon_url(), alarm)):
            self.log("INFO", "디스코드 조작 카드 고침", title=status_title, message_id=cur)
            return
        self.cache[CARD_CONTROL] = None
        self.show_control(status_title, status_line, alarm)

    def freeze_control(self, title, detail, color):
        """조작 카드를 조작부 없는 기록으로 굳힌다 (없으면 기록 카드를 새로 붙인다)."""
        cur = self.find(CARD_CONTROL)
        if cur and self.edit(cur, record_card(title, detail, color)):
            self.cache[CARD_CONTROL] = None
            self.log("INFO", "디스코드 조작 카드 → 기록", title=title, message_id=cur)
            return
        self.post(record_card(title, detail, color))
        self.log("INFO", "디스코드 기록 카드 붙임 (조작 카드 없음)", title=title)

    def show_progress(self, title, detail, color, ping_ids=(), push_line=""):
        """진행 중 카드 — 있으면 그 자리에서 고치고, 없으면 새로 붙인다(부를 사람이 있으면 새 카드로)."""
        cur = self.find(CARD_PROGRESS)
        line = mentions(ping_ids) if (ping_ids and not self.silent) else ""
        if cur and not ping_ids and self.edit(cur, progress_card(title, detail, color)):
            self.log("INFO", "디스코드 진행 중 카드 고침", title=title, message_id=cur)
            return
        self.cache[CARD_PROGRESS] = self.post(progress_card(title, detail, color, line), ping_ids, push_line)
        self.log("INFO", "디스코드 진행 중 카드 붙임", title=title, message_id=self.cache[CARD_PROGRESS],
                 pinged=len(ping_ids) if not self.silent else 0)

    def freeze_progress(self, title, detail, color):
        """진행 중 카드를 기록으로 굳힌다. 진행 중 카드가 없으면 False."""
        cur = self.find(CARD_PROGRESS)
        if cur and self.edit(cur, record_card(title, detail, color)):
            self.cache[CARD_PROGRESS] = None
            self.log("INFO", "디스코드 진행 중 카드 → 기록", title=title, message_id=cur)
            return True
        self.cache[CARD_PROGRESS] = None
        return False

    def post_record(self, title, detail, color, ping_ids=(), push_line=""):
        """기록 카드. 부를 사람이 있으면(끊김을 알렸던 사람에게 해소를 알릴 때) 경보 카드처럼 평문 → 카드로 보내 폰 알림이 뜬다."""
        line = mentions(ping_ids) if (ping_ids and not self.silent) else ""
        mid = self.post(record_card(title, detail, color, line), ping_ids, push_line)
        self.log("INFO", "디스코드 기록 카드 붙임", title=title, message_id=mid,
                 pinged=len(ping_ids) if not self.silent else 0)

    def post_alert(self, first_line, title, detail, color, ping_ids=()):
        line = f"{mentions(ping_ids)}\n{first_line}" if (ping_ids and not self.silent) else first_line
        mid = self.post(alert_card(line, title, detail, color), ping_ids, first_line)
        self.log("INFO", "디스코드 경보 카드 붙임", title=title, message_id=mid,
                 pinged=len(ping_ids) if not self.silent else 0, silent=self.silent)

    def post_gone(self, first_line, title, detail, uid, ping_ids=()):
        line = f"{mentions(ping_ids)}\n{first_line}" if (ping_ids and not self.silent) else first_line
        mid = self.post(gone_card(line, title, detail, uid), ping_ids, first_line)
        self.log("INFO", "디스코드 사용 중지 카드 붙임", title=title, message_id=mid, user_id=uid,
                 pinged=len(ping_ids) if not self.silent else 0, silent=self.silent)
