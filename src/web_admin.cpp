// 웹 관리 화면 — 설명·태스크 규칙·로그인 방식은 include/web_admin.h
//   ⚠ 초안 — 빌드만 했고 보드에서 아직 돌려 보지 않았다.
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Update.h>
#include <Preferences.h>      // 디스코드 연결 여부 (NVS 이름공간 "weblink" — on · name)
#include <ArduinoJson.h>
#include <esp_system.h>       // esp_fill_random
#include <esp_mac.h>          // esp_read_mac — 연결 요청에 MAC 을 싣는다
#include "mbedtls/md.h"
#include "mbedtls/ecdh.h"     // X25519 — 브라우저와 그 자리에서 열쇠를 맞춘다
#include "web_admin.h"
#include "web_page.h"         // 빌드 때 scripts/web_embed.py 가 web/index.html 을 gzip 으로 줄여 만든다
#include "config.h"
#include "fsm.h"
#include "keypad.h"
#include "fingerprint.h"
#include "lcd.h"
#include "timing.h"         // 열고 닫는 시간 — 기기 설정 탭에서 읽고 바꾼다
#include "log_serial.h"       // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// main.cpp 가 정의 — 상태 화면이 읽기만 한다 (docs/tasks.md 규칙 1)
extern volatile bool mqttConnected;
extern volatile bool otaActive;          // 파일로 올리기도 ArduinoOTA 와 같은 깃발을 세운다 → 금고 태스크가 출력을 끄고 기다린다
extern int lidStable;                    // 뚜껑 스위치 0 = 눌림(닫힘) · 1 = 떨어짐 · -1 = 모름
extern int otStable;                     // 걸쇠 신호 0 = 나와 있음 · 1 = 들어감 · -1 = 모름
extern unsigned long solenoidOnAt;       // 0 = 꺼짐
extern bool v12Present;
extern char DERIVED_HMAC_KEY[65];        // 기기 고유 서명 키 — 디스코드 코드 암호문을 푸는 열쇠도 여기서 갈라 낸다
extern char DEVICE_DSN[32];              // 기기 번호(SSPI-SAFE-MAC 뒤 6자리) — 서버가 이 번호로 금고를 알아본다 (처음 설정 화면에 보인다)

// ---------- 값 ---------- (시간 값은 전부 임시값 — 에이전트 판단, 이유는 줄 끝)
extern char NET_HOST_NAME[24];           // 공유기 목록 이름 Smart-Safe-<MAC 뒤 6자리> (main.cpp initDeviceIdentity)
extern char MDNS_NAME[24];               // 같은 망 주소 smart-safe-<소문자 6자리> → <이름>.local (main.cpp) — 예전 ss-esp32
static char setupApSsid[33];             // 설정용 Wi-Fi 이름 = <공유기 목록 이름>-Setup (webSetupBegin 에서 만든다 — 예전 SSPI-SmartSafe-AP · 2026-12-01 사용자 «추천대로 해주고»)
const unsigned long SESSION_IDLE_MS    = 10UL * 60UL * 1000UL;   // 10분 안 쓰면 끝 (공유기 관리 화면 흔한 값)
// 세션 상한 — 써도 이만큼이면 끝. 로그인 때는 «처음 값»(NVS webcfg/sessmin · 없으면 15분)으로 시작하고, 화면의 [연장]·시간 고르기로
//   고른 상한을 그때부터 다시 센다 (사용자 2026-12-01 «둘 다» · «15~60분 까지 15분 단위로 넣고 기본값은 15분으로 해줘 기본값도 설정 할수 있게 해줘»).
//   연장 횟수 제한은 두지 않는다 (ONS·DWP 디자인 시스템 권고 — 에이전트 판단). 10분 안 쓰면 끝나는 것은 그대로 — 화면이 2초마다 상태를 묻는 동안은 걸리지 않는다
static const uint8_t SESSION_MINUTES_OK[] = {15, 30, 45, 60};
static const uint8_t SESSION_DEF_MIN = 15;
static uint8_t sessDefMin = SESSION_DEF_MIN;   // 처음 값 — webBegin 이 NVS 에서 읽는다
static bool sessMinOk(unsigned long v) { for (uint8_t m : SESSION_MINUTES_OK) if (v == m) return true; return false; }
const unsigned long HANDSHAKE_MS       = 60UL * 1000UL;          // 열쇠를 맞춘 뒤 확인값이 올 때까지 (비번 해시 계산 + 여유)
const unsigned long LOGIN_GAP_MS       = 500;                    // 열쇠 맞추기 사이 최소 간격 (몰아치기로 통신 태스크를 붙잡지 못하게)
const unsigned long LCD_CODE_MS        = 3UL * 60UL * 1000UL;    // 설정 모드 LCD 코드가 사는 시간
const unsigned long LCD_GAP_MS         = 20UL * 1000UL;          // LCD 코드 다시 띄우기 간격
const uint8_t       CODE_TRIES         = 3;                      // 같은 코드로 이만큼 틀리면 코드를 지운다 (흔한 OTP 3~5회 중 짧은 쪽)
static const uint8_t CODE_MINUTES_OK[] = {3, 5, 10};             // 디스코드 코드가 사는 시간으로 받는 값 (서버 기본 5분)
const unsigned long WEB_JOB_WAIT_MS    = 3000;                   // 금고 태스크 답을 기다리는 상한 (HMAC 두 번 ~수 ms + 여유)
const unsigned long WEB_APPLY_DELAY_MS = 800;                    // 답을 보낸 뒤 Wi-Fi 바꾸기·다시 켜기까지 (답이 브라우저에 닿을 틈)
const unsigned long LINK_CODE_MS       = 10UL * 60UL * 1000UL;   // 디스코드 연결 코드가 사는 시간 (봇 초대·서버 고르기까지 여유)
const unsigned long WIFI_TRY_MS        = 20UL * 1000UL;          // 설정 모드에서 새 Wi-Fi 에 붙어 보는 상한 (보통 3~8초 · 느린 공유기 여유)

static const char LOGIN_LABEL[] = "SSPI-WEB-v1";        // 세션 열쇠 msg 맨 앞 — 화면(web/index.html)과 같은 값
static const char ENC_LABEL[]   = "SSPI-WEB-ENC-v1";    // 요청 안 비밀을 가리는 키 흐름
static const char LINK_LABEL[]  = "SSPI-LINK-v1|";      // 연결 코드 확인값 — 서버가 «/연결» 로 친 코드와 대조한다 (코드 자체는 서버로 안 보냄)
static const char CODE_LABEL[]  = "SSPI-WEB-CODE-v1";   // 디스코드 코드 암호문 — 서버와 같은 값 (임시 비밀번호는 SSPI-TEMP-PIN-v1)
enum : uint8_t { SCOPE_SET = 1, SCOPE_ALL = 2, SCOPE_INIT = 3 };   // 설정만 · 열기 포함 · 처음 설정(Wi-Fi 만)
enum : uint8_t { NEED_OPEN = 0, NEED_ANY, NEED_SET, NEED_ALL };    // 문이 요구하는 것 — 로그인 없이 · 처음 설정 포함 아무 로그인 · 설정 로그인 · 열기 포함 로그인
enum : uint8_t { TRY_NONE = 0, TRY_RUN, TRY_OK, TRY_FAIL };       // 설정 모드에서 새 Wi-Fi 붙어 보기 — 없음 · 붙는 중 · 붙음 · 못 붙음
#define LOGIN_MSG_BASE (sizeof(LOGIN_LABEL) - 1 + 32 * 3 + 16)   // 라벨 · 맞춘 열쇠 · 브라우저 열쇠 · 금고 열쇠 · 금고 난수 (코드는 금고 태스크가 붙인다)
#define WEB_LOGIN_NOCODE 10                              // pinWebAdminCheck 답과 겹치지 않는 값 — 살아 있는 코드가 없음

static WebServer server(80);
static DNSServer dns;                    // 설정 모드에서만 — 모든 이름을 금고로 돌려 폰이 설정 화면을 띄우게 한다
static bool serverStarted = false;
static bool setupActive = false;
static unsigned long setupLimitMs = 0, setupLastTouchMs = 0;

// 통신 태스크 — 열쇠 맞추기 (한 번에 하나 · 확인값 한 번에 끝)
static bool hsLive = false;
static unsigned long hsAt = 0, lastStartMs = 0, lastLcdMs = 0;
static uint8_t hsPriv[32], hsPub[32], hsNonce[16];

// 통신 태스크 — 세션 (한 번에 하나 — 새로 로그인하면 옛 세션은 끝난다). 열쇠는 RAM 에만
static struct { bool live; char sid[17]; uint8_t key[32]; uint32_t ctr; unsigned long last, start, limit; uint8_t scope; bool lcd; char tag[9]; } sess;   // tag = 로그인한 코드의 표식 (누가 바꿨나 — 서버가 표식과 받은 사람을 이어 둔다)

// 금고 태스크 — 지금 살아 있는 인증 코드 (디스코드 또는 LCD). 값은 찍지 않는다
static struct { char code[7]; uint8_t scope; bool lcd; unsigned long setAt, life; uint8_t tries; char tag[9]; } wcode;

// 통신 태스크 → 금고 태스크 일 · 답 (한 번에 하나 — 웹 서버가 요청을 하나씩 처리한다)
struct WebJobMsg { uint8_t kind; uint8_t msg[LOGIN_MSG_BASE]; uint8_t proof[32]; char ip[16]; uint32_t tWin, tSol; uint8_t fpLv; uint8_t scope; char tag[9]; };   // tWin·tSol·fpLv·scope·tag = 기기 설정 저장
struct WebDoneMsg { int8_t code; uint8_t scope; bool lcd; uint8_t triesLeft; uint16_t fails; uint32_t wait; uint8_t key[32]; char link[7]; char tag[9]; };
static QueueHandle_t jobQ = NULL, doneQ = NULL;
static unsigned long safeRebootAt = 0;   // 금고 태스크 — 다시 켜기 답을 보낸 뒤 이때 다시 켠다

// 통신 태스크 — 답을 보낸 뒤에 할 일
static bool wifiApplyPending = false, wifiForgetPending = false, restartPending = false, finishPending = false;
static uint8_t tryState = TRY_NONE, tryWhy = 0;   // 설정 모드 붙어 보기 — 결과는 상태 화면(/api/status)으로 알린다
static unsigned long tryAt = 0;

// 디스코드 연결 — 통신 태스크가 읽고, 금고 태스크가 LINK_OK 를 받으면 바꾼다
static volatile bool linkOn = false;
static char linkName[33] = "";
static struct { char code[7]; unsigned long setAt; } lcode;   // 금고 태스크 — 지금 살아 있는 연결 코드 (값은 찍지 않는다)
static unsigned long applyAt = 0;
static char pendSsid[33], pendPass[65];
static bool scanOwned = false;           // 이 화면이 시작한 훑기인가 (설정 모드의 «저장된 Wi-Fi 훑기» 와 섞이지 않게)
static bool upAccepted = false, upOk = false;
static const char* upErr = NULL;        // 문에서 거절한 까닭 — 몸통을 다 받은 뒤 한 번 답한다
static int upErrCode = 0;
static mbedtls_md_context_t upSha;       // 올라오는 파일의 SHA-256 — 서명된 머리줄 X-SS-File 의 값과 대조한다
static size_t upWant = 0, upGot = 0;
static uint8_t upWantSha[32];

// ---------- 작은 도구 ----------
static const char* buildStamp() {        // 이 파일을 컴파일한 시각 «2026-11-29 17:40» — 판 번호가 생기기 전까지 쓰는 표시
    static char out[20];
    if (out[0]) return out;
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = {__DATE__[0], __DATE__[1], __DATE__[2], 0};
    int mon = (strstr(months, m) - months) / 3 + 1;
    int day = atoi(__DATE__ + 4);
    snprintf(out, sizeof(out), "%.4s-%02d-%02d %.5s", __DATE__ + 7, mon, day, __TIME__);
    return out;
}

static bool hmac256(const uint8_t* key, size_t klen, const uint8_t* msg, size_t mlen, uint8_t* out) {
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, klen, msg, mlen, out) == 0;
}
static bool sameBytes(const uint8_t* a, const uint8_t* b, size_t n) {   // 걸린 시간으로 어디서 틀렸는지 안 드러나게 끝까지
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i];
    return d == 0;
}
static void toHex(const uint8_t* b, size_t n, char* out) {
    for (size_t i = 0; i < n; i++) snprintf(out + i * 2, 3, "%02x", b[i]);
}
static int nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static bool fromHex(const String& s, uint8_t* out, size_t n) {   // 정확히 n 바이트가 아니면 false
    if (s.length() != n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        int hi = nib(s[i * 2]), lo = nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}
static int webRng(void*, unsigned char* out, size_t len) { esp_fill_random(out, len); return 0; }

// X25519 (RFC 7748) — 열쇠는 32바이트 작은 끝 먼저. 화면 쪽은 web/index.html 의 C.x25519
static bool x25519Keypair(uint8_t* priv, uint8_t* pub) {
    mbedtls_ecp_group g; mbedtls_mpi d; mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&q);
    bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
              mbedtls_ecdh_gen_public(&g, &d, &q, webRng, NULL) == 0 &&
              mbedtls_mpi_write_binary_le(&d, priv, 32) == 0 &&
              mbedtls_mpi_write_binary_le(&q.X, pub, 32) == 0;
    mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_ecp_point_free(&q);
    return ok;
}
static bool x25519Shared(const uint8_t* priv, const uint8_t* peer, uint8_t* out) {
    mbedtls_ecp_group g; mbedtls_mpi d, z; mbedtls_ecp_point q;
    mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_mpi_init(&z); mbedtls_ecp_point_init(&q);
    uint8_t p[32];
    memcpy(p, peer, 32);
    p[31] &= 0x7f;                       // RFC 7748 — 맨 윗 비트는 버린다 (화면 쪽과 같게)
    bool ok = mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
              mbedtls_mpi_read_binary_le(&d, priv, 32) == 0 &&
              mbedtls_mpi_read_binary_le(&q.X, p, 32) == 0 &&
              mbedtls_mpi_lset(&q.Z, 1) == 0 &&
              mbedtls_ecdh_compute_shared(&g, &z, &q, &d, webRng, NULL) == 0 &&   // 작은 차수 점(전부 0 이 되는 열쇠)은 여기서 거절된다
              mbedtls_mpi_write_binary_le(&z, out, 32) == 0;
    mbedtls_ecp_group_free(&g); mbedtls_mpi_free(&d); mbedtls_mpi_free(&z); mbedtls_ecp_point_free(&q);
    return ok;
}

static void sendJson(int code, JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    server.sendHeader("Cache-Control", "no-store");
    server.send(code, "application/json", out);
}
static void sendErr(int code, const char* err) {
    JsonDocument d;
    d["err"] = err;
    sendJson(code, d);
}

// 몸통(text/plain 에 담긴 a=1&b=2 꼴)에서 이름 하나 — 서명은 몸통 그대로에 걸리므로 폼으로 풀지 않고 여기서 푼다
static String bodyArg(const char* key) {
    const String& b = server.arg("plain");
    String want = String(key) + "=";
    int at = 0;
    while (at <= (int)b.length()) {
        int end = b.indexOf('&', at);
        if (end < 0) end = b.length();
        if (b.startsWith(want, at)) {
            String raw = b.substring(at + want.length(), end), out;
            for (unsigned i = 0; i < raw.length(); i++) {
                char c = raw[i];
                if (c == '+') out += ' ';
                else if (c == '%' && i + 2 < raw.length() && nib(raw[i + 1]) >= 0 && nib(raw[i + 2]) >= 0) {
                    out += (char)((nib(raw[i + 1]) << 4) | nib(raw[i + 2]));
                    i += 2;
                } else out += c;
            }
            return out;
        }
        at = end + 1;
    }
    return "";
}

// 주소창의 이름이 이 금고인가 — 다른 사이트가 DNS 를 바꿔치기해 이 화면을 부르는 것(DNS 리바인딩)을 막는다
static bool hostOk() {
    String h = server.hostHeader();
    int colon = h.indexOf(':');
    if (colon >= 0) h = h.substring(0, colon);
    h.toLowerCase();
    if (h == String(MDNS_NAME) + ".local") return true;
    if (WiFi.status() == WL_CONNECTED && h == WiFi.localIP().toString()) return true;
    if (setupActive && h == WiFi.softAPIP().toString()) return true;
    return false;
}

static void endSession(const char* why) {
    if (!sess.live) return;
    Serial.printf("[웹] 세션 끝 (%s)\n", why);
    memset(&sess, 0, sizeof(sess));
}
static const char* scopeName(uint8_t s) { return s == SCOPE_ALL ? "all" : s == SCOPE_INIT ? "init" : "set"; }
static const char* scopeKo(uint8_t s) { return s == SCOPE_ALL ? "열기 포함" : s == SCOPE_INIT ? "처음 설정 — Wi-Fi 만" : "설정만"; }
static String addrNow() {                // 지금 이 금고에 닿는 IP — 집 Wi-Fi 에 붙었으면 그 IP, 아니면 설정용 Wi-Fi 의 IP
    return WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
}

// 요청 서명 확인 — 머리줄 X-SS-Sid · X-SS-Ctr(늘어나는 번호) · X-SS-Mac = HMAC(세션 열쇠, "sid|번호|방식|경로|몸통")
//   몸통 = 보낸 text/plain 그대로 (파일 올리기는 X-SS-File 값). 번호가 지난 것 이하면 다시 보낸 요청이라 거절한다
static bool sessionOk(const char* bodyForMac) {
    if (!sess.live) return false;
    unsigned long now = millis();
    if (now - sess.last > SESSION_IDLE_MS) { endSession("10분 안 씀"); return false; }
    if (now - sess.start > sess.limit) { endSession("상한 시간 다 됨"); return false; }
    String sid = server.header("X-SS-Sid"), ctrS = server.header("X-SS-Ctr"), macS = server.header("X-SS-Mac");
    uint8_t mac[32], want[32];
    if (sid != sess.sid || ctrS.length() == 0 || ctrS.length() > 9 || !fromHex(macS, mac, 32)) return false;
    uint32_t ctr = strtoul(ctrS.c_str(), NULL, 10);
    String m = sid + "|" + ctrS + "|" + (server.method() == HTTP_POST ? "POST" : "GET") + "|" + server.uri() + "|" +
               (bodyForMac ? String(bodyForMac) : server.arg("plain"));
    if (!hmac256(sess.key, 32, (const uint8_t*)m.c_str(), m.length(), want) || !sameBytes(mac, want, 32)) {
        Serial.printf("[웹] 서명이 맞지 않는 요청을 버렸습니다 (%s %s)\n", server.method() == HTTP_POST ? "POST" : "GET", server.uri().c_str());
        return false;
    }
    if (ctr <= sess.ctr) {
        Serial.printf("[웹] 이미 받은 번호의 요청을 버렸습니다 (번호 %lu ≤ %lu — 다시 보낸 요청)\n", (unsigned long)ctr, (unsigned long)sess.ctr);
        return false;
    }
    sess.ctr = ctr;
    sess.last = now;
    return true;
}

// 모든 /api 요청의 문 — 이름 확인 · 우리 화면이 붙이는 머리줄(X-SS — 다른 사이트의 폼 전송을 막는다) · 서명 · 범위
//   통과면 NULL, 아니면 답할 오류 이름 (*code 에 HTTP 번호)
static const char* guardWhy(uint8_t need, int* code, const char* bodyForMac = NULL) {
    *code = 403;
    if (!hostOk()) return "host";
    if (server.header("X-SS") != "1") return "csrf";
    if (need == NEED_OPEN) return NULL;
    *code = 401;
    if (!sessionOk(bodyForMac)) return "login";
    *code = 403;
    if (need >= NEED_SET && sess.scope == SCOPE_INIT) return "scope";   // 처음 설정 세션은 Wi-Fi 고르기·저장·붙어 보기·마치기만
    if (need == NEED_ALL && sess.scope != SCOPE_ALL) return "scope";
    return NULL;
}
static bool guard(uint8_t need) {
    int code;
    const char* why = guardWhy(need, &code);
    if (why) sendErr(code, why);
    return why == NULL;
}

// 금고 태스크에 일을 넘기고 답을 기다린다 (통신 태스크만 멈춘다 — 금고 태스크는 계속 돈다)
static bool askSafe(WebJobMsg* j, WebDoneMsg* done) {
    if (!jobQ || !doneQ || otaActive) return false;
    xQueueReset(doneQ);                  // 지난번에 늦게 온 답을 버린다
    bool sent = xQueueSend(jobQ, j, 0) == pdTRUE;
    memset(j, 0, sizeof(*j));            // 맞춘 열쇠가 든 칸을 지운다
    if (!sent) return false;
    return xQueueReceive(doneQ, done, pdMS_TO_TICKS(WEB_JOB_WAIT_MS)) == pdTRUE;
}
static bool askSafeKind(uint8_t kind, WebDoneMsg* done) {
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    j.kind = kind;
    return askSafe(&j, done);
}

// ---------- 쪽 ----------
static void handleNotFound();
static void handlePage() {
    if (setupActive && !hostOk()) { handleNotFound(); return; }   // 설정 모드에서 다른 이름으로 왔으면 금고 주소로 돌린다 (API 이름 검사에 안 걸리게)
    server.sendHeader("Content-Encoding", "gzip");
    server.sendHeader("Cache-Control", "no-cache");
    server.send_P(200, "text/html; charset=utf-8", (const char*)WEB_PAGE_GZ, WEB_PAGE_GZ_LEN);
}

static void handleNotFound() {
    if (setupActive) {                   // 설정 모드: 폰의 «인터넷 되나» 확인 주소를 모두 설정 화면으로 돌린다 (캡티브 포털)
        server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/");
        server.send(302, "text/plain", "");
        return;
    }
    server.send(404, "text/plain", "not found");
}

static void handleHello() {
    if (!guard(NEED_OPEN)) return;
    uint16_t fails; uint32_t lockLeft; bool sealed;
    pinWebStatus(&fails, &lockLeft, &sealed);   // 막힘·봉인은 LCD 에도 뜨는 값이라 로그인 전에 알려 준다 (입력하기 전에 알게)
    JsonDocument d;
    d["mode"] = setupActive ? "setup" : "normal";
    // 처음 설정 = 설정 모드 + 관리자 비번이 아직 출고값(0000) — 비번만으로 들어와 Wi-Fi 만 정한다.
    //   출고값인지를 로그인 전에 알리는 것은 이때뿐이다 (설정용 Wi-Fi 비밀번호를 아는 사람만 닿는다 · 평소 화면에서는 알리지 않는다)
    bool first = setupActive && pinWebFactory();
    d["first"] = first;
    d["via"] = first ? "first" : (setupActive || !linkOn) ? "lcd" : "discord";   // 코드를 어디서 받나 (처음 설정은 코드 없음 · 디스코드에 안 이어진 금고는 LCD)
    d["link"] = linkOn ? "done" : "none";
    if (linkOn && linkName[0]) d["linkName"] = linkName;
    d["ip"] = addrNow();
    if (first) d["dsn"] = DEVICE_DSN;    // 서버가 이 번호로 금고를 알아본다 — 처음 설정 화면에 보여 서버 등록과 맞춰 보게
    d["name"] = MDNS_NAME;
    d["build"] = buildStamp();
    d["lock"] = lockLeft;
    d["sealed"] = sealed;
    d["setupLeft"] = setupActive ? (long)((setupLimitMs - (millis() - setupLastTouchMs)) / 1000) : 0;
    sendJson(200, d);
}

static uint16_t nextLimitIn(uint16_t fails) {   // 다음 제한(5·10·15·20·25·30번)까지 남은 횟수 — 화면 안내용
    static const uint16_t at[] = {5, 10, 15, 20, 25, 30};
    for (uint16_t a : at) if (a > fails) return a - fails;
    return 0;
}

// 로그인 1 — 열쇠 맞추기: 금고 공개 열쇠 · 난수 · 비번 해시의 소금·횟수를 준다
static void handleLoginStart() {
    if (!guard(NEED_OPEN)) return;
    if (lastStartMs && millis() - lastStartMs < LOGIN_GAP_MS) { sendErr(429, "slow"); return; }
    lastStartMs = millis();
    uint16_t fails; uint32_t lockLeft; bool sealed;
    pinWebStatus(&fails, &lockLeft, &sealed);
    if (sealed) { sendErr(423, "sealed"); return; }
    if (lockLeft) {
        JsonDocument d;
        d["err"] = "locked";
        d["wait"] = lockLeft;
        sendJson(423, d);
        return;
    }
    uint8_t salt[16];
    uint32_t rounds = 0;
    if (!pinWebKdf(salt, &rounds)) { sendErr(503, "noadmin"); return; }
    if (!x25519Keypair(hsPriv, hsPub)) {
        Serial.println("[웹] 열쇠를 만들지 못했습니다 (mbedtls X25519) — 로그인을 받을 수 없습니다");
        sendErr(500, "key");
        return;
    }
    esp_fill_random(hsNonce, sizeof(hsNonce));
    hsLive = true;
    hsAt = millis();
    char b[65], n[33], s[33];
    toHex(hsPub, 32, b); toHex(hsNonce, 16, n); toHex(salt, 16, s);
    JsonDocument d;
    d["b"] = b;
    d["n"] = n;
    d["salt"] = s;
    d["rounds"] = rounds;
    sendJson(200, d);
}

// 로그인 2 — 확인값: 브라우저 공개 열쇠(a)와 확인값(p)만 온다. 비번·코드는 오지 않는다
static void handleLoginFinish() {
    if (!guard(NEED_OPEN)) return;
    String ip = server.client().remoteIP().toString();
    if (!hsLive || millis() - hsAt > HANDSHAKE_MS) {
        hsLive = false;
        memset(hsPriv, 0, sizeof(hsPriv));
        sendErr(409, "hs");
        return;
    }
    hsLive = false;                      // 열쇠 맞추기 한 번에 확인값 한 번
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    uint8_t peer[32], z[32];
    bool form = fromHex(bodyArg("a"), peer, 32) && fromHex(bodyArg("p"), j.proof, 32);
    bool keyOk = form && x25519Shared(hsPriv, peer, z);
    memset(hsPriv, 0, sizeof(hsPriv));
    if (!keyOk) {
        Serial.printf("[웹] 로그인 확인값의 꼴이 틀렸습니다 (%s · %s)\n", ip.c_str(), form ? "열쇠" : "모양");
        sendErr(400, form ? "key" : "form");
        return;
    }
    size_t o = 0;
    memcpy(j.msg + o, LOGIN_LABEL, sizeof(LOGIN_LABEL) - 1); o += sizeof(LOGIN_LABEL) - 1;
    memcpy(j.msg + o, z, 32); o += 32;
    memcpy(j.msg + o, peer, 32); o += 32;
    memcpy(j.msg + o, hsPub, 32); o += 32;
    memcpy(j.msg + o, hsNonce, 16);
    memset(z, 0, sizeof(z));
    j.kind = WEB_JOB_LOGIN;
    strlcpy(j.ip, ip.c_str(), sizeof(j.ip));
    WebDoneMsg done;
    if (!askSafe(&j, &done)) { sendErr(503, "busy"); return; }
    JsonDocument d;
    bool first = done.code == PIN_WEB_FACTORY && done.scope == SCOPE_INIT;   // 처음 설정 — 출고 비번이 맞았다 (Wi-Fi 만 되는 세션)
    if (done.code == PIN_WEB_OK || first) {
        bool replaced = sess.live;
        memset(&sess, 0, sizeof(sess));
        uint8_t r[8];
        esp_fill_random(r, sizeof(r));
        toHex(r, 8, sess.sid);
        memcpy(sess.key, done.key, 32);
        memset(done.key, 0, sizeof(done.key));
        sess.last = sess.start = millis();
        sess.limit = (unsigned long)sessDefMin * 60000UL;
        sess.scope = done.scope;
        sess.lcd = done.lcd;
        strlcpy(sess.tag, done.tag, sizeof(sess.tag));
        sess.live = true;
        uint8_t conf[32];
        char confHex[65];
        hmac256(sess.key, 32, (const uint8_t*)"device", 6, conf);   // 금고도 같은 열쇠를 가졌다는 표시 — 화면이 대조한다
        toHex(conf, 32, confHex);
        Serial.printf("[웹] 관리자 로그인 (%s · %s · %s)%s\n", ip.c_str(), scopeKo(sess.scope),
                      first ? "출고 비번만" : sess.lcd ? "코드 LCD" : "코드 디스코드", replaced ? " — 옛 세션은 끝남" : "");
        d["ok"] = true;
        d["sid"] = sess.sid;
        d["scope"] = scopeName(sess.scope);
        d["via"] = first ? "first" : sess.lcd ? "lcd" : "discord";
        d["idle"] = SESSION_IDLE_MS / 1000;
        d["max"] = sess.limit / 1000;
        d["conf"] = confHex;
        sendJson(200, d);
        return;
    }
    switch (done.code) {
        case WEB_LOGIN_NOCODE:
            Serial.printf("[웹] 살아 있는 인증 코드가 없어 로그인을 받지 않았습니다 (%s — 틀린 횟수에 안 셈)\n", ip.c_str());
            sendErr(401, "nocode");
            return;
        case PIN_WEB_FACTORY:
            sendErr(403, "factory");
            return;
        case PIN_WEB_LOCKED:
            d["err"] = "locked";
            d["wait"] = done.wait;
            sendJson(423, d);
            return;
        case PIN_WEB_SEALED:
            sendErr(423, "sealed");
            return;
        default:
            d["err"] = "wrong";
            d["fails"] = done.fails;
            d["next"] = nextLimitIn(done.fails);
            if (done.scope != SCOPE_INIT) d["tries"] = done.triesLeft;   // 0 이면 코드를 지웠다 (처음 설정은 코드가 없어 안 보냄)
            sendJson(401, d);
            return;
    }
}

// 설정 모드 — 금고 LCD 에 6자리 코드를 띄운다 (디스코드가 닿지 않을 때의 두 번째 열쇠 = 금고 앞에 있다는 증거)
static void handleLoginLcd() {
    if (!guard(NEED_OPEN)) return;
    if (!setupActive && linkOn) { sendErr(409, "mode"); return; }   // 디스코드에 이어진 금고는 평소엔 디스코드 코드로
    if (lastLcdMs && millis() - lastLcdMs < LCD_GAP_MS) {
        JsonDocument d;
        d["err"] = "slow";
        d["wait"] = (LCD_GAP_MS - (millis() - lastLcdMs) + 999) / 1000;
        sendJson(429, d);
        return;
    }
    lastLcdMs = millis();
    WebDoneMsg done;
    if (!askSafeKind(WEB_JOB_LCD, &done)) { sendErr(503, "busy"); return; }
    JsonDocument d;
    d["ok"] = true;
    d["life"] = LCD_CODE_MS / 1000;
    sendJson(200, d);
}

static void handleLogout() {
    if (!guard(NEED_ANY)) return;
    endSession("로그아웃");
    JsonDocument d;
    d["ok"] = true;
    sendJson(200, d);
}

static void handleStatus() {
    if (!guard(NEED_ANY)) return;
    bool linked = WiFi.status() == WL_CONNECTED;
    uint16_t fails = 0;
    uint32_t lockLeft = 0;
    bool sealed = false;
    pinWebStatus(&fails, &lockLeft, &sealed);
    JsonDocument d;
    d["state"] = stateCode(currentState);
    d["stateSec"] = (millis() - stateTimer) / 1000;
    d["lid"] = lidStable;
    d["ot"] = otStable;
    d["sol"] = solenoidOnAt != 0;
    d["v12"] = v12Present;
    d["ssid"] = linked ? WiFi.SSID() : "";
    d["rssi"] = linked ? WiFi.RSSI() : 0;
    d["ip"] = addrNow();
    d["ap"] = setupActive;
    if (setupActive) d["apIp"] = WiFi.softAPIP().toString();
    d["dsn"] = DEVICE_DSN;
    d["link"] = linkOn ? "done" : "none";
    if (linkOn && linkName[0]) d["linkName"] = linkName;
    d["try"] = tryState == TRY_RUN ? "run" : tryState == TRY_OK ? "ok" : tryState == TRY_FAIL ? "fail" : "";
    if (tryState) d["trySsid"] = pendSsid;
    if (tryState == TRY_FAIL) d["tryWhy"] = tryWhy == WL_NO_SSID_AVAIL ? "nossid" : tryWhy == WL_CONNECT_FAILED ? "pass" : "other";
    d["mqtt"] = (bool)mqttConnected;
    d["kpFails"] = fails;
    d["kpLock"] = lockLeft;
    d["kpSealed"] = sealed;
    d["fp"] = fpAvailable;
    d["up"] = millis() / 1000;
    d["scope"] = scopeName(sess.scope);
    d["sessLeft"] = (sess.limit - (millis() - sess.start)) / 1000;
    d["sessMin"] = sess.limit / 60000;
    d["sessDef"] = sessDefMin;
    d["alock"] = alarmLock ? (alarmLockByDiscord ? 2 : 1) : 0;   // 경보 잠금 1 · 디스코드 강제 잠금 2 — 열기 단추를 막고 까닭을 보인다
    d["tWin"] = tWindowMs;   // 열고 닫는 시간 — 화면의 «남은 초» 고리·열기 확인 문구가 이 값을 쓴다
    d["tSol"] = tSolMs;
    sendJson(200, d);
}

static void replyCmd(int8_t code, const char* what) {
    if (code == WEB_DONE) {
        JsonDocument d;
        d["ok"] = true;
        sendJson(200, d);
    } else {
        if (code == WEB_REFUSED_ALARM) { sendErr(423, "alarm"); return; }   // 경보 잠금 — 까닭은 webCommand 가 찍었다
        Serial.printf("[웹] %s 를 받지 않았습니다 (지금 상태에서는 안 받음)\n", what);
        sendErr(409, "state");
    }
}

static void handleCmd() {
    String c = bodyArg("c");              // 무엇을 할지 먼저 읽어 문이 요구할 범위를 고른다 (서명은 문이 몸통 전체에 본다)
    if (!guard(c == "UNLOCK" ? NEED_ALL : NEED_SET)) return;   // 열기는 «열기 포함» 코드로 연 세션만 · 강제 잠금은 언제나
    uint8_t job = c == "UNLOCK" ? WEB_JOB_UNLOCK : c == "SEAL" ? WEB_JOB_SEAL : 0;
    if (!job) { sendErr(400, "cmd"); return; }
    WebDoneMsg done;
    if (!askSafeKind(job, &done)) { sendErr(503, "busy"); return; }
    replyCmd(done.code, c.c_str());
}

static void handleReboot() {
    if (!guard(NEED_SET)) return;
    WebDoneMsg done;
    if (!askSafeKind(WEB_JOB_REBOOT, &done)) { sendErr(503, "busy"); return; }
    replyCmd(done.code, "다시 켜기");
}

// 열고 닫는 시간 (기기 설정 탭) — 지금 값 · 기본값 · 받는 범위 (include/timing.h).
//   닫힘 확인·덜 닫힘은 아직 상수라 화면에 글자로만 있다 — 뚜껑 모듈 이슈 #3 뒤에 같은 방식으로 붙인다
static void handleTimes() {
    if (!guard(NEED_SET)) return;
    JsonDocument d;
    d["win"] = tWindowMs;
    d["sol"] = tSolMs;
    d["winDef"] = WINDOW_TIMEOUT_MS;
    d["solDef"] = SOLENOID_PULSE_MS;
    d["winMin"] = TIMES_WIN_MIN_MS;
    d["winMax"] = TIMES_WIN_MAX_MS;
    d["solMin"] = TIMES_SOL_MIN_MS;
    d["solMax"] = TIMES_SOL_MAX_MS;
    d["step"] = TIMES_STEP_MS;
    sendJson(200, d);
}

// 저장 — 몸통 win=<ms>&sol=<ms>. 범위는 여기서 한 번 보고, 잠김 확인·NVS 쓰기·기록·사건은 금고 태스크가 한다 (값은 다음 열기부터).
//   «설정만» 코드로 연 세션도 된다 (사용자 2026-12-01 «설정만으로도» — 범위가 정해져 있고 금고를 열지는 않는다). 처음 설정 세션은 안 된다
static void handleTimesSave() {
    if (!guard(NEED_SET)) return;
    String w = bodyArg("win"), s = bodyArg("sol");
    char *e1 = NULL, *e2 = NULL;
    unsigned long win = strtoul(w.c_str(), &e1, 10), sol = strtoul(s.c_str(), &e2, 10);
    if (w.length() == 0 || w.length() > 6 || *e1 || s.length() == 0 || s.length() > 6 || *e2 || !timesValid(win, sol)) {
        Serial.printf("[웹] 열고 닫는 시간 — 범위 밖 값이라 받지 않았습니다 (win=%.8s · sol=%.8s)\n", w.c_str(), s.c_str());
        sendErr(400, "range");
        return;
    }
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    j.kind = WEB_JOB_TIMES;
    j.tWin = win;
    j.tSol = sol;
    j.scope = sess.scope;
    strlcpy(j.tag, sess.tag, sizeof(j.tag));
    strlcpy(j.ip, server.client().remoteIP().toString().c_str(), sizeof(j.ip));
    WebDoneMsg done;
    if (!askSafe(&j, &done)) { sendErr(503, "busy"); return; }
    if (done.code == WEB_REFUSED_STATE) { sendErr(409, "state"); return; }
    if (done.code == WEB_BAD_VALUE) { sendErr(400, "range"); return; }
    if (done.code == WEB_FAILED) { sendErr(500, "nvs"); return; }
    JsonDocument d;
    d["ok"] = true;
    d["same"] = done.code == WEB_UNCHANGED;
    d["win"] = tWindowMs;
    d["sol"] = tSolMs;
    sendJson(200, d);
}

// 지문 보안 강도 (기기 설정 탭) — 지금 값 · 처음 값 · 고를 수 있는 값 (include/fingerprint.h). 센서가 없으면 avail=false
static void handleFpSec() {
    if (!guard(NEED_SET)) return;
    JsonDocument d;
    d["lv"] = fpSecLevel;
    d["def"] = FP_SEC_DEF;
    JsonArray a = d["opts"].to<JsonArray>();
    a.add(FP_SEC_LOW);
    a.add(FP_SEC_MID);
    a.add(FP_SEC_HIGH);
    d["avail"] = fpAvailable;
    sendJson(200, d);
}

// 저장 — 몸통 lv=2|3|4. 값은 여기서 한 번 보고, 잠김 확인·센서에 쓰기·NVS·기록·사건은 금고 태스크가 한다 (바로 다음 터치부터).
//   «설정만» 코드로 연 세션도 된다 (열고 닫는 시간과 같은 까닭 — 금고를 열지 않는다). 처음 설정 세션은 안 된다
static void handleFpSecSave() {
    if (!guard(NEED_SET)) return;
    String v = bodyArg("lv");
    uint8_t lv = (v.length() == 1 && v[0] >= '0' && v[0] <= '9') ? (uint8_t)(v[0] - '0') : 0;
    if (!fpSecValid(lv)) {
        Serial.printf("[웹] 지문 보안 강도 — 2·3·4 밖의 값이라 받지 않았습니다 (lv=%.8s)\n", v.c_str());
        sendErr(400, "range");
        return;
    }
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    j.kind = WEB_JOB_FPSEC;
    j.fpLv = lv;
    j.scope = sess.scope;
    strlcpy(j.tag, sess.tag, sizeof(j.tag));
    strlcpy(j.ip, server.client().remoteIP().toString().c_str(), sizeof(j.ip));
    WebDoneMsg done;
    if (!askSafe(&j, &done)) { sendErr(503, "busy"); return; }
    if (done.code == WEB_REFUSED_STATE) { sendErr(409, "state"); return; }
    if (done.code == WEB_BAD_VALUE) { sendErr(400, "range"); return; }
    if (done.code == WEB_NO_DEVICE) { sendErr(503, "sensor"); return; }
    if (done.code == WEB_FAILED) { sendErr(500, "fail"); return; }
    JsonDocument d;
    d["ok"] = true;
    d["same"] = done.code == WEB_UNCHANGED;
    d["lv"] = fpSecLevel;
    sendJson(200, d);
}

// 세션 연장 — 몸통 min=15|30|45|60 (없으면 지금 상한). 고른 상한을 지금부터 다시 센다. 처음 설정 세션도 된다 (Wi-Fi 고르다 끊기지 않게)
static void handleSessionExtend() {
    if (!guard(NEED_ANY)) return;
    String m = bodyArg("min");
    unsigned long want = sess.limit;
    if (m.length()) {
        unsigned long v = strtoul(m.c_str(), NULL, 10);
        if (m.length() > 2 || !sessMinOk(v)) { sendErr(400, "min"); return; }
        want = v * 60000UL;
    }
    unsigned long before = (sess.limit - (millis() - sess.start)) / 1000;
    sess.start = millis();
    sess.limit = want;
    Serial.printf("[웹] 세션 연장 — 남은 %lu:%02lu → %lu분 (%s · %s · %s)\n", before / 60, before % 60, want / 60000,
                  server.client().remoteIP().toString().c_str(), scopeKo(sess.scope), m.length() ? "시간 고름" : "연장");
    JsonDocument d;
    d["ok"] = true;
    d["sessLeft"] = want / 1000;
    d["sessMin"] = want / 60000;
    sendJson(200, d);
}

// 세션 처음 값 바꾸기 — 몸통 min=15|30|45|60. 다음 로그인부터 쓴다 (지금 세션은 그대로 — 바로 늘리려면 [연장]). «설정만» 코드로도 된다
static void handleSessionDefault() {
    if (!guard(NEED_SET)) return;
    String m = bodyArg("min");
    unsigned long v = strtoul(m.c_str(), NULL, 10);
    if (m.length() == 0 || m.length() > 2 || !sessMinOk(v)) { sendErr(400, "min"); return; }
    uint8_t before = sessDefMin;
    if (v != before) {
        Preferences p;
        bool ok = p.begin("webcfg", false) && p.putUChar("sessmin", (uint8_t)v) == 1;
        p.end();
        if (!ok) { Serial.println("[웹] ⚠ 웹 로그인 유지 시간 처음 값을 NVS 에 쓰지 못했습니다 — 그대로"); sendErr(500, "nvs"); return; }
        sessDefMin = (uint8_t)v;
        Serial.printf("[웹] 웹 로그인 유지 시간 처음 값 %u분 → %lu분 (%s · %s · 표식 %s) — 다음 로그인부터\n", before, v,
                      server.client().remoteIP().toString().c_str(), scopeKo(sess.scope), sess.tag);
    }
    JsonDocument d;
    d["ok"] = true;
    d["sessDef"] = sessDefMin;
    sendJson(200, d);
}

static void handleScan() {
    if (!guard(NEED_ANY)) return;
    int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        JsonDocument d;
        d["scanning"] = true;
        sendJson(200, d);
        return;
    }
    if (n >= 0 && scanOwned) {
        JsonDocument d;
        JsonArray list = d["list"].to<JsonArray>();
        for (int16_t i = 0; i < n && i < 20; i++) {
            if (WiFi.SSID(i).length() == 0) continue;   // 이름을 숨긴 Wi-Fi 는 고를 수 없다
            JsonObject o = list.add<JsonObject>();
            o["s"] = WiFi.SSID(i);
            o["r"] = WiFi.RSSI(i);
            o["l"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
        }
        WiFi.scanDelete();
        scanOwned = false;
        sendJson(200, d);
        return;
    }
    if (n >= 0) WiFi.scanDelete();       // 다른 쪽(설정 모드의 저장된 Wi-Fi 훑기)이 남긴 결과 — 버리고 새로 훑는다
    WiFi.enableSTA(true);                // 설정 모드에서는 AP 만 켜 두므로 훑는 동안 접속 기능을 켠다
    scanOwned = WiFi.scanNetworks(true) != WIFI_SCAN_FAILED;
    JsonDocument d;
    d["scanning"] = scanOwned;
    if (!scanOwned) d["err"] = "scan";
    sendJson(200, d);
}

// 새 Wi-Fi 비번은 가려서 온다 (pe) — 키 흐름 블록 i = HMAC(세션 열쇠, "SSPI-WEB-ENC-v1|<이 요청 번호>|<i>"). 화면 C.seal 과 같은 식
static bool unseal(const String& hex, char* out, size_t outLen) {
    size_t n = hex.length() / 2;
    if (hex.length() % 2 || n >= outLen) return false;
    uint8_t ks[32];
    for (size_t i = 0; i < n; i++) {
        if (i % 32 == 0) {
            char lab[48];
            snprintf(lab, sizeof(lab), "%s|%lu|%u", ENC_LABEL, (unsigned long)sess.ctr, (unsigned)(i / 32));
            if (!hmac256(sess.key, 32, (const uint8_t*)lab, strlen(lab), ks)) return false;
        }
        int hi = nib(hex[i * 2]), lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (char)(((hi << 4) | lo) ^ ks[i % 32]);
    }
    out[n] = 0;
    memset(ks, 0, sizeof(ks));
    return true;
}

static void handleWifiSave() {
    if (!guard(NEED_ANY)) return;
    String s = bodyArg("ssid");
    char p[65];
    if (!unseal(bodyArg("pe"), p, sizeof(p))) { sendErr(400, "form"); return; }
    size_t pl = strlen(p);
    bool okLen = s.length() >= 1 && s.length() <= 32 && (pl == 0 || (pl >= 8 && pl <= 63));
    if (!okLen) { memset(p, 0, sizeof(p)); sendErr(400, "len"); return; }
    strlcpy(pendSsid, s.c_str(), sizeof(pendSsid));
    strlcpy(pendPass, p, sizeof(pendPass));
    memset(p, 0, sizeof(p));
    wifiApplyPending = true;
    applyAt = millis() + WEB_APPLY_DELAY_MS;
    Serial.printf("[웹] Wi-Fi 를 '%s' 로 %s (비밀번호 %u자 — 값은 찍지 않음)\n", pendSsid,
                  setupActive ? "붙어 봅니다 — 설정용 Wi-Fi 는 열어 둠" : "바꿉니다", (unsigned)strlen(pendPass));
    if (setupActive) { tryState = TRY_RUN; tryAt = millis(); }   // 화면이 바로 «붙는 중» 을 보게 (실제 시작은 webStep)
    JsonDocument d;
    d["ok"] = true;
    d["try"] = setupActive;              // 설정 모드면 붙어 본다 — 결과는 /api/status 의 try
    sendJson(200, d);
}

// 디스코드 연결 코드 새로 받기 — 아직 연결 안 된 금고만 (코드가 시간이 다 됐을 때 · 마치기 뒤 다시 들어와서)
static void handleLinkCode() {
    if (!guard(NEED_ANY)) return;
    if (linkOn) { sendErr(409, "linked"); return; }
    WebDoneMsg done;
    if (!askSafeKind(WEB_JOB_LINK_CODE, &done) || done.code != WEB_DONE) { sendErr(503, "busy"); return; }
    JsonDocument d;
    d["code"] = done.link;
    d["life"] = LINK_CODE_MS / 1000;
    memset(done.link, 0, sizeof(done.link));
    sendJson(200, d);
}

// 설정 모드 마치기 — 새 Wi-Fi 에 붙은 것을 화면에서 본 뒤 누른다. 디스코드에 «설정 마침 · IP» 를 남기고 설정용 Wi-Fi 를 닫는다
//   (서버에 아직 못 붙었어도 마칠 수 있다 — 사건은 금고가 보관했다가 붙으면 보낸다)
static void handleSetupFinish() {
    if (!guard(NEED_ANY)) return;
    if (!setupActive || tryState != TRY_OK || WiFi.status() != WL_CONNECTED) { sendErr(409, "state"); return; }
    String ip = WiFi.localIP().toString();
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    j.kind = WEB_JOB_SETUP_DONE;
    strlcpy(j.ip, ip.c_str(), sizeof(j.ip));
    WebDoneMsg done;
    askSafe(&j, &done);                  // 바빠서 못 남겨도 마치기는 한다 (로그는 통신 태스크가 남긴다)
    char link[7] = "";
    if (!linkOn && askSafeKind(WEB_JOB_LINK_CODE, &done) && done.code == WEB_DONE) strlcpy(link, done.link, sizeof(link));   // 제품으로 처음 받은 금고 — 이어서 디스코드에 연결할 코드
    Serial.printf("[웹] 설정 모드를 마칩니다 — '%s' · IP %s · 서버 %s\n", WiFi.SSID().c_str(), ip.c_str(), mqttConnected ? "연결됨" : "아직 못 붙음");
    JsonDocument d;
    d["ok"] = true;
    d["ip"] = ip;
    d["mqtt"] = (bool)mqttConnected;
    d["link"] = linkOn ? "done" : "none";
    if (link[0]) { d["linkCode"] = link; d["linkLife"] = LINK_CODE_MS / 1000; }
    memset(link, 0, sizeof(link));
    sendJson(200, d);
    finishPending = true;
    applyAt = millis() + WEB_APPLY_DELAY_MS;
}

static void handleWifiForget() {
    if (!guard(NEED_ALL)) return;        // 지우면 디스코드·서버와 끊긴다 — «열기 포함» 코드로 연 세션만
    if (currentState != STATE_LOCKED) { sendErr(409, "state"); return; }   // 다시 켜므로 잠김일 때만 (원격 재부팅과 같은 이유)
    wifiForgetPending = true;
    applyAt = millis() + WEB_APPLY_DELAY_MS;
    Serial.println("[웹] 저장된 Wi-Fi 를 지우고 다시 켭니다 — 켜지면 설정 모드가 열립니다");
    JsonDocument d;
    d["ok"] = true;
    sendJson(200, d);
}

static void handleFwCheck() {
    if (!guard(NEED_SET)) return;
    // 서버에서 새 판을 찾는 길은 아직 없다 — 판 번호·서버의 판 목록·받기 확인이 먼저다 (원격 펌웨어 업데이트 설계 1~3단계)
    JsonDocument d;
    d["current"] = buildStamp();
    d["latest"] = nullptr;
    d["note"] = "서버에서 새 판을 찾는 기능은 아직 없어요. 지금은 파일로 올리기만 돼요.";
    sendJson(200, d);
}

// 파일로 올리기 — 몸통이 다 온 뒤 부른다
static void handleUploadDone() {
    if (upErr) { sendErr(upErrCode, upErr); upErr = NULL; return; }
    if (!upAccepted) { sendErr(400, "file"); return; }
    upAccepted = false;
    if (upOk) {
        Serial.println("[웹] 펌웨어를 올렸습니다 (크기·SHA-256 서명값과 일치) — 다시 켭니다");
        JsonDocument d;
        d["ok"] = true;
        sendJson(200, d);
        restartPending = true;
        applyAt = millis() + WEB_APPLY_DELAY_MS;
    } else {
        Serial.printf("[웹] 펌웨어 올리기 실패: %s — 금고는 그대로 돕니다\n", Update.hasError() ? Update.errorString() : "크기 또는 SHA-256 가 서명값과 다름");
        logSetPaused(false);
        otaActive = false;
        sendErr(500, "update");
    }
}

// 머리줄 X-SS-File = "<바이트 수>:<SHA-256 16진수>" — 이 값이 서명 대상 몸통이다 (파일 몸통은 다 받은 뒤 이 값과 대조)
static void handleUploadChunk() {
    HTTPUpload& up = server.upload();
    if (up.status == UPLOAD_FILE_START) {
        upAccepted = false;
        upOk = false;
        String fh = server.header("X-SS-File");
        upErr = guardWhy(NEED_ALL, &upErrCode, fh.c_str());   // 거절이면 나머지 조각은 버리고 끝에서 답한다
        int colon = fh.indexOf(':');
        if (!upErr) {
            upWant = colon > 0 ? strtoul(fh.substring(0, colon).c_str(), NULL, 10) : 0;
            if (upWant == 0 || colon < 0 || !fromHex(fh.substring(colon + 1), upWantSha, 32)) { upErr = "file"; upErrCode = 400; }
        }
        if (!upErr && currentState != STATE_LOCKED) { upErr = "state"; upErrCode = 409; }   // 다 올리면 다시 켜므로 잠김일 때만
        if (upErr) {
            Serial.printf("[웹] 펌웨어 파일 올리기를 받지 않았습니다 (%s)\n", upErr);
            return;
        }
        upAccepted = true;
        otaActive = true;                // 금고 태스크가 솔레노이드·부저를 끄고 LCD 에 «OTA UPDATING» 을 띄운다 (규칙 4)
        logSetPaused(true);
        Serial.printf("[웹] 펌웨어 파일 올리기 시작 (%s · %u B)\n", up.filename.c_str(), (unsigned)upWant);
        upGot = 0;
        mbedtls_md_init(&upSha);
        upOk = mbedtls_md_setup(&upSha, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 0) == 0 &&
               mbedtls_md_starts(&upSha) == 0 && Update.begin(upWant);
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (upAccepted && upOk) {
            upGot += up.currentSize;
            upOk = upGot <= upWant && mbedtls_md_update(&upSha, up.buf, up.currentSize) == 0 &&
                   Update.write(up.buf, up.currentSize) == up.currentSize;
        }
    } else if (up.status == UPLOAD_FILE_END) {
        if (upAccepted) {
            uint8_t got[32];
            bool same = upOk && upGot == upWant && mbedtls_md_finish(&upSha, got) == 0 && sameBytes(got, upWantSha, 32);
            mbedtls_md_free(&upSha);
            if (same) upOk = Update.end(true);
            else { Update.abort(); upOk = false; }
        }
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        if (upAccepted) {
            Update.abort();
            mbedtls_md_free(&upSha);
            upOk = false;
            Serial.println("[웹] 펌웨어 올리기가 중간에 끊겼습니다 — 금고는 그대로 돕니다");
            logSetPaused(false);
            otaActive = false;
            upAccepted = false;
        }
    }
}

// ---------- 밖에서 부르는 것 ----------
void webBegin() {
    if (serverStarted) return;
    {   // 세션 처음 값 (기기 설정 «웹 로그인 유지 시간») — 없거나 정한 값이 아니면 15분
        Preferences p;
        if (p.begin("webcfg", true)) {
            unsigned long v = p.getUChar("sessmin", SESSION_DEF_MIN);
            p.end();
            sessDefMin = sessMinOk(v) ? (uint8_t)v : SESSION_DEF_MIN;
        }
    }
    {   // 디스코드 연결 여부 — 미리 연결된 금고(config.h)거나 LINK_OK 를 받아 적어 둔 금고
        Preferences p;
        p.begin("weblink", false);
        linkOn = DISCORD_LINK_PRESET || p.getBool("on", false);
        p.getString("name", linkName, sizeof(linkName));
        p.end();
        Serial.printf("[웹] 디스코드 연결: %s\n", linkOn ? (DISCORD_LINK_PRESET ? "연결됨 (미리 연결된 금고 — config.h)" : "연결됨") : "아직 안 됨 — 처음 설정을 마치면 연결 코드를 띄웁니다");
    }
    jobQ = xQueueCreate(1, sizeof(WebJobMsg));
    doneQ = xQueueCreate(1, sizeof(WebDoneMsg));
    static const char* hdrs[] = {"X-SS", "X-SS-Sid", "X-SS-Ctr", "X-SS-Mac", "X-SS-File"};
    server.collectHeaders(hdrs, 5);
    server.on("/", HTTP_GET, handlePage);
    server.on("/api/hello", HTTP_GET, handleHello);
    server.on("/api/login/start", HTTP_POST, handleLoginStart);
    server.on("/api/login/finish", HTTP_POST, handleLoginFinish);
    server.on("/api/login/lcd", HTTP_POST, handleLoginLcd);
    server.on("/api/logout", HTTP_POST, handleLogout);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/cmd", HTTP_POST, handleCmd);
    server.on("/api/reboot", HTTP_POST, handleReboot);
    server.on("/api/wifi/scan", HTTP_GET, handleScan);
    server.on("/api/wifi/save", HTTP_POST, handleWifiSave);
    server.on("/api/wifi/forget", HTTP_POST, handleWifiForget);
    server.on("/api/setup/finish", HTTP_POST, handleSetupFinish);
    server.on("/api/link/code", HTTP_POST, handleLinkCode);
    server.on("/api/session/extend", HTTP_POST, handleSessionExtend);
    server.on("/api/session/default", HTTP_POST, handleSessionDefault);
    server.on("/api/times", HTTP_GET, handleTimes);
    server.on("/api/times", HTTP_POST, handleTimesSave);
    server.on("/api/fpsec", HTTP_GET, handleFpSec);
    server.on("/api/fpsec", HTTP_POST, handleFpSecSave);
    server.on("/api/fw/check", HTTP_GET, handleFwCheck);
    server.on("/api/fw/upload", HTTP_POST, handleUploadDone, handleUploadChunk);
    server.onNotFound(handleNotFound);
    server.begin();
    serverStarted = true;
    Serial.printf("[웹] 관리 화면을 열었습니다 (80번 · 화면 gzip %u B · 로그인 = 관리자 비번 + 인증 코드 · 처음 설정은 출고 비번만)\n", (unsigned)WEB_PAGE_GZ_LEN);
}

void webSetupBegin(unsigned long sec) {
    if (setupActive) return;
    WiFi.mode(WIFI_AP);                  // 옛 WiFiManager 와 같다 — 설정 모드 동안 접속 기능은 끄고 훑을 때만 켠다
    snprintf(setupApSsid, sizeof(setupApSsid), "%s-Setup", NET_HOST_NAME);
#ifdef SECRET_SETUP_AP_PASS
    bool locked = strlen(SECRET_SETUP_AP_PASS) >= 8 && WiFi.softAP(setupApSsid, SECRET_SETUP_AP_PASS);
    if (!locked) WiFi.softAP(setupApSsid);
#else
    bool locked = false;
    WiFi.softAP(setupApSsid);
#endif
    dns.start(53, "*", WiFi.softAPIP());
    setupActive = true;
    setupLimitMs = sec * 1000UL;
    setupLastTouchMs = millis();
    Serial.printf("[웹] 설정 모드를 열었습니다 — Wi-Fi '%s' (%s) · http://%s/ · 마지막 손길 뒤 %lu초까지 · 로그인 = 관리자 비번 + LCD 코드 (출고 비번이면 비번만 — 처음 설정)\n",
                  setupApSsid, locked ? "비밀번호 있음" : "비밀번호 없음 — src/.env 에 SETUP_AP_PASS 가 없거나 8자 미만",
                  WiFi.softAPIP().toString().c_str(), sec);
}

void webSetupStop() {
    if (!setupActive) return;
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);                 // 붙어 보기로 붙은 집 Wi-Fi 는 그대로 둔다 (접속 기능은 켠 채 AP 만 끈다)
    setupActive = false;
    tryState = TRY_NONE;
    if (sess.live && sess.scope == SCOPE_INIT) endSession("설정 모드가 닫혀 처음 설정 세션도 끝");   // 처음 설정 세션은 설정용 Wi-Fi 안에서만
}

bool webSetupActive() { return setupActive; }
bool webSetupTryBusy() { return setupActive && (wifiApplyPending || tryState == TRY_RUN); }
bool webLinked() { return linkOn; }

// 금고 태스크 — 서버가 «/연결» 코드를 확인했다 (서명 검증은 main.cpp 가 이미 했다)
void webLinkCommand(const char* args) {
    char name[33];
    size_t n = 0;
    for (const char* c = args; *c && n < sizeof(name) - 1; c++) if ((uint8_t)*c >= 0x20) name[n++] = *c;   // 제어 문자만 거른다 (한글 이름 그대로)
    name[n] = 0;
    Preferences p;
    p.begin("weblink", false);
    p.putBool("on", true);
    p.putString("name", name);
    p.end();
    strlcpy(linkName, name, sizeof(linkName));
    linkOn = true;
    memset(&lcode, 0, sizeof(lcode));
    lcdNote("DISCORD LINKED");
    char detail[48];
    snprintf(detail, sizeof(detail), "name=%s", name);
    publishEvent("PIN_WEB_LINKED", detail);
    Serial.printf("[웹] 디스코드에 연결됐습니다 — 서버 «%s» (이제 웹 관리 코드는 디스코드에서 받습니다)\n", name);
}

void webStep() {
    if (!serverStarted) return;
    if (setupActive) {
        dns.processNextRequest();
        if (WiFi.softAPgetStationNum() > 0) setupLastTouchMs = millis();   // 폰이 붙어 있는 동안은 닫지 않는다
        if (millis() - setupLastTouchMs >= setupLimitMs) webSetupStop();   // 닫힌 것은 netStep 이 로그로 남긴다
    }
    if (hsLive && millis() - hsAt > HANDSHAKE_MS) { hsLive = false; memset(hsPriv, 0, sizeof(hsPriv)); }
    server.handleClient();
    if (tryState == TRY_RUN && !wifiApplyPending) {
        wl_status_t w = WiFi.status();
        if (w == WL_CONNECTED && millis() - tryAt > 1500) {   // 바로 앞 연결의 «붙음» 이 남아 있을 틈을 넘긴 뒤에만
            tryState = TRY_OK;
            Serial.printf("[웹] 붙어 보기 성공 — '%s' · IP %s · %lu초 (설정용 Wi-Fi 는 «마치기» 나 시간 한도까지 열어 둠)\n",
                          pendSsid, WiFi.localIP().toString().c_str(), (millis() - tryAt) / 1000);
        } else if (millis() - tryAt >= WIFI_TRY_MS) {
            tryState = TRY_FAIL;
            tryWhy = (uint8_t)w;
            WiFi.disconnect(false, false);   // 붙어 보기만 멈춘다 (저장값은 다음 저장이 덮어쓴다)
            WiFi.enableSTA(false);
            Serial.printf("[웹] 붙어 보기 실패 — '%s' (%s · %lu초) · 설정용 Wi-Fi 는 그대로\n", pendSsid,
                          w == WL_NO_SSID_AVAIL ? "이름이 안 보임" : w == WL_CONNECT_FAILED ? "비밀번호가 틀렸을 수 있음" : "답 없음",
                          WIFI_TRY_MS / 1000);
        }
    }
    if ((wifiApplyPending || wifiForgetPending || restartPending || finishPending) && (long)(millis() - applyAt) >= 0) {
        if (wifiApplyPending) {
            wifiApplyPending = false;
            if (setupActive) {               // 설정 모드: 설정용 Wi-Fi(AP)를 닫지 않고 접속 기능만 켜서 붙어 본다 — 화면이 결과를 본다
                WiFi.enableSTA(true);        //   ⚠ 붙으면 AP 가 그 Wi-Fi 의 채널로 옮겨 폰이 잠깐 끊겼다 다시 붙을 수 있다 (보드 시험 때 볼 것)
                tryAt = millis();
            } else {
                webSetupStop();
            }
            WiFi.begin(pendSsid, pendPass);   // 새 이름·비밀번호를 저장하고 붙는다 (평소: 못 붙으면 15초마다 다시 — netStep)
            memset(pendPass, 0, sizeof(pendPass));
            Serial.printf("[웹] '%s' 에 붙는 중입니다\n", pendSsid);
        } else if (finishPending) {
            finishPending = false;
            webSetupStop();                  // 처음 설정 세션도 여기서 끝난다
            Serial.println("[웹] 설정 모드를 닫았습니다 — 집 Wi-Fi 로 계속 붙어 있습니다");
        } else {
            Serial.flush();
            if (wifiForgetPending) WiFi.disconnect(true, true);   // 저장된 이름·비밀번호를 지운다
            delay(200);
            ESP.restart();
        }
    }
}

// ---------- 금고 태스크 — 인증 코드 칸 ----------
static bool codeLive() { return wcode.code[0] && millis() - wcode.setAt < wcode.life; }
static void codeClear() { memset(&wcode, 0, sizeof(wcode)); }

// 디스코드 코드 암호문 풀기 — 서버와 같은 식 (임시 비밀번호 풀기와 같은 꼴, 라벨만 다르다):
//   암호 키 = HMAC-SHA256(기기 키, "SSPI-WEB-CODE-v1") · 키 흐름 = HMAC-SHA256(암호 키, "<timestamp>:<nonce>") 앞 6바이트
//   ⚠ 임시 비밀번호 작업이 main 에 들어오면 security.cpp 의 풀기와 라벨만 받는 함수 하나로 합친다
static bool codeDecrypt(const char* cipherHex, long timestamp, const char* nonce, char* out) {
    memset(out, 0, 7);
    if (strlen(cipherHex) != 12) return false;
    uint8_t encKey[32], stream[32];
    char iv[48];
    snprintf(iv, sizeof(iv), "%ld:%s", timestamp, nonce);
    bool ok = hmac256((const uint8_t*)DERIVED_HMAC_KEY, strlen(DERIVED_HMAC_KEY), (const uint8_t*)CODE_LABEL, strlen(CODE_LABEL), encKey) &&
              hmac256(encKey, 32, (const uint8_t*)iv, strlen(iv), stream);
    for (int i = 0; ok && i < 6; i++) {
        int hi = nib(cipherHex[i * 2]), lo = nib(cipherHex[i * 2 + 1]);
        char c = (hi < 0 || lo < 0) ? 0 : (char)(((hi << 4) | lo) ^ stream[i]);
        if (c < '0' || c > '9') ok = false;
        else out[i] = c;
    }
    memset(encKey, 0, sizeof(encKey));
    memset(stream, 0, sizeof(stream));
    if (!ok) memset(out, 0, 7);
    return ok;
}

void webCodeSetCommand(const char* args, long timestamp, const char* nonce) {
    // args = "<분>:<범위 s|a>:<표식 8자리>:<암호문 12자>"
    char buf[40], detail[64];
    strlcpy(buf, args, sizeof(buf));
    char* minS = strtok(buf, ":");
    char* scS = strtok(NULL, ":");
    char* tag = strtok(NULL, ":");
    char* cip = strtok(NULL, ":");
    int minutes = minS ? atoi(minS) : 0;
    bool minOk = false;
    for (uint8_t m : CODE_MINUTES_OK) if (minutes == m) minOk = true;
    bool tagOk = tag && strlen(tag) == 8;
    for (int i = 0; tagOk && i < 8; i++) tagOk = tag[i] >= '0' && tag[i] <= '9';
    char code[7];
    const char* why = !minOk ? "MIN" : !(scS && (scS[0] == 's' || scS[0] == 'a') && !scS[1]) ? "SCOPE" : !tagOk ? "TAG"
                    : !cip || !codeDecrypt(cip, timestamp, nonce, code) ? "DECRYPT" : NULL;
    if (why) {
        snprintf(detail, sizeof(detail), "tag=%s,why=%s", tagOk ? tag : "-", why);
        Serial.printf("[웹] 디스코드 웹 관리 코드를 받지 않았습니다 (%s)\n", why);
        publishEvent("PIN_WEB_CODE_BAD", detail);
        return;
    }
    bool replaced = codeLive();
    codeClear();
    memcpy(wcode.code, code, 7);
    memset(code, 0, sizeof(code));
    wcode.scope = scS[0] == 'a' ? SCOPE_ALL : SCOPE_SET;
    wcode.lcd = false;
    wcode.setAt = millis();
    wcode.life = (unsigned long)minutes * 60UL * 1000UL;
    strlcpy(wcode.tag, tag, sizeof(wcode.tag));
    snprintf(detail, sizeof(detail), "tag=%s,min=%d,scope=%s,replaced=%d", wcode.tag, minutes, wcode.scope == SCOPE_ALL ? "all" : "set", replaced ? 1 : 0);
    Serial.printf("[웹] 디스코드 웹 관리 코드를 받았습니다 (%s · %d분 · 표식 %s · 값은 찍지 않음)%s\n",
                  wcode.scope == SCOPE_ALL ? "열기 포함" : "설정만", minutes, wcode.tag, replaced ? " — 옛 코드는 지움" : "");
    publishEvent("PIN_WEB_CODE_SET", detail);
}

void webSafeStep() {
    if (safeRebootAt && (long)(millis() - safeRebootAt) >= 0) {
        Serial.flush();
        ESP.restart();
    }
    if (wcode.code[0] && !codeLive()) {  // 안 쓰고 시간이 다 됨 — 디스코드 카드가 «만료» 로 바뀌게 알린다
        char detail[24];
        snprintf(detail, sizeof(detail), "tag=%s", wcode.lcd ? "lcd" : wcode.tag);
        Serial.printf("[웹] 인증 코드가 쓰이지 않고 시간이 다 돼 지웠습니다 (%s)\n", wcode.lcd ? "LCD" : wcode.tag);
        if (!wcode.lcd) publishEvent("PIN_WEB_CODE_EXPIRED", detail);
        codeClear();
    }
    if (lcode.code[0] && millis() - lcode.setAt >= LINK_CODE_MS) {
        Serial.println("[웹] 디스코드 연결 코드가 쓰이지 않고 시간이 다 돼 지웠습니다");
        memset(&lcode, 0, sizeof(lcode));
    }
    if (!jobQ) return;
    WebJobMsg j;
    if (xQueueReceive(jobQ, &j, 0) != pdTRUE) return;
    WebDoneMsg d;
    memset(&d, 0, sizeof(d));
    if (j.kind == WEB_JOB_LOGIN && webSetupActive() && pinWebFactory()) {
        // 처음 설정 — 설정 모드 + 출고 비번: 코드 없이 비번 확인값만 대조하고, 맞으면 Wi-Fi 만 되는 세션 (사용자 «최초 접속시에는 관리자 비번(초기 0000 으로)으로만 접속하고 와이파이 설정만 가능하게»)
        //   틀린 횟수·제한·봉인은 그대로 키패드와 같이 센다
        uint16_t before; uint32_t w2; bool s2;
        pinWebStatus(&before, &w2, &s2);
        d.code = (int8_t)pinWebAdminCheck(j.msg, LOGIN_MSG_BASE, j.proof, d.key, &d.wait, &d.fails, true);
        d.scope = SCOPE_INIT;
        strlcpy(d.tag, "first", sizeof(d.tag));
        char detail[48];
        if (d.code == PIN_WEB_FACTORY) {
            snprintf(detail, sizeof(detail), "tag=first,scope=init,ip=%s", j.ip);
            publishEvent("PIN_WEB_LOGIN", detail);   // 설정 모드라 서버에 안 닿아 있으면 보관했다 보낸다
        } else if (d.fails > before) {
            snprintf(detail, sizeof(detail), "tag=first,fails=%u,ip=%s", d.fails, j.ip);
            publishEvent("PIN_WEB_LOGIN_FAIL", detail);
        }
    } else if (j.kind == WEB_JOB_LOGIN) {
        if (!codeLive()) {
            d.code = WEB_LOGIN_NOCODE;
        } else {
            uint8_t msg[LOGIN_MSG_BASE + 6];
            memcpy(msg, j.msg, LOGIN_MSG_BASE);
            memcpy(msg + LOGIN_MSG_BASE, wcode.code, 6);
            uint16_t before; uint32_t w2; bool s2;
            pinWebStatus(&before, &w2, &s2);
            d.code = (int8_t)pinWebAdminCheck(msg, sizeof(msg), j.proof, d.key, &d.wait, &d.fails, false);
            memset(msg, 0, sizeof(msg));
            char detail[64];
            if (d.code == PIN_WEB_OK || d.code == PIN_WEB_FACTORY) {
                d.scope = wcode.scope;
                d.lcd = wcode.lcd;
                strlcpy(d.tag, wcode.lcd ? "lcd" : wcode.tag, sizeof(d.tag));
                if (d.code == PIN_WEB_OK) {
                    snprintf(detail, sizeof(detail), "tag=%s,scope=%s,ip=%s", wcode.lcd ? "lcd" : wcode.tag, scopeName(wcode.scope), j.ip);
                    publishEvent("PIN_WEB_LOGIN", detail);   // 디스코드에 «웹 관리자 로그인» — 모르는 로그인이면 바로 알게
                }
                codeClear();                 // 한 번 쓰면 끝
            } else if (d.fails > before) {   // 확인값이 틀려 틀린 횟수가 늘었을 때만 코드 시도도 센다 (막힘·봉인으로 안 본 것은 안 셈)
                wcode.tries++;
                d.triesLeft = wcode.tries >= CODE_TRIES ? 0 : CODE_TRIES - wcode.tries;
                snprintf(detail, sizeof(detail), "tag=%s,fails=%u,left=%u,ip=%s", wcode.lcd ? "lcd" : wcode.tag, d.fails, d.triesLeft, j.ip);
                publishEvent("PIN_WEB_LOGIN_FAIL", detail);
                if (!d.triesLeft) {
                    Serial.printf("[웹] 같은 코드로 %u번 틀려 코드를 지웠습니다 (%s) — 새로 받아야 합니다\n", CODE_TRIES, wcode.lcd ? "LCD" : wcode.tag);
                    snprintf(detail, sizeof(detail), "tag=%s", wcode.lcd ? "lcd" : wcode.tag);
                    publishEvent("PIN_WEB_CODE_BURNED", detail);
                    codeClear();
                }
            }
        }
    } else if (j.kind == WEB_JOB_LCD) {
        codeClear();
        uint32_t r = esp_random() % 1000000UL;
        snprintf(wcode.code, sizeof(wcode.code), "%06lu", (unsigned long)r);
        wcode.scope = SCOPE_SET;             // 금고 앞에 있다는 증거 — 설정만 (열기·펌웨어는 디스코드 «열기 포함» 코드로만)
        wcode.lcd = true;
        wcode.setAt = millis();
        wcode.life = LCD_CODE_MS;
        char note[17];
        snprintf(note, sizeof(note), "WEB CODE %s", wcode.code);
        lcdNote(note, LCD_CODE_MS);
        memset(note, 0, sizeof(note));
        Serial.printf("[웹] 설정 모드 — LCD 에 로그인 코드를 띄웠습니다 (%lu초 · 값은 찍지 않음)\n", LCD_CODE_MS / 1000);
        d.code = WEB_DONE;
    } else if (j.kind == WEB_JOB_LINK_CODE) {
        if (linkOn) {
            d.code = WEB_REFUSED_STATE;
        } else {
            // 연결 코드 — 금고 앞(LCD)·설정한 폰에만 보인다. 서버로는 코드 대신 기기 키로 만든 확인값만 보낸다
            //   서버는 «/연결 ######» 로 친 값으로 같은 확인값을 만들어 이 금고를 찾는다 (서버 쪽은 아직 — 임시 비밀번호 작업 합친 뒤)
            uint32_t r = esp_random() % 1000000UL;
            snprintf(lcode.code, sizeof(lcode.code), "%06lu", (unsigned long)r);
            lcode.setAt = millis();
            char m[sizeof(LINK_LABEL) + 6];
            snprintf(m, sizeof(m), "%s%s", LINK_LABEL, lcode.code);
            uint8_t h[32], mac[6];
            char hx[33], detail[96];
            hmac256((const uint8_t*)DERIVED_HMAC_KEY, strlen(DERIVED_HMAC_KEY), (const uint8_t*)m, strlen(m), h);
            toHex(h, 16, hx);
            memset(m, 0, sizeof(m));
            esp_read_mac(mac, ESP_MAC_WIFI_STA);   // 서버가 이 MAC 으로 기기 키를 만들어 h 를 대조한다 (기기 번호에는 MAC 뒤 절반만 있다)
            snprintf(detail, sizeof(detail), "h=%s,min=%lu,mac=%02x:%02x:%02x:%02x:%02x:%02x", hx, LINK_CODE_MS / 60000UL,
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            publishEvent("PIN_WEB_LINK_REQ", detail);   // 서버에 아직 못 붙었으면 보관했다 보낸다
            char note[17];
            snprintf(note, sizeof(note), "LINK CODE %s", lcode.code);
            lcdNote(note, LINK_CODE_MS);
            memset(note, 0, sizeof(note));
            strlcpy(d.link, lcode.code, sizeof(d.link));
            Serial.printf("[웹] 디스코드 연결 코드를 띄웠습니다 (%lu분 · 값은 찍지 않음)\n", LINK_CODE_MS / 60000UL);
            d.code = WEB_DONE;
        }
    } else if (j.kind == WEB_JOB_TIMES) {
        // 열고 닫는 시간 — 잠김일 때만 바꾼다(열려 있는 도중에 시간이 바뀌지 않게 → 다음 열기부터). 누가 = 코드 표식(서버가 표식과
        //   디스코드에서 코드를 받은 사람을 이어 둔다 · LCD 코드면 lcd) · IP. 사건 PIN_WEB_TIMES_SET 은 리스너가 기록만 한다
        const unsigned long ow = tWindowMs, os = tSolMs;
        char a[12], b2[12], c[12], e[12], wTxt[48], sTxt[48];
        if (currentState != STATE_LOCKED) {
            d.code = WEB_REFUSED_STATE;
            Serial.printf("[웹] 열고 닫는 시간 바꾸기를 받지 않았습니다 — 잠김일 때만 바꿉니다 (지금 %s · 표식 %s · %s)\n", stateCode(currentState), j.tag, j.ip);
        } else {
            TimesResult r = timesSet(j.tWin, j.tSol);
            if (r == TIMES_BAD) {
                d.code = WEB_BAD_VALUE;
            } else if (r == TIMES_NVS_FAIL) {
                d.code = WEB_FAILED;
                Serial.printf("[웹] ⚠ 열고 닫는 시간을 NVS 에 쓰지 못했습니다 — 지금 값 그대로 (열 수 있는 시간 %s · 걸쇠 푸는 시간 %s)\n",
                              timesSec(ow, a, sizeof a), timesSec(os, b2, sizeof b2));
            } else if (r == TIMES_SAME) {
                d.code = WEB_UNCHANGED;
                Serial.printf("[웹] 열고 닫는 시간 — 지금 값과 같아 저장하지 않았습니다 (표식 %s · %s)\n", j.tag, j.ip);
            } else {
                d.code = WEB_DONE;
                if (ow == tWindowMs) snprintf(wTxt, sizeof wTxt, "%s 그대로", timesSec(ow, a, sizeof a));
                else snprintf(wTxt, sizeof wTxt, "%s → %s", timesSec(ow, a, sizeof a), timesSec(tWindowMs, b2, sizeof b2));
                if (os == tSolMs) snprintf(sTxt, sizeof sTxt, "%s 그대로", timesSec(os, c, sizeof c));
                else snprintf(sTxt, sizeof sTxt, "%s → %s", timesSec(os, c, sizeof c), timesSec(tSolMs, e, sizeof e));
                Serial.printf("[웹] 열고 닫는 시간을 바꿨습니다 — 열 수 있는 시간 %s · 걸쇠 푸는 시간 %s (표식 %s · %s · %s) — 다음 열기부터\n",
                              wTxt, sTxt, j.tag, j.ip, scopeKo(j.scope));
                char detail[96];
                snprintf(detail, sizeof(detail), "win=%lu>%lu,sol=%lu>%lu,tag=%s,scope=%s,ip=%s", ow, tWindowMs, os, tSolMs, j.tag, scopeName(j.scope), j.ip);
                publishEvent("PIN_WEB_TIMES_SET", detail);
            }
        }
    } else if (j.kind == WEB_JOB_FPSEC) {
        // 지문 보안 강도 — 잠김이고 지문 등록 중이 아닐 때만 센서에 쓴다(바로 다음 터치부터). 누가 = 코드 표식 · IP (열고 닫는 시간과 같다).
        //   사건 PIN_WEB_FPSEC_SET 은 리스너가 기록만 한다 (PIN_ 으로 시작하는 사건은 상태를 안 바꾸고 기록 — listener/uplink_listener.py)
        const uint8_t before = fpSecLevel;
        if (currentState != STATE_LOCKED || fpEnrollStage != FP_ENROLL_IDLE) {
            d.code = WEB_REFUSED_STATE;
            Serial.printf("[웹] 지문 보안 강도 바꾸기를 받지 않았습니다 — 잠김이고 지문 등록 중이 아닐 때만 바꿉니다 (지금 %s%s · 표식 %s · %s)\n",
                          stateCode(currentState), fpEnrollStage != FP_ENROLL_IDLE ? " · 지문 등록 중" : "", j.tag, j.ip);
        } else {
            FpSecResult r = fpSecSet(j.fpLv);
            if (r == FPSEC_BAD) {
                d.code = WEB_BAD_VALUE;
            } else if (r == FPSEC_NO_SENSOR) {
                d.code = WEB_NO_DEVICE;
                Serial.printf("[웹] 지문 보안 강도 — 지문 센서가 답하지 않아 바꾸지 않았습니다 (지금 %s · 표식 %s · %s)\n", fpSecKo(before), j.tag, j.ip);
            } else if (r == FPSEC_SENSOR_FAIL) {
                d.code = WEB_FAILED;
                Serial.printf("[웹] ⚠ 지문 보안 강도 — 센서가 %s(단계 %u)를 받지 않아 저장하지 않았습니다 — 지금 값 %s 그대로 (표식 %s · %s)\n",
                              fpSecKo(j.fpLv), j.fpLv, fpSecKo(before), j.tag, j.ip);
            } else if (r == FPSEC_NVS_FAIL) {
                d.code = WEB_FAILED;
                Serial.printf("[웹] ⚠ 지문 보안 강도를 NVS 에 쓰지 못했습니다 — 센서도 %s(단계 %u)로 되돌렸습니다\n", fpSecKo(before), before);
            } else if (r == FPSEC_SAME) {
                d.code = WEB_UNCHANGED;
                Serial.printf("[웹] 지문 보안 강도 — 지금 값(%s)과 같아 저장하지 않았습니다 (표식 %s · %s)\n", fpSecKo(before), j.tag, j.ip);
            } else {
                d.code = WEB_DONE;
                Serial.printf("[웹] 지문 보안 강도를 바꿨습니다 — %s → %s (센서 보안 단계 %u → %u · 표식 %s · %s · %s) — 다음 터치부터 · 지문 통계를 지웠습니다\n",
                              fpSecKo(before), fpSecKo(fpSecLevel), before, fpSecLevel, j.tag, j.ip, scopeKo(j.scope));
                char detail[80];
                snprintf(detail, sizeof(detail), "lv=%u>%u,tag=%s,scope=%s,ip=%s", before, fpSecLevel, j.tag, scopeName(j.scope), j.ip);
                publishEvent("PIN_WEB_FPSEC_SET", detail);
            }
        }
    } else if (j.kind == WEB_JOB_SETUP_DONE) {
        char detail[48];
        snprintf(detail, sizeof(detail), "ip=%s,first=%d", j.ip, pinWebFactory() ? 1 : 0);
        publishEvent("PIN_WEB_SETUP_DONE", detail);   // 디스코드에 «설정을 마쳤어요 · 집 IP» — 카드는 서버 몫 (지금 리스너는 기록만)
        d.code = WEB_DONE;
    } else {
        d.code = (int8_t)webCommand(j.kind);
        if (j.kind == WEB_JOB_REBOOT && d.code == WEB_DONE) safeRebootAt = millis() + 1500;
    }
    memset(&j, 0, sizeof(j));
    xQueueSend(doneQ, &d, 0);
    memset(d.key, 0, sizeof(d.key));
}
