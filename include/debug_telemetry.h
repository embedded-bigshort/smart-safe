// 전체 디버그 모드 — 켜 두면 금고가 가진 값을 서버로 주기적으로(그리고 바뀔 때) 보낸다. 구현 = src/debug_telemetry.cpp
//   (2026-11-30 사용자 «전체 디버그 모드로 모든 값 서버로 전송되고 시계열 db 로 … 저장 되게끔 해서 만들어두고 …»)
//
// 켜고 끄기 = 서명된 원격 명령 DEBUG_ON · DEBUG_OFF (main.cpp processIncomingCommand — 디스코드 «⚙️ 세부 설정» 의 단추,
//   서버 명령줄 «server.py --debug on|off»). NVS "dbg"/"on" 에 적어 두어 재부팅해도 켜진 채로 남는다.
// 보내는 곳 = MQTT safe/01/debug (QoS 0 · retain 없음). 받아서 시계열 DB 에 넣는 것은 서버의 수집기(cloud/collector)다.
//   한 메시지는 1000바이트 아래로 — esp-mqtt 보내기 버퍼(1024)를 넘기지 않는다. 종류(t):
//     snap = 상태·핀·출력·루프·힙 (DBG_SNAP_MS 마다 + 값이 바뀌면 곧바로 · 둘 사이 최소 DBG_SNAP_GAP_MS)
//     info = Wi-Fi·MQTT·태스크 스택·리셋 이유·부팅 횟수 (DBG_INFO_MS 마다)
//     mod  = 키패드·LCD·설정 상수 · fpnv = 지문·비밀 아닌 NVS 값 (둘 다 DBG_MOD_MS 마다)
//     fast = 뚜껑 IO34·걸쇠 IO35 를 1 kHz 로 읽은 1초 묶음 (그 1초 안에 한 번이라도 바뀌었을 때만)
// 비밀값은 싣지 않는다: 서명키·브로커 비번·OTA 비번·관리자/사용자 비번과 그 해시·일회용 번호·웹/연결 코드·치고 있는 숫자·
//   어느 키를 눌렀는지·LCD 글자(코드가 뜰 수 있다).
// 태스크 (docs/tasks.md): 값 모으기·묶음 만들기는 금고 태스크(loop)가, 보내기는 통신 태스크(netStep)가 한다 — 큐로 넘긴다.
#pragma once
#include <Arduino.h>

void dbgInit();                            // setup() 끝에서 한 번 — NVS 를 읽어 켜져 있었으면 다시 켠다
bool dbgEnabled();
void dbgSet(bool on, const char* via);     // 금고 태스크 — 원격 명령에서. 바뀌면 NVS 에 적는다
void dbgLoopMark();                        // loop() 맨 앞 — 루프 한 바퀴 간격을 잰다 (꺼져 있으면 아무것도 안 함)
const uint8_t DBG_SEGS = 13;               // loop 구간 수 (0 = 안 씀 · 12 = 끝 표시부터 다음 바퀴까지 = delay)
void dbgSeg(uint8_t id);                   // loop() 각 구간 끝 — 그 구간이 쓴 시간을 더한다 (느린 바퀴의 원인 가르기)
void dbgSafeStep();                        // loop() 에서 — 아날로그 샘플 · 묶음 만들기 (꺼져 있으면 아무것도 안 함)
void dbgStateChanged();                    // changeState 끝 — 다음 dbgSafeStep 에 곧바로 snap 한 장
void dbgPump();                            // netStep 에서 — 만든 묶음을 브로커로 (통신 태스크)
