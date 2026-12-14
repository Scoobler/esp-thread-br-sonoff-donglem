import test from "node:test";
import assert from "node:assert/strict";
import { classifyRcpReadiness, formatCachedRcpIdentity, monitorRcpReadiness, rcpTransactionFingerprint, spinelIdentityMatches, RCP_MONITOR_TIMEOUT_MS } from "../rcp-readiness.mjs";
import { FlasherUiState, postInstallState } from "../flasher-ui-state.mjs";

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
    target_version: target.version, target_baud: target.baud, target_id: id,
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

const productionIdentity = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4; EFR32; Sep 23 2026 16:29:49";
const embeddedIdentifier = "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4";
const embeddedId = "d134ae0b0d3082598cb89434212ec40043c37ab338e8ac5fefa48cfe672a2a5f";

// Field names and types mirror dongle_m_settings_add_rcp_status(). Round-trip
// through JSON as the USB RPC decoder does before the browser sees the object.
function usbStatus(overrides = {}) {
  return JSON.parse(JSON.stringify({
    available: true,
    identity_source: "cached",
    probe: "not_run",
    version: productionIdentity,
    baud: 115200,
    target_version: embeddedIdentifier,
    target_baud: 115200,
    target_id: embeddedId,
    programming_active: false,
    transaction_available: true,
    transaction_phase: "complete",
    transaction_request: "explicit",
    transaction_id: embeddedId,
    transaction_attempts: 1,
    transaction_last_error: 0,
    transaction_observed_baud: 115200,
    transaction_observed_version: productionIdentity,
    ...overrides,
  }));
}

test("production USB status completes explicit update and enables normal terminal settings", async () => {
  const status = usbStatus();
  const result = await monitorRcpReadiness({ readStatus: async () => status, requested: true,
    target: { version: "2.4.4", baud: 115200 }, transactionId: embeddedId,
    timeoutMs: 5, intervalMs: 1 });
  assert.equal(formatCachedRcpIdentity(status), `${embeddedIdentifier}@115200`);
  assert.equal(JSON.stringify(status).includes("Sep 23 2026"), true);
  assert.equal(formatCachedRcpIdentity(status).includes("EFR32"), false);
  assert.equal(result.kind, "ready");
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: true,
    rcpVerified: true, radioState: "ready" }), "complete");
  const ui = new FlasherUiState();
  ui.setConnection({ transport: {} });
  assert.equal(ui.beginOperation("install"), true);
  assert.equal(ui.canUseSettings(), false);
  assert.equal(ui.endOperation("install"), true);
  assert.equal(ui.canUseSettings(), true);
});

test("explicit completion follows parameterized firmware-reported targets", async (t) => {
  for (const target of [
    { identifier: "SL-OPENTHREAD/2.4.4.0_GitHub-7074a43e4", baud: 115200, id: embeddedId },
    { identifier: "SL-OPENTHREAD/9.8.7.6_CustomBuild", baud: 460800, id: "c".repeat(64) },
  ]) await t.test(target.identifier, async () => {
    const raw = `${target.identifier}; EFR32; Future build metadata`;
    const status = usbStatus({ version: raw, baud: target.baud, target_version: target.identifier,
      target_baud: target.baud, target_id: target.id, transaction_id: target.id,
      transaction_observed_version: raw, transaction_observed_baud: target.baud });
    const outcome = await monitorRcpReadiness({ readStatus: async () => status, requested: true,
      target: { version: "future-package-label", baud: target.baud }, transactionId: target.id,
      timeoutMs: 1000, intervalMs: 1 });
    assert.equal(outcome.kind, "ready");
    assert.equal(outcome.status.version, raw);
  });
});

test("compatible retained RCP identity is diagnostic without an update transaction", async () => {
  const retained = usbStatus({ available: true, version: "SL-OPENTHREAD/2.4.5.0; EFR32; Jul 11 2026 10:00:00",
    baud: 460800, programming_active: false, transaction_phase: "complete", transaction_request: "automatic",
    transaction_observed_version: "SL-OPENTHREAD/2.4.5.0; EFR32; Jul 11 2026 10:00:00", transaction_observed_baud: 460800 });
  assert.equal(formatCachedRcpIdentity(retained), "SL-OPENTHREAD/2.4.5.0@460800");
  const result = await monitorRcpReadiness({ readStatus: async () => retained, timeoutMs: 5, intervalMs: 1 });
  assert.equal(result.kind, "ready");
});

test("automatic recovery completes through the production monitor with the verified identity", async () => {
  const states = [];
  const sequence = [
    usbStatus({ available: false, identity_source: "unavailable", programming_active: true,
      transaction_phase: "attempted", transaction_request: "automatic", transaction_observed_version: "", transaction_observed_baud: 0 }),
    usbStatus({ transaction_request: "automatic" }),
  ];
  const result = await monitorRcpReadiness({ readStatus: async () => sequence.shift(), timeoutMs: 1000, intervalMs: 1,
    onState: (state) => states.push(state.kind) });
  assert.equal(result.kind, "ready");
  assert.deepEqual(states, ["active", "ready"]);
});

test("strict target, baud, identity shape and transaction correlation reject misleading completion", async () => {
  const options = { requested: true, target: { version: "2.4.4", baud: 115200 }, transactionId: embeddedId };
  for (const status of [
    usbStatus({ version: "SL-OPENTHREAD/2.4.5.0; EFR32; Jul 11 2026 10:00:00",
      transaction_observed_version: "SL-OPENTHREAD/2.4.5.0; EFR32; Jul 11 2026 10:00:00" }),
    usbStatus({ baud: 460800, transaction_observed_baud: 460800 }),
    usbStatus({ version: `X${productionIdentity}`, transaction_observed_version: `X${productionIdentity}` }),
    usbStatus({ target_id: "b".repeat(64) }),
    usbStatus({ transaction_id: "b".repeat(64) }),
    usbStatus({ transaction_observed_version: embeddedIdentifier }),
  ]) assert.equal(classifyRcpReadiness(status, options).kind, "waiting");
  assert.equal(classifyRcpReadiness(usbStatus({ transaction_phase: "complete", transaction_request: "explicit" }),
    { ...options, transactionId: "b".repeat(64) }).kind, "waiting");
});

test("monitor timeout is unconfirmed and status-only recheck never replays update", async () => {
  let now = 0;
  let updateRequests = 0;
  const result = await monitorRcpReadiness({ readStatus: async () => {
    assert.equal(updateRequests, 0);
    return usbStatus({ transaction_phase: "attempted", programming_active: true });
  }, requested: true, target: { version: "2.4.4", baud: 115200 }, transactionId: embeddedId,
  timeoutMs: 7, intervalMs: 3, now: () => now, sleep: async (ms) => { now += ms; } });
  assert.equal(result.kind, "unconfirmed");
  assert.equal(now, 7);
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: true,
    rcpVerified: false, radioState: "unconfirmed" }), "rcp-unconfirmed");
  assert.equal(updateRequests, 0);
  assert.equal(RCP_MONITOR_TIMEOUT_MS, 300000);
});
