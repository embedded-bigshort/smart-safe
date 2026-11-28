// 여러 모듈이 같이 쓰는 시간 상수 (main.cpp «5. 금고 상태 머신» 에서 2026-11-29 옮김)
//   문서 검사기 scripts/doc_check.py 가 이 파일에서 WINDOW_TIMEOUT_MS·SOLENOID_PULSE_MS·CLOSE_HOLD_MS 를 읽어 README·docs 숫자와 맞춘다.
//   모듈 하나만 쓰는 상수는 그 모듈 파일에 둔다.
#pragma once

const unsigned long WINDOW_TIMEOUT_MS = 15000;    // 열기 유예 15초
// 솔레노이드 통전 — 2026-11-28 2.5초 → 4초 (사용자 «통전시간을 4초로 하고 타이밍 맞춰서 밀어라 라는 영어단어로 적히고 옆의 초가 뜨게 하는거어떰?»).
//   하이박스가 뚜껑을 밀어내는 힘 때문에 혀가 걸쇠받이에 눌려(선부하) 마찰이 솔레노이드 힘보다 크다. 뚜껑을 닫는 쪽으로 살짝 밀면
//   마찰이 풀려 혀가 들어가는데, 2.5초로는 그 타이밍을 맞추기 빠듯했다. 통전 중 LCD 는 «PUSH LID IN 3s» → 혀가 들어가면 «PULL NOW 2s».
//   안전 상한 SOLENOID_MAX_ON_MS(5초) 안쪽이다.
const unsigned long SOLENOID_PULSE_MS = 4000;
const unsigned long CLOSE_HOLD_MS = 3000;         // 닫힘 확정 판정 3초
