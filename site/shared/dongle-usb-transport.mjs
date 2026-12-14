import { decodeFrame, encodeFrame, negotiationLine, validAcknowledgement } from './dongle-usb-protocol.mjs';

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const error = (code) => Object.assign(new Error(code), { code });
const WRITE_BUDGET_MS = 1000;
const MANAGEMENT_COMMAND = 'dongle usb-management\r\n';
const MANAGEMENT_READY = 'DMUSB/1 READY\r\n';
const ACTIVATION_PREFIX = '\x1dDMCON/1 RESERVE ';
const MANAGEMENT_IDLE_PREFIX = 'DMUSB/1 IDLE ';
const MANAGEMENT_CONSOLE_PREFIX = 'DMUSB/1 CONSOLE';
const CONSOLE_CURSOR_QUERY = '\x1b[6n';
const CONSOLE_CURSOR_REPLY = new TextEncoder().encode('\x1b[1;80R');
const CONSOLE_SYNC_TIMEOUT_MS = 2500;
const INITIAL_CONSOLE_LISTEN_MS = 150;
const SERIAL_BUFFER_SIZE = 65536;
const READ_RECOVERY_LIMIT = 3;
const READ_REPLACEMENT_WAIT_MS = 250;
const RECOVERABLE_READ_ERRORS = new Set(['BufferOverrunError', 'FramingError', 'ParityError', 'BreakError']);
// Stop sending before the firmware's six-second idle timeout.
const SESSION_SEND_DEADLINE_MS = 5500;
const SESSION_RECOVERY_MS = 7000;

export class DongleUsbTransport {
  // The normal management connection owns opening and signal initialization.
  // Keep these calls separate and ordered: this sequence was validated on the
  // integrated Dongle-M USB connection. It is not the flasher reset sequence.
  static async open(serial, { serialOptions = { baudRate: 115200, dataBits: 8, stopBits: 1, parity: 'none', flowControl: 'none', bufferSize: SERIAL_BUFFER_SIZE }, transportOptions = {} } = {}) {
    await serial.open(serialOptions);
    let stage = 'requestToSend';
    try {
      await serial.setSignals({ requestToSend: false });
      stage = 'dataTerminalReady';
      await serial.setSignals({ dataTerminalReady: false });
    } catch (cause) {
      const failure = Object.assign(error('SIGNAL_SETUP_FAILED'), { stage, cause, portOpen: true });
      try { await serial.close(); failure.portOpen = false; }
      catch (cleanupError) { failure.cleanupError = cleanupError; }
      throw failure;
    }
    const transport = new DongleUsbTransport(serial, transportOptions);
    // Start a read immediately after the validated signal sequence, before UI work.
    transport.primeRead();
    return transport;
  }
  constructor(serial, { now = () => globalThis.performance?.now() ?? Date.now(), setTimer = (...args) => globalThis.setTimeout(...args), clearTimer = (...args) => globalThis.clearTimeout(...args) } = {}) {
    this.serial = serial; this.now = now; this.setTimer = setTimer; this.clearTimer = clearTimer;
    this.state = 'RAW_CONSOLE'; this.sessionId = null; this.pending = null; this.usedIds = new Set(); this.nextId = 1;
    this.lastInput = 0; this.readBuffer = []; this.reader = null; this.reading = false; this.listeners = new Map();
    this.writeTail = Promise.resolve(); this.cleanupPromise = null;
    this.closeWaiter = null; this.pendingRead = null; this.rawMonitoring = false; this.rawWanted = false; this.rawTask = null; this.sessionTask = null;
    this.readFault = null; this.readErrors = 0; this.ioEpoch = 0; this.inputLost = false;
    this.consoleTail = ''; this.consoleReady = false; this.consoleQuerySeen = false; this.consoleHandover = false; this.consoleSyncing = false;
    this.sessionEpoch = 0; this.sessionClosing = false; this.disconnectPromise = null; this.lastSend = 0; this.deadlineTimer = null; this.heartbeatEnabled = false; this.closePromise = null;
  }
  on(event, callback) { if (!this.listeners.has(event)) this.listeners.set(event, new Set()); this.listeners.get(event).add(callback); return () => this.listeners.get(event)?.delete(callback); }
  emit(event, value) { for (const callback of this.listeners.get(event) || []) callback(value); }
  async write(bytes, validate = () => {}) {
    const operation = this.writeTail.then(async () => {
      validate();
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
    if (this.readFault) throw this.readFault;
    if (this.state !== 'RAW_CONSOLE') throw error('BUSY');
    await this.pauseRawMonitor();
    this.emit('stage', 'negotiation-start');
    try {
      const epoch = this.ioEpoch;
      await this.write(new TextEncoder().encode(negotiationLine(nonce)), () => {
        if (this.readFault || this.state !== 'RAW_CONSOLE' || epoch !== this.ioEpoch) throw error('DISCONNECTED');
      });
      this.emit('stage', 'negotiation-command-written');
      this.emit('stage', 'ack-wait-start');
      const line = await this.readAcknowledgement(nonce, 1000);
      if (!validAcknowledgement(line, nonce)) throw error('NEGOTIATION_FAILED');
      this.emit('stage', 'ack-matched');
      this.state = 'NEGOTIATING'; this.lastInput = this.now();
      const helloStarted = this.now();
      await this.sendRaw({ v: 1, type: 'hello', request_id: 0, payload: { min_version: 1, max_version: 1 } });
      this.emit('stage', 'hello-written');
      this.emit('stage', 'hello-ack-wait-start');
      const ack = await this.readFrame(1000);
      this.emit('stage', 'hello-ack-received');
      if (ack.object.type !== 'hello_ack' || typeof ack.object.session_id !== 'string' || !/^[0-9a-f]{16}$/.test(ack.object.session_id)) throw error('NEGOTIATION_FAILED');
      this.sessionId = ack.object.session_id; this.state = 'NEGOTIATED_SESSION'; this.sessionEpoch += 1; this.lastSend = helloStarted; this.lastInput = this.now(); this.armDeadline(); this.startHeartbeat(); this.sessionTask = this.startReader(); this.emit('stage', 'negotiation-complete'); return ack.object;
    } catch (cause) {
      this.emit('stage', 'negotiation-failed');
      await this.disconnect(cause.code || 'NEGOTIATION_FAILED');
      throw cause;
    }
  }
  async activate(nonce, { firmwareMode } = {}) {
    if (firmwareMode !== 'stage6d' && firmwareMode !== 'legacy-v2') throw error('FIRMWARE_MODE_REQUIRED');
    if (!/^[0-9a-f]{32}$/.test(nonce)) throw error('INVALID_NONCE');
    if (firmwareMode === 'legacy-v2') return this.#activateLegacy(nonce);
    return this.#activateStage6D(nonce);
  }
  async #activateStage6D(nonce) {
    if (this.readFault) throw this.readFault;
    if (this.state !== 'RAW_CONSOLE' || this.consoleSyncing) throw error('BUSY');
    this.consoleSyncing = true;
    await this.pauseRawMonitor();
    this.emit('stage', 'reservation-start');
    try {
      // Receive loss invalidates the console boundary. Require a fresh prompt
      // before sending another reservation so stale control/input bytes cannot
      // be mistaken for a new owner handoff.
      if (this.inputLost || this.consoleHandover) await this.synchronizeConsole();
      const epoch = this.ioEpoch;
      await this.write(new TextEncoder().encode(`${ACTIVATION_PREFIX}${nonce}\r\n`), () => {
        if (this.readFault || this.state !== 'RAW_CONSOLE' || epoch !== this.ioEpoch) throw error('DISCONNECTED');
      });
      this.emit('stage', 'reservation-written');
      this.emit('stage', 'challenge-wait-start');
      const challenge = await this.readChallenge(nonce, 1500);
      // From this point on the write may be accepted even if the host-side
      // write promise fails (for example, if USB reports a concurrent loss).
      // Recovery must therefore treat the firmware owner as ambiguous.
      this.emit('stage', 'activation-write-started');
      await this.write(new TextEncoder().encode(`\x1dDMCON/1 ACTIVATE ${nonce} ${challenge}\r\n`), () => {
        if (this.readFault || this.state !== 'RAW_CONSOLE' || epoch !== this.ioEpoch) throw error('DISCONNECTED');
      });
      this.emit('stage', 'activation-written');
      this.emit('stage', 'ready-wait-start');
      const ready = await this.readActivationReady(nonce, 2000);
      if (ready !== MANAGEMENT_READY) throw error('MANAGEMENT_UNAVAILABLE');
      this.emit('stage', 'ready-matched');
      return await this.negotiate(nonce);
    } catch (cause) {
      this.emit('stage', 'activation-failed');
      if (cause.code !== 'BUSY') await this.disconnect(cause.code || 'MANAGEMENT_UNAVAILABLE');
      else if (this.rawWanted) this.startRawMonitor();
      throw cause;
    } finally { this.consoleSyncing = false; }
  }
  async #activateLegacy(nonce) {
    if (this.readFault) throw this.readFault;
    if (this.state !== 'RAW_CONSOLE' || this.consoleSyncing) throw error('BUSY');
    this.consoleSyncing = true;
    await this.pauseRawMonitor();
    this.emit('stage', 'console-command-start');
    try {
      this.emit('stage', 'console-sync-start');
      await this.synchronizeConsole();
      this.emit('stage', 'console-sync-complete');
      this.consoleReady = false; this.consoleQuerySeen = false; this.consoleTail = '';
      const epoch = this.ioEpoch;
      await this.write(new TextEncoder().encode(MANAGEMENT_COMMAND), () => {
        if (this.readFault || this.state !== 'RAW_CONSOLE' || epoch !== this.ioEpoch) throw error('DISCONNECTED');
      });
      this.emit('stage', 'console-command-written');
      const ready = await this.readReady(2000);
      if (ready !== MANAGEMENT_READY) throw error('MANAGEMENT_UNAVAILABLE');
      this.emit('stage', 'ready-matched');
      return await this.negotiate(nonce);
    } catch (cause) {
      this.emit('stage', 'console-command-failed');
      if (cause.code !== 'CONSOLE_SYNC_TIMEOUT') await this.disconnect(cause.code || 'MANAGEMENT_UNAVAILABLE');
      else if (this.rawWanted) this.startRawMonitor();
      throw cause;
    } finally { this.consoleSyncing = false; }
  }
  async request(operation, payload = {}, timeout = 2000) {
    this.assertSession();
    if (this.pending || this.sessionClosing) throw error('BUSY');
    let id = this.nextId; while (this.usedIds.has(id)) { id = (id + 1) >>> 0; if (id === 0) id = 1; }
    this.nextId = (id + 1) >>> 0 || 1; this.usedIds.add(id);
    const epoch = this.sessionEpoch;
    return new Promise((resolve, reject) => {
      const pending = { id, epoch, resolve, reject, timer: null };
      this.pending = pending;
      pending.timer = this.setTimer(() => {
        if (this.pending !== pending) return;
        this.pending = null; reject(error('TIMEOUT'));
      }, timeout);
      this.sendRaw({ v: 1, type: 'request', request_id: id, session_id: this.sessionId, operation, payload }).catch((cause) => {
        if (this.pending !== pending) return;
        this.clearTimer(pending.timer); this.pending = null; reject(cause);
      });
    });
  }
  assertSession(epoch = this.sessionEpoch) {
    if (this.readFault) throw this.readFault;
    if (this.inputLost) throw error('READ_DATA_LOSS');
    if (this.state !== 'NEGOTIATED_SESSION' || epoch !== this.sessionEpoch) throw error('NOT_NEGOTIATED');
    if (this.now() - Math.min(this.lastSend, this.lastInput) >= SESSION_SEND_DEADLINE_MS) {
      this.recoverSession('SESSION_EXPIRED');
      throw error('SESSION_EXPIRED');
    }
  }
  async sendRaw(object) {
    if (this.state === 'NEGOTIATING' && object.type === 'hello') {
      const epoch = this.ioEpoch;
      return this.write(encodeFrame(object), () => { if (this.readFault || this.state !== 'NEGOTIATING' || epoch !== this.ioEpoch) throw error('DISCONNECTED'); });
    }
    this.assertSession();
    const epoch = this.sessionEpoch;
    return this.write(encodeFrame(object), () => {
      this.assertSession(epoch);
      if (this.sessionClosing && object.type !== 'close') throw error('CLOSED');
      if (object.type === 'request' && this.pending?.id !== object.request_id) throw error('REQUEST_CANCELLED');
      this.lastSend = this.now(); this.armDeadline();
    });
  }
  async sendDiagnosticBytes(bytes) {
    this.assertSession(); const epoch = this.sessionEpoch;
    return this.write(bytes, () => { this.assertSession(epoch); if (this.sessionClosing) throw error('CLOSED'); this.lastSend = this.now(); this.armDeadline(); });
  }
  armDeadline() {
    if (this.deadlineTimer) this.clearTimer(this.deadlineTimer);
    const epoch = this.sessionEpoch;
    this.deadlineTimer = this.setTimer(() => {
      if (this.state !== 'NEGOTIATED_SESSION' || epoch !== this.sessionEpoch) return;
      if (this.now() - Math.min(this.lastSend, this.lastInput) >= SESSION_SEND_DEADLINE_MS) this.recoverSession('SESSION_EXPIRED');
      else this.armDeadline();
    }, Math.max(0, SESSION_SEND_DEADLINE_MS - (this.now() - Math.min(this.lastSend, this.lastInput))));
  }
  startHeartbeat() {
    if (this.heartbeatTimer) this.clearTimer(this.heartbeatTimer);
    this.heartbeatEnabled = true;
    const epoch = this.sessionEpoch;
    const tick = async () => {
      this.heartbeatTimer = null;
      if (!this.heartbeatEnabled || this.state !== 'NEGOTIATED_SESSION' || epoch !== this.sessionEpoch) return;
      try { await this.sendRaw({ v: 1, type: 'heartbeat', request_id: 0, session_id: this.sessionId, payload: {} }); }
      catch (_) { if (this.state === 'NEGOTIATED_SESSION' && epoch === this.sessionEpoch) this.recoverSession('DISCONNECTED'); return; }
      if (this.heartbeatEnabled && this.state === 'NEGOTIATED_SESSION' && epoch === this.sessionEpoch) this.heartbeatTimer = this.setTimer(tick, 2000);
    };
    this.heartbeatTimer = this.setTimer(tick, 2000);
  }
  suspendHeartbeat() {
    this.heartbeatEnabled = false;
    if (this.heartbeatTimer) this.clearTimer(this.heartbeatTimer);
    this.heartbeatTimer = null;
  }
  handleFrame(object) {
    if (object.session_id !== this.sessionId) return;
    this.lastInput = this.now(); this.armDeadline();
    if (object.type === 'heartbeat_ack') return;
    if (object.type === 'close_ack') { this.closingAcknowledged = true; this.closeWaiter?.resolve(object); this.closeWaiter = null; return; }
    if (object.type === 'response' && this.pending && object.request_id === this.pending.id) {
      const pending = this.pending; this.pending = null; this.clearTimer(pending.timer);
      if (object.payload?.ok) pending.resolve(object.payload.result); else pending.reject(Object.assign(
        error(object.payload?.error?.code || 'ERROR'),
        { detail: object.payload?.error, result: object.payload?.result },
      ));
    } else if (object.type === 'event') this.emit('event', object);
  }
  primeRead() {
    if (this.reader || this.readFault) return;
    const stream = this.serial.readable;
    if (!stream) { this.setReadFault(error('DISCONNECTED')); return; }
    try {
      this.reader = stream.getReader(); this.readerStream = stream;
      this.pendingRead = this.reader.read();
      // A read can fail before the page has installed its listeners.
      this.pendingRead.catch(() => {});
    } catch (cause) { this.setReadFault(Object.assign(error('READ_UNAVAILABLE'), { cause })); }
  }
  setReadFault(cause) {
    if (!this.readFault) { this.readFault = cause; this.ioEpoch += 1; this.emit('read-fault', cause); }
  }
  resetInputAfterLoss() {
    this.ioEpoch += 1; this.inputLost = true; this.readBuffer = []; this.consoleTail = ''; this.consoleReady = false;
    this.consoleQuerySeen = false; this.consoleHandover = true;
  }
  async readChunk(timeout, { recoverRaw = false } = {}) {
    if (this.readFault) throw this.readFault;
    if (!this.reader) this.primeRead();
    if (this.readFault) throw this.readFault;
    const reader = this.reader; const stream = this.readerStream; let timer;
    if (!this.pendingRead) { this.pendingRead = reader.read(); this.pendingRead.catch(() => {}); }
    const read = this.pendingRead;
    let result;
    try {
      result = await Promise.race([read, new Promise((resolve) => { timer = this.setTimer(() => resolve({ timeout: true }), timeout); })]);
    } catch (cause) {
      if (this.pendingRead === read) this.pendingRead = null;
      if (this.reader === reader) { this.reader = null; this.readerStream = null; reader.releaseLock(); }
      this.resetInputAfterLoss();
      if (!RECOVERABLE_READ_ERRORS.has(cause?.name)) {
        const failure = Object.assign(error('READ_FATAL'), { cause }); this.setReadFault(failure); throw failure;
      }
      this.readErrors += 1;
      this.emit('read-error', { name: cause.name, recovering: recoverRaw && this.state === 'RAW_CONSOLE' });
      if (!recoverRaw || this.state !== 'RAW_CONSOLE') throw Object.assign(error('READ_DATA_LOSS'), { cause });
      if (this.readErrors > READ_RECOVERY_LIMIT) {
        const failure = Object.assign(error('READ_RECOVERY_EXHAUSTED'), { cause }); this.setReadFault(failure); throw failure;
      }
      const deadline = (globalThis.performance?.now() ?? Date.now()) + READ_REPLACEMENT_WAIT_MS;
      while ((globalThis.performance?.now() ?? Date.now()) < deadline) {
        const replacement = this.serial.readable;
        if (replacement && replacement !== stream) { this.emit('read-recovered', { name: cause.name }); return null; }
        await sleep(10);
      }
      const failure = Object.assign(error('READ_REPLACEMENT_UNAVAILABLE'), { cause }); this.setReadFault(failure); throw failure;
    } finally { if (timer) this.clearTimer(timer); }
    if (result.timeout) return null;
    if (this.pendingRead === read) this.pendingRead = null;
    if (result.done) {
      if (this.reader === reader) { this.reader = null; this.readerStream = null; reader.releaseLock(); }
      const failure = error('DISCONNECTED'); if (this.state !== 'RECOVERING') this.setReadFault(failure); throw failure;
    }
    this.readErrors = 0;
    return [...result.value];
  }
  startRawMonitor() {
    this.rawWanted = true; this.rawMonitoring = true;
    if (this.readFault) return;
    if (this.state !== 'RAW_CONSOLE' || this.rawTask) return;
    this.rawTask = (async () => {
      try {
        while (this.rawMonitoring && this.state === 'RAW_CONSOLE') {
          if (this.readBuffer.length) await this.consumeConsoleBytes(this.readBuffer.splice(0));
          const chunk = await this.readChunk(20, { recoverRaw: true });
          if (chunk) this.readBuffer.push(...chunk);
        }
      } catch (cause) { if (this.rawMonitoring && this.state === 'RAW_CONSOLE') this.emit('raw-error', cause); }
    })().finally(() => { this.rawTask = null; });
  }
  async consumeConsoleBytes(bytes) {
    // Observe only raw-console bytes. Do not interpret management frames as ANSI.
    for (const byte of bytes) {
      this.consoleTail = (this.consoleTail + String.fromCharCode(byte)).slice(-32);
      if (this.consoleTail.endsWith(CONSOLE_CURSOR_QUERY)) {
        this.consoleQuerySeen = true; this.consoleReady = false;
        const epoch = this.ioEpoch;
        await this.write(CONSOLE_CURSOR_REPLY, () => {
          if (epoch !== this.ioEpoch || this.readFault || this.state !== 'RAW_CONSOLE') throw error('NOT_RAW_CONSOLE');
        });
      }
      if (/(?:^|[\r\n\0])(?:dongle)?> $/.test(this.consoleTail)) this.consoleReady = true;
    }
    this.emit('raw', new TextDecoder().decode(new Uint8Array(bytes)));
  }
  async synchronizeConsole() {
    const clock = () => globalThis.performance?.now() ?? Date.now();
    const start = clock();
    while (true) {
      if (this.readBuffer.length) await this.consumeConsoleBytes(this.readBuffer.splice(0));
      if (this.consoleReady) { this.consoleHandover = false; this.inputLost = false; return; }
      const elapsed = clock() - start;
      const partialQuery = [1, 2, 3].some((length) => this.consoleTail.endsWith(CONSOLE_CURSOR_QUERY.slice(0, length)));
      if (!this.consoleHandover && !this.consoleQuerySeen && !partialQuery && elapsed >= INITIAL_CONSOLE_LISTEN_MS) return;
      if (elapsed >= CONSOLE_SYNC_TIMEOUT_MS) throw error('CONSOLE_SYNC_TIMEOUT');
      const chunk = await this.readChunk(Math.min(20, CONSOLE_SYNC_TIMEOUT_MS - elapsed), { recoverRaw: true });
      if (chunk) this.readBuffer.push(...chunk);
    }
  }
  async pauseRawMonitor() {
    this.rawMonitoring = false;
    if (this.rawTask) await this.rawTask;
  }
  async stopRawMonitor() { this.rawWanted = false; await this.pauseRawMonitor(); }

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
  async readActivationReady(nonce, timeout) {
    const start = this.now();
    const busy = `DMCON/1 BUSY ${nonce}\r\n`;
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      if (line === MANAGEMENT_READY) return line;
      if (line === busy) throw error('BUSY');
      this.emit('raw', line);
    }
    throw error('MANAGEMENT_UNAVAILABLE');
  }
  async readChallenge(nonce, timeout) {
    const start = this.now();
    const prefix = `DMCON/1 CHALLENGE ${nonce} `;
    const busy = `DMCON/1 BUSY ${nonce}\r\n`;
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      if (line === busy) throw error('BUSY');
      if (line.startsWith(prefix) && line.endsWith('\r\n')) {
        const challenge = line.slice(prefix.length, -2);
        if (/^[0-9a-f]{32}$/.test(challenge)) return challenge;
      }
      this.emit('raw', line);
    }
    throw error('RESERVATION_TIMEOUT');
  }
  async readIdle(timeout) {
    const start = this.now();
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      const token = line.startsWith(MANAGEMENT_IDLE_PREFIX) ? line.slice(MANAGEMENT_IDLE_PREFIX.length, -2) : '';
      if (/^[0-9a-f]{16}$/.test(token)) return token;
      this.emit('raw', line);
    }
    throw error('RELEASE_TIMEOUT');
  }
  async releaseConsole(timeout) {
    const token = await this.readIdle(timeout);
    const epoch = this.ioEpoch;
    await this.write(new TextEncoder().encode(`DMUSB/1 RELEASE ${token}\r\n`), () => {
      if (this.readFault || epoch !== this.ioEpoch) throw error('DISCONNECTED');
    });
    const start = this.now();
    while (this.now() - start < timeout) {
      const line = await this.readLine(timeout - (this.now() - start));
      if (line === `${MANAGEMENT_CONSOLE_PREFIX}\r\n`) return;
      this.emit('raw', line);
    }
    throw error('RELEASE_TIMEOUT');
  }
  async readFrame(timeout) { const start = this.now(); const bytes = this.readBuffer.splice(0); const finish = () => { const end = bytes.indexOf(0); if (end < 0) return null; this.readBuffer.push(...bytes.slice(end + 1)); return decodeFrame(new Uint8Array(bytes.slice(0, end + 1))); }; while (this.now() - start < timeout) { const existing = finish(); if (existing) return existing; const chunk = await this.readChunk(Math.min(20, timeout - (this.now() - start))); if (!chunk) continue; bytes.push(...chunk); const frame = finish(); if (frame) return frame; } throw error('NEGOTIATION_TIMEOUT'); }
  async startReader() {
    if (this.reading) return;
    this.reading = true;
    const process = (byte) => {
      this.readBuffer.push(byte);
      if (byte !== 0) return;
      const frame = new Uint8Array(this.readBuffer); this.readBuffer = [];
      try { this.handleFrame(decodeFrame(frame).object); } catch (e) { this.emit('malformed', e); }
    };
    try {
      const initial = this.readBuffer.splice(0); for (const byte of initial) process(byte);
      while (this.state === 'NEGOTIATED_SESSION' && !this.closingAcknowledged) {
        const chunk = await this.readChunk(20); if (!chunk) continue;
        for (const byte of chunk) {
          if (this.state !== 'NEGOTIATED_SESSION' || this.closingAcknowledged) this.readBuffer.push(byte);
          else process(byte);
        }
      }
    } catch (e) { if (this.state === 'NEGOTIATED_SESSION') this.recoverSession(e.code || 'DISCONNECTED'); }
    finally { this.reading = false; }
  }
  invalidateSession(reason) {
    this.sessionEpoch += 1; this.sessionClosing = false;
    if (this.pending) { const pending = this.pending; this.pending = null; this.clearTimer(pending.timer); pending.reject(error(reason)); }
    this.suspendHeartbeat();
    if (this.deadlineTimer) this.clearTimer(this.deadlineTimer); this.deadlineTimer = null;
    this.sessionId = null;
    this.closeWaiter?.resolve(null); this.closeWaiter = null;
  }
  recoverSession(reason, delay = Math.max(0, SESSION_RECOVERY_MS - (this.now() - this.lastSend))) {
    if (this.cleanupPromise) return this.cleanupPromise;
    this.state = 'RECOVERING'; this.consoleHandover = true; this.consoleReady = false; this.consoleQuerySeen = false; this.consoleTail = ''; this.invalidateSession(reason); this.emit('session-end', reason); this.emit('state', this.state);
    this.cleanupPromise = (async () => {
      if (this.sessionTask) await this.sessionTask;
      this.sessionTask = null;
      if (delay > 0) await new Promise((resolve) => this.setTimer(resolve, delay));
      this.state = 'RAW_CONSOLE'; this.closingAcknowledged = false;
      this.emit('state', this.state);
      if (this.rawWanted) this.startRawMonitor();
    })().finally(() => { this.cleanupPromise = null; });
    return this.cleanupPromise;
  }
  disconnect(reason = 'DISCONNECTED') {
    if (this.disconnectPromise) return this.disconnectPromise;
    this.disconnectPromise = this.performDisconnect(reason).finally(() => { this.disconnectPromise = null; });
    return this.disconnectPromise;
  }
  async performDisconnect(reason) {
    if (this.cleanupPromise) await this.cleanupPromise;
    this.rawWanted = false; this.ioEpoch += 1;
    this.state = 'RECOVERING'; this.invalidateSession(reason);
    await this.pauseRawMonitor();
    // Snapshot the promise before cancel: the reader loop may clear the field.
    const reader = this.reader; const pendingRead = this.pendingRead;
    if (reader && pendingRead && reader.cancel) { try { await reader.cancel(); } catch (_) { /* an errored stream may already be closed */ } }
    if (pendingRead) await pendingRead.catch(() => {});
    if (this.sessionTask) await this.sessionTask;
    this.sessionTask = null; this.pendingRead = null;
    if (reader && this.reader === reader) { reader.releaseLock(); this.reader = null; this.readerStream = null; }
    await this.writeTail.catch(() => {});
    this.state = 'RAW_CONSOLE'; this.emit('state', this.state);
  }
  close() {
    if (this.closePromise) return this.closePromise;
    if (this.state !== 'NEGOTIATED_SESSION') return this.cleanupPromise || Promise.resolve();
    const epoch = this.sessionEpoch;
    this.closePromise = (async () => {
      try {
        this.assertSession(epoch);
        this.sessionClosing = true; this.suspendHeartbeat();
        if (this.pending) { const pending = this.pending; this.pending = null; this.clearTimer(pending.timer); pending.reject(error('CLOSED')); }
        this.closingAcknowledged = false;
        const acknowledgement = new Promise((resolve) => { this.closeWaiter = { resolve }; });
        await this.sendRaw({ v: 1, type: 'close', request_id: 0, session_id: this.sessionId, payload: {} });
        await Promise.race([acknowledgement, sleep(500)]);
        if (this.closingAcknowledged) await this.releaseConsole(1000);
      } catch (cause) {
        if (cause.code !== 'SESSION_EXPIRED' && cause.code !== 'NOT_NEGOTIATED') throw cause;
      } finally {
        this.closeWaiter = null;
        if (this.state === 'NEGOTIATED_SESSION' && epoch === this.sessionEpoch) {
          await this.recoverSession('CLOSED', this.closingAcknowledged ? 0 : undefined);
        } else if (this.cleanupPromise) await this.cleanupPromise;
      }
    })().finally(() => { this.closePromise = null; });
    return this.closePromise;
  }
}
