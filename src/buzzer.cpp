#include "buzzer.h"

// ========================================================
// [사운드 알림 전담] 피에조 부저 멜로디 및 경보음 구현부
// ========================================================

// 피에조 부저 연결 핀 번호 (ESP32 GPIO 21)
#define PIN_BUZZER 21

// 주요 음계 주파수(Hz) 정의 표
#define NOTE_G4  392  // 솔
#define NOTE_C5  523  // 높은 도
#define NOTE_E5  659  // 높은 미
#define NOTE_A5  880  // 높은 라
#define NOTE_HI  1200 // 사이렌 고음
#define NOTE_LOW 800  // 사이렌 저음

void buzzer_init() {
    pinMode(PIN_BUZZER, OUTPUT);
}

void buzzer_beep_unlock() {
    // 힌트: tone(PIN_BUZZER, 주파수, 출력시간ms) 함수와 delay()를 활용
    // TODO: 금고가 열릴 때 기분 좋은 상승 멜로디 작성 (예: 솔 100ms -> 도 100ms -> 미 200ms)
}

void buzzer_beep_lock() {
    // TODO: 문이 정상적으로 잠겼음을 알리는 단정한 짧은 비프음 작성 (예: 높은 도 150ms 1회)
}

void buzzer_beep_warning() {
    // TODO: 문이 15초 이상 덜 닫혔을 때 사용자에게 알리는 경고음 작성
    //       (예: for문을 사용해 880Hz 음을 100ms 켜고 150ms 쉬기를 3회 반복)
}

void buzzer_beep_alarm() {
    // TODO: 도난 및 강제 개방(침입) 감지 시 경찰 사이렌 효과 작성
    //       (예: for문으로 고음 1200Hz 150ms와 저음 800Hz 150ms를 번갈아 2~3회 출력)
}
