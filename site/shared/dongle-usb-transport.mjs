import { decodeFrame, encodeFrame, negotiationLine, validAcknowledgement } from './dongle-usb-protocol.mjs';

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const error = (code) => Object.assign(new Error(code), { code });

export class DongleUsbTransport {
  constructor(serial, { now = () => Date.now(), setTimer = setTimeout, clearTimer = clearTimeout } = {}) {
    this.serial = serial; this.now = now; this.setTimer = setTimer; this.clearTimer = clearTimer;
    this.state = 'RAW_CONSOLE'; this.sessionId = null; this.pending = null; this.usedIds = new Set(); this.nextId = 1; this.generation = 0;
    this.lastInput = 0; this.lastHeartbeat = 0; this.readBuffer = []; this.reader = null; this.reading = false; this.timers = new Set(); this.listeners = new Map();
  }
  on(event, callback) { if (!this.listeners.has(event)) this.listeners.set(event, new Set()); this.listeners.get(event).add(callback); return () => this.listeners.get(event)?.delete(callback); }
  emit(event, value) { for (const callback of this.listeners.get(event) || []) callback(value); }
  async write(bytes) { await this.serial.writable.getWriter().write(bytes); }
  async negotiate(nonce) {
    if (this.state !== 'RAW_CONSOLE') throw error('BUSY');
    await this.write(new TextEncoder().encode(negotiationLine(nonce)));
    const line = await this.readLine(1000);
    if (!validAcknowledgement(line, nonce)) { this.emit('raw', line); throw error('NEGOTIATION_FAILED'); }
    this.state = 'NEGOTIATING'; this.lastInput = this.now();
    await this.sendRaw({ v: 1, type: 'hello', request_id: 0, payload: { min_version: 1, max_version: 1 } });
    const ack = await this.readFrame(1000);
    if (ack.object.type !== 'hello_ack' || typeof ack.object.session_id !== 'string' || !/^[0-9a-f]{16}$/.test(ack.object.session_id)) { this.restoreRaw(); throw error('NEGOTIATION_FAILED'); }
    this.sessionId = ack.object.session_id; this.state = 'NEGOTIATED_SESSION'; this.lastHeartbeat = this.now(); this.startHeartbeat(); this.startReader(); return ack.object;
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
      const timer = this.setTimer(() => { if (this.pending?.generation !== generation) return; this.pending = null; reject(error('TIMEOUT')); }, timeout); this.timers.add(timer);
    });
    return promise;
  }
  async sendRaw(object) { if (this.state === 'RAW_CONSOLE') throw error('RAW_CONSOLE'); await this.write(encodeFrame(object)); }
  startHeartbeat() { this.heartbeatTimer = this.setTimer(async () => { if (this.state !== 'NEGOTIATED_SESSION') return; if (this.now() - this.lastInput > 6000) { this.disconnect('TIMEOUT'); return; } try { await this.sendRaw({ v: 1, type: 'heartbeat', request_id: 0, session_id: this.sessionId, payload: {} }); } catch (_) { this.disconnect('DISCONNECTED'); return; } this.heartbeatTimer = this.setTimer(() => this.startHeartbeat(), 2000); }, 2000); }
  handleFrame(object) {
    this.lastInput = this.now(); if (object.session_id && object.session_id !== this.sessionId) return;
    if (object.type === 'heartbeat_ack') return;
    if (object.type === 'response' && this.pending && object.request_id === this.pending.id) { const pending = this.pending; this.pending = null; if (object.payload?.ok) pending.resolve(object.payload.result); else pending.reject(Object.assign(error(object.payload?.error?.code || 'ERROR'), { detail: object.payload?.error })); }
    else if (object.type === 'event') this.emit('event', object);
  }
  async readChunk(timeout) { if (!this.reader) this.reader = this.serial.readable.getReader(); const result = await Promise.race([this.reader.read(), sleep(timeout).then(() => ({ timeout: true }))]); if (result.timeout) return null; if (result.done) throw error('DISCONNECTED'); return [...result.value]; }
  async readLine(timeout) { const start = this.now(); let text = ''; while (this.now() - start < timeout) { const chunk = await this.readChunk(Math.min(20, timeout)); if (!chunk) continue; for (let i = 0; i < chunk.length; i += 1) { const byte = chunk[i]; text += String.fromCharCode(byte); if (text.endsWith('\r\n')) { this.readBuffer.push(...chunk.slice(i + 1)); return text; } } } throw error('NEGOTIATION_TIMEOUT'); }
  async readFrame(timeout) { const start = this.now(); const bytes = this.readBuffer.splice(0); const finish = () => { const end = bytes.indexOf(0); if (end < 0) return null; this.readBuffer.push(...bytes.slice(end + 1)); return decodeFrame(new Uint8Array(bytes.slice(0, end + 1))); }; while (this.now() - start < timeout) { const existing = finish(); if (existing) return existing; const chunk = await this.readChunk(Math.min(20, timeout)); if (!chunk) continue; bytes.push(...chunk); const frame = finish(); if (frame) return frame; } throw error('NEGOTIATION_TIMEOUT'); }
  async startReader() { if (this.reading) return; this.reading = true; const process = (byte) => { this.readBuffer.push(byte); if (byte !== 0) return; const frame = new Uint8Array(this.readBuffer); this.readBuffer = []; try { this.handleFrame(decodeFrame(frame).object); } catch (e) { this.emit('malformed', e); } }; try { const initial = this.readBuffer.splice(0); for (const byte of initial) process(byte); while (this.state === 'NEGOTIATED_SESSION') { const chunk = await this.readChunk(1000); if (!chunk) continue; for (const byte of chunk) process(byte); } } catch (e) { if (this.state === 'NEGOTIATED_SESSION') this.disconnect(e.code || 'DISCONNECTED'); } finally { this.reading = false; } }
  restoreRaw() { this.state = 'RAW_CONSOLE'; this.sessionId = null; this.pending = null; this.readBuffer = []; if (this.heartbeatTimer) this.clearTimer(this.heartbeatTimer); if (this.reader) { this.reader.releaseLock(); this.reader = null; } this.emit('state', this.state); }
  disconnect(reason = 'DISCONNECTED') { if (this.pending) { this.pending.reject(error(reason)); this.pending = null; } this.restoreRaw(); }
  async close() { if (this.state === 'NEGOTIATED_SESSION') { try { await this.sendRaw({ v: 1, type: 'close', request_id: 0, session_id: this.sessionId, payload: {} }); } finally { this.restoreRaw(); } } }
}
