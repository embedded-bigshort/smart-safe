#!/usr/bin/env python3
"""리스너 «연결 끊김» 알림 페일오버 시험 — 두 노드(라즈베리파이 sspi · 클라우드 sscloud)의 리스너를 한 프로세스에 띄우고,
가짜 브로커·가짜 디스코드·가짜 시계로 장애 여덟 가지를 돌려 «누가 몇 번 알렸는지» 를 센다.

쓰는 법 (paho-mqtt 가 있는 파이썬으로):  python3 scripts/listener_failover_test.py
마지막 줄이 «통과: 17개 중 17개» 면 합격이다. 실제 브로커·디스코드·인터넷에는 아무것도 보내지 않는다.

장애 표 (2026-11-28):
  1 금고만 끊김 → 라즈베리파이로 돌아옴         : sspi 가 끊김 1 · 복구 1, sscloud 0
  2 금고만 끊김 → 클라우드로 돌아옴             : 끊김 sspi 1 · 복구 sscloud 1
  3 핫스팟 꺼짐 (라즈베리파이 고립·금고 끊김)    : sscloud 가 대신 끊김 1, 복구는 둘 합쳐 1
  4 라즈베리파이 전원 꺼짐 + 금고 끊김 → 재시작  : sscloud 가 대신 끊김 1, 재시작한 sspi 가 복구 1
  5 sscloud ↔ 라즈베리파이 연결만 끊김           : 아무도 안 알림
  6 라즈베리파이만 죽고 금고는 클라우드로 옮김   : 끊김 0, 전환 카드 sscloud 1
  7 라즈베리파이의 브로커만 죽음 (금고 못 붙음)  : sspi 가 스스로 끊김 1
  8 전원 끊김(POWER_LOST) 알림 뒤 끊김           : 끊김 0
  9 1순위로 되돌리기 (2순위에 있다가 MQTT_FAILBACK): 끊김 0, «받음» 사건으로는 카드 0, sspi 전환 카드 1, 패널 = 라즈베리파이
 12 다시 붙을 때 밀려 온 사건 (12-06 13:21:58 실물): 열림·잠김 카드 0, «🔌 전원 돌아옴» 한 장에 일어난 시각 순 두 줄
 13 짧게 끊긴 동안 열고 잠김 · RECONNECT_SYNC 놓침  : 2초 뒤 «📡 다시 연결됨» 한 장, 덜 닫힘 경보는 따로 바로
 14 사람을 부르는 카드 (12-06 폰·워치 캡처)       : 평문 한 줄 POST → 같은 메시지 카드로 PATCH, 실패하면 카드 무음으로 따로 ·
                                                 경보 카드 첫 칸은 부르는 줄 다음 줄에 문장
 15 보관 칸 넘침으로 열림 대기를 잃음 (12-06 16:14 실물): 뒤따른 뚜껑 당김으로 «열림 · 방법 유실» 줄 한 개,
                                                 접속 중에 이미 열림을 받았으면 안 채움
 16 해소도 폰으로 (2026-12-11)                    : 끊김·전원 끊김을 부르며 알렸으면 «다시 연결됨»·«전원 돌아옴» 도 같은 사람을
                                                 부르고 알림 줄을 단다(평문 → 카드). 아무도 안 부른 짧은 끊김은 무음 그대로
 17 키패드 틀린 횟수 (2026-12-13)               : PIN_LOCKOUT·PIN_SEALED 는 경고 카드, PIN_UNSEALED 는 기록 카드 — 금고가 붙은 노드만 한 장씩,
                                                 금고 상태는 그대로. 지문 제한 카드에도 막는 시간(30초)이 보이는지
"""
import importlib.util
import json
import os
import sys
import tempfile
import time as _real_time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LISTENER = os.path.join(ROOT, "listener", "uplink_listener.py")
sys.path.insert(0, os.path.join(ROOT, "listener"))
DSN = "SSPI-SAFE-E2DC70"
TMP = tempfile.mkdtemp(prefix="failover-test-")


class Clock:
    """두 리스너가 같이 쓰는 가짜 시계 — monotonic·time 만 바꾸고 나머지는 진짜 time 모듈."""
    def __init__(self):
        self.t = 1000.0

    def monotonic(self):
        return self.t

    def time(self):
        return 1795850000.0 + self.t

    def sleep(self, s):
        self.t += s

    def __getattr__(self, name):
        return getattr(_real_time, name)


class FakePanel:
    """디스코드 대신 — 카드 요청을 이름표로 센다 (실제 그리기 함수는 부르지 않는다)."""
    def __init__(self, who):
        self.who, self.calls, self.args = who, [], []

    def submit(self, label, fn, *args, **kwargs):
        self.calls.append(label)
        self.args.append((label, args))

    def last(self, label):
        """그 이름표로 마지막에 넘긴 인자 (없으면 None)."""
        return next((a for lb, a in reversed(self.args) if lb == label), None)

    def count(self, label):
        return sum(1 for c in self.calls if c == label)

    def refresh_control(self, *args, **kwargs):   # 상태 확인·재접속 동기화가 넘기는 함수 (submit 이 부르지 않으므로 이름만)
        pass

    def show_progress(self, *args, **kwargs):     # 닫는 중·문 열림 진행 카드가 넘기는 함수 (이름만 — 10번 경우가 처음 밟음)
        pass


class Bus:
    """브로커 두 개. 노드마다 브로커별 연결(살았나)과, 연결이 끊긴 동안 쌓이는 메시지(지속 세션 · QoS 1)를 흉내 낸다."""
    def __init__(self):
        self.alive = {"sspi": True, "sscloud": True}
        self.nodes = {}            # 이름 → 리스너 모듈
        self.link = {}             # (노드, 브로커) → 살았나
        self.inbox = {}            # (노드, 브로커) → 연결이 돌아오면 받을 메시지
        self.outbox = {}           # (노드, 브로커) → 연결이 돌아오면 보낼 메시지
        self.pending = []          # 지금 건넬 메시지 (잠금 안에서 publish 하므로 나중에 건넨다)

    def attach(self, name, mod):
        self.nodes[name] = mod
        for b in ("sspi", "sscloud"):
            self.link[(name, b)] = self.alive[b]
            self.inbox.setdefault((name, b), [])
            self.outbox.setdefault((name, b), [])
        mod.CLIENTS = {b: FakeClient(self, name, b) for b in ("sspi", "sscloud")}

    def publish(self, src, broker, topic, body):
        if not (self.link[(src, broker)] and self.alive[broker]):
            self.outbox[(src, broker)].append((topic, body))
            return
        self._fanout(broker, topic, body)

    def _fanout(self, broker, topic, body):
        for name in self.nodes:
            if self.link[(name, broker)]:
                self.pending.append((name, broker, topic, body))
            else:
                self.inbox[(name, broker)].append((topic, body))

    def pump(self):
        while self.pending:
            name, broker, topic, body = self.pending.pop(0)
            mod = self.nodes.get(name)
            if mod is None:
                continue
            payload = json.loads(body)
            if topic == mod.TOPIC_PANEL_NOTE:
                mod.on_panel_note(broker, payload)
            elif topic == mod.TOPIC_STATUS:
                mod.on_status(broker, payload, False)
            elif topic == mod.TOPIC_EVENT:
                mod.on_event(broker, payload, body, False)

    def link_down(self, name, broker):
        if self.link[(name, broker)]:
            self.link[(name, broker)] = False
            self.nodes[name].on_broker_lost(broker)

    def link_up(self, name, broker):
        if not self.alive[broker]:
            return
        self.link[(name, broker)] = True
        for topic, body in self.outbox[(name, broker)]:
            self._fanout(broker, topic, body)
        self.outbox[(name, broker)] = []
        for topic, body in self.inbox[(name, broker)]:
            self.pending.append((name, broker, topic, body))
        self.inbox[(name, broker)] = []
        self.pump()

    def safe(self, broker, state):
        """금고(또는 브로커의 유언)가 그 브로커에 상태를 낸다."""
        self._fanout(broker, "safe/01/status", json.dumps({"device": DSN, "state": state}))
        self.pump()

    def safe_event(self, broker, state, detail):
        self._fanout(broker, "safe/01/event", json.dumps({"device": DSN, "state": state, "detail": detail, "uptime": 5}))
        self.pump()

    def raw_event(self, broker, payload):
        """금고가 보낸 그대로의 사건 한 건 — queued·ts·uptime 을 직접 줄 때."""
        self._fanout(broker, "safe/01/event", json.dumps(dict({"device": DSN}, **payload)))
        self.pump()


class FakeClient:
    def __init__(self, bus, name, broker):
        self.bus, self.name, self.broker = bus, name, broker

    def publish(self, topic, body, qos=0, retain=False):
        self.bus.publish(self.name, self.broker, topic, body)

        class R:
            rc = 0
        return R()


CLOCK = Clock()
_n = [0]


def load(node):
    """리스너 한 벌을 그 노드 설정으로 새로 불러온다 (재시작도 이것)."""
    other = "sscloud" if node == "sspi" else "sspi"
    os.environ.update({"NODE_NAME": node, "LOCAL_BROKER_NAME": node, "REMOTE_BROKER_NAME": other,
                       "MQTT_PASS": "test", "EVENT_LOG": os.path.join(TMP, f"{node}.jsonl"),
                       "DISCORD_BOT_TOKEN": "", "DISCORD_PANEL_CHANNEL_ID": "", "DISCORD_WEBHOOK_URL": ""})
    _n[0] += 1
    spec = importlib.util.spec_from_file_location(f"listener_{node}_{_n[0]}", LISTENER)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    mod.time = CLOCK
    mod.PANEL = FakePanel(node)
    return mod


def world():
    bus = Bus()
    for node in ("sspi", "sscloud"):
        bus.attach(node, load(node))
    peer = {"sspi": True, "sscloud": True}             # 노드가 살아 있나 (증인 health)
    for node, mod in bus.nodes.items():
        other = "sscloud" if node == "sspi" else "sspi"
        mod._peer_alive = (lambda o=other: (peer[o], "fake 200" if peer[o] else "fake 530"))
    bus.safe("sspi", "ONLINE")                         # 금고가 1순위에 붙어 있음
    return bus, peer


def run(bus, sec, dead=()):
    for _ in range(sec):
        CLOCK.t += 1
        for name, mod in list(bus.nodes.items()):
            if name not in dead:
                mod.offline_tick()
        bus.pump()


def alerts(bus, node):
    return bus.nodes[node].PANEL.count("경보 OFFLINE")


def recovers(bus, node):
    return bus.nodes[node].PANEL.count("연결 회복")


def node_dies(bus, node, peer):
    """노드 통째 꺼짐 — 그 브로커도 죽고, 다른 노드는 그 브로커를 잃는다(유언 없음)."""
    peer[node] = False
    bus.alive[node] = False
    for (name, b) in list(bus.link):
        if b == node and name != node:
            bus.link_down(name, b)
    for b in ("sspi", "sscloud"):
        bus.link[(node, b)] = False


def node_restarts(bus, node, peer):
    peer[node] = True
    bus.alive[node] = True
    mod = load(node)
    bus.nodes[node] = mod
    other = "sscloud" if node == "sspi" else "sspi"
    mod._peer_alive = (lambda o=other: (peer[o], "fake 200" if peer[o] else "fake 530"))
    mod.CLIENTS = {b: FakeClient(bus, node, b) for b in ("sspi", "sscloud")}
    for b in ("sspi", "sscloud"):
        bus.link_up(node, b)
    for name in bus.nodes:
        if name != node:
            bus.link_up(name, node)


# ---------------------------------------------------------------------------
def t1():
    bus, peer = world()
    bus.safe("sspi", "OFFLINE")                        # 금고만 끊김 — 라즈베리파이 브로커의 유언
    run(bus, 70)
    bus.safe("sspi", "ONLINE")
    run(bus, 2)
    return [("sspi 끊김", alerts(bus, "sspi"), 1), ("sscloud 끊김", alerts(bus, "sscloud"), 0),
            ("sspi 복구", recovers(bus, "sspi"), 1), ("sscloud 복구", recovers(bus, "sscloud"), 0)]


def t2():
    bus, peer = world()
    bus.safe("sspi", "OFFLINE")
    run(bus, 70)
    bus.safe("sscloud", "ONLINE")                      # 클라우드로 돌아옴
    run(bus, 2)
    return [("sspi 끊김", alerts(bus, "sspi"), 1), ("sscloud 끊김", alerts(bus, "sscloud"), 0),
            ("sspi 복구", recovers(bus, "sspi"), 0), ("sscloud 복구", recovers(bus, "sscloud"), 1)]


def t3():
    bus, peer = world()
    # 핫스팟 꺼짐: 라즈베리파이는 살아 있으나 인터넷이 끊김 — 금고도 끊김. 라즈베리파이 브로커는 유언을 낸다(그쪽만 받음)
    bus.link_down("sspi", "sscloud")
    bus.link_down("sscloud", "sspi")
    peer["sspi"] = False                               # 밖에서 본 라즈베리파이 health = 530
    bus.safe("sspi", "OFFLINE")                        # 라즈베리파이만 받는 유언
    run(bus, 100)                                      # 라즈베리파이도 끊김을 «알리기로» 함 (디스코드는 실패했겠지만 셈은 1)
    # 핫스팟 돌아옴
    peer["sspi"] = True
    bus.link_up("sspi", "sscloud")
    bus.link_up("sscloud", "sspi")
    run(bus, 2)
    bus.safe("sspi", "ONLINE")
    run(bus, 2)
    return [("sscloud 대신 끊김", alerts(bus, "sscloud"), 1),
            ("복구 합계", recovers(bus, "sspi") + recovers(bus, "sscloud"), 1)]


def t4():
    bus, peer = world()
    node_dies(bus, "sspi", peer)                       # 라즈베리파이 전원 꺼짐 — 금고도 같은 전원/망이라 끊김(유언 없음)
    run(bus, 100, dead=("sspi",))
    a_cloud = alerts(bus, "sscloud")
    node_restarts(bus, "sspi", peer)                   # 다시 켜짐 — 새 리스너
    run(bus, 2)
    bus.safe("sspi", "ONLINE")
    run(bus, 2)
    return [("sscloud 대신 끊김", a_cloud, 1), ("sspi 끊김", alerts(bus, "sspi"), 0),
            ("복구 합계", recovers(bus, "sspi") + recovers(bus, "sscloud"), 1)]


def t5():
    bus, peer = world()
    bus.link_down("sscloud", "sspi")                   # 클라우드 → 라즈베리파이 브로커 연결만 끊김 (둘 다 살아 있음)
    run(bus, 200)
    return [("sspi 끊김", alerts(bus, "sspi"), 0), ("sscloud 끊김", alerts(bus, "sscloud"), 0)]


def t6():
    bus, peer = world()
    node_dies(bus, "sspi", peer)                       # 라즈베리파이만 죽음 — 금고는 인터넷이 있어 클라우드로 옮김
    run(bus, 20, dead=("sspi",))
    bus.safe("sscloud", "ONLINE")
    run(bus, 100, dead=("sspi",))
    return [("sscloud 끊김", alerts(bus, "sscloud"), 0),
            ("sscloud 전환 카드", bus.nodes["sscloud"].PANEL.count("브로커 전환"), 1)]


def t7():
    bus, peer = world()
    bus.alive["sspi"] = False                          # 라즈베리파이 브로커만 죽음 (리스너·health 는 산 채)
    bus.link_down("sspi", "sspi")
    bus.link_down("sscloud", "sspi")
    run(bus, 100)
    return [("sspi 스스로 끊김", alerts(bus, "sspi"), 1), ("sscloud 끊김", alerts(bus, "sscloud"), 0)]


def t8():
    bus, peer = world()
    bus.safe_event("sspi", "POWER_LOST", "12V_LOST mv=0")
    bus.safe("sspi", "OFFLINE")
    run(bus, 100)
    return [("sspi 끊김", alerts(bus, "sspi"), 0), ("sscloud 끊김", alerts(bus, "sscloud"), 0)]


def t9():
    bus, peer = world()
    node_dies(bus, "sspi", peer)                       # 라즈베리파이가 죽어 금고가 2순위로 옮김
    run(bus, 20, dead=("sspi",))
    bus.safe("sscloud", "ONLINE")
    run(bus, 100, dead=("sspi",))
    node_restarts(bus, "sspi", peer)                   # 1순위가 살아남 — 금고는 그대로 2순위 (워커는 접속 때만 고른다)
    run(bus, 70)
    before = {n: len(m.PANEL.calls) for n, m in bus.nodes.items()}
    bus.safe_event("sscloud", "LOCKED", "REMOTE_MQTT_FAILBACK")   # 1순위 서버가 보낸 되돌리기를 금고가 받음
    run(bus, 2)
    ack_cards = sum(len(m.PANEL.calls) - before[n] for n, m in bus.nodes.items())
    bus.safe("sscloud", "OFFLINE")                     # 금고가 연결을 끊음 — 2순위 브로커의 유언
    run(bus, 3)
    bus.safe("sspi", "ONLINE")                         # 다시 붙음 — 워커가 1순위로
    bus.safe_event("sspi", "LOCKED", "RECONNECT_SYNC")
    run(bus, 100)
    d = bus.nodes["sspi"]._dev(DSN)
    return [("끊김 합계", alerts(bus, "sspi") + alerts(bus, "sscloud"), 0), ("«받음» 사건으로 생긴 카드", ack_cards, 0),
            ("sspi 전환 카드", bus.nodes["sspi"].PANEL.count("브로커 전환"), 1),
            ("패널 연결 줄 = 라즈베리파이", int("라즈베리파이" in bus.nodes["sspi"]._conn_line(d)), 1)]



def t10():
    """경보 중 닫다가 닫힘 확인이 안 되면 덜 닫힘이 아니라 경보로 돌아간다 (펌웨어 ALARM_NOT_CLOSED · 2026-11-30)."""
    bus, peer = world()
    bus.safe_event("sspi", "FORCED_ENTRY_ALARM", "ILLEGAL_OPEN_ATTEMPT")   # 잠긴 채 들림
    run(bus, 2)
    bus.safe_event("sspi", "CLOSING", "SWITCH_PRESSED")                   # 경보 중 눌림 → 닫는 중
    run(bus, 40)                                                          # 경보 쿨다운(30초)이 지난 뒤에 돌아와도
    bus.safe_event("sspi", "FORCED_ENTRY_ALARM", "ALARM_NOT_CLOSED")      # 닫힘 확인 안 됨 → 경보로 돌아감
    run(bus, 2)
    bus.safe_event("sspi", "CLOSING", "SWITCH_PRESSED")
    run(bus, 3)
    bus.safe_event("sspi", "LOCKED", "CLOSED_CONFIRMED")
    run(bus, 2)
    nodes = bus.nodes.values()
    return [("경보 카드", sum(m.PANEL.count("경보 FORCED") for m in nodes), 1),
            ("덜 닫힘 카드", sum(m.PANEL.count("경보 AJAR") for m in nodes), 0),
            ("경보로 돌아감 (조작 카드만)", sum(m.PANEL.count("경보로 돌아감") for m in nodes), 1),
            ("잠김 카드", sum(m.PANEL.count("잠김") for m in nodes), 1)]


def t11():
    """경보 잠금 — 강제 개방 뒤 닫혀 잠겨도 조작 카드는 «경보 잠금» (2026-12-01) · 디스코드 «강제 잠금» 은 디스코드로만 열리게 건다 ·
    원격 열기로 풀림 · 다시 붙을 때 알려 주면 그 자리에서 고침 (2026-12-15 사용자 «강제개방처럼 디코로만 열수 있게 셋팅 하는 그런 버튼») ·
    잠금이 걸려 있으면 «강제 잠금» 줄이 «잠금 해제» 로 바뀌고, 누르면 잠긴 채로 잠금만 풀림 · 경보 중이면 소리도 멈춤
    (2026-12-15 사용자 «경보중엔 강제잠금 해제의 의미로 잠금해제로 적히게하고 그다음에 열기나 하드웨어에서 비번이나 지문으로도 되겠네»)."""
    bus, peer = world()
    rp = bus.nodes["sspi"]
    bus.safe_event("sspi", "ALARM_LOCK", "ON:ILLEGAL_OPEN_ATTEMPT")         # 펌웨어 alarmLockSet — 경보보다 먼저 온다
    bus.safe_event("sspi", "FORCED_ENTRY_ALARM", "ILLEGAL_OPEN_ATTEMPT")
    run(bus, 2)
    alarm_kind = rp._control_args(rp._dev(DSN))[2]
    bus.safe_event("sspi", "CLOSING", "SWITCH_PRESSED")
    run(bus, 3)
    bus.safe_event("sspi", "LOCKED", "CLOSED_CONFIRMED")                   # 닫혀 잠김 — 소리는 멈췄지만 경보 잠금은 남음
    run(bus, 2)
    d = rp._dev(DSN)
    closed_title = (rp.PANEL.last("잠김") or ("",))[0]
    lock_title, _, lock_kind = rp._control_args(d)
    bus.safe_event("sspi", "ALARM_LOCK", "ON:REMOTE_FORCE_SEAL")           # 디스코드 «강제 잠금» — 잠금은 그대로, 종류만 디스코드로
    bus.safe_event("sspi", "LOCKED", "REMOTE_FORCE_SEAL")
    run(bus, 2)
    seal_title = (rp.PANEL.last("잠김") or ("",))[0]
    sealed_title, _, sealed_kind = rp._control_args(d)
    bus.safe_event("sspi", "ALARM_LOCK", "OFF:REMOTE_VERIFIED_UNLOCK")     # 디스코드 «원격 열기» — 여기서만 풀린다
    bus.safe_event("sspi", "OPENING_WINDOW", "REMOTE_VERIFIED_UNLOCK")
    run(bus, 2)
    bus.safe_event("sspi", "LOCKED", "TIMEOUT_EXPIRED_AUTO_LOCK")
    run(bus, 2)
    after_title, _, after_kind = rp._control_args(d)
    bus.safe_event("sspi", "ALARM_LOCK", "ON:REMOTE_SYNC")                 # (흉내) 잠김인 채로 다시 붙으며 디스코드 잠금을 알림
    run(bus, 2)
    synced_title = rp._control_args(d)[0]
    sync_refresh = sum(m.PANEL.count("경보 잠금 조작 카드") for m in bus.nodes.values())   # 아래 두 번째 경보 전에 잰다
    card = lambda kind: json.dumps(rp.dp.control_card("t", "l", "", kind), ensure_ascii=False)
    btn_ok = all("safe:release" in card(k) and "safe:seal" not in card(k) for k in ("alarm", "alarm_lock", "discord")) \
        and "safe:seal" in card(False) and "safe:release" not in card(False)
    bus.safe_event("sspi", "ALARM_LOCK", "OFF:REMOTE_LOCK_RELEASE")        # 디스코드 «잠금 해제» — 잠긴 채로 잠금만 풂
    bus.safe_event("sspi", "LOCKED", "REMOTE_LOCK_RELEASE")
    run(bus, 2)
    rel_title = (rp.PANEL.last("잠김") or ("",))[0]
    released_title, _, released_kind = rp._control_args(d)
    bus.safe_event("sspi", "LOCKED", "REMOTE_LOCK_RELEASE_REFUSED")        # 걸린 잠금이 없을 때 — 채널 카드 없음
    run(bus, 2)
    # 다시 경보 → 경보 중에 «잠금 해제» (같은 글자의 사건은 리스너가 겹친 것으로 버리므로 uptime 을 바꿔 보낸다)
    for st, dt in (("ALARM_LOCK", "ON:ILLEGAL_OPEN_ATTEMPT"), ("FORCED_ENTRY_ALARM", "ILLEGAL_OPEN_ATTEMPT")):
        bus.raw_event("sspi", {"state": st, "detail": dt, "uptime": 60})
    run(bus, 2)
    for st, dt in (("ALARM_LOCK", "OFF:REMOTE_LOCK_RELEASE"), ("LOCKED", "REMOTE_LOCK_RELEASE")):
        bus.raw_event("sspi", {"state": st, "detail": dt, "uptime": 61})
    run(bus, 2)
    alarm_rel_title = (rp.PANEL.last("잠김") or ("",))[0]
    alarm_rel_kind = rp._control_args(d)[2]
    nodes = bus.nodes.values()
    return [("경보 중 조작 카드 «경보 중»", int(alarm_kind == "alarm"), 1),
            ("닫혀 잠긴 카드 «문 닫힘 · 경보 잠금»", int(closed_title.endswith("문 닫힘 · 경보 잠금")), 1),
            ("닫혀 잠긴 뒤 조작 카드 «경보 잠금»", int(lock_title == "🔒 경보 잠금" and lock_kind == "alarm_lock"), 1),
            ("강제 잠금 카드 «잠김 · 디스코드 강제 잠금»", int(seal_title == "🔒 잠김 · 디스코드 강제 잠금"), 1),
            ("강제 잠금 뒤 조작 카드 «디스코드 잠금»", int(sealed_title == "🔒 디스코드 잠금" and sealed_kind == "discord"), 1),
            ("원격 열기 뒤 조작 카드 «잠김»", int(after_title == "🔒 잠김" and after_kind is False), 1),
            ("잠김 카드 (닫힘 · 강제 잠금 · 자동 잠금 · 잠금 해제 두 번)", sum(m.PANEL.count("잠김") for m in nodes), 5),
            ("다시 붙을 때 조작 카드 고침", sync_refresh, 1),
            ("다시 붙은 뒤 조작 카드 «디스코드 잠금»", int(synced_title == "🔒 디스코드 잠금"), 1),
            ("잠금이 걸리면 «잠금 해제» 단추, 평소엔 «강제 잠금» 단추", int(btn_ok), 1),
            ("잠금 해제 카드 «잠김 · 디스코드 잠금 해제»", int(rel_title == "🔒 잠김 · 디스코드 잠금 해제"), 1),
            ("잠금 해제 뒤 조작 카드 «잠김»", int(released_title == "🔒 잠김" and released_kind is False), 1),
            ("경보 중 잠금 해제 카드 «… · 경보 멈춤»", int(alarm_rel_title == "🔒 잠김 · 디스코드 잠금 해제 · 경보 멈춤"), 1),
            ("경보 중 잠금 해제 뒤 잠금 없음", int(alarm_rel_kind is False), 1)]


def t12():
    """다시 붙을 때 밀려 온 사건 → 카드 한 장 (12-06 13:21:58 sscloud 기록 그대로 — 사용자 «핵심만 시간순서로» · «로그 처럼»)."""
    bus, peer = world()
    bus.safe("sspi", "OFFLINE")                        # 금고 끊김 → sspi 가 끊김 카드
    run(bus, 70)
    bus.safe("sscloud", "ONLINE")                      # 클라우드로 다시 붙음
    for state, detail, up in (("PIN_SLOTS", "n=1,ids=1", 2), ("FP_MATCH", "id=1,conf=135", 13),
                              ("OPENING_WINDOW", "FINGERPRINT_VERIFIED", 13), ("SOLENOID_ACTIVE", "DOOR_PULLED", 16),
                              ("OPEN", "SOLENOID_CUTOFF", 20), ("CLOSING", "LATCH_ENGAGED", 57),
                              ("LOCKED", "CLOSED_CONFIRMED", 61),
                              ("POWER_RESTORED", "12V_BACK mv=1984 slept_s=27 batt_s=834 online=1", 150)):
        bus.raw_event("sscloud", {"state": state, "detail": detail, "uptime": up, "queued": True})   # 금고 시각 없음
    sync = int(CLOCK.time())
    bus.raw_event("sscloud", {"state": "LOCKED", "detail": "RECONNECT_SYNC (dropped=1)", "uptime": 202, "ts": sync})
    run(bus, 5)
    cl = bus.nodes["sscloud"].PANEL
    card = cl.last("전원 돌아옴")
    lines = card[1].split("\n") if card else []        # 인자 = (제목, 본문, 연 사람, 잠겼나, 조작 카드)
    print("묶음 카드:", card[0] if card else None, lines)
    want = [f"<t:{sync - 189}:t>  열림 · 지문인식 · 주인 없는 지문 1번", f"<t:{sync - 141}:t>  잠김 · 문 닫힘"]
    nodes = bus.nodes.values()
    return [("묶음 카드 (전원 돌아옴)", cl.count("전원 돌아옴"), 1),
            ("따로 낸 카드 (열림·문 열림·닫는 중·잠김·연결 회복)",
             sum(m.PANEL.count(x) for m in nodes for x in ("열림", "문 열림", "닫는 중", "잠김", "연결 회복")), 0),
            ("머리 = 비상 배터리 줄", int(bool(lines) and lines[0].startswith("비상 배터리 27초 버팀 · 약 ")
                                       and lines[0].endswith(" 남음 · 12V 입력 약 11.0V")), 1),
            ("둘째 줄 = 끊김 해소", int(len(lines) > 1 and lines[1].endswith("끊김 · 클라우드")), 1),
            ("유실 줄", int("앞선 기록 1건 유실 · 보관 칸 넘침" in lines), 1),
            ("시간 줄 = 일어난 시각 순 두 줄", int(lines[-2:] == want), 1),
            ("문 열림·닫는 중 줄", sum(1 for x in lines if "문 열림" in x or "닫는 중" in x), 0)]


def t13():
    """짧게 끊긴 동안(유언 전) 비밀번호로 열었다가 덜 닫힘 → 닫혀 잠김, RECONNECT_SYNC 를 놓침 → 2초 뒤 «📡 다시 연결됨» 한 장.
    덜 닫힘 경보는 지금처럼 따로 바로. 그 뒤 실시간 열림은 예전 길(열림 카드)."""
    bus, peer = world()
    for state, detail, up in (("PIN_MATCH", "id=0", 500), ("OPENING_WINDOW", "KEYPAD_VERIFIED", 500),
                              ("SOLENOID_ACTIVE", "DOOR_PULLED", 503), ("OPEN", "SOLENOID_CUTOFF", 506),
                              ("AJAR_WARNING", "DOOR_LEFT_OPEN", 566), ("CLOSING", "LATCH_ENGAGED", 580),
                              ("LOCKED", "CLOSED_CONFIRMED", 584)):
        bus.raw_event("sspi", {"state": state, "detail": detail, "uptime": up, "queued": True})
    rp = bus.nodes["sspi"].PANEL
    run(bus, 1)
    waiting = rp.count("연결 회복")
    run(bus, 2)
    card = rp.last("연결 회복")
    lines = card[1].split("\n") if card else []        # 인자 = (제목, 본문, 연 사람, 잠겼나, 조작 카드)
    print("묶음 카드:", card[0] if card else None, lines)
    texts = [x.split("  ", 1)[1] for x in lines[1:] if "  " in x]
    bus.safe_event("sspi", "OPENING_WINDOW", "KEYPAD_VERIFIED")   # 다시 붙은 뒤 실시간 열림
    run(bus, 1)
    return [("1초째 (아직 기다림)", waiting, 0), ("묶음 카드 (연결 회복)", rp.count("연결 회복"), 1),
            ("머리 = 어디", int(lines[:1] == ["라즈베리파이"]), 1),
            ("줄 = 열림·덜 닫힘·잠김", int(texts == ["열림 · 비밀번호 · 로컬 관리자", "덜 닫힘 경고", "잠김 · 문 닫힘"]), 1),
            ("덜 닫힘 경보 (따로 바로)", rp.count("경보 AJAR"), 1),
            ("실시간 열림 카드", rp.count("열림"), 1),
            ("끊김을 안 알렸으니 묶음 카드는 안 부름", int(card is not None and card[5] is None), 1)]


def t16():
    """해소도 폰으로 (2026-12-11 사용자 «네트워크가 끊긴건 오는데 복구는 메시지가 안 뜨던데 … 고쳐줘»).
    끊김·전원 끊김을 사람을 불러 알렸으면 돌아온 카드도 같은 사람을 부르고 폰 알림 줄을 단다.
    진짜 Panel 에 가짜 REST 를 끼워 부르는 기록 카드가 평문(폰 알림) → 카드로 가는지도 본다."""
    import discord_panel as dp
    bus, peer = world()                                # ① 연결 끊김 알림 → 다시 연결됨
    bus.safe("sspi", "OFFLINE")
    run(bus, 70)
    bus.safe("sspi", "ONLINE")
    run(bus, 5)
    mod = bus.nodes["sspi"]
    net = mod.PANEL.last("연결 회복")                  # (제목, 본문, 연 사람, 잠겼나, 조작 카드, 부를 종류, 알림 줄)
    bus2, _ = world()                                  # ② 전원 끊김 알림(실시간) → 전원 돌아옴(실시간)
    bus2.safe_event("sspi", "POWER_LOST", "12V_LOST mv=0")
    bus2.safe_event("sspi", "POWER_RESTORED", "12V_BACK mv=1984 slept_s=27 batt_s=834 online=1")
    run(bus2, 2)
    pw = bus2.nodes["sspi"].PANEL.last("전원 돌아옴")  # (제목, 본문, 색, 조작 카드, 부를 종류, 알림 줄)
    bus3, _ = world()                                  # ③ 전원 끊김 알림 → 잠들었다 밀려 온 돌아옴 (묶음 카드 머리)
    bus3.safe_event("sspi", "POWER_LOST", "12V_LOST mv=0")
    bus3.safe("sspi", "OFFLINE")
    run(bus3, 70)
    bus3.safe("sspi", "ONLINE")
    bus3.raw_event("sspi", {"state": "POWER_RESTORED", "detail": "12V_BACK mv=1984 slept_s=27 batt_s=834 online=1",
                            "uptime": 150, "queued": True})
    run(bus3, 5)
    pb = bus3.nodes["sspi"].PANEL.last("전원 돌아옴")

    def panel():
        calls = []
        p = dp.Panel("x", "C", lambda *a, **k: None, silent=False)

        def req(method, path, body=None):
            calls.append((method, body))
            return 200, {"id": "M1"}
        p._req = req
        return p, calls
    loud, loud_c = panel()
    loud.post_record("📡 다시 연결됨", "1분 끊김 · 라즈베리파이", dp.GREEN, ["111"], mod.RECOVERED_FIRST)
    quiet, quiet_c = panel()
    quiet.post_record("🔁 페일오버 · 서버", "라즈베리파이 → 클라우드", dp.BLUE)
    print("연결:", net[5:] if net else None, "· 전원:", pw[4:] if pw else None, "· 묶음 전원:", pb[5:] if pb else None)
    print("부르는 기록 카드:", loud_c)
    body = ((loud_c[1][1].get("components") or [{}])[0].get("components") or [{}])[0].get("content", "") \
        if len(loud_c) > 1 else ""
    return [("다시 연결됨 = 끊김 경고 켠 사람 부름 · 알림 줄", int(bool(net) and net[5] == "warn"
                                                     and net[6] == "📡 금고 연결이 돌아왔어요."), 1),
            ("전원 돌아옴(실시간) = 금고 사용자 전체 · 알림 줄", int(bool(pw) and pw[4] == "alarm"
                                                       and pw[5] == "🔌 금고 전원이 돌아왔어요."), 1),
            ("전원 돌아옴(묶음) = 금고 사용자 전체", int(bool(pb) and pb[5] == "alarm"), 1),
            ("부르는 기록 카드 = 평문 → 카드 (호출 2번)", int([m for m, _ in loud_c] == ["POST", "PATCH"]), 1),
            ("알림 줄 = 문장 먼저 · 부르는 사람 뒤", int(loud_c[0][1].get("content") == "📡 금고 연결이 돌아왔어요. <@111>"
                                                and "flags" not in loud_c[0][1]), 1),
            ("카드 첫 줄 = 부르는 줄", int(body.startswith("<@111>\n")), 1),
            ("안 부르는 기록 카드 = 한 번 무음", int(len(quiet_c) == 1 and quiet_c[0][1]["flags"] == dp.V2 | dp.SILENT), 1)]


def t17():
    """키패드 틀린 횟수 카드 (2026-12-13 사용자 «5분간 키패드가 잠겼다, 지문이 5회 틀려 일정 시간 막는다 같은 알림을 장치와 서버 로직에 반영»).
    PIN_LOCKOUT·PIN_SEALED·PIN_UNSEALED 는 금고가 붙은 노드에서만 카드 한 장씩, 금고 상태는 그대로.
    진짜 그리기 함수로 제목·본문·폰 알림 줄을 보고, 지문 제한 카드에도 막는 시간이 보이는지 같이 본다."""
    import discord_panel as dp
    bus, peer = world()
    sspi, cloud = bus.nodes["sspi"], bus.nodes["sscloud"]
    before = sspi._dev(DSN).state
    events = (("PIN_LOCKOUT", "300s fails=5"), ("PIN_LOCKOUT", "1800s fails=15"),
              ("PIN_SEALED", "fails=30"), ("PIN_UNSEALED", "REMOTE_VERIFIED_UNLOCK"))
    for state, detail in events:
        bus.safe_event("sspi", state, detail)
    run(bus, 2)
    on_sspi = [sspi.PANEL.count(f"키패드 카드 {s}") for s, _ in events[1:]]
    on_cloud = sum(cloud.PANEL.count(f"키패드 카드 {s}") for s, _ in events[1:])
    with open(os.path.join(TMP, "sspi.jsonl"), encoding="utf-8") as f:
        rows = [json.loads(x) for x in f if '"PIN_' in x]
    logged = [(r.get("level"), r.get("message")) for r in rows if r.get("event") in ("PIN_LOCKOUT", "PIN_SEALED")]

    class Rec:   # _flow_alert·_flow_record 가 부르는 것만
        def __init__(self):
            self.cards, self.cache = [], {}

        def find(self, *a):
            return None

        def find_all(self, *a):
            return []

        def post_alert(self, first, title, detail, color, ids=()):
            self.cards.append((first, title, detail, color, tuple(ids)))

        def post_record(self, title, detail, color, ids=(), push=""):
            self.cards.append((push, title, detail, color, tuple(ids)))

        def show_control(self, *a):
            pass
    rec = Rec()
    sspi.PANEL, sspi._resolve_ping = rec, (lambda kind: ["111"] if kind else [])
    t, at = 1797150000.0, "<t:1797150000:t>"
    for state, detail in (("PIN_LOCKOUT", "300s fails=5"), ("PIN_LOCKOUT", "1800s fails=15"), ("PIN_LOCKOUT", "300s fails=25"),
                          ("PIN_SEALED", "fails=30"), ("PIN_UNSEALED", "REMOTE_VERIFIED_UNLOCK")):
        sspi._flow_pin_limit(state, detail, t, ())
    sspi._flow_fp_limit("FP_LOCKOUT", "30s fails=5", t, ())
    for c in rec.cards:
        print("카드:", c)
    calls = []
    p = dp.Panel("x", "C", lambda *a, **k: None, silent=False)
    p._req = lambda method, path, body=None: (calls.append((method, body)), (200, {"id": "M1"}))[1]
    lock5 = rec.cards[0] if rec.cards else ("", "", "", None, ())
    p.post_alert(lock5[0], lock5[1], lock5[2], lock5[3], ["111"])
    push = calls[0][1].get("content") if calls else None
    print("폰 알림 줄:", repr(push))
    want = [("🔢 비밀번호가 5번 틀려 5분 동안 키패드 입력을 막았어요.", "🔢 키패드 제한 5분",
             f"{at} · 10번째면 5분, 30번째면 키패드 봉인", dp.YELLOW, ("111",)),
            ("🔢 비밀번호가 15번 틀려 30분 동안 키패드 입력을 막았어요.", "🔢 키패드 제한 30분",
             f"{at} · 20번째면 5분, 30번째면 키패드 봉인", dp.YELLOW, ("111",)),
            ("🔢 비밀번호가 25번 틀려 5분 동안 키패드 입력을 막았어요.", "🔢 키패드 제한 5분",
             f"{at} · 30번째면 키패드 봉인", dp.YELLOW, ("111",)),
            ("🔒 비밀번호가 30번 틀려 키패드로는 안 열려요. 디스코드로 열면 풀려요.", "🔒 키패드 봉인",
             f"{at} · 열면 틀린 횟수도 0", dp.RED, ("111",)),
            ("", "🔢 키패드 봉인 풀림", f"디스코드 원격으로 열어서 · {at}", dp.GREEN, ())]
    fp = rec.cards[5] if len(rec.cards) > 5 else ("", "", "", None, ())
    return [("금고가 붙은 노드 카드 (제한 둘 · 봉인 · 풀림)", int(on_sspi == [2, 1, 1]), 1),
            ("다른 노드 카드", on_cloud, 0),
            ("금고 상태 그대로", int(sspi._dev(DSN).state == before), 1),
            # 시험은 리스너를 여러 번 불러 같은 기록기에 줄이 겹쳐 쌓인다 — 줄 수가 아니라 «어떤 줄이 있나» 로 본다
            ("기록 = WARN «키패드 이벤트 …»", int(set(logged) == {("WARN", "키패드 이벤트 PIN_LOCKOUT"),
                                                              ("WARN", "키패드 이벤트 PIN_SEALED")}), 1),
            ("카드 문구·색·부르는 사람 (5분·30분·마지막 제한·봉인·풀림)", int(rec.cards[:5] == want), 1),
            ("폰 알림 줄 = 문장 먼저 · 부르는 사람 뒤", int(push == "🔢 비밀번호가 5번 틀려 5분 동안 키패드 입력을 막았어요. <@111>"), 1),
            ("지문 제한 카드에도 막는 시간 (제목·문장)", int(fp[1] == "🖐 지문 제한 30초" and "30초 동안" in fp[0]), 1)]


def t14():
    """사람을 부르는 카드 = 평문 한 줄로 먼저 보내고(폰 알림 본문) 곧바로 같은 메시지를 카드로 고친다 (12-06 폰·워치 캡처:
    새 레이아웃 카드는 본문이 없어 알림에 «Smart Safe» 만 떴다). 진짜 Panel 에 가짜 REST 를 끼워 호출 순서를 센다."""
    import discord_panel as dp
    bus, peer = world()
    mod = bus.nodes["sspi"]

    class Rec:   # _flow_open 이 부르는 두 함수만
        def __init__(self):
            self.push = None

        def freeze_control(self, *a):
            pass

        def show_progress(self, title, detail, color, ping_ids=(), push_line=""):
            self.push = push_line
    rec = Rec()
    mod.PANEL, mod._resolve_ping = rec, (lambda kind: ["111"])
    mod._flow_open("🔓 열림 · 지문인식", 1000.0, "activity", None, "<@111>")
    flow_push = rec.push

    def panel(silent=False, patch_ok=True, plain_ok=True):
        calls = []
        p = dp.Panel("x", "C", lambda *a, **k: None, silent=silent)

        def req(method, path, body=None):
            calls.append((method, body))
            if method == "PATCH":
                return (200, {"id": "M1"}) if patch_ok else (400, None)
            if "content" in body and not plain_ok:
                return 500, None
            return 200, {"id": f"M{len(calls)}"}
        p._req = req
        return p, calls
    card = dp.progress_card("⏳ 열림", "곧 잠김", dp.YELLOW)
    ok_p, ok_c = panel()
    mid = ok_p.post(card, ["111", "222"], flow_push)
    print("성공:", mid, ok_c)
    fail_p, fail_c = panel(patch_ok=False)
    fail_mid = fail_p.post(card, ["111"], flow_push)
    lost_p, lost_c = panel(plain_ok=False)
    lost_p.post(card, ["111"], flow_push)
    quiet_p, quiet_c = panel(silent=True)
    quiet_p.post(card, ["111"], flow_push)
    nob_p, nob_c = panel()
    nob_p.post(card, [], "")
    al_p, al_c = panel()
    al_p.post_alert("⚠️ 금고 문이 덜 닫혔어요.", "⚠️ 덜 닫힘", "곧", dp.YELLOW, ["111", "222"])
    al_card = (al_c[1][1].get("components") or [{}])[0].get("components", [{}])[0].get("content") if len(al_c) > 1 else None
    print("경보 카드 첫 칸:", repr(al_card), "· 알림 줄:", repr(al_c[0][1].get("content") if al_c else None))
    first = ok_c[0][1] if ok_c else {}
    patch = ok_c[1][1] if len(ok_c) > 1 else {}
    return [("열림 알림 줄", int(flow_push == "🔓 금고 열림 — 지문인식 · <@111>"), 1),
            ("성공 = 평문 → 카드 고침 (호출 2번)", len(ok_c), 2),
            ("평문 줄 = 무슨 일 먼저 · 연 사람 한 번 · 다른 사람 뒤", int(first.get("content") == "🔓 금고 열림 — 지문인식 · <@111> <@222>"
                                                         and "flags" not in first and "components" not in first), 1),
            ("고침 = 새 레이아웃·본문 비움·카드", int(ok_c[1][0] == "PATCH" and patch.get("flags") == dp.V2
                                              and patch.get("content") is None and patch.get("components") == card), 1),
            ("돌려준 ID = 그 메시지", int(mid == "M1"), 1),
            ("고치기 실패 → 카드 무음으로 따로", int([m for m, _ in fail_c] == ["POST", "PATCH", "POST"]
                                             and fail_c[2][1]["flags"] == dp.V2 | dp.SILENT and fail_mid == "M3"), 1),
            ("평문 실패 → 카드로 바로 부름", int(len(lost_c) == 2 and lost_c[1][1]["flags"] == dp.V2), 1),
            ("무음 시험 = 카드 한 번 무음", int(len(quiet_c) == 1 and quiet_c[0][1]["flags"] == dp.V2 | dp.SILENT), 1),
            ("부를 사람 없음 = 카드 한 번 무음", int(len(nob_c) == 1 and nob_c[0][1]["flags"] == dp.V2 | dp.SILENT), 1),
            ("경보 카드 = 부르는 줄 ↵ 문장 · 알림 줄 = 문장 먼저", int(al_card == "<@111> <@222>\n⚠️ 금고 문이 덜 닫혔어요."
                                                           and al_c[0][1].get("content") == "⚠️ 금고 문이 덜 닫혔어요. <@111> <@222>"), 1)]


def t15():
    """밀린 사건 맨 앞(열림 대기)이 보관 칸 넘침으로 버려짐 → 뒤따른 뚜껑 당김으로 «열림 · 방법 유실» 줄을 채운다
    (12-06 16:14 실물 — 열고 잠그고 강제 개방까지 10건, dropped=2 로 카드에 열림 줄이 없었다). 접속 중에 이미 열림을 받았으면 안 채운다."""
    bus, peer = world()
    bus.safe("sspi", "OFFLINE")
    run(bus, 70)
    bus.safe("sscloud", "ONLINE")
    for state, detail, up in (("SOLENOID_ACTIVE", "DOOR_PULLED", 10529), ("OPEN", "SOLENOID_CUTOFF", 10533),
                              ("CLOSING", "LATCH_ENGAGED", 10537), ("LOCKED", "CLOSED_CONFIRMED", 10541),
                              ("FORCED_ENTRY_ALARM", "ILLEGAL_OPEN_ATTEMPT", 10553), ("CLOSING", "SWITCH_PRESSED", 10555),
                              ("LOCKED", "CLOSED_CONFIRMED", 10558)):
        bus.raw_event("sscloud", {"state": state, "detail": detail, "uptime": up, "queued": True})
    sync = int(CLOCK.time())
    bus.raw_event("sscloud", {"state": "LOCKED", "detail": "RECONNECT_SYNC (dropped=2)", "uptime": 10582, "ts": sync})
    run(bus, 5)
    cl = bus.nodes["sscloud"].PANEL
    card = cl.last("연결 회복")
    lines = card[1].split("\n") if card else []      # 인자 = (제목, 본문, 연 사람, 잠겼나, 조작 카드)
    print("묶음 카드:", card[0] if card else None, lines)
    texts = [x.split("  ", 1)[1] for x in lines if "  " in x]
    bus2, _ = world()                                  # 접속 중에 열림을 받은 뒤 끊겨 뚜껑 당김부터 밀려 옴
    bus2.safe_event("sspi", "OPENING_WINDOW", "KEYPAD_VERIFIED")
    run(bus2, 1)
    for state, detail, up in (("SOLENOID_ACTIVE", "DOOR_PULLED", 8), ("OPEN", "SOLENOID_CUTOFF", 12),
                              ("CLOSING", "LATCH_ENGAGED", 40), ("LOCKED", "CLOSED_CONFIRMED", 44)):
        bus2.raw_event("sspi", {"state": state, "detail": detail, "uptime": up, "queued": True})
    run(bus2, 3)
    rp = bus2.nodes["sspi"].PANEL
    card2 = rp.last("연결 회복")
    lines2 = card2[1].split("\n") if card2 else []
    print("둘째 묶음 카드:", lines2)
    return [("묶음 카드 (연결 회복)", cl.count("연결 회복"), 1),
            ("유실 줄", int("앞선 기록 2건 유실 · 보관 칸 넘침" in lines), 1),
            ("첫 시간 줄 = 열림 · 방법 유실", int(texts[:1] == ["열림 · 방법 유실"]), 1),
            ("시각 = 뚜껑 당긴 때", int(f"<t:{sync - 53}:t>  열림 · 방법 유실" in lines), 1),
            ("열림 줄 수", sum(1 for x in texts if x.startswith("열림")), 1),
            ("이미 받은 열림 — 둘째 묶음 카드", rp.count("연결 회복"), 1),
            ("이미 받은 열림 — 채운 줄", sum(1 for x in lines2 if "방법 유실" in x), 0)]


def main():
    import io
    import contextlib
    cases = [("1 금고만 끊김 → 라즈베리파이로 돌아옴", t1), ("2 금고만 끊김 → 클라우드로 돌아옴", t2),
             ("3 핫스팟 꺼짐 (라즈베리파이 고립)", t3), ("4 라즈베리파이 전원 꺼짐 → 재시작", t4),
             ("5 클라우드 ↔ 라즈베리파이 연결만 끊김", t5), ("6 라즈베리파이만 죽고 금고는 클라우드로", t6),
             ("7 라즈베리파이 브로커만 죽음", t7), ("8 전원 끊김 알림 뒤 끊김", t8),
             ("9 1순위로 되돌리기 (2순위에 있다가 MQTT_FAILBACK)", t9),
             ("10 경보 중 닫기 실패 → 덜 닫힘 아니라 경보로 (ALARM_NOT_CLOSED)", t10),
             ("11 경보 잠금 — 닫혀도 디스코드로 풀 때까지 (ALARM_LOCK)", t11),
             ("12 다시 붙을 때 밀려 온 사건 → 카드 한 장 (12-06 실물)", t12),
             ("13 짧게 끊긴 동안 열고 잠김 · RECONNECT_SYNC 놓침", t13),
             ("14 부르는 카드 = 평문 한 줄 → 카드 (폰 알림 본문)", t14),
             ("15 보관 칸 넘침으로 열림 대기 잃음 → «열림 · 방법 유실» (12-06 실물)", t15),
             ("16 해소도 폰으로 — 부르며 알린 끊김이면 돌아옴도 부름", t16),
             ("17 키패드 제한·봉인·풀림 카드 (지문과 같은 꼴)", t17)]
    ok = 0
    for title, fn in cases:
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            checks = fn()
        bad = [(n, got, want) for n, got, want in checks if got != want]
        if bad:
            print(f"✘ {title} — " + " · ".join(f"{n} {got}번 (기대 {want}번)" for n, got, want in bad))
            for line in buf.getvalue().splitlines()[-25:]:
                print("    " + line)
        else:
            ok += 1
            print(f"✔ {title} — " + " · ".join(f"{n} {got}" for n, got, _ in checks))
    print(f"\n{'통과' if ok == len(cases) else '실패'}: {len(cases)}개 중 {ok}개")
    return 0 if ok == len(cases) else 1


if __name__ == "__main__":
    sys.exit(main())
