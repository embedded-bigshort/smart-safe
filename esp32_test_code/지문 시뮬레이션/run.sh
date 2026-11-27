#!/bin/bash
# 지문 블록 호스트 시뮬레이션 — 저장소 src/main.cpp 의 «6. 지문 인식» 블록을 그대로 뽑아 가짜 센서(sim.cpp)에 붙여 돌린다.
# 쓰는 때: 펌웨어의 지문 코드를 고친 뒤, 보드에 올리기 전에 한 번 (끝줄이 «통과 N · 실패 0» 이어야 한다).
# ⚠ 하드웨어 시험이 아니다 — 센서 응답은 sim.cpp 의 대본이고, 보는 것은 터치·재시도·잠금·등록 상태 머신 논리뿐이다.
# 사용: bash run.sh        (맥 clang++ 필요 · 다른 저장소의 main.cpp 를 보려면 FP_REPO=/경로 bash run.sh)
set -e
REPO="${FP_REPO:-$(cd "$(dirname "$0")/../.." && pwd)}"   # 기본 = 이 저장소 (esp32_test_code/지문 시뮬레이션 에서 두 단계 위)
HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
# «6. 지문 인식» 절 하나만 — 다음 절 머리(// 6-1. · // 7. 등)에서 멈춘다 (통합 뒤 6 과 7 사이에 키패드·12V 절이 들어옴)
awk '/^\/\/ 6\. 지문 인식/{f=1; print; next} f && /^\/\/ [0-9]+(-[0-9]+)?\. /{f=0} f' "$REPO/src/main.cpp" > "$WORK/fp_block.inc"
[ -s "$WORK/fp_block.inc" ] || { echo "지문 블록을 못 찾았습니다 — $REPO/src/main.cpp 의 «6. 지문 인식» 절 확인"; exit 2; }
cp "$HERE/sim.cpp" "$WORK/"
clang++ -std=c++17 -Wall -Wextra -Wno-unused-parameter -o "$WORK/sim" "$WORK/sim.cpp"
"$WORK/sim"
