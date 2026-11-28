// 원격 명령 검증 도구 — 논스 중복 검사(리플레이 방어)와 HMAC-SHA256 서명 검증. 구현은 src/security.cpp
//   (main.cpp «3. 논스 중복 검사 캐시»·«4. HMAC-SHA256 서명 검증 함수» 에서 2026-11-29 옮김 · 동작은 그대로).
//   명령을 «실행» 하는 것(열기·잠그기)은 상태 머신 판정이라 main.cpp «7. 명령 무결성 검증 및 실행» 에 남는다.
#pragma once
#include <Arduino.h>

bool isNonceReused(const char* nonce);     // 이미 처리한 논스인지 보기만 한다 (기록은 서명까지 통과한 뒤 rememberNonce 로)
void rememberNonce(const char* nonce);
bool verifyHmacSha256(const char* cmd, long timestamp, const char* nonce, const char* receivedSig);   // 기기 고유 키(DERIVED_HMAC_KEY)로
