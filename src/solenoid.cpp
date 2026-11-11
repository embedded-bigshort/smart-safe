#include "solenoid.h"

// ========================================================
// [팀장님 전담] 솔레노이드 락 제어 구현부
// ========================================================

// 릴레이 제어 핀 번호 (ESP32 GPIO 18)
#define PIN_SOLENOID_RELAY 18

// 솔레노이드 과열 및 코일 화재 방지 기준 시간 (2.5초)
const unsigned long TIMEOUT_MS = 2500;

// 필수 상태 관리 변수
static bool isActive = false;              // 현재 코일 통전 여부 플래그
static unsigned long activeStartTime = 0;  // 통전 시작 타임스탬프 (millis)

void solenoid_init() {
    pinMode(PIN_SOLENOID_RELAY, OUTPUT);
    digitalWrite(PIN_SOLENOID_RELAY, LOW); // 부팅 시 안전을 위해 기본 잠김(OFF)
}

void solenoid_unlock() {
    // TODO: 1. 릴레이 핀(PIN_SOLENOID_RELAY)을 HIGH로 출력하여 솔레노이드 통전 시작
    // TODO: 2. isActive 변수를 true로 변경
    // TODO: 3. millis() 함수로 현재 시간을 activeStartTime에 기록
}

void solenoid_lock() {
    // TODO: 1. 릴레이 핀(PIN_SOLENOID_RELAY)을 LOW로 출력하여 통전 즉시 차단
    // TODO: 2. isActive 변수를 false로 변경
}

void solenoid_update() {
    // TODO: 현재 통전 중(isActive == true)인지 확인
    // TODO: 통전 중이라면, (현재시간 millis() - activeStartTime)이 TIMEOUT_MS(2500ms)를 넘었는지 검사
    // TODO: 2.5초가 지났다면 solenoid_lock()을 호출하여 과열을 방지하도록 자동 차단
}

bool solenoid_is_active() {
    // TODO: 현재 통전 상태(isActive)를 반환
    return isActive;
}
