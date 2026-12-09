const ACTIVE_PHASES = new Set(["attempted", "transfer-complete", "verification-pending"]);
const ID = /^[0-9a-f]{64}$/i;

export function rcpTransactionFingerprint(status) {
  if (!status || typeof status !== "object") return "unavailable";
  return [status.transaction_available === true ? "yes" : "no", status.transaction_id || "", status.transaction_request || "",
    status.transaction_phase || "", status.transaction_attempts ?? "", status.transaction_last_error ?? "",
    status.transaction_observed_version || "", status.transaction_observed_baud ?? ""].join("|");
}

export const RCP_MONITOR_INTERVAL_MS = 2000;
// The embedded updater permits a 60 s bootloader start window, up to ten
// 1.5 s responses per 128-byte packet (120,264-byte image), plus verification
// and as many as three persisted manager attempts. Sixteen hours covers that
// worst-case firmware budget and the browser's bounded reconnect allowance.
export const RCP_MONITOR_TIMEOUT_MS = 16 * 60 * 60 * 1000;

export function classifyRcpReadiness(status, { requested = false, target = null, transactionId = null, baseline = null } = {}) {
  if (!status || typeof status !== "object" || Array.isArray(status)) return { kind: "unavailable" };
  if (status.programming_active === true) return { kind: "active", status };

  const phase = status.transaction_phase;
  const request = status.transaction_request;
  const id = typeof status.transaction_id === "string" && ID.test(status.transaction_id)
    ? status.transaction_id.toLowerCase() : null;
  if (phase === "exhausted" && (!requested || id === transactionId)) return { kind: "exhausted", status };

  if (requested) {
    if (baseline && rcpTransactionFingerprint(status) === baseline) return { kind: "waiting", status };
    if (!transactionId || id !== transactionId.toLowerCase() || request !== "explicit") return { kind: "waiting", status };
    if (phase !== "complete") return { kind: "waiting", status };
    const identityMatches = status.available === true && status.identity_source === "cached" && status.probe === "not_run" &&
      typeof status.version === "string" && status.version.includes(target?.version || "") && status.baud === target?.baud &&
      status.transaction_observed_version === status.version && status.transaction_observed_baud === status.baud;
    return identityMatches ? { kind: "ready", status } : { kind: "waiting", status };
  }

  if (request === "explicit" && (phase === "pending" || ACTIVE_PHASES.has(phase))) return { kind: "waiting", status };
  if (status.available === true && status.identity_source === "cached" && status.probe === "not_run" &&
      typeof status.version === "string" && Number.isSafeInteger(status.baud)) return { kind: "ready", status };
  if (request === "automatic" && phase === "exhausted") return { kind: "exhausted", status };
  return { kind: "waiting", status };
}

export async function monitorRcpReadiness({ readStatus, requested = false, target = null, transactionId = null, baseline = null,
  timeoutMs = RCP_MONITOR_TIMEOUT_MS, intervalMs = RCP_MONITOR_INTERVAL_MS, now = () => Date.now(),
  sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms)), onState = () => {}, onError = () => {} }) {
  const deadline = now() + timeoutMs;
  let previousKind = "";
  while (now() < deadline) {
    try {
      const status = await readStatus();
      const state = classifyRcpReadiness(status, { requested, target, transactionId, baseline });
      if (state.kind !== previousKind) onState(state);
      previousKind = state.kind;
      if (state.kind === "ready" || state.kind === "exhausted") return state;
    } catch (error) {
      const code = typeof error?.code === "string" && /^[A-Za-z0-9_.-]{1,64}$/.test(error.code) ? error.code : "STATUS_UNAVAILABLE";
      if (code !== previousKind) onError(code);
      previousKind = code;
    }
    const remaining = deadline - now();
    if (remaining > 0) await sleep(Math.min(intervalMs, remaining));
  }
  return { kind: "unconfirmed" };
}
