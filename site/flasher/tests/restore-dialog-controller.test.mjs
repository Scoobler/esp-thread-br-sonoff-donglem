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
    confirmWrap: { classList: classList() }, datasetWarning: { classList: classList() }, retryButton: { classList: classList() },
    confirm: { checked: false }, confirmLabel: { textContent: "" }, planMessage: { textContent: "" },
    applyButton: { disabled: true }, status: { textContent: "" },
  };
}
function makeController(requestReadiness, ui = fakeUi()) {
  const controller = new RestoreDialogController({ requestReadiness, onChange: () => renderRestoreDialogState(controller, ui, state) });
  let state = { selected: selected(), connected: true, busy: false, confirmed: false };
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
  h.render({ selected: selected({ device: true }), confirmed: true });
  const view = await h.controller.update({ datasetSelected: false, connected: true });
  assert.equal(view.kind, "not_required");
  assert.equal(h.ui.applyButton.disabled, false);
  assert.equal(h.ui.confirm.checked, false);
  assert.match(h.ui.status.textContent, /Review your choices/);
  assert.equal(calls, 1);
});

test("device, advanced Thread and Wi-Fi selections submit without any OpenThread readiness request", async () => {
  let calls = 0;
  const h = makeController(async () => { calls++; throw Error("OpenThread absent"); });
  h.render({ selected: selected({ device: true, advanced_thread: true, wifi: true }) });
  await h.controller.update({ datasetSelected: false, connected: true });
  assert.equal(h.ui.applyButton.disabled, true);
  h.render({ confirmed: true });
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
  assert.equal(h.ui.status.textContent, "");
  assert.equal(h.ui.applyButton.disabled, true);
  h.render({ confirmed: true });
  assert.equal(h.ui.applyButton.disabled, false);
  assert.equal(h.ui.confirmWrap.classList.contains("hidden"), false);
  assert.equal(h.ui.datasetWarning.classList.contains("hidden"), false);
});

test("healthy unprovisioned devices offer the guided two-stage path without a commissioned dataset", async () => {
  const h = makeController(async () => provisioning);
  h.render({ selected: selected({ wifi: true, active_thread_dataset: true }) });
  await h.controller.update({ datasetSelected: true, connected: true });
  assert.equal(h.ui.confirmWrap.classList.contains("hidden"), false);
  assert.equal(h.ui.datasetWarning.classList.contains("hidden"), false);
  assert.equal(h.ui.planMessage.textContent, "Your Dongle-M will restart after restoring its network settings. We'll reconnect automatically and finish restoring your Thread network.");
  h.render({ confirmed: true });
  assert.equal(h.ui.applyButton.disabled, false);
});

test("dataset-only restore waits on an already selected backbone, but does not promise setup without one", async () => {
  for (const network_state of ["ethernet", "wifi"]) {
    const h = makeController(async () => ({ ...provisioning, network_state }));
    h.render({ selected: selected({ active_thread_dataset: true }) });
    await h.controller.update({ datasetSelected: true, connected: true });
    assert.match(h.ui.planMessage.textContent, new RegExp(`${network_state === "ethernet" ? "Ethernet" : "Wi-Fi"} connection is selected`));
    h.render({ confirmed: true });
    assert.equal(h.ui.applyButton.disabled, false);
  }
  const noBackbone = makeController(async () => provisioning);
  noBackbone.render({ selected: selected({ active_thread_dataset: true }) });
  await noBackbone.controller.update({ datasetSelected: true, connected: true });
  assert.equal(noBackbone.ui.applyButton.disabled, true);
  assert.match(noBackbone.ui.planMessage.textContent, /connect Ethernet/i);
});

test("fault hold and unknown readiness block only the dataset; disconnected state still blocks all work", async () => {
  for (const response of [
    { ...ready, rcp_state: "fault_hold" },
    { ...ready, rcp_state: "unknown" },
  ]) {
    const h = makeController(async () => response);
    h.render({ selected: selected({ device: true, active_thread_dataset: true }), confirmed: true });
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
  assert.equal(h.ui.confirmWrap.classList.contains("hidden"), false);

  const stale = h.controller.update({ datasetSelected: true, connected: true });
  h.render({ selected: selected({ wifi: true }), confirmed: true });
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
