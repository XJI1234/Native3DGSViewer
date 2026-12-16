// Run from ForWeb after building both templates and creating the Windows fixture.
import { chromium, expect } from '@playwright/test';
import { build, preview } from 'vite';
import { execFileSync } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { mkdtempSync, readFileSync, copyFileSync, rmSync, writeFileSync } from 'node:fs';
import { resolve, join } from 'node:path';
import assert from 'node:assert/strict';
const fixture = resolve(process.argv[2] ?? '../out/protect-test');
const cli = resolve('../tools/ModelProtector/bin/Release/net10.0-windows/Native3DGS.ModelProtector.dll');
const issue = (model, request, license) =>
    execFileSync('dotnet', [cli, 'issue', join(fixture, 'vault'), model, request, license]);
const browser = await chromium.launch({ channel: 'msedge' });
try {
    for (const framework of ['react', 'vue']) {
        const root = resolve(`apps/${framework}-viewer`);
        const directory = mkdtempSync(resolve('../out/web-site-'));
        const path = (name) => join(directory, name);
        const passphrase = randomBytes(32).toString('hex');
        const script = join(root, 'scripts/showcase.mjs');
        const { showcaseHandler } = await import(`../apps/${framework}-viewer/scripts/showcase.mjs`);
        try {
            execFileSync(process.execPath, [script, 'init'], {
                env: { ...process.env, GS_PRIVATE_DIR: directory, GS_KEY_PASSWORD: passphrase },
            });
            copyFileSync(join(fixture, 'publisher.gspub'), path('publisher.gspub'));
            for (const enabled of [false, true]) {
                const outDir = enabled ? path('public-build') : join(root, 'dist');
                if (enabled)
                    await build({
                        root,
                        logLevel: 'error',
                        define: { 'import.meta.env.VITE_SHOWCASE_MODEL': JSON.stringify('museum') },
                        build: { outDir },
                    });
                let handler,
                    requests = 0;
                const server = await preview({
                    root,
                    build: { outDir },
                    preview: { host: '127.0.0.1', port: 0, proxy: {} },
                    plugins: [
                        {
                            name: 'test-site',
                            configurePreviewServer(s) {
                                s.middlewares.use((req, res, next) => {
                                    if (!req.url.startsWith('/api/native3dgs/')) return next();
                                    requests++;
                                    return handler ? handler(req, res) : res.writeHead(403).end();
                                });
                            },
                        },
                    ],
                });
                const page = await browser.newPage();
                try {
                    const origin = new URL(server.resolvedUrls.local[0]).origin;
                    const checkCount = async (count) =>
                        expect(page.getByTestId('count')).toHaveText(count, { timeout: 18000 });
                    if (!enabled) {
                        await page.route('**/publisher.gspub', (r) =>
                            r.fulfill({ path: path('publisher.gspub') }),
                        );
                        await page.goto(origin);
                        const download = page.waitForEvent('download');
                        await page.getByText('导出设备请求').click();
                        await (await download).saveAs(path('browser.gsreq'));
                        await page.reload();
                        page.on('dialog', (dialog) => dialog.accept());
                        const key = page.locator('input[accept=".gspub"]');
                        const summary = page.locator('summary').filter({ hasText: '发布公钥' });
                        await expect(key).toBeEnabled();
                        await summary.click();
                        await key.setInputFiles(path('publisher.gspub'));
                        await expect(summary).toContainText('1');
                        await key.setInputFiles(join(fixture, 'second.gspub'));
                        await expect(summary).toContainText('2');
                        await key.setInputFiles(path('publisher.gspub'));
                        await expect(page.getByText(/公钥已存在/)).toBeVisible();
                        await page.reload();
                        await expect(summary).toContainText('2');
                        await page.unroute('**/publisher.gspub');
                    }
                    for (const [ext, count] of [
                        ['espz', /786,?233/],
                        ['eply', /1,?179,?648/],
                    ]) {
                        const model = 'model.' + ext;
                        copyFileSync(join(fixture, 'test.' + ext), path(model));
                        const license = path(enabled ? 'model.gslic' : ext + '.gslic');
                        if (enabled) rmSync(license, { force: true });
                        issue(path(model), path(enabled ? 'site.gsreq' : 'browser.gsreq'), license);
                        if (enabled) {
                            const options = { directory, passphrase, origin, id: 'museum', model };
                            const endpoint = origin + '/api/native3dgs/showcase/museum';
                            const post = (url, source = origin) =>
                                fetch(url, {
                                    method: 'POST',
                                    headers: {
                                        origin: source,
                                        'X-Native3DGS': '1',
                                        'Content-Type': 'application/octet-stream',
                                    },
                                    body: readFileSync(path('site.gsreq')).subarray(24),
                                });
                            handler = await showcaseHandler(options);
                            assert.equal((await post(endpoint)).status, 403);
                            handler = await showcaseHandler({ ...options, authorize: () => true });
                            assert.equal((await post(endpoint, 'https://invalid.example')).status, 403);
                            assert.equal((await post(endpoint + 'x')).status, 403);
                            const original = readFileSync(license);
                            const broken = Buffer.from(original);
                            broken[400] ^= 1;
                            writeFileSync(license, broken);
                            assert.equal((await post(endpoint)).status, 403);
                            writeFileSync(license, original);
                            const serve = handler;
                            const captured = [];
                            let corrupt = false;
                            handler = (req, res) => {
                                const write = res.write.bind(res);
                                res.write = (chunk, ...args) => {
                                    const copy = Buffer.from(chunk);
                                    if (corrupt && copy.length > 280) copy[copy.length - 1] ^= 1;
                                    if (!corrupt) captured.push(copy);
                                    return write(copy, ...args);
                                };
                                return serve(req, res);
                            };
                            const response = page.waitForResponse(endpoint, { timeout: 10000 });
                            await page.goto(origin);
                            const result = await response;
                            assert.equal(result.status(), 200);
                            assert.match(result.headers()['cache-control'], /no-store/);
                            await checkCount(count);
                            await expect(page.locator('dd[role=status]')).toHaveText('可以浏览');
                            const data = Buffer.concat(captured);
                            assert.equal(data.subarray(0, 8).toString(), 'GSVIEW01');
                            assert(!data.includes(original));
                            assert(!data.includes(original.subarray(104, 360)));
                            assert(!data.includes(readFileSync(path(model)).subarray(0, 80)));
                            assert.equal(await page.locator('.authorization').count(), 0);
                            if (ext === 'espz') {
                                corrupt = true;
                                await page.reload();
                                await expect(page.getByRole('alert')).toBeVisible({ timeout: 10000 });
                                await checkCount(/^0$/);
                                handler = (_, res) =>
                                    res
                                        .writeHead(200, { 'Content-Type': 'application/octet-stream' })
                                        .end(data);
                                await page.reload();
                                await expect(page.getByRole('alert')).toBeVisible({ timeout: 10000 });
                                await checkCount(/^0$/);
                                handler = (_, res) =>
                                    res
                                        .writeHead(200, { 'Content-Type': 'application/octet-stream' })
                                        .flushHeaders();
                                await page.reload();
                                await page.getByText('取消加载', { exact: true }).click({ timeout: 8000 });
                                await checkCount(/^0$/);
                            }
                        } else {
                            const input = page.locator('input[accept=".gslic"]');
                            await expect(input).toBeEnabled();
                            const folder = mkdtempSync(path('local-'));
                            copyFileSync(path(model), join(folder, model));
                            const selected = ext === 'eply' ? 'model.gslic' : model + '.gslic';
                            if (ext === 'eply') {
                                const corrupt = readFileSync(license);
                                corrupt[420] ^= 1;
                                writeFileSync(join(folder, model + '.gslic'), corrupt);
                            }
                            copyFileSync(license, join(folder, selected));
                            await page.locator('input[webkitdirectory]').setInputFiles(folder);
                            await expect(page.getByText('已自动匹配 ' + selected)).toBeVisible();
                            await checkCount(count);
                            await page.reload();
                            await expect(input).toBeEnabled();
                            await page.locator('input[accept^=".ply"]').setInputFiles(path(model));
                            await expect(page.getByText(/未找到有效许可/)).toBeVisible();
                            await input.setInputFiles(license);
                            await expect(page.getByText(/已验证/)).toBeVisible();
                            await checkCount(count);
                            await expect(page.locator('dd[role=status]')).toHaveText('可以浏览');
                            assert.equal(requests, 0);
                        }
                        console.log(framework, enabled ? 'showcase' : 'local', ext, 'passed');
                    }
                    await page.getByText('关闭模型', { exact: true }).click();
                    await checkCount(/^0$/);
                    if (!enabled) {
                        const summary = page.locator('summary').filter({ hasText: '发布公钥' });
                        await summary.click();
                        await page.getByText('移除公钥', { exact: true }).first().click();
                        await expect(summary).toContainText('1');
                    }
                } catch (error) {
                    console.error((await page.locator('body').innerText()).slice(0, 600));
                    throw error;
                } finally {
                    await page.close();
                    await server.close();
                }
            }
        } finally {
            rmSync(directory, { recursive: true, force: true });
        }
    }
} finally {
    await browser.close();
}
