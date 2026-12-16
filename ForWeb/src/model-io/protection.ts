import type { ModelProtection, Result } from '../splat-types/index';

type Bytes = Uint8Array<ArrayBuffer>;
const ascii = (text: string) => new TextEncoder().encode(text);
const same = (a: Bytes, b: Bytes) => a.length === b.length && a.every((value, i) => b[i] === value);
const sha = async (data: Bytes) => new Uint8Array(await crypto.subtle.digest('SHA-256', data));
function join(...parts: Bytes[]) {
    const result = new Uint8Array(parts.reduce((length, part) => length + part.length, 0));
    let at = 0;
    for (const part of parts) {
        result.set(part, at);
        at += part.length;
    }
    return result;
}
function requireValid(ok: boolean) {
    if (!ok) throw Error('InvalidInput: model authentication failed');
}
export async function createModelDevice() {
    const keys = await crypto.subtle.generateKey(
        { name: 'RSA-OAEP', modulusLength: 2048, publicExponent: new Uint8Array([1, 0, 1]), hash: 'SHA-256' },
        false,
        ['encrypt', 'decrypt'],
    );
    const spki = new Uint8Array(await crypto.subtle.exportKey('spki', keys.publicKey));
    const request = join(ascii('GSREQ001'), crypto.getRandomValues(new Uint8Array(16)), spki);
    return { privateKey: keys.privateKey, request, fingerprint: await sha(spki) };
}
async function verify(spki: Bytes, id: Bytes, domain: string, body: Bytes, signature: Bytes) {
    requireValid(same((await sha(spki)).subarray(0, 16), id));
    const key = await crypto.subtle.importKey('spki', spki, { name: 'ECDSA', namedCurve: 'P-256' }, false, [
        'verify',
    ]);
    const message = join(ascii(domain), body);
    requireValid(await crypto.subtle.verify({ name: 'ECDSA', hash: 'SHA-256' }, key, signature, message));
    return sha(message);
}
// Internal worker-only buffer. Do not create a plaintext Blob or OPFS backing.
export async function protectedInput(
    blob: Blob,
    protection: ModelProtection,
    limit: number,
    progress: (done: number, total: number) => void,
) {
    const { publisher, license } = protection;
    requireValid(publisher.length === 182 && license.length === 424);
    const header = new Uint8Array(await blob.slice(0, 80).arrayBuffer());
    requireValid(
        header.length === 80 &&
            same(header.subarray(0, 8), ascii('GSENC001')) &&
            header[8] === 1 &&
            header[9] === 0 &&
            (header[10] === 1 || header[10] === 2) &&
            header[11] === 1 &&
            header.subarray(68).every((x) => x === 0),
    );
    const view = new DataView(header.buffer);
    const block = view.getUint32(12, true),
        length = Number(view.getBigUint64(16, true)),
        n = view.getUint32(24, true);
    requireValid(
        block === 4194304 &&
            length > 0 &&
            length <= 64 * 2 ** 30 &&
            n === Math.ceil(length / block) &&
            blob.size === 144 + length + 48 * n,
    );
    if (length > limit || length > 0x7fffffff) throw Error('ResourceLimit: protected memory input');
    const start = 144 + n * 32;
    const manifest = new Uint8Array(await blob.slice(0, start).arrayBuffer());
    requireValid(same(header, manifest.subarray(0, 80)));
    const digest = await verify(
        publisher.subarray(0, 91),
        header.subarray(44, 60),
        'GS-MODEL-v1',
        manifest.subarray(0, -64),
        manifest.subarray(-64),
    );
    requireValid(same(license.subarray(40, 72), digest));
    const key = await unlock(protection);
    const data = new Uint8Array(length);
    try {
        for (let i = 0; i < n; i++) {
            const size = Math.min(block, length - i * block);
            const offset = start + i * (block + 16);
            const cipher = new Uint8Array(await blob.slice(offset, offset + size + 16).arrayBuffer());
            requireValid(same(await sha(cipher), manifest.subarray(80 + i * 32, 112 + i * 32)));
            const suffix = new Uint8Array(8);
            const numbers = new DataView(suffix.buffer);
            numbers.setUint32(0, i, true);
            numbers.setUint32(4, size, true);
            const iv = join(header.subarray(60, 68), suffix.subarray(0, 4));
            const additionalData = join(ascii('GS-BLOCK-v1'), header, suffix);
            const bytes = new Uint8Array(
                await crypto.subtle.decrypt(
                    { name: 'AES-GCM', iv, additionalData, tagLength: 128 },
                    key,
                    cipher,
                ),
            );
            try {
                data.set(bytes, i * block);
            } finally {
                bytes.fill(0);
            }
            progress(i * block + size, length);
        }
        requireValid((header[10] === 1) === same(data.subarray(0, 3), ascii('ply')));
        return data;
    } catch (error) {
        data.fill(0);
        throw error;
    }
}

async function unlock(protection: ModelProtection) {
    const { privateKey, publisher, license, fingerprint } = protection;
    requireValid(
        publisher.length === 182 &&
            license.length === 424 &&
            !privateKey.extractable &&
            privateKey.type === 'private' &&
            privateKey.algorithm.name === 'RSA-OAEP' &&
            (privateKey.algorithm as RsaHashedKeyAlgorithm).hash.name === 'SHA-256',
    );
    requireValid(
        same(license.subarray(0, 8), ascii('GSLIC001')) && same(license.subarray(72, 104), fingerprint),
    );
    await verify(
        publisher.subarray(91),
        license.subarray(8, 24),
        'GS-LICENSE-v1',
        license.subarray(0, 360),
        license.subarray(360),
    );
    const raw = new Uint8Array(
        await crypto.subtle.decrypt('RSA-OAEP', privateKey, license.subarray(104, 360)),
    );
    let key: CryptoKey;
    try {
        requireValid(raw.length === 32);
        key = await crypto.subtle.importKey('raw', raw, 'AES-GCM', false, ['decrypt']);
    } finally {
        raw.fill(0);
    }
    return key;
}

export async function verifyModelLicense(protection: ModelProtection): Promise<Result<void>> {
    try {
        await unlock(protection);
        return { ok: true, value: undefined };
    } catch {
        return {
            ok: false,
            error: {
                code: 'InvalidInput',
                stage: 'License',
                diagnostic: 'Invalid license, publisher or device',
            },
        };
    }
}

export type ModelDevice = Awaited<ReturnType<typeof createModelDevice>>;
function identity(db: IDBDatabase, candidate?: ModelDevice): Promise<ModelDevice | undefined> {
    // Read and insert in one transaction so simultaneous tabs use the same private key.
    return new Promise((resolve, reject) => {
        const tx = db.transaction('keys', candidate ? 'readwrite' : 'readonly');
        const store = tx.objectStore('keys');
        const read = store.get('v1');
        read.onsuccess = () => {
            if (!read.result && candidate) store.add(candidate, 'v1');
        };
        tx.oncomplete = () => resolve(read.result ?? candidate);
        tx.onabort = () => reject(tx.error);
    });
}
export async function getOrCreateModelDevice(): Promise<Result<ModelDevice>> {
    try {
        const db = await new Promise<IDBDatabase>((resolve, reject) => {
            const request = indexedDB.open('native3dgs-device', 1);
            request.onupgradeneeded = () => request.result.createObjectStore('keys');
            request.onerror = () => reject(request.error);
            request.onsuccess = () => resolve(request.result);
        });
        try {
            const device = (await identity(db)) ?? (await identity(db, await createModelDevice()));
            if (
                !device ||
                device.privateKey.extractable ||
                device.request.length !== 318 ||
                !same(await sha(device.request.subarray(24)), device.fingerprint)
            )
                throw Error();
            return { ok: true, value: device };
        } finally {
            db.close();
        }
    } catch {
        return {
            ok: false,
            error: {
                code: 'UnsupportedCapability',
                stage: 'Device',
                diagnostic: 'Web Crypto and persistent IndexedDB are required',
            },
        };
    }
}

// A fresh non-extractable recipient key for this one load, never stored in IndexedDB.
export async function showcaseInput(
    modelId: string,
    limit: number,
    progress: (done: number, total: number) => void,
) {
    if (!/^[a-zA-Z0-9_-]{1,64}$/.test(modelId) || !globalThis.isSecureContext)
        throw Error('InvalidInput: showcase origin or ID');
    const device = await createModelDevice();
    const response = await fetch(`/api/native3dgs/showcase/${modelId}`, {
        method: 'POST',
        credentials: 'same-origin',
        mode: 'same-origin',
        redirect: 'error',
        cache: 'no-store',
        referrerPolicy: 'same-origin',
        headers: { 'Content-Type': 'application/octet-stream', 'X-Native3DGS': '1' },
        body: device.request.subarray(24),
    });
    if (!response.ok || !response.body || response.headers.get('Content-Type') !== 'application/octet-stream')
        throw Error('NetworkFailure: showcase unavailable');
    const reader = response.body.getReader();
    let pending: Uint8Array = new Uint8Array();
    const read = async (count: number) => {
        const result = new Uint8Array(count);
        let at = 0;
        while (at < count) {
            if (!pending.length) {
                const chunk = await reader.read();
                if (chunk.done) throw Error('InvalidInput: truncated showcase');
                pending = chunk.value;
            }
            const take = Math.min(count - at, pending.length);
            result.set(pending.subarray(0, take), at);
            pending = pending.subarray(take);
            at += take;
        }
        return result;
    };
    let clear: Bytes | undefined;
    try {
        const header = await read(24);
        requireValid(same(header.subarray(0, 8), ascii('GSVIEW01')));
        const length = Number(new DataView(header.buffer).getBigUint64(8, true));
        if (!length || length > limit || length > 0x7fffffff) throw Error('ResourceLimit: showcase input');
        const raw = new Uint8Array(
            await crypto.subtle.decrypt('RSA-OAEP', device.privateKey, await read(256)),
        );
        let key: CryptoKey;
        try {
            requireValid(raw.length === 32);
            key = await crypto.subtle.importKey('raw', raw, 'AES-GCM', false, ['decrypt']);
        } finally {
            raw.fill(0);
        }
        clear = new Uint8Array(length);
        for (let offset = 0, i = 0; offset < length; i++) {
            const size = Math.min(length - offset, 4194304);
            const suffix = new Uint8Array(8);
            const view = new DataView(suffix.buffer);
            view.setUint32(0, i, true);
            view.setUint32(4, size, true);
            const plain = new Uint8Array(
                await crypto.subtle.decrypt(
                    {
                        name: 'AES-GCM',
                        iv: join(header.subarray(16), suffix.subarray(0, 4)),
                        additionalData: join(header, suffix),
                        tagLength: 128,
                    },
                    key,
                    await read(size + 16),
                ),
            );
            try {
                clear.set(plain, offset);
            } finally {
                plain.fill(0);
            }
            offset += size;
            progress(offset, length);
        }
        requireValid(!pending.length && (await reader.read()).done === true);
        return clear;
    } catch (error) {
        clear?.fill(0);
        throw error;
    } finally {
        await reader.cancel().catch(() => {});
    }
}
