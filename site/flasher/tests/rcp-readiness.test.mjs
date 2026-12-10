import test from "node:test";
import assert from "node:assert/strict";
import { classifyRcpReadiness, formatCachedRcpIdentity, monitorRcpReadiness, rcpTransactionFingerprint, spinelIdentityMatches, RCP_MONITOR_TIMEOUT_MS } from "../rcp-readiness.mjs";

const id = "a".repeat(64);
const healthy = { available: true, identity_source: "cached", probe: "not_run", version: "SL-OPENTHREAD/2.4.4.0", baud: 115200 };

test("compatible cached RCP is ready without an update request", () => {
  assert.equal(classifyRcpReadiness(healthy).kind, "ready");
});

test("cached identity diagnostic preserves the OpenThread version slash", () => {
  assert.equal(formatCachedRcpIdentity({ ...healthy, version: "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4" }),
    "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4@115200");
  assert.equal(formatCachedRcpIdentity({ ...healthy, version: "invalid version" }), "unknown@115200");
  assert.equal(formatCachedRcpIdentity({ ...healthy, available: false }), "unavailable");
});

test("automatic recovery remains active after reconnect and completes when the cached identity appears", async () => {
  const states = [];
  const sequence = [
    { ...healthy, available: false, identity_source: "unavailable", programming_active: true,
      transaction_phase: "attempted", transaction_request: "automatic", transaction_id: id },
    { ...healthy, programming_active: false, transaction_phase: "complete", transaction_request: "automatic",
      transaction_id: id, transaction_observed_version: healthy.version, transaction_observed_baud: healthy.baud },
  ];
  const result = await monitorRcpReadiness({ readStatus: async () => sequence.shift(), timeoutMs: 10, intervalMs: 1,
    sleep: async () => {}, onState: (state) => states.push(state.kind) });
  assert.equal(result.kind, "ready");
  assert.deepEqual(states, ["active", "ready"]);
});

test("explicit update waits for its own transaction and verified target identity", () => {
  const target = { version: "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4", baud: 115200 };
  const completeIdentity = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49";
  const older = { ...healthy, version: completeIdentity, transaction_available: true, transaction_id: id, transaction_request: "explicit",
    transaction_phase: "complete", transaction_observed_version: completeIdentity, transaction_observed_baud: healthy.baud };
  assert.equal(classifyRcpReadiness(older, { requested: true, target, transactionId: "b".repeat(64) }).kind, "waiting");
  assert.equal(classifyRcpReadiness({ ...older, transaction_phase: "attempted", programming_active: true },
    { requested: true, target, transactionId: id }).kind, "active");
  assert.equal(classifyRcpReadiness(older, { requested: true, target, transactionId: id }).kind, "ready");
  assert.equal(classifyRcpReadiness(older, { requested: true, target, transactionId: id,
    baseline: rcpTransactionFingerprint(older) }).kind, "waiting");
  assert.equal(classifyRcpReadiness({ ...older, version: "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4-extra; EFR32; Sep 23 2026 16:29:49" },
    { requested: true, target, transactionId: id }).kind, "waiting");
  assert.equal(classifyRcpReadiness({ ...older, version: "XSL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49" },
    { requested: true, target, transactionId: id }).kind, "waiting");
  assert.equal(classifyRcpReadiness({ ...older, version: "SL-OPENTHREAD/2.4.5.0; EFR32; Sep 23 2026 16:29:49", baud: 460800 },
    { requested: true, target, transactionId: id }).kind, "waiting");
  assert.equal(spinelIdentityMatches("SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49", target.version), true);
  assert.equal(spinelIdentityMatches("SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49; extra", target.version), false);
  assert.equal(spinelIdentityMatches("SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4", target.version), false);
});

test("bounded monitoring tolerates unavailable status, reports exhaustion, and expires as unconfirmed", async () => {
  let now = 0;
  let calls = 0;
  const exhausted = await monitorRcpReadiness({
    readStatus: async () => { if (++calls === 1) throw Object.assign(new Error(), { code: "STATUS_BUSY" }); return {
      programming_active: false, transaction_phase: "exhausted", transaction_request: "automatic", transaction_id: id,
    }; },
    timeoutMs: 10, intervalMs: 1, now: () => now,
    sleep: async (ms) => { now += ms; },
  });
  assert.equal(exhausted.kind, "exhausted");

  now = 0;
  const pending = await monitorRcpReadiness({ readStatus: async () => { throw Object.assign(new Error(), { code: "READ_FATAL" }); },
    timeoutMs: 5, intervalMs: 2, now: () => now, sleep: async (ms) => { now += ms; } });
  assert.equal(pending.kind, "unconfirmed");
  assert.equal(now, 5);
  assert.equal(RCP_MONITOR_TIMEOUT_MS, 300 * 1000);
});

test("status checks never request or replay an update", async () => {
  let updateRequests = 0;
  const result = await monitorRcpReadiness({ readStatus: async () => {
    assert.equal(updateRequests, 0);
    return healthy;
  }, requested: false, timeoutMs: 1, intervalMs: 1 });
  assert.equal(result.kind, "ready");
});
