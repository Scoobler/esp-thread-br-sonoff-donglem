const VALID_RCP_STATES = new Set(["healthy", "fault_hold", "unknown"]);
const VALID_OT_STATES = new Set(["ready", "not_initialized", "lock_unavailable"]);
const SAFE_CODE = /^[A-Za-z0-9_.-]{1,64}$/;

export function classifyReadinessResponse(response) {
  if (!response || typeof response !== "object" || Array.isArray(response) ||
      !VALID_RCP_STATES.has(response.rcp_state) || !VALID_OT_STATES.has(response.openthread_state) ||
      typeof response.dataset_write_ready !== "boolean" || typeof response.dataset_commissioned !== "boolean" ||
      typeof response.network_state !== "string") {
    return { kind: "invalid_response", code: "INVALID_RESPONSE" };
  }
  if (response.rcp_state === "fault_hold") return { kind: "fault_hold", code: "RCP_FAULT_HOLD", response };
  if (response.rcp_state !== "healthy") return { kind: "unknown", code: "RCP_STATE_UNKNOWN", response };
  if (response.dataset_write_ready) return { kind: "ready", response };
  return { kind: "staged", response };
}

export function classifyReadinessError(error) {
  const code = typeof error?.code === "string" && SAFE_CODE.test(error.code) ? error.code : "READINESS_REQUEST_FAILED";
  if (code === "UNSUPPORTED_OPERATION") return { kind: "unsupported", code };
  if (code === "THREAD_UNAVAILABLE") return { kind: "thread_unavailable", code };
  if (code === "INVALID_RESPONSE" || code === "INVALID_ARGUMENT") return { kind: "invalid_response", code };
  return { kind: "transport_error", code };
}

/** Render the exact restore controls used by the production dialog. */
export function renderRestoreDialogState(controller, elements, state, { clearStatus = false } = {}) {
  const view = controller.view(state);
  elements.confirmWrap.classList.toggle("hidden", !view.confirmVisible);
  elements.datasetWarning.classList.toggle("hidden", !view.datasetSelected);
  elements.retryButton.classList.toggle("hidden", !view.retryVisible);
  elements.confirmLabel.textContent = view.confirmLabel;
  elements.planMessage.textContent = view.planMessage;
  if (!view.confirmVisible) elements.confirm.checked = false;
  elements.applyButton.disabled = view.disabled;
  if (view.statusMessage) elements.status.textContent = view.statusMessage;
  else if (clearStatus || controller.state.kind !== "checking") {
    elements.status.textContent = controller.state.kind === "not_required"
      ? "Review your choices. Nothing will change until you select Restore."
      : "";
  }
  return view;
}

export class RestoreDialogController {
  constructor({ requestReadiness, isOpen = () => true, onDiagnostic = () => {}, onChange = () => {} }) {
    this.requestReadiness = requestReadiness;
    this.isOpen = isOpen;
    this.onDiagnostic = onDiagnostic;
    this.onChange = onChange;
    this.generation = 0;
    this.state = { kind: "not_required" };
  }

  invalidate() {
    this.generation++;
    this.state = { kind: "not_required" };
    this.onChange(this.state);
    return this.state;
  }

  setState(state, { diagnostic = false } = {}) {
    this.generation++;
    this.state = state;
    if (diagnostic) this.onDiagnostic({ phase: "readiness", kind: state.kind, code: state.code || "unknown" });
    this.onChange(this.state);
    return this.state;
  }

  async update({ datasetSelected, connected }) {
    const generation = ++this.generation;
    if (!datasetSelected) {
      this.state = { kind: "not_required" };
      this.onChange(this.state);
      return this.state;
    }
    if (!connected) {
      this.state = { kind: "transport_error", code: "DISCONNECTED" };
      this.onChange(this.state);
      return this.state;
    }
    this.state = { kind: "checking" };
    this.onChange(this.state);
    try {
      const readiness = await this.requestReadiness();
      if (generation !== this.generation || !this.isOpen()) return this.state;
      this.state = classifyReadinessResponse(readiness);
    } catch (error) {
      if (generation !== this.generation || !this.isOpen()) return this.state;
      this.state = classifyReadinessError(error);
      this.onDiagnostic({ phase: "readiness", kind: this.state.kind, code: this.state.code });
    }
    this.onChange(this.state);
    return this.state;
  }

  view({ selected, connected, busy, confirmed }) {
    const hasSelection = Object.values(selected).some(Boolean);
    const datasetSelected = selected.active_thread_dataset === true;
    const hasStageOne = selected.device || selected.advanced_thread || selected.wifi;
    const staged = datasetSelected && this.state.kind === "staged";
    const confirmVisible = datasetSelected || selected.device === true || selected.advanced_thread === true || selected.wifi === true;
    let planMessage = "";
    let statusMessage = "";
    let confirmLabel = "I understand and authorize restoring these selected sections.";
    let retryVisible = false;
    switch (this.state.kind) {
      case "checking": statusMessage = datasetSelected ? "Checking Thread readiness…" : ""; break;
      case "ready":
        if (selected.device || selected.advanced_thread || selected.wifi) {
          planMessage = "Selected settings may require a restart. We'll reconnect to this Dongle-M and verify them before reporting completion.";
        }
        break;
      case "staged":
        if (!hasStageOne) {
          planMessage = ["ethernet", "wifi"].includes(this.state.response.network_state)
            ? `Your ${this.state.response.network_state === "ethernet" ? "Ethernet" : "Wi-Fi"} connection is selected. We'll wait for Thread readiness before restoring the dataset.`
            : "Select Device, Advanced Thread or Wi-Fi to restore first, or connect Ethernet before restoring the Thread network.";
        } else if (this.state.response.network_state === "provisioning" || this.state.response.network_state === "none") {
          planMessage = selected.wifi
            ? "Your Dongle-M will restart after restoring its network settings. We'll reconnect automatically and finish restoring your Thread network."
            : "The selected settings cannot establish a backbone. Connect Ethernet or select Wi-Fi configuration before restoring Thread.";
        } else {
          planMessage = "Your Dongle-M will restart after restoring its network settings. We'll reconnect automatically and finish restoring your Thread network.";
        }
        break;
      case "fault_hold":
        if (datasetSelected) planMessage = "The Thread radio is in recovery mode. Dataset restoration is unavailable until the radio issue is resolved; other selected settings can still be restored.";
        break;
      case "unsupported":
        if (datasetSelected) planMessage = "This firmware cannot check Thread readiness. Retry with supported firmware or deselect Active Thread dataset to restore the other selected sections.";
        break;
      case "thread_unavailable":
        if (datasetSelected) { planMessage = "Thread readiness is unavailable. Retry or deselect Active Thread dataset to restore the other selected sections."; retryVisible = true; }
        break;
      case "invalid_response":
        if (datasetSelected) { planMessage = "The firmware returned an invalid readiness response. Retry or deselect Active Thread dataset to restore the other selected sections."; retryVisible = true; }
        break;
      case "transport_error":
        if (datasetSelected) { planMessage = "Thread readiness could not be checked. Retry or deselect Active Thread dataset to restore the other selected sections."; retryVisible = true; }
        break;
      case "unknown":
        if (datasetSelected) { planMessage = "Thread readiness could not be confirmed. Retry or deselect Active Thread dataset to restore the other selected sections."; retryVisible = true; }
        break;
      case "not_required":
        if (selected.wifi) planMessage = datasetSelected
          ? "Your Dongle-M will restart after restoring its network settings. We'll reconnect automatically and finish restoring your Thread network."
          : "Your Dongle-M will restart after restoring its network settings. We'll reconnect automatically.";
        else if (selected.device) planMessage = datasetSelected
          ? "Your Dongle-M will restart after restoring its settings. Connect Ethernet or configure Wi-Fi before finishing the Thread restore if needed."
          : "Your Dongle-M will restart after restoring its device settings. We'll reconnect automatically.";
        else if (selected.advanced_thread) planMessage = "Advanced Thread settings may require a restart. We'll reconnect and verify them before reporting completion.";
        if (!hasSelection) statusMessage = "Select at least one section to restore.";
        break;
    }
    if (datasetSelected) {
      confirmLabel = staged
        ? "I understand the Thread dataset will be restored after restart and reconnect."
        : "I understand this will replace the active Thread dataset.";
    } else if (confirmVisible) {
      confirmLabel = "I understand the Dongle-M may restart to apply these settings.";
    }
    const waitOnSelectedBackbone = staged && !hasStageOne && ["ethernet", "wifi"].includes(this.state.response.network_state);
    const readinessAllowsDataset = !datasetSelected || this.state.kind === "ready" || staged && hasStageOne || waitOnSelectedBackbone;
    const disabled = !hasSelection || !connected || busy || (confirmVisible && !confirmed) || !readinessAllowsDataset;
    return { disabled, confirmVisible, confirmLabel, datasetSelected, retryVisible, planMessage, statusMessage };
  }
}
