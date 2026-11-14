#!/usr/bin/env python3
"""
SSPI 스마트 금고 2순위 클라우드 핫스페어 제어 서버 (Secondary Cloud Node)
- 포트: 8000
- 역할:
  1. GET  /health       : 헬스체크 응답 (Cloudflare Gateway 타임아웃 감지용)
  2. POST /interactions : 디스코드 인터랙션 웹훅 (온프레미스 장애 시 페일오버 수신)
  3. POST /cmd          : 직접 제어 명령 수신 (JSON: {"action": "UNLOCK", ...})
- MQTT 브로커 연동: 내부 도커 네트워크 sscloud-mosquitto:1883 토픽 safe/cmd 발행
"""
import hashlib
import hmac
import http.server
import json
import os
import secrets
import ssl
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
ROLE = os.environ.get("ROLE", "secondary-cloud")
NODE_NAME = os.environ.get("NODE_NAME", "racknerd-sscloud")
GATEWAY_SECRET = os.environ.get("GATEWAY_SECRET", "723d4f56b5993fa3120f84c340f554f0046c32bedb6bf69513c506cd51d5dbc1")
REMOTE_WSS_HOST = "sspi-mqtt.hwaserbit.kr"

# 브로커 인증용 백엔드 계정 정보 (방어선 1 - 클라우드 핫스페어 전용 계정)
MQTT_USER = os.environ.get("MQTT_USER", "sscloud_backend_server")
MQTT_PASS = os.environ.get("MQTT_PASS", "tok_srv_1b2c3d4e5f6a7b8c9d0e1f2a3b4c5d6e")

# 페이로드 무결성 및 리플레이 공격 방어용 시스템 마스터 키 (KDF 파생 원본)
HMAC_MASTER_KEY = os.environ.get("HMAC_MASTER_KEY", os.environ.get("HMAC_SECRET", "a7391e90b7587b761df5f33f264954c4c6ea2a105b2fe58a8f6ffac84789b399"))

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

def _dual_publish_remote(topic, payload_str):
    try:
        client = paho_mqtt.Client(transport="websockets")
        client.tls_set(cert_reqs=ssl.CERT_NONE)
        client.ws_set_options(path="/mqtt")
        client.username_pw_set(MQTT_USER, MQTT_PASS)
        
        def on_connect(c, userdata, flags, rc):
            c.publish(topic, payload_str)
            c.disconnect()
            
        client.on_connect = on_connect
        client.connect(REMOTE_WSS_HOST, 443, 3)
        client.loop_start()
        time.sleep(0.5)
        client.loop_stop()
    except Exception as e:
        print(f"[Dual Publish Warning] Remote {REMOTE_WSS_HOST} sync failed: {e}")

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
        print(f"[MQTT Error] {e}")

    # 백그라운드 비동기 듀얼 발행 (외부망 100% 기준 온프레미스 노드로 실시간 동기화)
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
        if client_secret != GATEWAY_SECRET:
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
            action = req_data.get("action", req_data.get("cmd", "UNKNOWN"))
            payload = create_signed_payload(action, req_data.get("source", "api"), extra={"failover_active": True, "raw": req_data})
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
            # 디스코드 인터랙션 처리 (Type 1: PING, Type 2: ApplicationCommand, Type 3: MessageComponent)
            req_type = req_data.get("type", 0)
            if req_type == 1:
                # Discord PING ACK
                self._send_json(200, {"type": 1})
            else:
                data = req_data.get("data", {})
                custom_id = data.get("custom_id", "")
                name = data.get("name", "")
                
                action = "UNLOCK"
                if "seal" in custom_id or "seal" in name:
                    action = "SEAL"
                elif "status" in name:
                    action = "STATUS"

                user_name = req_data.get("member", {}).get("user", {}).get("username", "unknown")
                payload = create_signed_payload(action, "discord", extra={"user": user_name, "failover_active": True})
                publish_mqtt(TOPIC_CMD, json.dumps(payload))

                response_text = f"☁️ **[클라우드 백업 노드]** 금고 명령 `{action}`을 전송했습니다. (🚨 온프레미스 장애 감지 $\\rightarrow$ 클라우드 핫스페어로 자동 전환됨)"
                if action == "STATUS":
                    response_text = "☁️ **[클라우드 백업 노드]** 현재 금고 상태 조회 명령을 전송했습니다. (온프레미스 장애 모드)"

                self._send_json(200, {
                    "type": 4,
                    "data": {
                        "content": response_text
                    }
                })
        else:
            self._send_json(404, {"error": "Not Found"})

    def log_message(self, format, *args):
        # 콘솔 로그 출력 포맷
        print(f"[{datetime.now().strftime('%Y-%m-%d %H:%M:%S')}] {args[0]} - {args[1]} - {args[2]}")

if __name__ == '__main__':
    server = http.server.ThreadingHTTPServer(('0.0.0.0', PORT), SafeRequestHandler)
    print(f"SSPI Cloud Secondary Server running on port {PORT}...")
    server.serve_forever()
