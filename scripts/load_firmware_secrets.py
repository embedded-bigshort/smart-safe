# PlatformIO 빌드 전 스크립트 — src/.env 의 금고 비밀값을 컴파일 상수(-D)로 넣는다.
# 비밀값을 펌웨어 소스(src/main.cpp)에 적지 않으려는 것이다. src/.env 는 .gitignore 로 저장소에 안 올라간다.
# 값이 없으면 자리표시 값으로 빌드한다 — 시리얼 흉내 명령 같은 로컬 동작은 되지만 서버 접속·원격 명령 검증은 안 된다.
import os

Import("env")  # noqa: F821 (PlatformIO 가 넣어 주는 이름)

KEYS = {
    "MQTT_PASS": "SECRET_MQTT_PASS",              # 금고 브로커 계정 비밀번호
    "HMAC_MASTER_KEY": "SECRET_HMAC_MASTER_KEY",  # 명령 서명키 파생용 마스터 키 (rpi/.env·cloud/.env 와 같은 값)
    "OTA_PASSWORD": "SECRET_OTA_PASSWORD",        # 무선 업로드(OTA) 비밀번호 — 없으면 펌웨어가 OTA 를 켜지 않는다
}

path = os.path.join(env.subst("$PROJECT_DIR"), "src", ".env")  # noqa: F821
values = {}
if os.path.exists(path):
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                values[k.strip()] = v.strip()

missing = []
for key, macro in KEYS.items():
    value = values.get(key, "")
    if value:
        env.Append(CPPDEFINES=[(macro, env.StringifyMacro(value))])  # noqa: F821
    else:
        missing.append(key)

# 무선 업로드(esp32_ota 환경)는 같은 OTA_PASSWORD 로 인증한다 — platformio.ini 에 값을 적지 않으려는 것
# (업로드 직전에 붙이므로 값이 빌드 로그에 찍히지 않는다)
ota_pw = values.get("OTA_PASSWORD", "")
if env.GetProjectOption("upload_protocol", "") == "espota":  # noqa: F821
    if ota_pw:
        def _add_ota_auth(source, target, env):
            env.Append(UPLOADERFLAGS=["--auth=" + ota_pw])
        env.AddPreAction("upload", _add_ota_auth)  # noqa: F821
    else:
        print("[비밀값] src/.env 에 OTA_PASSWORD 가 없어 무선 업로드 인증을 붙일 수 없습니다")

if missing:
    print(f"[비밀값] src/.env 에 {', '.join(missing)} 가 없어 자리표시 값으로 빌드합니다 "
          "— 서버 접속·원격 명령 검증은 안 됩니다 (src/.env.example 참고)")
else:
    print("[비밀값] src/.env 에서 금고 비밀값을 읽어 빌드합니다 (값은 출력하지 않음)")
