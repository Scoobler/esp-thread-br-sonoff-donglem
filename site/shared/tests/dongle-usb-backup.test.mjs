import test from 'node:test';
import assert from 'node:assert/strict';
import { CRC32 } from '../dongle-usb-protocol.mjs';
import { downloadBackup, restoreBackup } from '../dongle-usb-backup.mjs';

function fakeTransfer(bytes) {
  let staged = new Uint8Array(0);
  let offset = 0;
  let sequence = 0;
  let committed = 0;
  return {
    get committed() { return committed; },
    get staged() { return staged; },
    async rpc(operation, payload) {
      if (operation === 'backup.begin') return { total_bytes: bytes.length, chunk_bytes: 512, crc32: CRC32(bytes) };
      if (operation === 'backup.read') {
        assert.equal(payload.offset, offset); assert.equal(payload.sequence, sequence);
        const chunk = bytes.slice(offset, offset + payload.length);
        const response = { offset, sequence, length: chunk.length, crc32: CRC32(chunk), data_hex: [...chunk].map((v) => v.toString(16).padStart(2, '0')).join('') };
        offset += chunk.length; sequence += 1; return response;
      }
      if (operation === 'restore.begin') {
        offset = 0; sequence = 0; staged = new Uint8Array(payload.total_bytes);
        this.expectedCrc = payload.crc32; return { ready: true, chunk_bytes: 512 };
      }
      if (operation === 'restore.chunk') {
        assert.equal(payload.offset, offset); assert.equal(payload.sequence, sequence);
        const chunk = Uint8Array.from(payload.data_hex.match(/../g), (hex) => Number.parseInt(hex, 16));
        assert.equal(CRC32(chunk), payload.crc32); staged.set(chunk, offset); offset += chunk.length; sequence += 1;
        return { received_bytes: offset };
      }
      if (operation === 'restore.commit') {
        assert.equal(offset, staged.length); assert.equal(CRC32(staged), this.expectedCrc); committed += 1;
        return JSON.parse(new TextDecoder().decode(staged));
      }
      if (operation === 'restore.abort' || operation === 'backup.abort') { offset = 0; staged.fill(0); return { aborted: true }; }
      throw new Error(`unexpected RPC ${operation}`);
    }
  };
}

test('backup download uses checked sequential chunks beyond one protocol frame', async () => {
  const expected = { format: 'dongle-m-backup', version: 1, sections: { advanced_thread: { included: true, note: 'x'.repeat(5000) } } };
  const bytes = new TextEncoder().encode(JSON.stringify(expected));
  assert.ok(bytes.length > 2048);
  const transfer = fakeTransfer(bytes);
  assert.deepEqual(await downloadBackup(transfer.rpc.bind(transfer)), expected);
});

test('restore upload validates all chunks and issues exactly one explicit commit', async () => {
  const payload = { format: 'dongle-m-backup', version: 1, sections: { wifi: { included: true, ssid: 'x'.repeat(1000), password: 'secret' } } };
  const transfer = fakeTransfer();
  const result = await restoreBackup(transfer.rpc.bind(transfer), payload);
  assert.deepEqual(result, payload);
  assert.equal(transfer.committed, 1);
});

test('restore transfer failure aborts staging and never reaches commit', async () => {
  const calls = [];
  const rpc = async (operation) => { calls.push(operation); if (operation === 'restore.begin') return { ready: true, chunk_bytes: 512 }; if (operation === 'restore.chunk') throw new Error('lost chunk response'); if (operation === 'restore.abort') return { aborted: true }; };
  await assert.rejects(restoreBackup(rpc, { sections: { wifi: { password: 'secret' } } }), /lost chunk response/);
  assert.deepEqual(calls, ['restore.begin', 'restore.chunk', 'restore.abort']);
  assert.equal(calls.includes('restore.commit'), false);
});

test('lost restore commit response is never replayed', async () => {
  const calls = [];
  const rpc = async (operation, payload) => {
    calls.push(operation);
    if (operation === 'restore.begin') return { ready: true, chunk_bytes: 512 };
    if (operation === 'restore.chunk') return { received_bytes: payload.data_hex.length / 2 };
    if (operation === 'restore.commit') throw new Error('TIMEOUT: outcome unknown');
    if (operation === 'restore.abort') return { aborted: true };
  };
  await assert.rejects(restoreBackup(rpc, { format: 'dongle-m-backup' }), /outcome unknown/);
  assert.equal(calls.filter((name) => name === 'restore.commit').length, 1);
  assert.equal(calls.includes('restore.abort'), false);
});
