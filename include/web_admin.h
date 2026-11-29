// 웹 관리 화면 — 설정 모드(금고가 직접 여는 Wi-Fi) + 평소 화면(ss-esp32.local) — 구현은 src/web_admin.cpp
//   WiFiManager 기본 포털을 대신한다. 화면 원본은 web/index.html(빌드 때 gzip 으로 줄여 넣음 — scripts/web_embed.py).
//   로그인 = 키패드 관리자 비번(0번 계정). 틀린 횟수·제한·봉인은 키패드와 같이 센다(keypad.cpp pinWebAdminCheck).
//   ⚠ 초안 — 보드에서 아직 돌려 보지 않았다.
//
// 태스크 (docs/tasks.md 규칙):
//   - 웹 서버·설정 모드·Wi-Fi 바꾸기는 통신 태스크(netTask)가 돌린다 — webBegin · webStep · webSetup*.
//   - 로그인 확인과 열기·잠그기·다시 켜기는 큐로 금고 태스크에 넘긴다 — loop() 의 webSafeStep 이 처리한다
//     (규칙 1 «상태는 금고 태스크만» · 규칙 4 «부품은 금고 태스크만» · 비번 칸·틀린 횟수도 키패드와 같은 태스크에서).
//   - 상태 화면 값(currentState·뚜껑·걸쇠 등)은 통신 태스크가 읽기만 한다.
#pragma once
#include <Arduino.h>

// 통신 태스크에서
void webBegin();                         // 웹 서버를 연다 (한 번 — WiFi.mode 를 정한 뒤). 설정 모드·평소 화면이 같은 서버를 쓴다
void webStep();                          // netStep 에서 매번 — 요청 처리 · 설정 모드 시간 한도 · 미뤄 둔 Wi-Fi 바꾸기
void webSetupBegin(unsigned long sec);   // 설정 모드를 연다 (저장된 Wi-Fi 에 못 붙었을 때) — 마지막 손길 뒤 sec 초까지
void webSetupStop();                     // 설정 모드를 닫는다 (Wi-Fi 를 다시 찾았을 때 · 시간 한도)
bool webSetupActive();                   // 설정 모드가 열려 있나 (LCD «WIFI SETUP AP» 도 이걸 본다)

// 금고 태스크에서
void webSafeStep();                      // loop() 에서 매번 — 웹이 넘긴 일 하나를 처리한다

// 웹이 금고 태스크에 넘기는 일 — webCommand 의 인자
enum WebJob : uint8_t { WEB_JOB_LOGIN = 1, WEB_JOB_UNLOCK, WEB_JOB_SEAL, WEB_JOB_REBOOT };
// webCommand 의 답
enum WebCmdResult : int8_t { WEB_DONE = 0, WEB_REFUSED_STATE = 1, WEB_REFUSED_OFF = 2 };
int webCommand(uint8_t job);             // main.cpp 가 정의 — 열기·잠그기·다시 켜기 판정은 상태 머신 쪽에 둔다
