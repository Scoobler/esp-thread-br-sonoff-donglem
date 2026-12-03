import assert from "node:assert/strict";
import test from "node:test";
import { DONGLE_M_LAYOUT_BYTES, FlashPreflightError, programAfterPreflight } from "../flash-preflight.mjs";

const segments = [{ address: 0x1000, data: new Uint8Array(16) }, { address: 0x6a0000, data: new Uint8Array(0xa0000) }];

function loader(flashId) {
  const calls = [];
  return {
    calls,
    async readFlashId() { calls.push("readFlashId"); return flashId; },
    async eraseFlash() { calls.push("eraseFlash"); },
    async writeFlash(options) { calls.push(["writeFlash", options]); }
  };
}

test("valid 16 MiB structured flash ID permits the established fresh-install workflow", async () => {
  const target = loader(0x182085);
  await programAfterPreflight({ loader: target, segments, destructive: true, writeOptions: { fileArray: segments }, status() {} });
  assert.deepEqual(target.calls.map(call => Array.isArray(call) ? call[0] : call), ["readFlashId", "eraseFlash", "writeFlash"]);
});

test("invalid all-ones and all-zero flash IDs do not erase or write", async () => {
  for (const flashId of [0xffffff, 0x000000]) {
    const target = loader(flashId);
    await assert.rejects(
      programAfterPreflight({ loader: target, segments, destructive: true, writeOptions: { fileArray: segments }, status() {} }),
      FlashPreflightError
    );
    assert.deepEqual(target.calls, ["readFlashId"]);
  }
});

test("failed, unavailable, unknown-capacity, and undersized identification do not erase or write", async () => {
  const failed = { calls: [], async readFlashId() { this.calls.push("readFlashId"); throw Error("SPI timeout"); }, async eraseFlash() { this.calls.push("eraseFlash"); }, async writeFlash() { this.calls.push("writeFlash"); } };
  await assert.rejects(programAfterPreflight({ loader: failed, segments, destructive: false, writeOptions: {}, status() {} }), /Completely remove power/);
  assert.deepEqual(failed.calls, ["readFlashId"]);
  const undersized = loader(0x172085);
  await assert.rejects(programAfterPreflight({ loader: undersized, segments, destructive: false, writeOptions: {}, status() {} }), /requires the 16 MiB/);
  assert.deepEqual(undersized.calls, ["readFlashId"]);
  const unknownCapacity = loader(0x112085);
  await assert.rejects(programAfterPreflight({ loader: unknownCapacity, segments, destructive: false, writeOptions: {}, status() {} }), /unsupported or unavailable capacity/);
  assert.deepEqual(unknownCapacity.calls, ["readFlashId"]);
  await assert.rejects(programAfterPreflight({ loader: {}, segments, destructive: false, writeOptions: {}, status() {} }), FlashPreflightError);
  assert.equal(DONGLE_M_LAYOUT_BYTES, 16 * 1024 * 1024);
});
