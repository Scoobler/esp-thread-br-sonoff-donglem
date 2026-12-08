import assert from "node:assert/strict";
import test from "node:test";
import { RestoreDialogController, renderRestoreDialogState } from "../restore-dialog-controller.mjs";

const ready = {
  rcp_state: "healthy", openthread_state: "ready", dataset_write_ready: true,
  dataset_commissioned: false, network_state: "thread",
};
const provisioning = {
  rcp_state: "healthy", openthread_state: "not_initialized", dataset_write_ready: false,
  dataset_commissioned: false, network_state: "provisioning",
};
const selected = (values = {}) => ({ device: false, advanced_thread: false, wifi: false, active_thread_dataset: false, ...values });
function fakeUi() {
  const classList = () => ({ values: new Set(), toggle(name, force) { force ? this.values.add(name) : this.values.delete(name); }, contains(name) { return this.values.has(name); } });
  return {
    datasetConfirmWrap: { classList: classList() }, stagedWrap: { classList: classList() }, retryButton: { classList: classList() },
    datasetConfirm: { checked: false }, stagedConfirm: { checked: false }, applyButton: { disabled: true }, status: { textContent: "" },
  };
}
function makeController(requestReadiness, ui = fakeUi()) {
  const controller = new RestoreDialogController({ requestReadiness, onChange: () => renderRestoreDialogState(controller, ui, state) });
  let state = { selected: selected(), connected: true, busy: false, datasetConfirmed: false, stagedConfirmed: false };
  const render = (next = {}) => {
    state = { ...state, ...next };
    return renderRestoreDialogState(controller, ui, state);
  };
  return { controller, ui, render, get state() { return state; } };
}

test("unsupported readiness followed by dataset deselection enables non-dataset restore and clears its error", async () => {
  let calls = 0;
  const h = makeController(async () => { calls++; throw Object.assign(Error("unsupported"), { code: "UNSUPPORTED_OPERATION" }); });
  h.render({ selected: selected({ device: true, active_thread_dataset: true }) });
  await h.controller.update({ datasetSelected: true, connected: true });
  assert.equal(h.ui.applyButton.disabled, true);
  assert.equal(h.ui.retryButton.classList.contains("hidden"), true);
  h.render({ selected: selected({ device: true }) , datasetConfirmed: false });
  const view = await h.controller.update({ datasetSelected: false, connected: true });
  assert.equal(view.kind, "not_required");
  assert.equal(h.ui.applyButton.disabled, false);
  assert.equal(h.ui.datasetConfirm.checked, false);
  assert.match(h.ui.status.textContent, /Review your choices/);
  assert.equal(calls, 1);
});

test("device, advanced Thread and Wi-Fi selections submit without any OpenThread readiness request", async () => {
  let calls = 0;
  const h = makeController(async () => { calls++; throw Error("OpenThread absent"); });
  h.render({ selected: selected({ device: true, advanced_thread: true, wifi: true }) });
  await h.controller.update({ datasetSelected: false, connected: true });
  assert.equal(h.ui.applyButton.disabled, false);
  assert.equal(calls, 0);
});

test("reselecting the dataset rechecks readiness and restores acknowledgement gating", async () => {
  let calls = 0;
  const h = makeController(async () => { calls++; return ready; });
  h.render({ selected: selected({ device: true }) });
  await h.controller.update({ datasetSelected: false, connected: true });
  h.render({ selected: selected({ device: true, active_thread_dataset: true }) });
  assert.equal(h.ui.applyButton.disabled, true);
  await h.controller.update({ datasetSelected: true, connected: true });
  assert.equal(calls, 1);
  assert.equal(h.ui.applyButton.disabled, true);
  h.render({ datasetConfirmed: true });
  assert.equal(h.ui.applyButton.disabled, false);
  assert.equal(h.ui.datasetConfirmWrap.classList.contains("hidden"), false);
});

test("healthy unprovisioned devices offer the guided two-stage path without a commissioned dataset", async () => {
  const h = makeController(async () => provisioning);
  h.render({ selected: selected({ wifi: true, active_thread_dataset: true }) });
  await h.controller.update({ datasetSelected: true, connected: true });
  assert.equal(h.ui.stagedWrap.classList.contains("hidden"), false);
  assert.match(h.ui.status.textContent, /waiting for network setup/i);
  h.render({ datasetConfirmed: true });
  assert.equal(h.ui.applyButton.disabled, true);
  h.render({ stagedConfirmed: true });
  assert.equal(h.ui.applyButton.disabled, false);
});

test("fault hold and unknown readiness block only the dataset; disconnected state still blocks all work", async () => {
  for (const response of [
    { ...ready, rcp_state: "fault_hold" },
    { ...ready, rcp_state: "unknown" },
  ]) {
    const h = makeController(async () => response);
    h.render({ selected: selected({ device: true, active_thread_dataset: true }), datasetConfirmed: true });
    await h.controller.update({ datasetSelected: true, connected: true });
    assert.equal(h.ui.applyButton.disabled, true);
    h.render({ selected: selected({ device: true }) });
    await h.controller.update({ datasetSelected: false, connected: true });
    assert.equal(h.ui.applyButton.disabled, false);
  }
  const disconnected = makeController(async () => ready);
  disconnected.render({ selected: selected({ device: true }), connected: false });
  await disconnected.controller.update({ datasetSelected: false, connected: false });
  assert.equal(disconnected.ui.applyButton.disabled, true);
});

test("stale and out-of-order readiness replies cannot overwrite the latest dataset selection", async () => {
  const pending = [];
  const h = makeController(() => new Promise((resolve) => pending.push(resolve)));
  h.render({ selected: selected({ wifi: true, active_thread_dataset: true }) });
  const first = h.controller.update({ datasetSelected: true, connected: true });
  const second = h.controller.update({ datasetSelected: true, connected: true });
  pending[1](ready);
  await second;
  pending[0](provisioning);
  await first;
  assert.equal(h.controller.state.kind, "ready");
  assert.equal(h.ui.stagedWrap.classList.contains("hidden"), true);

  const stale = h.controller.update({ datasetSelected: true, connected: true });
  h.render({ selected: selected({ wifi: true }) });
  await h.controller.update({ datasetSelected: false, connected: true });
  pending[2](provisioning);
  await stale;
  assert.equal(h.controller.state.kind, "not_required");
  assert.equal(h.ui.applyButton.disabled, false);
});

test("transport, invalid response, unsupported operation and Thread-unavailable errors stay distinct", async () => {
  const inputs = [
    [Object.assign(Error("no method"), { code: "UNSUPPORTED_OPERATION" }), "unsupported", false],
    [Object.assign(Error("thread down"), { code: "THREAD_UNAVAILABLE" }), "thread_unavailable", true],
    [Object.assign(Error("bad payload"), { code: "INVALID_RESPONSE" }), "invalid_response", true],
    [Object.assign(Error("closed"), { code: "READ_DATA_LOSS" }), "transport_error", true],
  ];
  for (const [error, kind, retryVisible] of inputs) {
    const h = makeController(async () => { throw error; });
    h.render({ selected: selected({ device: true, active_thread_dataset: true }) });
    await h.controller.update({ datasetSelected: true, connected: true });
    assert.equal(h.controller.state.kind, kind);
    assert.equal(h.ui.retryButton.classList.contains("hidden"), !retryVisible);
  }
});
