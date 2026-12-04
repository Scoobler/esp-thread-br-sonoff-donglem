import { decodeFrame, encodeFrame, negotiationLine, validAcknowledgement } from './dongle-usb-protocol.mjs';

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const error = (code) => Object.assign(new Error(code), { code });
const WRITE_BUDGET_MS = 1000;
const MANAGEMENT_COMMAND = 'dongle usb-management\r\n';
const MANAGEMENT_READY = 'DMUSB/1 READY\r\n';

export class DongleUsbTransport {
  constructor(serial, { now = () => Date.now(), setTimer = (...args) => globalThis.setTimeout(...args), clearTimer = (...args) => globalThis.clearTimeout(...args) } = {}) {
    this.serial = serial; this.now = now; this.setTimer = setTimer; this.clearTimer = clearTimer;
    this.state = 'RAW_CONSOLE'; this.sessionId = null; this.pending = null; this.usedIds = new Set(); this.nextId = 1; this.generation = 0;
    this.lastInput = 0; this.lastHeartbeat = 0; this.readBuffer = []; this.reader = null; this.reading = false; this.timers = new Set(); this.listeners = new Map();
    this.writeTail = Promise.resolve(); this.cleanupPromise = null; this.readGeneration = 0;
    this.closeWaiter = null; this.pendingRead = null; this.rawMonitoring = false; this.rawTask = null; this.sessionTask = null;
  }
  on(event, callback) { if (!this.listeners.has(event)) this.listeners.set(event, new Set()); this.listeners.get(event).add(callback); return () => this.listeners.get(event)?.delete(callback); }
  emit(event, value) { for (const callback of this.listeners.get(event) || []) callback(value); }
  async write(bytes) {
    const operation = this.writeTail.then(async () => {
      const writer = this.serial.writable.getWriter();
      try {
        await Promise.race([
          writer.write(bytes),
          sleep(WRITE_BUDGET_MS).then(() => { throw error('WRITE_TIMEOUT'); }),
        ]);
      } catch (cause) {
        try { await Promise.race([writer.abort(cause), sleep(50)]); } catch (_) { /* cleanup is best effort */ }
        throw cause;
      } finally { writer.releaseLock(); }
    });
    this.writeTail = operation.catch(() => {});
    return operation;
  }
  async negotiate(nonce) {
    if (this.state !== 'RAW_CONSOLE') throw error('BUSY');
    await this.stopRawMonitor();
    this.emit('stage', 'negotiation-start');
    try {
      await this.write(new TextEncoder().encode(negotiationLine(nonce)));
      this.emit('stage', 'negotiation-command-written');
      const line = await this.readAcknowledgement(nonce, 1000);
      if (!validAcknowledgement(line, nonce)) throw error('NEGOTIATION_FAILED');
      this.emit('stage', 'ack-matched');
      this.state = 'NEGOTIATING'; this.lastInput = this.now();
      await this.sendRaw({ v: 1, type: 'hello', request_id: 0, payload: { min_version: 1, max_version: 1 } });
      this.emit('stage', 'hello-written');
      const ack = await this.readFrame(1000);
      this.emit('stage', 'hello-ack-received');
      if (ack.object.type !== 'hello_ack' || typeof ack.object.session_id !== 'string' || !/^[0-9a-f]{16}$/.test(ack.object.session_id)) throw error('NEGOTIATION_FAILED');
      this.sessionId = ack.object.session_id; this.state = 'NEGOTIATED_SESSION'; this.lastHeartbeat = this.now(); this.startHeartbeat(); this.sessionTask = this.startReader(); this.emit('stage', 'negotiation-complete'); return ack.object;
    } catch (cause) {
      this.emit('stage', 'negotiation-failed');
      await this.disconnect(cause.code || 'NEGOTIATION_FAILED');
      throw cause;
    }
  }
  async activate(nonce) {
    if (this.state !== 'RAW_CONSOLE') throw error('BUSY');
    await this.stopRawMonitor();
    this.emit('stage', 'console-command-start');
    try {
      await this.write(new TextEncoder().encode(MANAGEMENT_COMMAND));
      this.emit('stage', 'console-command-written');
      const ready = await this.readReady(2000);
      if (ready !== MANAGEMENT_READY) throw error('MANAGEMENT_UNAVAILABLE');
      this.emit('stage', 'ready-matched');
      return await this.negotiate(nonce);
    } catch (cause) {
      this.emit('stage', 'console-command-failed');
      await this.disconnect(cause.code || 'MANAGEMENT_UNAVAILABLE');
      throw cause;
    }
  }
  async request(operation, payload = {}, timeout = 2000) {
    if (this.state !== 'NEGOTIATED_SESSION') throw error('NOT_NEGOTIATED');
    if (this.pending) throw error('BUSY');
    let id = this.nextId; while (this.usedIds.has(id)) { id = (id + 1) >>> 0; if (id === 0) id = 1; }
    this.nextId = (id + 1) >>> 0 || 1; this.usedIds.add(id); const generation = ++this.generation;
    const promise = new Promise(async (resolve, reject) => {
      this.pending = { id, generation, resolve, reject };
      try { await this.sendRaw({ v: 1, type: 'request', request_id: id, session_id: this.sessionId, operation, payload }); }
      catch (e) { if (this.pending?.generation === generation) { this.pending = null; reject(e); } return; }
      const timer = this.setTimer(() => { this.timers.delete(timer); if (this.pending?.generation !== generation) return; this.pending = null; reject(error('TIMEOUT')); }, timeout); this.timers.add(timer);
    });
    return promise;
  }
  async sendRaw(object) { if (this.state === 'RAW_CONSOLE') throw error('RAW_CONSOLE'); await this.write(encodeFrame(object)); }
  startHeartbeat() { this.heartbeatTimer = this.setTimer(async () => { if (this.state !== 'NEGOTIATED_SESSION') return; if (this.now() - this.lastInput > 6000) { this.disconnect('TIMEOUT'); return; } try { await this.sendRaw({ v: 1, type: 'heartbeat', request_id: 0, session_id: this.sessionId, payload: {} }); } catch (_) { this.disconnect('DISCONNECTED'); return; } this.heartbeatTimer = this.setTimer(() => this.startHeartbeat(), 2000); }, 2000); }
  handleFrame(object) {
    this.lastInput = this.now(); if (object.session_id && object.session_id !== this.sessionId) return;
    if (object.type === 'heartbeat_ack') return;
    if (object.type === 'close_ack') { this.closingAcknowledged = true; this.closeWaiter?.resolve(object); this.closeWaiter = null; return; }
    if (object.type === 'response' && this.pending && object.request_id === this.pending.id) { const pending = this.pending; this.pending = null; if (object.payload?.ok) pending.resolve(object.payload.result); else pending.reject(Object.assign(error(object.payload?.error?.code || 'ERROR'), { detail: object.payload?.error })); }
    else if (object.type === 'event') this.emit('event', object);
  }
  async readChunk(timeout) {
    if (!this.reader) this.reader = this.serial.readable.getReader();
    const reader = this.reader; let timer;
    if (!this.pendingRead) this.pendingRead = reader.read();
    const read = this.pendingRead;
    const result = await Promise.race([read, new Promise((resolve) => { timer = this.setTimer(() => resolve({ timeout: true }), timeout); })]);
    if (timer) this.clearTimer(timer);
    if (result.timeout) return null;
    if (this.pendingRead === read) this.pendingRead = null;
    if (result.done) throw error('DISCONNECTED');
    return [...result.value];
  }
  startRawMonitor() {
    this.rawMonitoring = true;
    if (this.state !== 'RAW_CONSOLE' || this.rawTask) return;
    this.rawTask = (async () => {
      try {
        while (this.rawMonitoring && this.state === 'RAW_CONSOLE') {
          if (this.readBuffer.length) this.emit('raw', new TextDecoder().decode(new Uint8Array(this.readBuffer.splice(0))));
          const chunk = await this.readChunk(20);
          if (chunk) this.readBuffer.push(...chunk);
        }
      } catch (cause) { if (this.rawMonitoring && this.state === 'RAW_CONSOLE') this.emit('raw-error', cause); }
    })().finally(() => { this.rawTask = null; });
  }
  async stopRawMonitor() {
    this.rawMonitoring = false;
    if (this.rawTask) await this.rawTask;
  }

  takeLine() {
    for (let i = 1; i < this.readBuffer.length; i += 1) {
      if (this.readBuffer[i - 1] === 13 && this.readBuffer[i] === 10) return this.readBuffer.splice(0, i + 1);
    }
    return null;
  }
  async readLine(timeout) {
    const start = this.now();
    while (this.now() - start < timeout) {
      const line = this.takeLine(); if (line) return String.fromCharCode(...line);
      const chunk = await this.readChunk(Math.min(20, timeout - (this.now() - start))); if (chunk) this.readBuffer.push(...chunk);
    }
    throw error('NEGOTIATION_TIMEOUT');
  }
  async readAcknowledgement(nonce, timeout) {
    const start = this.now();
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      if (validAcknowledgement(line, nonce)) return line;
      this.emit('raw', line);
    }
    throw error('NEGOTIATION_TIMEOUT');
  }
  async readReady(timeout) {
    const start = this.now();
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      if (line === MANAGEMENT_READY) return line;
      this.emit('raw', line);
    }
    throw error('MANAGEMENT_UNAVAILABLE');
  }
  async readFrame(timeout) { const start = this.now(); const bytes = this.readBuffer.splice(0); const finish = () => { const end = bytes.indexOf(0); if (end < 0) return null; this.readBuffer.push(...bytes.slice(end + 1)); return decodeFrame(new Uint8Array(bytes.slice(0, end + 1))); }; while (this.now() - start < timeout) { const existing = finish(); if (existing) return existing; const chunk = await this.readChunk(Math.min(20, timeout - (this.now() - start))); if (!chunk) continue; bytes.push(...chunk); const frame = finish(); if (frame) return frame; } throw error('NEGOTIATION_TIMEOUT'); }
  async startReader() { if (this.reading) return; this.reading = true; const process = (byte) => { this.readBuffer.push(byte); if (byte !== 0) return; const frame = new Uint8Array(this.readBuffer); this.readBuffer = []; try { this.handleFrame(decodeFrame(frame).object); } catch (e) { this.emit('malformed', e); } }; try { const initial = this.readBuffer.splice(0); for (const byte of initial) process(byte); while (this.state === 'NEGOTIATED_SESSION' && !this.closingAcknowledged) { const chunk = await this.readChunk(1000); if (!chunk) continue; for (const byte of chunk) { if (this.closingAcknowledged) this.readBuffer.push(byte); else process(byte); } } } catch (e) { if (this.state === 'NEGOTIATED_SESSION') this.disconnect(e.code || 'DISCONNECTED'); } finally { this.reading = false; } }
  restoreRaw(reason = 'DISCONNECTED') {
    if (this.pending) { this.pending.reject(error(reason)); this.pending = null; }
    for (const timer of this.timers) this.clearTimer(timer); this.timers.clear();
    if (this.heartbeatTimer) this.clearTimer(this.heartbeatTimer); this.heartbeatTimer = null;
    this.state = 'RAW_CONSOLE'; this.sessionId = null; this.emit('state', this.state);
  }
  async disconnect(reason = 'DISCONNECTED') {
    if (!this.cleanupPromise) {
      await this.stopRawMonitor();
      this.restoreRaw(reason);
      this.cleanupPromise = (async () => {
        const reader = this.reader; this.reader = null; this.readGeneration += 1;
        if (reader) { try { if (this.pendingRead) { if (reader.cancel) await reader.cancel(); await this.pendingRead.catch(() => {}); } } finally { this.pendingRead = null; reader.releaseLock(); } }
        if (this.sessionTask) await this.sessionTask; this.sessionTask = null;
        await this.writeTail.catch(() => {});
      })().finally(() => { this.cleanupPromise = null; });
    }
    return this.cleanupPromise;
  }
  async close() {
    if (this.state !== 'NEGOTIATED_SESSION') return;
    try {
      this.closingAcknowledged = false;
      const acknowledgement = new Promise((resolve) => { this.closeWaiter = { resolve }; });
      await this.sendRaw({ v: 1, type: 'close', request_id: 0, session_id: this.sessionId, payload: {} });
      await Promise.race([acknowledgement, sleep(500)]);
    } finally { this.closeWaiter = null; await this.disconnect('CLOSED'); this.closingAcknowledged = false; }
  }
}
