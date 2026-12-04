import assert from 'node:assert/strict';
import test from 'node:test';
import { DongleUsbTransport } from '../dongle-usb-transport.mjs';
import { decodeFrame, encodeFrame } from '../dongle-usb-protocol.mjs';

class FakeSerial {
  constructor({ rawBeforeAck = '', rawBeforeReady = '', badFirstAck = false, blockedWrites = false, unavailable = false } = {}) {
    this.readerLocked = false; this.queue = []; this.waiters = []; this.writes = []; this.writerLocked = false; this.rawBeforeAck = rawBeforeAck; this.rawBeforeReady = rawBeforeReady; this.badFirstAck = badFirstAck; this.negotiateCount = 0; this.blockedWrites = blockedWrites; this.unavailable = unavailable;
    this.readable = { getReader: () => { if (this.readerLocked) throw new TypeError('readable locked'); this.readerLocked = true; const owner = this; const reader = { read() { if (this !== reader) throw new TypeError('Illegal invocation'); return owner.read(); }, cancel() { if (this !== reader) throw new TypeError('Illegal invocation'); while (owner.waiters.length) owner.waiters.shift()({ done: true }); return Promise.resolve(); }, releaseLock() { if (this !== reader) throw new TypeError('Illegal invocation'); owner.readerLocked = false; } }; return reader; } };
    this.writable = { getWriter: () => { if (this.writerLocked) throw new TypeError('locked'); this.writerLocked = true; const owner = this; const writer = { write(bytes) { if (this !== writer) throw new TypeError('Illegal invocation'); return owner.write(bytes); }, abort() { if (this !== writer) throw new TypeError('Illegal invocation'); return Promise.resolve(); }, releaseLock() { if (this !== writer) throw new TypeError('Illegal invocation'); owner.writerLocked = false; } }; return writer; } };
  }
  read() { if (this.queue.length) return Promise.resolve({ value: this.queue.shift(), done: false }); return new Promise((resolve) => this.waiters.push(resolve)); }
  push(bytes) { const value = bytes instanceof Uint8Array ? bytes : new TextEncoder().encode(bytes); const waiter = this.waiters.shift(); if (waiter) waiter({ value, done: false }); else this.queue.push(value); }
  write(bytes) { if (this.blockedWrites) return new Promise(() => {}); this.writes.push(new Uint8Array(bytes)); const text = new TextDecoder().decode(bytes); if (text === 'dongle usb-management\r\n') { if (this.rawBeforeReady) this.push(`${this.rawBeforeReady}\r\n`); if (!this.unavailable) this.push('DMUSB/1 READY\r\n'); } else if (text.startsWith('DMUSB/1 NEGOTIATE ')) { const nonce = text.split(' ')[2].trim(); this.negotiateCount += 1; if (this.rawBeforeAck) this.push(`${this.rawBeforeAck}\r\n`); this.push(`DMUSB/1 ACK ${this.badFirstAck && this.negotiateCount === 1 ? 'ffffffffffffffffffffffffffffffff' : nonce}\r\n`); } else if (bytes.at(-1) === 0) { const frame = decodeFrame(bytes).object; this.push(encodeFrame(frame.type === 'close' ? { v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} } : { v: 1, type: 'hello_ack', session_id: '0123456789abcdef', payload: {} })); } return Promise.resolve(); }
}

test('console activation waits for exact READY before negotiation and binary HELLO', async () => {
  const serial = new FakeSerial({ rawBeforeReady: 'esp32>' }); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef');
  const textWrites = serial.writes.map((bytes) => new TextDecoder().decode(bytes));
  assert.equal(textWrites[0], 'dongle usb-management\r\n');
  assert.match(textWrites[1], /^DMUSB\/1 NEGOTIATE /);
  assert.equal(serial.writes[2].at(-1), 0);
  await transport.close();
});

test('unavailable console management fails without negotiation bytes and permits retry', async () => {
  const serial = new FakeSerial({ unavailable: true }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef'), (e) => e.code === 'NEGOTIATION_TIMEOUT');
  assert.equal(serial.writes.length, 1);
  serial.unavailable = false;
  await transport.activate('0123456789abcdef0123456789abcdef');
  await transport.disconnect();
});

test('simulated serial negotiates only after printable nonce acknowledgement', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  const ack = await transport.negotiate('0123456789abcdef0123456789abcdef');
  assert.equal(ack.session_id, '0123456789abcdef'); assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.close(); assert.equal(transport.state, 'RAW_CONSOLE');
});

test('negotiation scans raw log lines and releases the writer for repeated sessions', async () => {
  const serial = new FakeSerial({ rawBeforeAck: 'I startup log' }); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef'); assert.equal(serial.writerLocked, false);
  await transport.close(); await transport.negotiate('fedcba9876543210fedcba9876543210'); assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.disconnect(); assert.equal(serial.writerLocked, false);
});

test('failed negotiation cleans reader and permits a later negotiation', async () => {
  const serial = new FakeSerial({ badFirstAck: true }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.negotiate('0123456789abcdef0123456789abcdef'), (e) => e.code === 'NEGOTIATION_TIMEOUT');
  assert.equal(serial.writerLocked, false); await transport.negotiate('0123456789abcdef0123456789abcdef'); assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.disconnect();
});

test('blocked writer fails boundedly and cleanup does not retain the stream lock', async () => {
  const serial = new FakeSerial({ blockedWrites: true }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.negotiate('0123456789abcdef0123456789abcdef'), (e) => e.code === 'WRITE_TIMEOUT');
  assert.equal(transport.state, 'RAW_CONSOLE'); assert.equal(transport.reader, null);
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
  const second = transport.request('device.get_info', {}, 100); await new Promise((resolve) => setImmediate(resolve));
  const requestFrames = serial.writes.filter((x) => x.at(-1) === 0).map((x) => decodeFrame(x).object).filter((x) => x.type === 'request');
  assert.deepEqual(requestFrames.map((x) => x.request_id), [1, 2]);
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 1, payload: { ok: true, result: { late: true } } }));
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 2, payload: { ok: true, result: { current: true } } }));
  assert.deepEqual(await second, { current: true }); transport.disconnect();
});

test('heartbeat expires independently of request admission', async () => {
  const serial = new FakeSerial(); let now = 0; const timers = [];
  const transport = new DongleUsbTransport(serial, { now: () => now, setTimer: (fn, ms) => { const item = { fn, ms }; timers.push(item); return item; }, clearTimer: () => {} });
  await transport.negotiate('0123456789abcdef0123456789abcdef'); assert.ok(timers.some((timer) => timer.ms === 2000));
  now = 6001; await timers.find((timer) => timer.ms === 2000).fn(); assert.equal(transport.state, 'RAW_CONSOLE');
});

test('default native timer bindings preserve the required global receiver', async () => {
  const originalSet = globalThis.setTimeout; const originalClear = globalThis.clearTimeout;
  globalThis.setTimeout = function (...args) { if (this !== globalThis) throw new TypeError('Illegal invocation'); return originalSet.apply(globalThis, args); };
  globalThis.clearTimeout = function (...args) { if (this !== globalThis) throw new TypeError('Illegal invocation'); return originalClear.apply(globalThis, args); };
  try {
    const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
    await transport.negotiate('0123456789abcdef0123456789abcdef'); await transport.disconnect();
  } finally { globalThis.setTimeout = originalSet; globalThis.clearTimeout = originalClear; }
});

test('raw monitoring shares the reader across repeated activation, RPC and CLOSE', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial); const raw = [];
  transport.on('raw', (text) => raw.push(text));
  transport.startRawMonitor(); serial.push('startup\r\n');
  await new Promise((resolve) => setTimeout(resolve, 30));
  for (let i = 0; i < 3; i += 1) {
    await transport.activate('0123456789abcdef0123456789abcdef');
    const response = transport.request('device.get_info');
    await new Promise((resolve) => setImmediate(resolve));
    const request = serial.writes.map((bytes) => { try { return decodeFrame(bytes).object; } catch { return null; } }).filter((frame) => frame?.type === 'request').at(-1);
    serial.push(encodeFrame({ v: 1, type: 'response', session_id: transport.sessionId, request_id: request.request_id, payload: { ok: true, result: { cycle: i } } }));
    assert.deepEqual(await response, { cycle: i });
    // Simulate CLOSE ACK and trailing worker output in a single serial read.
    const write = serial.write.bind(serial);
    serial.write = (bytes) => { let frame; try { frame = decodeFrame(bytes).object; } catch {} if (frame?.type !== 'close') return write(bytes); serial.writes.push(new Uint8Array(bytes)); const ack = encodeFrame({ v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} }); const tail = new TextEncoder().encode('worker stopped\r\n'); serial.push(Uint8Array.from([...ack, ...tail])); return Promise.resolve(); };
    await transport.close(); serial.write = write;
    transport.startRawMonitor();
    await new Promise((resolve) => setTimeout(resolve, 30));
  }
  assert.match(raw.join(''), /startup/);
  assert.equal(raw.join('').split('worker stopped').length - 1, 3);
  await transport.disconnect(); assert.equal(serial.readerLocked, false); assert.equal(serial.waiters.length, 0);
});
