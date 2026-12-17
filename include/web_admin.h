// 웹 관리 화면 — 설정 모드(금고가 직접 여는 Wi-Fi) + 평소 화면(smart-safe-<기기 번호 끝 6자리>.local) — 구현은 src/web_admin.cpp
//   WiFiManager 기본 포털을 대신한다. 화면 원본은 web/index.html(빌드 때 gzip 으로 줄여 넣음 — scripts/web_embed.py).
//   ⚠ 초안 — 보드에서 아직 돌려 보지 않았다.
//
// 로그인 = 관리자 비번(키패드 0번 계정) + 6자리 인증 코드. 둘 다 HTTP 줄에 싣지 않는다:
//   1. 브라우저와 금고가 X25519 로 그 자리에서 열쇠를 맞춘다 (엿보는 쪽은 이 열쇠를 못 만든다).
//   2. 브라우저가 비번 해시(PBKDF2 — 키패드와 같은 소금·횟수)와 코드를 그 열쇠에 섞어 세션 열쇠를 만들고, 확인값만 보낸다.
//   3. 그 뒤 요청마다 세션 열쇠로 서명하고 번호를 붙인다 — 엿본 요청을 다시 보내거나 가로채 쓸 수 없다. 새 Wi-Fi 비번은 가려서 보낸다.
//   코드는 평소에는 디스코드가 준다(서버가 만들어 서명된 명령 WEB_CODE_SET 으로 보냄 — 범위 «설정만» · «열기 포함» 이 코드에 붙는다).
//   설정 모드는 Wi-Fi 가 끊긴 때라 디스코드가 닿지 않는다 — 금고 LCD 에 코드를 띄운다(범위 «설정만»).
//   처음 설정 = 설정 모드 + 관리자 비번이 아직 출고값(0000): 코드 없이 비번만으로 들어와 Wi-Fi 만 정한다(범위 «처음 설정»).
//     평소 화면에서는 출고 비번을 받지 않는다 — 키패드에서 바꾼 뒤 디스코드 코드로 들어온다.
//   설정 모드에서 Wi-Fi 를 저장하면 설정용 Wi-Fi 를 닫지 않고 붙어 본다 — 화면이 «집 Wi-Fi 의 IP · 서버 연결» 을 보고 «마치기» 로 닫는다.
//   디스코드에 아직 연결 안 된 금고(제품으로 처음 받은 금고)는 디스코드 코드를 받을 수 없으니 평소에도 LCD 코드로 들어온다.
//   «마치기» 때 연결 코드를 받아 화면·LCD 에 띄운다 → 금고 주인이 봇을 초대하고 «/연결 ######» → 서버가 LINK_OK.
//   틀린 횟수·제한·봉인은 키패드와 같이 센다(keypad.cpp pinWebAdminCheck). 같은 코드로 3번 틀리면 코드를 지운다.
//
// 태스크 (docs/tasks.md 규칙):
//   - 웹 서버·설정 모드·Wi-Fi 바꾸기·열쇠 맞추기·요청 서명 확인은 통신 태스크(netTask)가 돌린다 — webBegin · webStep · webSetup*.
//   - 로그인 확인·코드 칸·열기·잠그기·다시 켜기·LCD 코드·열고 닫는 시간 저장은 큐로 금고 태스크에 넘긴다 — loop() 의 webSafeStep 이 처리한다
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
bool webSetupTryBusy();                  // 설정 화면에서 새 Wi-Fi 를 붙여 보는 중인가 (그동안 통신 태스크는 저장된 Wi-Fi 에 붙어 보지 않는다)

// 금고 태스크에서
void webSafeStep();                      // loop() 에서 매번 — 웹이 넘긴 일 하나를 처리한다
// 디스코드가 보낸 웹 관리 코드 (서명 검증을 통과한 명령 WEB_CODE_SET:<분>:<범위 s|a>:<표식 8자리>:<암호문 12자> 의 «WEB_CODE_SET:» 뒤)
//   timestamp·nonce = 그 명령 자신의 값 (암호문을 푸는 데 쓴다). 서버로 PIN_WEB_CODE_SET 또는 PIN_WEB_CODE_BAD 를 보낸다
void webCodeSetCommand(const char* args, long timestamp, const char* nonce);
// 디스코드 연결 — 서버가 «/연결» 코드를 확인하면 보내는 서명된 명령 LINK_OK:<디코 서버 이름> 의 «LINK_OK:» 뒤.
//   연결됐음을 NVS 에 적고 LCD «DISCORD LINKED» · 사건 PIN_WEB_LINKED. 연결 코드는 처음 설정 «마치기» 나 웹에서 받는다(10분 · LCD 에도 뜸)
void webLinkCommand(const char* args);
bool webLinked();                        // 읽기만 — 디스코드에 연결된 금고인가 (config.h DISCORD_LINK_PRESET 또는 LINK_OK 를 받음)

// 웹이 금고 태스크에 넘기는 일 — webCommand 의 인자 (LOGIN·LCD·SETUP_DONE·LINK_CODE 는 web_admin.cpp 가 직접 처리)
enum WebJob : uint8_t { WEB_JOB_LOGIN = 1, WEB_JOB_UNLOCK, WEB_JOB_SEAL, WEB_JOB_REBOOT, WEB_JOB_LCD, WEB_JOB_SETUP_DONE, WEB_JOB_LINK_CODE,
                        WEB_JOB_TIMES,     // 열고 닫는 시간 저장 (web_admin.cpp 가 직접 처리 — include/timing.h)
                        WEB_JOB_FPSEC };   // 지문 보안 강도 저장 (web_admin.cpp 가 직접 처리 — include/fingerprint.h)
// webCommand 의 답
enum WebCmdResult : int8_t { WEB_DONE = 0, WEB_REFUSED_STATE = 1, WEB_BAD_VALUE = 2, WEB_FAILED = 3, WEB_UNCHANGED = 4,
                             WEB_REFUSED_ALARM = 5,     // 5 = 경보 잠금 중 (include/fsm.h alarmLock)
                             WEB_NO_DEVICE = 6 };       // 6 = 그 부품이 답하지 않음 (지문 보안 강도 — 센서 없음·끊김)
int webCommand(uint8_t job);             // main.cpp 가 정의 — 열기·잠그기·다시 켜기 판정은 상태 머신 쪽에 둔다
