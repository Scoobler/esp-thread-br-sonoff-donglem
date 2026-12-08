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
  elements.datasetConfirmWrap.classList.toggle("hidden", !view.datasetConfirmVisible);
  elements.stagedWrap.classList.toggle("hidden", !view.stagedVisible);
  elements.retryButton.classList.toggle("hidden", !view.retryVisible);
  if (!view.datasetConfirmVisible) {
    elements.datasetConfirm.checked = false;
    elements.stagedConfirm.checked = false;
  }
  elements.applyButton.disabled = view.disabled;
  if (view.message) elements.status.textContent = view.message;
  else if (clearStatus || !view.datasetConfirmVisible || controller.state.kind === "not_required") {
    elements.status.textContent = "Review your choices. Nothing will change until you select Restore.";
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

  view({ selected, connected, busy, datasetConfirmed, stagedConfirmed }) {
    const hasSelection = Object.values(selected).some(Boolean);
    const datasetSelected = selected.active_thread_dataset === true;
    const hasStageOne = selected.device || selected.advanced_thread || selected.wifi;
    const staged = datasetSelected && this.state.kind === "staged";
    let message = "";
    let retryVisible = false;
    switch (this.state.kind) {
      case "checking": message = "Checking Thread readiness…"; break;
      case "staged": message = !hasStageOne
        ? "Thread is waiting for network setup. Select Device, Advanced Thread or Wi-Fi to restore first, or deselect the dataset."
        : this.state.response.network_state === "provisioning" || this.state.response.network_state === "none"
          ? "Your Dongle-M is waiting for network setup. Restore the selected settings first, connect it to Ethernet or Wi-Fi, then restore the Thread network."
          : "OpenThread is not ready yet. Restore selected settings first, then check readiness again before restoring the Thread network."; break;
      case "fault_hold": message = "The Thread radio is in recovery mode. No restore has started. Dataset restore is unavailable until the radio issue is resolved; other selected settings can still be restored."; break;
      case "unsupported": message = "This firmware cannot check Thread readiness. No restore has started. Deselect Active Thread dataset to restore other selected settings, or use firmware with USB restore readiness."; break;
      case "thread_unavailable": message = "Thread readiness is unavailable. No restore has started. Retry the check or deselect Active Thread dataset to restore other selected settings."; retryVisible = true; break;
      case "invalid_response": message = "The firmware returned an invalid Thread readiness response. No restore has started. Retry or deselect Active Thread dataset to restore other selected settings."; retryVisible = true; break;
      case "transport_error": message = "Could not check Thread readiness. No restore has started. Retry, or deselect Active Thread dataset to restore other selected settings."; retryVisible = true; break;
      case "unknown": message = "Thread readiness could not be confirmed. No restore has started. Retry or deselect Active Thread dataset to restore other selected settings."; retryVisible = true; break;
      case "not_required":
        if (!hasSelection) message = "Select at least one section to restore.";
        break;
    }
    let readinessAllowsDataset = !datasetSelected || this.state.kind === "ready" || staged && hasStageOne && stagedConfirmed;
    const disabled = !hasSelection || !connected || busy || (datasetSelected && !datasetConfirmed) || !readinessAllowsDataset;
    return { disabled, stagedVisible: staged, retryVisible, message, datasetConfirmVisible: datasetSelected };
  }
}
