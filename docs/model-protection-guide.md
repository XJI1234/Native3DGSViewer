# Native3DGS Model Protector 0.3.1

## 发布与查看

Windows x64 安装包自带 .NET 10 运行时。使用 `pwsh -File packaging/build-protector.ps1` 构建。打开 `Native3DGS.ModelProtector.exe` 初始化并导出 `publisher.gspub`，再选择 PLY 或 SPZ 生成 EPLY 或 ESPZ。图形界面密钥库位于 `%LOCALAPPDATA%\Native3DGS\Publisher`。密钥由当前账户的 DPAPI 保护，复制目录不能保证在另一台机器恢复。保留原件，验证账户和密钥恢复方案后再大规模分发。不要把密钥库交付给客户端。

命令行示例使用同一个密钥库。签发前通过可信渠道核对设备请求及授权对象。

```powershell
$p = '.\Native3DGS.ModelProtector.dll'
$v = "$env:LOCALAPPDATA\Native3DGS\Publisher"
dotnet $p init $v publisher.gspub
dotnet $p encrypt $v model.spz model.espz
dotnet $p verify $v model.espz
dotnet $p issue $v model.espz device.gsreq model.gslic
```

## 一份请求批量授权

选择“签发设备许可证（可多选）”，用 Ctrl 或 Shift 选中多份 `.eply` 和 `.espz`，选择一次 `.gsreq`，确认设备指纹与模型数量，再选保存位置。程序在新建的 `Licenses-时间戳` 子目录生成 `模型名.eply.gslic`、`模型名.espz.gslic` 等独立许可。将许可分别导入对应设备。命令行需要指定尚不存在的输出目录。

```powershell
dotnet $p issue-batch $v device.gsreq .\Licenses hall.eply garden.espz
```

模型必须由当前密钥库加密。输入重名、请求无效、缺少密钥或目标目录已存在时整批失败。每份许可仍只授权对应模型和设备。

首次使用请在模型授权中导入发布者 `.gspub`，通过可信渠道核对 SHA-256 指纹。可管理多个发布者。查看器不会自动信任同目录公钥。

以 `建筑.eply` 为例，优先查找 `建筑.eply.gslic`，再尝试 `建筑.gslic`。ESPZ 同理。同名不同格式请使用完整文件名。验签、设备或模型匹配失败时，手动导入为当前设备和模型签发的 `.gslic`。Windows 直接打开模型即可。Web 请选择文件夹或同时选择一个模型与许可证。Android 请用「打开模型目录」授权访问直接子文件。仅选单个文件时 Web 和 Android 无法扫描旁边的文件。

Android 加密加载要求 Android 11+，明文输入上限 512 MiB，实际可用容量受内存限制。设备 RSA 私钥由 Android Keystore 中的 AES 密钥加密保存，解密时会在应用内存中使用。模型通过匿名 memfd 交给解码器。

Windows 查看器也可从程序目录读取可信 `publisher.gspub`。可运行 `packaging/build-installer.ps1 -PublisherKey <公钥路径>` 随包部署。默认构建不含测试公钥。保护安装目录写权限，避免信任根被替换。在模型授权界面导出设备请求，导入对应模型和设备的许可证。优先使用 TPM，软件密钥为显式兼容选项。

Web SDK 支持本地设备授权和可选自动展示。自动展示由网站同源接口处理，浏览器通过 `engine.open({kind:'showcase',modelId:'museum'})` 加载。两套模板默认关闭。完整配置见 [React](../ForWeb/apps/react-viewer/README.md)、[Vue](../ForWeb/apps/vue-viewer/README.md) 和 [SDK 指南](../ForWeb/docs/SDK-guide.md)。保护原始许可证并不能阻止浏览器所有者读取本地场景。站点应按模型检查访问权限，限制请求速率。

## Windows 与 Web 验证记录（2026-12-16）

Release x64 构建通过。CTest 五组通过后，修正示例要求的 SDK 版本为 0.3，单独重跑 InstalledSDK 通过。`tests/model-protection/roundtrip.ps1 -Tpm -Web` 验证两种格式，场景数组与原件一致，映射只读，拒绝篡改、缺少许可证、截断和替换辅助程序。未在监控的模型目录和重定向临时目录检测到写入。未覆盖系统分页、休眠、崩溃转储或管理员读取进程。0.3.0 的 Android 仅有 Java 互操作检查，未验证真机密钥库。

Windows TPM 测试用 `gs-device check` 交替加载原件与密文，预热一轮后各十轮。下表为加载到 CPU 场景的中位耗时，单位为毫秒。样本小于 256 MiB，未验证大模型首帧性能目标。

| 样本 | 点数 | 原件 | 受保护 |
|---|---:|---:|---:|
| 1.ply | 1,179,648 | 210.5 | 343.4 |
| hornedlizard.spz | 786,233 | 543.6 | 645.8 |

Web SDK 67 项单元和 24 项契约测试通过。模板各 9 项测试通过。运行 `node tools/showcase-test.mjs <roundtrip 输出目录>`，Edge 中两个框架、两种格式、两种授权方式均达到 Ready 和正确点数。测试覆盖默认零展示请求、错误来源和 ID、默认拒绝、许可篡改、响应篡改、旧响应重放、取消及关闭。模板 CPU 预算为 1 GiB，受保护输入超限时不回退到磁盘。

本机 SDK 使用 TypeScript 7.0.2 检查类型，声明文件写入遇到 TS5033，改用本机缓存的 5.9.3 执行 `--emitDeclarationOnly`。两模板消费同一份本地包并通过冻结锁文件构建。正式发布前需在干净检出中复核声明生成与发布清单。
