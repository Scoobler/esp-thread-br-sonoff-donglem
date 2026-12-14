import test from 'node:test';
import assert from 'node:assert/strict';
import { redactSensitiveData } from '../dongle-usb-redact.mjs';

test('diagnostic export redacts credentials, backup payloads and dataset details recursively', () => {
  const source = {
    operation: 'wifi.get',
    payload: { password: 'secret payload' },
    wifi: { ssid: 'private-network', password: 'private-password' },
    dataset: { tlvs: 'deadbeef', network_name: 'private-thread', extended_pan_id: '0102030405060708' },
    result: [{ active_thread_dataset: 'dataset-bytes' }]
  };
  const result = redactSensitiveData(source);
  assert.equal(result.operation, 'wifi.get');
  assert.deepEqual(result.payload, '[REDACTED]');
  assert.deepEqual(result.wifi, { ssid: '[REDACTED]', password: '[REDACTED]' });
  assert.deepEqual(result.dataset, '[REDACTED]');
  assert.deepEqual(result.result, [{ active_thread_dataset: '[REDACTED]' }]);
  assert.doesNotMatch(JSON.stringify(result), /private-network|private-password|deadbeef|private-thread|dataset-bytes|secret payload/);
});

test('non-sensitive diagnostics remain readable', () => {
  assert.deepEqual(redactSensitiveData({ operation: 'settings.get', request_id: 4 }), {
    operation: 'settings.get', request_id: 4
  });
});

test('structural backup and section booleans remain readable while sensitive values are hidden', () => {
  const result = redactSensitiveData({
    backup: true,
    active_thread_dataset: true,
    sections: { wifi: false, dataset: true, credentials: true },
    wifi: { ssid: 'private-ssid', password: 'private-password' },
    active_thread_dataset: { selected: true, tlvs: 'deadbeef' }
  });
  assert.equal(result.backup, true);
  assert.equal(result.active_thread_dataset.selected, true);
  assert.equal(result.active_thread_dataset.tlvs, '[REDACTED]');
  assert.equal(result.sections.wifi, false);
  assert.equal(result.sections.dataset, true);
  assert.equal(result.sections.credentials, true);
  assert.deepEqual(result.wifi, { ssid: '[REDACTED]', password: '[REDACTED]' });
});
