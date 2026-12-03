// esptool-js reports progress for one file at a time as
// (fileIndex, written, total).  `written` is transfer progress and may be
// compressed bytes, so it must never be summed against the uncompressed flash
// payload lengths.  Normalize each file first, then weight it by the amount of
// flash represented by that file.
export function createFlashProgress(segments) {
  if (!Array.isArray(segments) || segments.length === 0 ||
      segments.some((segment) => !Number.isSafeInteger(segment?.data?.length) || segment.data.length <= 0)) {
    throw new Error("Flash progress requires non-empty flash segments");
  }
  const weights = segments.map((segment) => segment.data.length);
  const totalWeight = weights.reduce((sum, value) => sum + value, 0);
  const fractions = new Array(segments.length).fill(0);
  let lastPercent = 0;

  function percent() {
    return lastPercent;
  }

  function report(index, written, total) {
    if (!Number.isInteger(index) || index < 0 || index >= fractions.length ||
        !Number.isFinite(written) || !Number.isFinite(total) || total <= 0) return lastPercent;
    // Transport callbacks may be repeated or arrive late.  Keep both the
    // individual file and the overall UI monotonic.
    const fraction = Math.min(1, Math.max(0, written / total));
    fractions[index] = Math.max(fractions[index], fraction);
    const aggregate = 100 * fractions.reduce((sum, value, file) => sum + value * weights[file], 0) / totalWeight;
    // 100% means esptool-js has returned, including its post-write MD5 check.
    lastPercent = Math.max(lastPercent, Math.min(99, aggregate));
    return lastPercent;
  }

  function verified() {
    lastPercent = 100;
    return lastPercent;
  }

  return { report, verified, percent };
}
