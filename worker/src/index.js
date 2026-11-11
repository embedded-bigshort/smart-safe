/**
 * SSPI 스마트 금고 Failover Gateway Worker
 * - 진입 도메인: safe.hwaserbit.kr (또는 ss-gateway.hwaserbit.workers.dev)
 * - 역할:
 *   1. 디스코드 인터랙션 웹훅 수신 및 1순위(라즈베리파이) -> 2순위(RackNerd 클라우드) 자동 페일오버
 *   2. 직접 제어 명령 (POST /cmd) 자동 페일오버
 *   3. 헬스체크 (GET /health)
 *   4. 보안: 직통 호출 차단을 위한 x-gateway-secret 보안 헤더 주입
 */

// 1순위: 온프레미스 라즈베리파이 노드
const PRIMARY_HOST = "https://sspi.hwaserbit.kr";

// 2순위: 클라우드 핫스페어 노드 (RackNerd VPS)
const SECONDARY_HOST = "https://sscloud.hwaserbit.kr";

// 게이트웨이 인증용 내부 보안 시크릿 키
const GATEWAY_SECRET = "bigshort-safe-secret-key-2026-v1";

// 디스코드 3초 제한을 지키기 위한 1순위 대기 상한 (1.2초)
const PRIMARY_TIMEOUT_MS = 1200;

export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url);

    // -------------------------------------------------------------------------
    // 1. 헬스체크 엔드포인트 (GET /health 또는 GET /)
    // -------------------------------------------------------------------------
    if (url.pathname === "/health" || url.pathname === "/") {
      return new Response(JSON.stringify({
        status: "ok",
        role: "failover-gateway",
        primary_node: PRIMARY_HOST,
        secondary_node: SECONDARY_HOST,
        timeout_limit_ms: PRIMARY_TIMEOUT_MS,
        security_header_active: true,
        timestamp: Math.floor(Date.now() / 1000)
      }, null, 2), {
        headers: { "Content-Type": "application/json; charset=utf-8" }
      });
    }

    // -------------------------------------------------------------------------
    // 2. 디스코드 인터랙션 웹훅 (POST /interactions)
    // -------------------------------------------------------------------------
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

      // [1순위 시도] 온프레미스 라즈베리파이
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HOST}/interactions`, {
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
        throw new Error(`Primary returned status: ${primaryRes.status}`);
      } catch (primaryErr) {
        console.warn(`[Gateway Failover] 1순위 라즈베리파이 응답 없음 (${primaryErr.message}). 2순위 클라우드로 즉시 전환!`);

        // [2순위 시도] 클라우드 핫스페어 노드로 즉시 페일오버
        try {
          const secondaryRes = await fetch(`${SECONDARY_HOST}/interactions`, {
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
          console.error("[Gateway Error] 1순위, 2순위 노드 모두 무응답:", secErr);
          return new Response(JSON.stringify({
            type: 4,
            data: {
              content: "❌ **[게이트웨이 비상 알림]** 모든 제어 노드(온프레미스/클라우드)와 연결할 수 없습니다."
            }
          }), {
            status: 200,
            headers: { "Content-Type": "application/json" }
          });
        }
      }
    }

    // -------------------------------------------------------------------------
    // 3. 범용 직접 제어 API (POST /cmd)
    // -------------------------------------------------------------------------
    if (url.pathname === "/cmd" && request.method === "POST") {
      const rawBody = await request.text();

      // [1순위 시도] 온프레미스 라즈베리파이
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HOST}/cmd`, {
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
        const secRes = await fetch(`${SECONDARY_HOST}/cmd`, {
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
