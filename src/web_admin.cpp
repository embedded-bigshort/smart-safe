// 웹 관리 화면 — 설명·태스크 규칙은 include/web_admin.h
//   ⚠ 초안 — 빌드만 했고 보드에서 아직 돌려 보지 않았다.
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <esp_system.h>       // esp_fill_random (세션 표)
#include "web_admin.h"
#include "web_page.h"         // 빌드 때 scripts/web_embed.py 가 web/index.html 을 gzip 으로 줄여 만든다
#include "config.h"
#include "fsm.h"
#include "keypad.h"
#include "fingerprint.h"
#include "log_serial.h"       // ⚠ 라이브러리 include 뒤 — Serial 을 기록용으로 바꿔 끼운다

// main.cpp 가 정의 — 상태 화면이 읽기만 한다 (docs/tasks.md 규칙 1)
extern volatile bool mqttConnected;
extern volatile bool otaActive;          // 파일로 올리기도 ArduinoOTA 와 같은 깃발을 세운다 → 금고 태스크가 출력을 끄고 기다린다
extern int lidStable;                    // 뚜껑 스위치 0 = 눌림(닫힘) · 1 = 떨어짐 · -1 = 모름
extern int otStable;                     // 걸쇠 신호 0 = 나와 있음 · 1 = 들어감 · -1 = 모름
extern unsigned long solenoidOnAt;       // 0 = 꺼짐
extern bool v12Present;

// ---------- 값 ----------
static const char SETUP_AP_SSID[] = "SSPI-SmartSafe-AP";   // 옛 WiFiManager 포털과 같은 이름 (사용 설명서와 맞추려고)
static const char HOST_NAME[]     = "ss-esp32";
const unsigned long SESSION_IDLE_MS   = 10UL * 60UL * 1000UL;   // 로그인한 채 10분 안 쓰면 끝 (임시값 — 에이전트 판단: 공유기 관리 화면 흔한 값)
const unsigned long WEB_JOB_WAIT_MS   = 3000;                   // 금고 태스크 답을 기다리는 상한 (해시 확인 ~수십 ms + 여유)
const unsigned long WEB_APPLY_DELAY_MS = 800;                   // 답을 보낸 뒤 Wi-Fi 바꾸기·다시 켜기까지 (답이 브라우저에 닿을 틈)

static WebServer server(80);
static DNSServer dns;                    // 설정 모드에서만 — 모든 이름을 금고로 돌려 폰이 설정 화면을 띄우게 한다
static bool serverStarted = false;
static bool setupActive = false;
static unsigned long setupLimitMs = 0, setupLastTouchMs = 0;

// 세션 — 한 번에 하나 (새로 로그인하면 옛 세션은 끝난다)
static char sessTok[33] = "";
static unsigned long sessLastMs = 0;

// 통신 태스크 → 금고 태스크 일 · 답 (한 번에 하나 — 웹 서버가 요청을 하나씩 처리한다)
struct WebJobMsg { uint8_t kind; char arg[12]; };
struct WebDoneMsg { int8_t code; uint16_t fails; uint32_t wait; };
static QueueHandle_t jobQ = NULL, doneQ = NULL;
static unsigned long safeRebootAt = 0;   // 금고 태스크 — 다시 켜기 답을 보낸 뒤 이때 다시 켠다

// 통신 태스크 — 답을 보낸 뒤에 할 일
static bool wifiApplyPending = false, wifiForgetPending = false, restartPending = false;
static unsigned long applyAt = 0;
static char pendSsid[33], pendPass[65];
static bool scanOwned = false;           // 이 화면이 시작한 훑기인가 (설정 모드의 «저장된 Wi-Fi 훑기» 와 섞이지 않게)
static bool upAccepted = false, upOk = false;
static const char* upErr = NULL;        // 문에서 거절한 까닭 — 몸통을 다 받은 뒤 한 번 답한다
static int upErrCode = 0;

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

// 주소창의 이름이 이 금고인가 — 다른 사이트가 DNS 를 바꿔치기해 이 화면을 부르는 것(DNS 리바인딩)을 막는다
static bool hostOk() {
    String h = server.hostHeader();
    int colon = h.indexOf(':');
    if (colon >= 0) h = h.substring(0, colon);
    h.toLowerCase();
    if (h == String(HOST_NAME) + ".local") return true;
    if (WiFi.status() == WL_CONNECTED && h == WiFi.localIP().toString()) return true;
    if (setupActive && h == WiFi.softAPIP().toString()) return true;
    return false;
}

static bool sessionOk() {
    if (!sessTok[0] || millis() - sessLastMs > SESSION_IDLE_MS) return false;
    String c = server.header("Cookie");
    int i = c.indexOf("ss=");
    if (i < 0 || c.length() < (unsigned)(i + 3 + 32)) return false;
    uint8_t diff = 0;                    // 걸린 시간으로 몇 글자가 맞았는지 안 드러나게 끝까지 비교
    for (int k = 0; k < 32; k++) diff |= (uint8_t)c[i + 3 + k] ^ (uint8_t)sessTok[k];
    if (diff) return false;
    sessLastMs = millis();
    return true;
}

// 모든 /api 요청의 문 — 이름 확인 · 우리 화면이 붙이는 머리줄(X-SS — 다른 사이트의 폼 전송을 막는다) · 로그인
//   통과면 NULL, 아니면 답할 오류 이름 (*code 에 HTTP 번호)
static const char* guardWhy(bool needLogin, int* code) {
    *code = 403;
    if (!hostOk()) return "host";
    if (server.header("X-SS") != "1") return "csrf";
    *code = 401;
    if (needLogin && !sessionOk()) return "login";
    return NULL;
}
static bool guard(bool needLogin) {
    int code;
    const char* why = guardWhy(needLogin, &code);
    if (why) sendErr(code, why);
    return why == NULL;
}

// 금고 태스크에 일을 넘기고 답을 기다린다 (통신 태스크만 멈춘다 — 금고 태스크는 계속 돈다)
static bool askSafe(uint8_t kind, const char* arg, WebDoneMsg* done) {
    if (!jobQ || !doneQ || otaActive) return false;
    WebJobMsg j;
    memset(&j, 0, sizeof(j));
    j.kind = kind;
    if (arg) strlcpy(j.arg, arg, sizeof(j.arg));
    xQueueReset(doneQ);                  // 지난번에 늦게 온 답을 버린다
    bool sent = xQueueSend(jobQ, &j, 0) == pdTRUE;
    memset(&j, 0, sizeof(j));            // 비번이 든 칸을 지운다
    if (!sent) return false;
    return xQueueReceive(doneQ, done, pdMS_TO_TICKS(WEB_JOB_WAIT_MS)) == pdTRUE;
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
    if (!guard(false)) return;
    JsonDocument d;
    d["mode"] = setupActive ? "setup" : "normal";
    d["name"] = HOST_NAME;
    d["build"] = buildStamp();
    d["login"] = sessionOk();
    d["control"] = WEB_REMOTE_CONTROL;
    d["setupLeft"] = setupActive ? (long)((setupLimitMs - (millis() - setupLastTouchMs)) / 1000) : 0;
    sendJson(200, d);
}

static uint16_t nextLimitIn(uint16_t fails) {   // 다음 제한(5·10·15·20·25·30번)까지 남은 횟수 — 화면 안내용
    static const uint16_t at[] = {5, 10, 15, 20, 25, 30};
    for (uint16_t a : at) if (a > fails) return a - fails;
    return 0;
}

static void handleLogin() {
    if (!guard(false)) return;
    String pin = server.arg("pin");
    String ip = server.client().remoteIP().toString();
    WebDoneMsg done;
    bool answered = pin.length() <= 8 && askSafe(WEB_JOB_LOGIN, pin.c_str(), &done);
    for (unsigned i = 0; i < pin.length(); i++) pin[i] = '0';   // 비번이 든 글을 덮어쓴다
    if (!answered) { sendErr(503, "busy"); return; }
    JsonDocument d;
    switch (done.code) {
        case PIN_WEB_OK: {
            uint8_t r[16];
            esp_fill_random(r, sizeof(r));
            for (int k = 0; k < 16; k++) snprintf(sessTok + k * 2, 3, "%02x", r[k]);
            sessLastMs = millis();
            Serial.printf("[웹] 관리자 로그인 (%s) — 세션을 새로 만들었습니다 (옛 세션은 끝남)\n", ip.c_str());
            server.sendHeader("Set-Cookie", String("ss=") + sessTok + "; Path=/; HttpOnly; SameSite=Strict");   // 끝나는 때는 금고가 정한다 (10분 안 쓰면)
            d["ok"] = true;
            sendJson(200, d);
            return;
        }
        case PIN_WEB_FACTORY:
            Serial.printf("[웹] 관리자 비번이 출고값이라 웹 로그인을 받지 않았습니다 (%s)\n", ip.c_str());
            sendErr(403, "factory");
            return;
        case PIN_WEB_LOCKED:
            Serial.printf("[웹] 입력 제한 중이라 로그인을 받지 않았습니다 (%s · %lu초 남음)\n", ip.c_str(), (unsigned long)done.wait);
            d["err"] = "locked";
            d["wait"] = done.wait;
            sendJson(423, d);
            return;
        case PIN_WEB_SEALED:
            Serial.printf("[웹] 키패드 봉인 중이라 로그인을 받지 않았습니다 (%s)\n", ip.c_str());
            sendErr(423, "sealed");
            return;
        default:
            Serial.printf("[웹] 로그인 비번 틀림 (%s · 틀린 횟수 %u — 키패드와 같이 셈)\n", ip.c_str(), done.fails);
            d["err"] = "wrong";
            d["fails"] = done.fails;
            d["next"] = nextLimitIn(done.fails);
            sendJson(401, d);
            return;
    }
}

static void handleLogout() {
    if (!guard(true)) return;
    sessTok[0] = 0;
    Serial.println("[웹] 로그아웃");
    server.sendHeader("Set-Cookie", "ss=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
    JsonDocument d;
    d["ok"] = true;
    sendJson(200, d);
}

static void handleStatus() {
    if (!guard(true)) return;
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
    d["ip"] = linked ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
    d["mqtt"] = (bool)mqttConnected;
    d["kpFails"] = fails;
    d["kpLock"] = lockLeft;
    d["kpSealed"] = sealed;
    d["fp"] = fpAvailable;
    d["up"] = millis() / 1000;
    sendJson(200, d);
}

static void replyCmd(int8_t code, const char* what) {
    if (code == WEB_DONE) {
        JsonDocument d;
        d["ok"] = true;
        sendJson(200, d);
    } else {
        Serial.printf("[웹] %s 를 받지 않았습니다 (%s)\n", what, code == WEB_REFUSED_OFF ? "이 펌웨어는 웹 열기·잠금을 꺼 둠" : "지금 상태에서는 안 받음");
        sendErr(code == WEB_REFUSED_OFF ? 403 : 409, code == WEB_REFUSED_OFF ? "disabled" : "state");
    }
}

static void handleCmd() {
    if (!guard(true)) return;
    String c = server.arg("c");
    uint8_t job = c == "UNLOCK" ? WEB_JOB_UNLOCK : c == "SEAL" ? WEB_JOB_SEAL : 0;
    if (!job) { sendErr(400, "cmd"); return; }
    if (!WEB_REMOTE_CONTROL) { replyCmd(WEB_REFUSED_OFF, c.c_str()); return; }
    WebDoneMsg done;
    if (!askSafe(job, NULL, &done)) { sendErr(503, "busy"); return; }
    replyCmd(done.code, c.c_str());
}

static void handleReboot() {
    if (!guard(true)) return;
    WebDoneMsg done;
    if (!askSafe(WEB_JOB_REBOOT, NULL, &done)) { sendErr(503, "busy"); return; }
    replyCmd(done.code, "다시 켜기");
}

static void handleScan() {
    if (!guard(true)) return;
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

static void handleWifiSave() {
    if (!guard(true)) return;
    String s = server.arg("ssid"), p = server.arg("pass");
    bool okLen = s.length() >= 1 && s.length() <= 32 && (p.length() == 0 || (p.length() >= 8 && p.length() <= 63));
    if (!okLen) { sendErr(400, "len"); return; }
    strlcpy(pendSsid, s.c_str(), sizeof(pendSsid));
    strlcpy(pendPass, p.c_str(), sizeof(pendPass));
    for (unsigned i = 0; i < p.length(); i++) p[i] = '0';
    wifiApplyPending = true;
    applyAt = millis() + WEB_APPLY_DELAY_MS;
    Serial.printf("[웹] Wi-Fi 를 '%s' 로 바꿉니다 (비밀번호 %u자 — 값은 찍지 않음)\n", pendSsid, (unsigned)strlen(pendPass));
    JsonDocument d;
    d["ok"] = true;
    sendJson(200, d);
}

static void handleWifiForget() {
    if (!guard(true)) return;
    if (currentState != STATE_LOCKED) { sendErr(409, "state"); return; }   // 다시 켜므로 잠김일 때만 (원격 재부팅과 같은 이유)
    wifiForgetPending = true;
    applyAt = millis() + WEB_APPLY_DELAY_MS;
    Serial.println("[웹] 저장된 Wi-Fi 를 지우고 다시 켭니다 — 켜지면 설정 모드가 열립니다");
    JsonDocument d;
    d["ok"] = true;
    sendJson(200, d);
}

static void handleFwCheck() {
    if (!guard(true)) return;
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
        Serial.println("[웹] 펌웨어를 올렸습니다 — 다시 켭니다");
        JsonDocument d;
        d["ok"] = true;
        sendJson(200, d);
        restartPending = true;
        applyAt = millis() + WEB_APPLY_DELAY_MS;
    } else {
        Serial.printf("[웹] 펌웨어 올리기 실패: %s — 금고는 그대로 돕니다\n", Update.errorString());
        logSetPaused(false);
        otaActive = false;
        sendErr(500, "update");
    }
}

static void handleUploadChunk() {
    HTTPUpload& up = server.upload();
    if (up.status == UPLOAD_FILE_START) {
        upAccepted = false;
        upOk = false;
        upErr = guardWhy(true, &upErrCode);   // 거절이면 나머지 조각은 버리고 끝에서 답한다
        if (!upErr && currentState != STATE_LOCKED) { upErr = "state"; upErrCode = 409; }   // 다 올리면 다시 켜므로 잠김일 때만
        if (upErr) {
            Serial.printf("[웹] 펌웨어 파일 올리기를 받지 않았습니다 (%s)\n", upErr);
            return;
        }
        upAccepted = true;
        otaActive = true;                // 금고 태스크가 솔레노이드·부저를 끄고 LCD 에 «OTA UPDATING» 을 띄운다 (규칙 4)
        logSetPaused(true);
        Serial.printf("[웹] 펌웨어 파일 올리기 시작 (%s)\n", up.filename.c_str());
        upOk = Update.begin(UPDATE_SIZE_UNKNOWN);
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (upAccepted && upOk && Update.write(up.buf, up.currentSize) != up.currentSize) upOk = false;
    } else if (up.status == UPLOAD_FILE_END) {
        if (upAccepted && upOk) upOk = Update.end(true);
        else if (upAccepted) Update.abort();
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        if (upAccepted) {
            Update.abort();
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
    jobQ = xQueueCreate(1, sizeof(WebJobMsg));
    doneQ = xQueueCreate(1, sizeof(WebDoneMsg));
    static const char* hdrs[] = {"Cookie", "X-SS"};
    server.collectHeaders(hdrs, 2);
    server.on("/", HTTP_GET, handlePage);
    server.on("/api/hello", HTTP_GET, handleHello);
    server.on("/api/login", HTTP_POST, handleLogin);
    server.on("/api/logout", HTTP_POST, handleLogout);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/cmd", HTTP_POST, handleCmd);
    server.on("/api/reboot", HTTP_POST, handleReboot);
    server.on("/api/wifi/scan", HTTP_GET, handleScan);
    server.on("/api/wifi/save", HTTP_POST, handleWifiSave);
    server.on("/api/wifi/forget", HTTP_POST, handleWifiForget);
    server.on("/api/fw/check", HTTP_GET, handleFwCheck);
    server.on("/api/fw/upload", HTTP_POST, handleUploadDone, handleUploadChunk);
    server.onNotFound(handleNotFound);
    server.begin();
    serverStarted = true;
    Serial.printf("[웹] 관리 화면을 열었습니다 (80번 · 화면 gzip %u B · 웹 열기·잠금 %s)\n", (unsigned)WEB_PAGE_GZ_LEN,
                  WEB_REMOTE_CONTROL ? "켬" : "꺼 둠");
}

void webSetupBegin(unsigned long sec) {
    if (setupActive) return;
    WiFi.mode(WIFI_AP);                  // 옛 WiFiManager 와 같다 — 설정 모드 동안 접속 기능은 끄고 훑을 때만 켠다
#ifdef SECRET_SETUP_AP_PASS
    bool locked = strlen(SECRET_SETUP_AP_PASS) >= 8 && WiFi.softAP(SETUP_AP_SSID, SECRET_SETUP_AP_PASS);
    if (!locked) WiFi.softAP(SETUP_AP_SSID);
#else
    bool locked = false;
    WiFi.softAP(SETUP_AP_SSID);
#endif
    dns.start(53, "*", WiFi.softAPIP());
    setupActive = true;
    setupLimitMs = sec * 1000UL;
    setupLastTouchMs = millis();
    Serial.printf("[웹] 설정 모드를 열었습니다 — Wi-Fi '%s' (%s) · http://%s/ · 마지막 손길 뒤 %lu초까지 · 설정은 관리자 로그인 뒤에만\n",
                  SETUP_AP_SSID, locked ? "비밀번호 있음" : "비밀번호 없음 — src/.env 에 SETUP_AP_PASS 가 없거나 8자 미만",
                  WiFi.softAPIP().toString().c_str(), sec);
}

void webSetupStop() {
    if (!setupActive) return;
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    setupActive = false;
}

bool webSetupActive() { return setupActive; }

void webStep() {
    if (!serverStarted) return;
    if (setupActive) {
        dns.processNextRequest();
        if (WiFi.softAPgetStationNum() > 0) setupLastTouchMs = millis();   // 폰이 붙어 있는 동안은 닫지 않는다
        if (millis() - setupLastTouchMs >= setupLimitMs) webSetupStop();   // 닫힌 것은 netStep 이 로그로 남긴다
    }
    server.handleClient();
    if ((wifiApplyPending || wifiForgetPending || restartPending) && (long)(millis() - applyAt) >= 0) {
        if (wifiApplyPending) {
            wifiApplyPending = false;
            webSetupStop();
            WiFi.begin(pendSsid, pendPass);   // 새 이름·비밀번호를 저장하고 붙는다 (못 붙으면 15초마다 다시 — netStep)
            memset(pendPass, 0, sizeof(pendPass));
            Serial.printf("[웹] '%s' 에 붙는 중입니다\n", pendSsid);
        } else {
            Serial.flush();
            if (wifiForgetPending) WiFi.disconnect(true, true);   // 저장된 이름·비밀번호를 지운다
            delay(200);
            ESP.restart();
        }
    }
}

void webSafeStep() {
    if (safeRebootAt && (long)(millis() - safeRebootAt) >= 0) {
        Serial.flush();
        ESP.restart();
    }
    if (!jobQ) return;
    WebJobMsg j;
    if (xQueueReceive(jobQ, &j, 0) != pdTRUE) return;
    WebDoneMsg d = {0, 0, 0};
    if (j.kind == WEB_JOB_LOGIN) {
        d.code = (int8_t)pinWebAdminCheck(j.arg, &d.wait, &d.fails);
    } else {
        d.code = (int8_t)webCommand(j.kind);
        if (j.kind == WEB_JOB_REBOOT && d.code == WEB_DONE) safeRebootAt = millis() + 1500;
    }
    memset(&j, 0, sizeof(j));
    xQueueSend(doneQ, &d, 0);
}
