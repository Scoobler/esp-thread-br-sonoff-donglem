// Browser-side DMPKG1 reader. It only prepares ESP32 flash segments; it has
// no serial protocol or path to the onboard MG24.
const MAGIC = [0x44, 0x4d, 0x50, 0x4b, 0x47, 0x31, 0x00, 0x00];
const HEADER_SIZE = 12;
const MAX_MANIFEST_SIZE = 64 * 1024;
const RCP_SIZE = 0xa0000;
const SHA256 = /^[a-f0-9]{64}$/i;
const VARIANTS = {
  full: { destructive: true, forceRcp: false, roles: ["bootloader", "partition_table", "ota_0", "web_storage", "rcp_fw"] },
  upgrade: { destructive: false, forceRcp: false, roles: ["partition_table", "ota_0", "ota_1", "web_storage", "rcp_fw"] },
  "full+rcp": { destructive: true, forceRcp: true, roles: ["bootloader", "partition_table", "ota_0", "web_storage", "rcp_fw"] },
  "upgrade+rcp": { destructive: false, forceRcp: true, roles: ["partition_table", "ota_0", "ota_1", "web_storage", "rcp_fw"] }
};
const SEGMENTS = {
  bootloader: [0x1000, 0x7000], partition_table: [0x8000, 0x1000],
  ota_0: [0x20000, 0x300000], ota_1: [0x320000, 0x300000],
  web_storage: [0x620000, 0x80000], rcp_fw: [0x6a0000, RCP_SIZE]
};
const PROTECTED = [[0x9000, 0x6000], [0xf000, 0x2000], [0x11000, 0x1000]];
const fail = (message) => { throw new Error(`Invalid DMPKG1 package: ${message}`); };
const object = (value) => value !== null && typeof value === "object" && !Array.isArray(value);
const integer = (value) => Number.isSafeInteger(value) && value >= 0;
const text = (value) => typeof value === "string" && value.length > 0;
const hash = (value) => typeof value === "string" && SHA256.test(value);
const overlaps = (start, length, otherStart, otherLength) => start < otherStart + otherLength && otherStart < start + length;

export const expectedVariant = (mode, forceRcp) => {
  if (mode !== "fresh" && mode !== "upgrade") throw new Error("Unknown flash mode");
  return `${mode === "fresh" ? "full" : "upgrade"}${forceRcp ? "+rcp" : ""}`;
};
export const isDmpkg1 = (data) => {
  const bytes = new Uint8Array(data);
  return bytes.length >= HEADER_SIZE && MAGIC.every((value, index) => bytes[index] === value);
};
export const sha256 = async (data) => {
  const digest = await crypto.subtle.digest("SHA-256", data);
  return [...new Uint8Array(digest)].map((value) => value.toString(16).padStart(2, "0")).join("");
};

function validateHeader(manifest, variant) {
  if (!object(manifest) || manifest.schema_version !== 1) fail("unsupported schema");
  for (const name of ["package_id", "release_identity", "source_identity"]) if (!text(manifest[name])) fail(`missing ${name}`);
  if (!object(manifest.esp32) || !text(manifest.esp32.firmware_version)) fail("invalid ESP32 metadata");
  if (!object(manifest.flash) || manifest.flash.partition_layout !== "dongle-m-v3-rcp" || manifest.flash.destructive !== VARIANTS[variant].destructive) fail("invalid flash policy");
  const rcp = manifest.rcp;
  if (!object(rcp) || rcp.force_update_once !== VARIANTS[variant].forceRcp || rcp.normal_update_trigger !== "both_baud_probes_fail" ||
      !text(rcp.update_id) || !text(rcp.firmware_version) || !Number.isSafeInteger(rcp.expected_uart_baud) || rcp.expected_uart_baud <= 0 ||
      !hash(rcp.image_sha256) || !integer(rcp.image_length) || rcp.image_length === 0 || rcp.image_path !== "/dongle_rcp/mg24.gbl" ||
      rcp.storage_path !== "/dongle_rcp" || rcp.storage_image_length !== RCP_SIZE || !hash(rcp.storage_image_sha256)) fail("invalid RCP metadata");
}

export async function parseDmpkg1(data, selection) {
  const bytes = new Uint8Array(data);
  if (!isDmpkg1(bytes)) fail("missing DMPKG1 header");
  const length = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint32(8, true);
  if (length === 0 || length > MAX_MANIFEST_SIZE || HEADER_SIZE + length > bytes.length) fail("truncated or oversized manifest");
  let manifest;
  try { manifest = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes.subarray(HEADER_SIZE, HEADER_SIZE + length))); } catch (_) { fail("malformed JSON manifest"); }
  const variant = manifest?.variant;
  if (!Object.hasOwn(VARIANTS, variant)) fail("unsupported variant");
  if (variant !== expectedVariant(selection.mode, selection.forceRcp)) fail("package variant does not match selected operation");
  validateHeader(manifest, variant);
  const payload = bytes.subarray(HEADER_SIZE + length);
  const policy = VARIANTS[variant];
  const entries = manifest.flash.segments;
  if (!Array.isArray(entries) || entries.length !== policy.roles.length || entries.some((entry, index) => !object(entry) || entry.role !== policy.roles[index])) fail("unexpected flash segment set");
  let payloadOffset = 0;
  const flashRanges = [];
  const segments = [];
  for (const entry of entries) {
    const rule = SEGMENTS[entry.role];
    if (!rule || !integer(entry.payload_offset) || !integer(entry.length) || entry.length === 0 || !hash(entry.sha256) ||
        entry.payload_offset !== payloadOffset || entry.flash_offset !== rule[0] || entry.length > rule[1] || entry.payload_offset + entry.length > payload.length) fail(`unsafe ${entry.role} segment`);
    if (entry.role === "rcp_fw" && entry.length !== RCP_SIZE) fail("rcp_fw must occupy 640 KiB");
    if (!policy.destructive && PROTECTED.some(([address, size]) => overlaps(rule[0], entry.length, address, size))) fail(`upgrade ${entry.role} overlaps preserved state`);
    if (flashRanges.some(([address, size]) => overlaps(rule[0], entry.length, address, size))) fail("overlapping flash segments");
    const contents = payload.subarray(entry.payload_offset, entry.payload_offset + entry.length);
    if ((await sha256(contents)).toLowerCase() !== entry.sha256.toLowerCase()) fail(`${entry.role} SHA-256 mismatch`);
    payloadOffset += entry.length;
    flashRanges.push([rule[0], entry.length]);
    segments.push({ role: entry.role, address: rule[0], data: contents });
  }
  if (payloadOffset !== payload.length) fail("unreferenced or truncated payload");
  const rcp = segments.find((entry) => entry.role === "rcp_fw");
  if ((await sha256(rcp.data)).toLowerCase() !== manifest.rcp.storage_image_sha256.toLowerCase()) fail("rcp_fw SHA-256 mismatch");
  return { manifest, variant, destructive: policy.destructive, segments };
}

export function parseLegacyRaw(data, selection, board = null) {
  const bytes = new Uint8Array(data);
  if (selection.forceRcp) throw new Error("A +RCP DMPKG1 package is required when MG24 firmware is selected");
  if (bytes.length === 0) throw new Error("Selected firmware file is empty");
  const bootOffset = board?.bootloaderOffset ?? 0x1000;
  const expectedChip = board?.expectedChip ?? "ESP32";
  if (selection.mode === "fresh") {
    if (bytes.length <= bootOffset || bytes[bootOffset] !== 0xe9) {
      throw new Error(`Fresh install merged image must contain an ${expectedChip} bootloader at 0x${bootOffset.toString(16)}`);
    }
    return { destructive: true, segments: [{ role: "legacy-full", address: 0, data: bytes }] };
  }
  if (bytes[0] !== 0xe9) throw new Error(`Upgrade image should start with an ${expectedChip} application header (0xE9)`);
  return { destructive: false, segments: [{ role: "legacy-upgrade", address: 0x20000, data: bytes }] };
}

export function selectPublishedPackage(manifest, selection, boardId = "dongle-m") {
  if (!object(manifest)) throw new Error("Invalid published firmware manifest");
  const variant = expectedVariant(selection.mode, selection.forceRcp);
  const scope = object(manifest.boards) ? manifest.boards[boardId] : (boardId === "dongle-m" ? manifest : null);
  if (!object(scope)) throw new Error(`No published ${variant} package is available for ${boardId}`);
  const record = object(scope.packages) ? scope.packages[variant] : (!selection.forceRcp ? scope[selection.mode === "fresh" ? "full" : "upgrade"] : null);
  if (!object(record) || !text(record.file) || !hash(record.sha256)) throw new Error(`No published ${variant} package is available`);
  return record;
}
