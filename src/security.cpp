// 원격 명령 검증 도구 — 설명은 include/security.h (main.cpp 절 3·4 에서 2026-11-29 옮김 · 동작은 그대로)
#include <Arduino.h>
#include "mbedtls/md.h"
#include "security.h"
#include "log_serial.h"   // ⚠ 라이브러리 include 뒤

extern char DERIVED_HMAC_KEY[65];   // main.cpp initDeviceIdentity 가 eFuse MAC 으로 만든 기기 고유 서명 키
// ==========================================
// 3. 논스(Nonce) 중복 검사 캐시 (리플레이 방어)
// ==========================================
#define NONCE_CACHE_SIZE 16
String recentNonces[NONCE_CACHE_SIZE];
int nonceIdx = 0;

// 이미 처리한 논스인지 보기만 한다 (기록은 서명까지 통과한 뒤 rememberNonce 로)
// — 서명 없는 가짜 명령으로 캐시를 채워 진짜 논스를 밀어내는 일을 막으려는 순서
bool isNonceReused(const char* nonce) {
    if (!nonce || strlen(nonce) == 0) return true;
    for (int i = 0; i < NONCE_CACHE_SIZE; i++) {
        if (recentNonces[i].length() > 0 && recentNonces[i].equals(nonce)) {
            return true; // 이미 처리된 논스 (리플레이 공격)
        }
    }
    return false;
}

void rememberNonce(const char* nonce) {
    recentNonces[nonceIdx] = String(nonce);
    nonceIdx = (nonceIdx + 1) % NONCE_CACHE_SIZE;
}

// ==========================================
// 4. HMAC-SHA256 서명 검증 함수
// ==========================================
bool verifyHmacSha256(const char* cmd, long timestamp, const char* nonce, const char* receivedSig) {
    if (!cmd || !nonce || !receivedSig) return false;

    char msgToSign[128];
    snprintf(msgToSign, sizeof(msgToSign), "%s:%ld:%s", cmd, timestamp, nonce);

    byte hmacResult[32];
    mbedtls_md_context_t ctx;
    mbedtls_md_type_t md_type = MBEDTLS_MD_SHA256;

    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(md_type), 1);
    mbedtls_md_hmac_starts(&ctx, (const unsigned char*)DERIVED_HMAC_KEY, strlen(DERIVED_HMAC_KEY));
    mbedtls_md_hmac_update(&ctx, (const unsigned char*)msgToSign, strlen(msgToSign));
    mbedtls_md_hmac_finish(&ctx, hmacResult);
    mbedtls_md_free(&ctx);

    char calculatedSig[65];
    for (int i = 0; i < 32; i++) {
        sprintf(&calculatedSig[i * 2], "%02x", (unsigned int)hmacResult[i]);
    }
    calculatedSig[64] = '\0';

    return (strcmp(calculatedSig, receivedSig) == 0);
}


// ==========================================
// 4-1. 일회용 비밀번호 암호문 풀기 (디스코드 «🔑 일회용 비밀번호» — 서버 «🔑 일회용 비밀번호» 절과 같은 식)
// ==========================================
// 기기 키(DERIVED_HMAC_KEY = 명령 서명 키와 같은 유도)에서 암호 전용 키를 한 번 더 갈라 낸다:
//   암호 키 = HMAC-SHA256(기기 키, "SSPI-TEMP-PIN-v1") · 키 흐름 = HMAC-SHA256(암호 키, "<timestamp>:<nonce>") 앞 6바이트
//   번호 = 암호문 XOR 키 흐름. 논스는 금고가 두 번 받지 않으므로 키 흐름이 겹치지 않고, 서명이 암호문까지 덮는다.
static const char TEMP_PIN_ENC_LABEL[] = "SSPI-TEMP-PIN-v1";
#define TEMP_PIN_DIGITS 6

static int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool tempPinDecrypt(const char* cipherHex, long timestamp, const char* nonce, char* out, size_t outLen) {
    if (!cipherHex || !nonce || !out || outLen < TEMP_PIN_DIGITS + 1) return false;
    memset(out, 0, outLen);
    if (strlen(cipherHex) != TEMP_PIN_DIGITS * 2) return false;
    const mbedtls_md_info_t* sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    uint8_t encKey[32], stream[32];
    char iv[40];
    snprintf(iv, sizeof(iv), "%ld:%s", timestamp, nonce);
    bool ok = mbedtls_md_hmac(sha, (const unsigned char*)DERIVED_HMAC_KEY, strlen(DERIVED_HMAC_KEY),
                              (const unsigned char*)TEMP_PIN_ENC_LABEL, strlen(TEMP_PIN_ENC_LABEL), encKey) == 0 &&
              mbedtls_md_hmac(sha, encKey, sizeof(encKey), (const unsigned char*)iv, strlen(iv), stream) == 0;
    for (int i = 0; ok && i < TEMP_PIN_DIGITS; i++) {
        int hi = hexNibble(cipherHex[i * 2]), lo = hexNibble(cipherHex[i * 2 + 1]);
        char c = (hi < 0 || lo < 0) ? 0 : (char)(((hi << 4) | lo) ^ stream[i]);
        if (c < '0' || c > '9') ok = false;
        else out[i] = c;
    }
    memset(encKey, 0, sizeof(encKey));
    memset(stream, 0, sizeof(stream));
    if (!ok) memset(out, 0, outLen);
    return ok;
}
