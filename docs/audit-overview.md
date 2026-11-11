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
