const ACTIVE_PHASES = new Set(["attempted", "transfer-complete", "verification-pending"]);
const ID = /^[0-9a-f]{64}$/i;

export function spinelIdentityMatches(raw, expectedIdentifier) {
  if (typeof raw !== "string" || typeof expectedIdentifier !== "string" || expectedIdentifier.length === 0) return false;
  const match = /^([A-Za-z0-9_./+-]+)[ \t]*;[ \t]*([^;\r\n]+?)[ \t]*;[ \t]*([^;\r\n]+?)[ \t]*$/.exec(raw);
  if (!match || match[1] !== expectedIdentifier || match[2].trim().length === 0 || match[3].trim().length === 0) return false;
  return /^[\x20-\x7e]+$/.test(match[2]) && /^[\x20-\x7e]+$/.test(match[3]);
}

export function rcpTransactionFingerprint(status) {
  if (!status || typeof status !== "object") return "unavailable";
  return [status.transaction_available === true ? "yes" : "no", status.transaction_id || "", status.transaction_request || "",
    status.transaction_phase || "", status.transaction_attempts ?? "", status.transaction_last_error ?? "",
    status.transaction_observed_version || "", status.transaction_observed_baud ?? ""].join("|");
}

export const RCP_MONITOR_INTERVAL_MS = 2000;
// Stop waiting after five minutes while leaving the outcome explicitly
// unconfirmed; the firmware manager retains responsibility for its own
// bounded transfer, retry, and recovery policy.
export const RCP_MONITOR_TIMEOUT_MS = 300 * 1000;

export function formatCachedRcpIdentity(status) {
  if (status?.available !== true) return "unavailable";
  // Spinel NCP_VERSION is "identifier; platform; build". Keep the user-facing
  // diagnostic to the identifier and baud; platform/build metadata is not
  // needed to diagnose readiness and may contain unrelated build details.
  const version = typeof status.version === "string" ? status.version.split(";", 1)[0].trim() : "";
  const safeVersion = /^[A-Za-z0-9_./+-]{1,64}$/.test(version) ? version : "unknown";
  const baud = Number.isSafeInteger(status.baud) ? status.baud : "unknown";
  return `${safeVersion}@${baud}`;
}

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
    // The package's firmware_version is a human-readable version (for example,
    // "2.4.4"). The USB status also carries the exact identifier compiled
    // into this device's embedded bundle. Verify against that value and tie it
    // to the same bundle hash returned for the correlated transaction.
    const expectedIdentifier = status.target_version;
    const targetBaud = status.target_baud;
    const targetId = typeof status.target_id === "string" && ID.test(status.target_id)
      ? status.target_id.toLowerCase() : null;
    const packageIdentifier = typeof target?.version === "string" && target.version.includes("/") &&
      /^[A-Za-z0-9_./+-]{1,64}$/.test(target.version) ? target.version : null;
    const identityMatches = status.available === true && status.identity_source === "cached" && status.probe === "not_run" &&
      typeof expectedIdentifier === "string" && (packageIdentifier === null || packageIdentifier === expectedIdentifier) &&
      targetId === id && Number.isSafeInteger(targetBaud) && targetBaud === target?.baud &&
      typeof status.version === "string" && spinelIdentityMatches(status.version, expectedIdentifier) && status.baud === targetBaud &&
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
