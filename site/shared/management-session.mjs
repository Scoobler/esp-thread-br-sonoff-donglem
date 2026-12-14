const sameIdentity = (a, b) => Boolean(a && b && a.product === b.product && a.chip === b.chip &&
  a.firmware_version === b.firmware_version);

/** Reuse a negotiated port and rehydrate metadata after automatic reconnect invalidates the cache. */
export async function ensureManagementSession({
  manager, request, getCapabilities, setCapabilities, getIdentity, setIdentity,
  setPreferredPort = () => {}, onConnected = () => {},
}) {
  const reusedSession = manager.transport?.state === "NEGOTIATED_SESSION";
  const previousIdentity = getIdentity();
  if (!reusedSession) await manager.start();
  setPreferredPort(manager.selectedPort || null);
  if (reusedSession && getCapabilities() && getIdentity()) return manager;

  const identity = await request("device.get_info");
  if (reusedSession && previousIdentity && !sameIdentity(previousIdentity, identity)) {
    throw Object.assign(new Error("The connected USB session belongs to a different device."), { code: "DEVICE_IDENTITY_CHANGED" });
  }
  setIdentity(identity);
  const capabilities = await request("capabilities.get");
  setCapabilities(capabilities);
  onConnected(identity);
  return manager;
}
