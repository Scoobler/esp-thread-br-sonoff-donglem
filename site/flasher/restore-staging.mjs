export function planRestore(selected, readiness) {
  if (selected?.active_thread_dataset !== true) return "single";
  if (readiness?.rcp_state === "fault_hold") return "fault_hold";
  if (readiness?.rcp_state === "healthy" && readiness.dataset_write_ready === true) return "single";
  if (readiness?.rcp_state !== "healthy") return "not_ready";
  const hasStageOne = Object.entries(selected).some(([key, value]) => key !== "active_thread_dataset" && value === true);
  if (hasStageOne) return "staged";
  return ["ethernet", "wifi"].includes(readiness.network_state) ? "wait" : "needs_stage_one";
}

export function selectStageOneSections(selected) {
  return {
    device: selected?.device === true,
    advanced_thread: selected?.advanced_thread === true,
    wifi: selected?.wifi === true,
    active_thread_dataset: false,
  };
}

export async function waitForDatasetReadiness(check, {
  timeoutMs = 90000,
  intervalMs = 2000,
  cancelled = () => false,
  onStart = () => {},
  onPending = () => {},
  now = () => Date.now(),
  sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
} = {}) {
  const deadline = now() + timeoutMs;
  onStart();
  while (now() < deadline && !cancelled()) {
    const readiness = await check();
    if (readiness?.rcp_state === "fault_hold") throw Object.assign(new Error("RCP fault hold"), { code: "RCP_FAULT_HOLD" });
    if (readiness?.rcp_state === "healthy" && readiness.dataset_write_ready === true) return readiness;
    onPending(readiness);
    await sleep(Math.min(intervalMs, Math.max(0, deadline - now())));
  }
  throw Object.assign(new Error(cancelled() ? "Wait cancelled" : "Readiness timeout"), {
    code: cancelled() ? "RESTORE_CANCELLED" : "READINESS_TIMEOUT",
  });
}
