#pragma once
#include <Arduino.h>

// ========================================================
// [사운드 알림 전담] 피에조 부저 멜로디 및 경보음 모듈
// - 역할: 금고 동작 상태별 청각적 피드백 제공
// ========================================================

// 부저 핀 초기화
void buzzer_init();

// 인증 성공 해제 알림 (상승 멜로디)
void buzzer_beep_unlock();

// 문 잠김 확정 알림 (짧은 단음)
void buzzer_beep_lock();

// 문 덜 닫힘 경고 알림 (경고음 비프 반복)
void buzzer_beep_warning();

// 침입 감지 긴급 알림 (고/저음 사이렌)
void buzzer_beep_alarm();
