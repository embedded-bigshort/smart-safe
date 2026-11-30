// LCD 1602 (I2C · PCF8574 뒷판 · 라이브러리 없이) — 구현은 src/lcd.cpp (main.cpp «5-1. LCD 상태 표시» 에서 2026-11-29 옮김)
//   1줄 = 금고 상태(관리자 메뉴 중엔 메뉴 제목, 12V 가 없으면 16번째 칸에 배터리 그림) · 2줄 = 잠깐 띄우는 안내(lcdNote), 없으면 키패드·통신 상태.
//   금고 태스크에서만 부른다 (I2C 버스를 두 태스크가 같이 쓰면 깨진다 — docs/tasks.md 규칙 4).
#pragma once
#include <Arduino.h>

void lcdInit();                                       // 부팅 때 한 번 — LCD 가 없거나 I2C 가 붙잡혀 있으면 표시만 끄고 금고는 그대로
void lcdLine(uint8_t row, const char* text);          // 한 줄을 16칸으로 채워 쓴다 (지난번과 같으면 안 보낸다)
void lcdRefresh();                                    // 상태가 바뀔 때 · loop 의 lcdTick 이 부른다
void lcdTick();                                       // loop() 에서 — 남은 초·통신 상태를 다시 본다
void lcdNote(const char* text, unsigned long ms = 3000);   // 2줄에 잠깐 띄우는 안내
void lcdNoteClear();                                  // 떠 있던 안내를 내린다 (키를 누를 때 · 업로드가 실패해 돌아왔을 때)
const char* lcdLinkText();                            // 통신 상태 글자 (ONLINE · WIFI OK NO SRV · OFFLINE (LOCAL) · WIFI SETUP AP)
void lcdSetBacklight(bool on);                        // 백라이트 비트 — lcdInit 앞에서 끄면 켜지 않은 채로 시작
void lcdBacklightOff();                               // 백라이트를 지금 끈다 (글자는 남는다)
void lcdEmergencyScreen();                            // 비상 잠에 들기 직전 한 번 — 상태 + 배터리 그림 · «OFFLINE: NO 12V»
// 디버그 모드(src/debug_telemetry.cpp)가 읽는 값 — LCD 글자는 넣지 않는다 (웹·연결 코드가 뜰 수 있다)
struct LcdDbg { bool ok; bool backlight; uint8_t addr; bool noteOn; };
void lcdDebug(LcdDbg* o);
