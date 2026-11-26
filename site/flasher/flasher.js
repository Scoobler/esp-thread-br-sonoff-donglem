import { ESPLoader, Transport } from "https://unpkg.com/esptool-js@0.7.1/bundle.js";
import { isDmpkg1, parseDmpkg1, parseLegacyRaw, selectPublishedPackage, sha256 } from "./dmpkg.mjs";

const $ = (id) => document.getElementById(id);
const modeInputs = [...document.querySelectorAll('input[name="mode"]')];
const developerMode = new URLSearchParams(window.location.search).get("developer") === "1";
const MODE = {
  fresh: { label: "Fresh installation", destructive: true },
  upgrade: { label: "Upgrade", destructive: false }
};
let releaseManifest = null;
let busy = false;
const log = (message) => {
  const time = new Date().toLocaleTimeString();
  $("log").textContent += `[${time}] ${String(message)}\n`;
  $("log").scrollTop = $("log").scrollHeight;
};
const status = (message) => { $("status").textContent = message; log(message); };
const currentMode = () => MODE[modeInputs.find(i => i.checked).value];
const selection = () => ({ mode: modeInputs.find(i => i.checked).value, forceRcp: $("include-rcp").checked });

function refresh() {
  const mode = currentMode();
  const developerFile = developerMode && $("developer-file").files.length > 0;
  $("developer-details").hidden = !developerMode;
  $("mode-warning").innerHTML = mode.destructive
    ? "Fresh installation <strong>erases all ESP32 flash</strong> and clears existing network and Thread settings. Use this for first-time installation or when replacing stock Sonoff ESP32 firmware. The browser never contacts the MG24."
    : "Upgrade is <strong>only for devices already running Scoobler OpenThread Border Router firmware</strong>. It writes the validated partition table, both application slots, Web storage and rcp_fw while retaining supported network and Thread settings. Use Fresh installation when replacing stock Sonoff firmware.";
  $("confirmation-label").lastChild.textContent = mode.destructive
    ? " I understand this will erase all ESP32 settings, and have backed up my Thread dataset if one exists."
    : " This device already runs Scoobler OpenThread Border Router firmware, and I have backed up my Thread dataset.";
  const legacyPublished = releaseManifest && !releaseManifest.packages;
  $("include-rcp").disabled = !developerFile && legacyPublished;
  $("rcp-hint").hidden = !(!developerFile && legacyPublished);
  if (!developerFile && legacyPublished) $("include-rcp").checked = false;
  $("flash").disabled = busy || !$("confirm").checked ||
    (developerMode ? !developerFile : !releaseManifest);
}
modeInputs.forEach(i => i.addEventListener("change", () => {
  // The acknowledgement belongs to the selected operation; changing
  // between Upgrade and Fresh installation requires a new acknowledgement.
  $("confirm").checked = false;
  refresh();
}));
$("developer-file").addEventListener("change", refresh);
$("confirm").addEventListener("change", refresh);
$("include-rcp").addEventListener("change", refresh);

const formatMiB = (n) => (n / 1024 / 1024).toFixed(2) + " MiB";

async function decodeFirmware(bytes, source) {
  if (isDmpkg1(bytes)) {
    status("Validating DMPKG1 structure and every flash-segment checksum…");
    const firmware = await parseDmpkg1(bytes, selection());
    status(`Validated ${firmware.variant} package with ${firmware.segments.length} explicit ESP32 segments.`);
    return firmware;
  }
  const firmware = parseLegacyRaw(bytes, selection());
  status(`${source} is a legacy raw v2.3.0-compatible image.`);
  return firmware;
}

async function getFirmware() {
  if (developerMode) {
    const file = $("developer-file").files[0];
    if (!file) throw Error("Choose a firmware image");
    const bytes = new Uint8Array(await file.arrayBuffer());
    status(`Loaded developer package ${file.name}, ${formatMiB(bytes.length)}`);
    return decodeFirmware(bytes, "Developer package");
  }
  const record = selectPublishedPackage(releaseManifest, selection());
  const url = new URL(record.file, window.location.href);
  if (url.origin !== window.location.origin) throw Error("Firmware URL must be hosted on this site");
  status(`Downloading ${record.file}…`);
  const response = await fetch(url, { cache: "no-store" });
  if (!response.ok) throw Error(`Firmware download failed (${response.status})`);
  const data = await response.arrayBuffer();
  status(`Verifying SHA-256 of ${formatMiB(data.byteLength)} image…`);
  const digest = await sha256(data);
  if (digest.toLowerCase() !== record.sha256.toLowerCase()) {
    throw Error("SHA-256 mismatch: refusing to flash firmware");
  }
  status("Firmware checksum verified.");
  return decodeFirmware(new Uint8Array(data), "Published firmware");
}

async function flash() {
  if (busy) return;
  const mode = currentMode();
  if (!$("confirm").checked || (developerMode ? !$("developer-file").files.length : !releaseManifest)) return;
  // The explicit mode-specific acknowledgement checkbox above is the
  // confirmation. Do not show a redundant native browser confirm dialog.
  busy = true; refresh();
  $("progress").value = 0;
  let transport = null;
  try {
    if (!("serial" in navigator)) throw Error("Web Serial is unavailable. Use desktop Chrome or Edge over HTTPS.");
    // requestPort requires transient user activation. Prompt before fetching
    // and hashing a multi-megabyte image, which can outlast that activation.
    status("Select the Dongle-M USB serial port in the browser prompt.");
    const port = await navigator.serial.requestPort();
    const firmware = await getFirmware();
    transport = new Transport(port, true);
    const terminal = {
      clean() {},
      writeLine(text) { log(text); },
      write(text) { if (String(text).trim()) log(text); }
    };
    const loader = new ESPLoader({ transport, baudrate: 115200, terminal, debugLogging: false });
    const chip = await loader.main();
    status(`Connected: ${chip}`);
    // esptool-js may report the classic ESP32 as "Unknown ESP32 (revision 3)".
    // Check variant suffixes only immediately after "ESP32": a broad /P[0-9]/
    // would incorrectly reject the "P3" within the name "ESP32" itself.
    const chipMatch = String(chip).match(/\bESP32(?:[-_]?([SCHP]\d+))?\b/i);
    if (!chipMatch || chipMatch[1]) {
      throw Error(`Unsupported chip ${chip}. Dongle-M requires the original ESP32.`);
    }
    if (mode.destructive) {
      status("Erasing entire ESP32 flash…");
      await loader.eraseFlash();
      status("Full chip erase complete. Programming validated package segments…");
    } else {
      status("Programming partition table, both app slots, Web storage, then rcp_fw without full-chip erase…");
    }
    const fileArray = firmware.segments.map(segment => ({ data: segment.data, address: segment.address }));
    const writtenBySegment = new Array(fileArray.length).fill(0);
    const totalBytes = fileArray.reduce((sum, segment) => sum + segment.data.length, 0);
    await loader.writeFlash({
      fileArray,
      eraseAll: false,
      compress: true,
      flashMode: mode.destructive ? "dio" : "keep",
      flashFreq: mode.destructive ? "40m" : "keep",
      flashSize: mode.destructive ? "16MB" : "keep",
      reportProgress(index, written) {
        writtenBySegment[index] = written;
        $("progress").value = Math.min(100, 100 * writtenBySegment.reduce((sum, value) => sum + value, 0) / totalBytes);
      }
    });
    // esptool-js v0.7.1 after("hard_reset") only deasserts RTS; it does
    // not pulse EN/reset. The Dongle-M can remain in ROM download mode.
    // Release GPIO0 (DTR=0), pulse EN low (RTS=1), then release EN.
    status("Firmware written and verified. Pulsing ESP32 hardware reset…");
    await loader.after("custom_reset", false, "D0|R0|W100|R1|W150|R0|W400");
    status(mode.destructive
      ? "Fresh installation complete; ESP32 reset pulse sent. Connect via Ethernet, or use the setup access point to configure Wi-Fi if needed. Then set up or restore your Thread network."
      : "Upgrade complete; ESP32 reset pulse sent. The Dongle-M should reconnect over its configured Ethernet or Wi-Fi network with the Thread dataset preserved.");
  } catch (error) {
    status(`Error: ${error.message || error}`);
  } finally {
    if (transport) {
      try { await transport.disconnect(); } catch (e) { log(`Disconnect: ${e.message || e}`); }
    }
    busy = false;
    refresh();
  }
}
$("flash").addEventListener("click", flash);

async function loadManifest() {
  try {
    const response = await fetch("./firmware.json", { cache: "no-store" });
    if (!response.ok) throw Error("No published firmware manifest available yet");
    const json = await response.json();
    if (!json.version || (!json.packages && (!json.full?.file || !json.upgrade?.file))) throw Error("Firmware manifest is invalid");
    releaseManifest = json;
    $("release").textContent = json.packages
      ? `Published release: ${json.version} · DMPKG1 packages available for Fresh installation and Upgrade.`
      : `Published release: ${json.version} · Legacy raw images available for Fresh installation and Upgrade.`;
    status(`Release ${json.version} available.`);
  } catch (error) {
    $("release").textContent = `Published release unavailable: ${error.message}.`;
    status("No published firmware loaded.");
  }
  refresh();
}
loadManifest();
