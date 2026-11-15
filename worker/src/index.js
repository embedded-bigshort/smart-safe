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

// 게이트웨이 인증용 내부 보안 시크릿 키 (워커 -> 라즈베리파이/클라우드 백엔드 전용)
// Cloudflare Worker 대시보드의 Secret(GATEWAY_SECRET)이 있으면 그것을 우선 사용합니다.
// const DEFAULT_GATEWAY_SECRET = "소스 기본값 없음 — 대시보드 Secret GATEWAY_SECRET 에만 등록 (값은 두 서버 .env 의 GATEWAY_SECRET 과 같게)";

// 외부 관리자 직접 제어 API (/cmd) 인증용 32바이트(256비트) 암호학적 난수 토큰
// Cloudflare Worker 대시보드의 환경변수(CMD_AUTH_TOKEN)가 있으면 그것을 우선 사용합니다.
// const DEFAULT_CMD_AUTH_TOKEN = "소스 기본값 없음 — 대시보드 Secret CMD_AUTH_TOKEN 에만 등록 (관리자만 보관)";

// 디스코드 3초 제한을 지키기 위한 1순위 대기 상한 (1.2초)
const PRIMARY_TIMEOUT_MS = 1200;

// 대시보드에 비밀값이 등록되지 않았을 때 돌려주는 응답
// — 요청을 통과시키지 않고(닫힌 쪽으로 실패), 왜 막혔는지를 알린다. 값 자체는 출력하지 않는다.
function missingSecretResponse(name) {
  console.error(`[설정 오류] Cloudflare 대시보드에 비밀값 ${name} 이(가) 등록되지 않았습니다`);
  return new Response(JSON.stringify({
    error: "Gateway secret not configured",
    secret: name,
    message: `비밀값 ${name} 이(가) Cloudflare 대시보드(Workers & Pages → ss-gateway → Settings → Variables and Secrets)에 등록되지 않아 요청을 처리할 수 없습니다. 등록 방법은 docs/environment-setup-guide.md §4 를 보세요.`
  }, null, 2), {
    status: 503,
    headers: { "Content-Type": "application/json; charset=utf-8" }
  });
}

export default {
  async fetch(request, env, ctx) {
    const url = new URL(request.url);
    const upgradeHeader = request.headers.get("Upgrade");
    // 비밀값은 대시보드 Secret 으로만 받는다 (소스에 기본값 없음) — 없으면 쓰는 자리에서 missingSecretResponse
    const gatewaySecret = (env && env.GATEWAY_SECRET) ? env.GATEWAY_SECRET : "";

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

      // 백엔드로 넘길 게이트웨이 비밀값이 없으면 넘기지 않고 원인을 알린다
      if (!gatewaySecret) {
        return missingSecretResponse("GATEWAY_SECRET");
      }

      // [1순위 시도] 온프레미스 라즈베리파이 (비밀 헤더 주입)
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HTTP_HOST}/interactions`, {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "x-gateway-secret": gatewaySecret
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
              "x-gateway-secret": gatewaySecret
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
    // 3. 범용 직접 제어 API (POST /cmd) - [보안 인증 필수]
    // =========================================================================
    if (url.pathname === "/cmd" && request.method === "POST") {
      // [보안 인증 검증] Authorization: Bearer <token> 또는 x-api-key 확인
      const expectedToken = (env && env.CMD_AUTH_TOKEN) ? env.CMD_AUTH_TOKEN : "";
      // 비교할 토큰이 등록되지 않았으면 누구도 인증할 수 없다 — 401 대신 원인을 알린다
      if (!expectedToken) {
        return missingSecretResponse("CMD_AUTH_TOKEN");
      }
      const authHeader = request.headers.get("Authorization") || "";
      const customKey = request.headers.get("x-api-key") || "";

      let clientToken = "";
      if (authHeader.toLowerCase().startsWith("bearer ")) {
        clientToken = authHeader.slice(7).trim();
      } else if (customKey) {
        clientToken = customKey.trim();
      }

      // 유효한 토큰이 아니면 즉시 401 Unauthorized로 거부
      if (!clientToken || clientToken !== expectedToken) {
        return new Response(JSON.stringify({
          error: "Unauthorized",
          message: "유효한 관리자 인증 토큰(Bearer Token)이 필요합니다."
        }, null, 2), {
          status: 401,
          headers: {
            "Content-Type": "application/json; charset=utf-8",
            "WWW-Authenticate": "Bearer realm=\"Safe Gateway Direct Control\""
          }
        });
      }

      // 인증은 됐지만 백엔드로 넘길 게이트웨이 비밀값이 없으면 넘기지 않고 원인을 알린다
      if (!gatewaySecret) {
        return missingSecretResponse("GATEWAY_SECRET");
      }

      const rawBody = await request.text();

      // [1순위 시도]
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HTTP_HOST}/cmd`, {
          method: "POST",
          headers: {
            "Content-Type": "application/json",
            "x-gateway-secret": gatewaySecret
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
            "x-gateway-secret": gatewaySecret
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
