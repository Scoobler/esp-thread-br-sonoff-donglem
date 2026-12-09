import assert from "node:assert/strict";
import test from "node:test";
import {
  reconnectAfterRestart, restartAndReconnect, settingsResultRequiresRestart, wifiResultRequiresRestart,
} from "../restart-workflow.mjs";

const identity = { product: "Sonoff Dongle-M", chip: "ESP32", firmware_version: "v3.0.0-test" };

test("restart decisions follow only successful explicit result requirements", () => {
  assert.equal(settingsResultRequiresRestart({ "device.netmode": "restart_required" }), true);
  assert.equal(settingsResultRequiresRestart({ "trel.enabled": "applied" }), false);
  assert.equal(settingsResultRequiresRestart({}), false);
  assert.equal(wifiResultRequiresRestart({ restart_required: true }), true);
  assert.equal(wifiResultRequiresRestart({ restart_required: false }), false);
});

test("confirmed restart closes one session, reconnects the same identity, refreshes and verifies", async () => {
  const calls = [];
  let currentIdentity = identity;
  const result = await restartAndReconnect({
    requestRestart: async () => { calls.push("restart"); return { restart_after_close: true }; },
    closeSession: async (reason) => calls.push(`close:${reason}`),
    ensureSession: async () => { calls.push("connect"); currentIdentity = { ...identity }; },
    getPort: () => "port-a", getIdentity: () => currentIdentity,
    loadSettings: async () => { calls.push("refresh"); return { device: { netmode: "wifi" } }; },
    verifySettings: async (settings) => { calls.push("verify"); return settings.device.netmode === "wifi"; },
    onProgress: (phase) => calls.push(`progress:${phase}`),
  });
  assert.deepEqual(calls, [
    "progress:restarting", "restart", "progress:restart_confirmed", "close:SETTINGS_RESTART",
    "progress:reconnecting", "connect", "progress:verifying", "refresh", "verify", "progress:complete",
  ]);
  assert.equal(result.settings.device.netmode, "wifi");
});

test("unconfirmed restart never closes or reconnects and reports the already saved write", async () => {
  let closed = false;
  await assert.rejects(restartAndReconnect({
    requestRestart: async () => ({ restart_after_close: false }),
    closeSession: async () => { closed = true; }, ensureSession: async () => {},
    getPort: () => "port-a", getIdentity: () => identity, loadSettings: async () => ({}),
  }), (error) => error.code === "RESTART_UNCONFIRMED" && error.settingsSaved && !error.restartConfirmed);
  assert.equal(closed, false);
});

test("reconnect identity mismatch preserves saved state and refuses verification", async () => {
  await assert.rejects(reconnectAfterRestart({
    closeSession: async () => {}, ensureSession: async () => {},
    getPort: () => "port-a", getIdentity: (() => { let count = 0; return () => ++count === 1 ? identity : { ...identity, chip: "other" }; })(),
    loadSettings: async () => { throw new Error("must not read different device"); },
  }), (error) => error.code === "DEVICE_IDENTITY_CHANGED" && error.settingsSaved && error.restartConfirmed);
});

test("reconnect failures do not replay the saved settings operation", async () => {
  let requests = 0;
  await assert.rejects(restartAndReconnect({
    requestRestart: async () => { requests++; return { restart_after_close: true }; },
    closeSession: async () => {}, ensureSession: async () => { throw Object.assign(Error("offline"), { code: "CONNECTION_TIMEOUT" }); },
    getPort: () => "port-a", getIdentity: () => identity, loadSettings: async () => ({}),
  }), (error) => error.code === "CONNECTION_TIMEOUT" && error.settingsSaved && error.restartConfirmed);
  assert.equal(requests, 1);
});
