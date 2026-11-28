// 핀 배정 — 실물 배선 기준 (main.cpp «1. 하드웨어 핀 배정» 에서 2026-11-29 옮김)
#pragma once
#include <Arduino.h>

// 원본 = 볼트 구조안 «핀 배정» 표. 핀마다 전 기능 시험 스케치(v2.8)로 실물에서 확인한 값이다 (뚜껑 스위치 IO34 는 2026-11-28 풀업을 바로잡고 다시 시험해 통과).
// 솔레노이드·부저 게이트에는 10kΩ 풀다운이 있어 부팅 중에도 꺼져 있다 — setup() 맨 앞에서 한 번 더 LOW 로 잡는다.
const uint8_t PIN_SOLENOID  = 33;  // 솔레노이드 Q1(IRLZ44N) 게이트 — HIGH = 통전(걸쇠 들어감). 코일은 12V 줄에만 이어져 있다
const uint8_t PIN_OT        = 35;  // 솔레노이드 걸쇠 신호(OT) — 입력 전용·외부 10kΩ 풀업. 0 = 걸쇠 나옴(잠김 위치) · 1 = 걸쇠 들어감
const uint8_t PIN_LID       = 34;  // 뚜껑 마이크로스위치 — 입력 전용·외부 10kΩ 풀업 · 결선 COM·NO: 0 = 닫힘(레버 눌림) · 1 = 열림 (동작은 door_sensor / main 의 상태 머신 — 2026-11-28 보드 시험 됨)
const uint8_t PIN_LCD_SDA   = 21;  // I2C 1602 LCD (PCF8574 뒷판 · 레벨 변환기 경유)
const uint8_t PIN_LCD_SCL   = 22;
// 지문 AS608 = UART2 (센서 TX → IO16 · 센서 RX → IO17) — 아래 «6. 지문» 의 Serial2 기본 핀
const uint8_t KEYPAD_ROW_PINS[4] = {4, 13, 14, 18};  // 키패드 1~4번 선(행) — 입력 풀업
const uint8_t KEYPAD_COL_PINS[4] = {19, 23, 5, 15};  // 키패드 5~8번 선(열) — 한 줄씩 LOW 로 내려 훑는다 (5·15 는 스트래핑 핀이라 훑을 때만 출력)
const uint8_t PIN_RGB_R     = 26;  // RGB 모듈 (저항 내장 · 공통 GND) — PWM
const uint8_t PIN_RGB_G     = 27;
const uint8_t PIN_RGB_B     = 32;
const uint8_t PIN_BUZZER    = 25;  // 부저 Q2(IRLZ44N) 게이트 — PWM
const uint8_t PIN_12V_SENSE = 36;  // 12V 끊김 감지 — 10k/2.2k 분압 (입력 전용 · ADC1 · RTC 핀)
