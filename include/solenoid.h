#pragma once
#include <Arduino.h>

// ========================================================
// [팀장님 전담] 솔레노이드 락 제어 모듈
// - 역할: 12V 릴레이를 통한 솔레노이드 락 제어 및 과열/화재 방지
// ========================================================

// 릴레이 핀 초기화 (pinMode OUTPUT 설정 및 초기 잠김 상태 유지)
void solenoid_init();

// 잠금 해제 (릴레이 ON 및 2.5초 자동 차단 타이머 시작)
void solenoid_unlock();

// 즉시 잠금 (릴레이 OFF 차단)
void solenoid_lock();

// 2.5초 자동 차단 감시 (loop()에서 매 턴 호출)
void solenoid_update();

// 현재 통전 중인지 상태 반환
bool solenoid_is_active();
