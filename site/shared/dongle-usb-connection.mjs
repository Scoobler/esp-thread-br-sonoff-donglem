import { DongleUsbTransport } from './dongle-usb-transport.mjs';

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const failure = (code) => Object.assign(new Error(code), { code });
const NONCE = /^[0-9a-f]{32}$/;

/** Owns one user-selected Web Serial port and its Stage 6D management session.
 * RPCs remain explicitly caller initiated and are never replayed here. */
export class DongleUsbConnection {
  constructor(serial, {
    transportOptions,
    requestPort = () => serial.requestPort(),
    nonceFactory = () => [...crypto.getRandomValues(new Uint8Array(16))]
      .map((byte) => byte.toString(16).padStart(2, '0')).join(''),
    attempts = 3,
    connectionBudgetMs = 30000,
    busyDelayMs = 1500,
    sessionRecoveryMs = 7000,
    wait = sleep,
  } = {}) {
    this.serial = serial;
    this.transportOptions = transportOptions;
    this.requestPort = requestPort;
    this.nonceFactory = nonceFactory;
    this.attempts = Math.max(1, Math.min(3, attempts));
    this.connectionBudgetMs = Math.max(1000, Math.min(30000, connectionBudgetMs));
    this.busyDelayMs = busyDelayMs;
    this.sessionRecoveryMs = sessionRecoveryMs;
    this.wait = wait;
    this.port = null;
    this.selectedPort = null;
    this.transport = null;
    this.autoReconnect = false;
    this.listeners = new Map();
    this.startPromise = null;
    this.closePromise = null;
    this.lastStage = '';
    this.onSerialDisconnect = (event) => {
      if (event.port === this.port) {
        this.selectedPort = event.port;
        void this.handlePhysicalDisconnect();
      }
    };
    this.onSerialConnect = (event) => {
      if (!this.autoReconnect || event.port !== this.selectedPort || this.port || this.startPromise) return;
      this.startPromise = this.startPort(event.port).finally(() => { this.startPromise = null; });
      void this.startPromise.catch((cause) => this.emit('connect-error', cause));
    };
    this.installSerialListeners();
  }

  installSerialListeners() {
    this.serial?.addEventListener?.('connect', this.onSerialConnect);
    this.serial?.addEventListener?.('disconnect', this.onSerialDisconnect);
  }

  on(name, callback) {
    if (!this.listeners.has(name)) this.listeners.set(name, new Set());
    this.listeners.get(name).add(callback);
    return () => this.listeners.get(name)?.delete(callback);
  }
  emit(name, value) { for (const callback of this.listeners.get(name) || []) callback(value); }

  start() {
    if (this.startPromise) return this.startPromise;
    if (this.port || this.transport) return Promise.reject(failure('ALREADY_CONNECTED'));
    this.installSerialListeners();
    this.cancelRequested = false;
    this.startPromise = (async () => {
      const port = await this.requestPort();
      this.selectedPort = port;
      this.autoReconnect = true;
      return this.startPort(port);
    })().finally(() => { this.startPromise = null; });
    return this.startPromise;
  }

  async startPort(port) {
    if (!this.serial?.requestPort || !this.serial?.addEventListener) throw failure('WEB_SERIAL_UNAVAILABLE');
    if (this.disconnectCleanup) await this.disconnectCleanup;
    this.port = port;
    const deadline = Date.now() + this.connectionBudgetMs;
    this.emit('state', 'CONNECTING');
    this.installSerialListeners();
    try {
      await this.openTransport(port);
      if (Date.now() >= deadline) throw failure('CONNECTION_TIMEOUT');
      let lastError;
      for (let attempt = 1; attempt <= this.attempts; attempt += 1) {
        if (this.cancelRequested) { lastError = failure('CANCELLED'); break; }
        if (Date.now() >= deadline) { lastError = failure('CONNECTION_TIMEOUT'); break; }
        this.lastStage = '';
        this.activationMayHaveStarted = false;
        const nonce = this.nonceFactory();
        if (!NONCE.test(nonce)) throw failure('INVALID_NONCE');
        this.emit('attempt', { attempt, nonceLength: nonce.length });
        try {
          const session = await this.activateBeforeDeadline(nonce, deadline);
          this.emit('connected', session);
          this.emit('state', this.transport.state);
          return session;
        } catch (cause) {
          if (cause.code === 'CONNECTION_TIMEOUT') {
            lastError = cause;
            await this.transport?.disconnect('CONNECTION_TIMEOUT');
            break;
          }
          if (this.cancelRequested) { lastError = failure('CANCELLED'); break; }
          lastError = cause;
          this.emit('attempt-failed', {
            attempt, code: cause.code || cause.message, stage: this.lastStage,
            sessionMayBeActive: this.activationMayHaveStarted,
          });
          if (attempt >= this.attempts || !this.isRetryable(cause)) break;
          // If ACTIVATE/HELLO may have reached the device, allow the bounded
          // firmware session and abnormal-return quarantine to finish first.
          const activeMayExist = this.activationMayHaveStarted ||
            ['RESERVATION_TIMEOUT', 'NEGOTIATION_TIMEOUT', 'MANAGEMENT_UNAVAILABLE'].includes(cause.code);
          const recoveryDelay = activeMayExist ? this.sessionRecoveryMs : this.busyDelayMs;
          if (Date.now() + recoveryDelay >= deadline) { lastError = failure('CONNECTION_TIMEOUT'); break; }
          await this.wait(recoveryDelay);
          if (!this.port || this.transport?.readFault) break;
          if (cause.code !== 'BUSY') await this.reopenTransport(port);
        }
      }
      throw lastError || failure('CONNECTION_FAILED');
    } catch (cause) {
      if (cause?.portOpen === false) {
        this.serial.removeEventListener('disconnect', this.onSerialDisconnect);
        this.port = null;
        this.transport = null;
        this.autoReconnect = false;
        this.serial.removeEventListener('connect', this.onSerialConnect);
        this.emit('disconnected', 'RECONNECT_FAILED');
        this.emit('state', 'DISCONNECTED');
        throw cause;
      }
      await this.releasePort('CONNECT_FAILED');
      throw cause;
    }
  }

  async activateBeforeDeadline(nonce, deadline) {
    const remaining = deadline - Date.now();
    if (remaining <= 0) throw failure('CONNECTION_TIMEOUT');
    let timer;
    try {
      return await Promise.race([
        this.transport.activate(nonce, { firmwareMode: 'stage6d' }),
        new Promise((_, reject) => {
          timer = globalThis.setTimeout(() => reject(failure('CONNECTION_TIMEOUT')), remaining);
        }),
      ]);
    } finally { if (timer !== undefined) globalThis.clearTimeout(timer); }
  }

  async openTransport(port) {
    this.transport = await DongleUsbTransport.open(port, { transportOptions: this.transportOptions });
    this.transport.on('stage', (stage) => {
      this.lastStage = stage;
      if (['activation-written', 'ready-matched', 'negotiation-start',
        'negotiation-command-written', 'hello-written', 'hello-ack-received',
        'negotiation-complete'].includes(stage)) this.activationMayHaveStarted = true;
    });
    this.transport.on('read-fault', (cause) => {
      this.emit('connection-error', cause);
      globalThis.setTimeout(() => { void this.disconnect('READ_FAULT').catch(() => {}); }, 0);
    });
    this.emit('transport', this.transport);
    this.emit('state', 'RAW_CONSOLE');
  }

  async reopenTransport(port) {
    await this.transport?.disconnect('RETRY_FRESH_STREAM');
    this.transport = null;
    await port.close();
    if (this.port !== port) throw failure('DISCONNECTED');
    await this.openTransport(port);
  }

  isRetryable(cause) {
    return ['BUSY', 'RESERVATION_TIMEOUT', 'NEGOTIATION_TIMEOUT',
      'MANAGEMENT_UNAVAILABLE', 'READ_DATA_LOSS'].includes(cause?.code);
  }

  async handlePhysicalDisconnect() {
    const transport = this.transport;
    const port = this.port;
    this.serial.removeEventListener('disconnect', this.onSerialDisconnect);
    this.transport = null;
    this.port = null;
    this.disconnectCleanup = (async () => {
      try { await transport?.disconnect('USB_REMOVED'); } catch (_) { /* device is gone */ }
      try { await port?.close(); } catch (_) { /* removed port */ }
      this.emit('disconnected', 'USB_REMOVED');
      this.emit('state', 'DISCONNECTED');
    })().finally(() => { this.disconnectCleanup = null; });
    await this.disconnectCleanup;
  }

  close(reason = 'CLOSED') {
    if (this.closePromise) return this.closePromise;
    this.closePromise = (async () => {
      try { await this.transport?.close(); }
      finally { await this.releasePort(reason); }
    })().finally(() => { this.closePromise = null; });
    return this.closePromise;
  }

  disconnect(reason = 'DISCONNECTED') { return this.close(reason); }

  async cancelStart() {
    if (!this.startPromise) return;
    this.cancelRequested = true;
    try { await this.transport?.disconnect('CANCELLED'); } catch (_) { /* start cleanup closes the port */ }
    await this.startPromise.catch(() => {});
  }

  async releasePort(reason) {
    const transport = this.transport;
    const port = this.port;
    this.transport = null;
    this.port = null;
    this.serial.removeEventListener('disconnect', this.onSerialDisconnect);
    this.autoReconnect = false;
    this.serial.removeEventListener('connect', this.onSerialConnect);
    let transportFailure;
    try { await transport?.disconnect(reason); }
    catch (cause) { transportFailure = cause; }
    if (port) {
      try { await port.close(); }
      catch (cause) {
        // Preserve ownership so a caller can retry closing a still-open port.
        this.port = port;
        this.transport = transport;
        this.serial.addEventListener('disconnect', this.onSerialDisconnect);
        throw cause;
      }
    }
    this.emit('disconnected', reason);
    this.emit('state', 'DISCONNECTED');
    if (transportFailure) throw transportFailure;
  }
}
