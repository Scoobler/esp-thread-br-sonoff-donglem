import assert from 'node:assert/strict';
import test from 'node:test';
import { DongleUsbTransport } from '../dongle-usb-transport.mjs';
import { decodeFrame, encodeFrame } from '../dongle-usb-protocol.mjs';

class FakeSerial {
  constructor() { this.queue = []; this.waiters = []; this.writes = []; this.readable = { getReader: () => ({ read: () => this.read(), releaseLock() {} }) }; this.writable = { getWriter: () => ({ write: (bytes) => this.write(bytes), releaseLock() {} }) }; }
  read() { if (this.queue.length) return Promise.resolve({ value: this.queue.shift(), done: false }); return new Promise((resolve) => this.waiters.push(resolve)); }
  push(bytes) { const value = bytes instanceof Uint8Array ? bytes : new TextEncoder().encode(bytes); const waiter = this.waiters.shift(); if (waiter) waiter({ value, done: false }); else this.queue.push(value); }
  write(bytes) { this.writes.push(new Uint8Array(bytes)); const text = new TextDecoder().decode(bytes); if (text.startsWith('DMUSB/1 NEGOTIATE ')) { const nonce = text.split(' ')[2].trim(); this.push(`DMUSB/1 ACK ${nonce}\r\n`); } else if (bytes.at(-1) === 0) { this.push(encodeFrame({ v: 1, type: 'hello_ack', session_id: '0123456789abcdef', payload: {} })); } return Promise.resolve(); }
}

test('simulated serial negotiates only after printable nonce acknowledgement', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  const ack = await transport.negotiate('0123456789abcdef0123456789abcdef');
  assert.equal(ack.session_id, '0123456789abcdef'); assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.close(); assert.equal(transport.state, 'RAW_CONSOLE');
});

test('simulated serial correlates responses and rejects stale sessions', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef');
  const result = transport.request('device.get_info');
  await new Promise((resolve) => setImmediate(resolve));
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: 'ffffffffffffffff', request_id: 1, payload: { ok: true, result: { stale: true } } }));
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 1, payload: { ok: true, result: { fresh: true } } }));
  assert.deepEqual(await result, { fresh: true }); transport.disconnect();
});

test('disconnect rejects an outstanding request without replay', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef'); const pending = transport.request('device.get_info'); transport.disconnect('DISCONNECTED');
  await assert.rejects(pending, (e) => e.code === 'DISCONNECTED'); assert.equal(serial.writes.filter((x) => x.at(-1) === 0).length, 2);
});

test('request timeout consumes its ID and late completion cannot satisfy the next request', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef');
  const first = transport.request('device.get_info', {}, 10); await assert.rejects(first, (e) => e.code === 'TIMEOUT');
  const second = transport.request('device.get_info', {}, 100);
  const requestFrames = serial.writes.filter((x) => x.at(-1) === 0).map((x) => decodeFrame(x).object).filter((x) => x.type === 'request');
  assert.deepEqual(requestFrames.map((x) => x.request_id), [1, 2]);
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 1, payload: { ok: true, result: { late: true } } }));
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 2, payload: { ok: true, result: { current: true } } }));
  assert.deepEqual(await second, { current: true }); transport.disconnect();
});

test('heartbeat expires independently of request admission', async () => {
  const serial = new FakeSerial(); let now = 0; const timers = [];
  const transport = new DongleUsbTransport(serial, { now: () => now, setTimer: (fn, ms) => { const item = { fn, ms }; timers.push(item); return item; }, clearTimer: () => {} });
  await transport.negotiate('0123456789abcdef0123456789abcdef'); assert.equal(timers[0].ms, 2000);
  now = 6001; await timers.shift().fn(); assert.equal(transport.state, 'RAW_CONSOLE');
});
