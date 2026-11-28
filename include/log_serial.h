// 시리얼 기록을 서버로 — 이 헤더를 넣은 .cpp 의 Serial.print·printf·println 은 모두 TeeSerial 을 거친다
//   (2026-11-28 — 사용자 «usb 없이 가능하게 서버로 전체 보내게 펌웨어로그 부분수정해봐 usb는 이제 못꼽아 진짜 최후의 수단이야»).
// 하드웨어 시리얼에는 그대로 쓰고, 같은 글을 줄 단위로 모아 칸(큐)에 담는다. 칸에서 꺼내 서버로 보내는 것은 통신 쪽 logPump() 다.
//
// ⚠ 쓰는 법: 라이브러리 #include 를 다 한 «뒤에» 이 헤더를 넣는다. 아래 #define Serial 이 라이브러리 헤더 안의 Serial 까지 바꾸면
//   빌드가 깨지거나(라이브러리가 Stream 을 기대함) 라이브러리 출력이 엉뚱한 데로 간다.
// ⚠ TeeSerial 은 클래스다 — 함수 모듈로 간다는 결정(사용자 2026-11-29 «함수모듈만 쓰는걸로 하자»)의 예외로, 아두이노 Print 를 이어받아야
//   Serial.printf 를 가로챌 수 있어서다. 부품 모듈은 함수로만 만든다.
#pragma once
#include <Arduino.h>

const size_t LOG_LINE_MAX = 300;           // 한 줄 최대 바이트 (한글 한 글자 = 3바이트 — 넘치면 자른다)
struct LogLine { char s[LOG_LINE_MAX]; };

void logInit();                            // setup() 맨 앞에서 한 번 — 이 뒤로 찍는 줄부터 담긴다
void logFeed(const char* p, size_t n);     // TeeSerial 이 부른다 — 글을 줄 단위로 모은다
bool logTake(LogLine* out);                // 담아 둔 줄 하나를 꺼낸다 (없으면 false) — logPump 가 쓴다
uint32_t logDroppedTotal();                // 칸이 차서 버린 줄 수 (쌓이기만 한다)
void logSetPaused(bool paused);            // 무선 업로드 중에는 안 담는다 (진행률 줄이 칸을 채우므로)

class TeeSerial : public Print {
public:
    explicit TeeSerial(HardwareSerial& hw) : hw_(hw) {}
    void begin(unsigned long baud) { hw_.begin(baud); }
    int available() { return hw_.available(); }
    int read() { return hw_.read(); }
    void flush() { hw_.flush(); }
    size_t write(uint8_t c) override {
        hw_.write(c);
        logFeed((const char*)&c, 1);
        return 1;
    }
    size_t write(const uint8_t* b, size_t n) override {
        hw_.write(b, n);
        logFeed((const char*)b, n);
        return n;
    }
    using Print::write;
private:
    HardwareSerial& hw_;
};
extern TeeSerial logSerial;

#ifndef LOG_SERIAL_IMPL   // 구현 파일(log_serial.cpp)에서는 진짜 Serial 을 써야 하므로 바꿔 끼우지 않는다
#define Serial logSerial
#endif
