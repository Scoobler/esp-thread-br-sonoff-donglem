/*
 * Local browser-only backup encryption for Sonoff Dongle-M.
 *
 * Noble Ciphers 2.4.0 and Noble Hashes 2.4.0 are vendored below this component
 * under their MIT licences. No password or plaintext sensitive value is sent
 * to the device by this module.
 */
/* This module is served as /br/backup-crypto.js. Keep dependencies at /crypto/,
 * which is registered by the settings extension before the SPIFFS catch-all. */
import { gcm } from '../crypto/noble-ciphers/aes.js';
import { pbkdf2Async } from '../crypto/noble-hashes/pbkdf2.js';
import { sha256 } from '../crypto/noble-hashes/sha2.js';

const FORMAT = 'dongle-m-backup';
const VERSION = 1;
const ITERATIONS = 600000;
const KEY_BYTES = 32;
const SALT_BYTES = 16;
const NONCE_BYTES = 12;
const TAG_BYTES = 16;
const AAD = new TextEncoder().encode('dongle-m-backup\0credentials\0v1');

function bytesToBase64(bytes) {
  let binary = '';
  for (let i = 0; i < bytes.length; i += 1) binary += String.fromCharCode(bytes[i]);
  return btoa(binary);
}

function base64ToBytes(value) {
  if (typeof value !== 'string' || value.length > 1024 * 1024 || !/^[A-Za-z0-9+/]*={0,2}$/.test(value)) {
    throw new Error('Invalid Base64 field');
  }
  const binary = atob(value);
  const bytes = new Uint8Array(binary.length);
  for (let i = 0; i < binary.length; i += 1) bytes[i] = binary.charCodeAt(i);
  return bytes;
}

function secureRandom(length) {
  if (!window.crypto || typeof window.crypto.getRandomValues !== 'function') {
    throw new Error('Secure browser randomness is unavailable');
  }
  const result = new Uint8Array(length);
  window.crypto.getRandomValues(result);
  return result;
}

function passwordBytes(password) {
  if (typeof password !== 'string' || password.length < 1 || password.length > 1024) {
    throw new Error('Password must contain 1-1024 characters');
  }
  return new TextEncoder().encode(password);
}

export async function encryptCredentials(credentials, password) {
  let plaintext;
  let passwordBuffer;
  let key;
  let sealed;
  let ciphertext;
  let tag;
  try {
    plaintext = new TextEncoder().encode(JSON.stringify(credentials));
    if (plaintext.length > 1024 * 1024) throw new Error('Sensitive backup is too large');
    const salt = secureRandom(SALT_BYTES);
    const nonce = secureRandom(NONCE_BYTES);
    passwordBuffer = passwordBytes(password);
    key = await pbkdf2Async(sha256, passwordBuffer, salt, {
      c: ITERATIONS, dkLen: KEY_BYTES, asyncTick: 10
    });
    sealed = gcm(key, nonce, AAD).encrypt(plaintext);
    ciphertext = sealed.slice(0, sealed.length - TAG_BYTES);
    tag = sealed.slice(sealed.length - TAG_BYTES);
    return {
      algorithm: 'AES-256-GCM', kdf: 'PBKDF2-HMAC-SHA256', iterations: ITERATIONS,
      salt: bytesToBase64(salt), nonce: bytesToBase64(nonce),
      ciphertext: bytesToBase64(ciphertext), tag: bytesToBase64(tag)
    };
  } finally {
    plaintext?.fill(0);
    passwordBuffer?.fill(0);
    key?.fill(0);
    sealed?.fill(0);
    ciphertext?.fill(0);
    tag?.fill(0);
  }
}

export async function decryptCredentials(envelope, password) {
  if (!envelope || envelope.algorithm !== 'AES-256-GCM' || envelope.kdf !== 'PBKDF2-HMAC-SHA256' ||
      envelope.iterations !== ITERATIONS) throw new Error('Unsupported encrypted backup parameters');
  let salt;
  let nonce;
  let ciphertext;
  let tag;
  let passwordBuffer;
  let key;
  let sealed;
  let plaintext;
  try {
    salt = base64ToBytes(envelope.salt);
    nonce = base64ToBytes(envelope.nonce);
    ciphertext = base64ToBytes(envelope.ciphertext);
    tag = base64ToBytes(envelope.tag);
    if (salt.length !== SALT_BYTES || nonce.length !== NONCE_BYTES || tag.length !== TAG_BYTES ||
        ciphertext.length > 1024 * 1024) throw new Error('Invalid encrypted backup sizes');
    passwordBuffer = passwordBytes(password);
    key = await pbkdf2Async(sha256, passwordBuffer, salt, {
      c: ITERATIONS, dkLen: KEY_BYTES, asyncTick: 10
    });
    sealed = new Uint8Array(ciphertext.length + tag.length);
    sealed.set(ciphertext); sealed.set(tag, ciphertext.length);
    plaintext = gcm(key, nonce, AAD).decrypt(sealed);
    return JSON.parse(new TextDecoder().decode(plaintext));
  } finally {
    passwordBuffer?.fill(0);
    key?.fill(0);
    sealed?.fill(0);
    plaintext?.fill(0);
    ciphertext?.fill(0);
    tag?.fill(0);
    salt?.fill(0);
    nonce?.fill(0);
  }
}

window.DongleBackupCrypto = {
  FORMAT, VERSION, ITERATIONS, encryptCredentials, decryptCredentials,
  bytesToBase64, base64ToBytes
};
