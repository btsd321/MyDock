# 打包与发布（ZIP 便携包 / MSI 安装包）

本文是打包产物的契约：产物怎么命名、装到哪里、升级与卸载靠什么、以及为什么打包脚本里
有两处「补丁」。实现入口是 `scripts/package.ps1` 与 `cmake/Package.cmake`。

## 1 产物

| 产物 | 命名 | 说明 |
|---|---|---|
| 便携包 | `my_dock-<version>-win64.zip` | 解压得到一个 `my_dock-<version>-win64/` 目录，直接运行 `my_dock.exe`；不写注册表、不改系统 |
| 安装包 | `my_dock-<version>-win64.msi` | 当前用户安装（per-user），默认 `%LOCALAPPDATA%\my_dock`，安装向导可改目录；开始菜单快捷方式 + 卸载项 |
| 校验和 | `SHA256SUMS.txt` | 与上两个文件同目录，格式 `sha256  文件名` |

产物默认落在仓库根的 `dist/`（`.gitignore` 已忽略）。版本号唯一来源是根
`CMakeLists.txt` 的 `project(VERSION)`，`core::appVersion()` 与产物命名都取自它。

## 2 前置工具

- 构建：与「从源码构建」相同（Visual Studio 2026 / CMake 3.24+ / Ninja / vcpkg）。
  **MSI 需要 CMake 3.27+**（`CPACK_WIX_VERSION` 从 3.27 开始支持；低于它 CPack 会回落
  到 WiX 3 的 candle/light）。`scripts/package.ps1` 在出 MSI 前会检查版本并给出可操作提示。
- MSI：WiX Toolset 4（CPack 的 WIX generator 只是前端，不自带 WiX）：

```powershell
# 需要 .NET SDK 8（winget install --id Microsoft.DotNet.SDK.8）
dotnet tool install --global wix --version 4.0.4
wix extension add --global WixToolset.UI.wixext/4.0.4
```

`scripts/package.ps1` 会检查 `wix --version` 是 4.x、并且 UI 扩展已安装；缺工具时给出
上面的命令而不是让 cpack 报一句看不懂的错。只出 ZIP 时不需要 WiX（`-Format zip`）。

## 3 用法

```powershell
.\scripts\package.ps1                 # Release 构建 + 部署运行库 + ZIP + MSI
.\scripts\package.ps1 -Format zip     # 只出便携包
.\scripts\package.ps1 -SkipBuild      # 已构建过：跳过 build.ps1
.\scripts\package.ps1 -SkipRuntime    # VC 运行库已在产物目录：跳过 pack-runtime.ps1
```

脚本顺序固定：`build → pack-runtime → 整理 build/<preset>/package → cpack`。之所以不
调用 windeployqt：vcpkg 提供的 Qt 不安装 windeployqt（microsoft/vcpkg#43111），运行时
DLL 已经由 vcpkg applocal 与 `cmake/DeployQtPlugins.cmake` 放到产物目录，插件与 VC
运行库由 `pack-runtime.ps1` 补齐。

`build/<preset>/package/` 只放发布需要的文件，白名单：

- `my_dock.exe`、`my_dock_widgets.exe`（宿主必须与 dock 同级，否则小部件无法拉起）；
- 产物目录根下的运行库 DLL（Qt、vcpkg 依赖、VC 运行库），排除只在测试里用的 `Qt6Test.dll`；
- Qt 插件目录 `platforms` / `styles` / `imageformats` / `iconengines` / `tls`；
- `LICENSE` 与 `THIRD_PARTY_NOTICES.md`（MIT 许可要求随分发保留声明）。

测试可执行文件（`tst_*.exe`、`FakeWidgetHost.exe`）一律不进包，脚本会断言。

## 4 MSI 的语义

- **安装范围 perUser**：默认目录 `%LOCALAPPDATA%\my_dock`，不需要管理员；安装向导的
  「目标文件夹」页可以改到任意可写目录。
- **升级**：`UpgradeCode` 固定为 `273E17AB-B73B-404E-94F0-6E29E062A1B5`，`MajorUpgrade`
  + `AllowSameVersionUpgrades`：同版本可重装、新版本覆盖旧版。ProductCode 每次构建由
  CPack 自动生成（不要手写固定 ProductCode，否则两个构建会互相判定为同一产品）。
- **卸载**：开始菜单 `my_dock` 组里有「Uninstall my_dock」，或按 ProductCode 走
  `msiexec /x`；卸载删除程序文件与注册表标记，保留 `%LOCALAPPDATA%\my_dock\my_dock\`
  下的用户配置（dock.json 等），与便携版共用同一份配置。
- **快捷方式**：开始菜单 → `my_dock` 组（程序 + 卸载项），不建桌面快捷方式。

### 4.1 两处关键点

1. **免提权位（Word Count 汇总，PID 15）**：WiX 4 的 `Package/@Scope="perUser"` 会把它
   设为 10（压缩源 2 + 免提权 8），这是纯 per-user 包的标记。`scripts/package.ps1` 在
   cpack 之后**只读断言**这一位存在，缺位直接失败（说明 WiX 版本或模板行为变了，包可能
   被当成「需要提权」处理）。注意 PID：Word Count 是 15，19 是 Security。
2. **自定义安装目录的持久化**：CPack 生成的 `INSTALL_ROOT` 卸载时回退到默认目录，装到
   自定义目录的包卸载后文件会全部残留。`cmake/wix-install-location.wxs` 通过
   `CPACK_WIX_PATCH_FILE` 注入：安装时把最终目录写进
   `HKCU\Software\btsd321\my_dock\InstallLocation`，卸载/修复时 `RegistrySearch` 读回
   并在 `CostFinalize` 前赋给 `INSTALL_ROOT`（命令行显式指定时以命令行为准）。

## 5 已知限制

- **ARP 注册位置**：当前包在「Windows 设置 → 应用」里的卸载项写在
  `HKLM\...\Uninstall`，而程序文件装在当前用户目录。这是 Windows Installer 对
  「不要求提权 + 未在 UI 里发布 ALLUSERS」的包的实际行为；卸载与升级都按记录的安装
  目录工作，单用户机器上无感。若要严格 HKCU 注册，需要自定义 WixUI 对话框发布
  `ALLUSERS=2` + `MSIINSTALLPERUSER=1`，属于后续工作。
- **未签名**：MSI 与 exe 都没有数字签名，首次运行会触发 SmartScreen 提示。签名需要
  代码签名证书，当前不在项目范围内；发布页应保留 SHA256SUMS 供校验。
- **不含 Qt 翻译/调试符号**：产物只带运行所需文件，便于体积控制。

## 6 CI

`.github/workflows/release.yml` 在推送 `v*` 标签（或在 Actions 页手动触发）时：
检出 → 写 `\.env`（vswhere 找 VS、`VCPKG_INSTALLATION_ROOT` 作为 `VCPKG_ROOT`）→
缓存 `build/release/vcpkg_installed` 加速后续 Qt 构建 → `build.ps1 -Preset release` →
`pack-runtime.ps1` → 装 WiX → `package.ps1 -SkipBuild -SkipRuntime` → 上传
`dist/*` 并（仅标签）创建 GitHub Release。首次在 CI 上构建 Qt 需要较长时间；缓存命中
后是分钟级。发布前先在本机跑一遍 `scripts/package.ps1` 并验证 ZIP 可运行、MSI 可
安装/卸载，CI 只负责复现同一流程。
