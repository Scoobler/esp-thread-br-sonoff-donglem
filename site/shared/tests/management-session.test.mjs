import assert from "node:assert/strict";
import test from "node:test";
import { ensureManagementSession } from "../management-session.mjs";
import { discoverManagement, readBackupAvailability, resolveInstallationGate } from "../../flasher/installation-flow.mjs";

const identity = { product: "sonoff-dongle-m", chip: "esp32s3", firmware_version: "v3.0.0-dev-stage8-restorefix" };
const capable = { capabilities: true, backup: true, settings_read: true };
function fixture({ connected = true, cached = true, identityValue = identity } = {}) {
  const calls = [];
  const manager = { selectedPort: "USB-A", transport: { state: connected ? "NEGOTIATED_SESSION" : "DISCONNECTED" }, starts: 0,
    async start() { this.starts++; this.transport.state = "NEGOTIATED_SESSION"; } };
  let capabilities = cached ? capable : null;
  let device = cached ? identityValue : null;
  const request = async (method) => { calls.push(method); if (method === "device.get_info") return identityValue; if (method === "capabilities.get") return capable; if (method === "backup.get_availability") throw Object.assign(Error("not implemented"), { code: "UNSUPPORTED_OPERATION" }); if (method === "backup.create") return { format: "dongle-m-backup", version: 1 }; throw Error(`unexpected ${method}`); };
  return { manager, calls, request, get capabilities() { return capabilities; }, get identity() { return device; }, setCapabilities(value) { capabilities = value; }, setIdentity(value) { device = value; } };
}
async function ensure(f) {
  return ensureManagementSession({ manager: f.manager, request: f.request,
    getCapabilities: () => f.capabilities, setCapabilities: (v) => f.setCapabilities(v),
    getIdentity: () => f.identity, setIdentity: (v) => f.setIdentity(v) });
}

test("already-connected Settings session is reused for capability discovery and optional pre-install backup", async () => {
  const f = fixture({ connected: true, cached: false });
  const discovery = await discoverManagement(async () => { await ensure(f); return f.capabilities; });
  assert.equal(discovery.state, "compatible");
  assert.equal(f.manager.starts, 0, "must not negotiate a duplicate session");
  const availability = await readBackupAvailability(f.request, discovery.backupAvailable);
  assert.equal(availability.legacyFallback, true);
  assert.equal(availability.sections.wifi.available, null);
  let backup;
  const gate = await resolveInstallationGate({ discovery, choose: async () => "backup", createBackup: async () => { backup = await f.request("backup.create"); return backup; } });
  assert.equal(gate.proceed, true);
  assert.equal(gate.backup, backup);
  assert.deepEqual(f.calls, ["device.get_info", "capabilities.get", "backup.get_availability", "backup.create"]);
  assert.equal(f.manager.starts, 0);
});

test("post-install automatic reconnect rehydrates the session cache before the next install request", async () => {
  const f = fixture({ connected: true, cached: false });
  await ensure(f);
  assert.equal(f.manager.starts, 0);
  assert.equal(f.capabilities.backup, true);
  const second = await discoverManagement(async () => { await ensure(f); return f.capabilities; });
  assert.equal(second.state, "compatible");
  assert.equal(f.calls.filter((method) => method === "capabilities.get").length, 1);
  assert.equal(f.manager.starts, 0);
});

test("disconnected Flash tab opens one session, while a changed reused identity is rejected", async () => {
  const disconnected = fixture({ connected: false, cached: false });
  await ensure(disconnected);
  assert.equal(disconnected.manager.starts, 1);
  assert.deepEqual(disconnected.calls, ["device.get_info", "capabilities.get"]);

  const changed = fixture({ connected: true, cached: false, identityValue: { ...identity, product: "other-device" } });
  changed.setIdentity(identity);
  await assert.rejects(ensure(changed), (error) => error.code === "DEVICE_IDENTITY_CHANGED");
  assert.equal(changed.manager.starts, 0);
  assert.deepEqual(changed.calls, ["device.get_info"]);
});

test("confirmed unsupported firmware, connection failure and older availability RPC remain distinct", async () => {
  assert.equal((await discoverManagement(async () => ({ capabilities: false, backup: false }))).state, "unsupported");
  assert.equal((await discoverManagement(async () => { throw Object.assign(Error("USB open failed"), { code: "PORT_OPEN_FAILED" }); })).state, "unavailable");
  await assert.rejects(readBackupAvailability(async () => { throw Object.assign(Error("unsupported"), { code: "UNSUPPORTED_OPERATION" }); }, false), /unsupported/);
  const fallback = await readBackupAvailability(async () => { throw Object.assign(Error("unsupported"), { code: "UNSUPPORTED_OPERATION" }); }, true);
  assert.equal(fallback.legacyFallback, true);
});
