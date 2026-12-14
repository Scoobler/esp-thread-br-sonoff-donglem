import { ESPLoader, Transport } from "./vendor/esptool-js/bundle.js";
import { DongleUsbConnection } from "../shared/dongle-usb-connection.mjs";
import { restoreBackup as restoreBackupTransfer } from "../shared/dongle-usb-backup.mjs";
import {
  availableBackupSections, backupDialogState, buildRestorePayload, clearBackupSecrets,
  createBackup, parseBackupText, unlockBackup,
} from "./backup-workflow.mjs";
import { isDmpkg1, parseDmpkg1, parseLegacyRaw, selectPublishedPackage, sha256 } from "./dmpkg.mjs";
import { esp32s3WatchdogReset, getBoardManifest, getBoardSpec, validateImageForOperation } from "./boards.mjs";
import { programAfterPreflight } from "./flash-preflight.mjs";
import { createFlashProgress } from "./flash-progress.mjs";
import { discoverManagement, installBackupGuidance, readBackupAvailability } from "./installation-flow.mjs";
import { planRestore, selectStageOneSections, waitForDatasetReadiness } from "./restore-staging.mjs";
import { FlasherUiState, postInstallState } from "./flasher-ui-state.mjs";
import { RestoreDialogController, classifyReadinessError, classifyReadinessResponse, renderRestoreDialogState } from "./restore-dialog-controller.mjs";
import { reconnectAfterRestart, restartAndReconnect, settingsResultRequiresRestart, wifiResultRequiresRestart } from "./restart-workflow.mjs";
import { formatCachedRcpIdentity, monitorRcpReadiness, rcpTransactionFingerprint } from "./rcp-readiness.mjs";
import { ensureManagementSession } from "../shared/management-session.mjs";
import "../br/backup_crypto.js";

const $ = (id) => document.getElementById(id);
const modeInputs = [...document.querySelectorAll('input[name="mode"]')];
const developerMode = new URLSearchParams(window.location.search).get("developer") === "1";
const ui = new FlasherUiState();
const MODE = { fresh: { label: "Fresh installation", destructive: true }, upgrade: { label: "Upgrade", destructive: false } };
const RESTORE_KEYS = [
  ["device", "Device settings"],
  ["advanced_thread", "Advanced Thread settings"],
  ["wifi", "Wi-Fi configuration"],
  ["active_thread_dataset", "Active Thread dataset"],
];
let releaseManifest = null;
let connection = null;
let preferredPort = null;
let currentCapabilities = null;
let settingsReady = false;
let backupResolver = null;
let backupContext = "settings";
let backupRun = null;
let backupAbort = null;
let backupExitChoice = null;
let backupAvailability = null;
let installResolver = null;
let unlockResolver = null;
let pendingRestore = null;
let restoreBusy = false;
let restoreCancelRequested = false;
let restoreDialogController = null;
let currentDeviceIdentity = null;
let currentWifiMetadata = null;
let lastFirmware = null;
let managementNegotiationTimedOut = false;
let radioProgrammingActive = false;

const log = (message) => {
  const time = new Date().toLocaleTimeString();
  $("log").textContent += `[${time}] ${String(message)}\n`;
  $("log").scrollTop = $("log").scrollHeight;
};
const safeDiagnosticToken = (value) => typeof value === "string" && /^[A-Za-z0-9_.-]{1,64}$/.test(value) ? value : "unknown";
const status = (message, { record = true } = {}) => {
  $("status").textContent = message;
  if (record) log(message);
};
const managementStatus = (message) => { $("management-status").textContent = message; };
const currentModeValue = () => modeInputs.find((input) => input.checked)?.value || "fresh";
const currentMode = () => MODE[currentModeValue()];
const currentBoardId = () => $("board")?.value || "dongle-m";
const currentBoardSpec = () => getBoardSpec(currentBoardId(), releaseManifest);
const currentBoardManifest = () => getBoardManifest(releaseManifest, currentBoardId());
const selection = () => ({ mode: currentModeValue(), forceRcp: currentBoardSpec().supportsEmbeddedRcp && $("include-rcp").checked });
const isBusy = () => ui.operation !== null;
const isConnected = () => Boolean(connection?.transport?.state === "NEGOTIATED_SESSION");
const hasCapability = (name) => currentCapabilities?.[name] === true;
const rpc = (operation, payload = {}, timeout) => {
  if (!connection?.transport) throw new Error("Connect to your Dongle-M first.");
  return connection.transport.request(operation, payload, timeout);
};

function refresh() {
  const mode = currentMode();
  const board = currentBoardSpec();
  const boardManifest = currentBoardManifest();
  const busy = isBusy();
  const radioOutcomeUnconfirmed = lastFirmware?.radioState === "unconfirmed";
  const developerFile = developerMode && $("developer-file").files.length > 0;
  if (!board.supportsEmbeddedRcp) $("include-rcp").checked = false;
  $("rcp-option-wrap").hidden = !board.supportsEmbeddedRcp;
  $("developer-details").hidden = !developerMode;
  if (releaseManifest) {
    const hasBoardRelease = Boolean(boardManifest?.packages || (boardManifest?.full?.file && boardManifest?.upgrade?.file));
    $("release").textContent = hasBoardRelease
      ? `Firmware available: ${releaseManifest.version} (${board.label}).`
      : `Published release ${releaseManifest.version} does not include ${board.label}. Use ?developer=1 to flash a local image.`;
  }
  $("mode-warning").classList.toggle("warning", mode.destructive);
  $("mode-warning").classList.toggle("info", !mode.destructive);
  $("mode-warning").textContent = mode.destructive
    ? (board.supportsEmbeddedRcp
      ? "Fresh installation erases all ESP32 settings. You may need to set up Wi-Fi and reconnect Thread devices afterwards."
      : `Fresh installation erases all ${board.expectedChip} settings. The onboard ${board.radioName} radio is not flashed; it must already run OpenThread RCP firmware.`)
    : "Upgrade keeps your existing settings, but we still recommend making a backup when updating.";
  $("fresh-warning").classList.toggle("hidden", !mode.destructive);
  $("upgrade-warning").classList.toggle("hidden", mode.destructive);
  $("confirmation-label").lastChild.textContent = mode.destructive
    ? (board.supportsEmbeddedRcp
      ? " I understand Fresh installation erases settings on the ESP32."
      : ` I confirm the ${board.radioName} radio already runs OpenThread RCP firmware and understand Fresh installation erases settings on the ${board.expectedChip}.`)
    : " This device already runs Scoobler OpenThread Border Router firmware, and I understand the Upgrade restrictions.";
  const releaseReady = Boolean(boardManifest?.packages || (boardManifest?.full?.file && boardManifest?.upgrade?.file));
  $("flash").disabled = busy || !$("confirm").checked || (developerMode ? !developerFile : !releaseReady);
  $("confirm").disabled = busy;
  $("board").disabled = busy;
  $("include-rcp").disabled = busy || !board.supportsEmbeddedRcp;
  for (const input of modeInputs) input.disabled = busy;
  $("developer-file").disabled = busy;
  $("connect-manage").disabled = busy || (ui.operation === "settings") || isConnected();
  $("disconnect-manage").disabled = busy || !connection?.transport;
  $("management").hidden = !settingsReady;
  for (const control of $("management").querySelectorAll("button,input,select")) {
    if (control.type === "file") control.disabled = busy || !isConnected() || !hasCapability("restore");
    else control.disabled = busy || !isConnected() || (control.id === "save-device" || control.id === "save-wifi" || control.id === "save-dataset") && !hasCapability("settings_write") ||
      control.id === "open-backup" && !hasCapability("backup") || control.id === "open-restore" && !hasCapability("restore");
    if (radioProgrammingActive && ["hostname", "netmode", "save-device", "dataset", "save-dataset", "wifi-ssid", "wifi-password", "wifi-clear", "save-wifi", "open-backup", "open-restore", "restore-file"].includes(control.id)) control.disabled = true;
    if (radioOutcomeUnconfirmed && control.id !== "disconnect-manage") control.disabled = true;
  }
  $("flash-tab").disabled = !ui.canSwitchTabs();
  $("settings-tab").disabled = !ui.canSwitchTabs() || !board.supportsUsbManagement;
  if (!board.supportsUsbManagement && ui.tab === "settings") {
    ui.selectTab("flash");
    renderTab();
  }
  updateBackupDialog();
  updateRestoreDialog();
}

function renderTab() {
  for (const [name, button, panel] of [
    ["flash", $("flash-tab"), $("flash-panel")],
    ["settings", $("settings-tab"), $("settings-panel")],
  ]) {
    const active = ui.tab === name;
    button.setAttribute("aria-selected", String(active));
    button.tabIndex = active ? 0 : -1;
    panel.hidden = !active;
  }
}

function selectTab(name, { internal = false } = {}) {
  if (internal) ui.tab = name;
  else if (!ui.selectTab(name)) return false;
  renderTab();
  return true;
}

for (const [name, button] of [["flash", $("flash-tab")], ["settings", $("settings-tab")]]) {
  button.addEventListener("click", () => selectTab(name));
  button.addEventListener("keydown", (event) => {
    if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(event.key)) return;
    event.preventDefault();
    const next = event.key === "Home" || event.key === "ArrowLeft" ? "flash" : "settings";
    if (selectTab(next)) $(`${next}-tab`).focus();
  });
}

modeInputs.forEach((input) => input.addEventListener("change", () => {
  $("confirm").checked = false;
  refresh();
}));
$("developer-file").addEventListener("change", refresh);
$("confirm").addEventListener("change", refresh);

function addConnectionListeners(manager) {
  manager.on("attempt-started", () => status("Connecting to your device…", { record: false }));
  manager.on("attempt-stage", (detail) => {
    if (detail.stage === "activation-written") status("Checking installed firmware…", { record: false });
  });
  manager.on("recovery-wait-started", () => status("Checking your device…", { record: false }));
  manager.on("attempt-failed", (detail) => {
    if (detail.code === "NEGOTIATION_TIMEOUT") managementNegotiationTimedOut = true;
    log(`Connection retry ${detail.attempt} ended (${detail.code || "unknown"}).`);
  });
  manager.on("connected", () => {
    log("USB session ready.");
    if ($("restore-dialog").open && !restoreBusy) void refreshRestoreReadiness();
  });
  manager.on("connection-error", (error) => log(`USB read issue (${error?.code || error?.name || "transport error"}).`));
  manager.on("connect-error", (error) => log(`Automatic reconnect could not complete (${error?.code || error?.name || "connection error"}).`));
  manager.on("disconnected", (reason) => {
    log(`USB session closed (${reason}).`);
    currentCapabilities = null;
    currentDeviceIdentity = null;
    restoreDialogController?.invalidate();
    settingsReady = false;
    clearSensitiveInputs({ preserveRestore: reason === "RESTORE_RESTART" });
    managementStatus("Disconnected.");
    refresh();
  });
}

async function requestPreviouslyApprovedPort(serial) {
  if (preferredPort) {
    try {
      const approved = await serial.getPorts();
      if (approved.includes(preferredPort)) return preferredPort;
    } catch { /* fall through to the normal user-selected port flow */ }
  }
  return serial.requestPort();
}

function getConnection() {
  if (connection) return connection;
  if (!navigator.serial) throw Object.assign(new Error("Web Serial is unavailable. Use desktop Chrome or Edge over HTTPS."), { code: "WEB_SERIAL_UNAVAILABLE" });
  connection = new DongleUsbConnection(navigator.serial, {
    requestPort: () => requestPreviouslyApprovedPort(navigator.serial),
  });
  ui.setConnection(connection);
  addConnectionListeners(connection);
  return connection;
}

async function ensureManagement() {
  const manager = getConnection();
  await ensureManagementSession({
    manager,
    request: rpc,
    getCapabilities: () => currentCapabilities,
    setCapabilities: (value) => { currentCapabilities = value; },
    getIdentity: () => currentDeviceIdentity,
    setIdentity: (value) => { currentDeviceIdentity = value; },
    setPreferredPort: (value) => { preferredPort = value || preferredPort; },
    onConnected: (info) => log(`Connected device: ${info.product || "Dongle-M"}; firmware ${info.firmware_version || "unknown"}.`),
  });
  return manager;
}

function setRestartProgress(message, panel = null) {
  status(message, { record: false });
  if (panel) $(panel).textContent = message;
}

function restartProgressHandler(panel) {
  const messages = {
    restarting: "Settings saved. Requesting a restart…",
    restart_confirmed: "Restart confirmed. Your Dongle-M is restarting; reconnecting to the same device…",
    reconnecting: "Reconnecting to your Dongle-M…",
    verifying: "Connection restored. Refreshing and verifying settings…",
    complete: "Settings refreshed and verified.",
  };
  return (phase) => setRestartProgress(messages[phase] || "Working with your Dongle-M…", panel);
}

async function restartDeviceAndReconnect({ reason, panel, verifySettings }) {
  return restartAndReconnect({
    requestRestart: () => rpc("device.restart_after_close"),
    closeSession: (closeReason) => connection.close(closeReason),
    ensureSession: ensureManagement,
    getPort: () => connection?.selectedPort,
    getIdentity: () => currentDeviceIdentity,
    loadSettings,
    verifySettings,
    reason,
    onProgress: restartProgressHandler(panel),
    settingsSaved: true,
  });
}

async function reconnectExistingRestart({ reason, panel, verifySettings = () => true }) {
  return reconnectAfterRestart({
    closeSession: (closeReason) => connection.close(closeReason),
    ensureSession: ensureManagement,
    getPort: () => connection?.selectedPort,
    getIdentity: () => currentDeviceIdentity,
    loadSettings,
    verifySettings,
    reason,
    onProgress: restartProgressHandler(panel),
    settingsSaved: true,
  });
}

function clearSensitiveInputs({ preserveRestore = false } = {}) {
  $("dataset").value = "";
  $("dataset").type = "password";
  $("dataset-reveal").textContent = "Reveal";
  $("dataset-reveal").setAttribute("aria-pressed", "false");
  $("dataset-summary").textContent = "Dataset details have not been loaded.";
  $("wifi-password").value = "";
  currentWifiMetadata = null;
  $("wifi-password").type = "password";
  $("wifi-reveal").textContent = "Reveal";
  $("wifi-reveal").setAttribute("aria-pressed", "false");
  if (!preserveRestore) {
    if (pendingRestore) clearBackupSecrets(pendingRestore);
    pendingRestore = null;
    $("restore-file").value = "";
  }
}

async function disconnectManagement(reason = "USER_CLOSED") {
  if (!connection) return;
  const active = connection;
  try { await active.close(reason); }
  finally {
    preferredPort = active.selectedPort || preferredPort;
    currentCapabilities = null;
    currentDeviceIdentity = null;
    settingsReady = false;
    clearSensitiveInputs();
    refresh();
  }
}

function friendlyConnectionError(error) {
  if (error?.code === "CANCELLED" || error?.name === "NotFoundError") return "Connection cancelled.";
  if (error?.code === "UNSUPPORTED_OPERATION") return "This firmware does not offer this settings feature.";
  if (error?.code === "WEB_SERIAL_UNAVAILABLE") return "Use desktop Chrome or Edge over HTTPS to connect by USB.";
  return "Could not connect. Check the USB cable and close any serial terminal that may be using the device, then try again.";
}

async function loadSettings() {
  if (!hasCapability("settings_read")) throw Object.assign(new Error("Settings are unavailable on this firmware."), { code: "UNSUPPORTED_OPERATION" });
  const device = await rpc("settings.get");
  const wifi = await rpc("wifi.get");
  currentWifiMetadata = { configured: wifi.configured === true, ssid: wifi.ssid || "", password_set: wifi.password_set === true };
  $("hostname").value = device.device?.hostname || "";
  $("netmode").value = device.device?.netmode || "auto";
  $("wifi-ssid").value = wifi.ssid || "";
  $("wifi-password").value = "";
  $("wifi-clear").checked = false;
  settingsReady = true;
  managementStatus(`Connected to ${device.product || "your Dongle-M"}.`);
  refresh();
  return { device: device.device || {}, wifi: currentWifiMetadata };
}

async function connectForSettings({ duringInstall = false } = {}) {
  if (!duringInstall && !ui.beginOperation("settings")) return false;
  refresh();
  try {
    managementStatus("Choose your Dongle-M. Connecting…");
    status("Connecting to your Dongle-M…", { record: false });
    await ensureManagement();
    if (hasCapability("rcp_status")) {
      try {
        const radio = await rpc("rcp.get_status", {}, 5000);
        radioProgrammingActive = radio?.programming_active === true;
        if (radioProgrammingActive) managementStatus("MG24 radio programming is active. Read-only management is available; changes and restarts are paused.");
      } catch { /* Keep the last confirmed active state until a successful status read clears it. */ }
    }
    await loadSettings();
    return true;
  } catch (error) {
    settingsReady = false;
    managementStatus(error?.code === "UNSUPPORTED_OPERATION"
      ? "This firmware does not offer Settings over USB. You can still install supported firmware from Flash / Update."
      : `${friendlyConnectionError(error)} This does not mean your firmware is incompatible.`);
    log(`Settings connection unavailable (${error?.code || error?.name || "connection error"}).`);
    refresh();
    return false;
  } finally {
    if (!duringInstall) ui.endOperation("settings");
    refresh();
  }
}

$("connect-manage").addEventListener("click", () => { void connectForSettings(); });
$("disconnect-manage").addEventListener("click", async () => {
  if (isBusy()) return;
  await disconnectManagement();
  managementStatus("Disconnected. Sensitive fields have been cleared.");
});

async function runSettingsAction(action) {
  if (!isConnected() || !ui.beginOperation("settings")) return;
  refresh();
  try { await action(); }
  catch (error) {
    log(`Settings operation failed (${error?.code || error?.name || "error"}).`);
    throw error;
  } finally {
    ui.endOperation("settings");
    refresh();
  }
}

function deviceSettingsMatch(readback, expected) {
  return readback?.device?.hostname === expected.hostname && readback?.device?.netmode === expected.netmode;
}

function wifiSettingsMatch(readback, expected) {
  return readback?.wifi?.configured === true && readback.wifi.ssid === expected.ssid &&
    readback.wifi.password_set === expected.password_set;
}

function savedRestoreSection(backup, key) {
  if (backup?.format === "dongle-m-backup") return backup.sections?.[key] || {};
  const legacy = { device: "device", advanced_thread: "settings", wifi: "wifi", active_thread_dataset: "dataset" };
  return backup?.[legacy[key]] || {};
}

function restoreResultRequiresRestart(result) {
  return result?.device === "applied_after_reboot" || result?.wifi === "applied_after_reboot" ||
    result?.restart_required === true || settingsResultRequiresRestart(result?.settings);
}

function verifyRestoredDeviceAndWifi(backup, selected, readback) {
  if (selected.device) {
    const expected = savedRestoreSection(backup, "device");
    if (typeof expected.netmode === "string" && readback?.device?.netmode !== expected.netmode) return false;
    if (typeof expected.hostname === "string" && readback?.device?.hostname !== expected.hostname) return false;
  }
  if (selected.wifi) {
    const expected = savedRestoreSection(backup, "wifi");
    const expectedWifi = { ssid: expected.ssid, password_set: typeof expected.password === "string" && expected.password.length > 0 };
    if (!wifiSettingsMatch(readback, expectedWifi)) return false;
  }
  return true;
}

function advancedSettingsValues(section) {
  return Object.fromEntries(Object.entries(section || {}).filter(([key]) =>
    !["included", "sensitive", "available", "warning"].includes(key)));
}

async function verifyRestoredAdvancedSettings(backup, restoreResult) {
  const expected = advancedSettingsValues(savedRestoreSection(backup, "advanced_thread"));
  const observedBackup = await createBackup(rpc, {
    device: false, advanced_thread: true, wifi: false, active_thread_dataset: false,
  }, { encrypt: false });
  try {
    const observed = advancedSettingsValues(savedRestoreSection(observedBackup, "advanced_thread"));
    const ignored = new Set(Object.keys(restoreResult?.warnings || {}));
    for (const key of Object.keys(expected)) if (ignored.has(key)) delete expected[key];
    const expectedKeys = Object.keys(expected).sort();
    const observedKeys = Object.keys(observed).sort();
    return JSON.stringify(expectedKeys) === JSON.stringify(observedKeys) &&
      expectedKeys.every((key) => JSON.stringify(expected[key]) === JSON.stringify(observed[key]));
  } finally {
    clearBackupSecrets(observedBackup);
  }
}

async function waitForRestoreThreadReadiness(panel) {
  setRestartProgress("Waiting for OpenThread to apply the restored settings…", panel);
  try {
    await waitForDatasetReadiness(() => rpc("restore.get_readiness", {}, 2500), {
      cancelled: () => restoreCancelRequested,
      onStart: () => $("restore-cancel-wait").classList.remove("hidden"),
      onPending: (readiness) => setRestartProgress(
        readiness.network_state === "provisioning" || readiness.network_state === "none"
          ? "Waiting for Ethernet or Wi-Fi before Thread settings can be applied…"
          : "Waiting for OpenThread to become ready…", panel),
    });
  } finally {
    $("restore-cancel-wait").classList.add("hidden");
  }
  if (restoreCancelRequested) throw Object.assign(new Error("Thread readiness wait cancelled"), { code: "RESTORE_CANCELLED" });
}

function markSettingsSaved(error) {
  const result = error instanceof Error ? error : new Error("Settings were saved, but verification did not complete");
  result.settingsSaved = true;
  return result;
}

function settingsSaveFailureMessage(error) {
  if (error?.settingsSaved) {
    if (error.restartConfirmed === true) {
      return "Settings were saved and the Dongle-M restarted, but automatic reconnection or verification did not finish. Use Connect in Settings to reconnect and check them. The write will not be repeated.";
    }
    if (error.restartConfirmed === false) {
      return "Settings were saved, but restart could not be confirmed. Use Connect in Settings to check the Dongle-M before trying anything else. The write will not be repeated.";
    }
    return "Settings were saved, but readback verification did not finish. Review the displayed settings or reconnect before changing them. The write will not be repeated.";
  }
  return `Could not save settings (${error?.code || "device error"}).`;
}

$("save-device").addEventListener("click", async () => {
  let writeConfirmed = false;
  try {
    await runSettingsAction(async () => {
      const expected = { hostname: $("hostname").value.trim(), netmode: $("netmode").value };
      const before = await rpc("settings.get");
      if (before?.device?.hostname === expected.hostname && before?.device?.netmode === expected.netmode) {
        const readback = await loadSettings();
        if (!deviceSettingsMatch(readback, expected)) throw Object.assign(new Error("Device settings readback did not match"), { code: "SETTINGS_VERIFY_MISMATCH" });
        $("device-status").textContent = "No device settings changed. Current settings were refreshed and verified; no restart was needed.";
        return;
      }
      const result = await rpc("settings.set", { changes: { "device.hostname": expected.hostname, "device.netmode": expected.netmode } });
      writeConfirmed = true;
      if (settingsResultRequiresRestart(result)) {
        await restartDeviceAndReconnect({
          reason: "DEVICE_SETTINGS_RESTART", panel: "device-status",
          verifySettings: (readback) => deviceSettingsMatch(readback, expected),
        });
      } else {
        const readback = await loadSettings();
        if (!deviceSettingsMatch(readback, expected)) throw Object.assign(new Error("Device settings readback did not match"), { code: "SETTINGS_VERIFY_MISMATCH" });
        $("device-status").textContent = "Device settings saved and verified. The device did not require a restart.";
      }
    });
  } catch (error) { $("device-status").textContent = settingsSaveFailureMessage(writeConfirmed ? markSettingsSaved(error) : error); }
});

$("save-wifi").addEventListener("click", async () => {
  const payload = { ssid: $("wifi-ssid").value };
  if ($("wifi-password").value) payload.password = $("wifi-password").value;
  if ($("wifi-clear").checked) payload.clear_password = true;
  let writeConfirmed = false;
  try {
    await runSettingsAction(async () => {
      const before = await rpc("wifi.get");
      const expected = {
        ssid: payload.ssid,
        password_set: payload.clear_password === true ? false : payload.password ? true : before.password_set === true,
      };
      const noChange = before?.ssid === expected.ssid && !payload.password &&
        (payload.clear_password !== true || before.password_set !== true);
      if (noChange) {
        const readback = await loadSettings();
        if (!wifiSettingsMatch(readback, expected)) throw Object.assign(new Error("Wi-Fi settings readback did not match"), { code: "SETTINGS_VERIFY_MISMATCH" });
        $("wifi-status").textContent = "No Wi-Fi settings changed. Current settings were refreshed and verified; no restart was needed.";
        return;
      }
      const result = await rpc("wifi.set", payload);
      writeConfirmed = true;
      if (wifiResultRequiresRestart(result)) {
        await restartDeviceAndReconnect({
          reason: "WIFI_SETTINGS_RESTART", panel: "wifi-status",
          verifySettings: (readback) => wifiSettingsMatch(readback, expected),
        });
      } else {
        const readback = await loadSettings();
        if (!wifiSettingsMatch(readback, expected)) throw Object.assign(new Error("Wi-Fi settings readback did not match"), { code: "SETTINGS_VERIFY_MISMATCH" });
        $("wifi-status").textContent = "Wi-Fi settings saved and verified. The device did not require a restart.";
      }
    });
  } catch (error) { $("wifi-status").textContent = settingsSaveFailureMessage(writeConfirmed ? markSettingsSaved(error) : error); }
  finally { payload.password = ""; $("wifi-password").value = ""; }
});

$("get-dataset").addEventListener("click", async () => {
  let value;
  try {
    await runSettingsAction(async () => {
      value = await rpc("dataset.get");
      $("dataset").value = value.tlvs || "";
      $("dataset").type = "password";
      $("dataset-reveal").textContent = "Reveal";
      $("dataset-reveal").setAttribute("aria-pressed", "false");
      $("dataset-summary").textContent = `Network ${value.network_name || "(name unavailable)"}; channel ${value.channel ?? "unknown"}.`;
      $("dataset-status").textContent = "Dataset loaded and hidden.";
    });
  } catch (error) { $("dataset-status").textContent = `Could not get the dataset (${error?.code || "device error"}).`; }
  finally { value = null; }
});

$("save-dataset").addEventListener("click", async () => {
  const tlvs = $("dataset").value.trim();
  if (!tlvs || !window.confirm("Replace the Active Thread dataset? This can disconnect Thread devices.")) return;
  try {
    await runSettingsAction(async () => {
      await rpc("dataset.set", { tlvs });
      $("dataset-status").textContent = "Active Thread dataset updated.";
      $("dataset-summary").textContent = "Dataset has been updated.";
    });
  } catch (error) { $("dataset-status").textContent = `Could not update the dataset (${error?.code || "device error"}).`; }
  finally { $("dataset").value = ""; }
});

function toggleReveal(input, button) {
  const reveal = input.type === "password";
  input.type = reveal ? "text" : "password";
  button.textContent = reveal ? "Hide" : "Reveal";
  button.setAttribute("aria-pressed", String(reveal));
}
$("dataset-reveal").addEventListener("click", () => toggleReveal($("dataset"), $("dataset-reveal")));
$("wifi-reveal").addEventListener("click", () => toggleReveal($("wifi-password"), $("wifi-reveal")));

function downloadJson(value, filename) {
  const blob = new Blob([JSON.stringify(value, null, 2)], { type: "application/json" });
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = filename;
  anchor.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function readBackupSelections() {
  return {
    device: $("backup-device").checked,
    advanced_thread: $("backup-settings").checked,
    wifi: $("backup-wifi").checked,
    active_thread_dataset: $("backup-dataset").checked,
  };
}

function updateBackupDialog() {
  if (!$('backup-dialog').open) return;
  const sections = readBackupSelections();
  const state = backupDialogState(sections, $("backup-encrypt").checked,
    $("backup-password").value, $("backup-password-confirm").value, $("backup-plain-ack").checked);
  $("backup-security").hidden = !state.sensitive;
  $("backup-passwords").hidden = !state.showPasswords;
  $("backup-plain-warning").classList.toggle("hidden", !state.showPlainWarning);
  const blocked = [];
  for (const [key, id, labelKey] of [
    ["device", "backup-device", "device"], ["advanced_thread", "backup-settings", "settings"],
    ["wifi", "backup-wifi", "wifi"], ["active_thread_dataset", "backup-dataset", "dataset"],
  ]) {
    const section = backupAvailability?.sections?.[key];
    const available = section?.available === true;
    const unknown = section?.supported === true && section?.available == null;
    const selectable = available || unknown;
    const input = $(id);
    input.disabled = !selectable || Boolean(backupRun);
    $("backup-label-" + labelKey).title = available ? "" : (section?.guidance || "This section is not available to back up right now.");
    if (!available) {
      if (!unknown) input.checked = false;
      blocked.push(section?.guidance || (unknown
        ? "This older firmware cannot check this section until you create the backup."
        : "Some sections are unavailable to back up right now."));
    }
  }
  $("backup-availability-guidance").textContent = [...new Set(blocked)].join(" ");
  $("backup-create").disabled = !state.canCreate || Boolean(backupRun) ||
    isBusy() && !["install", "backup"].includes(ui.operation);
  if (!state.sensitive || !$("backup-encrypt").checked) {
    $("backup-password").value = "";
    $("backup-password-confirm").value = "";
    $("backup-password").type = "password";
    $("backup-password-confirm").type = "password";
    $("backup-reveal").textContent = "Reveal passwords";
    $("backup-reveal").setAttribute("aria-pressed", "false");
  }
  if (!state.selected) $("backup-dialog-status").textContent = "Select at least one section.";
  else if (state.showPasswords && !state.canCreate) $("backup-dialog-status").textContent = "Enter matching passwords to encrypt this backup.";
  else if (state.showPlainWarning && !$("backup-plain-ack").checked) $("backup-dialog-status").textContent = "Confirm the warning to create an unencrypted backup.";
  else if (!backupRun) $("backup-dialog-status").textContent = "";
}

function settleBackupDialog(action) {
  if (!$('backup-dialog').open) return;
  if (backupRun) {
    backupExitChoice = action;
    $("backup-dialog-status").textContent = "Cancelling the backup transfer…";
    if (backupAbort) backupAbort.abort();
    return;
  }
  const resolver = backupResolver;
  backupResolver = null;
  $("backup-dialog").close();
  if (resolver) resolver({ action, backupCreated: false });
}

async function openBackupDialog(context) {
  if (!context || (context === "settings" && (!isConnected() || !hasCapability("backup")))) return Promise.resolve({ action: "cancel", backupCreated: false });
  backupAvailability = null;
  try { backupAvailability = await readBackupAvailability(rpc, hasCapability("backup")); }
  catch (error) {
    backupAvailability = { sections: {} };
    log("Backup availability check failed (" + (error?.code || "device error") + ").");
  }
  backupContext = context;
  backupExitChoice = null;
  for (const [key, id] of [["device", "backup-device"], ["advanced_thread", "backup-settings"], ["wifi", "backup-wifi"], ["active_thread_dataset", "backup-dataset"]]) {
    const section = backupAvailability?.sections?.[key];
    $(id).checked = section?.available === true ||
      backupAvailability?.legacyFallback === true && (key === "device" || key === "advanced_thread");
  }
  $("backup-encrypt").checked = true;
  $("backup-plain-ack").checked = false;
  $("backup-password").value = "";
  $("backup-password-confirm").value = "";
  $("backup-dialog-status").textContent = "";
  $("backup-title").textContent = context === "install" ? "Back up before installing?" : "Create backup";
  $("backup-description").textContent = context === "install"
    ? "Would you like to back up your settings before installing? Sensitive sections are read only when selected."
    : "Choose what to save. Sensitive sections are read only when selected.";
  $("backup-create").textContent = context === "install" ? "Create and download backup" : "Create backup";
  $("backup-skip").classList.toggle("hidden", context !== "install");
  $("backup-cancel").textContent = context === "install" ? "Cancel installation" : "Cancel";
  return new Promise((resolve) => {
    backupResolver = resolve;
    $("backup-dialog").showModal();
    updateBackupDialog();
    $("backup-device").focus();
  });
}

for (const id of ["backup-device", "backup-settings", "backup-wifi", "backup-dataset", "backup-encrypt", "backup-plain-ack", "backup-password", "backup-password-confirm"]) {
  $(id).addEventListener("input", updateBackupDialog);
  $(id).addEventListener("change", updateBackupDialog);
}
$("backup-reveal").addEventListener("click", () => {
  const reveal = $("backup-password").type === "password";
  for (const id of ["backup-password", "backup-password-confirm"]) $(id).type = reveal ? "text" : "password";
  $("backup-reveal").textContent = reveal ? "Hide passwords" : "Reveal passwords";
  $("backup-reveal").setAttribute("aria-pressed", String(reveal));
});
$("backup-cancel").addEventListener("click", () => settleBackupDialog("cancel"));
$("backup-skip").addEventListener("click", () => settleBackupDialog("skip"));
$("backup-dialog").addEventListener("cancel", (event) => { event.preventDefault(); settleBackupDialog("cancel"); });
$("backup-dialog").addEventListener("click", (event) => { if (event.target === $("backup-dialog")) settleBackupDialog("cancel"); });
$("backup-dialog").addEventListener("close", () => {
  for (const id of ["backup-password", "backup-password-confirm"]) { $(id).value = ""; $(id).type = "password"; }
  $("backup-plain-ack").checked = false;
  $("backup-reveal").textContent = "Reveal passwords";
  $("backup-reveal").setAttribute("aria-pressed", "false");
});

async function handleCreateBackup() {
  if (backupRun) return;
  const sections = readBackupSelections();
  const state = backupDialogState(sections, $("backup-encrypt").checked,
    $("backup-password").value, $("backup-password-confirm").value, $("backup-plain-ack").checked);
  if (!state.canCreate) { updateBackupDialog(); return; }
  if (backupContext === "settings" && !ui.beginOperation("backup")) return;
  refresh();
  backupAbort = new AbortController();
  backupExitChoice = null;
  let selectedPassword = state.showPasswords ? $("backup-password").value : "";
  status("Creating your backup…", { record: false });
  $("backup-dialog-status").textContent = "Creating your backup…";
  $("backup-create").disabled = true;
  backupRun = (async () => {
    let backup;
    try {
      backup = await createBackup(rpc, sections, {
        encrypt: $("backup-encrypt").checked,
        password: selectedPassword,
        passwordConfirmation: $("backup-password-confirm").value,
        acknowledgePlain: $("backup-plain-ack").checked,
        crypto: window.DongleBackupCrypto,
        signal: backupAbort.signal,
      });
      downloadJson(backup, `sonoff-dongle-m-backup-${new Date().toISOString().slice(0, 10)}.json`);
      clearBackupSecrets(backup);
      backup = null;
      status("Backup file downloaded.");
      const resolver = backupResolver;
      backupResolver = null;
      $("backup-dialog").close();
      if (resolver) resolver({ action: "backup", backupCreated: true });
      if (backupContext === "settings") $("backup-status").textContent = "Backup file downloaded.";
    } catch (error) {
      if (backupExitChoice) {
        const action = backupExitChoice;
        backupExitChoice = null;
        const resolver = backupResolver;
        backupResolver = null;
        $("backup-dialog").close();
        if (resolver) resolver({ action, backupCreated: false });
      } else {
        $("backup-password").value = "";
        $("backup-password-confirm").value = "";
        $("backup-dialog-status").textContent = error?.name === "AbortError"
          ? "Backup cancelled. Choose an action to continue."
          : error?.code === "SECTION_UNAVAILABLE"
            ? "This firmware cannot back up one of the selected sections. Deselect unavailable sensitive sections and try again, or cancel."
          : "Could not create the backup. Try again, continue without one, or cancel.";
        log(`Backup failed (${error?.code || error?.name || "transfer error"}).`);
      }
    } finally {
      if (backup) clearBackupSecrets(backup);
      backup = null;
      backupAbort = null;
      backupRun = null;
      selectedPassword = "";
      if (backupContext === "settings") ui.endOperation("backup");
      refresh();
    }
  })();
  await backupRun;
  selectedPassword; // Drop the local password reference when the operation returns.
}
$("backup-create").addEventListener("click", () => { void handleCreateBackup(); });

$("open-backup").addEventListener("click", () => { void openBackupDialog("settings"); });
$("open-restore").addEventListener("click", () => $("restore-file").click());

function readRestoreSelections() {
  return Object.fromEntries(RESTORE_KEYS.map(([key]) => [key, $("restore-choice-" + key)?.checked === true]));
}
function setRestoreApplyState({ clearStatus = false } = {}) {
  if (!restoreDialogController) return;
  renderRestoreDialogState(restoreDialogController, {
    confirmWrap: $("restore-confirm-wrap"), datasetWarning: $("restore-dataset-warning"),
    retryButton: $("restore-readiness-retry"), confirm: $("restore-confirm"),
    confirmLabel: $("restore-confirm-label"), planMessage: $("restore-plan-message"),
    applyButton: $("restore-apply"), status: $("restore-dialog-status"),
  }, {
    selected: readRestoreSelections(), connected: isConnected(), busy: restoreBusy,
    confirmed: $("restore-confirm").checked,
  }, { clearStatus });
}
async function refreshRestoreReadiness() {
  if (!restoreDialogController) return;
  await restoreDialogController.update({
    datasetSelected: $("restore-choice-active_thread_dataset")?.checked === true,
    connected: isConnected(),
  });
  setRestoreApplyState();
}
function updateRestoreDialog(options) {
  if ($("restore-dialog").open) setRestoreApplyState(options);
}
restoreDialogController = new RestoreDialogController({
  requestReadiness: () => rpc("restore.get_readiness"),
  isOpen: () => $("restore-dialog").open,
  onDiagnostic: (detail) => log(`Restore readiness detail: kind=${safeDiagnosticToken(detail.kind)} code=${safeDiagnosticToken(detail.code)}`),
  onChange: () => setRestoreApplyState(),
});

function showRestoreSections(backup) {
  const available = availableBackupSections(backup);
  const target = $("restore-sections");
  target.replaceChildren();
  for (const [key, label] of RESTORE_KEYS) {
    if (!available[key]) continue;
    const row = document.createElement("label");
    row.className = "section-toggle";
    const box = document.createElement("input");
    box.type = "checkbox";
    box.id = `restore-choice-${key}`;
    box.checked = true;
    box.addEventListener("change", () => {
      $("restore-dialog-status").textContent = "";
      $("restore-confirm").checked = false;
      if (key === "active_thread_dataset") void refreshRestoreReadiness();
      else setRestoreApplyState({ clearStatus: true });
    });
    row.append(box, document.createTextNode(label));
    target.append(row);
  }
  if (!target.children.length) throw new Error("This backup has no sections that can be restored.");
  if (backup.format === "esp-br-backup" || !backup.firmware?.version || /rc[12]\b/i.test(backup.firmware.version)) {
    $("restore-description").textContent = "This backup was made by an earlier firmware version. Missing settings within selected sections may use defaults. Unselected settings remain unchanged.";
  } else {
    $("restore-description").textContent = "Choose the sections to restore. Unselected settings will remain unchanged.";
  }
  $("restore-dialog-status").textContent = "Review your choices. Nothing will change until you select Restore.";
  restoreDialogController.invalidate();
  $("restore-confirm-wrap").classList.add("hidden");
  $("restore-confirm").checked = false;
  $("restore-apply").disabled = true;
  $("restore-dialog").showModal();
  setRestoreApplyState();
  $("restore-cancel").focus();
}

let restoreResolver = null;
function closeRestoreDialog({ force = false } = {}) {
  if (restoreBusy && !force) {
    restoreCancelRequested = true;
    $("restore-dialog-status").textContent = "The current restore step must finish safely. The flasher will stop before starting another step.";
    return;
  }
  const resolver = restoreResolver;
  restoreResolver = null;
  if ($("restore-dialog").open) $("restore-dialog").close();
  if (pendingRestore) clearBackupSecrets(pendingRestore);
  pendingRestore = null;
  $("restore-file").value = "";
  if (resolver) resolver();
}
$("restore-cancel").addEventListener("click", () => closeRestoreDialog());
$("restore-dialog").addEventListener("cancel", (event) => { event.preventDefault(); closeRestoreDialog(); });
$("restore-dialog").addEventListener("click", (event) => { if (event.target === $("restore-dialog")) closeRestoreDialog(); });
$("restore-dialog").addEventListener("close", () => {
  if (pendingRestore) clearBackupSecrets(pendingRestore);
  pendingRestore = null;
  $("restore-file").value = "";
});
$("restore-confirm").addEventListener("change", setRestoreApplyState);
$("restore-readiness-retry").addEventListener("click", () => { void refreshRestoreReadiness(); });
$("restore-dialog").addEventListener("close", () => restoreDialogController.invalidate());
$("restore-cancel-wait").addEventListener("click", () => { restoreCancelRequested = true; $("restore-dialog-status").textContent = "Cancelling the readiness wait…"; });

function unlockBackupDialog(message = "") {
  $("restore-password").value = "";
  $("unlock-status").textContent = message;
  $("restore-password").type = "password";
  $("restore-reveal").textContent = "Reveal";
  $("restore-reveal").setAttribute("aria-pressed", "false");
  return new Promise((resolve) => {
    unlockResolver = resolve;
    $("unlock-dialog").showModal();
    $("restore-password").focus();
  });
}
function resolveUnlock(value) {
  const resolve = unlockResolver;
  unlockResolver = null;
  if ($("unlock-dialog").open) $("unlock-dialog").close();
  if (resolve) resolve(value);
}
$("restore-reveal").addEventListener("click", () => toggleReveal($("restore-password"), $("restore-reveal")));
$("unlock-cancel").addEventListener("click", () => resolveUnlock(null));
$("unlock-dialog").addEventListener("cancel", (event) => { event.preventDefault(); resolveUnlock(null); });
$("unlock-dialog").addEventListener("close", () => {
  $("restore-password").value = "";
  $("restore-password").type = "password";
  $("restore-reveal").textContent = "Reveal";
});
$("unlock-form").addEventListener("submit", (event) => {
  event.preventDefault();
  const password = $("restore-password").value;
  if (!password) { $("unlock-status").textContent = "Enter the backup password."; return; }
  $("restore-password").value = "";
  resolveUnlock(password);
});

$("restore-file").addEventListener("change", async () => {
  if (isBusy() || !isConnected() || !hasCapability("restore")) return;
  $("backup-status").textContent = "";
  $("restore-dialog-status").textContent = "";
  const file = $("restore-file").files?.[0];
  if (!file) return;
  if (!ui.beginOperation("restore")) return;
  refresh();
  let text = "";
  let backup = null;
  try {
    if (file.size > 1024 * 1024) throw new Error("Choose a backup file smaller than 1 MiB.");
    text = await file.text();
    backup = parseBackupText(text);
    text = "";
    if (backup.encrypted_credentials) {
      let unlocked = false;
      let unlockMessage = "";
      while (!unlocked) {
        let password = await unlockBackupDialog(unlockMessage);
        unlockMessage = "";
        if (password === null) throw new DOMException("Restore cancelled.", "AbortError");
        try {
          await unlockBackup(backup, password, window.DongleBackupCrypto);
          unlocked = true;
        } catch {
          unlockMessage = "That password did not open this backup. Try again or cancel.";
        } finally { password = ""; }
      }
    }
    pendingRestore = backup;
    backup = null;
    showRestoreSections(pendingRestore);
    await refreshRestoreReadiness();
    await new Promise((resolve) => { restoreResolver = resolve; });
  } catch (error) {
    if (error?.name !== "AbortError") $("backup-status").textContent = error?.message || "Could not open this backup.";
    if (backup) clearBackupSecrets(backup);
    backup = null;
    $("restore-file").value = "";
  } finally {
    text = "";
    ui.endOperation("restore");
    refresh();
  }
});

$("restore-apply").addEventListener("click", async () => {
  if (!pendingRestore || restoreBusy) return;
  const selected = Object.fromEntries(RESTORE_KEYS.map(([key]) => [key, $("restore-choice-" + key)?.checked === true]));
  if ((selected.active_thread_dataset || selected.device || selected.advanced_thread || selected.wifi) && !$("restore-confirm").checked) return;
  let payload;
  try { payload = buildRestorePayload(pendingRestore, selected); }
  catch (error) { $("restore-dialog-status").textContent = error.message; return; }
  restoreBusy = true;
  let stageOneConfirmed = false;
  let stageOneOutcome = null;
  restoreCancelRequested = false;
  setRestoreApplyState();
  $("restore-cancel-wait").classList.add("hidden");
  $("restore-dialog-status").textContent = "Restoring your selected settings…";
  status("Restoring selected settings…", { record: false });
  try {
    let result;
    let readiness = null;
    let readinessState = { kind: "not_required" };
    if (selected.active_thread_dataset) {
      try {
        readiness = await rpc("restore.get_readiness");
        readinessState = classifyReadinessResponse(readiness);
      } catch (error) {
        readinessState = classifyReadinessError(error);
        restoreDialogController.setState(readinessState, { diagnostic: true });
        throw Object.assign(new Error("Thread readiness check failed before restore."), {
          code: `READINESS_${readinessState.kind.toUpperCase()}`, readinessPreflight: true,
          cause: error, result: { outcome: "rejected_before_mutation" },
        });
      }
      restoreDialogController.setState(readinessState);
      if (readinessState.kind === "invalid_response" || readinessState.kind === "unknown" || readinessState.kind === "thread_unavailable") {
        restoreDialogController.setState(readinessState, { diagnostic: true });
        throw Object.assign(new Error("Thread readiness was not confirmed before restore."), {
          code: `READINESS_${readinessState.kind.toUpperCase()}`, readinessPreflight: true,
          result: { outcome: "rejected_before_mutation" },
        });
      }
    }
    const restorePlan = selected.active_thread_dataset ? planRestore(selected, readiness) : "single";
    const staged = restorePlan === "staged";
    const waitOnly = restorePlan === "wait";
    if (restorePlan === "fault_hold") {
      throw Object.assign(new Error("RCP fault hold"), { code: "READINESS_FAULT_HOLD", readinessPreflight: true, result: { outcome: "rejected_before_mutation" } });
    }
    if (restorePlan === "not_ready") {
      restoreDialogController.setState({ kind: "unknown", code: "RCP_STATE_UNKNOWN" }, { diagnostic: true });
      throw Object.assign(new Error("Thread readiness could not be established"), { code: "READINESS_UNKNOWN", readinessPreflight: true, result: { outcome: "rejected_before_mutation" } });
    }
    if (restorePlan === "needs_stage_one") {
      throw Object.assign(new Error("A backbone is required before restoring Thread"), {
        code: "READINESS_BACKBONE_REQUIRED", readinessPreflight: true,
        result: { outcome: "rejected_before_mutation" },
      });
    }
    if (staged) {
      const stageOneSelections = selectStageOneSections(selected);
      if (!RESTORE_KEYS.some(([key]) => stageOneSelections[key])) throw Object.assign(new Error("Select a section to restore first"), { code: "STAGE_ONE_EMPTY" });
      const stageOne = buildRestorePayload(pendingRestore, stageOneSelections);
      $("restore-dialog-status").textContent = "Restoring the selected setup settings…";
      status("Restoring selected setup settings…", { record: false });
      try { result = await restoreBackupTransfer(rpc, stageOne); }
      finally { clearBackupSecrets(stageOne); }
      const firstOutcome = result?.restore?.result || result?.result || {};
      if (firstOutcome.outcome !== "applied") throw Object.assign(new Error("Stage 1 did not confirm success"), { code: "STAGE_ONE_UNCONFIRMED", result: firstOutcome });
      stageOneConfirmed = true;
      stageOneOutcome = firstOutcome;
      let stageOneReadback;
      if (restoreResultRequiresRestart(firstOutcome)) {
        try {
          const reconnected = await restartDeviceAndReconnect({
            reason: "RESTORE_RESTART", panel: "restore-dialog-status",
            verifySettings: (readback) => verifyRestoredDeviceAndWifi(pendingRestore, stageOneSelections, readback),
          });
          stageOneReadback = reconnected.settings;
        } catch (error) {
          error.result = { ...firstOutcome };
          throw markSettingsSaved(error);
        }
      } else {
        try {
          stageOneReadback = await loadSettings();
          if (!verifyRestoredDeviceAndWifi(pendingRestore, stageOneSelections, stageOneReadback)) {
            throw Object.assign(new Error("Restored setup settings did not match readback"), { code: "SETTINGS_VERIFY_MISMATCH" });
          }
        } catch (error) {
          error.result = { ...firstOutcome };
          throw markSettingsSaved(error);
        }
      }
      setRestartProgress("Setup settings verified. Waiting for Ethernet, Wi-Fi and Thread readiness…", "restore-dialog-status");
      await waitForRestoreThreadReadiness("restore-dialog-status");
      if (selected.advanced_thread && !(await verifyRestoredAdvancedSettings(pendingRestore, firstOutcome))) {
        throw markSettingsSaved(Object.assign(new Error("Advanced Thread settings did not match readback"), {
          code: "ADVANCED_SETTINGS_VERIFY_MISMATCH", result: { ...firstOutcome },
        }));
      }
      $("restore-dialog-status").textContent = "Restoring your Thread network…";
      status("Restoring your Thread network…", { record: false });
      const stageTwo = buildRestorePayload(pendingRestore, { device: false, advanced_thread: false, wifi: false, active_thread_dataset: true });
      try { result = await restoreBackupTransfer(rpc, stageTwo); }
      finally { clearBackupSecrets(stageTwo); }
      const datasetOutcome = result?.restore?.result || result?.result || {};
      if (datasetOutcome.outcome !== "applied") throw Object.assign(new Error("Thread restore did not confirm success"), { code: "STAGE_TWO_UNCONFIRMED", result: datasetOutcome });
      $("restore-dialog-status").textContent = "Checking restored settings…";
      status("Checking restored settings…", { record: false });
      const readback = await rpc("dataset.get");
      const datasetSection = pendingRestore.sections?.active_thread_dataset || pendingRestore.dataset;
      const expectedTlvs = datasetSection?.tlvs || datasetSection?.active;
      const matches = typeof expectedTlvs === "string" && typeof readback?.tlvs === "string" &&
        readback.tlvs.toLowerCase() === expectedTlvs.toLowerCase();
      if (typeof readback?.tlvs === "string") readback.tlvs = "";
      if (!matches) throw Object.assign(new Error("Thread dataset readback did not match"), {
        code: "DATASET_READBACK_MISMATCH", result: { outcome: "partial_or_unknown" },
      });
    } else {
      if (waitOnly) {
        $("restore-dialog-status").textContent = "Waiting for OpenThread readiness on the selected backbone…";
        status("Waiting for Thread readiness…", { record: false });
        try {
          await waitForDatasetReadiness(() => rpc("restore.get_readiness", {}, 2500), {
            cancelled: () => restoreCancelRequested,
            onStart: () => $("restore-cancel-wait").classList.remove("hidden"),
            onPending: (state) => {
              $("restore-dialog-status").textContent = state.network_state === "provisioning" || state.network_state === "none"
                ? "Waiting for Ethernet or Wi-Fi. Connect a backbone to continue."
                : "Waiting for OpenThread to become ready…";
            },
          });
        } catch (error) {
          throw Object.assign(error, { readinessPreflight: true, result: { outcome: "rejected_before_mutation" } });
        }
      }
      result = await restoreBackupTransfer(rpc, payload);
      const applied = result?.restore?.result || result?.result || {};
      const restartRequired = applied.outcome === "applied" && (
        restoreResultRequiresRestart(applied)
      );
      if (restartRequired) {
        try {
          await restartDeviceAndReconnect({
            reason: "RESTORE_RESTART", panel: "restore-dialog-status",
            verifySettings: (readback) => verifyRestoredDeviceAndWifi(pendingRestore, selected, readback),
          });
        } catch (error) {
          error.result = { ...applied };
          throw markSettingsSaved(error);
        }
      } else if (selected.device || selected.wifi) {
        try {
          const readback = await loadSettings();
          if (!verifyRestoredDeviceAndWifi(pendingRestore, selected, readback)) {
            throw Object.assign(new Error("Restored device or Wi-Fi settings did not match readback"), { code: "SETTINGS_VERIFY_MISMATCH" });
          }
        } catch (error) {
          error.result = { ...applied };
          throw markSettingsSaved(error);
        }
      }
      if (applied.outcome === "applied" && selected.advanced_thread) {
        try {
          await waitForRestoreThreadReadiness("restore-dialog-status");
          if (!(await verifyRestoredAdvancedSettings(pendingRestore, applied))) {
            throw Object.assign(new Error("Advanced Thread settings did not match readback"), { code: "ADVANCED_SETTINGS_VERIFY_MISMATCH" });
          }
        } catch (error) {
          error.result = { ...applied };
          throw markSettingsSaved(error);
        }
      }
      if (applied.outcome === "applied" && selected.active_thread_dataset) {
        $("restore-dialog-status").textContent = "Checking the restored Thread dataset…";
        const readback = await rpc("dataset.get");
        const datasetSection = pendingRestore.sections?.active_thread_dataset || pendingRestore.dataset;
        const expectedTlvs = datasetSection?.tlvs || datasetSection?.active;
        const matches = typeof expectedTlvs === "string" && typeof readback?.tlvs === "string" &&
          readback.tlvs.toLowerCase() === expectedTlvs.toLowerCase();
        if (typeof readback?.tlvs === "string") readback.tlvs = "";
        if (!matches) throw Object.assign(new Error("Thread dataset readback did not match"), {
          code: "DATASET_READBACK_MISMATCH", result: { outcome: "partial_or_unknown" },
        });
      }
    }
    const outcome = result?.restore?.result || result?.result || {};
    const logRestoreResult = (label, value) => {
      const settingStatuses = Object.entries(value?.settings || {}).map(([key, state]) =>
        `${safeDiagnosticToken(key)}:${safeDiagnosticToken(state)}`).join(",") || "none";
      log(`Restore result ${label}: outcome=${safeDiagnosticToken(value?.outcome)} device=${safeDiagnosticToken(value?.device)} wifi=${safeDiagnosticToken(value?.wifi)} dataset=${safeDiagnosticToken(value?.dataset)} settings=${settingStatuses}`);
      const warningKeys = Object.keys(value?.warnings || {}).map(safeDiagnosticToken);
      if (warningKeys.length) log(`Restore skipped entries: ${warningKeys.join(",")}`);
    };
    if (stageOneOutcome) logRestoreResult("setup", stageOneOutcome);
    logRestoreResult(staged ? "thread" : "selected", outcome);
    const verifiedSections = [];
    if (selected.device) verifiedSections.push("Device settings");
    if (selected.advanced_thread) verifiedSections.push("Advanced Thread settings");
    if (selected.wifi) verifiedSections.push("Wi-Fi settings");
    if (selected.active_thread_dataset) verifiedSections.push("Thread dataset");
    const warnings = outcome.warnings && Object.keys(outcome.warnings).length ? ` Review: ${Object.keys(outcome.warnings).join(", ")}.` : "";
    const message = outcome.outcome === "applied"
      ? `Restore complete. ${verifiedSections.length ? `${verifiedSections.join(", ")} saved and verified.` : "The selected sections were saved and verified."}${warnings ? " Some unsupported backup entries were skipped; see the technical log." : ""}`
      : "The restore response did not confirm completion. Check the device before trying again.";
    $("restore-dialog-status").textContent = message;
    $("backup-status").textContent = message;
    status(message);
    closeRestoreDialog({ force: true });
    selectTab("settings", { internal: true });
    requestAnimationFrame(() => $("backup-status").scrollIntoView({ behavior: "smooth", block: "center" }));
  } catch (error) {
    const outcome = error?.result?.restore?.result?.outcome || error?.result?.outcome;
    const serviceResult = error?.result?.restore?.result || error?.result;
    const diagnostic = serviceResult?.diagnostic;
    if (diagnostic && typeof diagnostic === "object") {
      log(`Restore detail: outcome=${safeDiagnosticToken(serviceResult.outcome)} phase=${safeDiagnosticToken(diagnostic.phase)} section=${safeDiagnosticToken(diagnostic.section)} reason=${safeDiagnosticToken(diagnostic.reason)} code=${safeDiagnosticToken(diagnostic.code)}`);
    }
    if (serviceResult?.outcome) {
      const settingStatuses = Object.entries(serviceResult.settings || {}).map(([key, state]) =>
        `${safeDiagnosticToken(key)}:${safeDiagnosticToken(state)}`).join(",") || "none";
      log(`Restore result: outcome=${safeDiagnosticToken(serviceResult.outcome)} device=${safeDiagnosticToken(serviceResult.device)} wifi=${safeDiagnosticToken(serviceResult.wifi)} dataset=${safeDiagnosticToken(serviceResult.dataset)} settings=${settingStatuses}`);
    }
    const readinessFailure = error?.readinessPreflight === true;
    const message = error?.settingsSaved
      ? stageOneConfirmed
        ? "Setup settings were saved, but automatic restart, reconnection or verification did not finish. Use Connect in Settings to inspect the same Dongle-M. The restore will not be replayed."
        : settingsSaveFailureMessage(error)
      : readinessFailure && error?.code === "READINESS_FAULT_HOLD"
      ? "The Thread radio is in recovery mode. No restore has started. Deselect Active Thread dataset to restore other selected settings, or resolve the radio recovery before restoring the dataset."
      : readinessFailure && error?.code === "READINESS_UNSUPPORTED"
        ? "This firmware cannot check Thread readiness, so no restore has started. Deselect Active Thread dataset to restore the other selected sections, or use firmware that supports USB dataset readiness."
      : readinessFailure && error?.code === "READINESS_BACKBONE_REQUIRED"
        ? "No Thread restore has started. Connect Ethernet or select Wi-Fi configuration before restoring the Thread network."
      : readinessFailure
        ? "Thread readiness could not be confirmed, so no restore has started. Retry the check or deselect Active Thread dataset to restore the other selected sections."
      : stageOneConfirmed && outcome === "failed_rolled_back"
      ? "Device settings were restored, but the Thread network was not. The device confirmed the previous Thread state was restored."
      : stageOneConfirmed && outcome === "rejected_before_mutation"
        ? "Device settings were restored, but the Thread restore was rejected before changing the network. Reconnect to the same Dongle-M and continue when it is ready."
      : stageOneConfirmed && (outcome === "partial_or_unknown" || error?.code === "OPERATION_FAILED" || error?.code === "DATASET_READBACK_MISMATCH")
        ? "Device settings were restored, but the Thread restore may have changed the network. Check the device before trying again."
      : stageOneConfirmed
        ? "Device settings were restored, but the Thread network is still pending. Reconnect to the same Dongle-M and continue when it is ready."
      : outcome === "rejected_before_mutation" || error?.code === "THREAD_UNAVAILABLE"
      ? error?.code === "THREAD_UNAVAILABLE" ? "The Thread network is not ready. No settings were changed; connect the Dongle-M to Ethernet or Wi-Fi, then try again." : "The restore was rejected before any settings changed. Review the selected sections and try again."
      : outcome === "failed_rolled_back" ? "The restore failed, and the device confirmed it restored the previous settings. You can try again."
        : error?.code === "READINESS_TIMEOUT" || error?.code === "RESTORE_CANCELLED" || error?.code === "RCP_FAULT_HOLD" || error?.code === "DEVICE_IDENTITY_CHANGED" || error?.code === "DATASET_READBACK_MISMATCH"
        ? "Some settings were restored, but the Thread network is still pending. Reconnect to the same Dongle-M and continue when it is ready."
        : outcome === "partial_or_unknown" || error?.code === "OPERATION_FAILED"
          ? "The restore may have changed some settings. Reconnect and check the device before trying again."
          : `The restore outcome is uncertain (${error?.code || "connection error"}). Reconnect and check the device before trying again.`;
    $("restore-dialog-status").textContent = message;
    $("backup-status").textContent = message;
    log(`Restore stopped (${error?.code || error?.name || "error"}); the final request will not be repeated.`);
    const confirmedNoMutation = !stageOneConfirmed && (readinessFailure || outcome === "rejected_before_mutation" || outcome === "failed_rolled_back");
    if (!confirmedNoMutation) {
      if (pendingRestore) clearBackupSecrets(pendingRestore);
      pendingRestore = null;
    }
  } finally {
    if (payload) clearBackupSecrets(payload);
    payload = null;
    restoreBusy = false;
    $("restore-cancel-wait").classList.add("hidden");
    refresh();
  }
});

function showInstallDecision(discovery) {
  const guidance = installBackupGuidance({
    discovery, mode: currentModeValue(), firmwareVersion: currentDeviceIdentity?.firmware_version || "",
    negotiationTimedOut: discovery.legacyTimeout === true,
  });
  $("install-title").textContent = guidance.title;
  $("install-message").textContent = guidance.message;
  $("install-retry").hidden = !guidance.retryVisible;
  $("install-continue").textContent = guidance.continueLabel;
  $("install-dialog-status").textContent = "";
  return new Promise((resolve) => {
    installResolver = resolve;
    $("install-dialog").showModal();
    $("install-continue").focus();
  });
}
function resolveInstallDecision(action) {
  const resolve = installResolver;
  installResolver = null;
  $("install-dialog").close();
  if (resolve) resolve(action);
}
$("install-continue").addEventListener("click", () => resolveInstallDecision("continue"));
$("install-retry").addEventListener("click", () => resolveInstallDecision("retry"));
$("install-cancel").addEventListener("click", () => resolveInstallDecision("cancel"));
$("install-dialog").addEventListener("cancel", (event) => { event.preventDefault(); resolveInstallDecision("cancel"); });
$("install-dialog").addEventListener("close", () => { $("install-retry").hidden = true; });

async function getInstallChoice() {
  while (true) {
    managementNegotiationTimedOut = false;
    const result = await discoverManagement(async () => {
      status("Connecting to your device…", { record: false });
      await ensureManagement();
      status("Checking backup support…", { record: false });
      return currentCapabilities;
    });
    if (result.state === "unavailable" && managementNegotiationTimedOut) result.legacyTimeout = true;
    if (result.cancelled) return { action: "cancel" };
    if (result.state === "compatible" && result.backupAvailable) {
      const choice = await openBackupDialog("install");
      if (choice.action === "backup") return { action: "continue", backupCreated: true };
      if (choice.action === "skip") return { action: "continue", backupCreated: false };
      return { action: "cancel" };
    }
    if (result.state === "compatible") {
      const action = await showInstallDecision({ state: "unsupported" });
      if (action === "continue") return { action: "continue", backupCreated: false };
      if (action === "retry") continue;
      return { action: "cancel" };
    }
    if (result.state === "unsupported") {
      const action = await showInstallDecision(result);
      if (action === "continue") return { action: "continue", backupCreated: false };
      return { action: "cancel" };
    }
    if (result.state === "unavailable") {
      log(`Settings check unavailable (${result.error?.code || result.error?.name || "connection error"}); firmware remains eligible for the selected install method.`);
      const action = await showInstallDecision(result);
      if (action === "continue") return { action: "continue", backupCreated: false };
      if (action === "retry") {
        if (connection?.transport) await disconnectManagement("RETRY_SETTINGS_CHECK");
        continue;
      }
      return { action: "cancel" };
    }
  }
}

const formatMiB = (n) => `${(n / 1024 / 1024).toFixed(2)} MiB`;
async function decodeFirmware(bytes, source, board) {
  if (isDmpkg1(bytes)) {
    if (!board.supportsEmbeddedRcp) {
      throw new Error(`DMPKG1 packages are only supported for Sonoff Dongle-M, not ${board.label}.`);
    }
    status("Checking the firmware package…", { record: false });
    const firmware = await parseDmpkg1(bytes, selection());
    status("Firmware package checked.", { record: false });
    return firmware;
  }
  const firmware = parseLegacyRaw(bytes, { mode: currentModeValue(), forceRcp: false }, board);
  await validateImageForOperation(bytes, currentMode(), board);
  status(`${source} ready for ${currentModeValue() === "fresh" ? "Fresh installation" : "Upgrade"}.`, { record: false });
  return firmware;
}

async function getFirmware(board) {
  if (developerMode) {
    const file = $("developer-file").files[0];
    if (!file) throw new Error("Choose a firmware image.");
    return decodeFirmware(new Uint8Array(await file.arrayBuffer()), file.name, board);
  }
  const boardManifest = currentBoardManifest();
  const firmwareSelection = boardManifest?.packages ? selection() : { ...selection(), forceRcp: false };
  const record = selectPublishedPackage(releaseManifest, firmwareSelection, currentBoardId());
  const url = new URL(record.file, window.location.href);
  if (url.origin !== window.location.origin) throw new Error("Firmware must be hosted on this site.");
  status("Downloading firmware…", { record: false });
  const response = await fetch(url, { cache: "no-store" });
  if (!response.ok) throw new Error("Firmware download failed. Check your connection and try again.");
  const data = await response.arrayBuffer();
  status("Checking the firmware file…", { record: false });
  if ((await sha256(data)).toLowerCase() !== record.sha256.toLowerCase()) throw new Error("The firmware file did not pass its integrity check. Nothing was written.");
  return decodeFirmware(new Uint8Array(data), "Firmware", board);
}

async function chooseSerialPort() {
  const manager = getConnection();
  if (manager.selectedPort) return manager.selectedPort;
  if (preferredPort) return preferredPort;
  if (!navigator.serial) throw new Error("USB serial is not available in this browser.");
  preferredPort = await requestPreviouslyApprovedPort(navigator.serial);
  return preferredPort;
}

function setProgress(value) {
  const percent = Math.max(0, Math.min(100, Math.round(value)));
  $("progress").value = percent;
  $("progress-value").textContent = `${percent}%`;
}

async function monitorInstalledRadio(target, { requested = false, submitRequest = false, transactionId: knownTransactionId = null, baseline: knownBaseline = null } = {}) {
  let transactionId = knownTransactionId;
  let baseline = knownBaseline;
  let requestAcknowledged = false;
  try {
    if (submitRequest) {
      status("Connecting to request the MG24 radio update…", { record: false });
      await ensureManagement();
      if (!hasCapability("rcp_update")) throw Object.assign(new Error("The installed firmware cannot accept the radio update request."), { code: "UNSUPPORTED_OPERATION" });
      const before = await rpc("rcp.get_status", {}, 5000);
      baseline = rcpTransactionFingerprint(before);
      if (/^[0-9a-f]{64}$/i.test(before?.target_id || "")) transactionId = before.target_id.toLowerCase();
      const result = await rpc("rcp.request_update", {}, 5000);
      const confirmedTransactionId = result?.transaction_id;
      if (result?.restart_after_close !== true || !/^[0-9a-f]{64}$/i.test(confirmedTransactionId || "")) {
        throw Object.assign(new Error("The update request was not confirmed by the device."), { code: "UPDATE_REQUEST_UNCONFIRMED" });
      }
      if (transactionId && transactionId !== confirmedTransactionId.toLowerCase() ||
          target?.transactionId && target.transactionId.toLowerCase() !== confirmedTransactionId.toLowerCase()) {
        throw Object.assign(new Error("The device recorded a different embedded radio image."), { code: "UPDATE_ID_MISMATCH" });
      }
      transactionId = confirmedTransactionId.toLowerCase();
      requestAcknowledged = true;
      await reconnectExistingRestart({ reason: "RCP_UPDATE_REQUESTED", panel: "post-install-message" });
    }
    const outcome = await monitorRcpReadiness({
      requested, target, transactionId: transactionId || target?.transactionId || null,
      baseline: requestAcknowledged ? null : baseline,
      readStatus: async () => {
        await ensureManagement();
        const observed = await rpc("rcp.get_status", {}, 5000);
        radioProgrammingActive = observed?.programming_active === true;
        refresh();
        return observed;
      },
      onState: (state) => {
        if (state.kind === "active") status("The MG24 radio is being updated or verified. Keep power and USB connected…", { record: false });
        else if (state.kind === "waiting") status("Checking MG24 radio readiness…", { record: false });
        const observed = state.status;
        if (observed) {
          const phase = safeDiagnosticToken(observed.transaction_phase || "none");
          const request = safeDiagnosticToken(observed.transaction_request || "none");
          const attempts = Number.isInteger(observed.transaction_attempts) ? observed.transaction_attempts : "unknown";
          const lastError = Number.isInteger(observed.transaction_last_error) ? observed.transaction_last_error : "unknown";
          const transaction = typeof observed.transaction_id === "string" && /^[0-9a-f]{64}$/i.test(observed.transaction_id)
            ? observed.transaction_id.slice(0, 12) : "unavailable";
          const identity = formatCachedRcpIdentity(observed);
          log(`Radio manager status: phase=${phase} request=${request} attempts=${attempts} last_error=${lastError} transaction=${transaction} cached_identity=${identity} programming_active=${observed.programming_active === true}`);
        }
      },
      onError: (code) => {
        status("Waiting to reconnect and check MG24 radio status. Keep power and USB connected…", { record: false });
        log(`Radio status check deferred (${safeDiagnosticToken(code)}).`);
      },
    });
    if (outcome.kind === "ready") return { state: "ready", verified: true, observed: outcome.status, transactionId, baseline, requestAcknowledged };
    if (outcome.kind === "exhausted") return { state: "exhausted", verified: false, observed: outcome.status, transactionId, baseline, requestAcknowledged };
    return { state: "unconfirmed", verified: false, transactionId, baseline, requestAcknowledged };
  } catch (error) {
    log(`Radio outcome not confirmed (${safeDiagnosticToken(error?.code || error?.name || "connection_error")}).`);
    return { state: "unconfirmed", verified: false, error, transactionId, baseline, requestAcknowledged };
  }
}

async function prepareSettingsAfterInstall({ verified, rcpRequested, backupCreated, resetConfirmed, connectionAttempted = false }) {
  let connected = false;
  try {
    if (resetConfirmed && !isConnected() && !connectionAttempted) connected = await connectForSettings({ duringInstall: true });
    else if (isConnected()) { await ensureManagement(); await loadSettings(); connected = true; }
  } catch (error) {
    managementStatus(`${friendlyConnectionError(error)} You can try Connect again in Settings.`);
  }
  selectTab("settings", { internal: true });
  $("post-install").classList.remove("hidden");
  const outcome = postInstallState({
    imageVerified: true,
    resetConfirmed: verified,
    rcpRequested: true,
    rcpVerified: Boolean(lastFirmware?.rcpVerified),
    radioState: lastFirmware?.radioState,
  });
  $("post-reconnect").hidden = connected && outcome !== "rcp-unconfirmed" && outcome !== "rcp-exhausted" && outcome !== "restart-unconfirmed";

  if (!verified) {
    $("post-install-title").textContent = "Installation needs checking";
    $("post-install-message").textContent = "The firmware was written, but the restart was not confirmed. Keep the Dongle-M powered and use Connect in Settings to check it.";
    status("Firmware write was verified, but restart is not confirmed.");
  } else if (lastFirmware?.radioState === "exhausted") {
    $("post-install-title").textContent = "Radio recovery needs attention";
    $("post-install-message").textContent = "The firmware's bounded MG24 recovery attempts were exhausted. The radio was not confirmed ready. Keep the Dongle-M powered; Settings remains available for safe fault-hold management.";
    status("Firmware installed. MG24 recovery attempts were exhausted.");
  } else if (!lastFirmware?.rcpVerified) {
    $("post-install-title").textContent = "Radio status not confirmed";
    $("post-install-message").textContent = "The ESP32 firmware is installed, but MG24 readiness remains unconfirmed. Keep power and USB connected. Check radio status again to read the cached result; no update request will be repeated.";
    status("Firmware installed. MG24 readiness remains unconfirmed.");
  } else {
    $("post-install-title").textContent = "Installation complete";
    $("post-install-message").textContent = backupCreated
      ? "Your backup file was downloaded. Connect to manage settings, then choose Restore backup if you want to apply it."
      : "Installation complete. You can now configure your Dongle-M.";
    status(rcpRequested ? "Installation complete. The MG24 update was verified." : "Installation complete. You can now configure your Dongle-M.");
  }
  if (!connected) {
    $("post-reconnect").hidden = false;
  }
  $("post-reconnect").textContent = outcome === "rcp-unconfirmed" || outcome === "rcp-exhausted"
    ? connected ? "Check radio status" : "Reconnect to check radio status"
    : "Connect to your Dongle-M";
}

async function flash() {
  if (!$("confirm").checked || !ui.beginOperation("install")) return;
  const board = currentBoardSpec();
  refresh();
  setProgress(0);
  $("cancel-operation").classList.remove("hidden");
  status("Connecting to your device…", { record: false });
  let loaderTransport = null;
  let firmware = null;
  let chosen = null;
  let backupCreated = false;
  let imageVerified = false;
  let resetConfirmed = false;
  let port = null;
  try {
    if (!navigator.serial) throw new Error("Use desktop Chrome or Edge over HTTPS to connect by USB.");
    if (board.supportsUsbManagement) {
      const gate = await getInstallChoice();
      if (gate.action !== "continue") {
        status("Installation cancelled. Nothing was changed.");
        return;
      }
      backupCreated = gate.backupCreated;
    }
    chosen = selection();
    status("Preparing the firmware…", { record: false });
    firmware = await getFirmware(board);
    port = await chooseSerialPort();
    preferredPort = port;
    if (connection?.transport) {
      status(`Preparing your ${board.label} for installation…`, { record: false });
      await disconnectManagement("FLASH_HANDOFF");
    }
    const transport = new Transport(port, true);
    loaderTransport = transport;
    const terminal = { clean() {}, writeLine(text) { log(text); }, write(text) { if (String(text).trim()) log(text); } };
    const loader = new ESPLoader({ transport, baudrate: 115200, terminal, debugLogging: false });
    status("Connecting to your device…", { record: false });
    const chip = await loader.main();
    if (!board.matchesChip(chip)) {
      throw new Error(`Connected chip (${chip}) does not match selected ${board.label} (${board.expectedChip}). No firmware was written.`);
    }
    status("Installing firmware…", { record: false });
    const fileArray = firmware.segments.map((segment) => ({ data: segment.data, address: segment.address }));
    const progress = createFlashProgress(fileArray);
    await programAfterPreflight({
      loader, segments: fileArray, destructive: currentMode().destructive, status: (message) => status(message, { record: false }),
      writeOptions: {
        fileArray, eraseAll: false, compress: true,
        flashMode: "keep",
        flashFreq: "keep",
        flashSize: "keep",
        reportProgress(index, written, total) { setProgress(progress.report(index, written, total)); },
      },
    });
    setProgress(progress.verified());
    imageVerified = true;
    status(`Firmware installed and checked. Restarting your ${board.label}…`, { record: false });
    if (board.useWatchdogReset) {
      await esp32s3WatchdogReset(loader);
    } else {
      await loader.after("custom_reset", false, board.resetSequence);
    }
    resetConfirmed = true;
  } catch (error) {
    const message = error?.name === "FlashPreflightError"
      ? "The device check stopped the installation before any erase or write. Follow the recovery guidance in the details below."
      : `Could not complete installation. ${error?.message || "Check the connection and try again."}`;
    status(message);
    if (error?.message && error.name === "FlashPreflightError") log(error.message);
  } finally {
    if (loaderTransport) {
      try { await loaderTransport.disconnect(); }
      catch (error) { log(`Firmware connection close issue (${error?.name || "error"}).`); }
    }
    if (connection?.transport) {
      try { await disconnectManagement("FLASH_COMPLETE"); }
      catch (error) { log(`USB close issue (${error?.name || "error"}).`); }
    }
    $("cancel-operation").classList.add("hidden");
    if (imageVerified && board.supportsUsbManagement) {
      const legacyPackage = Boolean(firmware?.manifest?.rcp);
      const rcpRequested = Boolean(chosen?.forceRcp);
      const rcpTarget = legacyPackage
        ? { version: firmware.manifest.rcp.firmware_version, baud: firmware.manifest.rcp.expected_uart_baud,
            transactionId: firmware.manifest.rcp.storage_image_sha256 }
        : { version: "2.4.4", baud: 115200, transactionId: null };
      lastFirmware = { mode: chosen?.mode, rcpRequested, rcpTarget, rcpVerified: false, radioState: "unconfirmed", backupCreated };
      if (resetConfirmed) {
        const outcome = await monitorInstalledRadio(rcpTarget, { requested: rcpRequested, submitRequest: rcpRequested });
        lastFirmware.radioState = outcome.state;
        lastFirmware.rcpVerified = outcome.verified;
        lastFirmware.transactionId = outcome.transactionId;
        lastFirmware.transactionBaseline = outcome.baseline;
        lastFirmware.requestAcknowledged = outcome.requestAcknowledged;
      }
      await prepareSettingsAfterInstall({ verified: resetConfirmed, rcpRequested, backupCreated, resetConfirmed, connectionAttempted: false });
    } else if (imageVerified) {
      status(`${board.label} firmware installed and verified. If it does not restart automatically, unplug and reconnect USB-C.`);
    } else if (resetConfirmed) {
      status("Installation finished.");
    }
    ui.endOperation("install");
    refresh();
  }
}
$("flash").addEventListener("click", () => { void flash(); });
$("cancel-operation").addEventListener("click", () => {
  if (connection?.startPromise) void connection.cancelStart();
  if (installResolver) resolveInstallDecision("cancel");
  if (backupResolver) settleBackupDialog("cancel");
});

$("post-reconnect").addEventListener("click", async () => {
  if (!ui.beginOperation("settings")) return;
  refresh();
  try {
    status("Connecting to your Dongle-M…", { record: false });
    const connected = await connectForSettings({ duringInstall: true });
    if (!connected) return;
    if (lastFirmware && lastFirmware.radioState !== "ready") {
      const result = await monitorInstalledRadio(lastFirmware.rcpTarget, {
        requested: lastFirmware.rcpRequested, submitRequest: false,
        transactionId: lastFirmware.transactionId,
        baseline: lastFirmware.requestAcknowledged ? null : lastFirmware.transactionBaseline,
      });
      lastFirmware.radioState = result.state;
      lastFirmware.transactionId = result.transactionId || lastFirmware.transactionId;
      lastFirmware.transactionBaseline = result.baseline || lastFirmware.transactionBaseline;
      lastFirmware.requestAcknowledged = result.requestAcknowledged || lastFirmware.requestAcknowledged;
      if (result.verified) {
        lastFirmware.rcpVerified = true;
        $("post-install-title").textContent = "Installation complete";
        $("post-install-message").textContent = lastFirmware.rcpRequested
          ? "The requested MG24 update is verified. You can now configure your Dongle-M."
          : "The MG24 radio is ready. You can now configure your Dongle-M.";
        status("Installation complete. The MG24 radio is ready.");
      } else if (result.state === "exhausted") {
        $("post-install-title").textContent = "Radio recovery needs attention";
        $("post-install-message").textContent = "The firmware's bounded MG24 recovery attempts were exhausted. Keep the Dongle-M powered; Settings remains available for safe fault-hold management.";
      } else {
        $("post-install-message").textContent = "MG24 readiness is still unconfirmed. No update request was repeated. Check radio status again later.";
        status("The radio outcome remains unconfirmed.");
      }
      $("post-reconnect").hidden = lastFirmware.radioState === "ready";
    }
  } finally {
    ui.endOperation("settings");
    refresh();
  }
});

$("restore-dialog").addEventListener("close", () => {
  if (!restoreBusy) {
    ui.endOperation("restore");
    refresh();
  }
});

async function loadManifest() {
  try {
    const response = await fetch("./firmware.json", { cache: "no-store" });
    if (!response.ok) throw new Error("Firmware is not available right now.");
    const manifest = await response.json();
    if (!manifest.version || (!manifest.boards && !manifest.packages && (!manifest.full?.file || !manifest.upgrade?.file))) {
      throw new Error("Firmware details could not be checked.");
    }
    releaseManifest = manifest;
    $("release").textContent = `Firmware available: ${manifest.version}.`;
    status("Ready.", { record: false });
  } catch (error) {
    $("release").textContent = error.message || "Firmware is not available right now.";
    status("Firmware is unavailable. Try again later.", { record: false });
  }
  refresh();
}

function updateBackupControlsForInitialState() {
  for (const [name, button, panel] of [
    ["flash", $("flash-tab"), $("flash-panel")], ["settings", $("settings-tab"), $("settings-panel")],
  ]) {
    button.setAttribute("aria-selected", String(name === ui.tab));
    button.tabIndex = name === ui.tab ? 0 : -1;
    panel.hidden = name !== ui.tab;
  }
}

$("board").addEventListener("change", () => {
  $("confirm").checked = false;
  refresh();
});

updateBackupControlsForInitialState();
refresh();
void loadManifest();
