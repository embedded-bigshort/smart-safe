/**
 * SSPI 스마트 금고 Failover Gateway Worker
 * - 단일 진입 도메인: safe.hwaserbit.kr
 * - 역할:
 *   1. 디스코드 인터랙션 웹훅 (POST /interactions) 1.2초 타임아웃 감시 및 페일오버
 *   2. 직접 제어 명령 (POST /cmd) 자동 페일오버
 *   3. 헬스체크 (GET /health)
 *   4. [NEW] 금고 단말 전용 WSS MQTT 투명 프록시 (GET /mqtt, Upgrade: websocket)
 *      - 1순위: sspi-mqtt.hwaserbit.kr/mqtt
 *      - 2순위: sscloud-mqtt.hwaserbit.kr/mqtt
 *   5. 보안: 백엔드 다이렉트 접근 차단을 위한 x-gateway-secret 보안 헤더 자동 주입
 */

// 1순위: 온프레미스 라즈베리파이 노드
const PRIMARY_HTTP_HOST = "https://sspi.hwaserbit.kr";
const PRIMARY_MQTT_WSS  = "https://sspi-mqtt.hwaserbit.kr/mqtt";

// 2순위: 클라우드 핫스페어 노드 (RackNerd VPS)
const SECONDARY_HTTP_HOST = "https://sscloud.hwaserbit.kr";
const SECONDARY_MQTT_WSS  = "https://sscloud-mqtt.hwaserbit.kr/mqtt";

// 게이트웨이 인증용 내부 보안 시크릿 키
const GATEWAY_SECRET = "bigshort-safe-secret-key-2026-v1";

// 디스코드 3초 제한을 지키기 위한 1순위 대기 상한 (1.2초)
const PRIMARY_TIMEOUT_MS = 1200;

export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url);
    const upgradeHeader = request.headers.get("Upgrade");

    // =========================================================================
    // 0. 금고 단말(ESP32) WSS MQTT 단일 진입점 프록시 (wss://safe.hwaserbit.kr/mqtt)
    // =========================================================================
    if (upgradeHeader && upgradeHeader.toLowerCase() === "websocket") {
      // [1순위 시도] 온프레미스 라즈베리파이 Mosquitto WSS
      try {
        const primaryWssRes = await fetch(PRIMARY_MQTT_WSS, {
          method: request.method,
          headers: request.headers
        });
        if (primaryWssRes.status === 101) {
          return primaryWssRes;
        }
        throw new Error(`Primary WSS returned status: ${primaryWssRes.status}`);
      } catch (primaryErr) {
        console.warn(`[WSS Failover] 1순위 브로커 연결 실패 (${primaryErr.message}). 2순위 클라우드로 즉시 전환!`);
        // [2순위 시도] 클라우드 핫스페어 Mosquitto WSS
        return fetch(SECONDARY_MQTT_WSS, {
          method: request.method,
          headers: request.headers
        });
      }
    }

    // =========================================================================
    // 1. 헬스체크 엔드포인트 (GET /health 또는 GET /)
    // =========================================================================
    if (url.pathname === "/health" || url.pathname === "/") {
      return new Response(JSON.stringify({
        status: "ok",
        role: "failover-gateway",
        primary_node: PRIMARY_HTTP_HOST,
        secondary_node: SECONDARY_HTTP_HOST,
        primary_mqtt_wss: PRIMARY_MQTT_WSS,
        secondary_mqtt_wss: SECONDARY_MQTT_WSS,
        single_entrypoint_active: true,
        timeout_limit_ms: PRIMARY_TIMEOUT_MS,
        security_header_active: true,
        timestamp: Math.floor(Date.now() / 1000)
      }, null, 2), {
        headers: { "Content-Type": "application/json; charset=utf-8" }
      });
    }

    // =========================================================================
    // 2. 디스코드 인터랙션 웹훅 (POST /interactions)
    // =========================================================================
    if (url.pathname === "/interactions" && request.method === "POST") {
      const rawBody = await request.text();
      let reqData = {};
      try {
        reqData = JSON.parse(rawBody);
      } catch (e) {
        return new Response("Invalid JSON", { status: 400 });
      }

      // Discord PING (Type 1) 핸드셰이크는 Worker 엣지에서 즉시 PONG 응답
      if (reqData.type === 1) {
        return new Response(JSON.stringify({ type: 1 }), {
          headers: { "Content-Type": "application/json" }
        });
      }

      // [1순위 시도] 온프레미스 라즈베리파이 (비밀 헤더 주입)
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HTTP_HOST}/interactions`, {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "x-gateway-secret": GATEWAY_SECRET
          },
          body: rawBody,
          signal: controller.signal
        });
        clearTimeout(timeoutId);

        if (primaryRes.ok) {
          const resData = await primaryRes.text();
          return new Response(resData, {
            status: primaryRes.status,
            headers: {
              "Content-Type": "application/json",
              "x-gateway-routed-to": "primary-onpremise"
            }
          });
        }
        throw new Error(`Primary status: ${primaryRes.status}`);
      } catch (primaryErr) {
        console.warn(`[Gateway Failover] 1순위 무응답 (${primaryErr.message}). 2순위 클라우드로 즉시 전환!`);

        // [2순위 시도] 클라우드 핫스페어로 페일오버 (비밀 헤더 주입)
        try {
          const secondaryRes = await fetch(`${SECONDARY_HTTP_HOST}/interactions`, {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              "x-gateway-secret": GATEWAY_SECRET
            },
            body: rawBody,
            signal: AbortSignal.timeout(1200)
          });

          const secData = await secondaryRes.text();
          return new Response(secData, {
            status: secondaryRes.status,
            headers: {
              "Content-Type": "application/json",
              "x-gateway-routed-to": "secondary-cloud",
              "x-gateway-failover": "true"
            }
          });
        } catch (secErr) {
          return new Response(JSON.stringify({
            type: 4,
            data: { content: "❌ **[게이트웨이 비상 알림]** 모든 제어 노드와 연결할 수 없습니다." }
          }), {
            status: 200,
            headers: { "Content-Type": "application/json" }
          });
        }
      }
    }

    // =========================================================================
    // 3. 범용 직접 제어 API (POST /cmd)
    // =========================================================================
    if (url.pathname === "/cmd" && request.method === "POST") {
      const rawBody = await request.text();

      // [1순위 시도]
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HTTP_HOST}/cmd`, {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "x-gateway-secret": GATEWAY_SECRET
          },
          body: rawBody,
          signal: controller.signal
        });
        clearTimeout(timeoutId);

        if (primaryRes.ok) {
          const resData = await primaryRes.text();
          return new Response(resData, {
            status: 200,
            headers: {
              "Content-Type": "application/json",
              "x-gateway-routed-to": "primary-onpremise"
            }
          });
        }
        throw new Error(`Primary status: ${primaryRes.status}`);
      } catch (err) {
        // [2순위 클라우드 페일오버]
        const secRes = await fetch(`${SECONDARY_HTTP_HOST}/cmd`, {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "x-gateway-secret": GATEWAY_SECRET
          },
          body: rawBody,
          signal: AbortSignal.timeout(1200)
        });
        const secData = await secRes.text();
        return new Response(secData, {
          status: 200,
          headers: {
            "Content-Type": "application/json",
            "x-gateway-routed-to": "secondary-cloud",
            "x-gateway-failover": "true"
          }
        });
      }
    }

    return new Response(JSON.stringify({ error: "Not Found", path: url.pathname }), {
      status: 404,
      headers: { "Content-Type": "application/json" }
    });
  }
};
