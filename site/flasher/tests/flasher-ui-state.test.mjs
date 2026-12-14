import assert from "node:assert/strict";
import test from "node:test";
import { FlasherUiState, postInstallState, rcpUpdateVerified } from "../flasher-ui-state.mjs";

test("Flash opens by default and tab changes retain the single connection owner", () => {
  const state = new FlasherUiState();
  const manager = { transport: { state: "NEGOTIATED_SESSION" } };
  state.setConnection(manager);
  assert.equal(state.tab, "flash");
  assert.equal(state.selectTab("settings"), true);
  assert.equal(state.connection, manager);
  assert.equal(state.selectTab("flash"), true);
  assert.equal(state.connection, manager);
});

test("configuration is unavailable during install and tabs cannot change", () => {
  const state = new FlasherUiState();
  state.setConnection({ transport: {} });
  assert.equal(state.canUseSettings(), true);
  assert.equal(state.beginOperation("install"), true);
  assert.equal(state.canUseSettings(), false);
  assert.equal(state.canSwitchTabs(), false);
  assert.equal(state.selectTab("settings"), false);
  assert.equal(state.beginOperation("settings"), false);
  assert.equal(state.endOperation("install"), true);
  assert.equal(state.canUseSettings(), true);
});

test("RCP update is successful only after the cached approved identity is observed", () => {
  assert.equal(rcpUpdateVerified({ available: true, identity_source: "cached", probe: "not_run", version: "2.4.4", baud: 115200 }), true);
  assert.equal(rcpUpdateVerified({ available: false, identity_source: "unavailable", probe: "not_run" }), false);
  assert.equal(rcpUpdateVerified({ available: true, identity_source: "cached", probe: "not_run", version: "2.4.5", baud: 460800 }), false);
});

test("post-install state never reports success before restart or a requested RCP update is confirmed", () => {
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: false, rcpRequested: false, rcpVerified: false }), "restart-unconfirmed");
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: true, rcpVerified: false }), "rcp-unconfirmed");
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: true, rcpVerified: true }), "complete");
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: false, rcpVerified: false, radioState: "unconfirmed" }), "rcp-unconfirmed");
  assert.equal(postInstallState({ imageVerified: true, resetConfirmed: true, rcpRequested: false, rcpVerified: false, radioState: "exhausted" }), "rcp-exhausted");
  assert.equal(postInstallState({ imageVerified: false, resetConfirmed: true, rcpRequested: false, rcpVerified: false }), "restart-unconfirmed");
});
