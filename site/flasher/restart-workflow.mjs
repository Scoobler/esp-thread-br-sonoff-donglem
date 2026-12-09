export function settingsResultRequiresRestart(result) {
  return result !== null && typeof result === "object" && !Array.isArray(result) &&
    Object.values(result).some((value) => value === "restart_required");
}

export function wifiResultRequiresRestart(result) {
  return result?.restart_required === true;
}

function sameIdentity(actual, expected) {
  return Boolean(actual && expected && actual.product === expected.product && actual.chip === expected.chip &&
    actual.firmware_version === expected.firmware_version);
}

function annotate(error, { settingsSaved, restartConfirmed }) {
  const result = error instanceof Error ? error : new Error("Restart and reconnect did not complete");
  result.settingsSaved = settingsSaved;
  result.restartConfirmed = restartConfirmed;
  return result;
}

export async function reconnectAfterRestart({
  closeSession, ensureSession, getPort, getIdentity, loadSettings, verifySettings = () => true,
  onProgress = () => {}, reason = "SETTINGS_RESTART", settingsSaved = true,
}) {
  const expectedPort = getPort();
  const expectedIdentity = getIdentity();
  try {
    onProgress("restart_confirmed");
    await closeSession(reason);
    onProgress("reconnecting");
    await ensureSession();
    if (expectedPort && getPort() !== expectedPort) {
      throw Object.assign(new Error("A different USB device was selected"), { code: "DEVICE_IDENTITY_CHANGED" });
    }
    if (!sameIdentity(getIdentity(), expectedIdentity)) {
      throw Object.assign(new Error("Dongle-M identity did not match after restart"), { code: "DEVICE_IDENTITY_CHANGED" });
    }
    onProgress("verifying");
    const settings = await loadSettings();
    if (await verifySettings(settings) !== true) {
      throw Object.assign(new Error("Settings readback did not match"), { code: "SETTINGS_VERIFY_MISMATCH" });
    }
    onProgress("complete");
    return { identity: getIdentity(), settings };
  } catch (error) {
    throw annotate(error, { settingsSaved, restartConfirmed: true });
  }
}

export async function restartAndReconnect({
  requestRestart, closeSession, ensureSession, getPort, getIdentity, loadSettings,
  verifySettings = () => true, onProgress = () => {}, reason = "SETTINGS_RESTART", settingsSaved = true,
}) {
  let response;
  try {
    onProgress("restarting");
    response = await requestRestart();
  } catch (error) {
    throw annotate(error, { settingsSaved, restartConfirmed: false });
  }
  if (response?.restart_after_close !== true) {
    throw annotate(Object.assign(new Error("The device did not confirm restart"), { code: "RESTART_UNCONFIRMED" }), {
      settingsSaved, restartConfirmed: false,
    });
  }
  return reconnectAfterRestart({
    closeSession, ensureSession, getPort, getIdentity, loadSettings, verifySettings,
    onProgress, reason, settingsSaved,
  });
}
