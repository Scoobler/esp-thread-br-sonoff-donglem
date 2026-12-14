import { downloadBackup } from "../shared/dongle-usb-backup.mjs";

const SECTION_KEYS = ["device", "advanced_thread", "wifi", "active_thread_dataset"];

export function backupDialogState(sections, encrypt, password, confirmation, acknowledge) {
  const selected = SECTION_KEYS.some((key) => sections[key] === true);
  const sensitive = sections.wifi === true || sections.active_thread_dataset === true;
  const passwordsValid = typeof password === "string" && password.length > 0 &&
    password.length <= 1024 && password === confirmation;
  const canCreate = selected && (!sensitive || (encrypt ? passwordsValid : acknowledge === true));
  return {
    selected,
    sensitive,
    showEncryption: sensitive,
    showPasswords: sensitive && encrypt,
    showPlainWarning: sensitive && !encrypt,
    canCreate,
  };
}

export async function createBackup(rpc, sections, {
  encrypt = true, password = "", passwordConfirmation = "", acknowledgePlain = false,
  crypto = globalThis.window?.DongleBackupCrypto, signal,
} = {}) {
  const state = backupDialogState(sections, encrypt, password, passwordConfirmation, acknowledgePlain);
  if (!state.canCreate) throw new Error(!state.selected ? "Select at least one section." :
    state.sensitive && encrypt ? "Enter matching backup passwords." :
      "Confirm that you want an unencrypted backup.");

  let enteredPassword = password;
  let backup;
  let returned = false;
  try {
    backup = await downloadBackup(rpc, sections, { signal });
    if (!state.sensitive || !encrypt) { returned = true; return backup; }
    if (!crypto?.encryptCredentials) throw new Error("Backup encryption is unavailable. Reload the page and try again.");

    const sensitive = {};
    if (sections.wifi) {
      const wifi = backup.sections?.wifi;
      if (!wifi || wifi.ssid === undefined || wifi.password === undefined) throw new Error("Wi-Fi settings are unavailable in this backup.");
      sensitive.wifi = { ssid: wifi.ssid, password: wifi.password };
    }
    if (sections.active_thread_dataset) {
      const dataset = backup.sections?.active_thread_dataset;
      if (!dataset?.tlvs) throw new Error("The Active Thread dataset is unavailable in this backup.");
      sensitive.dataset = dataset.tlvs;
    }
    backup.encrypted_credentials = await crypto.encryptCredentials(sensitive, enteredPassword);
    if (backup.sections.wifi) { delete backup.sections.wifi.ssid; delete backup.sections.wifi.password; }
    if (backup.sections.active_thread_dataset) delete backup.sections.active_thread_dataset.tlvs;
    for (const key of Object.keys(sensitive)) sensitive[key] = null;
    returned = true;
    return backup;
  } finally {
    if (!returned) clearBackupSecrets(backup);
    enteredPassword = "";
    password = "";
  }
}

export function parseBackupText(text, maxBytes = 1024 * 1024) {
  if (typeof text !== "string" || new TextEncoder().encode(text).length > maxBytes) {
    throw new Error("Choose a backup file smaller than 1 MiB.");
  }
  const backup = JSON.parse(text);
  if (!backup || !["dongle-m-backup", "esp-br-backup"].includes(backup.format) || backup.version !== 1) {
    throw new Error("This backup format is not supported.");
  }
  if (backup.format === "dongle-m-backup" && (!backup.sections || typeof backup.sections !== "object")) {
    throw new Error("Backup sections are missing.");
  }
  if (backup.format === "esp-br-backup" && ![backup.device, backup.settings, backup.wifi, backup.dataset].some(Boolean)) {
    throw new Error("This backup contains no configuration sections.");
  }
  return backup;
}

export async function unlockBackup(backup, password, crypto = globalThis.window?.DongleBackupCrypto) {
  if (!backup?.encrypted_credentials) return backup;
  if (!crypto?.decryptCredentials) throw new Error("Backup decryption is unavailable. Reload the page and try again.");
  let sensitive;
  try {
    sensitive = await crypto.decryptCredentials(backup.encrypted_credentials, password);
    const sectionRoot = backup.format === "esp-br-backup" ? backup : (backup.sections ||= {});
    if (sensitive.dataset) sectionRoot[backup.format === "esp-br-backup" ? "dataset" : "active_thread_dataset"] =
      { included: true, sensitive: true, tlvs: sensitive.dataset };
    if (sensitive.wifi) sectionRoot.wifi = {
      included: true, sensitive: true, ssid: sensitive.wifi.ssid, password: sensitive.wifi.password,
    };
    return backup;
  } finally {
    if (sensitive) {
      if (sensitive.dataset !== undefined) sensitive.dataset = "";
      if (sensitive.wifi) { sensitive.wifi.ssid = ""; sensitive.wifi.password = ""; }
      sensitive = null;
    }
  }
}

export function availableBackupSections(backup) {
  const sections = backup.sections || {
    device: backup.device,
    advanced_thread: backup.settings,
    wifi: backup.wifi,
    active_thread_dataset: backup.dataset,
  };
  const included = (section) => Boolean(section && section.included !== false && section.available !== false);
  return {
    device: included(sections.device),
    advanced_thread: included(sections.advanced_thread),
    wifi: included(sections.wifi) && sections.wifi.ssid !== undefined && sections.wifi.password !== undefined,
    active_thread_dataset: included(sections.active_thread_dataset) &&
      (Boolean(sections.active_thread_dataset.tlvs) || sections.active_thread_dataset.active === true),
  };
}

export function buildRestorePayload(backup, selected) {
  if (!SECTION_KEYS.some((key) => selected[key] === true)) throw new Error("Select at least one available section.");
  const payload = JSON.parse(JSON.stringify(backup));
  payload.restore = {
    device: selected.device === true,
    settings: selected.advanced_thread === true,
    wifi: selected.wifi === true,
    dataset: selected.active_thread_dataset === true,
  };
  return payload;
}

export function clearBackupSecrets(backup) {
  if (!backup || typeof backup !== "object") return;
  for (const section of Object.values(backup.sections || {})) {
    if (!section || typeof section !== "object") continue;
    for (const key of ["password", "tlvs"]) if (typeof section[key] === "string") section[key] = "";
  }
  for (const section of [backup.wifi, backup.dataset]) {
    if (!section || typeof section !== "object") continue;
    for (const key of ["password", "tlvs"]) if (typeof section[key] === "string") section[key] = "";
  }
}
