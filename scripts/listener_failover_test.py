#!/usr/bin/env python3
"""리스너 «연결 끊김» 알림 페일오버 시험 — 두 노드(라즈베리파이 sspi · 클라우드 sscloud)의 리스너를 한 프로세스에 띄우고,
가짜 브로커·가짜 디스코드·가짜 시계로 장애 여덟 가지를 돌려 «누가 몇 번 알렸는지» 를 센다.

쓰는 법 (paho-mqtt 가 있는 파이썬으로):  python3 scripts/listener_failover_test.py
마지막 줄이 «통과: 8개 중 8개» 면 합격이다. 실제 브로커·디스코드·인터넷에는 아무것도 보내지 않는다.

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
        self.who, self.calls = who, []

    def submit(self, label, fn, *args, **kwargs):
        self.calls.append(label)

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
    """경보 잠금 — 강제 개방 뒤 닫혀 잠겨도 조작 카드는 «경보 잠금» · 디스코드 강제 잠금으로 풀림 · 다시 붙을 때 알려 주면 그 자리에서 고침 (2026-12-01)."""
    bus, peer = world()
    rp = bus.nodes["sspi"]
    bus.safe_event("sspi", "ALARM_LOCK", "ON:ILLEGAL_OPEN_ATTEMPT")         # 펌웨어 alarmLockSet — 경보보다 먼저 온다
    bus.safe_event("sspi", "FORCED_ENTRY_ALARM", "ILLEGAL_OPEN_ATTEMPT")
    run(bus, 2)
    bus.safe_event("sspi", "CLOSING", "SWITCH_PRESSED")
    run(bus, 3)
    bus.safe_event("sspi", "LOCKED", "CLOSED_CONFIRMED")                   # 닫혀 잠김 — 소리는 멈췄지만 경보 잠금은 남음
    run(bus, 2)
    d = rp._dev(DSN)
    lock_title = rp._control_args(d)[0]
    lock_red = rp._control_args(d)[2]
    bus.safe_event("sspi", "ALARM_LOCK", "OFF:REMOTE_FORCE_SEAL")          # 디스코드 «강제 잠금»
    bus.safe_event("sspi", "LOCKED", "REMOTE_FORCE_SEAL")
    run(bus, 2)
    after_title = rp._control_args(d)[0]
    bus.safe_event("sspi", "ALARM_LOCK", "ON:SYNC")                        # (흉내) 잠김인 채로 다시 붙으며 경보 잠금을 알림
    run(bus, 2)
    nodes = bus.nodes.values()
    return [("닫혀 잠긴 뒤 조작 카드 «경보 잠금»", int(lock_title == "🔒 경보 잠금" and lock_red), 1),
            ("강제 잠금 뒤 조작 카드 «잠김»", int(after_title == "🔒 잠김"), 1),
            ("잠김 카드 (닫힘 · 강제 잠금)", sum(m.PANEL.count("잠김") for m in nodes), 2),
            ("다시 붙을 때 조작 카드 고침", sum(m.PANEL.count("경보 잠금 조작 카드") for m in nodes), 1)]


def main():
    import io
    import contextlib
    cases = [("1 금고만 끊김 → 라즈베리파이로 돌아옴", t1), ("2 금고만 끊김 → 클라우드로 돌아옴", t2),
             ("3 핫스팟 꺼짐 (라즈베리파이 고립)", t3), ("4 라즈베리파이 전원 꺼짐 → 재시작", t4),
             ("5 클라우드 ↔ 라즈베리파이 연결만 끊김", t5), ("6 라즈베리파이만 죽고 금고는 클라우드로", t6),
             ("7 라즈베리파이 브로커만 죽음", t7), ("8 전원 끊김 알림 뒤 끊김", t8),
             ("9 1순위로 되돌리기 (2순위에 있다가 MQTT_FAILBACK)", t9),
             ("10 경보 중 닫기 실패 → 덜 닫힘 아니라 경보로 (ALARM_NOT_CLOSED)", t10),
             ("11 경보 잠금 — 닫혀도 디스코드로 풀 때까지 (ALARM_LOCK)", t11)]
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
