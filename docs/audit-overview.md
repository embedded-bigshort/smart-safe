# SSPI 스마트 금고 전체 인프라 구축 및 보안 전수 점검표

- **프로젝트**: 한남대학교 2026-2 임베디드시스템및실습01 기말 팀 프로젝트 (팀 빅쇼트)
- **최종 점검일**: 2026-11-11
- **기준 철학**: 상용 IoT 제로 컨피그, 100% 외부망 기준 L7 페일오버, 다이렉트 침투 차단

---

## 1. 컴포넌트별 전수 점검 요약

| 컴포넌트 | 담당 노드 | 도메인 / 엔드포인트 | 구현 상태 | 보안 점검 | 상세 문서 링크 |
|---|---|---|:---:|:---:|---|
| **중간 제어 게이트웨이** | Cloudflare Worker | `https://safe.hwaserbit.kr` | **100% 완료** | 다이렉트 시크릿 헤더 탑재 (서명 검증 대기) | [`audit-gateway-worker.md`](./audit-gateway-worker.md) |
| **1순위 온프레미스 노드** | 라즈베리파이 4 (`sspi`) | `https://sspi.hwaserbit.kr`<br>`wss://sspi-mqtt.hwaserbit.kr/mqtt` | **100% 완료** | 다이렉트 접근 403 차단 완료 | [`audit-primary-raspberrypi.md`](./audit-primary-raspberrypi.md) |
| **2순위 클라우드 노드** | RackNerd VPS (`sscloud`) | `https://sscloud.hwaserbit.kr`<br>`wss://sscloud-mqtt.hwaserbit.kr/mqtt` | **100% 완료** | 3-컨테이너 격리 스택 및 403 차단 완료 | [`audit-secondary-cloud.md`](./audit-secondary-cloud.md) |
| **스마트 금고 단말** | ESP32 Board | `wss://safe.hwaserbit.kr/mqtt` | **설계 단계** | WSS 암호화 세션 및 FSM 가상 테스트 준비 | [`audit-esp32-firmware.md`](./audit-esp32-firmware.md) |

---

## 2. 보안 무결성 매트릭스

1. **외부 노출 포트 최소화**: 모든 서버는 공인 IP에 인바운드 포트를 0개 개방 (Cloudflare Tunnel 아웃바운드 터널링).
2. **다이렉트 침투 원천 차단**: 게이트웨이 시크릿 헤더(`x-gateway-secret`) 없이는 라즈베리파이/클라우드 노드로의 직접 호출이 `403 Forbidden`으로 즉시 차단됨 확인.
3. **단일 진입점 허브-앤-스포크**: 외부 클라이언트(디스코드, 모바일 앱, ESP32)는 오직 `safe.hwaserbit.kr` 단 하나의 FQDN만 바라봄.

---

## 3. 노드 수평 확장성 (Scalable Multi-Node Fan-Out)

현재의 듀얼 퍼블리시 구조는 향후 3순위(OCI), 4순위(AWS) 등 **노드가 N개로 증가해도 완벽하게 수평 확장**됩니다:
- 백엔드 제어 서버의 `REMOTE_WSS_HOSTS = ["sscloud-mqtt...", "oci-mqtt..."]` 리스트에 도메인 한 줄만 추가하면, 비동기 스레드 풀이 $O(1)$의 무차단 방식으로 전 노드에 명령을 팬아웃(Fan-Out) 복제.
- 복잡하고 무거운 엔터프라이즈 브로커 클러스터링(Raft 합의 알고리즘 등) 설정 없이도, 초경량 비동기 복제로 노드를 무제한 병렬 확장 가능.

---

## 4. 2중 보안 방어선 구현 계획 (레벨 1 + 레벨 3 결합)

1. **방어선 1: 기기별 MQTT 고유 계정 (네트워크 출입 통제)**
   - 역할: 인가되지 않은 외부 봇넷/잡상인의 Mosquitto 브로커 접속 및 DoS 공격 원천 차단.
   - 구성: `safe_device_01` (금고 단말), `safe_server_backend` (서버 전용) 계정/암호 분리.
   - 설정: `allow_anonymous false` 및 `password_file` 적용.
2. **방어선 2: 타임스탬프 기반 HMAC-SHA256 페이로드 서명 (명령 무결성 및 리플레이 공격 방어)**
   - 역할: 통신망 도청(스니핑) 및 과거 정상 패킷을 녹음해 다시 쏘는 '재전송 공격(Replay Attack)' 원천 방어.
   - 패킷 구조: `{"cmd": "UNLOCK", "timestamp": 1794399000, "nonce": "a8f3b9", "sig": "HMAC-SHA256"}`
   - 금고 검증 절차:
     1) **유효 시간 검증**: `abs(현재시간 - timestamp) <= 10초` (오래된 패킷 즉시 폐기)
     2) **서명 무결성 검증**: 금고 내부 시크릿 키로 계산한 HMAC과 일치하지 않으면 폐기.
     3) 두 검증 모두 통과 시에만 하드웨어 솔레노이드 동작.

