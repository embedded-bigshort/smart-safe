#!/usr/bin/env python3
"""
SSPI 스마트 금고 2순위 클라우드 핫스페어 제어 서버 (Secondary Cloud Node)
- 포트: 8000
- 역할:
  1. GET  /health       : 헬스체크 응답 (Cloudflare Gateway 타임아웃 감지용)
  2. POST /interactions : 디스코드 연동 보류 중 — 서명 검증을 붙이기 전까지 503 으로 거부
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


def _dual_publish_remote(topic, payload_str):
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
        info = client.publish(topic, payload_str, qos=1)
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

def publish_mqtt(topic, payload_str):
    success = False
    try:
        publish.single(
            topic,
            payload=payload_str,
            hostname=MQTT_HOST,
            port=MQTT_PORT,
            auth={"username": MQTT_USER, "password": MQTT_PASS},
            keepalive=5
        )
        success = True
    except Exception as e:
        log(f"[로컬 발행] 실패 → {MQTT_HOST}:{MQTT_PORT} topic={topic} 이유={type(e).__name__}: {e}")

    # 상대 노드 브로커로도 백그라운드 발행 (워커의 2순위 응답 상한 1.2초를 넘기지 않으려고 기다리지 않는다)
    threading.Thread(target=_dual_publish_remote, args=(topic, payload_str), daemon=True).start()
    return success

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
        raw_body = self.rfile.read(content_length).decode("utf-8") if content_length > 0 else "{}"
        
        try:
            req_data = json.loads(raw_body)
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

        elif self.path == "/interactions":
            # 디스코드 연동은 보류 중이다. 지금 워커는 디스코드 서명(Ed25519)을 검사하지 않고 넘기기 때문에,
            # 예전처럼 여기서 명령을 만들면 누구나 /interactions 로 금고를 열 수 있었다
            # (모르는 요청이면 기본값이 UNLOCK 이었다). 서명 검증을 붙이기 전까지는 어떤 명령도 내보내지 않는다.
            log(f"[인터랙션 거부] 디스코드 연동 보류 중 — 명령 발행 안 함 (type={req_data.get('type')})")
            self._send_json(503, {
                "error": "Discord interactions disabled",
                "message": "디스코드 연동 보류 중 — 서명 검증을 붙인 뒤 연다"
            })
        else:
            self._send_json(404, {"error": "Not Found"})

    def log_message(self, format, *args):
        # 요청 한 줄 (journald 에 바로 남게 flush)
        log(" - ".join(str(a) for a in args[:3]))

if __name__ == '__main__':
    server = http.server.ThreadingHTTPServer(('0.0.0.0', PORT), SafeRequestHandler)
    log(f"SSPI Cloud Secondary Server running on 0.0.0.0:{PORT} (이중 발행 대상 {REMOTE_WSS_HOST})")
    server.serve_forever()
