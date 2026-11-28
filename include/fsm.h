// 금고 상태 머신 — 상태 이름과, 모듈이 같이 쓰는 선언 (main.cpp «5. 금고 상태 머신» 에서 2026-11-29 옮김)
//   상태를 바꾸는 것(changeState)과 판정은 main.cpp 의 상태 머신(금고 태스크)만 한다. 모듈은 읽기·구동만 하고 사건을 알린다.
#pragma once
#include <Arduino.h>

enum SafeState {
    STATE_LOCKED,            // 닫힘/잠김 (기본)
    STATE_OPENING_WINDOW,    // 인증 성공 후 15초 열림 유예 상태 (솔레노이드 미통전)
    STATE_SOLENOID_ACTIVE,   // 뚜껑 당김 감지 -> 솔레노이드 순간 통전(SOLENOID_PULSE_MS) (지금 «뚜껑 당김» = 시리얼 o 뿐 — 아래 «뚜껑 스위치»)
    STATE_OPEN,              // 열림 상태
    STATE_CLOSING,           // 닫는 중 — 걸쇠가 체결된 뒤(혀 눌림 → 펴짐) 스위치 3초 연속 눌림 대기 · 15초 안에 안 되면 덜 닫힘
    STATE_AJAR_WARNING,      // 덜 닫힘 경고 — CLOSING 에서 15초 안에 «3초 이어서 눌림» 이 안 되면 (lidPoll·loop — 실측 전 코드)
    STATE_FORCED_ENTRY       // 강제 개방 (경보)
};

extern SafeState currentState;           // 지금 상태 — main.cpp 가 정의
extern unsigned long stateTimer;         // 지금 상태에 들어선 시각(millis)
void changeState(SafeState newState, const char* reason);
const char* stateCode(SafeState s);      // 서버로 보내는 상태 이름 (LOCKED 등)
void publishEvent(const char* eventType, const char* detail);   // 사건 한 건을 서버로 (끊겨 있으면 보관했다 보냄)
