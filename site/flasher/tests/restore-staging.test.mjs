import assert from "node:assert/strict";
import test from "node:test";
import { planRestore, selectStageOneSections, waitForDatasetReadiness } from "../restore-staging.mjs";

test("dataset absence does not block a healthy initialized OpenThread instance", () => {
  assert.equal(planRestore({ active_thread_dataset: true, wifi: true }, {
    rcp_state: "healthy", openthread_state: "ready", dataset_write_ready: true,
    dataset_commissioned: false, thread_role: "disabled",
  }), "single");
});

test("healthy device without OpenThread readiness requests an explicitly staged restore", () => {
  assert.equal(planRestore({ active_thread_dataset: true, wifi: true }, {
    rcp_state: "healthy", openthread_state: "not_initialized", network_state: "provisioning",
    dataset_write_ready: false, dataset_commissioned: false,
  }), "staged");
  assert.equal(planRestore({ active_thread_dataset: true }, {
    rcp_state: "healthy", dataset_write_ready: false, network_state: "provisioning",
  }), "needs_stage_one");
  for (const network_state of ["ethernet", "wifi"]) {
    assert.equal(planRestore({ active_thread_dataset: true }, {
      rcp_state: "healthy", dataset_write_ready: false, network_state,
    }), "wait");
  }
});

test("fault hold and unknown radio state never authorize a staged restore", () => {
  assert.equal(planRestore({ active_thread_dataset: true, wifi: true }, { rcp_state: "fault_hold" }), "fault_hold");
  assert.equal(planRestore({ active_thread_dataset: true, wifi: true }, { rcp_state: "unknown" }), "not_ready");
});

test("Stage 1 contains only selected non-dataset sections", () => {
  assert.deepEqual(selectStageOneSections({ device: false, advanced_thread: true, wifi: false, active_thread_dataset: true }), {
    device: false, advanced_thread: true, wifi: false, active_thread_dataset: false,
  });
});

test("readiness wait is bounded, cancellable, and stops on genuine RCP fault hold", async () => {
  let now = 0; let calls = 0;
  await assert.rejects(waitForDatasetReadiness(async () => { calls++; return { rcp_state: "healthy", dataset_write_ready: false, network_state: "provisioning" }; }, {
    timeoutMs: 5, intervalMs: 2, now: () => now, sleep: async (ms) => { now += ms; },
  }), (error) => error.code === "READINESS_TIMEOUT");
  assert.ok(calls <= 3);

  await assert.rejects(waitForDatasetReadiness(async () => ({ rcp_state: "healthy", dataset_write_ready: false }), {
    cancelled: () => true,
  }), (error) => error.code === "RESTORE_CANCELLED");
  await assert.rejects(waitForDatasetReadiness(async () => ({ rcp_state: "fault_hold" })),
    (error) => error.code === "RCP_FAULT_HOLD");
});
