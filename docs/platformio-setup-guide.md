# 개발 환경 만들기 — VS Code + PlatformIO

내 PC 에서 이 저장소를 열고 ESP32 펌웨어를 빌드해서 보드에 굽기까지의 안내입니다.
포크·브랜치·PR 절차는 [포크 → PR 기여 안내](fork-pr-guide.md) 가 원본입니다.

## 빠른 경로

**부품이 없어도, 보드가 없어도 4번까지는 지금 할 수 있습니다.**

1. VS Code 를 설치하고 확장 **PlatformIO IDE** 를 설치한다 → [1장 설치](#1-설치)
2. 저장소를 **포크**해서 내 포크를 클론한다 → [2장 저장소 받기](#2-저장소-받기)
3. VS Code 에서 **`platformio.ini` 가 보이는 폴더**를 연다 → [2-2 VS Code 에서 열기](#2-2-vs-code-에서-열기)
4. 창 아래 파란 막대의 **✓** 를 누른다. `[SUCCESS]` 가 뜨면 환경이 다 된 것이다 → [4장 빌드·업로드·시리얼 모니터](#4-빌드--업로드--시리얼-모니터)
5. 보드가 생기면 USB 로 굽고([4-3 업로드](#4-3-업로드)) Wi-Fi 를 잡아 준다([6장 처음 켤 때 Wi-Fi 설정](#6-처음-켤-때-wi-fi-설정))

> 첫 빌드는 컴파일러를 내려받느라 **몇 분에서 십여 분** 걸립니다. 두 번째부터는 빨라집니다.

---

## 1. 설치

### 1-1. 왜 PlatformIO 인가

빌드 설정이 저장소 안의 `platformio.ini` 한 파일에 들어 있어, 네 사람이 각자 PC 에서 같은 설정과 같은 라이브러리 버전으로 빌드하게 됩니다. 아두이노 IDE 는 그 설정을 각자의 IDE 에 두기 때문에 「내 PC 에서만 되는」 차이가 생기고 원인을 찾기 어렵습니다. 아두이노 IDE 로 작업하지 마세요.

### 1-2. VS Code 와 확장

1. [VS Code](https://code.visualstudio.com) 를 받아 설치합니다.
   - macOS 는 `Visual Studio Code.app` 을 **응용 프로그램 폴더로 옮겨서** 실행합니다.
2. VS Code 왼쪽 막대에서 **확장**(`Cmd+Shift+X` / `Ctrl+Shift+X`)을 엽니다.
3. **`platformio ide`** 를 검색해 만든 이가 **PlatformIO** 인 것을 설치합니다.
   - 식별자는 `platformio.platformio-ide` 입니다. 비슷한 이름이 여럿이라 이걸로 확인하세요.
4. VS Code 를 껐다 켭니다.

PlatformIO Core 는 확장이 알아서 깝니다. 따로 설치하지 않습니다.

> 받은 것은 프로젝트가 아니라 홈 폴더의 `.platformio` 에 쌓입니다(macOS `~/.platformio`, Windows `%USERPROFILE%\.platformio`). **2~3GB 를 쓰니 디스크를 비워 두고 시작하세요.**

### 1-3. USB 드라이버

보드의 USB-시리얼 칩(USB 신호를 시리얼 통신으로 바꿔 주는 칩)은 **CP2102** 입니다.

- **macOS**: 따로 깔 것 없습니다. 꽂으면 `/dev/cu.usbserial-0001` 로 잡힙니다.
- **Windows**: 장치 관리자에 «Silicon Labs CP210x USB to UART Bridge» 가 경고 표시 없이 뜨면 됩니다. 노란 느낌표면 Silicon Labs **CP210x VCP 드라이버**를 받아 깝니다. (미검증)

**충전 전용 USB 케이블은 포트가 안 잡힙니다.** 데이터가 통하는 케이블을 쓰세요.

---

## 2. 저장소 받기

### 2-1. 포크부터

팀원 계정은 원 저장소에 읽기 권한만 있습니다. 원 저장소를 그대로 클론하면 푸시가 403 으로 막힙니다. **내 계정으로 포크를 뜨고 그 포크를 클론**해야 합니다.

포크·클론·`upstream` 연결은 [포크 → PR 기여 안내 2장](fork-pr-guide.md#2-처음-한-번-준비) 에 도구별로 있습니다. 그걸 끝내고 2-2 «VS Code 에서 열기» 로 오세요. 이미 원 저장소를 클론했다면 [포크 → PR 기여 안내 9-1 «원 저장소를 클론해 버렸다»](fork-pr-guide.md#9-1-원-저장소를-클론해-버렸다-푸시하면-403) 에 되돌리는 법이 있습니다.

### 2-2. VS Code 에서 열기

**파일 → 폴더 열기** 로 클론한 **`smart-safe` 폴더**를 엽니다. `platformio.ini` 가 보이는 폴더여야 하고, `src` 폴더가 아닙니다.

제대로 열렸으면 왼쪽에 개미 모양 PlatformIO 아이콘이 생기고, 창 **맨 아래 파란 막대**에 ✓·→·🔌 같은 아이콘이 줄지어 뜹니다. 이 줄이 4장에서 쓸 도구 막대입니다.

> 아이콘이 안 뜨면 확장이 아직 코어를 받는 중입니다. 기다렸다가 VS Code 를 껐다 켜세요.

---

## 3. `platformio.ini` 읽는 법

펌웨어 작업에 쓰는 곳은 `platformio.ini` 와 `include/`·`src/` 입니다. 2026-11-29 부터 펌웨어가 기능별 파일로 나뉘었습니다([리팩터링](refactoring.md)). `worker/`·`rpi/`·`cloud/` 는 서버 쪽이고, `.pio/` 는 빌드 결과물이라 깃에 올라가지 않습니다.

```ini
[platformio]
default_envs = esp32dev

[env]
platform = espressif32 @ 7.0.0
board = esp32dev
framework = arduino
monitor_speed = 115200
; src/.env 의 금고 비밀값(MQTT_PASS·HMAC_MASTER_KEY·OTA_PASSWORD)을 빌드 때 넣는다 — 소스에는 값을 두지 않는다
extra_scripts = pre:scripts/load_firmware_secrets.py
lib_deps = 
	bblanchon/ArduinoJson @ ^7.0.0
	tzapu/WiFiManager @ ^2.0.17

[env:esp32dev]
upload_speed = 921600

[env:esp32_ota]
upload_protocol = espota
upload_port = smart-safe-e2dc70.local
; 무선 업로드 비밀번호는 src/.env 의 OTA_PASSWORD 를 업로드 직전에 붙인다 (scripts/load_firmware_secrets.py)
```

| 줄 | 뜻 |
|---|---|
| `default_envs = esp32dev` | 환경을 안 고르면 USB 환경으로 빌드한다 |
| `[env]` | 아래 두 환경이 공통으로 물려받는 설정 |
| `extra_scripts = pre:scripts/load_firmware_secrets.py` | 빌드할 때 `src/.env` 의 비밀값(금고 브로커 비밀번호·서명 마스터 키·OTA 비밀번호)을 펌웨어에 넣는다. `src/.env` 는 저장소에 안 올라가니 [`src/.env.example`](../src/.env.example) 을 복사해 관리자에게 받은 값을 채운다. **없어도 빌드·USB 업로드·시리얼 흉내 명령은 되지만, 서버 접속과 무선 업로드는 안 된다** |
| `platform = espressif32 @ 7.0.0` | ESP32 플랫폼 판을 7.0.0(아두이노 코어 2.0.17)에 묶는다. 판을 안 적으면 PlatformIO 를 새로 설치한 PC 가 그날의 최신 판을 받는데, 8.0.0 부터는 아두이노 코어 3 이상이라 이 코드가 빌드되지 않는다. **판을 올리려면 코드를 먼저 옮긴다** |
| `board`·`framework` | ESP32 DevKit 을 아두이노 프레임워크로 빌드한다 |
| `monitor_speed = 115200` | 시리얼 속도. `main.cpp` 의 `Serial.begin(115200)` 과 같아야 글자가 안 깨진다 |
| `lib_deps` | 밖에서 받는 라이브러리. `@ ^7.0.0` 은 «7.x 안에서 최신» |
| `[env:esp32dev]` | **USB 케이블**로 구울 때 쓰는 환경 |
| `[env:esp32_ota]` | **Wi-Fi 로 무선**으로 구울 때 쓰는 환경 (5장 «무선 OTA 로 굽기») |

**환경이 둘인 게 핵심입니다.** 같은 소스를 `esp32dev` 로 빌드하면 USB 로, `esp32_ota` 로 빌드하면 무선으로 올라갑니다. 소스는 건드리지 않습니다.

### MQTT 라이브러리가 왜 없나

`lib_deps` 에 MQTT 가 없지만 이 펌웨어는 MQTT 를 씁니다. **ESP-IDF 에 들어 있는 `esp-mqtt` 를 직접 쓰기 때문에** 밖에서 받을 게 없습니다(`main.cpp` 의 `#include "mqtt_client.h"`).

예전에 쓰던 `PubSubClient`·`Links2004/WebSockets` 는 걷어냈습니다. **옛 코드를 보고 `lib_deps` 에 MQTT 라이브러리를 다시 넣지 마세요.** 같은 일을 하는 코드가 둘이 되어 충돌합니다.

`WiFi`·`ESPmDNS`·`ArduinoOTA` 도 프레임워크에 들어 있어 적지 않아도 됩니다.

---

## 4. 빌드 · 업로드 · 시리얼 모니터

### 4-1. 아이콘과 명령은 같은 일을 합니다

| 파란 막대 | 하는 일 | 같은 명령 |
|---|---|---|
| ✓ | **빌드**. 컴파일만 함 | `pio run -e esp32dev` |
| → | **업로드**. 빌드하고 USB 로 구움 | `pio run -e esp32dev -t upload` |
| 🔌 | **시리얼 모니터** | `pio device monitor -b 115200` |
| 🗑 | **청소**. 처음부터 다시 빌드하게 함 | `pio run -t clean` |

명령줄을 쓰려면 **왼쪽 PlatformIO 아이콘 → Quick Access → Miscellaneous → PlatformIO Core CLI** 로 터미널을 엽니다. 보통 터미널에서는 `pio` 를 못 찾을 수 있습니다.

### 4-2. 빌드

```bash
pio run -e esp32dev
```

마지막 세 줄만 보면 됩니다.

```text
RAM:   [==        ]  15.3% (used 50224 bytes from 327680 bytes)
Flash: [========  ]  82.0% (used 1074309 bytes from 1310720 bytes)
========================= [SUCCESS] Took 1.78 seconds =========================
```

- `[SUCCESS]` 가 「내 PC 에서 빌드가 된다」입니다. **PR 을 열기 전에 적어도 이건 통과해야 합니다**([포크 → PR 기여 안내 9-5 «빌드를 안 해 보고 PR 을 열었다»](fork-pr-guide.md#9-5-빌드를-안-해-보고-pr-을-열었다)).
- `Took 1.78 seconds` 는 캐시가 있을 때 값입니다. 첫 빌드는 훨씬 오래 걸립니다.
- **`Flash: 82.0%`** 는 남는 자리가 18% 라는 뜻입니다. 키패드·지문·LCD 코드를 올리다 `region overflowed` 를 만날 수 있습니다. 그때 **파티션 설정을 혼자 바꾸지 말고** 관리자에게 알리세요 — 무선 업로드(OTA)와 얽혀 있습니다.

### 4-3. 업로드

```bash
pio run -e esp32dev -t upload
```

포트는 보통 알아서 찾습니다. 여러 개가 잡혀 엉뚱한 것을 고를 때만 명령에 직접 적습니다. `platformio.ini` 에 `upload_port` 를 적어 커밋하지 마세요 — 포트 이름은 사람마다 다릅니다.

```bash
pio run -e esp32dev -t upload --upload-port /dev/cu.usbserial-0001
```

포트 이름은 `pio device list` 로 봅니다. macOS 는 `/dev/cu.usbserial-0001` 꼴이고 `Description` 에 `CP2102` 가 적힌 줄을 고릅니다. Windows 는 `COM3` 꼴입니다. (미검증)

`Connecting........_____` 에서 멈추면 **BOOT 버튼을 누른 채로** 몇 초 기다려 보세요. (미검증)

### 4-4. 시리얼 모니터

```bash
pio device monitor -b 115200
```

끄는 건 `Ctrl+C`. **모니터를 켜 둔 채로는 업로드가 안 됩니다**(포트를 하나만 열 수 있어서). 업로드 전에 끄세요.

부품이 없어도 모니터에 키를 눌러 금고 동작을 시험할 수 있습니다. 키 목록은 [ESP32 펌웨어 문서](esp32-development.md#42-시리얼-목업-명령어) 의 «시리얼 목업 명령어» 절(4-2)에 있습니다.

---

## 5. 무선 OTA 로 굽기

OTA 는 케이블 없이 같은 네트워크의 Wi-Fi 로 펌웨어를 올리는 무선 업로드입니다. 금고에 보드를 넣고 조립한 뒤에 씁니다. (미검증)

```bash
pio run -e esp32_ota -t upload
```

**전제 세 가지가 다 맞아야 합니다.**

1. 보드가 **이미 Wi-Fi 에 붙어 있어야** 합니다. 첫 업로드는 반드시 USB 입니다.
2. 내 PC 와 보드가 **같은 네트워크**에 있어야 합니다. 게스트 Wi-Fi 나 기기 간 통신을 막는 학교 Wi-Fi 에서는 안 됩니다.
3. `ping smart-safe-e2dc70.local`(다른 보드는 `smart-safe-<기기 번호 끝 6자리 소문자>.local`)에 응답이 와야 합니다. `cannot resolve` 면 업로드도 안 됩니다.

mDNS(같은 네트워크에서 `.local` 이름으로 기기를 찾는 방법) 이름은 펌웨어가 MAC 주소로 `smart-safe-<기기 번호 끝 6자리 소문자>` 를 만들고(`main.cpp`), `platformio.ini` 의 `upload_port` 는 그 보드 이름에 맞춥니다(지금은 `smart-safe-e2dc70.local`). 포트 `3232` 는 둘에 **짝으로** 들어 있고, 비밀번호는 `src/.env` 의 `OTA_PASSWORD` 하나를 펌웨어와 업로드가 같이 씁니다(값은 관리자에게 받습니다). `src/.env` 에 값이 없으면 펌웨어가 무선 업로드를 아예 켜지 않습니다.

> **이름·포트를 한쪽만 고치면 OTA 가 깨집니다.** 바꿀 일이 생기면 두 파일을 같은 커밋에서 고치고 PR 본문에 적으세요.

자세한 설명은 [ESP32 펌웨어 문서](esp32-development.md) 의 «mDNS 이름 & ArduinoOTA» 절(3-2)에 있습니다.

---

## 6. 처음 켤 때 Wi-Fi 설정

Wi-Fi 이름과 비밀번호는 소스에 없습니다(깃허브에 올라가면 안 되니까). 보드가 Wi-Fi 를 띄우면 거기 접속해 폰으로 설정해 줍니다. (미검증)

> ### ⚠️ 먼저 — 핫스팟을 2.4GHz 로 바꾸세요
>
> **ESP32 는 2.4GHz 만 잡습니다. 5GHz 로 돌고 있으면 그 Wi-Fi 는 목록에 아예 안 보입니다.** 고장이 아닙니다. **우리 팀이 실제로 여기서 막혔습니다.**
>
> - 안드로이드: 모바일 핫스팟 → **AP 대역** → **2.4GHz**
> - 아이폰: 개인용 핫스팟 → **«호환성 최대화»** 켜기

1. 보드에 전원을 넣으면 **`Smart-Safe-<기기 번호 끝 6자리>-Setup`** 라는 Wi-Fi 가 뜹니다(비밀번호 없음).
2. 폰으로 거기 접속합니다. 설정 화면이 저절로 안 뜨면 브라우저에서 **`192.168.4.1`** 로 들어갑니다.
3. 쓸 Wi-Fi 를 고르고 비밀번호를 넣어 저장합니다.
   - 목록에 안 보이면 위 2.4GHz 문제일 가능성이 가장 큽니다.
4. 보드가 다시 시작하면서 붙습니다. 한 번 저장하면 다음부터 알아서 붙습니다.

설정 화면은 **3분** 뒤 닫힙니다. 놓쳤으면 보드를 껐다 켜세요. 저장된 Wi-Fi 를 지우려면 시리얼 모니터에서 **`w`** 를 누릅니다.

---

## 7. 막힐 때

**첫 빌드가 멈춘 것 같다** — 정상입니다. 컴파일러를 받는 중이라 몇 분에서 십여 분 걸립니다. 터미널 출력이 조금씩이라도 움직이면 기다리세요.

**포트가 안 보인다** — 순서대로 봅니다.

1. **케이블** — 충전 전용인지. 가장 흔한 원인입니다.
2. **다른 프로그램이 포트를 쥐고 있음** — 포트는 한 번에 하나만 열립니다. 켜 둔 **시리얼 모니터를 끄세요**(`Ctrl+C`). 아두이노 IDE, 다른 VS Code 창도 마찬가지입니다.
3. **드라이버** — 1-3 «USB 드라이버» 절을 보세요. (미검증)
4. USB 허브를 거치지 말고 PC 에 직접 꽂아 봅니다.

**`fatal error: ...h: No such file or directory`** — 거의 **프로젝트 루트를 안 연 것**입니다(2-2 «VS Code 에서 열기»). `src/` 만 열면 `platformio.ini` 를 못 읽어 라이브러리를 하나도 안 받습니다. 루트가 맞다면 `pio run -t clean` 뒤 다시 빌드합니다. 그래도 없는 헤더라면 `lib_deps` 에 **더해야 하는 변경**이니 혼자 넣지 말고 PR 에 `platformio.ini` 변경을 같이 담으세요. MQTT 헤더라면 3장 «`platformio.ini` 읽는 법» 의 «MQTT 라이브러리가 왜 없나» 를 다시 보세요.

**빨간 밑줄은 그어지는데 빌드는 된다** — 빌드가 `[SUCCESS]` 면 코드는 문제없습니다. 명령 팔레트에서 `PlatformIO: Rebuild IntelliSense Index` 를 돌리면 대개 사라집니다.

**그래도 안 될 때** — 돌린 명령, 터미널 출력을 글자 그대로 복사한 것(사진 말고), macOS 인지 Windows 인지, 이 셋을 같이 올려 주세요.

---

## 확인한 환경

이 문서의 수치(빌드 결과·포트 이름·용량)는 **macOS 26.6.2 · PlatformIO Core 6.2.0 · PlatformIO IDE 3.3.4** 에서 확인했습니다.

**(미검증)** 이 붙은 것은 Windows 전체, 업로드와 시리얼 모니터, OTA(5장), Wi-Fi 설정(6장)입니다. 값은 `platformio.ini` 와 `src/main.cpp` 에서 가져왔지만 실제로 돌려 보지 않았습니다. 해 보고 다르면 고쳐 주세요.

## 참고

- [포크 → PR 기여 안내](fork-pr-guide.md) — 포크·클론·브랜치·PR·커밋 메시지 규칙
- [ESP32 펌웨어 문서](esp32-development.md) — 펌웨어 구조·FSM·시리얼 명령·핀 매핑
- [PlatformIO 공식 문서](https://docs.platformio.org/en/latest/integration/ide/vscode.html) · [`platformio.ini` 설정 항목](https://docs.platformio.org/en/latest/projectconf/index.html)
