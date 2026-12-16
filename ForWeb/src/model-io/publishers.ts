// Only public verification keys belong here. Device keys remain in IndexedDB.
type Bytes = Uint8Array<ArrayBuffer>;
const prefix = 'native3dgs.publisher.v1.';
const hex = (bytes: Bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
const hash = async (bytes: Bytes) => hex(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes)));
export interface PublisherInfo {
    readonly fingerprint: string;
    readonly licenseId: string;
    readonly modelId: string;
}
export async function inspectPublisher(bytes: Bytes): Promise<PublisherInfo> {
    if (bytes.length !== 182) throw Error('公钥长度无效');
    const data = bytes.slice();
    const check = async (part: Bytes) => {
        if (hex(part.subarray(0, 27)) !== '3059301306072a8648ce3d020106082a8648ce3d03010703420004')
            throw Error('公钥格式无效');
        await crypto.subtle.importKey('spki', part, { name: 'ECDSA', namedCurve: 'P-256' }, false, [
            'verify',
        ]);
        return (await hash(part)).slice(0, 32);
    };
    const modelId = await check(data.subarray(0, 91));
    const licenseId = await check(data.subarray(91));
    if (modelId === licenseId) throw Error('签名公钥必须不同');
    return { fingerprint: await hash(data), modelId, licenseId };
}
async function entries() {
    const keys = [];
    for (let i = 0; i < localStorage.length; i++) {
        const name = localStorage.key(i);
        if (name?.startsWith(prefix)) keys.push(name);
    }
    const entries = [];
    for (const name of keys) {
        const raw = localStorage.getItem(name);
        if (raw?.length !== 244) continue;
        try {
            const bytes = Uint8Array.from(atob(raw), (c) => c.charCodeAt(0));
            const info = await inspectPublisher(bytes);
            if (name === prefix + info.fingerprint) entries.push({ info, bytes });
        } catch {
            /* A damaged record must not prevent access to other publishers. */
        }
    }
    return entries;
}
export async function listPublishers(): Promise<PublisherInfo[]> {
    return (await entries()).map((e) => e.info);
}
export async function importPublisher(bytes: Bytes, confirmed: string) {
    const data = bytes.slice();
    const info = await inspectPublisher(data);
    if (info.fingerprint !== confirmed) throw Error('指纹不匹配');
    if ((await listPublishers()).some((p) => p.modelId === info.modelId || p.licenseId === info.licenseId))
        throw Error('公钥已存在或与现有发布者冲突');
    localStorage.setItem(prefix + confirmed, btoa(String.fromCharCode(...data)));
}
export function removePublisher(fingerprint: string) {
    if (!/^[0-9a-f]{64}$/.test(fingerprint)) throw Error('指纹无效');
    localStorage.removeItem(prefix + fingerprint);
}
export async function publisherForLicense(license: Bytes): Promise<Bytes | undefined> {
    if (license.length !== 424) throw Error('许可证长度无效');
    const id = hex(license.subarray(8, 24));
    return (await entries()).find((e) => e.info.licenseId === id)?.bytes;
}

// A browser File grants access only to explicitly selected files.
export async function modelLicenseCandidates(model: File, files: readonly File[]): Promise<File[]> {
    const path = model.webkitRelativePath || model.name;
    const names = [path + '.gslic', path.replace(/\.e(ply|spz)$/i, '') + '.gslic'];
    const header = new Uint8Array(await model.slice(0, 80).arrayBuffer());
    if (header.length !== 80) return [];
    const n = new DataView(header.buffer).getUint32(24, true);
    if (!n || n > 16384) return [];
    const manifest = new Uint8Array(await model.slice(0, 80 + n * 32).arrayBuffer());
    const data = new Uint8Array(11 + manifest.length);
    data.set(new TextEncoder().encode('GS-MODEL-v1'));
    data.set(manifest, 11);
    const digest = await hash(data);
    const result: File[] = [];
    for (const name of names) {
        for (const f of files) {
            if (f.size !== 424 || (f.webkitRelativePath || f.name) !== name) continue;
            try {
                if (hex(new Uint8Array(await f.slice(40, 72).arrayBuffer())) === digest) result.push(f);
            } catch {
                /* unavailable candidate */
            }
        }
    }
    return result;
}
export function publisherIsStored(fingerprint: string, bytes: Bytes) {
    return localStorage.getItem(prefix + fingerprint) === btoa(String.fromCharCode(...bytes));
}
