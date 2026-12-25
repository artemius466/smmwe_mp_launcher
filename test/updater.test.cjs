const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { prepareGame } = require('../src/updater.cjs');

async function installedGame(t, channel = 'main') {
    const dir = await fs.mkdtemp(path.join(os.tmpdir(), 'smmwe-test-'));
    t.after(() => fs.rm(dir, { recursive: true, force: true }));
    await fs.writeFile(path.join(dir, 'SMM_WE.exe'), '');
    const files = {};
    for (const name of ['EOSSDK-Win64-Shipping.dll', 'mod_entrypoint.dll', 'YYTKStandalone.dll']) {
        await fs.writeFile(path.join(dir, name), name);
        files[name] = createHash('sha256').update(name).digest('hex');
    }
    await fs.writeFile(path.join(dir, '.smmwe-mp-version.json'), JSON.stringify({
        version: '2.6.1', tag: 'v2.6.1', channel, files
    }));
    return dir;
}

test('a timeout and a 504 recover on the third check without downloading again', async t => {
    const dir = await installedGame(t);
    const timeout = t.mock.method(AbortSignal, 'timeout');
    const signals = new Set();
    t.mock.method(globalThis, 'fetch', async (url, { signal }) => {
        assert.match(url, /\/releases\/latest$/);
        signals.add(signal);
        if (signals.size === 1) throw new DOMException('Timed out', 'TimeoutError');
        if (signals.size === 2) return new Response('', { status: 504 });
        return Response.json({ tag_name: 'v2.6.1' });
    });
    const result = await prepareGame(dir, () => {});
    assert.equal(result.version, '2.6.1');
    assert.equal(signals.size, 3);
    assert.deepEqual(timeout.mock.calls.map(call => call.arguments[0]), [30000, 30000, 30000]);
});

test('an unreachable GitHub blocks launch even with a verified installation', async t => {
    const dir = await installedGame(t);
    const request = t.mock.method(globalThis, 'fetch', async () => { throw new TypeError('fetch failed'); });
    await assert.rejects(prepareGame(dir, () => {}), /Could not reach GitHub/);
    assert.equal(request.mock.callCount(), 3);
    assert.equal(await fs.readFile(path.join(dir, 'mod_entrypoint.dll'), 'utf8'), 'mod_entrypoint.dll');
});

test('Early Access blocks launch on a 403 without retrying', async t => {
    const dir = await installedGame(t, 'early-access');
    const request = t.mock.method(globalThis, 'fetch', async () => new Response('', { status: 403 }));
    await assert.rejects(prepareGame(dir, () => {}, 'early-access'), /HTTP 403/);
    assert.equal(request.mock.callCount(), 1);
});
