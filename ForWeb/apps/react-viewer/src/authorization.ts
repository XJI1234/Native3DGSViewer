import {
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
export async function importLicense(file: File): Promise<ModelProtection> {
  if (file.size !== 424) throw Error("许可证文件大小无效。");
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
  if (!response.ok) throw Error("站点未部署发布公钥。");
  const publisher = new Uint8Array(await response.arrayBuffer());
  if (publisher.length !== 182) throw Error("站点发布公钥无效。");
  const device = await getOrCreateModelDevice();
  if (!device.ok) throw Error("请在原浏览器和原站点导入许可证。");
  const { privateKey, fingerprint } = device.value;
  const protection = {
    privateKey,
    fingerprint,
    publisher,
    license: new Uint8Array(await file.arrayBuffer()),
  };
  const verified = await verifyModelLicense(protection);
  if (!verified.ok) throw Error("许可证与设备或发布者不匹配。");
  return protection;
}
