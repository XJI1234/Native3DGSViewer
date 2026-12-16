import { chromium } from '@playwright/test';
import { createServer } from 'vite';
import { readFileSync, writeFileSync } from 'node:fs';
import { resolve, join } from 'node:path';
import { execFileSync } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import assert from 'node:assert/strict';
const dir = resolve(process.argv[2] ?? '../out/protect-test');
const protector = resolve(
    '../tools/ModelProtector/bin/Release/net10.0-windows/Native3DGS.ModelProtector.dll',
);
const server = await createServer({ server: { port: 0, host: '127.0.0.1' } });
await server.listen();
const browser = await chromium.launch({ channel: 'msedge', headless: true });
try {
    const page = await browser.newPage();
    await page.route('**/protection-test', (route) =>
        route.fulfill({ contentType: 'text/html', body: '<title>Protection test</title>' }),
    );
    await page.goto(server.resolvedUrls.local[0] + 'protection-test');
    const id = randomUUID();
    const request = await page.evaluate(async () => {
        const { createModelDevice } = await import('/dist/index.js');
        window.device = await createModelDevice();
        if (window.device.privateKey.extractable) throw Error('extractable device key');
        return Array.from(window.device.request);
    });
    const req = join(dir, id + '.gsreq');
    writeFileSync(req, Buffer.from(request));
    assert.throws(() => execFileSync(join(dir, 'gs-device.exe'), ['import', join(dir, 'nonexistent.gslic')]));
    for (const format of ['ply', 'spz']) {
        const model = join(dir, 'test.e' + format);
        const license = join(dir, id + format + '.gslic');
        execFileSync('dotnet', [protector, 'issue', join(dir, 'vault'), model, req, license]);
        assert.throws(() => execFileSync(join(dir, 'gs-device.exe'), ['import', license]));
        await page.route('**/test.e' + format, (route) => route.fulfill({ path: model }));
        const result = await page.evaluate(
            async ({ format, license, trust }) => {
                const { decode } = await import('/src/model-io/loader.ts');
                const { privateKey, fingerprint } = window.device;
                const protection = {
                    privateKey,
                    fingerprint,
                    license: new Uint8Array(license),
                    publisher: new Uint8Array(trust),
                };
                const blob = await (await fetch('/test.e' + format)).blob();
                const run = (input) =>
                    decode(
                        { kind: 'blob', blob: input, protection },
                        {
                            inputBytes: 2 ** 30,
                            cpuBytes: 2 ** 31,
                            sceneBytes: 2 ** 30,
                            gpuBytes: 2 ** 30,
                            timeoutMs: 60000,
                        },
                        new URL('/assets/', location.href).href,
                        128 * 2 ** 20,
                        new AbortController().signal,
                        () => {},
                    );
                const root = await navigator.storage.getDirectory();
                const list = async () => {
                    const names = [];
                    for await (const name of root.keys()) names.push(name);
                    return names.sort().join(',');
                };
                const before = await list();
                const scene = await run(blob);
                if (!scene.backing?.residentBytes || (await list()) !== before)
                    throw Error('unexpected disk backing');
                scene.backing.retain();
                await scene.backing.release();
                if (!new Uint8Array(scene.pages[0]).some((x) => x !== 0)) throw Error('early page wipe');
                await scene.backing.release();
                if (scene.pages.some((p) => new Uint32Array(p).some((x) => x !== 0)))
                    throw Error('pages not cleared');
                const last = new Uint8Array(await blob.slice(-1).arrayBuffer());
                last[0] ^= 1;
                for (const invalid of [new Blob([blob.slice(0, -1), last]), blob.slice(0, -1)]) {
                    await run(invalid).then(
                        () => {
                            throw Error('tamper accepted');
                        },
                        (e) => {
                            if (!String(e).includes('authentication failed')) throw e;
                        },
                    );
                }
                const {createEngine} = await import('/dist/index.js');
                const canvas = document.createElement('canvas');
                canvas.width=640; canvas.height=480; document.body.append(canvas);
                const engine = await createEngine({canvas,assets:{baseUrl:'/dist/assets/',workerUrl:'/dist/assets/decoder.worker.js'},limits:{cpuBytes:2**31}});
                if(!engine.ok)throw Error(JSON.stringify(engine.error));
                try {
                    const loaded = await engine.value.open({kind:'blob',blob,protection}).result;
                    if(!loaded.ok)throw Error(JSON.stringify(loaded.error));
                    const state = engine.value.getSnapshot();
                    if(state.sceneCount!==scene.count || state.phase!=='Ready')throw Error(JSON.stringify(state));
                    return { count: scene.count, pages: scene.pages.length,phase:state.phase };
                } finally {await engine.value.dispose();canvas.remove();}
            },
            {
                format,
                license: Array.from(readFileSync(license)),
                trust: Array.from(readFileSync(join(dir, 'publisher.gspub'))),
            },
        );
        assert.ok(result.count > 0 && result.pages > 0);
        console.log(format, result);
    }
} finally {
    await browser.close();
    await server.close();
}
