/**
 * SSPI 스마트 금고 Failover Gateway Worker
 * - 단일 진입 도메인: safe.hwaserbit.kr
 * - 역할:
 *   1. 디스코드 인터랙션 웹훅 (POST /interactions) — 디스코드 Ed25519 서명 검증 후 1.2초 타임아웃 감시 및 페일오버
 *   2. 직접 제어 명령 (POST /cmd) 자동 페일오버
 *   3. 헬스체크 (GET /health)
 *   4. 금고 봇 초대 (GET /invite) — 디스코드 승인 화면으로 보냄 (env.DISCORD_APP_ID)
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
// const DEFAULT_GATEWAY_SECRET = "클라우드 플레어 워커 대시보드의 비밀값 등록으로 이관 [2026-11-13] (Secret GATEWAY_SECRET)";

// 외부 관리자 직접 제어 API (/cmd) 인증용 32바이트(256비트) 암호학적 난수 토큰
// Cloudflare Worker 대시보드의 환경변수(CMD_AUTH_TOKEN)가 있으면 그것을 우선 사용합니다.
// const DEFAULT_CMD_AUTH_TOKEN = "클라우드 플레어 워커 대시보드의 비밀값 등록으로 이관 [2026-11-13] (Secret CMD_AUTH_TOKEN)";

// 디스코드 3초 제한을 지키기 위한 1순위 대기 상한 (1.2초)
const PRIMARY_TIMEOUT_MS = 1200;

// 디스코드 요청의 타임스탬프가 지금과 이만큼(초) 넘게 차이 나면 거부한다
// — 가로챈 요청을 한참 뒤에 다시 보내는 것을 줄이려는 것 (에이전트 판단, 디스코드 문서에는 기준이 없다)
const DISCORD_TIMESTAMP_TOLERANCE_SEC = 300;

function hexToBytes(hex) {
  if (typeof hex !== "string" || hex.length % 2 !== 0 || !/^[0-9a-fA-F]+$/.test(hex)) return null;
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16);
  return out;
}

// 디스코드 Ed25519 서명 검사 — 서명 대상은 «X-Signature-Timestamp 값 + 요청 본문 원문» 이다 (디스코드 공식 문서).
// 공개키는 Cloudflare 대시보드 Secret DISCORD_PUBLIC_KEY 로만 받는다.
async function verifyDiscordSignature(request, rawBytes, publicKeyBytes) {
  const signature = request.headers.get("X-Signature-Ed25519") || "";
  const timestamp = request.headers.get("X-Signature-Timestamp") || "";
  if (!signature || !timestamp) return { ok: false, reason: "서명 헤더 없음" };
  const sigBytes = hexToBytes(signature);
  if (!sigBytes || sigBytes.length !== 64) return { ok: false, reason: "서명 형식 틀림" };
  const ts = Number(timestamp);
  if (!Number.isFinite(ts) || Math.abs(Date.now() / 1000 - ts) > DISCORD_TIMESTAMP_TOLERANCE_SEC) {
    return { ok: false, reason: "타임스탬프가 허용 범위 밖" };
  }
  const tsBytes = new TextEncoder().encode(timestamp);
  const message = new Uint8Array(tsBytes.length + rawBytes.length);
  message.set(tsBytes, 0);
  message.set(rawBytes, tsBytes.length);
  try {
    const key = await crypto.subtle.importKey("raw", publicKeyBytes, { name: "Ed25519" }, false, ["verify"]);
    const valid = await crypto.subtle.verify({ name: "Ed25519" }, key, sigBytes, message);
    return valid ? { ok: true } : { ok: false, reason: "서명 불일치" };
  } catch (e) {
    return { ok: false, reason: `검증 오류 ${e.name}` };
  }
}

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
      // 공개키가 없으면 누구 요청인지 가릴 수 없다 — 넘기지 않고 원인을 알린다
      const publicKeyHex = (env && env.DISCORD_PUBLIC_KEY) ? env.DISCORD_PUBLIC_KEY.trim() : "";
      if (!publicKeyHex) {
        return missingSecretResponse("DISCORD_PUBLIC_KEY");
      }
      const publicKeyBytes = hexToBytes(publicKeyHex);
      if (!publicKeyBytes || publicKeyBytes.length !== 32) {
        console.error("[설정 오류] DISCORD_PUBLIC_KEY 가 32바이트 16진수가 아닙니다 (Developer Portal 의 Public Key 를 그대로 넣었는지 확인)");
        return missingSecretResponse("DISCORD_PUBLIC_KEY");
      }

      // 서명은 본문 «원문 바이트» 로 검사해야 하므로 글자로 바꾸기 전에 받아 둔다
      const rawBytes = new Uint8Array(await request.arrayBuffer());
      const verified = await verifyDiscordSignature(request, rawBytes, publicKeyBytes);
      if (!verified.ok) {
        // 디스코드는 엔드포인트를 등록한 뒤에도 일부러 틀린 서명을 보내 401 이 오는지 본다 (공식 문서)
        console.warn(`[인터랙션 거부] 디스코드 서명 검증 실패 — ${verified.reason}`);
        return new Response("invalid request signature", { status: 401 });
      }
      const rawBody = new TextDecoder().decode(rawBytes);

      let reqData = {};
      try {
        reqData = JSON.parse(rawBody);
      } catch (e) {
        return new Response("Invalid JSON", { status: 400 });
      }

      // Discord PING (Type 1) 핸드셰이크는 서명 확인 뒤 Worker 엣지에서 즉시 PONG 응답
      if (reqData.type === 1) {
        return new Response(JSON.stringify({ type: 1 }), {
          headers: { "Content-Type": "application/json" }
        });
      }

      // 백엔드로 넘길 게이트웨이 비밀값이 없으면 넘기지 않고 원인을 알린다
      if (!gatewaySecret) {
        return missingSecretResponse("GATEWAY_SECRET");
      }

      // 서버도 같은 서명을 한 번 더 확인할 수 있게 서명 헤더 두 개를 그대로 넘긴다 (본문은 원문 바이트 그대로)
      const interactionHeaders = {
        "Content-Type": "application/json",
        "x-gateway-secret": gatewaySecret,
        "x-signature-ed25519": request.headers.get("X-Signature-Ed25519"),
        "x-signature-timestamp": request.headers.get("X-Signature-Timestamp")
      };

      // [1순위 시도] 온프레미스 라즈베리파이 (비밀 헤더 주입)
      try {
        const controller = new AbortController();
        const timeoutId = setTimeout(() => controller.abort(), PRIMARY_TIMEOUT_MS);

        const primaryRes = await fetch(`${PRIMARY_HTTP_HOST}/interactions`, {
          method: "POST",
          headers: interactionHeaders,
          body: rawBytes,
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
            headers: interactionHeaders,
            body: rawBytes,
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
        // 2순위의 상태 코드를 그대로 넘긴다 — 예전에는 실패(403·500)도 200 으로 감싸서, 상태 코드만 보는 쪽이 실패를 성공으로 읽었다(2026-11-29 고침).
        // 2순위마저 닿지 않으면 502 와 두 노드의 실패 이유를 돌려준다(예전에는 예외가 그대로 터져 Cloudflare 오류 화면이 떴다).
        let secRes;
        try {
          secRes = await fetch(`${SECONDARY_HTTP_HOST}/cmd`, {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              "x-gateway-secret": gatewaySecret
            },
            body: rawBody,
            signal: AbortSignal.timeout(1200)
          });
        } catch (secErr) {
          return new Response(JSON.stringify({
            success: false,
            error: "Both nodes unreachable",
            message: "1순위와 2순위 서버 모두 응답하지 않았습니다.",
            primary: String(err && err.message || err),
            secondary: String(secErr && secErr.message || secErr)
          }, null, 2), {
            status: 502,
            headers: {
              "Content-Type": "application/json; charset=utf-8",
              "x-gateway-routed-to": "none",
              "x-gateway-failover": "true"
            }
          });
        }
        const secData = await secRes.text();
        return new Response(secData, {
          status: secRes.status,
          headers: {
            "Content-Type": "application/json",
            "x-gateway-routed-to": "secondary-cloud",
            "x-gateway-failover": "true"
          }
        });
      }
    }

    // =========================================================================
    // 4. 금고 봇 초대 (GET /invite) — 처음 받은 사람이 금고 웹 «이제 할 일» 에서 누르는 주소.
    //    디스코드 승인 화면으로 보낸다. 권한 = 채널 보기·메시지 보내기·링크 첨부·기록 보기 + 채널 관리 + 역할 관리
    //    («/연결» 때 #금고 채널·«금고 사용자» 역할을 만든다 — rpi/safe_link.py INVITE_PERMISSIONS 와 같은 값)
    // =========================================================================
    if (url.pathname === "/invite" && request.method === "GET") {
      const appId = (env && env.DISCORD_APP_ID) ? String(env.DISCORD_APP_ID).trim() : "";
      if (!/^\d{5,25}$/.test(appId)) {
        return new Response(JSON.stringify({ error: "invite not configured", message: "DISCORD_APP_ID 가 설정되지 않았습니다" }), {
          status: 503, headers: { "Content-Type": "application/json; charset=utf-8" }
        });
      }
      const perms = 84992 + 16 + 268435456;
      return Response.redirect(`https://discord.com/oauth2/authorize?client_id=${appId}&scope=bot+applications.commands&permissions=${perms}&integration_type=0`, 302);
    }

    return new Response(JSON.stringify({ error: "Not Found", path: url.pathname }), {
      status: 404,
      headers: { "Content-Type": "application/json" }
    });
  }
};
