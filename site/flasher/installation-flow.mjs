/** Classify management negotiation without treating a failed connection as incompatibility. */
export async function discoverManagement(connectAndReadCapabilities) {
  try {
    const capabilities = await connectAndReadCapabilities();
    const compatible = capabilities?.capabilities === true || capabilities?.backup === true || capabilities?.settings_write === true;
    return {
      state: compatible ? "compatible" : "unsupported",
      capabilities,
      backupAvailable: capabilities?.backup === true,
      error: null,
      cancelled: false,
    };
  } catch (error) {
    return {
      state: error?.code === "UNSUPPORTED_OPERATION" ? "unsupported" : "unavailable",
      capabilities: null,
      backupAvailable: false,
      error,
      cancelled: error?.code === "CANCELLED" || error?.name === "NotFoundError",
    };
  }
}

export function installBackupGuidance({ discovery, mode, firmwareVersion = "", negotiationTimedOut = false }) {
  const unavailable = discovery.state === "unavailable";
  const legacyTimeout = unavailable && negotiationTimedOut;
  const freshWithoutBackup = mode === "fresh" && (legacyTimeout || discovery.state === "unsupported");
  const v24 = /(?:^|\b)v?2\.4\.[0-9]+(?:\b|$)/i.test(firmwareVersion);
  const olderThanV24 = /(?:^|\b)v?(?:1\.|2\.[0-3]\.)[0-9]+/i.test(firmwareVersion);
  const versionGuidance = v24
    ? "For v2.4.x, use the onboard network WebUI to make a settings backup before installing."
    : olderThanV24
      ? "Earlier firmware uses the documented manual Thread dataset backup method."
      : "Use the onboard network WebUI backup when available.";
  const message = legacyTimeout
    ? freshWithoutBackup
      ? "We couldn't detect the installed firmware over USB. Stock Sonoff firmware does not provide USB backup. This timeout does not identify the installed firmware. Fresh installation erases ESP32 settings, so continue only if you are ready to proceed without a USB backup."
      : "We couldn't detect the installed firmware over USB. This is expected when upgrading from our firmware older than v3.0.0. USB backup is unavailable on those versions. Back up settings in the onboard WebUI on v2.4.0 or later, or save the Thread dataset using the console on earlier versions. This timeout does not confirm which firmware is installed."
    : freshWithoutBackup
      ? "This firmware does not provide USB backup. For Fresh installation from stock Sonoff firmware, no USB backup is available; Fresh installation erases ESP32 settings. Continue only if you are ready to proceed without a backup."
      : unavailable
        ? "We could not check this device’s settings. This does not mean its firmware is unsupported. Retry, continue without a backup, or cancel."
        : discovery.state === "unsupported"
          ? `USB settings backup is not supported by this firmware. ${versionGuidance} Stock Sonoff firmware remains eligible for Fresh installation.`
          : "USB settings backup is unavailable.";
  return {
    title: legacyTimeout || discovery.state === "unsupported" ? "USB backup unavailable" : "Could not check settings",
    message,
    retryVisible: unavailable && !legacyTimeout,
    continueLabel: unavailable || freshWithoutBackup ? "Continue without backup" : "Continue installation",
  };
}

/** Preserve backup support when older management firmware lacks availability discovery. */
export async function readBackupAvailability(request, hasBackupCapability) {
  try {
    return await request("backup.get_availability");
  } catch (error) {
    if (error?.code !== "UNSUPPORTED_OPERATION" || !hasBackupCapability) throw error;
    return { legacyFallback: true, sections: {
      device: { supported: true, available: true },
      advanced_thread: { supported: true, available: true },
      wifi: { supported: true, available: null, guidance: "This older firmware cannot check Wi-Fi availability until you create the backup." },
      active_thread_dataset: { supported: true, available: null, guidance: "This older firmware cannot check dataset availability until you create the backup." },
    } };
  }
}

/** Keep installation paused until a backup succeeds or the user explicitly skips it. */
export async function resolveInstallationGate({ discovery, choose, createBackup }) {
  const canBackup = discovery.state === "compatible" && discovery.backupAvailable;
  let retryApproved = false;
  while (true) {
    const choice = retryApproved ? "backup" : await choose({
      discovery: discovery.state, backupAvailable: canBackup, backupError: null,
    });
    retryApproved = false;
    if (choice === "cancel") return { proceed: false, backup: null, skippedBackup: false };
    if (choice === "without-backup" && !canBackup) return { proceed: true, backup: null, skippedBackup: true };
    if (choice === "without-backup" && canBackup) return { proceed: true, backup: null, skippedBackup: true };
    if (choice !== "backup" || !canBackup) continue;
    try {
      const backup = await createBackup();
      return { proceed: true, backup, skippedBackup: false };
    } catch (backupError) {
      const retry = await choose({
        discovery: discovery.state,
        backupAvailable: true,
        backupError,
      });
      if (retry === "cancel") return { proceed: false, backup: null, skippedBackup: false };
      if (retry === "without-backup") return { proceed: true, backup: null, skippedBackup: true };
      // Only an explicit retry restarts the backup operation.
      if (retry !== "backup") return { proceed: false, backup: null, skippedBackup: false };
      retryApproved = true;
    }
  }
}
