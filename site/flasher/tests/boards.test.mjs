import assert from "node:assert/strict";
import { webcrypto } from "node:crypto";
import test from "node:test";

globalThis.crypto ??= webcrypto;
const boards = await import("../boards.mjs");
const dmpkg = await import("../dmpkg.mjs");

function buildValidEspImage(chipId, payload = new Uint8Array([1, 2, 3, 4])) {
  // 24-byte header + 8-byte segment header + payload + padding + 1-byte XOR checksum
  const headerLen = 24;
  const segHeaderLen = 8;
  const rawEnd = headerLen + segHeaderLen + payload.length;
  const padLen = (16 - ((rawEnd + 1) % 16)) % 16;
  const out = new Uint8Array(rawEnd + padLen + 1);
  const view = new DataView(out.buffer);
  out[0] = 0xe9;
  out[1] = 1; // 1 segment
  view.setUint16(12, chipId, true);
  out[23] = 0; // no appended SHA-256
  view.setUint32(headerLen + 4, payload.length, true);
  out.set(payload, headerLen + segHeaderLen);
  let checksum = 0xef;
  for (const byte of payload) checksum ^= byte;
  out[rawEnd + padLen] = checksum;
  return out;
}

function writePartitionEntry(buf, pos, type, offset, size, name) {
  const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
  view.setUint16(pos, 0x50aa, true);
  buf[pos + 2] = type;
  buf[pos + 3] = 0;
  view.setUint32(pos + 4, offset, true);
  view.setUint32(pos + 8, size, true);
  buf.fill(0, pos + 12, pos + 28);
  for (let i = 0; i < name.length; i++) buf[pos + 12 + i] = name.charCodeAt(i);
}

function buildFreshImage(board) {
  const total = 0x620000 + 0x80000;
  const buf = new Uint8Array(total).fill(0xff);
  buf.set(buildValidEspImage(board.chipId), board.bootloaderOffset);
  writePartitionEntry(buf, 0x8000, 0, 0x20000, 0x300000, "ota_0");
  writePartitionEntry(buf, 0x8020, 1, 0x620000, 0x80000, "web_storage");
  buf.set(buildValidEspImage(board.chipId), 0x20000);
  return buf;
}

function buildUpgradeImage(board) {
  const total = 0x600000 + 0x80000;
  const buf = new Uint8Array(total).fill(0xff);
  const app = buildValidEspImage(board.chipId);
  buf.set(app, 0);
  buf.set(app, 0x300000);
  return buf;
}

test("board specs match expected ESP32 and ESP32-S3 chips strictly", () => {
  const dm = boards.BOARD_SPECS["dongle-m"];
  const mp10 = boards.BOARD_SPECS["dongle-mp10"];
  assert.equal(dm.matchesChip("ESP32-D0WDQ6-V3 (revision v3.1)"), true);
  assert.equal(dm.matchesChip("Unknown ESP32 (revision 3)"), true);
  assert.equal(dm.matchesChip("ESP32-S3 (QFN56)"), false);
  assert.equal(mp10.matchesChip("ESP32-S3 (QFN56)"), true);
  assert.equal(mp10.matchesChip("ESP32-D0WDQ6-V3"), false);
});

test("validates Fresh and Upgrade images for Dongle-MP10 and rejects cross-board images", async () => {
  const dm = boards.BOARD_SPECS["dongle-m"];
  const mp10 = boards.BOARD_SPECS["dongle-mp10"];
  const mp10Fresh = buildFreshImage(mp10);
  const mp10Upgrade = buildUpgradeImage(mp10);

  await boards.validateImageForOperation(mp10Fresh, { destructive: true }, mp10);
  await boards.validateImageForOperation(mp10Upgrade, { destructive: false }, mp10);

  await assert.rejects(
    boards.validateImageForOperation(mp10Fresh, { destructive: true }, dm),
    /image header at 0x0|chip ID/
  );
  await assert.rejects(
    boards.validateImageForOperation(mp10Fresh, { destructive: false }, mp10),
    /partition table at 0x8000/
  );
  await assert.rejects(
    boards.validateImageForOperation(mp10Upgrade, { destructive: true }, mp10),
    /partition table/
  );
});

test("selectPublishedPackage resolves multi-board manifests for Dongle-M and Dongle-MP10", () => {
  const manifest = {
    version: "v3.1.0",
    boards: {
      "dongle-m": {
        full: { file: "sonoff-dongle-m-otbr-v3.1.0.bin", sha256: "a".repeat(64) },
        upgrade: { file: "sonoff-dongle-m-otbr-v3.1.0-upgrade.bin", sha256: "b".repeat(64) }
      },
      "dongle-mp10": {
        full: { file: "sonoff-dongle-mp10-otbr-v3.1.0.bin", sha256: "c".repeat(64) },
        upgrade: { file: "sonoff-dongle-mp10-otbr-v3.1.0-upgrade.bin", sha256: "d".repeat(64) }
      }
    }
  };
  assert.equal(
    dmpkg.selectPublishedPackage(manifest, { mode: "fresh", forceRcp: false }, "dongle-mp10").file,
    "sonoff-dongle-mp10-otbr-v3.1.0.bin"
  );
  assert.equal(
    dmpkg.selectPublishedPackage(manifest, { mode: "upgrade", forceRcp: false }, "dongle-m").file,
    "sonoff-dongle-m-otbr-v3.1.0-upgrade.bin"
  );
});

test("esp32s3WatchdogReset writes ESP32-S3 RTC_CNTL WDT registers", async () => {
  const writes = [];
  const loader = {
    async writeReg(addr, value) {
      writes.push([addr, value]);
    }
  };
  await boards.esp32s3WatchdogReset(loader);
  assert.deepEqual(writes, [
    [0x600080b0, 0x50d83aa1],
    [0x6000809c, 2000],
    [0x60008098, 0xd0000102],
    [0x600080b0, 0]
  ]);
});
