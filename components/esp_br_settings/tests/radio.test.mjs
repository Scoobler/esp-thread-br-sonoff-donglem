// Run with node --test components/esp_br_settings/tests/radio.test.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import vm from 'node:vm';

const html = readFileSync(new URL('../web/radio.html', import.meta.url), 'utf8');
const script = html.split('<script>')[1].split('</script>')[0];
const sample = {
    system_uptime_s: 8640001, ot_uptime_s: 90061,
    internal: {free: 123456, largest: 65536, minimum: 9000},
    psram: {available: true, free: 1900000, largest: 1500000, minimum: 1700000},
    buffers: {total: 512, free: 384, peak_used: 512},
    queues: Object.fromEntries('6lo_send 6lo_reassembly ipv6 mpl mle coap coap_secure application_coap'
        .split(' ').map((name, i) => [name, {messages: i, buffers: i + 1, bytes: 100 + i}]))
};

function page() {
    const elements = Object.fromEntries([...html.matchAll(/id="(\w+)"/g)].map(m => [m[1], {}]));
    const pending = [];
    const timers = new Set();
    function request(url) {
        return new Promise(resolve => pending.push({url, resolve}));
    }
    const ctx = {
        document: {getElementById: id => elements[id], addEventListener() {}},
        apiGet: request, apiPost: request, escapeHtml: String, showToast() {},
        setTimeout(fn, ms) { assert.equal(ms, 5000); timers.add(fn); return fn; },
        clearTimeout(fn) { timers.delete(fn); }
    };
    vm.runInNewContext(script, ctx);
    async function reply(url, result = {}) {
        assert.equal(pending.length, 1);
        const req = pending.shift();
        assert.equal(req.url, url);
        req.resolve({error: result ? 0 : 1, result});
        await new Promise(resolve => setImmediate(resolve));
    }
    return {ctx, elements, pending, timers, reply};
}

test('Radio renders uptime, split heaps, utilization and all queues', async () => {
    const {ctx, elements: el, reply} = page();
    await reply('/br/status', {memory: sample});
    assert.match(el.uptime.innerHTML, /100d 00:00:01.*1d 01:01:01/);
    assert.match(el.heaps.innerHTML, /123456.*65536.*9000.*1900000.*1500000.*1700000/);
    assert.match(el.buffers.innerHTML, /128 \(25.0 %\).*512 \(100.0 %\)/);
    assert.equal(el.queues.innerHTML.match(/<tr>/g).length, 9);
    assert.match(el.queues.innerHTML, /Application CoAP.*107/);
    ctx.renderMemory({...sample, psram: {available: false}, buffers: {total: 0, free: 0, peak_used: 0}});
    assert.match(el.heaps.innerHTML, /PSRAM unavailable/);
    assert.doesNotMatch(el.buffers.innerHTML, /NaN|Infinity|%/);
    await reply('/br/netif');
    assert.equal(el.memoryData.hidden, false);
});

test('manual, automatic, interface and reset requests never overlap', async () => {
    const {ctx, elements: el, pending, timers, reply} = page();
    el.auto.checked = true;
    ctx.toggleAuto();
    ctx.load(true);
    ctx.load(false, true);
    assert.equal(timers.size, 0);
    await reply('/br/status', {node: {role: 'leader'}});
    assert.equal(el.memoryData.hidden, true);
    assert.match(el.node.innerHTML, /leader/);
    await reply('/br/netif');
    assert.equal(timers.size, 1);
    [...timers][0]();
    ctx.document.hidden = true;
    await reply('/br/status');
    assert.equal(timers.size, 0);
    assert.equal(pending.length, 0);
    ctx.document.hidden = false;
    ctx.load(false, true);
    await reply('/br/status/counters/reset');
    await reply('/br/status');
    assert.equal(timers.size, 1);
    el.auto.checked = false;
    ctx.toggleAuto();
    assert.equal(timers.size, 0);
    assert.equal(el.refresh.disabled, false);
});
