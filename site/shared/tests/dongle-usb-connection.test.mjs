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
  const disconnects = []; manager.on('disconnected', (reason) => disconnects.push(reason));
  const started = manager.start();
  for (let turn = 0; turn < 50 && port.writes.length === 0; turn += 1) await new Promise((resolve) => setImmediate(resolve));
  assert.ok(port.writes.length > 0);
  await manager.cancelStart();
  await assert.rejects(started, (cause) => cause.code === 'CANCELLED');
  assert.equal(manager.port, null);
  assert.equal(manager.transport, null);
  assert.equal(port.opened, false);
  assert.deepEqual(disconnects, ['CANCELLED']);
});

class PlannedTransport {
  constructor(plan) { this.plan = plan; this.listeners = new Map(); this.state = 'RAW_CONSOLE'; this.readFault = null; }
  on(name, callback) { if (!this.listeners.has(name)) this.listeners.set(name, new Set()); this.listeners.get(name).add(callback); }
  emit(name, value) { for (const callback of this.listeners.get(name) || []) callback(value); }
  async activate() {
    for (const stage of this.plan.stages || []) this.emit('stage', stage);
    if (this.plan.code) throw Object.assign(new Error(this.plan.code), { code: this.plan.code });
    this.state = 'NEGOTIATED_SESSION';
    return { session_id: this.plan.sessionId };
  }
  async disconnect() { this.state = 'RAW_CONSOLE'; }
  async close() { await this.disconnect(); }
}

function plannedTransportFactory(plans) {
  let index = 0;
  return async (port) => { await port.open(); return new PlannedTransport(plans[index++]); };
}

test('first-open recovery gets a fresh attempt after ambiguous negotiation within the total budget', async () => {
  const port = new Port(); const serial = new Serial(port); const nonces = []; const waits = [];
  const plans = [
    { stages: ['reservation-start'], code: 'READ_DATA_LOSS' },
    { stages: ['activation-write-started', 'negotiation-start', 'ack-wait-start'], code: 'NEGOTIATION_TIMEOUT' },
    { stages: ['activation-write-started', 'hello-ack-wait-start'], code: 'NEGOTIATION_TIMEOUT' },
    { stages: ['activation-write-started', 'negotiation-complete'], sessionId: '0000000000000004' },
  ];
  let clock = 0;
  const manager = new DongleUsbConnection(serial, {
    attempts: 5, connectionBudgetMs: 30000,
    now: () => clock,
    wait: async (ms) => { waits.push(ms); clock += ms; },
    nonceFactory: () => { const nonce = `${String(nonces.length + 1).padStart(2, '0')}`.repeat(16); nonces.push(nonce); return nonce; },
    transportFactory: plannedTransportFactory(plans),
  });
  const stages = []; manager.on('attempt-failed', (detail) => stages.push(detail));
  const session = await manager.start();
  assert.equal(session.session_id, '0000000000000004');
  assert.equal(nonces.length, 4); assert.equal(new Set(nonces).size, 4);
  assert.deepEqual(waits, [1500, 7000, 7000]);
  assert.equal(clock, 15500);
  assert.deepEqual(stages.map(({ code, stage, sessionMayBeActive }) => [code, stage, sessionMayBeActive]), [
    ['READ_DATA_LOSS', 'reservation-start', false],
    ['NEGOTIATION_TIMEOUT', 'ack-wait-start', true],
    ['NEGOTIATION_TIMEOUT', 'hello-ack-wait-start', true],
  ]);
  assert.equal(manager.port, port);
  await manager.close();
});

test('ambiguous retries stop at the overall budget with port cleanup and no post-deadline attempt', async () => {
  const port = new Port(); const serial = new Serial(port); const waits = []; let clock = 0; let calls = 0;
  const manager = new DongleUsbConnection(serial, {
    attempts: 5, connectionBudgetMs: 8000,
    now: () => clock,
    wait: async (ms) => { waits.push(ms); clock += ms; },
    transportFactory: async (selectedPort) => {
      await selectedPort.open();
      return new PlannedTransport({ stages: ['activation-write-started', 'hello-ack-wait-start'], code: 'NEGOTIATION_TIMEOUT' });
    },
  });
  manager.on('attempt', () => { calls += 1; });
  await assert.rejects(manager.start(), (cause) => cause.code === 'CONNECTION_TIMEOUT');
  assert.equal(calls, 2);
  assert.deepEqual(waits, [7000]);
  assert.equal(manager.port, null); assert.equal(manager.transport, null); assert.equal(port.opened, false);
});

test('cancellation interrupts the ambiguous-owner recovery wait and reports cancellation', async () => {
  const port = new Port(); const serial = new Serial(port); const disconnected = []; let waitStarted;
  const manager = new DongleUsbConnection(serial, {
    transportFactory: async (selectedPort) => {
      await selectedPort.open();
      return new PlannedTransport({ stages: ['activation-write-started'], code: 'NEGOTIATION_TIMEOUT' });
    },
    wait: () => new Promise((resolve) => { waitStarted = resolve; }),
  });
  manager.on('disconnected', (reason) => disconnected.push(reason));
  const started = manager.start();
  for (let turn = 0; turn < 50 && !waitStarted; turn += 1) await new Promise((resolve) => setImmediate(resolve));
  assert.equal(typeof waitStarted, 'function');
  await manager.cancelStart();
  await assert.rejects(started, (cause) => cause.code === 'CANCELLED');
  assert.deepEqual(disconnected, ['CANCELLED']);
  assert.equal(manager.port, null); assert.equal(port.opened, false);
  waitStarted?.(); // settle the deliberately non-cancellable test timer
});
