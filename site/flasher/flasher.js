import { ESPLoader, Transport } from "./vendor/esptool-js/bundle.js";
import { DongleUsbConnection } from "../shared/dongle-usb-connection.mjs";
import { downloadBackup, restoreBackup } from "../shared/dongle-usb-backup.mjs";
import { isDmpkg1, parseDmpkg1, parseLegacyRaw, selectPublishedPackage, sha256 } from "./dmpkg.mjs";
import { programAfterPreflight } from "./flash-preflight.mjs";
import { createFlashProgress } from "./flash-progress.mjs";
import { discoverManagement, resolveInstallationGate } from "./installation-flow.mjs";
import "../br/backup_crypto.js";

const $ = (id) => document.getElementById(id);
const modeInputs = [...document.querySelectorAll('input[name="mode"]')];
const developerMode = new URLSearchParams(window.location.search).get("developer") === "1";
const MODE = { fresh: { label: "Fresh installation", destructive: true }, upgrade: { label: "Upgrade", destructive: false } };
let releaseManifest = null;
let busy = false;
let connection = null;
let currentCapabilities = null;
let lastFirmware = null;
let savedBackup = null;
let gateResolver = null;
let rcpRequestSubmitted = false;

const log = (message) => {
  const time = new Date().toLocaleTimeString();
  $("log").textContent += `[${time}] ${String(message)}\n`;
  $("log").scrollTop = $("log").scrollHeight;
};
const status = (message) => { $("status").textContent = message; log(message); };
const managementStatus = (message) => { $("management-status").textContent = message; };
const currentModeValue = () => modeInputs.find(i => i.checked).value;
const currentMode = () => MODE[currentModeValue()];
const selection = () => ({ mode: currentModeValue(), forceRcp: $("include-rcp").checked });
const rpc = (operation, payload = {}, timeout) => {
  if (!connection?.transport) throw new Error("USB management is not connected");
  return connection.transport.request(operation, payload, timeout);
};

function refresh() {
  const mode = currentMode();
  const developerFile = developerMode && $("developer-file").files.length > 0;
  $("developer-details").hidden = !developerMode;
  $("mode-warning").innerHTML = mode.destructive
    ? "Fresh installation <strong>erases all ESP32 flash</strong> and clears existing network and Thread settings. Use this for first-time installation or when replacing stock Sonoff ESP32 firmware."
    : "Upgrade is <strong>only for devices already running Scoobler OpenThread Border Router firmware</strong>. It writes the validated partition table, both application slots and Web storage while preserving supported settings. Use Fresh installation when replacing stock Sonoff firmware.";
  $("confirmation-label").lastChild.textContent = mode.destructive
    ? " I understand this erases all ESP32 settings, and have backed up my Thread dataset if one exists."
    : " This device already runs Scoobler OpenThread Border Router firmware, and I have backed up my Thread dataset.";
  $("flash").disabled = busy || !$("confirm").checked || (developerMode ? !developerFile : !releaseManifest);
  $("connect-manage").disabled = busy || Boolean(connection?.transport);
  $("disconnect-manage").disabled = busy || !connection?.transport;
}

modeInputs.forEach(i => i.addEventListener("change", () => {
  $("confirm").checked = false;
  refresh();
}));
$("developer-file").addEventListener("change", refresh);
$("confirm").addEventListener("change", refresh);

function addConnectionListeners(manager) {
  manager.on("attempt-started", (detail) => status(`Connecting to USB management (attempt ${detail.attempt})…`));
  manager.on("attempt-stage", (detail) => {
    if (detail.stage === "activation-written") status("Checking the device’s management capabilities…");
    else if (detail.stage === "hello-ack-received") status("Management connection negotiated.");
  });
  manager.on("recovery-wait-started", (detail) => status(`Recovering USB connection (${detail.delay_ms / 1000}s bounded wait)…`));
  manager.on("attempt-failed", (detail) => log(`USB attempt ${detail.attempt} did not complete (${detail.code}; ${detail.stage || "stage unknown"}).`));
  manager.on("connected", () => log("USB management session ready."));
  manager.on("connection-error", (error) => log(`USB read issue: ${error?.code || error?.name || "transport error"}.`));
  manager.on("connect-error", (error) => log(`Automatic reconnect could not complete (${error?.code || error?.name || "connection error"}).`));
  manager.on("disconnected", (reason) => log(`USB management session closed (${reason}).`));
}

async function ensureManagement() {
  if (connection?.transport?.state === "NEGOTIATED_SESSION") return connection;
  if (!navigator.serial) throw Object.assign(new Error("Web Serial is unavailable. Use desktop Chrome or Edge over HTTPS."), { code: "WEB_SERIAL_UNAVAILABLE" });
  connection = new DongleUsbConnection(navigator.serial);
  addConnectionListeners(connection);
  await connection.start();
  const info = await rpc("device.get_info");
  log(`Device: ${info.product || "unknown"}; firmware ${info.firmware_version || "unknown"}; chip ${info.chip || "unknown"}.`);
  const caps = await rpc("capabilities.get");
  currentCapabilities = caps;
  return connection;
}

async function disconnectManagement(reason = "USER_CLOSED") {
  if (!connection) return;
  const active = connection;
  try { await active.close(reason); }
  finally { currentCapabilities = null; refresh(); }
}

function capabilitySupported(capability) {
  return currentCapabilities?.[capability] === true;
}

async function connectForManagement() {
  if (busy) return;
  try {
    managementStatus("Choose the device’s USB serial port. Connecting and negotiating capabilities…");
    await ensureManagement();
    const device = await rpc("settings.get");
    const wifi = await rpc("wifi.get");
    $("hostname").value = device.device?.hostname || "";
    $("netmode").value = device.device?.netmode || "auto";
    $("wifi-ssid").value = wifi.ssid || "";
    $("wifi-password").value = "";
    $("wifi-clear").checked = false;
    $("management").classList.remove("hidden");
    managementStatus(`Connected to ${device.product || "Sonoff Dongle-M"}; management capabilities negotiated.`);
    refresh();
  } catch (error) {
    const explicitUnsupported = error?.code === "UNSUPPORTED_OPERATION";
    managementStatus(explicitUnsupported
      ? "This firmware confirmed that the requested management operation is unsupported. Firmware installation remains available."
      : `Could not complete settings discovery (${error?.code || error?.message || "connection unavailable"}). This does not establish firmware incompatibility; retry or use the flasher below.`);
    log(`Settings connection failed (${error?.code || error?.message || error}).`);
  }
}

$("connect-manage").addEventListener("click", connectForManagement);
$("disconnect-manage").addEventListener("click", () => disconnectManagement());

$("save-device").addEventListener("click", async () => {
  const changes = { "device.hostname": $("hostname").value.trim(), "device.netmode": $("netmode").value };
  try {
    const result = await rpc("settings.set", { changes });
    $("device-status").textContent = "Saved. Hostname/backbone changes require a reboot.";
    log(`Device settings saved (${Object.keys(result).join(", ") || "restart required"}).`);
  } catch (error) { $("device-status").textContent = `Save failed: ${error.code || error.message || error}`; }
});

$("save-wifi").addEventListener("click", async () => {
  const payload = { ssid: $("wifi-ssid").value };
  const password = $("wifi-password").value;
  if (password) payload.password = password;
  if ($("wifi-clear").checked) payload.clear_password = true;
  try {
    await rpc("wifi.set", payload);
    $("wifi-password").value = "";
    $("wifi-status").textContent = "Wi-Fi settings saved. A reboot is required to apply them.";
    log("Wi-Fi settings saved; password omitted from diagnostics.");
  } catch (error) { $("wifi-status").textContent = `Save failed: ${error.code || error.message || error}`; }
});

$("get-dataset").addEventListener("click", async () => {
  try {
    const value = await rpc("dataset.get");
    $("dataset").value = value.tlvs || "";
    $("dataset-summary").textContent = `Network ${value.network_name || "(name unavailable)"}; channel ${value.channel ?? "unknown"}.`;
    $("dataset-status").textContent = "Active dataset loaded into this page.";
  } catch (error) { $("dataset-status").textContent = `Dataset unavailable: ${error.code || error.message || error}`; }
});
$("save-dataset").addEventListener("click", async () => {
  const tlvs = $("dataset").value.trim();
  if (!tlvs || !window.confirm("Replace the active Thread dataset? This can disconnect Thread devices.")) return;
  try {
    await rpc("dataset.set", { tlvs });
    $("dataset-status").textContent = "Active dataset updated.";
  } catch (error) { $("dataset-status").textContent = `Update failed: ${error.code || error.message || error}`; }
});

function selectedSections() {
  return {
    device: $("backup-device").checked,
    advanced_thread: $("backup-settings").checked,
    wifi: $("backup-wifi").checked,
    active_thread_dataset: $("backup-dataset").checked,
  };
}
function downloadJson(value, filename) {
  const blob = new Blob([JSON.stringify(value, null, 2)], { type: "application/json" });
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement("a"); anchor.href = url; anchor.download = filename; anchor.click();
  setTimeout(() => URL.revokeObjectURL(url), 0);
}
function requireCrypto() {
  if (!window.DongleBackupCrypto) throw new Error("Backup encryption module is unavailable. Retry after reloading this page.");
  return window.DongleBackupCrypto;
}

async function makeBackup() {
  const sections = selectedSections();
  if (!Object.values(sections).some(Boolean)) throw new Error("Select at least one backup section.");
  const backup = await downloadBackup(rpc, sections);
  const crypto = requireCrypto();
  const includeSensitive = sections.wifi || sections.active_thread_dataset;
  const encrypt = $("backup-encrypt").checked && includeSensitive;
  if (includeSensitive && encrypt) {
    const password = $("backup-password").value;
    if (!password || password !== $("backup-password-confirm").value) throw new Error("Enter matching non-empty backup passwords.");
    const sensitive = {};
    if (sections.wifi) {
      const wifi = backup.sections?.wifi;
      if (!wifi || wifi.ssid === undefined || wifi.password === undefined) throw new Error("Wi-Fi backup section is unavailable.");
      sensitive.wifi = { ssid: wifi.ssid, password: wifi.password };
    }
    if (sections.active_thread_dataset) {
      const dataset = backup.sections?.active_thread_dataset;
      if (!dataset?.tlvs) throw new Error("Active dataset backup section is unavailable.");
      sensitive.dataset = dataset.tlvs;
    }
    backup.encrypted_credentials = await crypto.encryptCredentials(sensitive, password);
    if (backup.sections.wifi) { delete backup.sections.wifi.ssid; delete backup.sections.wifi.password; }
    if (backup.sections.active_thread_dataset) delete backup.sections.active_thread_dataset.tlvs;
    $("backup-password").value = ""; $("backup-password-confirm").value = "";
  } else if (includeSensitive && !$("backup-plain-ack").checked) {
    throw new Error("Confirm that you understand the backup contains unencrypted credentials.");
  }
  savedBackup = backup;
  downloadJson(backup, `sonoff-dongle-m-backup-${new Date().toISOString().slice(0, 10)}.json`);
  return backup;
}

$("download-backup").addEventListener("click", async () => {
  $("backup-status").textContent = "Reading selected configuration over the USB management session…";
  try { await makeBackup(); $("backup-status").textContent = "Backup downloaded and verified."; }
  catch (error) { $("backup-status").textContent = `Backup failed: ${error.code || error.message || error}`; }
});

let restoreValue = null;
$("restore-file").addEventListener("change", async () => {
  restoreValue = null; $("restore-options").classList.add("hidden");
  const file = $("restore-file").files?.[0];
  if (!file) return;
  try {
    if (file.size > 1024 * 1024) throw new Error("Choose a backup file smaller than 1 MiB.");
    const parsed = JSON.parse(await file.text());
    if (!['dongle-m-backup', 'esp-br-backup'].includes(parsed.format) || parsed.version !== 1 ||
        (parsed.format === "dongle-m-backup" && !parsed.sections) ||
        (parsed.format === "esp-br-backup" && ![parsed.device, parsed.settings, parsed.wifi, parsed.dataset].some(Boolean))) {
      throw new Error("Unsupported v1 backup format.");
    }
    if (parsed.encrypted_credentials) {
      const password = window.prompt("Enter the backup password to decrypt sensitive sections in this browser:");
      if (password === null) throw new Error("Restore cancelled.");
      const sensitive = await requireCrypto().decryptCredentials(parsed.encrypted_credentials, password);
      if (parsed.format === "esp-br-backup") {
        if (sensitive.dataset) parsed.dataset = { included: true, sensitive: true, tlvs: sensitive.dataset };
        if (sensitive.wifi) parsed.wifi = { included: true, sensitive: true, ssid: sensitive.wifi.ssid, password: sensitive.wifi.password };
      } else {
        parsed.sections = parsed.sections || {};
        if (sensitive.dataset) parsed.sections.active_thread_dataset = { included: true, sensitive: true, tlvs: sensitive.dataset };
        if (sensitive.wifi) parsed.sections.wifi = { included: true, sensitive: true, ssid: sensitive.wifi.ssid, password: sensitive.wifi.password };
      }
    }
    restoreValue = parsed;
    const sections = parsed.sections || {
      device: parsed.device, advanced_thread: parsed.settings,
      wifi: parsed.wifi, active_thread_dataset: parsed.dataset,
    };
    const available = (section, secretKey) => Boolean(section && section.included !== false && section.available !== false &&
      (section[secretKey] !== undefined || ["device", "settings"].includes(secretKey)));
    const availability = {
      device: available(sections.device, "hostname") || Boolean(sections.device),
      settings: Boolean(sections.advanced_thread),
      wifi: available(sections.wifi, "ssid"),
      dataset: available(sections.active_thread_dataset, "tlvs") || Boolean(sections.active_thread_dataset?.active),
    };
    for (const [key, available] of Object.entries(availability)) $("restore-" + key).disabled = !available;
    $("restore-options").classList.remove("hidden");
    $("backup-status").textContent = "Backup opened. Choose the sections to restore.";
  } catch (error) { $("backup-status").textContent = error.message || "Could not open backup."; }
});
$("restore-backup").addEventListener("click", async () => {
  if (!restoreValue) return;
  const restore = {
    device: $("restore-device").checked, settings: $("restore-settings").checked,
    wifi: $("restore-wifi").checked, dataset: $("restore-dataset").checked,
  };
  if (!Object.values(restore).some(Boolean)) { $("backup-status").textContent = "Select at least one available section."; return; }
  if (restore.dataset && !window.confirm("Restore the Active Thread dataset? This can disconnect Thread devices.")) return;
  try {
    $("backup-status").textContent = "Transferring and validating restore data…";
    const result = await restoreBackup(rpc, { ...restoreValue, restore });
    $("backup-status").textContent = `Restore completed. ${JSON.stringify(result.restore?.result || result)}`;
  } catch (error) {
    $("backup-status").textContent = `Restore failed or outcome unknown: ${error.code || error.message || error}. Do not retry if commit outcome is uncertain; reconnect and inspect settings first.`;
  }
});

const formatMiB = (n) => (n / 1024 / 1024).toFixed(2) + " MiB";
async function decodeFirmware(bytes, source, publishedPackage = false) {
  if (isDmpkg1(bytes)) {
    status("Validating package structure and every flash-segment checksum…");
    const firmware = await parseDmpkg1(bytes, selection());
    status(`Validated ${firmware.variant} package with ${firmware.segments.length} explicit ESP32 segments.`);
    return firmware;
  }
  const firmware = parseLegacyRaw(bytes, { ...selection(), forceRcp: false });
  status(`${source} validated as a ${currentModeValue() === "fresh" ? "Full" : "Upgrade"} ESP32 image.`);
  return firmware;
}

async function getFirmware() {
  if (developerMode) {
    const file = $("developer-file").files[0];
    if (!file) throw Error("Choose a firmware image");
    const bytes = new Uint8Array(await file.arrayBuffer());
    status(`Loaded developer image ${file.name}, ${formatMiB(bytes.length)}`);
    return decodeFirmware(bytes, "Developer image");
  }
  if (releaseManifest.packages) {
    const record = selectPublishedPackage(releaseManifest, selection());
    const url = new URL(record.file, window.location.href);
    if (url.origin !== window.location.origin) throw Error("Firmware URL must be hosted on this site");
    status(`Downloading ${record.file}…`);
    const response = await fetch(url, { cache: "no-store" });
    if (!response.ok) throw Error(`Firmware download failed (${response.status})`);
    const data = await response.arrayBuffer();
    status(`Verifying SHA-256 of ${formatMiB(data.byteLength)} image…`);
    if ((await sha256(data)).toLowerCase() !== record.sha256.toLowerCase()) throw Error("SHA-256 mismatch: refusing to flash firmware");
    return decodeFirmware(new Uint8Array(data), "Published package", true);
  }
  const record = selectPublishedPackage(releaseManifest, { ...selection(), forceRcp: false });
  const url = new URL(record.file, window.location.href);
  if (url.origin !== window.location.origin) throw Error("Firmware URL must be hosted on this site");
  status(`Downloading ${record.file}…`);
  const response = await fetch(url, { cache: "no-store" });
  if (!response.ok) throw Error(`Firmware download failed (${response.status})`);
  const data = await response.arrayBuffer();
  status(`Verifying SHA-256 of ${formatMiB(data.byteLength)} image…`);
  if ((await sha256(data)).toLowerCase() !== record.sha256.toLowerCase()) throw Error("SHA-256 mismatch: refusing to flash firmware");
  return decodeFirmware(new Uint8Array(data), "Published firmware");
}

function showInstallGate(title, message, allowBackup, includeBusy = true) {
  $("gate-title").textContent = title;
  $("gate-message").textContent = message;
  $("gate-backup").hidden = !allowBackup;
  $("gate-skip").hidden = !includeBusy;
  $("gate-cancel").hidden = !includeBusy;
  $("install-gate").classList.remove("hidden");
  return new Promise((resolve) => { gateResolver = resolve; });
}
function hideInstallGate() { $("install-gate").classList.add("hidden"); }
function gateDecision(value) { if (!gateResolver) return; const resolve = gateResolver; gateResolver = null; hideInstallGate(); resolve(value); }
$("gate-backup").addEventListener("click", async () => {
  gateDecision("backup");
});
$("gate-skip").addEventListener("click", () => gateDecision("without-backup"));
$("gate-cancel").addEventListener("click", () => gateDecision("cancel"));

async function waitInstallChoice({ compatible, backupAvailable, discovery }) {
  return resolveInstallationGate({
    discovery: { state: discovery, backupAvailable: compatible && backupAvailable },
    createBackup: makeBackup,
    choose: async ({ discovery: state, backupAvailable: canBackup, backupError }) => {
      const message = backupError
        ? `Backup failed or was cancelled: ${backupError.code || backupError.message || backupError}. Retry, continue explicitly without a backup, or cancel installation.`
        : canBackup
          ? "Compatible USB management is available. Save an optional backup before flashing, explicitly continue without one, or cancel."
          : state === "unsupported"
            ? "This firmware confirmed that the requested management capability is unsupported. You may continue with installation without a USB backup."
            : "USB management capability discovery was unsuccessful. This does not mean the firmware is incompatible. Retry connection later, continue without a backup, or cancel.";
      return showInstallGate("Before firmware installation", message, canBackup);
    }
  });
}

async function discoverForInstall() {
  const result = await discoverManagement(async () => {
    await ensureManagement();
    return currentCapabilities;
  });
  if (result.state === "unsupported") log("Management is confirmed unsupported by the negotiated capability response.");
  if (result.state === "unavailable") log(`Management capability discovery unavailable (${result.error?.code || result.error?.message || result.error}); this is not treated as an incompatibility result.`);
  return { compatible: result.state === "compatible", backupAvailable: result.backupAvailable,
    discovery: result.state, error: result.error, cancelled: result.cancelled };
}

async function flash() {
  if (busy || !$("confirm").checked) return;
  busy = true; refresh(); $("progress").value = 0; $("cancel-operation").classList.remove("hidden");
  let transport = null;
  let chosen = null;
  try {
    if (!navigator.serial) throw Error("Web Serial is unavailable. Use desktop Chrome or Edge over HTTPS.");
    status("Establishing USB management communication and discovering capabilities before installation…");
    const discovery = await discoverForInstall();
    if (discovery.cancelled) { status("USB port selection was cancelled. No firmware operation was started."); return; }
    const choice = await waitInstallChoice(discovery);
    if (!choice.proceed) { status("Installation cancelled before any flash operation."); return; }
    chosen = selection();
    const firmware = await getFirmware();
    if (connection?.transport) {
      status("Closing USB management cleanly and releasing the serial port to firmware installation…");
      await disconnectManagement("FLASH_HANDOFF");
    }
    const port = connection?.selectedPort;
    if (!port) throw Error("The selected USB serial port is no longer available. Reconnect and retry.");
    transport = new Transport(port, true);
    const terminal = { clean() {}, writeLine(text) { log(text); }, write(text) { if (String(text).trim()) log(text); } };
    const loader = new ESPLoader({ transport, baudrate: 115200, terminal, debugLogging: false });
    const chip = await loader.main();
    status(`ESP32 ROM connection ready (${chip}).`);
    const chipMatch = String(chip).match(/\bESP32(?:[-_]?([SCHP]\d+))?\b/i);
    if (!chipMatch || chipMatch[1]) throw Error(`Unsupported chip ${chip}. Dongle-M requires the original ESP32.`);
    const fileArray = firmware.segments.map(segment => ({ data: segment.data, address: segment.address }));
    const flashProgress = createFlashProgress(fileArray);
    await programAfterPreflight({
      loader, segments: fileArray, destructive: currentMode().destructive, status,
      writeOptions: {
        fileArray, eraseAll: false, compress: true,
        flashMode: currentMode().destructive ? "dio" : "keep",
        flashFreq: currentMode().destructive ? "40m" : "keep",
        flashSize: currentMode().destructive ? "16MB" : "keep",
        reportProgress(index, written, total) { $("progress").value = flashProgress.report(index, written, total); }
      }
    });
    $("progress").value = flashProgress.verified();
    lastFirmware = { rcpRequested: chosen.forceRcp && !releaseManifest?.packages, backup: choice.backup || savedBackup };
    rcpRequestSubmitted = false;
    status("ESP32 firmware written and verified. Sending the documented hardware reset pulse…");
    await loader.after("custom_reset", false, "D0|R0|W100|R1|W150|R0|W400");
    status(currentMode().destructive
      ? "Fresh installation completed. Connect for settings or choose Reconnect below to restore a saved backup."
      : "Upgrade completed. Retained settings and Thread dataset remain in place. Choose Reconnect below to manage settings or restore a saved backup.");
    $("post-install").classList.remove("hidden");
    if (lastFirmware.rcpRequested) {
      $("post-install-message").textContent = "The ESP32 image includes the approved MG24 bundle. Reconnect, then confirm the controlled RCP update request; the manager will restart into its bounded verification and retry policy.";
    }
  } catch (error) {
    status(`Installation stopped: ${error.message || error}`);
  } finally {
    if (transport) { try { await transport.disconnect(); } catch (error) { log(`Flasher transport close: ${error.message || error}`); } }
    if (connection?.transport) { try { await disconnectManagement("FLASH_COMPLETE"); } catch (error) { log(`USB close: ${error.message || error}`); } }
    busy = false; $("cancel-operation").classList.add("hidden"); refresh();
  }
}
$("flash").addEventListener("click", flash);
$("cancel-operation").addEventListener("click", async () => {
  if (connection?.startPromise) await connection.cancelStart();
  if (gateResolver) gateDecision("cancel");
});

$("post-install").addEventListener("click", async (event) => {
  if (event.target.id === "post-reconnect") {
    try {
      status("Reconnect to the installed firmware and rediscover capabilities…");
      await ensureManagement();
      currentCapabilities = await rpc("capabilities.get");
      $("post-install-message").textContent = `Connected to installed firmware. ${lastFirmware?.backup ? "A saved backup is ready for selective restore below." : "Settings management is ready above."}`;
      $("management").classList.remove("hidden");
      $("management-status").textContent = "Connected to installed firmware.";
      if (lastFirmware?.rcpRequested && !rcpRequestSubmitted && capabilitySupported("rcp_update")) {
        if (window.confirm("Request the bundled MG24 RCP update now? The device will record the request and restart into its bounded, verified update process.")) {
          const result = await rpc("rcp.request_update", {}, 5000);
          rcpRequestSubmitted = true;
          status(result.restart_after_close ? "RCP update request persisted. Closing USB management so the device can restart into controlled update." : "RCP update request recorded.");
          await disconnectManagement("RCP_UPDATE_REQUESTED");
          $("post-install-message").textContent = "The RCP update request is queued. Wait for the device’s controlled restart, then reconnect to restore your saved configuration.";
          return;
        }
      }
      if (lastFirmware?.rcpRequested && !capabilitySupported("rcp_update")) {
        $("post-install-message").textContent = "The installed firmware does not expose the negotiated explicit RCP update capability. No update was requested. Use the documented device console command dongle update-rcp if an RCP update is still needed.";
      }
      if (lastFirmware?.backup) {
        restoreValue = structuredClone(lastFirmware.backup);
        $("restore-file").value = "";
        const sections = restoreValue.sections || {};
        for (const [name, id] of [["device", "device"], ["advanced_thread", "settings"], ["wifi", "wifi"], ["active_thread_dataset", "dataset"]]) {
          $("restore-" + id).disabled = !sections[name];
          $("restore-" + id).checked = Boolean(sections[name]);
        }
        $("restore-options").classList.remove("hidden");
      }
    } catch (error) { status(`Reconnect unavailable: ${error.code || error.message || error}`); }
  }
});

async function loadManifest() {
  try {
    const response = await fetch("./firmware.json", { cache: "no-store" });
    if (!response.ok) throw Error("No published firmware manifest available yet");
    const json = await response.json();
    if (!json.version || (!json.packages && (!json.full?.file || !json.upgrade?.file))) throw Error("Firmware manifest is invalid");
    releaseManifest = json;
    $("release").textContent = json.packages
      ? `Published release: ${json.version} · checksummed Full and Upgrade packages available.`
      : `Published release: ${json.version} · checksummed Full and Upgrade images available.`;
    status(`Release ${json.version} available.`);
  } catch (error) {
    $("release").textContent = `Published firmware unavailable: ${error.message}.`;
    status("No published firmware loaded.");
  }
  refresh();
}
loadManifest();
