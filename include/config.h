// 여러 모듈이 같이 쓰는 시간 상수 (main.cpp «5. 금고 상태 머신» 에서 2026-11-29 옮김)
//   문서 검사기 scripts/doc_check.py 가 이 파일에서 WINDOW_TIMEOUT_MS·SOLENOID_PULSE_MS·CLOSE_HOLD_MS 를 읽어 README·docs 숫자와 맞춘다.
//   모듈 하나만 쓰는 상수는 그 모듈 파일에 둔다.
#pragma once

// 열기 유예·솔레노이드 통전 두 값은 «기본값» 이다 — 웹 관리 화면에서 바꾼 값은 NVS times 에 있고, 지금 쓰는 값은 include/timing.h (tWindowMs · tSolMs)
const unsigned long WINDOW_TIMEOUT_MS = 15000;    // 열기 유예 15초
// 솔레노이드 통전 — 2026-11-28 2.5초 → 4초 (사용자 «통전시간을 4초로 하고 타이밍 맞춰서 밀어라 라는 영어단어로 적히고 옆의 초가 뜨게 하는거어떰?»).
//   하이박스가 뚜껑을 밀어내는 힘 때문에 혀가 걸쇠받이에 눌려(선부하) 마찰이 솔레노이드 힘보다 크다. 뚜껑을 닫는 쪽으로 살짝 밀면
//   마찰이 풀려 혀가 들어가는데, 옛 값 2.5초로는 그 타이밍을 맞추기 빠듯했다. 통전 중 LCD 는 «PUSH LID IN 3s» → 혀가 들어가면 «PULL NOW 2s».
//   안전 상한 SOLENOID_MAX_ON_MS(5초) 안쪽이다.
const unsigned long SOLENOID_PULSE_MS = 4000;
const unsigned long CLOSE_HOLD_MS = 3000;         // 닫힘 확정 판정 3초
// 흔들림 거르기 — 2026-11-28 30ms → 200ms (사용자 «지금 꽉닫혔고 지글링 떄문아님?» · «그렇게 하고 테스트 해볼꼐»).
//   닫는 중 스위치가 한 번만 풀려도 3초를 다시 세는데, 잠금고리를 걸 때의 떨림이 30ms 로는 «풀림» 으로 잡혀 14:39·14:40 에
//   «덜 닫힘» 이 났다(서버 기록 — 떨림 횟수는 못 셌다). 당김·강제 개방 감지가 0.2초 늦어지는 것은 쓰는 데 차이가 없다(에이전트 판단).
const unsigned long LID_DEBOUNCE_MS = 200;

// ⚠ 임시 — 뚜껑 스위치 없이 열던 시절의 길(인증되면 곧바로 솔레노이드 · 잠김 중 풀림을 경보로 안 봄). 사유·경과는 main.cpp lidOnEvent 위 주석.
//   지금은 false = 계획대로(당겨서 스위치가 풀리면 솔레노이드). 키패드(tempPullNow·# 길게)와 뚜껑 처리가 같이 본다.
const bool TEMP_LOCK_NO_LID = false;
// ⚠ 임시 — 디스코드 «⚙️ 세부 설정» 의 «⚡ 솔레노이드 강제 작동» (명령 FORCE_PULL · main.cpp processIncomingCommand).
//   2026-11-30 00시쯤 테이프가 뚜껑 스위치를 반쯤 눌러 두어 인증해도 «당김» 이 안 잡혀 금고가 안 열렸다. 시연 중에 그러면 무선 업로드 없이
//   디스코드에서 바로 걸쇠를 풀려고 넣었다 (사용자 2026-11-30 «그거 하나 넣어놔줘 임시로 디코에 강제 재부팅 밑에 강제 솔레노이드 작동 하는걸로
//   넣어둬줘 코드도 임시로 만들어서 넣고 시연하다가 이런 불상사가 생기면 안되니까»). false 면 금고가 명령을 거절한다.
//   뺄 때는 «FORCE_PULL» 로 찾아 펌웨어·두 서버·리스너·사용설명서에서 한 번에 지운다.
const bool TEMP_REMOTE_FORCE_PULL = true;
// 임시 걸쇠 잠금(main.cpp STATE_OPEN 의 TEMP_LOCK_NO_LID 블록)이 쓰는 값 — 키패드 절 «임시 잠금» 주석에서 함께 옮김
const unsigned long TEMP_OT_SETTLE_MS  = 300;    // 열림이 된 뒤 OT 를 안 보는 시간 (임시값 — 에이전트 판단 · ⑥ 에서 1.5초 → 0.3초)
const unsigned long TEMP_OT_HELD_MS    = 2000;   // ⑤ 걸쇠가 «들어감» 인 채 이만큼 그대로면 닫혀 눌린 것으로 본다 (임시값 — 에이전트 판단:
                                                 //   닫을 때 혀가 받이를 타고 넘는 순간은 이보다 훨씬 짧다)

// 디스코드 연결(이 금고를 어느 디코 서버가 관리하나) — 판매 기준 흐름: 처음 설정을 마치면 금고가 «연결 코드» 6자리를 LCD·웹에 띄우고,
//   산 사람이 금고 봇을 자기 디코 서버에 초대한 뒤 «/연결 ######» 을 치면 서버가 서명된 명령 LINK_OK 로 알려 준다 (src/web_admin.cpp).
//   true = 이미 연결된 금고로 시작한다 — 이 금고(시연용)는 서버·디스코드에 손으로 미리 등록돼 있다 (사용자 2026-11-29 «… 관련 셋업은 진행 되었다는
//   가정하에 만들고 있는 금고에는 그렇게 적용해둬»). 판매용으로 빌드할 때는 false.
const bool DISCORD_LINK_PRESET = true;
