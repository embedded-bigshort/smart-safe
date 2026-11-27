# PlatformIO 빌드 전 스크립트 — 저장소 src/.env 의 OTA_PASSWORD 하나만 읽어
# ① 컴파일 상수 SECRET_OTA_PASSWORD 로 넣고 ② 무선 올리기(espota) 인증에 붙인다.
# 원래 펌웨어(scripts/load_firmware_secrets.py)와 같은 비밀번호라, 시험 스케치 ↔ 원래 펌웨어를 무선으로 오갈 수 있다.
# 값은 출력하지 않는다. .env 자리는 환경변수 SMARTSAFE_ENV 로 바꿀 수 있다.
import os

Import("env")  # noqa: F821 (PlatformIO 가 넣어 주는 이름)

# 기본 자리 = 이 저장소의 src/.env (esp32_test_code/전기능시험 에서 두 단계 위)
path = os.environ.get("SMARTSAFE_ENV") or os.path.normpath(os.path.join(
    env.subst("$PROJECT_DIR"), "..", "..", "src", ".env"))  # noqa: F821
pw = ""
if os.path.exists(path):
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line.startswith("OTA_PASSWORD="):
                pw = line.split("=", 1)[1].strip()

if pw:
    env.Append(CPPDEFINES=[("SECRET_OTA_PASSWORD", env.StringifyMacro(pw))])  # noqa: F821
    if env.GetProjectOption("upload_protocol", "") == "espota":  # noqa: F821
        def _add_ota_auth(source, target, env):
            env.Append(UPLOADERFLAGS=["--auth=" + pw])
        env.AddPreAction("upload", _add_ota_auth)  # noqa: F821
    print("[비밀값] OTA_PASSWORD 를 읽어 넣습니다 (값은 출력하지 않음)")
else:
    print(f"[비밀값] {path} 에 OTA_PASSWORD 가 없어 무선 올리기를 끈 채로 빌드합니다 (USB 로만)")
