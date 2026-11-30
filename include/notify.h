// 부저 · RGB 상태 알림 — 다른 모듈이 부르는 함수 (2026-11-29)
//   ⚠ 구현은 아직 main.cpp «5-2. 부저 · RGB 상태 알림» 에 있다 — src/notify.cpp 로 옮기는 일은 이슈 #4.
//   옮길 때 이 선언은 그대로 두고 구현만 옮긴다. 비상 표시(main.cpp emergencyIndicate)가 쓰는 buzzOff·rgbWrite 도 그때 정리한다.
#pragma once
#include <Arduino.h>
#include "fsm.h"

void notifyInit();                 // LEDC 채널 잡기 — 부저·RGB 끈 채로 시작
void notifyOk();                   // 성공 — 짧은 두 음 오름 + 초록 잠깐
void notifyFail();                 // 실패 — 낮은 긴 음 + 빨강 잠깐
void notifyLock();                 // 입력 제한·봉인 — 짧은 세 음 + 빨강 깜빡임
void notifyMode();                 // 관리자 메뉴 들어감 — 짧은 한 음 (색은 notifyTick 이 파랑으로)
void notifyState(SafeState s);     // changeState 에서 — 경보·덜 닫힘 소리
void notifyTick();                 // loop() 에서 — 부저 다음 칸 · 상태 색 · 네트워크 끊김 노랑
void notifyAllOff();               // 출력을 다 끈다 (OTA 시작 · 12V 끊김)
void buzzClick();                  // 키를 누를 때마다 아주 짧은 틱
void netLossMute();                // 키를 누르면 네트워크 끊김 소리만 멈춤
// 디버그 모드(src/debug_telemetry.cpp)가 읽는 값 — 지금 내보내는 부저·RGB (구현은 main.cpp «5-2»)
struct NotifyDbg { bool buzzing; uint32_t buzzDuty; uint32_t buzzHz; uint8_t rgb[3]; bool netLoss; bool netLossMuted; };
void notifyDebug(NotifyDbg* o);
void notifyEmergencyBlink(unsigned long redMs, unsigned long beepMs);   // 비상 표시 한 번 — 빨강 redMs · 삑 beepMs (6-2 비상 동작 · 이것만 막고 기다린다)
extern unsigned long netDownSince;   // 서버 연결이 끊긴 것을 처음 본 시각 (0 = 붙어 있음) — 디버그 모드(debug_telemetry)가 읽기만
