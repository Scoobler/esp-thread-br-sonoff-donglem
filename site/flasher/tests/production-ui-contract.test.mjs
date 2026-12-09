import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";

const html = await readFile(new URL("../index.html", import.meta.url), "utf8");
const script = await readFile(new URL("../flasher.js", import.meta.url), "utf8");
const restoreController = await readFile(new URL("../restore-dialog-controller.mjs", import.meta.url), "utf8");
const restartWorkflow = await readFile(new URL("../restart-workflow.mjs", import.meta.url), "utf8");
const installFlow = await readFile(new URL("../installation-flow.mjs", import.meta.url), "utf8");
const ids = new Set([...html.matchAll(/\bid="([^"]+)"/g)].map((match) => match[1]));

test("production page opens Flash by default and shares status below both panels", () => {
  assert.match(html, /id="flash-tab"[^>]*aria-selected="true"/);
  assert.match(html, /id="settings-tab"[^>]*aria-selected="false"/);
  assert.match(html, /id="settings-panel"[^>]*hidden/);
  const settingsEnd = html.indexOf("</section>", html.indexOf('id="settings-panel"'));
  const statusPanel = html.indexOf('class="status-panel"');
  assert.ok(statusPanel > settingsEnd);
  assert.match(html.slice(statusPanel), /id="progress"[\s\S]*id="status"[\s\S]*id="log"/);
});

test("production controls keep sensitive fields masked and restore selection behind its action", () => {
  for (const id of ["dataset", "wifi-password", "backup-password", "backup-password-confirm", "restore-password"]) {
    const input = html.match(new RegExp(`<input[^>]*id="${id}"[^>]*>`))?.[0];
    assert.ok(input, `missing ${id}`);
    assert.match(input, /type="password"/);
  }
  assert.match(html, /id="dataset"[^>]*autocomplete="off"/);
  assert.match(html, /id="get-dataset"/);
  assert.match(html, /id="open-restore"[^>]*>Restore backup/);
  assert.match(html, /id="restore-file"[^>]*class="visually-hidden"/);
  assert.doesNotMatch(script, /\bwindow\.(?:localStorage|sessionStorage)|\b(?:localStorage|sessionStorage)\b|\bwindow\.prompt\s*\(/);
});

test("production backup dialog chooses sections from firmware availability and one USB manager owns connections", () => {
  for (const id of ["backup-device", "backup-settings", "backup-wifi", "backup-dataset"]) {
    assert.match(html, new RegExp(`id="${id}"[^>]*type="checkbox"`));
  }
  assert.match(html, /id="backup-encrypt"[^>]*checked/);
  assert.equal((script.match(/new DongleUsbConnection\(/g) || []).length, 1);
  assert.match(script, /if \(connection\) return connection/);
  assert.match(script, /selectTab\("settings", \{ internal: true \}\)/);
  assert.match(script, /box\.id = `restore-choice-\$\{key\}`/);
  assert.match(script, /readBackupAvailability\(rpc, hasCapability\("backup"\)\)/);
  assert.match(script, /\$\("restore-readiness-retry"\)\.addEventListener\("click", \(\) => \{ void refreshRestoreReadiness\(\); \}\)/);
  assert.match(script, /input\.checked = false/);
  assert.match(script, /mode-warning.*classList\.toggle/);
  assert.match(html, /id="wifi-ssid" type="text"/);
  assert.match(script, /Upgrade keeps your existing settings, but we still recommend making a backup when updating\./);
  assert.match(installFlow, /error\?\.code !== "UNSUPPORTED_OPERATION" \|\| !hasBackupCapability/);
  assert.match(installFlow, /legacyFallback: true/);
  assert.match(script, /section\?\.supported === true && section\?\.available == null/);
  assert.match(script, /error\?\.code === "SECTION_UNAVAILABLE"/);
  assert.match(script, /Thread restore may have changed the network\. Check the device before trying again\./);
  assert.match(script, /Thread restore was rejected before changing the network/);
  assert.match(script, /code: "DATASET_READBACK_MISMATCH", result: \{ outcome: "partial_or_unknown" \}/);
  for (const match of script.matchAll(/\$\(["']([^"']+)["']\)/g)) {
    assert.ok(ids.has(match[1]) || match[1].startsWith("restore-choice-"), `script references missing page element #${match[1]}`);
  }
});

test("restore uses one contextual acknowledgement and the production single-action flow", () => {
  assert.match(script, /\["device", "Device settings"\][\s\S]*\["advanced_thread", "Advanced Thread settings"\][\s\S]*\["wifi", "Wi-Fi configuration"\][\s\S]*\["active_thread_dataset", "Active Thread dataset"\]/);
  assert.match(html, /id="restore-apply"[^>]*>Restore selected sections/);
  assert.match(html, /id="restore-confirm"[^>]*type="checkbox"/);
  assert.equal((html.match(/id="restore-confirm"/g) || []).length, 1);
  assert.doesNotMatch(html, /restore-(?:dataset-confirm|staged-confirm|dataset-confirm-wrap|staged-wrap)/);
  assert.match(restoreController, /Your Dongle-M will restart after restoring its network settings\. We'll reconnect automatically and finish restoring your Thread network\./);
  assert.match(script, /device\.restart_after_close/);
  assert.match(script, /ensureManagement\(\)/);
});

test("Device and Wi-Fi saves share confirmed restart, reconnect and verification without leaking result tokens", () => {
  assert.match(html, /id="save-device"[^>]*>Save and restart/);
  assert.match(html, /id="save-wifi"[^>]*>Save and restart</);
  assert.doesNotMatch(html, /id="save-wifi"[^>]*>Save and restart Wi-Fi/);
  assert.match(script, /Checking installed firmware…/);
  assert.match(script, /Checking backup support…/);
  assert.match(installFlow, /This timeout does not confirm which firmware is installed\./);
  assert.match(installFlow, /Back up settings in the onboard WebUI on v2\.4\.0 or later/);
  assert.match(script, /no update request will be repeated/i);
  assert.match(script, /scrollIntoView\(\{ behavior: "smooth", block: "center" \}\)/);
  assert.match(script, /settingsResultRequiresRestart\(result\)/);
  assert.match(script, /wifiResultRequiresRestart\(result\)/);
  assert.match(script, /No device settings changed[\s\S]*no restart was needed/);
  assert.match(script, /No Wi-Fi settings changed[\s\S]*no restart was needed/);
  assert.match(script, /deviceSettingsMatch\(readback, expected\)/);
  assert.match(script, /wifiSettingsMatch\(readback, expected\)/);
  assert.match(restartWorkflow, /response\?\.restart_after_close !== true/);
  assert.match(restartWorkflow, /getPort\(\) !== expectedPort/);
  assert.match(restartWorkflow, /loadSettings\(\)/);
  assert.match(script, /restoreResultRequiresRestart\(firstOutcome\)/);
  assert.match(script, /restoreResultRequiresRestart\(applied\)/);
  assert.match(script, /verifyRestoredAdvancedSettings\(pendingRestore/);
  assert.match(script, /clearSensitiveInputs\(\{ preserveRestore: reason === "RESTORE_RESTART" \}\)/);
  assert.match(script, /Use Connect in Settings to reconnect and check them/);
  assert.match(restoreController, /Selected settings may require a restart[\s\S]*verify them before reporting completion/);
  assert.doesNotMatch(script, /Restore complete\.[^\n]*applied_after_reboot/);
});
