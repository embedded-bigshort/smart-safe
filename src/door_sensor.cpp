#include "door_sensor.h"

// ========================================================
// [도어 센서 전담] 마이크로 리밋 스위치 감지 구현부
// ========================================================

// 리밋 스위치 연결 핀 번호 (ESP32 GPIO 19)
#define PIN_DOOR_SWITCH 19

// 기계적 접점 튐(채터링) 방지 대기 시간 (50ms)
const unsigned long DEBOUNCE_DELAY_MS = 50;

// 디바운스 알고리즘 상태 변수
static bool stableState = false;           // 50ms 동안 안정적으로 유지된 최종 판정값
static bool lastRawState = false;          // 바로 직전 루프에서 읽은 원시 핀 상태
static unsigned long lastDebounceTime = 0; // 접점 변화가 감지된 시점의 타임스탬프 (millis)

void door_sensor_init() {
    // 외장 저항 없이 ESP32 내부 풀업 저항 활성화 (평상시 HIGH, 스위치 눌림 시 LOW)
    pinMode(PIN_DOOR_SWITCH, INPUT_PULLUP);
    
    // 초기 핀 상태 읽어서 변수 초기화 (스위치가 눌려 접지(GND)와 연결되면 LOW)
    stableState = (digitalRead(PIN_DOOR_SWITCH) == LOW);
    lastRawState = stableState;
}

void door_sensor_update() {
    // TODO: 1. digitalRead(PIN_DOOR_SWITCH)로 현재 원시 핀 상태 읽기 (LOW이면 스위치 눌림)
    //          bool currentRaw = (digitalRead(PIN_DOOR_SWITCH) == LOW);

    // TODO: 2. 방금 읽은 값(currentRaw)이 직전 값(lastRawState)과 달라졌다면,
    //          접점 튐이 시작된 것이므로 lastDebounceTime을 현재 millis()로 갱신

    // TODO: 3. 마지막 튐 시점으로부터 50ms(DEBOUNCE_DELAY_MS) 이상 상태가 유지되었다면,
    //          진짜 문 상태가 바뀐 것으로 인정하고 stableState를 currentRaw로 확정

    // TODO: 4. 다음 루프 비교를 위해 lastRawState를 currentRaw 값으로 업데이트
}

bool door_sensor_is_closed() {
    // TODO: 채터링이 걸러진 최종 안정 상태(stableState)를 반환
    return stableState;
}
