export const LIMITS = Object.freeze({ decoded: 2048, json: 2044, encoded: 2057, wire: 2058, depth: 8 });
export const CRC32 = (data) => {
  let crc = 0xffffffff;
  for (const byte of data) { crc ^= byte; for (let bit = 0; bit < 8; bit += 1) crc = (crc & 1) ? (crc >>> 1) ^ 0xedb88320 : crc >>> 1; }
  return (crc ^ 0xffffffff) >>> 0;
};

const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true });
const hex = (value, width) => value.toString(16).padStart(width, '0');
function strictJson(text) {
  let p = 0;
  const space = () => { while (/\s/.test(text[p] || '')) p += 1; };
  const string = () => {
    if (text[p++] !== '"') throw new Error('invalid JSON string');
    let value = '';
    while (p < text.length) {
      const c = text[p++];
      if (c === '"') return value;
      if (c === '\0' || c < ' ') throw new Error('NUL/control in JSON string');
      if (c === '\\') {
        if (p >= text.length) throw new Error('invalid escape');
        const e = text[p++];
        if ('"\\/bfnrt'.includes(e)) { value += e; continue; }
        if (e !== 'u' || !/^[0-9a-fA-F]{4}$/.test(text.slice(p, p + 4))) throw new Error('invalid escape');
        const code = parseInt(text.slice(p, p + 4), 16); p += 4; if (code === 0) throw new Error('NUL in JSON escape'); value += String.fromCharCode(code); continue;
      }
      if (c.charCodeAt(0) >= 0x80) { const encoded = encoder.encode(c); new TextDecoder('utf-8', { fatal: true }).decode(encoded); }
      value += c;
    }
    throw new Error('unterminated string');
  };
  const value = (depth) => {
    if (depth > LIMITS.depth) throw new Error('JSON nesting too deep'); space(); const c = text[p];
    if (c === '{') { p += 1; const keys = new Set(); space(); if (text[p] === '}') { p += 1; return; } for (;;) { space(); const key = string(); if (keys.has(key)) throw new Error('duplicate JSON key'); keys.add(key); space(); if (text[p++] !== ':') throw new Error('missing colon'); value(depth + 1); space(); if (text[p] === '}') { p += 1; return; } if (text[p++] !== ',') throw new Error('missing comma'); } }
    if (c === '[') { p += 1; space(); if (text[p] === ']') { p += 1; return; } for (;;) { value(depth + 1); space(); if (text[p] === ']') { p += 1; return; } if (text[p++] !== ',') throw new Error('missing comma'); } }
    if (c === '"') { string(); return; }
    if (text.startsWith('true', p)) { p += 4; return; } if (text.startsWith('false', p)) { p += 5; return; } if (text.startsWith('null', p)) { p += 4; return; }
    const number = text.slice(p).match(/^-?(?:0|[1-9][0-9]*)(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?/); if (!number) throw new Error('invalid JSON value'); p += number[0].length;
  };
  value(0); space(); if (p !== text.length) throw new Error('trailing JSON data'); return JSON.parse(text);
}
export const sessionId = (value) => {
  if (typeof value !== 'bigint' || value < 0n || value > 0xffffffffffffffffn) throw new Error('invalid session id');
  return value.toString(16).padStart(16, '0');
};

export function encodeFrame(object) {
  const json = JSON.stringify(object);
  const bytes = encoder.encode(json);
  if (bytes.length > LIMITS.json || bytes.includes(0)) throw new Error('JSON payload exceeds protocol limits');
  const decoded = new Uint8Array(bytes.length + 4); decoded.set(bytes);
  const crc = CRC32(bytes); for (let i = 0; i < 4; i += 1) decoded[bytes.length + i] = (crc >>> (8 * i)) & 0xff;
  const out = new Uint8Array(LIMITS.wire); let codeIndex = 0; let write = 1; let code = 1;
  for (const byte of decoded) { if (byte === 0) { out[codeIndex] = code; codeIndex = write++; code = 1; } else { out[write++] = byte; code += 1; if (code === 0xff) { out[codeIndex] = code; codeIndex = write++; code = 1; } } }
  out[codeIndex] = code; out[write++] = 0;
  if (write > LIMITS.wire) throw new Error('encoded frame exceeds protocol limits');
  return out.slice(0, write);
}

export function decodeFrame(wire) {
  if (!(wire instanceof Uint8Array) || wire.length === 0 || wire.length > LIMITS.wire || wire.at(-1) !== 0) throw new Error('invalid wire frame');
  const decoded = new Uint8Array(LIMITS.decoded); let read = 0; let write = 0;
  while (read < wire.length - 1) {
    const code = wire[read++]; if (code === 0 || read + code - 1 > wire.length - 1) throw new Error('invalid COBS frame');
    for (let i = 1; i < code; i += 1) { if (write >= LIMITS.decoded) throw new Error('decoded frame too large'); decoded[write++] = wire[read++]; }
    if (code !== 0xff && read < wire.length - 1) { if (write >= LIMITS.decoded) throw new Error('decoded frame too large'); decoded[write++] = 0; }
  }
  if (write < 4) throw new Error('frame too short');
  const jsonBytes = decoded.slice(0, write - 4); const expected = decoded[write - 4] | (decoded[write - 3] << 8) | (decoded[write - 2] << 16) | (decoded[write - 1] << 24);
  if (CRC32(jsonBytes) !== (expected >>> 0)) throw new Error('CRC mismatch');
  const text = decoder.decode(jsonBytes); const object = strictJson(text);
  return { object, json: text };
}

export function negotiationLine(nonce) {
  if (!/^[0-9a-f]{32}$/.test(nonce)) throw new Error('invalid negotiation nonce');
  return `DMUSB/1 NEGOTIATE ${nonce}\r\n`;
}
export function acknowledgementLine(nonce) { return `DMUSB/1 ACK ${nonce}\r\n`; }
export function validAcknowledgement(line, nonce) { return line === acknowledgementLine(nonce); }
