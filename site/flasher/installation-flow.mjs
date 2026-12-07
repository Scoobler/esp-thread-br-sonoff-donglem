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
