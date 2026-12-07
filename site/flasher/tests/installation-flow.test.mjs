import assert from "node:assert/strict";
import test from "node:test";
import { discoverManagement, resolveInstallationGate } from "../installation-flow.mjs";

test("classifies compatible and confirmed unsupported capability responses", async () => {
  assert.equal((await discoverManagement(async () => ({ capabilities: true, backup: true }))).state, "compatible");
  assert.equal((await discoverManagement(async () => ({ capabilities: false, backup: false }))).state, "unsupported");
  assert.equal((await discoverManagement(async () => { throw Object.assign(Error("unsupported"), { code: "UNSUPPORTED_OPERATION" }); })).state, "unsupported");
});

test("connection and capability failures remain unavailable, not incompatible", async () => {
  const result = await discoverManagement(async () => { throw Object.assign(Error("port open failed"), { code: "PORT_OPEN_FAILED" }); });
  assert.equal(result.state, "unavailable");
  assert.equal(result.backupAvailable, false);
  const cancelled = await discoverManagement(async () => { throw Object.assign(Error("user cancelled port selection"), { name: "NotFoundError" }); });
  assert.equal(cancelled.state, "unavailable");
  assert.equal(cancelled.cancelled, true);
});

test("compatible installation continues after a verified optional backup", async () => {
  const decisions = ["backup"];
  const result = await resolveInstallationGate({
    discovery: { state: "compatible", backupAvailable: true },
    choose: async () => decisions.shift(),
    createBackup: async () => ({ format: "dongle-m-backup", version: 1 }),
  });
  assert.equal(result.proceed, true);
  assert.equal(result.skippedBackup, false);
  assert.equal(result.backup.format, "dongle-m-backup");
});

test("backup cancellation or failure pauses until retry, explicit skip, or installation cancel", async () => {
  let attempts = 0;
  const decisions = ["backup", "backup"];
  const result = await resolveInstallationGate({
    discovery: { state: "compatible", backupAvailable: true },
    choose: async ({ backupError }) => {
      if (backupError) assert.match(backupError.message, /cancelled/);
      return decisions.shift();
    },
    createBackup: async () => { attempts += 1; if (attempts === 1) throw Error("backup cancelled"); return { version: 1 }; },
  });
  assert.equal(attempts, 2);
  assert.equal(result.proceed, true);
  assert.equal(result.backup.version, 1);

  const skip = await resolveInstallationGate({
    discovery: { state: "compatible", backupAvailable: true },
    choose: async ({ backupError }) => backupError ? "without-backup" : "backup",
    createBackup: async () => { throw Error("transfer failed"); },
  });
  assert.equal(skip.proceed, true);
  assert.equal(skip.skippedBackup, true);
  assert.equal(skip.backup, null);

  const cancel = await resolveInstallationGate({
    discovery: { state: "compatible", backupAvailable: true },
    choose: async ({ backupError }) => backupError ? "cancel" : "backup",
    createBackup: async () => { throw Error("transfer failed"); },
  });
  assert.equal(cancel.proceed, false);
});

test("unsupported and unavailable management require an explicit install choice and offer no backup", async () => {
  for (const state of ["unsupported", "unavailable"]) {
    let prompt = null;
    const result = await resolveInstallationGate({
      discovery: { state, backupAvailable: false },
      choose: async (value) => { prompt = value; return "without-backup"; },
      createBackup: async () => { throw Error("must not run"); },
    });
    assert.equal(prompt.backupAvailable, false);
    assert.equal(result.proceed, true);
    assert.equal(result.skippedBackup, true);
  }
});
