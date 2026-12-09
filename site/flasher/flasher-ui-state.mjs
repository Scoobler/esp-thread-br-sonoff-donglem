/** Small UI state model: changing tabs never owns or replaces the USB connection. */
export class FlasherUiState {
  constructor() {
    this.tab = "flash";
    this.operation = null;
    this.connection = null;
  }

  selectTab(tab) {
    if (!['flash', 'settings'].includes(tab) || this.operation) return false;
    this.tab = tab;
    return true;
  }

  beginOperation(name) {
    if (this.operation) return false;
    this.operation = name;
    return true;
  }

  endOperation(name) {
    if (this.operation !== name) return false;
    this.operation = null;
    return true;
  }

  setConnection(connection) { this.connection = connection; }
  canUseSettings() { return !this.operation && Boolean(this.connection?.transport); }
  canSwitchTabs() { return this.operation === null; }
}

export function rcpUpdateVerified(status, expectedVersion = "2.4.4", expectedBaud = 115200) {
  return status?.available === true && status?.identity_source === "cached" &&
    status?.probe === "not_run" && typeof status?.version === "string" &&
    status.version.includes(expectedVersion) && status?.baud === expectedBaud;
}

export function postInstallState({ imageVerified, resetConfirmed, rcpRequested, rcpVerified, radioState = null }) {
  if (!imageVerified || !resetConfirmed) return "restart-unconfirmed";
  if (radioState === "exhausted") return "rcp-exhausted";
  if (radioState === "unconfirmed" || rcpRequested && !rcpVerified) return "rcp-unconfirmed";
  return "complete";
}
