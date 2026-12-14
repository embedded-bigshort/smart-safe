# 시중 IoT 기기 방식과 비교

이 금고는 시중 IoT 기기가 클라우드 플랫폼과 통신하는 방식 가운데 일부를 적용했습니다. 적용한 것은 기기가 플랫폼에 접속해 메시지를 주고받는 부분이고, 기기별 인증서나 원격 업데이트처럼 플랫폼이 기기를 관리하는 기능은 들어 있지 않습니다. 이 문서는 무엇을 적용했고, 무엇을 따로 설계했고, 무엇이 빠졌는지를 코드 위치와 확인한 방법과 함께 정리합니다.

시중 방식의 기준으로는 ESP32를 만든 Espressif의 공식 문서와, 기기를 클라우드에 연결할 때 널리 쓰이는 AWS IoT Core의 공식 문서를 삼았습니다. 이 금고가 AWS를 쓴 것은 아니고, 팀이 직접 운영하는 Mosquitto 브로커 두 대와 Cloudflare Worker로 이 방식을 구현했습니다. 확인 칸의 날짜는 [README 전체판 8장 검증 결과와 남은 과제](../README.full.md#8-검증-결과와-남은-과제)와 같습니다.

## 적용한 것

| 시중 기기의 방식 | 이 금고 | 코드 | 확인 |
|---|---|---|---|
| 기기는 서비스가 정해 둔 주소 하나로 직접 접속합니다. 사용자는 서버 주소를 넣지 않습니다 (AWS IoT Core의 계정별 기기 접속 주소) | 금고는 `wss://safe.hwaserbit.kr/mqtt` 하나로만 접속합니다. 금고에는 Wi-Fi만 넣고, 서버 주소나 브로커 계정은 넣지 않습니다 | `src/main.cpp`의 `MQTT_URI` | 조립한 금고에서 디스코드로 열기 (2026-11-28) |
| 기기와 서버는 MQTT로 주고받고, 기기는 미리 넣어 둔 루트 인증서로 서버 인증서를 확인합니다 (AWS IoT Core의 MQTT over WebSocket, 서버 인증) | MQTT를 WSS(443번 포트) 위로 보내고, 펌웨어에 넣은 루트 인증서 세 개로 서버 인증서를 확인합니다 | `src/main.cpp`의 `CA_CERT_PEM`, `mqtt_cfg.cert_pem` | 조립한 금고의 접속 (2026-11-28) |
| 기기가 갑자기 끊기면 브로커가 대신 "끊김"을 알리고, 마지막 상태를 보관해 둡니다 (MQTT의 LWT와 retain, AWS IoT Core도 지원) | 접속할 때 OFFLINE 메시지(LWT)를 브로커에 맡기고, 붙으면 ONLINE을 retain 메시지(브로커가 보관해 두었다가 새로 구독한 쪽에 바로 주는 메시지)로 보냅니다. 리스너는 OFFLINE을 받으면 60초 동안 다시 붙는지 본 뒤에만 경고합니다 | `src/main.cpp`의 `mqtt_cfg.lwt_*`, `listener/uplink_listener.py` | 가짜 브로커로 끊김 상황 여섯 가지를 재현한 시험 (`scripts/listener_failover_test.py`) |
| 기기마다 보내고 받을 수 있는 토픽을 정책으로 제한합니다 (AWS IoT Core의 정책) | 브로커 계정마다 토픽 권한(ACL)을 정했습니다. 금고는 자기 이벤트와 상태를 쓰고 명령은 읽기만 합니다. 서버는 그 반대입니다 | `rpi/mosquitto/acl`, `cloud/mosquitto/acl` | 서버 계정으로 쓴 가짜 이벤트와 금고 계정으로 쓴 가짜 명령이 두 브로커 모두에서 전달되지 않음 |
| 첫 설정은 기기가 직접 띄운 Wi-Fi에 휴대폰으로 붙어서 합니다 (Espressif 통합 프로비저닝의 SoftAP 방식) | 저장된 Wi-Fi에 붙지 못하면 설정용 Wi-Fi(`Smart-Safe-<기기 번호 끝 6자리>-Setup`)와 웹 설정 화면을 엽니다 | `src/web_admin.cpp` | 설정 화면이 열린 동안에도 저장된 Wi-Fi에 다시 붙기 (2026-12-12). 설정 모드에서 휴대폰이 붙었을 때의 LCD 표시는 아직 보지 않았습니다 |

## 이 과제에서 따로 설계한 것

시중 문서에서 그대로 가져온 것이 아니라, 이 과제의 조건에 맞춰 직접 정한 부분입니다.

| 부분 | 한 것 | 확인 |
|---|---|---|
| 서버 이중화 | 워커가 디스코드 요청을 1순위 라즈베리파이에 먼저 보내고, 1.2초 안에 답이 없으면 2순위 클라우드 서버로 보냅니다. 금고의 접속도 1순위 브로커에 붙지 못하면 2순위로 이어 줍니다. 두 서버는 명령을 양쪽 브로커에 모두 넣습니다 (`worker/src/index.js`) | 1순위 전원을 뽑았을 때 금고가 25초 만에 2순위로 옮겨 붙음 (2026-11-16). 2순위에서 1순위로 되돌리기 11초 (2026-12-01) |
| 명령 서명 | 기기마다 따로 발급한 인증서가 없어서, 서버가 보내는 명령마다 HMAC-SHA256 서명, 보낸 시각, 한 번만 쓰는 번호를 붙이고 금고가 검사합니다. 시각이 10초 넘게 어긋나거나 쓴 번호가 다시 오면 받지 않습니다 (`src/main.cpp`, `src/security.cpp`) | 서명을 통과하는 쪽은 시리얼 기록("보안 통과 3/3")으로 확인 |
| 앱 대신 디스코드 | 조작과 알림을 디스코드 채널의 버튼, 슬래시 명령, 카드로 합니다. 새 디스코드 서버에서는 봇을 초대하고 `/연결`로 금고를 묶습니다 | 처음부터 쓰던 채널에서 디스코드로 열기 (2026-11-28)와 카드, 폰 알림 (2026-12-13). 새 디스코드 서버로 `/연결`해 본 적은 아직 없습니다 |
| 끊긴 동안의 동작 | 비밀번호와 지문은 금고 안에서 판단합니다. 연결되기 전이나 끊긴 동안 생긴 이벤트는 최대 8건까지 모아 두었다가 다시 연결되면 보냅니다 | 키패드와 지문으로 열기는 실물로 확인 (2026-11-28). 모아 두었다 보낸 이벤트를 리스너가 받는 쪽은 가짜 브로커 시험 (`scripts/listener_failover_test.py`) |

## 시중 방식에는 있는데 이 금고에는 없는 것

| 시중 기기의 방식 | 이 금고 |
|---|---|
| 기기마다 고유한 X.509 인증서로 접속합니다 (AWS IoT Core가 기기마다 다른 인증서를 권장) | 브로커 비밀번호는 빌드할 때 펌웨어에 넣고, 명령 서명 키는 마스터 키 하나와 기기의 MAC 주소로 계산합니다. 보드 하나에서 마스터 키가 읽히면 다른 기기의 키도 계산할 수 있습니다 |
| 서버에서 펌웨어를 내려받아 무선으로 업데이트합니다 (AWS IoT Jobs, Espressif ESP HTTPS OTA) | 같은 네트워크 안에서 올리는 ArduinoOTA와 웹 관리 화면 업로드만 있습니다. 웹 업로드는 보드에서 시험하기 전입니다 |
| 첫 설정을 기기마다 다른 비밀값으로 보호합니다 (Espressif 통합 프로비저닝의 proof of possession) | 설정용 Wi-Fi에 기기별 비밀번호가 없고, 빌드할 때 한 가지 값을 걸 수만 있습니다 |

이 약점들이 실제로 무엇을 허용하는지는 [README 전체판 7.7 남은 약점](../README.full.md#77-남은-약점)에 있습니다.

## 참고한 문서

2026-12-14에 열어 확인했습니다.

- AWS IoT Core 개발자 안내서
  - [Connect devices to AWS IoT](https://docs.aws.amazon.com/iot/latest/developerguide/iot-connect-devices.html): 계정별 기기 접속 주소
  - [Device communication protocols](https://docs.aws.amazon.com/iot/latest/developerguide/protocols.html): MQTT over WebSocket, 443번 포트
  - [Server authentication](https://docs.aws.amazon.com/iot/latest/developerguide/server-authentication.html): 루트 인증서로 서버 확인
  - [MQTT](https://docs.aws.amazon.com/iot/latest/developerguide/mqtt.html): LWT와 retain
  - [Publish/Subscribe policy examples](https://docs.aws.amazon.com/iot/latest/developerguide/pub-sub-policy.html): 토픽별 권한
  - [X.509 client certificates](https://docs.aws.amazon.com/iot/latest/developerguide/x509-client-certs.html): 기기마다 다른 인증서 권장
  - [AWS IoT Jobs](https://docs.aws.amazon.com/iot/latest/developerguide/iot-jobs.html): 펌웨어 업데이트 같은 원격 작업
- Espressif ESP-IDF v6.1.1
  - [Unified Provisioning](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/provisioning/provisioning.html): SoftAP 방식, proof of possession
  - [ESP HTTPS OTA](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/esp_https_ota.html): HTTPS로 펌웨어 내려받기
