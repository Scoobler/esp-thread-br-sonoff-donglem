import test from 'node:test';
import assert from 'node:assert/strict';
import { DongleUsbConnection } from '../dongle-usb-connection.mjs';
import { decodeFrame, encodeFrame } from '../dongle-usb-protocol.mjs';

class Port {
  constructor({ busyReservations = 0, silentReservations = 0 } = {}) {
    this.busyReservations = busyReservations;
    this.silentReservations = silentReservations;
    this.writes = [];
    this.opened = false;
    this.nextSession = 0;
  }
  async open() {
    this.opened = true;
    this.readable = new ReadableStream({ start: (controller) => { this.controller = controller; } });
    this.writable = new WritableStream({ write: (bytes) => this.write(bytes) });
  }
  push(bytes) { this.controller.enqueue(typeof bytes === 'string' ? new TextEncoder().encode(bytes) : bytes); }
  write(bytes) {
    const copy = new Uint8Array(bytes); this.writes.push(copy);
    const text = new TextDecoder().decode(copy);
    if (text.startsWith('\x1dDMCON/1 RESERVE ')) {
      const nonce = text.split(' ')[2].trim();
      if (this.busyReservations-- > 0) this.push(`DMCON/1 BUSY ${nonce}\r\n`);
      else if (this.silentReservations-- > 0) return;
      else this.push(`DMCON/1 CHALLENGE ${nonce} fedcba9876543210fedcba9876543210\r\n`);
    } else if (text.startsWith('\x1dDMCON/1 ACTIVATE ')) this.push('DMUSB/1 READY\r\n');
    else if (text.startsWith('DMUSB/1 NEGOTIATE ')) this.push(`DMUSB/1 ACK ${text.split(' ')[2].trim()}\r\n`);
    else if (copy.at(-1) === 0) {
      const frame = decodeFrame(copy).object;
      if (frame.type === 'hello') {
        this.nextSession += 1;
        this.push(encodeFrame({ v: 1, type: 'hello_ack', session_id: `000000000000000${this.nextSession}`, payload: { version: 1 } }));
      } else if (frame.type === 'close') {
        this.push(encodeFrame({ v: 1, type: 'close_ack', session_id: frame.session_id, payload: {} }));
        this.push('DMUSB/1 IDLE 0000000000000000\r\n');
      }
    } else if (text.startsWith('DMUSB/1 RELEASE ')) this.push('DMUSB/1 CONSOLE\r\n');
  }
  async setSignals() {}
  async close() {
    assert.equal(this.readable.locked, false);
    assert.equal(this.writable.locked, false);
    this.readable = null; this.writable = null; this.opened = false;
  }
}

class Serial extends EventTarget {
  constructor(port) { super(); this.port = port; this.requestCount = 0; }
  async requestPort() { this.requestCount += 1; return this.port; }
  disconnect() { this.dispatchEvent(Object.assign(new Event('disconnect'), { port: this.port })); }
  reconnect() { this.dispatchEvent(Object.assign(new Event('connect'), { port: this.port })); }
}

test('connection retries BUSY with a fresh nonce and releases on orderly close without replaying RPC', async () => {
  const port = new Port({ busyReservations: 1 }); const serial = new Serial(port); const nonces = [];
  const waits = [];
  const manager = new DongleUsbConnection(serial, {
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; },
    wait: async (ms) => waits.push(ms),
  });
  const session = await manager.start();
  assert.equal(session.session_id, '0000000000000001');
  assert.equal(serial.requestCount, 1);
  assert.equal(nonces.length, 2); assert.notEqual(nonces[0], nonces[1]);
  assert.deepEqual(waits, [1500]);
  assert.equal(port.writes.filter((bytes) => bytes.at(-1) === 0).length, 1); // HELLO only
  await manager.close();
  assert.equal(manager.port, null); assert.equal(manager.transport, null); assert.equal(port.opened, false);
  assert.equal(port.writes.filter((bytes) => bytes.at(-1) === 0).length, 2); // HELLO + CLOSE
});

test('physical Web Serial disconnect clears state and reconnect auto-opens with a fresh session', async () => {
  const port = new Port(); const serial = new Serial(port);
  const manager = new DongleUsbConnection(serial, { nonceFactory: () => '1234567890abcdef'.repeat(2) });
  const sessions = []; manager.on('connected', (session) => sessions.push(session.session_id));
  const states = []; manager.on('state', (state) => states.push(state));
  await manager.start();
  let disconnected;
  manager.on('disconnected', (reason) => { disconnected = reason; });
  serial.disconnect();
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(disconnected, 'USB_REMOVED');
  assert.equal(manager.port, null); assert.equal(manager.transport, null);
  serial.reconnect();
  await new Promise((resolve) => setTimeout(resolve, 20));
  assert.ok(manager.port); assert.equal(manager.transport.state, 'NEGOTIATED_SESSION');
  assert.equal(serial.requestCount, 1); // the previously granted physical port was reopened
  assert.equal(sessions.length, 2); assert.notEqual(sessions[0], sessions[1]);
  assert.equal(states.filter((state) => state === 'CONNECTING').length, 2);
  await manager.close();
});

test('failed connect performs bounded attempts with new identities and closes port', async () => {
  const port = new Port({ busyReservations: 99 }); const serial = new Serial(port); const nonces = [];
  const manager = new DongleUsbConnection(serial, {
    attempts: 2,
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; },
    wait: async () => {},
  });
  await assert.rejects(manager.start(), (cause) => cause.code === 'BUSY');
  assert.equal(nonces.length, 2); assert.notEqual(nonces[0], nonces[1]);
  assert.equal(manager.port, null); assert.equal(port.opened, false);
});

test('silent stale session waits through recovery, reopens the reader and retries with a fresh nonce', async () => {
  const port = new Port({ silentReservations: 1 }); const serial = new Serial(port); const nonces = []; const waits = [];
  const manager = new DongleUsbConnection(serial, {
    attempts: 2,
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; },
    wait: async (ms) => waits.push(ms),
  });
  await manager.start();
  assert.deepEqual(waits, [7000]);
  assert.equal(nonces.length, 2); assert.notEqual(nonces[0], nonces[1]);
  assert.equal(serial.requestCount, 1); assert.equal(manager.transport.state, 'NEGOTIATED_SESSION');
  await manager.close();
});

test('same manager reconnects after orderly close with fresh activation identity', async () => {
  const port = new Port(); const serial = new Serial(port); const nonces = [];
  const manager = new DongleUsbConnection(serial, {
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; }
  });
  const sessions = [];
  manager.on('connected', (session) => sessions.push(session.session_id));
  await manager.start();
  await manager.close();
  assert.equal(manager.port, null);
  await manager.start();
  assert.equal(serial.requestCount, 2);
  assert.equal(nonces.length, 2);
  assert.notEqual(nonces[0], nonces[1]);
  assert.equal(sessions.length, 2);
  assert.notEqual(sessions[0], sessions[1]);
  await manager.close();
});

test('startup retries use fresh identities and recover within the bounded qualification window', async () => {
  const port = new Port({ silentReservations: 2 }); const serial = new Serial(port); const nonces = []; const waits = [];
  const manager = new DongleUsbConnection(serial, {
    attempts: 3,
    connectionBudgetMs: 30000,
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; },
    wait: async (ms) => waits.push(ms),
  });
  const startedAt = Date.now();
  await manager.start();
  assert.ok(Date.now() - startedAt < 30000);
  assert.equal(nonces.length, 3);
  assert.equal(new Set(nonces).size, 3);
  assert.deepEqual(waits, [7000, 7000]);
  assert.equal(manager.transport.state, 'NEGOTIATED_SESSION');
  await manager.close();
});

test('cancelling startup cancels the reader and releases the selected port', async () => {
  const port = new Port({ silentReservations: 5 }); const serial = new Serial(port);
  const manager = new DongleUsbConnection(serial, { attempts: 3, wait: async () => {} });
  const started = manager.start();
  for (let turn = 0; turn < 50 && port.writes.length === 0; turn += 1) await new Promise((resolve) => setImmediate(resolve));
  assert.ok(port.writes.length > 0);
  await manager.cancelStart();
  await assert.rejects(started, (cause) => cause.code === 'CANCELLED');
  assert.equal(manager.port, null);
  assert.equal(manager.transport, null);
  assert.equal(port.opened, false);
});
