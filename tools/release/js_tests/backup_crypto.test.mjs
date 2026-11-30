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
const crypto = await import('./bundle/backup_crypto.js');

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
