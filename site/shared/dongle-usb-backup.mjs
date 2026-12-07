import { CRC32 } from './dongle-usb-protocol.mjs';

const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true });

function bytesToHex(bytes) {
  let value = '';
  for (const byte of bytes) value += byte.toString(16).padStart(2, '0');
  return value;
}

function hexToBytes(value, expectedLength) {
  if (typeof value !== 'string' || value.length !== expectedLength * 2 || !/^(?:[0-9a-f]{2})+$/i.test(value)) {
    throw new Error('Invalid transfer chunk encoding');
  }
  const bytes = new Uint8Array(expectedLength);
  for (let i = 0; i < expectedLength; i += 1) bytes[i] = Number.parseInt(value.slice(i * 2, i * 2 + 2), 16);
  return bytes;
}

function assertTransfer(info) {
  if (!Number.isSafeInteger(info?.total_bytes) || info.total_bytes < 1 ||
      !Number.isSafeInteger(info?.chunk_bytes) || info.chunk_bytes < 1 || info.chunk_bytes > 512 ||
      !Number.isSafeInteger(info?.crc32) || info.crc32 < 0 || info.crc32 > 0xffffffff) {
    throw new Error('Invalid transfer bounds');
  }
}

export async function downloadBackup(rpc, sections, { signal } = {}) {
  const start = await rpc('backup.begin', { sections });
  assertTransfer(start);
  if (start.total_bytes > 32768) throw new Error('Backup exceeds the firmware transfer limit');
  const bytes = new Uint8Array(start.total_bytes);
  let offset = 0;
  let sequence = 0;
  try {
    while (offset < bytes.length) {
      if (signal?.aborted) throw new DOMException('Backup cancelled', 'AbortError');
      const length = Math.min(start.chunk_bytes, bytes.length - offset);
      const part = await rpc('backup.read', { offset, sequence, length });
      if (part.offset !== offset || part.sequence !== sequence || part.length !== length ||
          !Number.isSafeInteger(part.crc32) || part.crc32 < 0 || part.crc32 > 0xffffffff) {
        throw new Error('Backup chunk metadata mismatch');
      }
      const chunk = hexToBytes(part.data_hex, length);
      if (CRC32(chunk) !== part.crc32) throw new Error('Backup chunk integrity check failed');
      bytes.set(chunk, offset);
      offset += length;
      sequence += 1;
    }
    if (signal?.aborted) throw new DOMException('Backup cancelled', 'AbortError');
    if (CRC32(bytes) !== start.crc32) throw new Error('Backup transfer integrity check failed');
    const backup = JSON.parse(decoder.decode(bytes));
    bytes.fill(0);
    return backup;
  } catch (error) {
    try { await rpc('backup.abort', {}); } catch { /* session cleanup also discards the buffer */ }
    bytes.fill(0);
    throw error;
  }
}

export async function restoreBackup(rpc, backup, { maxBytes = 32768, chunkBytes = 512 } = {}) {
  const bytes = encoder.encode(JSON.stringify(backup));
  if (bytes.length < 1 || bytes.length > maxBytes || chunkBytes < 1 || chunkBytes > 512) {
    bytes.fill(0);
    throw new Error('Restore payload exceeds the bounded firmware transfer limit');
  }
  const expectedCrc = CRC32(bytes);
  let commitAttempted = false;
  try {
    const start = await rpc('restore.begin', { total_bytes: bytes.length, crc32: expectedCrc });
    if (!start?.ready || start.chunk_bytes !== chunkBytes) throw new Error('Restore transfer was not accepted');
    let offset = 0;
    let sequence = 0;
    while (offset < bytes.length) {
      const chunk = bytes.slice(offset, Math.min(offset + chunkBytes, bytes.length));
      const crc32 = CRC32(chunk);
      const accepted = await rpc('restore.chunk', { offset, sequence, crc32, data_hex: bytesToHex(chunk) });
      if (accepted.received_bytes !== offset + chunk.length) throw new Error('Restore transfer offset mismatch');
      offset += chunk.length;
      sequence += 1;
    }
    /* Commit is the only mutating request and is never retried after a lost response. */
    commitAttempted = true;
    return await rpc('restore.commit', {});
  } catch (error) {
    if (!commitAttempted) {
      try { await rpc('restore.abort', {}); } catch { /* session cleanup also discards staging */ }
    }
    throw error;
  } finally {
    bytes.fill(0);
  }
}
