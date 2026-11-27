// The Dongle-M partition table and published packages require a 16 MiB ESP32
// flash device, even though the last written segment is below that boundary.
export const DONGLE_M_LAYOUT_BYTES = 16 * 1024 * 1024;

// This is the capacity portion of esptool-js v0.7.1's DETECTED_FLASH_SIZES
// table. readFlashId() is its structured SPI_RDID result: manufacturer is the
// low byte and the capacity code is the high byte.
const FLASH_CAPACITY_BYTES = new Map([
  [0x12, 256 * 1024], [0x13, 512 * 1024], [0x14, 1 * 1024 * 1024],
  [0x15, 2 * 1024 * 1024], [0x16, 4 * 1024 * 1024], [0x17, 8 * 1024 * 1024],
  [0x18, 16 * 1024 * 1024], [0x19, 32 * 1024 * 1024], [0x1a, 64 * 1024 * 1024],
  [0x1b, 128 * 1024 * 1024], [0x1c, 256 * 1024 * 1024],
  [0x20, 64 * 1024 * 1024], [0x21, 128 * 1024 * 1024], [0x22, 256 * 1024 * 1024],
  [0x32, 256 * 1024], [0x33, 512 * 1024], [0x34, 1 * 1024 * 1024],
  [0x35, 2 * 1024 * 1024], [0x36, 4 * 1024 * 1024], [0x37, 8 * 1024 * 1024],
  [0x38, 16 * 1024 * 1024], [0x39, 32 * 1024 * 1024], [0x3a, 64 * 1024 * 1024]
]);

export class FlashPreflightError extends Error {
  constructor(reason) {
    super(`${reason} No erase or write was started. Completely remove power from the Dongle-M, reconnect it, then retry flashing. If it persists, stop and check the hardware connection.`);
    this.name = "FlashPreflightError";
  }
}

const hexId = (flashId) => `0x${flashId.toString(16).padStart(6, "0").toUpperCase()}`;

export async function preflightFlash(loader, segments, requiredLayoutBytes = DONGLE_M_LAYOUT_BYTES) {
  if (!loader || typeof loader.readFlashId !== "function") {
    throw new FlashPreflightError("SPI flash identification is unavailable.");
  }
  let flashId;
  try {
    flashId = await loader.readFlashId();
  } catch (error) {
    throw new FlashPreflightError(`SPI flash identification failed (${error?.message || error}).`);
  }
  if (!Number.isInteger(flashId) || flashId < 0 || flashId > 0xffffff) {
    throw new FlashPreflightError("SPI flash identification returned an invalid result.");
  }
  if (flashId === 0 || flashId === 0xffffff) {
    throw new FlashPreflightError(`SPI flash identification returned invalid ID ${hexId(flashId)}.`);
  }
  const manufacturer = flashId & 0xff;
  const device = (flashId >>> 8) & 0xffff;
  const capacityCode = (flashId >>> 16) & 0xff;
  if (manufacturer === 0 || manufacturer === 0xff || device === 0 || device === 0xffff) {
    throw new FlashPreflightError(`SPI flash identification returned invalid ID ${hexId(flashId)}.`);
  }
  const capacityBytes = FLASH_CAPACITY_BYTES.get(capacityCode);
  if (!capacityBytes) {
    throw new FlashPreflightError(`SPI flash ID ${hexId(flashId)} has an unsupported or unavailable capacity code.`);
  }
  const segmentEnd = Math.max(0, ...segments.map(({ address, data }) => address + data.length));
  const requiredBytes = Math.max(requiredLayoutBytes, segmentEnd);
  if (capacityBytes < requiredBytes) {
    throw new FlashPreflightError(`Detected ${capacityBytes / 1024 / 1024} MiB SPI flash, but the selected firmware requires the ${requiredBytes / 1024 / 1024} MiB Dongle-M layout.`);
  }
  return { flashId, capacityBytes, requiredBytes };
}

// Keep every destructive operation after the awaited preflight. This small
// boundary is deliberately testable without Web Serial or real hardware.
export async function programAfterPreflight({ loader, segments, destructive, writeOptions, status }) {
  const result = await preflightFlash(loader, segments);
  status(`SPI flash ${hexId(result.flashId)} verified (${result.capacityBytes / 1024 / 1024} MiB).`);
  if (destructive) {
    status("Erasing entire ESP32 flash…");
    await loader.eraseFlash();
    status("Full chip erase complete. Programming validated package segments…");
  } else {
    status("Programming partition table, both app slots, Web storage, then rcp_fw without full-chip erase…");
  }
  await loader.writeFlash(writeOptions);
  return result;
}
