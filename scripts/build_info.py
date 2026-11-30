# PlatformIO 빌드 전 스크립트 — 펌웨어 판(git 커밋 짧은 번호, 고친 채면 -dirty)을 BUILD_GIT_REV 로 넣는다.
# 디버그 모드(src/debug_telemetry.cpp)의 info 메시지 «fw» 가 이 값을 싣는다 — 보드에 어느 판이 돌고 있는지 서버에서 보려는 것.
import subprocess

Import("env")  # noqa: F821 (PlatformIO 가 넣어 주는 이름)

try:
    rev = subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=7"], cwd=env.subst("$PROJECT_DIR"),  # noqa: F821
                         capture_output=True, text=True, timeout=10).stdout.strip() or "unknown"
except Exception:
    rev = "unknown"
env.Append(CPPDEFINES=[("BUILD_GIT_REV", env.StringifyMacro(rev))])  # noqa: F821
print(f"[판] BUILD_GIT_REV = {rev}")
