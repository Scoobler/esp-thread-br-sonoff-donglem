import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {test} from 'node:test';
import vm from 'node:vm';

const html = readFileSync(new URL('../web/settings.html', import.meta.url), 'utf8');
const script = html.split('<script>')[1].split('\nload();')[0];
const initial = '0123456789abcdef';

function page(responses = []) {
    const elements = {}, requests = [];
    let time = 0;
    const ui = vm.createContext({
        document: {getElementById(id) {
            return elements[id] ??= {focus() {}, addEventListener() {}, classList: {add() {}, remove() {}}};
        }},
        AbortController, clearTimeout() {}, showToast() {},
        Date: {now: () => time},
        setTimeout(fn, delay) { if (delay === 2000) { time += delay; fn(); } },
        async fetch(url, options) {
            requests.push({url, options});
            const data = responses.shift();
            if (!data) throw Error('offline');
            return {ok: !data.status, status: data.status, json: async () => data};
        }
    });
    vm.runInContext(script, ui);
    ui.bootId = initial;
    ui.render = () => {};
    return {ui, elements, requests};
}

test('only a successful restart-required change offers reboot and cancellation leaves settings saved', async () => {
    const {ui, elements, requests} = page();
    for (const changes of [{key: 'applied'}, {key: 'restart_required', other: 'failed'}]) {
        ui.handleResult({error: 0, result: {changes}}, 'Saved');
        assert.equal(ui.modalResolver, null);
    }
    ui.handleResult({error: 0, result: {changes: {key: 'restart_required'}}}, 'Saved');
    assert.equal(elements.modalConfirm.textContent, 'Apply and Reboot');
    elements.modalCancel.onclick();
    await Promise.resolve();
    assert.equal(requests.length, 0);
});

test('confirmed reboot waits through disconnect and same boot until a new boot is verified', async () => {
    const status = boot_id => ({error: 0, result: {boot_id, settings: []}});
    const {ui, elements, requests} = page([{error: 0}, null, status(initial), status('fedcba9876543210')]);
    const done = ui.confirmReboot(false);
    assert.equal(requests.length, 0);
    elements.modalConfirm.onclick();
    await done;
    assert.deepEqual(requests.map(r => r.url), ['/br/reboot', '/br/settings', '/br/settings', '/br/settings']);
    assert.equal(requests[0].options.method, 'POST');
    assert.deepEqual(JSON.parse(requests[0].options.body), {confirm: true, boot_id: initial});
    assert.match(elements.rebootStatus.textContent, /Reboot verified/);
});

for (const [response, outcome] of [[{status: 409}, /busy/], [{error: 0}, /could not be verified/]]) {
    test('reboot handles ' + outcome, async () => {
        const {ui, elements, requests} = page([response]);
        const done = ui.confirmReboot(false);
        elements.modalConfirm.onclick();
        await done;
        assert.match(elements.rebootStatus.textContent, outcome);
        assert.equal(requests.filter(r => r.url === '/br/reboot').length, 1);
        assert.equal(elements.rebootBtn.disabled, false);
    });
}
