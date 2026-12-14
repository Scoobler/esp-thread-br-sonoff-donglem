// Board profiles, ESP-IDF image layout verification, and ESP32-S3 watchdog reset.

export const BOARD_SPECS = {
  "dongle-m": {
    label: "Sonoff Dongle-M",
    expectedChip: "ESP32",
    radioName: "EFR32MG24",
    chipId: 0x0000,
    bootloaderOffset: 0x1000,
    supportsEmbeddedRcp: true,
    supportsUsbManagement: true,
    resetSequence: "D0|R0|W100|R1|W150|R0|W400",
    useWatchdogReset: false,
    matchesChip(chip) {
      // esptool-js may report classic ESP32 as "Unknown ESP32 (revision 3)".
      // Check variant suffixes only immediately after "ESP32".
      const match = String(chip).match(/\bESP32(?:[-_]?([SCHP]\d+))?\b/i);
      return Boolean(match && !match[1]);
    }
  },
  "dongle-mp10": {
    label: "Sonoff Dongle-MP10",
    expectedChip: "ESP32-S3",
    radioName: "CC2674P10",
    chipId: 0x0009,
    bootloaderOffset: 0x0,
    supportsEmbeddedRcp: false,
    supportsUsbManagement: false,
    resetSequence: null,
    useWatchdogReset: true,
    matchesChip(chip) {
      return /\bESP32[-_]?S3\b/i.test(String(chip));
    }
  }
};

const PARTITION_TABLE_OFFSET = 0x8000;
const APP0_OFFSET = 0x20000;
const APP1_OFFSET = 0x320000;
const WEB_OFFSET = 0x620000;
const WEB_PARTITION_SIZE = 0x80000;
const UPGRADE_APP1_REL_OFFSET = APP1_OFFSET - APP0_OFFSET;
const UPGRADE_WEB_REL_OFFSET = WEB_OFFSET - APP0_OFFSET;

export function getBoardSpec(boardId, manifest = null) {
  const base = BOARD_SPECS[boardId] || BOARD_SPECS["dongle-m"];
  const remote = manifest?.boards?.[boardId];
  return remote ? { ...base, ...remote } : base;
}

export function getBoardManifest(manifest, boardId = "dongle-m") {
  if (!manifest || typeof manifest !== "object") return null;
  if (manifest.boards && typeof manifest.boards === "object") {
    return manifest.boards[boardId] || null;
  }
  return boardId === "dongle-m" ? manifest : null;
}

export async function parseAndVerifyEspImage(bytes, offset, expectedChipId, maxBytes, label) {
  if (offset < 0 || offset + 24 > bytes.length || bytes[offset] !== 0xe9) {
    return null;
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const segmentCount = bytes[offset + 1];
  const chipId = view.getUint16(offset + 12, true);
  if (chipId !== expectedChipId) {
    throw new Error(`${label} chip ID (0x${chipId.toString(16)}) does not match selected board (0x${expectedChipId.toString(16)}).`);
  }
  if (segmentCount === 0 || segmentCount > 16) {
    throw new Error(`${label} has an invalid segment count (${segmentCount}).`);
  }
  let pos = offset + 24;
  let checksum = 0xef;
  for (let i = 0; i < segmentCount; i++) {
    if (pos + 8 > bytes.length) {
      throw new Error(`${label} is truncated in segment ${i} header.`);
    }
    const segLen = view.getUint32(pos + 4, true);
    pos += 8;
    if (segLen > bytes.length - pos) {
      throw new Error(`${label} is truncated in segment ${i} payload.`);
    }
    for (let j = 0; j < segLen; j++) {
      checksum ^= bytes[pos + j];
    }
    pos += segLen;
  }
  const padLen = (16 - ((pos - offset + 1) % 16)) % 16;
  if (pos + padLen + 1 > bytes.length) {
    throw new Error(`${label} is truncated before image checksum.`);
  }
  pos += padLen;
  if (bytes[pos] !== checksum) {
    throw new Error(`${label} checksum mismatch (corrupt or truncated image).`);
  }
  pos += 1;
  if (bytes[offset + 23] === 1) {
    if (pos + 32 > bytes.length) {
      throw new Error(`${label} is truncated before SHA-256 digest.`);
    }
    const actualDigest = new Uint8Array(
      await crypto.subtle.digest("SHA-256", bytes.subarray(offset, pos))
    );
    for (let i = 0; i < 32; i++) {
      if (actualDigest[i] !== bytes[pos + i]) {
        throw new Error(`${label} SHA-256 digest mismatch (corrupt or modified image).`);
      }
    }
    pos += 32;
  }
  const imageLength = pos - offset;
  if (maxBytes != null && imageLength > maxBytes) {
    throw new Error(`${label} (${imageLength} bytes) exceeds partition size (${maxBytes} bytes).`);
  }
  return { segmentCount, chipId, imageLength };
}

export function readPartitionTable(bytes, offset = PARTITION_TABLE_OFFSET) {
  if (offset + 32 > bytes.length || bytes[offset] !== 0xaa || bytes[offset + 1] !== 0x50) {
    return null;
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const partitions = {};
  let count = 0;
  for (let pos = offset; pos + 32 <= bytes.length && pos < offset + 0x1000; pos += 32) {
    const magic = view.getUint16(pos, true);
    if (magic === 0xffff || magic === 0xebeb) break;
    if (magic !== 0x50aa) return null;
    const ptype = bytes[pos + 2];
    const partOffset = view.getUint32(pos + 4, true);
    const partSize = view.getUint32(pos + 8, true);
    if ((ptype !== 0 && ptype !== 1) || partSize === 0) return null;
    let label = "";
    for (let i = 0; i < 16; i++) {
      const ch = bytes[pos + 12 + i];
      if (ch === 0) break;
      if (ch < 0x20 || ch > 0x7e) return null;
      label += String.fromCharCode(ch);
    }
    if (!label) return null;
    partitions[label] = { offset: partOffset, size: partSize };
    count++;
  }
  return count > 0 ? partitions : null;
}

export async function validateImageForOperation(bytes, mode, board) {
  if (!bytes || bytes.length === 0) {
    throw new Error("Selected firmware file is empty.");
  }
  if (mode.destructive) {
    if (board.bootloaderOffset > 0 && bytes[0] === 0xe9) {
      throw new Error(`This file starts with an image header at 0x0 instead of ${board.expectedChip}'s bootloader at 0x${board.bootloaderOffset.toString(16)}. Did you select an Upgrade image or the wrong board?`);
    }
    const bootHdr = await parseAndVerifyEspImage(
      bytes, board.bootloaderOffset, board.chipId,
      PARTITION_TABLE_OFFSET - board.bootloaderOffset,
      `${board.expectedChip} bootloader`
    );
    if (!bootHdr) {
      throw new Error(`Fresh install merged image for ${board.label} must contain the ${board.expectedChip} bootloader at 0x${board.bootloaderOffset.toString(16)} (magic 0xE9).`);
    }
    const partitions = readPartitionTable(bytes, PARTITION_TABLE_OFFSET);
    if (!partitions || !partitions.ota_0 || !partitions.web_storage) {
      throw new Error("Fresh install image is missing an ESP-IDF partition table (ota_0 + web_storage) at 0x8000. Do not flash an Upgrade image in Fresh installation mode.");
    }
    const appHdr = await parseAndVerifyEspImage(
      bytes, partitions.ota_0.offset, board.chipId, partitions.ota_0.size,
      `${board.expectedChip} ota_0 application`
    );
    if (!appHdr) {
      throw new Error(`Fresh install image has no valid ${board.expectedChip} application at ota_0 (0x${partitions.ota_0.offset.toString(16)}).`);
    }
    const minTotalLength = partitions.web_storage.offset + partitions.web_storage.size;
    if (bytes.length < minTotalLength) {
      throw new Error(`Fresh install image is truncated (${bytes.length} bytes; expected at least ${minTotalLength} bytes including complete web_storage).`);
    }
  } else {
    if (readPartitionTable(bytes, PARTITION_TABLE_OFFSET) !== null) {
      throw new Error("Selected file contains a partition table at 0x8000 (it looks like a Fresh merged image). Use Fresh installation mode or choose an *-upgrade.bin image.");
    }
    const app0Hdr = await parseAndVerifyEspImage(
      bytes, 0, board.chipId, UPGRADE_APP1_REL_OFFSET,
      `${board.expectedChip} ota_0 upgrade image`
    );
    if (!app0Hdr) {
      throw new Error(`Upgrade image must start with an ${board.expectedChip} application header at 0x0 (magic 0xE9).`);
    }
    const app1Hdr = await parseAndVerifyEspImage(
      bytes, UPGRADE_APP1_REL_OFFSET, board.chipId, UPGRADE_WEB_REL_OFFSET - UPGRADE_APP1_REL_OFFSET,
      `${board.expectedChip} ota_1 upgrade image`
    );
    const minUpgradeLength = UPGRADE_WEB_REL_OFFSET + WEB_PARTITION_SIZE;
    if (!app1Hdr || bytes.length < minUpgradeLength) {
      throw new Error(`Selected file is truncated or does not match the dual-slot ${board.label} Upgrade layout (expected at least ${minUpgradeLength} bytes covering both OTA slots and complete Web UI).`);
    }
  }
}

export async function esp32s3WatchdogReset(loader) {
  // esptool-js v0.7.1 ESP32S3ROM omits RTC_CNTL_WDT* register constants; write
  // ESP32-S3's RTC_CNTL WDT registers directly (matches esptool.py watchdog_reset).
  const RTC_CNTL_WDTCONFIG0_REG = 0x60008098;
  const RTC_CNTL_WDTCONFIG1_REG = 0x6000809c;
  const RTC_CNTL_WDTWPROTECT_REG = 0x600080b0;
  const RTC_CNTL_WDT_WKEY = 0x50d83aa1;
  const WDT_RESET_CONFIG0 = 0xd0000102; // (1<<31) | (5<<28) | (1<<8) | 2

  await loader.writeReg(RTC_CNTL_WDTWPROTECT_REG, RTC_CNTL_WDT_WKEY);
  await loader.writeReg(RTC_CNTL_WDTCONFIG1_REG, 2000);
  await loader.writeReg(RTC_CNTL_WDTCONFIG0_REG, WDT_RESET_CONFIG0);
  try {
    await loader.writeReg(RTC_CNTL_WDTWPROTECT_REG, 0);
  } catch (_) {
    // USB-Serial/JTAG may drop immediately if the watchdog fires first.
  }
  await new Promise((resolve) => setTimeout(resolve, 600));
}
