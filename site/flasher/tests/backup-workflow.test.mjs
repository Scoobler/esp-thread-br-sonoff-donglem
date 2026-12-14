import assert from "node:assert/strict";
import test from "node:test";
import { CRC32 } from "../../shared/dongle-usb-protocol.mjs";
import {
  availableBackupSections, backupDialogState, buildRestorePayload, clearBackupSecrets,
  createBackup, parseBackupText, unlockBackup,
} from "../backup-workflow.mjs";

const all = { device: true, advanced_thread: true, wifi: true, active_thread_dataset: true };

test("backup dialog validation requires a matching password only for selected sensitive sections", () => {
  assert.deepEqual(backupDialogState(all, true, "pw", "pw", false), {
    selected: true, sensitive: true, showEncryption: true, showPasswords: true,
    showPlainWarning: false, canCreate: true,
  });
  assert.equal(backupDialogState({ device: true }, true, "", "", false).canCreate, true);
  assert.equal(backupDialogState({ wifi: true }, true, "pw", "different", true).canCreate, false);
  assert.equal(backupDialogState({ wifi: true }, false, "", "", false).canCreate, false);
  assert.equal(backupDialogState({ wifi: true }, false, "", "", true).canCreate, true);
  assert.equal(backupDialogState({}, true, "pw", "pw", true).canCreate, false);
});

test("backup reads only selected sections and encrypts locally before returning the v1 document", async () => {
  const raw = new TextEncoder().encode(JSON.stringify({ format: "dongle-m-backup", version: 1, sections: {
    device: { included: true }, advanced_thread: { included: false },
    wifi: { included: true, ssid: "mesh", password: "wifi" },
    active_thread_dataset: { included: true, tlvs: "abcd" },
  } }));
  const requested = [];
  const rpc = async (operation, payload) => {
    if (operation === "backup.begin") {
      requested.push(payload.sections);
      return { total_bytes: raw.length, chunk_bytes: 512, crc32: CRC32(raw) };
    }
    if (operation === "backup.read") {
      const data = raw.slice(payload.offset, payload.offset + payload.length);
      return { offset: payload.offset, sequence: payload.sequence, length: data.length,
        crc32: CRC32(data), data_hex: [...data].map(x => x.toString(16).padStart(2, "0")).join("") };
    }
    throw new Error(`unexpected ${operation}`);
  };
  const crypto = { async encryptCredentials(value, password) {
    assert.equal(password, "secret");
    assert.deepEqual(value, { wifi: { ssid: "mesh", password: "wifi" }, dataset: "abcd" });
    return { algorithm: "test" };
  } };
  const sections = { device: true, advanced_thread: false, wifi: true, active_thread_dataset: true };
  const result = await createBackup(rpc, sections, {
    encrypt: true, password: "secret", passwordConfirmation: "secret", crypto,
  });
  assert.deepEqual(requested, [sections]);
  assert.deepEqual(result.encrypted_credentials, { algorithm: "test" });
  assert.deepEqual(result.sections.wifi, { included: true });
  assert.deepEqual(result.sections.active_thread_dataset, { included: true });
});

test("backup parsing accepts onboard v1 formats and rejects malformed or oversized input", () => {
  assert.equal(parseBackupText(JSON.stringify({ format: "dongle-m-backup", version: 1, sections: {} })).format, "dongle-m-backup");
  assert.equal(parseBackupText(JSON.stringify({ format: "esp-br-backup", version: 1, device: {} })).format, "esp-br-backup");
  assert.throws(() => parseBackupText("{}"), /not supported/);
  assert.throws(() => parseBackupText("x".repeat(20), 10), /smaller than 1 MiB/);
});

test("a cancelled backup aborts the staged device transfer before another chunk is read", async () => {
  const controller = new AbortController();
  controller.abort();
  const calls = [];
  const rpc = async (operation) => {
    calls.push(operation);
    if (operation === "backup.begin") return { total_bytes: 1, chunk_bytes: 1, crc32: 0 };
    if (operation === "backup.abort") return {};
    throw new Error(`unexpected ${operation}`);
  };
  await assert.rejects(createBackup(rpc, { device: true }, { signal: controller.signal }), { name: "AbortError" });
  assert.deepEqual(calls, ["backup.begin", "backup.abort"]);
});

test("unlock maps encrypted sections, exposes only available sections and clears secret fields", async () => {
  const backup = { format: "dongle-m-backup", version: 1, sections: { device: { hostname: "br" }, wifi: {}, active_thread_dataset: {} }, encrypted_credentials: { test: true } };
  const opened = await unlockBackup(backup, "pw", { async decryptCredentials(_blob, password) {
    assert.equal(password, "pw");
    return { wifi: { ssid: "mesh", password: "wifi" }, dataset: "abcd" };
  } });
  assert.deepEqual(availableBackupSections(opened), { device: true, advanced_thread: false, wifi: true, active_thread_dataset: true });
  const payload = buildRestorePayload(opened, { device: false, advanced_thread: false, wifi: true, active_thread_dataset: false });
  assert.deepEqual(payload.restore, { device: false, settings: false, wifi: true, dataset: false });
  assert.equal(opened.sections.wifi.password, "wifi");
  clearBackupSecrets(opened);
  assert.equal(opened.sections.wifi.password, "");
  assert.equal(opened.sections.active_thread_dataset.tlvs, "");
});
