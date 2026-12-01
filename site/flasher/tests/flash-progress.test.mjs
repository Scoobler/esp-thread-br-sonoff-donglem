import assert from "node:assert/strict";
import test from "node:test";
import { createFlashProgress } from "../flash-progress.mjs";

const closeTo = (actual, expected) => assert.ok(Math.abs(actual - expected) < 1e-9,
  `expected ${actual} to equal ${expected}`);

const segments = [
  { data: new Uint8Array(1_000_000) },
  { data: new Uint8Array(4_174_432) }
];

test("weights compressed per-file callback progress by flashed segment size", () => {
  const progress = createFlashProgress(segments);
  // This reproduces the observed failure: 49.21% compressed transfer would
  // previously have been divided by 5,174,432 uncompressed bytes.
  closeTo(progress.report(0, 492_100, 1_000_000), 9.510222571288985);
  closeTo(progress.report(0, 1_000_000, 1_000_000), 19.32579266671202);
  closeTo(progress.report(1, 2_087_216, 4_174_432), 59.66289633335601);
  assert.equal(progress.report(1, 2_546_085, 2_546_085), 99);
  assert.equal(progress.verified(), 100);
});

test("progress remains monotonic and never reports verification success early", () => {
  const progress = createFlashProgress(segments);
  closeTo(progress.report(1, 100, 200), 40.337103666644);
  closeTo(progress.report(1, 50, 200), 40.337103666644);
  closeTo(progress.report(0, 1_000_000, 1_000_000), 59.66289633335601);
  closeTo(progress.percent(), 59.66289633335601);
  closeTo(progress.report(7, 1, 1), 59.66289633335601);
  assert.equal(progress.verified(), 100);
});
