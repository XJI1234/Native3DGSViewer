// Node-only reference endpoint. Keep its private directory outside the site and repository.
import {
  createCipheriv,
  createDecipheriv,
  createHash,
  createPrivateKey,
  createPublicKey,
  generateKeyPairSync,
  privateDecrypt,
  publicEncrypt,
  randomBytes,
  verify,
} from "node:crypto";
import { createServer } from "node:http";
import { open, readFile, writeFile, realpath } from "node:fs/promises";
import { join, resolve, relative, isAbsolute } from "node:path";
import { fileURLToPath } from "node:url";
import { pipeline } from "node:stream/promises";
const block = 4194304;
const sha = (bytes) => createHash("sha256").update(bytes).digest();
function check(ok) {
  if (!ok) throw Error("Showcase request denied");
}
function verifySigned(spki, id, domain, body, signature) {
  const message = Buffer.concat([Buffer.from(domain), body]);
  check(
    sha(spki).subarray(0, 16).equals(id) &&
      verify(
        "sha256",
        message,
        { key: spki, format: "der", type: "spki", dsaEncoding: "ieee-p1363" },
        signature,
      ),
  );
  return sha(message);
}
async function read(file, length) {
  const bytes = Buffer.alloc(length);
  for (let at = 0; at < length;) {
    const { bytesRead } = await file.read(bytes, at, length - at);
    check(bytesRead > 0);
    at += bytesRead;
  }
  return bytes;
}
async function* streamModel(directory, model, recipient, privateKey) {
  const file = await open(join(directory, model), "r");
  let dek, session;
  try {
    const trust = await readFile(join(directory, "publisher.gspub"));
    const license = await readFile(join(directory, "model.gslic"));
    check(
      trust.length === 182 &&
        license.length === 424 &&
        license.subarray(0, 8).toString() === "GSLIC001",
    );
    verifySigned(
      trust.subarray(91),
      license.subarray(8, 24),
      "GS-LICENSE-v1",
      license.subarray(0, 360),
      license.subarray(360),
    );
    check(
      sha(
        createPublicKey(privateKey).export({ format: "der", type: "spki" }),
      ).equals(license.subarray(72, 104)),
    );
    const h = await read(file, 80);
    const length = Number(h.readBigUInt64LE(16)),
      count = h.readUInt32LE(24);
    check(
      h.subarray(0, 8).toString() === "GSENC001" &&
        h.readUInt16LE(8) === 1 &&
        [1, 2].includes(h[10]) &&
        h[11] === 1 &&
        h.readUInt32LE(12) === block &&
        length > 0 &&
        length <= 0x7fffffff &&
        count === Math.ceil(length / block) &&
        (await file.stat()).size === length + 144 + count * 48 &&
        !h.subarray(68).some(Boolean),
    );
    const table = await read(file, count * 32);
    const digest = verifySigned(
      trust.subarray(0, 91),
      h.subarray(44, 60),
      "GS-MODEL-v1",
      Buffer.concat([h, table]),
      await read(file, 64),
    );
    check(digest.equals(license.subarray(40, 72)));
    dek = privateDecrypt(
      { key: privateKey, oaepHash: "sha256" },
      license.subarray(104, 360),
    );
    check(dek.length === 32);
    session = randomBytes(32);
    const header = Buffer.concat([
      Buffer.from("GSVIEW01"),
      h.subarray(16, 24),
      randomBytes(8),
    ]);
    yield Buffer.concat([
      header,
      publicEncrypt({ key: recipient, oaepHash: "sha256" }, session),
    ]);
    for (let i = 0; i < count; i++) {
      const size = Math.min(block, length - i * block),
        bytes = await read(file, size + 16);
      check(sha(bytes).equals(table.subarray(i * 32, i * 32 + 32)));
      const suffix = Buffer.alloc(8);
      suffix.writeUInt32LE(i);
      suffix.writeUInt32LE(size, 4);
      const index = suffix.subarray(0, 4);
      const decoder = createDecipheriv(
        "aes-256-gcm",
        dek,
        Buffer.concat([h.subarray(60, 68), index]),
      );
      decoder.setAAD(Buffer.concat([Buffer.from("GS-BLOCK-v1"), h, suffix]));
      decoder.setAuthTag(bytes.subarray(size));
      const plain = decoder.update(bytes.subarray(0, size));
      let encrypted;
      try {
        decoder.final();
        const encoder = createCipheriv(
          "aes-256-gcm",
          session,
          Buffer.concat([header.subarray(16), index]),
        );
        encoder.setAAD(Buffer.concat([header, suffix]));
        encrypted = Buffer.concat([
          encoder.update(plain),
          encoder.final(),
          encoder.getAuthTag(),
        ]);
      } finally {
        plain.fill(0);
      }
      yield encrypted;
    }
  } finally {
    dek?.fill(0);
    session?.fill(0);
    await file.close();
  }
}
// The embedding site supplies its own authorization policy. Default deny.
export async function showcaseHandler({
  directory,
  passphrase,
  origin,
  id,
  model,
  authorize = () => false,
}) {
  check(
    typeof id === "string" &&
      /^[a-zA-Z0-9_-]{1,64}$/.test(id) &&
      /^model\.e(ply|spz)$/.test(model),
  );
  const url = new URL(origin);
  check(
    url.origin === origin &&
      (url.protocol === "https:" ||
        ["127.0.0.1", "localhost"].includes(url.hostname)),
  );
  const privateKey = createPrivateKey({
    key: await readFile(join(directory, "site.pem")),
    passphrase,
  });
  let active = 0;
  return async (req, res) => {
    res.setHeader("Cache-Control", "private, no-store");
    res.setHeader("Cross-Origin-Resource-Policy", "same-origin");
    res.setHeader("X-Content-Type-Options", "nosniff");
    if (active >= 4) {
      res.writeHead(429).end();
      return;
    }
    active++;
    try {
      check(
        req.method === "POST" &&
          req.url === `/api/native3dgs/showcase/${id}` &&
          req.headers.origin === origin &&
          req.headers["x-native3dgs"] === "1" &&
          req.headers["content-type"] === "application/octet-stream" &&
          req.headers["content-length"] === "294" &&
          (await authorize(req, id)) === true,
      );
      const chunks = [];
      let size = 0;
      for await (const part of req) {
        size += part.length;
        check(size <= 294);
        chunks.push(part);
      }
      const spki = Buffer.concat(chunks);
      const recipient = createPublicKey({
        key: spki,
        type: "spki",
        format: "der",
      });
      check(
        recipient.asymmetricKeyType === "rsa" &&
          recipient.asymmetricKeyDetails.modulusLength === 2048 &&
          recipient.asymmetricKeyDetails.publicExponent === 65537n &&
          recipient.export({ type: "spki", format: "der" }).equals(spki),
      );
      const stream = streamModel(directory, model, recipient, privateKey);
      const first = await stream.next();
      try {
        res.setHeader("Content-Type", "application/octet-stream");
        res.write(first.value);
        await pipeline(stream, res);
      } finally {
        await stream.return();
      }
    } catch {
      if (!res.headersSent) res.writeHead(403).end();
      else res.destroy();
    } finally {
      active--;
    }
  };
}
if (
  process.argv[1] &&
  resolve(process.argv[1]) === fileURLToPath(import.meta.url)
) {
  const directory = await realpath(process.env.GS_PRIVATE_DIR);
  const rel = relative(
    await realpath(fileURLToPath(new URL("..", import.meta.url))),
    directory,
  );
  check(isAbsolute(rel) || rel.startsWith("..\\") || rel.startsWith("../"));
  const passphrase = process.env.GS_KEY_PASSWORD;
  check(passphrase?.length >= 16);
  if (process.argv[2] === "init") {
    const pair = generateKeyPairSync("rsa", { modulusLength: 2048 });
    await writeFile(
      join(directory, "site.pem"),
      pair.privateKey.export({
        type: "pkcs8",
        format: "pem",
        cipher: "aes-256-cbc",
        passphrase,
      }),
      { flag: "wx", mode: 0o600 },
    );
    await writeFile(
      join(directory, "site.gsreq"),
      Buffer.concat([
        Buffer.from("GSREQ001"),
        randomBytes(16),
        pair.publicKey.export({ type: "spki", format: "der" }),
      ]),
      { flag: "wx" },
    );
  } else {
    check(
      process.argv[2] === "serve" && process.env.GS_PUBLIC_SHOWCASE === "1",
    );
    const handler = await showcaseHandler({
      directory,
      passphrase,
      origin: process.env.GS_SITE_ORIGIN,
      id: process.env.VITE_SHOWCASE_MODEL,
      model: process.env.GS_MODEL_FILE,
      authorize: () => true,
    });
    createServer({ requestTimeout: 15000 }, handler).listen(8791, "127.0.0.1");
  }
}
