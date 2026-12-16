# Spec: sdk-package

2026-10-04. Implementation authorized by the user; provider specification for ForWeb/sdk-package.

## Objective and boundaries
ESM/types, external optional peers, self-hosted WASM/Worker, notices and installed consumers. Depends on published libraries. Existing native provider contracts remain unchanged.

## Public contract

Rebundled consumers explicitly host assets and set both `assets.baseUrl` (decoder.mjs/wasm) and `assets.workerUrl` (decoder.worker.js). Library-relative Vite worker URLs are not a portable rebundling contract. Worker override supports same-origin CSP deployment without blob workers. Build ships a stable worker filename and license/asset hashes; independently installed production consumer must decode successfully.
System semantic constraints are defined in [system design](system-technical-design.md). TypeScript signatures live in the owning src module and are exported through index.ts; API changes update this provider document first. Expected errors use Result with stable codes; no null/string error substitutes. Scene data is opaque and renderer layout is private. Cloud integration is independently optional.

## Structure and style
ForWeb/src/index.ts and react.ts/vue.ts, package.json/vite.config.ts, tools/package-notices.mjs and sdk-consumer.mjs own this capability; no placeholder src/sdk-package module exists. C++ under native uses C++20, four spaces and snake_case; TS uses strict settings, four spaces, PascalCase types and camelCase functions. Example: `function dispose(): Promise<void>` is idempotent and never blocks the UI synchronously.

## Commands
From ForWeb: `pnpm run typecheck`; `pnpm run test:unit`; `pnpm run test:contracts`; `pnpm run test:gpu`; `pnpm run build`; `pnpm run test:sdk`. Native decoder: `pnpm run build:wasm`. Tests requiring hardware must not pass on a missing adapter.

## Verification and success criteria
Required cases: tarball without source links, SSR import, asset subpath, license completeness. Actual output/state must match the contract, not merely method invocation. Evidence records commands, versions, model/shader hashes and skipped devices. Performance runs are separate from unit tests.

## Boundaries
Always: validate inputs and resource arithmetic, preserve ownership/identity, test failures, pin dependencies. Review new scope/public semantics before changing them; routine authorized fixes proceed. Never: silently drop points/SH, bypass failing tests, copy unlicensed code, publish model files or credentials.


## Release artifact provenance

The current Web preview attached to native v0.2.2 is named
`Native3DGS-SDK-0.2.2-Web-WebGPU-preview.4.zip`, with package version
`0.3.0` and internal tarball `native3dgs-web-0.3.0.tgz`.
The matching standalone source templates are
`Native3DGS-Template-0.2.2-Web-React-preview.4.zip` and
`Native3DGS-Template-0.2.2-Web-Vue-preview.4.zip`.
Packaging requires committed source and a matching build inventory. Internal
MANIFEST.json identifies actual SDK/template commits, dependencies and per-file
SHA-256. Template vendor tarballs must exactly match the SDK archive tarball.
No independent hash assets are published. Replacement removes only superseded
Web SDK/template assets and their old sidecars; native platform assets and the
v0.2.2 tag remain. Archives include licenses/guides, exclude models/Spark and
node_modules, and do not merge the PR or publish to npm.

preview.3 defaults are decoder auto/4 (with single-thread fallback) and adaptive
sorting. Existing method signatures remain; omitted sorting changes behavior.
The migration guide must document strict/single opt-outs, threaded assets,
COOP/COEP/MIME, initialization-only options and measurement attribution.
Installed SDK and independent template consumers must test real WASM, both
frameworks, resource cleanup and the default behavior before publication.

preview.4 adds bounded SPZ v4 decode with budget-scaled batches and optional allocation diagnostics. Recursive asset replacement and full-quality/low-budget browser cases are required; see SDK-migration-preview4.md.
## 0.3.0 protected Blob sources

The root entry exports createModelDevice(), getOrCreateModelDevice() and verifyModelLicense(protection). The first creates an ephemeral pair. The second returns Promise<Result<ModelDevice>> and stores a non-extractable private key, request and fingerprint in origin-scoped IndexedDB on explicit enrollment. verifyModelLicense returns Promise<Result<void>> for the publisher and device check. open({ kind: 'blob', blob, protection }) rechecks the license, version and authenticated bytes in the worker. Only the engine owns decoding and upload. Credentials must stay out of snapshots, logs, URLs and framework reactive state. Templates deploy publisher.gspub separately from the SDK assets and use the installed package entry points.
## 0.3.0 展示平台接入

`engine.open({kind:'showcase', modelId})` 仅访问当前源的 `/api/native3dgs/showcase/{modelId}`，使用现有 LoadOperation、取消与 Result。模板通过 VITE_SHOWCASE_MODEL 显式启用。请求体为新生成的 RSA-2048 SPKI。接口核对站点访问策略、服务器许可证与原始模型，在内存中按块重新加密。响应前 24 字节为 GSVIEW01、原长 LE64、随机前缀 8。其后为 RSA-OAEP-SHA256 封装的会话 AES-256 密钥 256 字节和分块 GCM 密文。每块至多 4 MiB，附 16 字节标签。nonce 为前缀与 LE32 序号，AAD 为头部、LE32 序号、LE32 原块长度。每个响应独立密钥，旧响应不能由新的 SDK 请求私钥解封。浏览器不接收原始许可证或原始 DEK。客户端控制者仍能保留会话内容。

## 多发布者公钥管理

用户显式确认 SHA-256 指纹后，按完整 182 字节 `.gspub` 的摘要保存多份公钥。严格验证两份不同的 P-256 DER SPKI。支持列出、去重和按指纹移除。Windows 按当前用户，Web 按站点，Android 按应用隔离。Windows 与 Web 保留部署公钥作为只读信任来源。授权和模型签名必须来自同一公钥对，移除对后续打开生效，不删除许可证，不中断已加载场景。

### 0.3.1 同目录许可

按完整文件名追加 `.gslic`，再尝试去除最后一层扩展名后追加 `.gslic`。仅检查用户授权的同目录候选及已提供的许可。验证发布者、模型清单、设备和签名。无有效许可时提示手动导入。不得自动信任同目录公钥。Android 使用系统文档树选择和匿名内存文件传输，Web 仅使用用户选择的本地文件或目录。
