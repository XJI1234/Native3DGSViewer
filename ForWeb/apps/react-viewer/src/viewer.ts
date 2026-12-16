import {
  inspectPublisher,
  modelLicenseCandidates,
  publisherIsStored,
  importPublisher,
  listPublishers,
  removePublisher,
} from "@native3dgs/web";
import { exportRequest, importLicense } from "./authorization";
import type {
  ModelProtection,
  EngineError,
  LoadOperation,
  Result,
  Source,
  WebEngine,
} from "@native3dgs/web";

export interface ViewerState {
  name: string;
  candidate: string;
  message: string;
  flipY: boolean;
  mode: "orbit" | "fly";
  capturing: boolean;
  closing: boolean;
  position: string;
  folderModels: string[];
  publishers: string[];
  authorization: string;
  authorizing: boolean;
}
/** Host concerns only. SDK owns loading, rendering, cancellation and recovery. */
export class ViewerSession {
  private state: ViewerState = {
    name: "",
    candidate: "",
    message: "",
    flipY: false,
    mode: "orbit",
    capturing: false,
    closing: false,
    position: "未提供",
    folderModels: [],
    publishers: [],
    authorization: "",
    authorizing: false,
  };
  private listeners = new Set<() => void>();
  private folder: File[] = [];
  private pendingFile?: File;
  private localId = "";
  private protection?: ModelProtection;
  private operation: LoadOperation | undefined;
  private alive = true;
  private epoch = 0;
  private cameraTimer: ReturnType<typeof setInterval>;
  constructor(readonly engine: WebEngine) {
    this.cameraTimer = setInterval(() => {
      const position = engine.camera
        .getPose()
        .position.map((v) => v.toFixed(3))
        .join(", ");
      if (position !== this.state.position) this.publish({ position });
    }, 100);
  }
  getSnapshot = (): ViewerState => this.state;
  subscribe = (listener: () => void): (() => void) => {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  };
  private publish(patch: Partial<ViewerState>): void {
    if (!this.alive) return;
    this.state = { ...this.state, ...patch };
    this.listeners.forEach((listener) => {
      listener();
    });
  }
  private failure(error: EngineError): void {
    if (error.code !== "Cancelled")
      this.publish({
        message: `${error.code} · ${error.stage}: ${error.diagnostic}`,
      });
  }
  private result(result: Result<unknown>): void {
    if (!result.ok) this.failure(result.error);
    else this.publish({ message: "" });
  }
  private async open(source: Source, name: string): Promise<void> {
    if (!this.alive || this.state.closing) return;
    delete this.pendingFile;
    const epoch = ++this.epoch;
    this.publish({ candidate: name, message: "" });
    const operation = this.engine.open(source);
    this.operation = operation;
    const result = await operation.result;
    if (!this.alive || epoch !== this.epoch) return;
    this.operation = undefined;
    this.publish({ candidate: "", ...(result.ok ? { name } : {}) });
    if (
      !result.ok &&
      source.kind === "blob" &&
      source.protection &&
      result.error.code === "InvalidInput"
    ) {
      if (source.blob instanceof File) this.pendingFile = source.blob;
      this.publish({
        message: "请核对发布公钥、模型和设备，并手动导入对应 .gslic 许可证。",
      });
      return;
    }
    this.result(result);
  }
  async refreshPublishers() {
    try {
      this.publish({
        publishers: (await listPublishers()).map((p) => p.fingerprint),
      });
    } catch {
      this.publish({ message: "无法读取站点公钥存储。" });
    }
  }
  async managePublisher(input: File | string) {
    if (!this.alive || this.state.authorizing) return;
    this.publish({ authorizing: true, message: "" });
    try {
      if (typeof input === "string") {
        if (!window.confirm(`移除此公钥？后续打开模型时需重新信任。\n${input}`))
          return;
        removePublisher(input);
        if (this.localId === input) {
          delete this.protection;
          this.localId = "";
        }
        this.publish({ authorization: "已移除发布公钥。" });
      } else {
        if (input.size !== 182) throw Error("请选择有效的 .gspub 公钥。 ");
        const bytes = new Uint8Array(await input.arrayBuffer());
        const { fingerprint } = await inspectPublisher(bytes);
        if (
          !this.alive ||
          !window.confirm(
            `请向发布者核对 SHA-256 指纹，确认信任后导入。\n${fingerprint}`,
          )
        )
          return;
        await importPublisher(bytes, fingerprint);
        this.publish({ authorization: "已导入发布公钥。" });
      }
      await this.refreshPublishers();
    } catch (e) {
      this.publish({
        message: e instanceof Error ? e.message : "公钥操作失败",
      });
    } finally {
      this.publish({ authorizing: false });
    }
  }
  async authorize(file?: File): Promise<void> {
    if (!this.alive || this.state.authorizing) return;
    this.publish({ authorizing: true, message: "" });
    try {
      if (file) {
        const { protection, localId } = await importLicense(file);
        if (!this.alive) return;
        this.localId = localId;
        this.protection = protection;
        const pending = this.pendingFile;
        if (pending) this.openFile(pending);
        this.publish({
          authorization: pending
            ? `已验证 ${file.name}`
            : `已验证 ${file.name}，请打开对应模型。`,
        });
      } else {
        const fingerprint = await exportRequest(() => this.alive);
        if (!fingerprint) return;
        this.publish({
          authorization: `已导出设备请求。SHA-256 ${fingerprint}`,
        });
      }
    } catch (error) {
      this.publish({
        message: error instanceof Error ? error.message : "授权失败",
      });
    } finally {
      this.publish({ authorizing: false });
    }
  }
  openShowcase(id: string): void {
    if (!id) return;
    void this.open({ kind: "showcase", modelId: id }, id);
  }
  setFolder(files: File[]) {
    this.folder = files.filter((f) => /\.(eply|espz|gslic)$/i.test(f.name));
    const models = this.folder.filter((f) => /\.e(ply|spz)$/i.test(f.name));
    this.publish({
      folderModels: models.map((f) => f.webkitRelativePath || f.name),
      message: models.length ? "" : "目录中没有 EPLY 或 ESPZ 模型。",
    });
    if (models.length === 1)
      this.openGroup([
        models[0]!,
        ...this.folder.filter((f) => /\.gslic$/i.test(f.name)),
      ]);
  }
  openFolderModel(path: string) {
    const file = this.folder.find(
      (f) => (f.webkitRelativePath || f.name) === path,
    );
    if (file)
      this.openGroup([
        file,
        ...this.folder.filter((f) => /\.gslic$/i.test(f.name)),
      ]);
  }
  openGroup(files: File[]) {
    if (!files.length) return;
    if (files.length === 1) {
      this.openFile(files[0]!);
      return;
    }
    const models = files.filter((f) => /\.e(ply|spz)$/i.test(f.name));
    if (models.length !== 1) {
      this.publish({ message: "请选择一个加密模型和对应的 .gslic 许可证。" });
      return;
    }
    void this.autoOpen(models[0]!, files);
  }
  private async autoOpen(file: File, files: File[]) {
    delete this.pendingFile;
    const token = ++this.epoch;
    this.operation?.cancel();
    this.operation = undefined;
    this.publish({ candidate: file.name, message: "" });
    try {
      for (const license of await modelLicenseCandidates(file, files)) {
        try {
          const { protection, localId } = await importLicense(license);
          if (!this.alive || token !== this.epoch) return;
          this.localId = localId;
          this.protection = protection;
          this.publish({
            candidate: "",
            authorization: `已自动匹配 ${license.name}`,
          });
          this.openFile(file);
          return;
        } catch {
          /* Try the shorter filename before manual import. */
        }
      }
    } catch {
      /* Prompt for manual import. */
    }
    if (this.alive && token === this.epoch) {
      this.publish({ candidate: "" });
      this.openFile(file);
    }
  }
  openFile(file: File): void {
    if (/\.gspub$/i.test(file.name)) {
      void this.managePublisher(file);
      return;
    }
    if (/\.gslic$/i.test(file.name)) {
      void this.authorize(file);
      return;
    }
    if (/\.e(ply|spz)$/i.test(file.name)) {
      if (
        this.localId &&
        this.protection &&
        !publisherIsStored(this.localId, this.protection.publisher)
      )
        delete this.protection;
      if (!this.protection) {
        this.pendingFile = file;
        this.publish({
          message: "未找到有效许可。请在模型授权中手动导入对应 .gslic 许可证。",
        });
        return;
      }
      void this.open(
        {
          kind: "blob",
          blob: file,
          name: file.name,
          protection: this.protection,
        },
        file.name,
      );
      return;
    }
    if (!/\.(ply|spz)$/i.test(file.name)) {
      this.publish({ message: "请选择 PLY、SPZ、EPLY 或 ESPZ 模型文件。" });
      return;
    }
    void this.open({ kind: "blob", blob: file, name: file.name }, file.name);
  }
  openUrl(text: string): void {
    try {
      const url = new URL(text);
      if (!["https:", "http:"].includes(url.protocol))
        throw Error("请使用 HTTP(S) 模型地址。");
      if (/\.e(ply|spz)$/i.test(url.pathname))
        throw Error("加密文件请从本地打开，在线展示请使用站点展示接口。");
      void this.open(
        { kind: "url", url: url.href },
        decodeURIComponent(url.pathname.split("/").pop() || "远程模型"),
      );
    } catch (error) {
      this.publish({
        message: error instanceof Error ? error.message : String(error),
      });
    }
  }
  cancel(): void {
    if (!this.operation) {
      ++this.epoch;
      this.publish({ candidate: "" });
    }
    delete this.pendingFile;
    this.operation?.cancel();
  }
  flip(): void {
    this.engine.camera.setFlipY(!this.engine.camera.flipY);
    this.engine.requestFrame();
    this.publish({ flipY: this.engine.camera.flipY });
  }
  setMode(mode: "orbit" | "fly"): void {
    this.engine.camera.setMode(mode);
    this.publish({ mode });
  }
  fit(): void {
    this.result(this.engine.fitScene());
  }
  reset(): void {
    this.engine.camera.reset();
    this.engine.requestFrame();
  }
  zoom(steps: number): void {
    this.engine.camera.dolly(steps);
    this.engine.requestFrame();
  }
  async close(): Promise<void> {
    if (!this.alive || this.state.closing) return;
    delete this.pendingFile;
    ++this.epoch;
    this.operation?.cancel();
    this.operation = undefined;
    this.publish({ closing: true, candidate: "", message: "" });
    try {
      await this.engine.closeScene();
      this.publish({ name: "" });
    } catch (error) {
      this.publish({ message: String(error) });
    } finally {
      this.publish({ closing: false });
    }
  }
  async recover(): Promise<void> {
    this.result(await this.engine.recover());
  }
  async capture(): Promise<void> {
    if (!this.alive || this.state.capturing) return;
    this.publish({ capturing: true, message: "" });
    try {
      const result = await this.engine.capture();
      if (!this.alive) return;
      if (!result.ok) {
        this.failure(result.error);
        return;
      }
      const { width, height, rgba } = result.value;
      const canvas = document.createElement("canvas");
      canvas.width = width;
      canvas.height = height;
      const context = canvas.getContext("2d");
      if (!context) throw Error("无法创建截图画布。");
      context.putImageData(
        new ImageData(new Uint8ClampedArray(rgba), width, height),
        0,
        0,
      );
      const blob = await new Promise<Blob>((resolve, reject) =>
        canvas.toBlob(
          (blob) => (blob ? resolve(blob) : reject(Error("PNG 编码失败。"))),
          "image/png",
        ),
      );
      if (!this.alive) return;
      const url = URL.createObjectURL(blob),
        anchor = document.createElement("a");
      anchor.href = url;
      anchor.download = "Native3DGS-view.png";
      anchor.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    } catch (error) {
      this.publish({ message: String(error) });
    } finally {
      this.publish({ capturing: false });
    }
  }
  dispose(): void {
    this.alive = false;
    clearInterval(this.cameraTimer);
    delete this.pendingFile;
    ++this.epoch;
    this.operation?.cancel();
    delete this.protection;
    this.listeners.clear();
  }
}
export const phases: Record<string, string> = {
  Idle: "等待打开",
  Loading: "正在加载",
  Uploading: "正在上传",
  Ready: "可以浏览",
  Suspended: "渲染已暂停",
  Recovering: "正在恢复设备",
  Faulted: "设备异常",
  Stopping: "正在释放",
  Stopped: "已停止",
};
export const number = (value: number): string =>
  new Intl.NumberFormat("zh-CN").format(value);
export const time = (value: number | null | undefined): string =>
  value === null || value === undefined ? "未提供" : `${value.toFixed(2)} ms`;

export function diagnostic(
  initialization: EngineError | null,
  sdk: EngineError | null,
  phase: string,
  hostMessage: string,
): string {
  if (initialization)
    return `${initialization.code}: ${initialization.diagnostic}`;
  if (phase === "Faulted" && sdk) return `${sdk.code}: ${sdk.diagnostic}`;
  if (hostMessage) return hostMessage;
  if (sdk && sdk.code !== "Cancelled") return `${sdk.code}: ${sdk.diagnostic}`;
  return "";
}
export function status(
  phase: string,
  initialized: boolean,
  failed: boolean,
): string {
  if (!initialized && failed) return "初始化失败";
  if (!initialized) return "正在初始化";
  return phases[phase] ?? phase;
}

/** Linear WASM memory / engine estimates, never process RSS. */
export const memory = (bytes: number | undefined): string =>
  bytes === undefined ? "未提供" : `${(bytes / 2 ** 20).toFixed(1)} MiB`;
