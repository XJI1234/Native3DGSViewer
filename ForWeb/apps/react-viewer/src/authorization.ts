import {
  inspectPublisher,
  publisherForLicense,
  getOrCreateModelDevice,
  verifyModelLicense,
  type ModelProtection,
} from "@native3dgs/web";

export async function exportRequest(active: () => boolean) {
  const result = await getOrCreateModelDevice();
  if (!result.ok)
    throw Error("无法保存设备身份，请检查 HTTPS 和浏览器存储权限。");
  if (!active()) return;
  const url = URL.createObjectURL(new Blob([result.value.request]));
  const anchor = document.createElement("a");
  anchor.href = url;
  anchor.download = "Native3DGS-Web.gsreq";
  anchor.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
  return Array.from(result.value.fingerprint, (b) =>
    b.toString(16).padStart(2, "0"),
  )
    .join("")
    .toUpperCase();
}
export async function importLicense(
  file: File,
): Promise<{ protection: ModelProtection; localId: string }> {
  if (file.size !== 424) throw Error("许可证文件大小无效。");
  const license = new Uint8Array(await file.arrayBuffer());
  const local = await publisherForLicense(license);
  const publisher = local ?? (await deployedPublisher());
  if (!publisher) throw Error("请先导入此发布者的 .gspub 公钥。");
  const device = await getOrCreateModelDevice();
  if (!device.ok) throw Error("请在原浏览器和原站点导入许可证。");
  const { privateKey, fingerprint } = device.value;
  const protection = {
    privateKey,
    fingerprint,
    publisher,
    license,
  };
  const verified = await verifyModelLicense(protection);
  if (!verified.ok) throw Error("许可证与设备或发布者不匹配。");
  return {
    protection,
    localId: local ? (await inspectPublisher(local)).fingerprint : "",
  };
}

async function deployedPublisher() {
  const url = new URL(
    `${import.meta.env.BASE_URL}publisher.gspub`,
    location.href,
  );
  const response = await fetch(url, {
    mode: "same-origin",
    redirect: "error",
    cache: "no-store",
    signal: AbortSignal.timeout(10000),
  });
  if (!response.ok) return undefined;
  const publisher = new Uint8Array(await response.arrayBuffer());
  if (publisher.length !== 182) return undefined;
  return publisher;
}
