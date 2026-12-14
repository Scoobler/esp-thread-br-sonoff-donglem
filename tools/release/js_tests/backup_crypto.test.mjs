import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';
import { webcrypto } from 'node:crypto';

const encoder = new TextEncoder();
const decoder = new TextDecoder();
const AAD = encoder.encode('dongle-m-backup\0credentials\0v1');

function installBrowserGlobals(crypto) {
  globalThis.window = { crypto };
  globalThis.btoa ??= (value) => Buffer.from(value, 'binary').toString('base64');
  globalThis.atob ??= (value) => Buffer.from(value, 'base64').toString('binary');
}

installBrowserGlobals(webcrypto);
const crypto = await import('./bundle/br/backup-crypto.js');

function clone(value) {
  return JSON.parse(JSON.stringify(value));
}

async function sampleEnvelope() {
  installBrowserGlobals(webcrypto);
  return crypto.encryptCredentials({
    dataset: '0e080000000000010000000300001635060004001fffe002081111223344556677',
    wifi: { ssid: 'test-network', password: 'correct horse battery staple' },
  }, 'correct horse battery staple');
}

async function nativeKey(password, salt, usage) {
  const passwordKey = await webcrypto.subtle.importKey(
    'raw', encoder.encode(password), 'PBKDF2', false, ['deriveKey'],
  );
  return webcrypto.subtle.deriveKey(
    { name: 'PBKDF2', salt, iterations: 600000, hash: 'SHA-256' },
    passwordKey, { name: 'AES-GCM', length: 256 }, false, [usage],
  );
}

function bytes(value) {
  return new Uint8Array(Buffer.from(value, 'base64'));
}

function base64(value) {
  return Buffer.from(value).toString('base64');
}

function restoreHarness(backup, decrypt = async () => ({})) {
  const html = readFileSync(new URL('./bundle/settings.html', import.meta.url), 'utf8');
  const controls = Object.fromEntries([
    'restoreDevice', 'restoreDataset', 'restoreWifi', 'restoreSettings', 'restoreStatus', 'restoreFile',
    'restoreChoices', 'restoreDatasetChoice', 'restoreWifiChoice', 'restoreSettingsChoice',
    'restoreBtn', 'modal', 'modalTitle', 'modalBody', 'modalConfirm', 'modalCancel',
    'restorePassword',
  ].map((id) => [id, {
    disabled: false, checked: false, textContent: '', value: '', innerHTML: '', files: [],
    classList: { add() {}, remove() {}, toggle() {} }, focus() {},
    addEventListener() {}, set onclick(value) { this._onclick = value; }, get onclick() { return this._onclick; },
  }]));
  controls.restorePassword.value = 'test-password';
  controls.restoreFile.files = [{ size: JSON.stringify(backup).length, text: async () => JSON.stringify(backup) }];
  const source = html.slice(
    html.indexOf('function openModal'),
    html.indexOf('function restoreBackup'),
  );
  const context = {
    JSON,
    document: { getElementById: (id) => controls[id], querySelectorAll: () => [] },
    window: { DongleBackupCrypto: { decryptCredentials: decrypt } },
    showToast: () => {},
    escapeHtml: (value) => String(value),
  };
  vm.createContext(context);
  vm.runInContext(`var inspectedBackup = null, restoreInspectionToken = 0, modalPreviousFocus = null;\n${source}`, context);
  return { context, controls };
}

function exportHarness(fetchBackup, { wifiConfigured = true, datasetStatus = 200 } = {}) {
  const controls = Object.fromEntries([
    'modalConfirm', 'modalCancel', 'restoreStatus',
  ].map((id) => [id, {
    disabled: false, checked: false, textContent: '', value: '', type: 'password', innerHTML: '',
    classList: { add() {}, remove() {}, toggle() {} }, focus() {},
    addEventListener() {}, set onclick(value) { this._onclick = value; }, get onclick() { return this._onclick; },
  }]));
  let downloads = 0;
  const html = readFileSync(new URL('./bundle/settings.html', import.meta.url), 'utf8');
  const source = html.slice(html.indexOf('var backupBusy'), html.indexOf('function clearRestoreState'));
  const context = {
    Object, document: {
      getElementById: (id) => controls[id],
    },
    openModal: (_title, body) => {
      for (const match of body.matchAll(/<(?:input|div|label)[^>]*\bid="([^"]+)"[^>]*>/g)) {
        const element = match[0];
        controls[match[1]] = {
          checked: /\bchecked(?:\s|>)/.test(element), disabled: false, textContent: '', value: '',
          type: (element.match(/\btype="([^"]+)"/) || [, 'text'])[1],
          classList: { add() {}, remove() {}, toggle() {} }, focus() {},
          addEventListener() {}, set onclick(value) { this._onclick = value; }, get onclick() { return this._onclick; },
          parentElement: { classList: { add() {} }, appendChild() {} },
        };
      }
    },
    closeModal: () => {}, showToast: () => {}, fetchBackup,
    downloadBlob: () => { downloads += 1; },
    fetch: async (url) => url === '/br/wifi'
      ? { status: 200, json: async () => ({ error: 0, result: { configured: wifiConfigured } }) }
      : { status: datasetStatus, json: async () => ({}) },
  };
  vm.createContext(context);
  vm.runInContext(source, context);
  return { context, controls, downloads: () => downloads };
}

function resolveBrowserModuleGraph() {
  const bundle = new URL('./bundle/', import.meta.url);
  const pending = ['/br/backup-crypto.js'];
  const resolved = new Set();
  while (pending.length) {
    const pathname = pending.pop();
    if (resolved.has(pathname)) continue;
    const source = readFileSync(new URL(pathname.slice(1), bundle), 'utf8');
    resolved.add(pathname);
    for (const match of source.matchAll(/^import\s+(?:[^'";]+?\s+from\s+)?['"]([^'"]+)['"]/gm)) {
      const dependency = new URL(match[1], `http://dongle${pathname}`).pathname;
      assert.ok(dependency.startsWith('/crypto/'), `unexpected dependency URL: ${dependency}`);
      pending.push(dependency);
    }
  }
  return resolved;
}

test('Noble encrypts and decrypts sensitive credentials', async () => {
  const envelope = await sampleEnvelope();
  assert.equal(envelope.algorithm, 'AES-256-GCM');
  assert.equal(envelope.kdf, 'PBKDF2-HMAC-SHA256');
  assert.equal(envelope.iterations, 600000);
  assert.deepEqual(await crypto.decryptCredentials(envelope, 'correct horse battery staple'), {
    dataset: '0e080000000000010000000300001635060004001fffe002081111223344556677',
    wifi: { ssid: 'test-network', password: 'correct horse battery staple' },
  });
});

test('temporary encoded passwords and plaintext typed arrays are cleared after success and failure', async () => {
  const originalFill = Uint8Array.prototype.fill;
  const tracked = [];
  const expected = [
    Buffer.from('cleanup password', 'utf8'),
    Buffer.from('cleanup password wrong', 'utf8'),
    Buffer.from(JSON.stringify({ wifi: { ssid: 'cleanup-network', password: 'cleanup-secret' } }), 'utf8'),
  ];
  Uint8Array.prototype.fill = function(value, ...args) {
    if (value === 0 && expected.some((bytes) => Buffer.from(this).equals(bytes))) tracked.push(this);
    return originalFill.call(this, value, ...args);
  };
  try {
    const envelope = await crypto.encryptCredentials({ wifi: { ssid: 'cleanup-network', password: 'cleanup-secret' } }, 'cleanup password');
    assert.ok(tracked.length >= 2, 'encryption cleared the encoded password and plaintext buffers');
    assert.ok(tracked.every((buffer) => buffer.every((byte) => byte === 0)));
    tracked.length = 0;
    await crypto.decryptCredentials(envelope, 'cleanup password');
    assert.ok(tracked.length >= 2, 'decryption cleared the encoded password and plaintext buffers');
    assert.ok(tracked.every((buffer) => buffer.every((byte) => byte === 0)));
    tracked.length = 0;
    await assert.rejects(crypto.decryptCredentials(envelope, 'cleanup password wrong'));
    assert.ok(tracked.length >= 1, 'failed decryption cleared the encoded password buffer');
    assert.ok(tracked.every((buffer) => buffer.every((byte) => byte === 0)));
  } finally {
    Uint8Array.prototype.fill = originalFill;
  }
});

test('wrong passwords and tampered ciphertext are rejected', async () => {
  const envelope = await sampleEnvelope();
  await assert.rejects(crypto.decryptCredentials(envelope, 'wrong password'));
  const tampered = clone(envelope);
  tampered.tag = `${tampered.tag[0] === 'A' ? 'B' : 'A'}${tampered.tag.slice(1)}`;
  await assert.rejects(crypto.decryptCredentials(tampered, 'correct horse battery staple'));
});

test('envelope parameter and encoding validation is strict', async () => {
  const envelope = await sampleEnvelope();
  const unsupported = clone(envelope);
  unsupported.iterations = 1;
  await assert.rejects(crypto.decryptCredentials(unsupported, 'correct horse battery staple'), /Unsupported/);
  const malformed = clone(envelope);
  malformed.nonce = '*not-base64*';
  await assert.rejects(crypto.decryptCredentials(malformed, 'correct horse battery staple'), /Base64/);
  const oversized = clone(envelope);
  oversized.ciphertext = 'A'.repeat(1024 * 1024 + 4);
  await assert.rejects(crypto.decryptCredentials(oversized, 'correct horse battery staple'));
});

test('Noble envelopes interoperate with native Web Crypto in both directions', async () => {
  const password = 'correct horse battery staple';
  const envelope = await sampleEnvelope();
  const key = await nativeKey(password, bytes(envelope.salt), 'decrypt');
  const sealed = Buffer.concat([Buffer.from(bytes(envelope.ciphertext)), Buffer.from(bytes(envelope.tag))]);
  const plaintext = await webcrypto.subtle.decrypt({
    name: 'AES-GCM', iv: bytes(envelope.nonce), additionalData: AAD, tagLength: 128,
  }, key, sealed);
  assert.deepEqual(JSON.parse(decoder.decode(plaintext)), await crypto.decryptCredentials(envelope, password));

  const salt = webcrypto.getRandomValues(new Uint8Array(16));
  const nonce = webcrypto.getRandomValues(new Uint8Array(12));
  const nativeEncryptKey = await nativeKey(password, salt, 'encrypt');
  const nativeSealed = new Uint8Array(await webcrypto.subtle.encrypt({
    name: 'AES-GCM', iv: nonce, additionalData: AAD, tagLength: 128,
  }, nativeEncryptKey, encoder.encode(JSON.stringify({ dataset: '010203' }))));
  const nativeEnvelope = {
    algorithm: 'AES-256-GCM', kdf: 'PBKDF2-HMAC-SHA256', iterations: 600000,
    salt: base64(salt), nonce: base64(nonce),
    ciphertext: base64(nativeSealed.slice(0, -16)), tag: base64(nativeSealed.slice(-16)),
  };
  assert.deepEqual(await crypto.decryptCredentials(nativeEnvelope, password), { dataset: '010203' });
});

test('Noble implementation operates without SubtleCrypto', async () => {
  installBrowserGlobals({ getRandomValues: (target) => webcrypto.getRandomValues(target) });
  const envelope = await crypto.encryptCredentials({ wifi: { ssid: 'offline', password: 'secret' } }, 'passphrase');
  assert.deepEqual(await crypto.decryptCredentials(envelope, 'passphrase'), {
    wifi: { ssid: 'offline', password: 'secret' },
  });
  installBrowserGlobals(webcrypto);
});

test('browser crypto module URLs resolve from /br into registered /crypto assets', () => {
  const urls = resolveBrowserModuleGraph();
  assert.deepEqual([...urls].sort(), [
    '/br/backup-crypto.js',
    '/crypto/noble-ciphers/_polyval.js',
    '/crypto/noble-ciphers/aes.js',
    '/crypto/noble-ciphers/cipher_utils.js',
    '/crypto/noble-hashes/_md.js',
    '/crypto/noble-hashes/_u64.js',
    '/crypto/noble-hashes/hash_utils.js',
    '/crypto/noble-hashes/hmac.js',
    '/crypto/noble-hashes/pbkdf2.js',
    '/crypto/noble-hashes/sha2.js',
  ]);
});

test('backup dialog unchecks and disables sections the device does not have', async () => {
  const harness = exportHarness(async () => ({ sections: {} }), { wifiConfigured: false, datasetStatus: 404 });
  harness.context.openExportDialog();
  await new Promise((resolve) => setImmediate(resolve));
  assert.equal(harness.controls.exportWifi.checked, false);
  assert.equal(harness.controls.exportWifi.disabled, true);
  assert.equal(harness.controls.exportDataset.checked, false);
  assert.equal(harness.controls.exportDataset.disabled, true);
  assert.equal(harness.controls.exportDevice.checked, true);
  assert.equal(harness.controls.exportSettings.checked, true);
});

test('failed backup attempts restore the create dialog state for a later attempt', async () => {
  let attempts = 0;
  const harness = exportHarness(async () => {
    attempts += 1;
    if (attempts === 1) throw new Error('encryption unavailable');
    return { sections: {} };
  });
  harness.context.openExportDialog();
  assert.equal(harness.controls.exportDevice.checked, true);
  assert.equal(harness.controls.exportSettings.checked, true);
  assert.equal(harness.controls.exportWifi.checked, true);
  assert.equal(harness.controls.exportDataset.checked, true);
  harness.controls.exportEncrypt.checked = false;
  harness.controls.exportAcknowledge.checked = true;
  await harness.controls.modalConfirm.onclick();
  assert.equal(harness.context.backupBusy, false);
  assert.equal(harness.controls.modalConfirm.disabled, false);
  assert.equal(harness.controls.restoreStatus.textContent, '');

  harness.context.openExportDialog();
  harness.controls.exportEncrypt.checked = false;
  harness.controls.exportAcknowledge.checked = true;
  await harness.controls.modalConfirm.onclick();
  assert.equal(attempts, 2);
  assert.equal(harness.downloads(), 1);
  assert.equal(harness.context.backupBusy, false);
  assert.equal(harness.controls.modalConfirm.disabled, false);
  assert.equal(harness.controls.restoreStatus.textContent, 'Backup created.');

  harness.context.openExportDialog();
  harness.controls.modalCancel.onclick();
  assert.equal(harness.context.backupBusy, false);
  assert.equal(harness.controls.modalConfirm.disabled, false);
});

test('production Settings-page parser accepts v1 and legacy backups and enables only present sections', async () => {
  const fixture = JSON.parse(readFileSync(new URL('./bundle/fixtures/v1-wifi-only.json', import.meta.url), 'utf8'));
  const wifiOnly = restoreHarness(fixture);
  await wifiOnly.context.inspectBackup();
  assert.equal(wifiOnly.controls.restoreWifi.disabled, false);
  assert.equal(wifiOnly.controls.restoreDevice.disabled, true);
  assert.equal(wifiOnly.controls.restoreDataset.disabled, true);

  const legacy = { format: 'esp-br-backup', version: 1, dataset: { active: '010203' }, settings: {} };
  const old = restoreHarness(legacy);
  await old.context.inspectBackup();
  assert.equal(old.controls.restoreDataset.disabled, false);
  assert.equal(old.controls.restoreSettings.disabled, false);
});

test('production Settings-page parser rejects unsupported backup versions and merges decrypted sections', async () => {
  const invalid = restoreHarness({ format: 'dongle-m-backup', version: 2, sections: {} });
  await invalid.context.inspectBackup();
  assert.match(invalid.controls.restoreStatus.textContent, /Unsupported backup version/);

  const encrypted = restoreHarness({
    format: 'dongle-m-backup', version: 1, sections: {}, encrypted_credentials: { any: 'envelope' },
  }, async () => ({ dataset: '010203', wifi: { ssid: 'restored', password: 'secret' } }));
  const inspect = encrypted.context.inspectBackup();
  await new Promise((resolve) => setImmediate(resolve));
  encrypted.controls.modalConfirm.onclick();
  await inspect;
  assert.equal(encrypted.controls.restoreDataset.disabled, false);
  assert.equal(encrypted.controls.restoreWifi.disabled, false);
});

test('production Settings page keeps unavailable sections disabled and has no native dialogs', () => {
  const html = readFileSync(new URL('./bundle/settings.html', import.meta.url), 'utf8');
  assert.match(html, /class="[^"]*\bhidden\b[^"]*"[^>]*id="restoreBtn"/);
  assert.match(html, /Not included/);
  assert.doesNotMatch(html, /\b(?:alert|confirm|prompt)\s*\(/);
  assert.match(html, /fetchBackup\(selection, encrypt, password\)/);
  assert.match(html, /encrypted_credentials = await window\.DongleBackupCrypto\.encryptCredentials/);
  assert.match(html, /cache: 'no-store'/);
  assert.doesNotMatch(html, /data-restore-key|restoreSettingList/);
  assert.match(html, /modalResolver/);
  assert.match(html, /fetch\('\/br\/dataset\?include=tlvs'/);
  assert.match(html, /id="datasetGetBtn"[^>]*>Get Dataset/);
  assert.match(html, /function toggleDatasetVisibility/);
  assert.match(html, /function toggleExportPasswords/);
  assert.match(html, /markExportUnavailable\('exportWifi', 'not configured'\)/);
  assert.match(html, /markExportUnavailable\('exportDataset', 'no active dataset'\)/);
  assert.match(html, /confirmation\.type = reveal \? 'text' : 'password'/);
});

test('reports encryption and decryption duration', async (t) => {
  installBrowserGlobals(webcrypto);
  const startEncrypt = performance.now();
  const envelope = await crypto.encryptCredentials({ dataset: '010203' }, 'timing password');
  const encryptMs = performance.now() - startEncrypt;
  const startDecrypt = performance.now();
  await crypto.decryptCredentials(envelope, 'timing password');
  const decryptMs = performance.now() - startDecrypt;
  t.diagnostic(`PBKDF2/AES-GCM encrypt: ${encryptMs.toFixed(1)} ms; decrypt: ${decryptMs.toFixed(1)} ms`);
  assert.ok(encryptMs >= 0 && decryptMs >= 0);
});
