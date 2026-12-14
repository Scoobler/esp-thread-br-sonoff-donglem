import assert from 'node:assert/strict';
import test from 'node:test';
import { DongleUsbTransport } from '../dongle-usb-transport.mjs';
import { decodeFrame, encodeFrame } from '../dongle-usb-protocol.mjs';

class FakeSerial {
  constructor({ rawBeforeAck = '', rawBeforeReady = '', badFirstAck = false, blockedWrites = false, unavailable = false, busyReservation = false, busyActivation = false, challengeNonce = null, interleavedBusyReservation = false, framedControlResponses = false } = {}) {
    this.readerLocked = false; this.queue = []; this.waiters = []; this.writes = []; this.writerLocked = false; this.rawBeforeAck = rawBeforeAck; this.rawBeforeReady = rawBeforeReady; this.badFirstAck = badFirstAck; this.negotiateCount = 0; this.blockedWrites = blockedWrites; this.unavailable = unavailable; this.busyReservation = busyReservation; this.busyActivation = busyActivation; this.challengeNonce = challengeNonce; this.interleavedBusyReservation = interleavedBusyReservation; this.framedControlResponses = framedControlResponses;
    this.readable = { getReader: () => { if (this.readerLocked) throw new TypeError('readable locked'); this.readerLocked = true; const owner = this; const reader = { read() { if (this !== reader) throw new TypeError('Illegal invocation'); return owner.read(); }, cancel() { if (this !== reader) throw new TypeError('Illegal invocation'); while (owner.waiters.length) owner.waiters.shift()({ done: true }); return Promise.resolve(); }, releaseLock() { if (this !== reader) throw new TypeError('Illegal invocation'); owner.readerLocked = false; } }; return reader; } };
    this.writable = { getWriter: () => { if (this.writerLocked) throw new TypeError('locked'); this.writerLocked = true; const owner = this; const writer = { write(bytes) { if (this !== writer) throw new TypeError('Illegal invocation'); return owner.write(bytes); }, abort() { if (this !== writer) throw new TypeError('Illegal invocation'); return Promise.resolve(); }, releaseLock() { if (this !== writer) throw new TypeError('Illegal invocation'); owner.writerLocked = false; } }; return writer; } };
  }
  read() { if (this.queue.length) return Promise.resolve({ value: this.queue.shift(), done: false }); return new Promise((resolve) => this.waiters.push(resolve)); }
  push(bytes) { const value = bytes instanceof Uint8Array ? bytes : new TextEncoder().encode(bytes); const waiter = this.waiters.shift(); if (waiter) waiter({ value, done: false }); else this.queue.push(value); }
  write(bytes) { if (this.blockedWrites) return new Promise(() => {}); this.writes.push(new Uint8Array(bytes)); const text = new TextDecoder().decode(bytes); if (text.startsWith('\x1dDMCON/1 RESERVE ')) { const nonce = text.slice('\x1dDMCON/1 RESERVE '.length).trim(); if (this.busyReservation) { const body = `DMCON/1 BUSY ${nonce}\r\n`; const busy = this.framedControlResponses ? `\r\n${body}\r\n` : body; this.push(this.interleavedBusyReservation ? `Nam\r\n${body}\r\ne of command\r\n` : busy); } else { this.challenge = 'fedcba9876543210fedcba9876543210'; const challenge = `DMCON/1 CHALLENGE ${this.challengeNonce || nonce} ${this.challenge}\r\n`; this.push(this.framedControlResponses ? `\r\n${challenge}\r\n` : challenge); } } else if (text.startsWith('\x1dDMCON/1 ACTIVATE ')) { const nonce = text.split(' ')[2]; if (this.busyActivation) this.push(`DMCON/1 BUSY ${nonce}\r\n`); else if (!this.unavailable) this.push('DMUSB/1 READY\r\n'); } else if (text === 'dongle usb-management\r\n') { if (this.rawBeforeReady) this.push(`${this.rawBeforeReady}\r\n`); if (!this.unavailable) this.push('DMUSB/1 READY\r\n'); } else if (text.startsWith('DMUSB/1 NEGOTIATE ')) { const nonce = text.split(' ')[2].trim(); this.negotiateCount += 1; if (this.rawBeforeAck) this.push(`${this.rawBeforeAck}\r\n`); this.push(`DMUSB/1 ACK ${this.badFirstAck && this.negotiateCount === 1 ? 'ffffffffffffffffffffffffffffffff' : nonce}\r\n`); } else if (text.startsWith('DMUSB/1 RELEASE ')) { this.push('DMUSB/1 CONSOLE\r\n'); } else if (bytes.at(-1) === 0) { const frame = decodeFrame(bytes).object; if (frame.type === 'close') { this.push(encodeFrame({ v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} })); this.push('DMUSB/1 IDLE 0000000000000000\r\n'); } else if (frame.type === 'hello') this.push(encodeFrame({ v: 1, type: 'hello_ack', session_id: '0123456789abcdef', payload: {} })); } return Promise.resolve(); }
}

test('management open awaits RTS then DTR before any reader or negotiation', async () => {
  const serial = new FakeSerial(); const calls = []; let finishRts; let finishDtr;
  serial.open = async (options) => { calls.push(['open', options]); };
  serial.setSignals = (signals) => { calls.push(['signal', signals]); return new Promise((resolve) => { if ('requestToSend' in signals) finishRts = resolve; else finishDtr = resolve; }); };
  serial.close = async () => { calls.push(['close']); };
  const opening = DongleUsbTransport.open(serial);
  await new Promise((resolve) => setImmediate(resolve));
  assert.deepEqual(calls.map((item) => item[0]), ['open', 'signal']);
  assert.deepEqual(calls[1][1], { requestToSend: false });
  assert.equal(serial.readerLocked, false); assert.equal(serial.writes.length, 0);
  finishRts(); await new Promise((resolve) => setImmediate(resolve));
  assert.deepEqual(calls[2], ['signal', { dataTerminalReady: false }]);
  assert.equal(serial.readerLocked, false); assert.equal(serial.writes.length, 0);
  finishDtr(); const transport = await opening;
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); await transport.close();
  await transport.disconnect(); await serial.close();
  assert.deepEqual(calls.map((item) => item[0]), ['open', 'signal', 'signal', 'close']);
});

for (const failingSignal of ['requestToSend', 'dataTerminalReady']) {
  test(`management open handles ${failingSignal} failure without starting serial I/O`, async () => {
    const serial = new FakeSerial(); const calls = []; const cause = new Error('signal rejected');
    serial.open = async () => { calls.push('open'); };
    serial.setSignals = async (signals) => { const name = Object.keys(signals)[0]; calls.push(name); if (name === failingSignal) throw cause; };
    serial.close = async () => { calls.push('close'); };
    await assert.rejects(DongleUsbTransport.open(serial), (e) => e.code === 'SIGNAL_SETUP_FAILED' && e.stage === failingSignal && e.cause === cause && e.portOpen === false);
    assert.deepEqual(calls, failingSignal === 'requestToSend' ? ['open', 'requestToSend', 'close'] : ['open', 'requestToSend', 'dataTerminalReady', 'close']);
    assert.equal(serial.readerLocked, false); assert.equal(serial.writes.length, 0);
  });
}

test('failed serial open does not set signals or attempt close', async () => {
  const serial = new FakeSerial(); const calls = []; const cause = new Error('open failed');
  serial.open = async () => { calls.push('open'); throw cause; };
  serial.setSignals = async () => { calls.push('signal'); }; serial.close = async () => { calls.push('close'); };
  await assert.rejects(DongleUsbTransport.open(serial), (e) => e === cause);
  assert.deepEqual(calls, ['open']);
});

test('management open retains close failure and open-port status for caller recovery', async () => {
  const serial = new FakeSerial(); const signalError = new Error('signal failure'); const closeError = new Error('close failure');
  serial.open = async () => {}; serial.setSignals = async () => { throw signalError; }; serial.close = async () => { throw closeError; };
  await assert.rejects(DongleUsbTransport.open(serial), (e) => e.code === 'SIGNAL_SETUP_FAILED' && e.cause === signalError && e.cleanupError === closeError && e.portOpen === true);
});

test('each reopened management connection initializes signals again', async () => {
  const serial = new FakeSerial(); const calls = [];
  serial.open = async () => calls.push('open'); serial.setSignals = async (signals) => calls.push(Object.keys(signals)[0]); serial.close = async () => calls.push('close');
  for (let i = 0; i < 2; i += 1) { const transport = await DongleUsbTransport.open(serial); await transport.disconnect(); await serial.close(); }
  assert.deepEqual(calls, ['open', 'requestToSend', 'dataTerminalReady', 'close', 'open', 'requestToSend', 'dataTerminalReady', 'close']);
});

test('Stage 6D activation echoes a fresh board challenge before READY and binary HELLO', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' });
  const textWrites = serial.writes.map((bytes) => new TextDecoder().decode(bytes));
  assert.equal(textWrites[0], '\x1dDMCON/1 RESERVE 0123456789abcdef0123456789abcdef\r\n');
  assert.equal(textWrites[1], '\x1dDMCON/1 ACTIVATE 0123456789abcdef0123456789abcdef fedcba9876543210fedcba9876543210\r\n');
  assert.match(textWrites[2], /^DMUSB\/1 NEGOTIATE /);
  assert.equal(serial.writes[3].at(-1), 0);
  await transport.close();
});

test('production activation accepts CRLF-guarded control responses', async () => {
  const serial = new FakeSerial({ framedControlResponses: true }); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' });
  const textWrites = serial.writes.map((bytes) => new TextDecoder().decode(bytes));
  assert.equal(textWrites[0], '\x1dDMCON/1 RESERVE 0123456789abcdef0123456789abcdef\r\n');
  assert.equal(textWrites[1], '\x1dDMCON/1 ACTIVATE 0123456789abcdef0123456789abcdef fedcba9876543210fedcba9876543210\r\n');
  assert.match(textWrites[2], /^DMUSB\/1 NEGOTIATE /);
  await transport.close();
});

test('activation requires deliberate firmware selection before any control write', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef'), (e) => e.code === 'FIRMWARE_MODE_REQUIRED');
  assert.equal(serial.writes.length, 0);
  await transport.disconnect();
});

test('board BUSY at reservation or activation never sends negotiation or binary data', async () => {
  for (const busyOption of ['busyReservation', 'busyActivation']) {
    const serial = new FakeSerial({ [busyOption]: true }); const transport = new DongleUsbTransport(serial);
    await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' }), (e) => e.code === 'BUSY');
    const writes = serial.writes.map((bytes) => new TextDecoder().decode(bytes));
    assert.equal(writes.length, busyOption === 'busyReservation' ? 1 : 2);
    assert.equal(writes.some((line) => line.startsWith('DMUSB/1 NEGOTIATE ')), false);
    assert.equal(serial.writes.some((bytes) => bytes.at(-1) === 0), false);
    await transport.disconnect();
  }
});

test('production parser recognizes a framed BUSY response amid console output', async () => {
  const serial = new FakeSerial({ busyReservation: true, interleavedBusyReservation: true }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' }), (e) => e.code === 'BUSY');
  assert.equal(serial.writes.length, 1);
  assert.match(new TextDecoder().decode(serial.writes[0]), /^\x1dDMCON\/1 RESERVE /);
  await transport.disconnect();
});

test('mismatched board challenge never produces an ACTIVATE or negotiation write', async () => {
  const serial = new FakeSerial({ challengeNonce: 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa' }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' }));
  const writes = serial.writes.map((bytes) => new TextDecoder().decode(bytes));
  assert.equal(writes.length, 1);
  assert.equal(writes[0].startsWith('\x1dDMCON/1 RESERVE '), true);
  await transport.disconnect();
});

test('Stage 6D activation waits for a fresh console prompt after receive loss', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  transport.resetInputAfterLoss();
  const activation = transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'stage6d' });
  await waitUntil(() => serial.waiters.length > 0);
  assert.equal(serial.writes.length, 0);
  serial.push('\r\ndongle> ');
  await activation;
  assert.equal(new TextDecoder().decode(serial.writes[0]), '\x1dDMCON/1 RESERVE 0123456789abcdef0123456789abcdef\r\n');
  await transport.close(); await transport.disconnect();
});

test('unavailable console management fails without negotiation bytes and permits retry', async () => {
  const serial = new FakeSerial({ unavailable: true }); const transport = new DongleUsbTransport(serial);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }), (e) => e.code === 'NEGOTIATION_TIMEOUT');
  assert.equal(serial.writes.length, 1);
  serial.unavailable = false;
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  await transport.disconnect();
});

test('simulated serial negotiates only after printable nonce acknowledgement', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  const ack = await transport.negotiate('0123456789abcdef0123456789abcdef');
  assert.equal(ack.session_id, '0123456789abcdef'); assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.close(); assert.equal(transport.state, 'RAW_CONSOLE');
});

test('CLOSE retains transport ownership until the fresh release challenge is echoed', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef'); await transport.close();
  assert.equal(new TextDecoder().decode(serial.writes.at(-1)), 'DMUSB/1 RELEASE 0000000000000000\r\n');
  assert.equal(transport.state, 'RAW_CONSOLE'); await transport.disconnect();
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

test('failed RPC retains the structured service result for accurate restore reporting', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef');
  const pending = transport.request('restore.commit');
  await new Promise((resolve) => setImmediate(resolve));
  serial.push(encodeFrame({ v: 1, type: 'response', session_id: '0123456789abcdef', request_id: 1,
    payload: { ok: false, error: { code: 'OPERATION_FAILED' }, result: { outcome: 'failed_rolled_back' } } }));
  await assert.rejects(pending, (cause) => cause.code === 'OPERATION_FAILED' && cause.result.outcome === 'failed_rolled_back');
  await transport.disconnect();
});

test('disconnect rejects an outstanding request without replay', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.negotiate('0123456789abcdef0123456789abcdef'); const pending = transport.request('device.get_info'); const cleanup = transport.disconnect('DISCONNECTED');
  await assert.rejects(pending, (e) => e.code === 'DISCONNECTED'); await cleanup; assert.equal(serial.writes.filter((x) => x.at(-1) === 0).length, 1);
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

test('suspending heartbeat retains expiry detection and recovers raw output before renegotiation', async () => {
  let now = 10000; const serial = new FakeSerial(); const raw = []; const states = [];
  const transport = new DongleUsbTransport(serial, { now: () => now });
  transport.on('raw', (text) => raw.push(text)); transport.on('state', (state) => states.push(state));
  transport.startRawMonitor(); await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  transport.suspendHeartbeat();
  const pending = transport.request('device.get_info', {}, 30000);
  await new Promise((resolve) => setImmediate(resolve));
  const beforeExpiry = serial.writes.length;
  now += 7001;
  transport.deadlineTimer._onTimeout();
  await assert.rejects(pending, (e) => e.code === 'SESSION_EXPIRED');
  assert.equal(transport.state, 'RECOVERING');
  await assert.rejects(transport.request('device.get_info'), (e) => e.code === 'NOT_NEGOTIATED');
  const closes = [transport.close(), transport.close()];
  setTimeout(() => serial.push('delayed worker output\r\n> '), 5);
  await Promise.all(closes);
  assert.equal(transport.state, 'RAW_CONSOLE');
  await new Promise((resolve) => setTimeout(resolve, 35));
  assert.match(raw.join(''), /delayed worker output/);
  assert.equal(serial.writes.length, beforeExpiry, 'no RPC or CLOSE bytes after expiry');
  await transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' });
  assert.equal(transport.state, 'NEGOTIATED_SESSION');
  assert.ok(states.includes('RECOVERING')); assert.ok(states.includes('RAW_CONSOLE'));
  await transport.close(); await transport.disconnect();
});

test('expired queued session writes never reach the serial port', async () => {
  let now = 10000; const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial, { now: () => now });
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); transport.suspendHeartbeat();
  let release; transport.writeTail = new Promise((resolve) => { release = resolve; });
  const pending = transport.request('device.get_info', {}, 30000); const count = serial.writes.length;
  now += 7001; transport.deadlineTimer._onTimeout();
  await assert.rejects(pending, (e) => e.code === 'SESSION_EXPIRED');
  release(); await transport.writeTail; await transport.close();
  assert.equal(serial.writes.length, count); await transport.disconnect();
});

test('recovery holds activation until the device idle window has elapsed', async () => {
  let now = 10000; const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial, { now: () => now });
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); transport.suspendHeartbeat();
  now += 5500; transport.deadlineTimer._onTimeout();
  assert.equal(transport.state, 'RECOVERING');
  await assert.rejects(transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' }), (e) => e.code === 'BUSY');
  await transport.close(); assert.equal(transport.state, 'RAW_CONSOLE');
  await transport.disconnect();
});

test('a request that times out while queued is not transmitted later', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); transport.suspendHeartbeat();
  let release; transport.writeTail = new Promise((resolve) => { release = resolve; });
  const count = serial.writes.length;
  await assert.rejects(transport.request('device.get_info', {}, 10), (e) => e.code === 'TIMEOUT');
  release(); await transport.writeTail; assert.equal(serial.writes.length, count);
  await Promise.all([transport.disconnect(), transport.disconnect()]);
  assert.equal(serial.readerLocked, false);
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
    await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
    const response = transport.request('device.get_info');
    await new Promise((resolve) => setImmediate(resolve));
    const request = serial.writes.map((bytes) => { try { return decodeFrame(bytes).object; } catch { return null; } }).filter((frame) => frame?.type === 'request').at(-1);
    serial.push(encodeFrame({ v: 1, type: 'response', session_id: transport.sessionId, request_id: request.request_id, payload: { ok: true, result: { cycle: i } } }));
    assert.deepEqual(await response, { cycle: i });
    // Simulate CLOSE ACK and trailing worker output in a single serial read.
    const write = serial.write.bind(serial);
    serial.write = (bytes) => { const text = new TextDecoder().decode(bytes); if (text.startsWith('DMUSB/1 RELEASE ')) { serial.writes.push(new Uint8Array(bytes)); const tail = new TextEncoder().encode('DMUSB/1 CONSOLE\r\nworker stopped\r\n> '); serial.push(tail); return Promise.resolve(); } let frame; try { frame = decodeFrame(bytes).object; } catch {} if (frame?.type !== 'close') return write(bytes); serial.writes.push(new Uint8Array(bytes)); const ack = encodeFrame({ v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} }); const idle = new TextEncoder().encode('DMUSB/1 IDLE 0000000000000000\r\n'); serial.push(Uint8Array.from([...ack, ...idle])); return Promise.resolve(); };
    await transport.close(); serial.write = write;
    transport.startRawMonitor();
    await new Promise((resolve) => setTimeout(resolve, 30));
  }
  assert.match(raw.join(''), /startup/);
  assert.equal(raw.join('').split('worker stopped').length - 1, 3);
  await transport.disconnect(); assert.equal(serial.readerLocked, false); assert.equal(serial.waiters.length, 0);
});

class CursorConsoleSerial extends FakeSerial {
  constructor(ansi) { super(); this.ansi = ansi; this.queryCount = 0; this.readyForCommand = true; this.events = []; }
  write(bytes) {
    const text = new TextDecoder().decode(bytes);
    if (text.startsWith('DMUSB/1 RELEASE ')) {
      this.writes.push(new Uint8Array(bytes)); this.push('DMUSB/1 CONSOLE\r\n');
      setTimeout(() => {
        this.push('worker stopped\r\n');
        if (this.ansi) { this.push('\x1b['); setTimeout(() => this.push('6n\0'), 5); }
        else { this.readyForCommand = true; this.push('> '); }
      }, 20);
      return Promise.resolve();
    }
    if (text === '\x1b[1;80R') {
      this.events.push('reply'); this.queryCount += 1;
      if (this.queryCount % 2 === 1) {
        this.push('\x1b[999C\0\x1b['); setTimeout(() => this.push('6n\0'), 5);
      } else { this.push('> '); this.readyForCommand = true; }
      return Promise.resolve();
    }
    if (text === 'dongle usb-management\r\n') {
      assert.equal(this.readyForCommand, true, 'command was sent before console handover');
      this.events.push('command'); this.readyForCommand = false;
    }
    let frame; try { frame = decodeFrame(bytes).object; } catch {}
    if (frame?.type === 'close') {
      this.writes.push(new Uint8Array(bytes));
      this.push(encodeFrame({ v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} }));
      this.push('DMUSB/1 IDLE 0000000000000000\r\n');
      return Promise.resolve();
    }
    return super.write(bytes);
  }
}

for (const monitoring of [true, false]) {
  test(`fragmented cursor queries are answered before repeated activation (raw monitor ${monitoring})`, async () => {
    const serial = new CursorConsoleSerial(true); const transport = new DongleUsbTransport(serial); const raw = [];
    transport.on('raw', (text) => raw.push(text));
    if (monitoring) transport.startRawMonitor();
    for (let i = 0; i < 3; i += 1) {
      await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
      const rpc = transport.request('device.get_info');
      await new Promise((resolve) => setImmediate(resolve));
      const requests = serial.writes.filter((b) => b.at(-1) === 0).map((b) => { try { return decodeFrame(b).object; } catch { return null; } }).filter((o) => o?.type === 'request');
      serial.push(encodeFrame({ v: 1, type: 'response', session_id: transport.sessionId, request_id: requests.at(-1).request_id, payload: { ok: true, result: { cycle: i } } }));
      assert.deepEqual(await rpc, { cycle: i }); await transport.close();
    }
    await transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' });
    assert.deepEqual(serial.events, ['command', 'reply', 'reply', 'command', 'reply', 'reply', 'command', 'reply', 'reply', 'command']);
    assert.match(raw.join(''), /worker stopped/); await transport.disconnect(); assert.equal(serial.readerLocked, false);
  });
}

test('plain console prompt supports repeated activation without cursor responses', async () => {
  const serial = new CursorConsoleSerial(false); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); await transport.close();
  await transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' });
  assert.deepEqual(serial.events, ['command', 'command']); await transport.disconnect();
});

test('missing console prompt times out without transmitting a management command', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); await transport.close();
  const count = serial.writes.length;
  await assert.rejects(transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' }), (e) => e.code === 'CONSOLE_SYNC_TIMEOUT');
  assert.equal(serial.writes.length, count); assert.equal(transport.state, 'RAW_CONSOLE');
  serial.push('\r\n> '); await transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' }); await transport.disconnect();
});

test('raw monitoring answers queries even before activation is requested', async () => {
  const serial = new CursorConsoleSerial(true); const transport = new DongleUsbTransport(serial);
  transport.startRawMonitor(); await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }); await transport.close();
  await new Promise((resolve) => setTimeout(resolve, 100));
  assert.deepEqual(serial.events, ['command', 'reply', 'reply']);
  await transport.activate('fedcba9876543210fedcba9876543210', { firmwareMode: 'legacy-v2' });
  assert.deepEqual(serial.events, ['command', 'reply', 'reply', 'command']); await transport.disconnect();
});

test('cursor-query bytes inside a management frame never trigger terminal replies', async () => {
  const serial = new FakeSerial(); const transport = new DongleUsbTransport(serial); const events = [];
  transport.on('event', (item) => events.push(item));
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  serial.push(encodeFrame({ v: 1, type: 'event', session_id: transport.sessionId, payload: { text: '\x1b[6n' } }));
  await new Promise((resolve) => setTimeout(resolve, 25));
  assert.equal(events.length, 1);
  assert.equal(serial.writes.some((bytes) => new TextDecoder().decode(bytes) === '\x1b[1;80R'), false);
  await transport.disconnect();
});

test('initial fragmented query cannot be mistaken for an idle plain console', async () => {
  const serial = new CursorConsoleSerial(true); const transport = new DongleUsbTransport(serial);
  serial.readyForCommand = false; serial.push('\x1b[');
  setTimeout(() => serial.push('6n\0'), 200);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  assert.deepEqual(serial.events, ['reply', 'reply', 'command']); await transport.disconnect();
});

class ErrorStreamSerial extends FakeSerial {
  constructor() { super(); this.pendingError = null; this.releases = 0; this.readable = this.makeStream(); }
  makeStream() {
    const owner = this;
    return { getReader() {
      if (owner.readerLocked) throw new TypeError('readable locked'); owner.readerLocked = true;
      const reader = {
        read() {
          if (owner.pendingError) { const item = owner.pendingError; owner.pendingError = null; if (item.replace) owner.readable = owner.makeStream(); return Promise.reject(item.error); }
          if (owner.queue.length) return Promise.resolve({ value: owner.queue.shift(), done: false });
          return new Promise((resolve, reject) => owner.waiters.push({ resolve, reject }));
        },
        cancel() { while (owner.waiters.length) owner.waiters.shift().resolve({ done: true }); return Promise.resolve(); },
        releaseLock() { assert.equal(owner.readerLocked, true); owner.readerLocked = false; owner.releases += 1; },
      }; return reader;
    } };
  }
  push(bytes) { const value = bytes instanceof Uint8Array ? bytes : new TextEncoder().encode(bytes); const waiter = this.waiters.shift(); if (waiter) waiter.resolve({ value, done: false }); else this.queue.push(value); }
  fail(name, replace = true) {
    const cause = Object.assign(new Error(name), { name }); const waiter = this.waiters.shift();
    if (waiter) { if (replace) this.readable = this.makeStream(); waiter.reject(cause); }
    else this.pendingError = { error: cause, replace };
  }
}

const waitUntil = async (predicate, timeout = 1000) => {
  const end = Date.now() + timeout; while (!predicate()) { if (Date.now() >= end) throw new Error('condition timeout'); await new Promise((resolve) => setTimeout(resolve, 5)); }
};

test('initial overrun releases reader, replaces stream and waits for a fresh prompt', async () => {
  const serial = new ErrorStreamSerial(); const calls = []; let openOptions;
  serial.open = async (options) => { openOptions = options; calls.push('open'); };
  serial.setSignals = async (signals) => calls.push(Object.keys(signals)[0]); serial.close = async () => {};
  serial.fail('BufferOverrunError');
  const transport = await DongleUsbTransport.open(serial); const recovered = [];
  transport.on('read-recovered', (event) => recovered.push(event.name));
  transport.startRawMonitor();
  await waitUntil(() => recovered.length === 1);
  assert.deepEqual(calls, ['open', 'requestToSend', 'dataTerminalReady']); assert.equal(openOptions.bufferSize, 65536);
  assert.ok(serial.releases >= 1); assert.equal(serial.writes.length, 0);
  const activation = transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  await new Promise((resolve) => setTimeout(resolve, 30)); assert.equal(serial.writes.length, 0);
  serial.push('\r\n> '); await activation; assert.equal(transport.state, 'NEGOTIATED_SESSION');
  await transport.disconnect(); assert.equal(serial.readerLocked, false);
});

test('recoverable read error during console sync discards partial query and resumes on replacement', async () => {
  const serial = new ErrorStreamSerial(); const transport = new DongleUsbTransport(serial);
  const activation = transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  await waitUntil(() => serial.waiters.length > 0); serial.push('\x1b[');
  await waitUntil(() => serial.waiters.length > 0); serial.fail('FramingError');
  await waitUntil(() => serial.releases === 1); serial.push('\r\n> ');
  await activation; assert.equal(serial.writes.some((b) => new TextDecoder().decode(b) === '\x1b[1;80R'), false);
  await transport.disconnect();
});

test('fatal read error blocks management and releases reader', async () => {
  const serial = new ErrorStreamSerial(); const transport = new DongleUsbTransport(serial); const faults = [];
  transport.on('read-fault', (failure) => faults.push(failure.code)); transport.startRawMonitor();
  await waitUntil(() => serial.waiters.length > 0); serial.fail('NetworkError', false);
  await waitUntil(() => faults.length > 0); assert.deepEqual(faults, ['READ_FATAL']); assert.equal(serial.readerLocked, false);
  await assert.rejects(transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' }), (e) => e.code === 'READ_FATAL');
  await assert.rejects(transport.negotiate('0123456789abcdef0123456789abcdef'), (e) => e.code === 'READ_FATAL');
  assert.equal(serial.writes.length, 0); await transport.disconnect();
});

test('missing replacement stream fails boundedly without issuing a command', async () => {
  const serial = new ErrorStreamSerial(); const transport = new DongleUsbTransport(serial); transport.startRawMonitor();
  await waitUntil(() => serial.waiters.length > 0); serial.fail('BufferOverrunError', false);
  await waitUntil(() => !!transport.readFault); assert.equal(transport.readFault.code, 'READ_REPLACEMENT_UNAVAILABLE');
  assert.equal(serial.readerLocked, false); assert.equal(serial.writes.length, 0); await transport.disconnect();
});

test('session read loss rejects pending RPC and does not replay it', async () => {
  const serial = new ErrorStreamSerial(); const transport = new DongleUsbTransport(serial);
  await transport.activate('0123456789abcdef0123456789abcdef', { firmwareMode: 'legacy-v2' });
  let admission; transport.on('read-error', () => { admission = transport.request('device.get_info').catch((e) => e.code); });
  const request = transport.request('device.get_info', {}, 30000); await waitUntil(() => serial.waiters.length > 0);
  serial.fail('BufferOverrunError'); await assert.rejects(request, (e) => e.code === 'READ_DATA_LOSS');
  assert.equal(await admission, 'READ_DATA_LOSS');
  const frames = serial.writes.map((b) => { try { return decodeFrame(b).object; } catch { return null; } }).filter((f) => f?.type === 'request');
  assert.equal(frames.length, 1); assert.notEqual(transport.state, 'NEGOTIATED_SESSION');
  await transport.disconnect(); assert.equal(serial.readerLocked, false);
});

test('repeated recoverable stream errors stop after the bounded retry limit', async () => {
  const serial = new ErrorStreamSerial(); const transport = new DongleUsbTransport(serial); let recovered = 0;
  transport.on('read-recovered', () => { recovered += 1; serial.fail('BufferOverrunError'); });
  serial.fail('BufferOverrunError'); transport.startRawMonitor();
  await waitUntil(() => !!transport.readFault);
  assert.equal(recovered, 3); assert.equal(transport.readFault.code, 'READ_RECOVERY_EXHAUSTED');
  assert.equal(serial.writes.length, 0); assert.equal(serial.readerLocked, false); await transport.disconnect();
});
