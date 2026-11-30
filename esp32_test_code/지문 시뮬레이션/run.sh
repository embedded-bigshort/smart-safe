#!/bin/bash
# 지문 모듈 호스트 시뮬레이션 — 저장소 include/fingerprint.h · src/fingerprint.cpp 를 #include 만 빼고 그대로 가짜 센서(sim.cpp)에 붙여 돌린다.
# 쓰는 때: 펌웨어의 지문 코드를 고친 뒤, 보드에 올리기 전에 한 번 (끝줄이 «통과 N · 실패 0» 이어야 한다).
# ⚠ 하드웨어 시험이 아니다 — 센서 응답은 sim.cpp 의 대본이고, 보는 것은 터치·재시도·잠금·등록 상태 머신 논리뿐이다.
# 사용: bash run.sh        (맥 clang++ 필요 · 다른 저장소(worktree)의 지문 코드를 보려면 FP_REPO=/경로 bash run.sh)
set -e
REPO="${FP_REPO:-$(cd "$(dirname "$0")/../.." && pwd)}"   # 기본 = 이 저장소 (esp32_test_code/지문 시뮬레이션 에서 두 단계 위)
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
# 2026-11-29 지문 코드가 main.cpp 의 «6. 지문 인식» 절에서 모듈(include/fingerprint.h · src/fingerprint.cpp)로 옮겨졌다 — 두 파일을 통째로 쓴다.
# #include·#pragma 줄만 뺀다 (Arduino·라이브러리·다른 모듈 헤더 대신 sim.cpp 의 가짜가 들어간다)
for f in include/fingerprint.h src/fingerprint.cpp; do
  [ -s "$REPO/$f" ] || { echo "지문 코드를 못 찾았습니다 — $REPO/$f"; exit 2; }
  grep -vE '^#(include|pragma)' "$REPO/$f"
done > "$WORK/fp_block.inc"
cp "$HERE/sim.cpp" "$WORK/"
clang++ -std=c++17 -Wall -Wextra -Wno-unused-parameter -o "$WORK/sim" "$WORK/sim.cpp"
"$WORK/sim"
