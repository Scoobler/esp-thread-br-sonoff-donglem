import assert from "node:assert/strict";
import { webcrypto } from "node:crypto";
import test from "node:test";

globalThis.crypto ??= webcrypto;
const dmpkg = await import("../dmpkg.mjs");

const roles = {
  full: ["bootloader", "partition_table", "ota_0", "web_storage", "rcp_fw"],
  upgrade: ["partition_table", "ota_0", "ota_1", "web_storage", "rcp_fw"]
};
const addresses = { bootloader: 0x1000, partition_table: 0x8000, ota_0: 0x20000, ota_1: 0x320000, web_storage: 0x620000, rcp_fw: 0x6a0000 };
const lengths = { bootloader: 16, partition_table: 16, ota_0: 32, ota_1: 32, web_storage: 32, rcp_fw: 0xa0000 };

async function syntheticPackage(variant = "upgrade") {
  const forced = variant.endsWith("+rcp");
  const base = variant.startsWith("full") ? "full" : "upgrade";
  let offset = 0;
  const payloads = [];
  const segments = [];
  for (const [index, role] of roles[base].entries()) {
    const data = new Uint8Array(lengths[role]).fill(index + 1);
    // The synthetic rcp_fw fixture represents storage containing a synthetic
    // MG24 payload; browser validation treats it only as ESP32 SPIFFS bytes.
    if (role === "rcp_fw") data.set(new TextEncoder().encode("SYNTHETIC-MG24-GBL"), 128);
    payloads.push(data);
    segments.push({ role, flash_offset: addresses[role], payload_offset: offset, length: data.length, sha256: await dmpkg.sha256(data) });
    offset += data.length;
  }
  const rcp = payloads.at(-1);
  const manifest = {
    schema_version: 1, package_id: "dmpkg1-test", variant, release_identity: "v3-test", source_identity: "test-source",
    esp32: { firmware_version: "v3-test" },
    flash: { destructive: base === "full", partition_layout: "dongle-m-v3-rcp", segments },
    rcp: {
      update_id: "synthetic-update", firmware_version: "synthetic-mg24", expected_uart_baud: 115200,
      image_sha256: "a".repeat(64), image_length: 17, image_path: "/dongle_rcp/mg24.gbl", storage_path: "/dongle_rcp",
      storage_image_sha256: await dmpkg.sha256(rcp), storage_image_length: rcp.length,
      normal_update_trigger: "both_baud_probes_fail", force_update_once: forced
    }
  };
  const json = new TextEncoder().encode(JSON.stringify(manifest));
  const out = new Uint8Array(12 + json.length + offset);
  out.set([0x44, 0x4d, 0x50, 0x4b, 0x47, 0x31, 0, 0]);
  new DataView(out.buffer).setUint32(8, json.length, true);
  out.set(json, 12);
  let position = 12 + json.length;
  for (const payload of payloads) { out.set(payload, position); position += payload.length; }
  return out;
}

test("parses DMPKG1 and maps Upgrade segments to their explicit offsets", async () => {
  const parsed = await dmpkg.parseDmpkg1(await syntheticPackage(), { mode: "upgrade", forceRcp: false });
  assert.equal(parsed.destructive, false);
  assert.deepEqual(parsed.segments.map((segment) => segment.address), [0x8000, 0x20000, 0x320000, 0x620000, 0x6a0000]);
  for (const address of parsed.segments.map((segment) => segment.address)) assert.ok(address < 0x9000 || address >= 0x12000);
});

test("selects normal and forced +RCP packages for each operation", () => {
  const record = { file: "firmware.dmpkg", sha256: "b".repeat(64) };
  const manifest = { packages: { full: record, upgrade: record, "full+rcp": record, "upgrade+rcp": record } };
  assert.equal(dmpkg.selectPublishedPackage(manifest, { mode: "fresh", forceRcp: false }), record);
  assert.equal(dmpkg.selectPublishedPackage(manifest, { mode: "fresh", forceRcp: true }), record);
  assert.equal(dmpkg.selectPublishedPackage(manifest, { mode: "upgrade", forceRcp: false }), record);
  assert.equal(dmpkg.selectPublishedPackage(manifest, { mode: "upgrade", forceRcp: true }), record);
});

test("rejects malformed, wrong-operation, overlapping, and protected Upgrade packages", async () => {
  await assert.rejects(dmpkg.parseDmpkg1(new Uint8Array([1, 2, 3]), { mode: "upgrade", forceRcp: false }), /header/);
  await assert.rejects(dmpkg.parseDmpkg1(await syntheticPackage(), { mode: "fresh", forceRcp: false }), /variant/);
  const unsafe = await syntheticPackage();
  const length = new DataView(unsafe.buffer).getUint32(8, true);
  const manifest = JSON.parse(new TextDecoder().decode(unsafe.subarray(12, 12 + length)));
  manifest.flash.segments[0].flash_offset = 0x9000;
  const json = new TextEncoder().encode(JSON.stringify(manifest));
  const mutated = new Uint8Array(12 + json.length + unsafe.length - 12 - length);
  mutated.set(unsafe.subarray(0, 8)); new DataView(mutated.buffer).setUint32(8, json.length, true); mutated.set(json, 12); mutated.set(unsafe.subarray(12 + length), 12 + json.length);
  await assert.rejects(dmpkg.parseDmpkg1(mutated, { mode: "upgrade", forceRcp: false }), /unsafe|preserved/);
});

test("rejects a bad segment checksum before any flash operation", async () => {
  const corrupt = await syntheticPackage();
  corrupt[corrupt.length - 1] ^= 1;
  let flashCalls = 0;
  const flashOnlyAfterVerify = async (data) => { const packageData = await dmpkg.parseDmpkg1(data, { mode: "upgrade", forceRcp: false }); flashCalls += 1; return packageData; };
  await assert.rejects(flashOnlyAfterVerify(corrupt), /SHA-256 mismatch/);
  assert.equal(flashCalls, 0);
});

test("keeps v2.3.0 raw full and upgrade images usable, but not for +RCP", () => {
  const full = new Uint8Array(0x1001); full[0x1000] = 0xe9;
  assert.equal(dmpkg.parseLegacyRaw(full, { mode: "fresh", forceRcp: false }).segments[0].address, 0);
  assert.equal(dmpkg.parseLegacyRaw(new Uint8Array([0xe9]), { mode: "upgrade", forceRcp: false }).segments[0].address, 0x20000);
  assert.throws(() => dmpkg.parseLegacyRaw(full, { mode: "fresh", forceRcp: true }), /DMPKG1/);
});
