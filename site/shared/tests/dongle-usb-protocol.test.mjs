import assert from 'node:assert/strict';
import test from 'node:test';
import { readFileSync } from 'node:fs';
import { CRC32, decodeFrame, encodeFrame, negotiationLine, sessionId, validAcknowledgement } from '../dongle-usb-protocol.mjs';

const vectors = JSON.parse(readFileSync(new URL('../../../tools/release/usb_protocol/vectors.json', import.meta.url)));
const bytes = (hex) => Uint8Array.from(hex.match(/../g).map((x) => parseInt(x, 16)));
const wireForJson = (text) => {
  const raw = new TextEncoder().encode(text); const decoded = new Uint8Array(raw.length + 4); decoded.set(raw); const crc = CRC32(raw);
  for (let i = 0; i < 4; i += 1) decoded[raw.length + i] = (crc >>> (8 * i)) & 0xff;
  const out = []; let codeIndex = 0; out.push(0); let code = 1;
  for (const byte of decoded) { if (byte === 0) { out[codeIndex] = code; codeIndex = out.length; out.push(0); code = 1; } else { out.push(byte); code += 1; if (code === 0xff) { out[codeIndex] = code; codeIndex = out.length; out.push(0); code = 1; } } }
  out[codeIndex] = code; out.push(0); return Uint8Array.from(out);
};

test('shared empty-object vector is byte-for-byte compatible', () => {
  const frame = encodeFrame({}); assert.deepEqual(frame, bytes(vectors.empty_object.wire_hex)); assert.deepEqual(decodeFrame(frame).object, {});
});
test('limits, session IDs, and negotiation nonce matching', () => {
  assert.equal(sessionId(0x0123456789abcdefn), vectors.session_id); assert.throws(() => sessionId(1n << 64n));
  const nonce = '0123456789abcdef0123456789abcdef'; assert.equal(negotiationLine(nonce), `DMUSB/1 NEGOTIATE ${nonce}\r\n`); assert.ok(validAcknowledgement(`DMUSB/1 ACK ${nonce}\r\n`, nonce)); assert.ok(!validAcknowledgement('DMUSB/1 ACK 0'.padEnd(39, '0') + '\r\n', nonce));
  assert.throws(() => encodeFrame({ text: 'x'.repeat(2050) }));
});
test('CRC and malformed frames recover at the next delimiter', () => {
  const frame = encodeFrame({ a: 1 }); const bad = frame.slice(); bad[2] ^= 1; assert.throws(() => decodeFrame(bad)); assert.deepEqual(decodeFrame(encodeFrame({ b: 2 })).object, { b: 2 });
});
test('strict JSON rejects duplicate keys, NUL, and deep nesting', () => {
  for (const text of ['{"a":1,"a":2}', '{"a":"\\u0000"}', '{"a":' + '['.repeat(9) + '0' + ']'.repeat(9) + '}']) {
    assert.throws(() => decodeFrame(wireForJson(text)));
  }
  const invalid = wireForJson('{"a":"x"}'); invalid[6] ^= 0x80; assert.throws(() => decodeFrame(invalid));
});
