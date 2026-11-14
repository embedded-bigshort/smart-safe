# SSPI 스마트 금고 전체 인프라 구축 및 보안 전수 점검표

- **프로젝트**: 한남대학교 2026-2 임베디드시스템및실습01 기말 팀 프로젝트 (팀 빅쇼트)
- **최종 점검일**: 2026-11-11
- **기준 철학**: 상용 IoT 제로 컨피그, 100% 외부망 기준 L7 페일오버, 다이렉트 침투 차단, 2중 방어선

---

## 1. 컴포넌트별 전수 점검 요약

| 컴포넌트 | 담당 노드 | 도메인 / 엔드포인트 | 구현 상태 | 보안 점검 | 상세 문서 링크 |
|---|---|---|:---:|:---:|---|
| **중간 제어 게이트웨이** | Cloudflare Worker | `https://safe.hwaserbit.kr` | **100% 완료** | 다이렉트 시크릿 헤더 주입 및 WSS 프록시 페일오버 완비 | [`audit-gateway-worker.md`](./audit-gateway-worker.md) |
| **1순위 온프레미스 노드** | 라즈베리파이 4 (`sspi`) | `https://sspi.hwaserbit.kr`<br>`wss://sspi-mqtt.hwaserbit.kr/mqtt` | **100% 완료** | 다이렉트 접근 403 차단 및 HMAC-SHA256 디지털 서명 발행 완비 | [`audit-primary-raspberrypi.md`](./audit-primary-raspberrypi.md) |
| **2순위 클라우드 노드** | RackNerd VPS (`sscloud`) | `https://sscloud.hwaserbit.kr`<br>`wss://sscloud-mqtt.hwaserbit.kr/mqtt` | **100% 완료** | 3-컨테이너 격리 스택 및 1.2초 무응답 시 자동 페일오버 완비 | [`audit-secondary-cloud.md`](./audit-secondary-cloud.md) |
| **스마트 금고 단말** | ESP32 Board | `wss://safe.hwaserbit.kr/mqtt` | **100% 완료** | WSS 암호화 세션, 2중 보안(계정+서명) 4단계 검증 및 FSM 동작 확인 완료 | [`audit-esp32-firmware.md`](./audit-esp32-firmware.md) |

---

## 2. 보안 무결성 매트릭스

1. **외부 노출 포트 최소화**: 모든 서버는 공인 IP에 인바운드 포트를 0개 개방 (Cloudflare Tunnel 아웃바운드 터널링).
2. **다이렉트 침투 원천 차단**: 게이트웨이 시크릿 헤더(`x-gateway-secret`) 없이는 라즈베리파이/클라우드 노드로의 직접 호출이 `403 Forbidden`으로 즉시 차단됨 확인.
3. **단일 진입점 허브-앤-스포크**: 외부 클라이언트(디스코드, 모바일 앱, ESP32)는 오직 `safe.hwaserbit.kr` 단 하나의 FQDN만 바라봄.
4. **최소 권한 기반 시크릿 격리 (PoLP & Blast Radius 축소)**: 환경변수와 비밀키를 단일 `.env`에 합치지 않고 컴포넌트별(`worker/`, `rpi/`, `src/`)로 권한 스코프를 물리적으로 분리. 외부와 맞닿은 게이트웨이(Worker)가 침해당해도 내부 Mosquitto 계정이나 금고 하드웨어 HMAC 서명키가 노출되지 않도록 피해 반경을 엄격히 제한.

---

## 3. 노드 수평 확장성 (Scalable Multi-Node Fan-Out)

현재의 듀얼 퍼블리시 구조는 향후 3순위(OCI), 4순위(AWS) 등 **노드가 N개로 증가해도 완벽하게 수평 확장**됩니다:
- 백엔드 제어 서버의 `REMOTE_WSS_HOSTS = ["sscloud-mqtt...", "oci-mqtt..."]` 리스트에 도메인 한 줄만 추가하면, 비동기 스레드 풀이 $O(1)$의 무차단 방식으로 전 노드에 명령을 팬아웃(Fan-Out) 복제.
- 복잡하고 무거운 엔터프라이즈 브로커 클러스터링(Raft 합의 알고리즘 등) 설정 없이도, 초경량 비동기 복제로 노드를 무제한 병렬 확장 가능.

---

## 4. 2중 보안 방어선 구현 및 실측 검증 완료 (레벨 1 + 레벨 3)

1. **방어선 1: 기기별 MQTT 고유 계정 (네트워크 출입 통제 & 브로커 접근 주체 분리)**
   - 역할: 인가되지 않은 외부 봇넷/잡상인의 Mosquitto 브로커 접속 및 DoS 공격 원천 차단, 노드별 발행 주체 감사 추적성 확보.
   - 구성:
     - 금고 단말: ESP32 eFuse 고유 MAC 연동 동적 DSN `SSPI-SAFE-E2DC70` / 32자리 난수 토큰 비밀번호
     - 1순위 온프레미스 제어 서버: `sspi_backend_server` 전용 계정
     - 2순위 클라우드 핫스페어 서버: `sscloud_backend_server` 전용 계정 (감사 로그에서 제어 주체 1초 식별)
   - 실측: `allow_anonymous false` 잠금 상태에서 익명 접속 Exit code 5 즉시 차단 확인, 고유 계정으로만 `CONNACK 0x00` 승인 확인.
2. **방어선 2: 타임스탬프 기반 HMAC-SHA256 디지털 서명 (동적 KDF 유도 & 리플레이 공격 방어)**
   - 역할: 통신망 도청(스니핑) 및 과거 정상 패킷을 녹음해 다시 쏘는 '재전송 공격(Replay Attack)' 원천 방어.
   - 키 유도 방식 (KDF): 고정 공유키 대신 시스템 마스터 키(`HMAC_MASTER_KEY`)와 단말 고유 MAC 주소를 결합(`SHA256(HMAC_MASTER_KEY + MAC)`)하여 각 금고만의 고유 서명키를 동적 유도.
   - 패킷 구조: `{"cmd": "UNLOCK", "device": "SSPI-SAFE-E2DC70", "timestamp": 1794653592, "nonce": "ff4f5534", "sig": "bece31f3...", "source": "api"}`
   - 금고 단말 실측 파이프라인:
     1) **대상 기기 확인**: DSN 일치 검증 통과 (`SSPI-SAFE-E2DC70`)
     2) **유효 시간 검증**: NTP KST 기준 타임스탬프 오차 0~1초 확인 (10초 초과 시 즉시 폐기)
     3) **논스 유일성 검사**: 16개 논스 원형 큐 캐시로 중복 명령 재실행 차단
     4) **서명 무결성 검증**: 동적 유도 서명 일치 확인 후 FSM 개방 유예 상태(`OPENING_WINDOW 15s`) 집행
