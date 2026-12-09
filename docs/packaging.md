# 打包与发布（ZIP 便携包 / MSI 安装包）

本文是打包产物的契约：产物怎么命名、装到哪里、升级与卸载靠什么、以及为什么打包脚本里
有几处补丁与自定义动作。实现入口是 `scripts/package.ps1` 与 `cmake/Package.cmake`。

## 1 产物

| 产物 | 命名 | 说明 |
|---|---|---|
| 便携包 | `my_dock-<version>-win64.zip` | 解压得到一个 `my_dock-<version>-win64/` 目录，直接运行 `my_dock.exe`；不写注册表、不改系统 |
| 安装包 | `my_dock-<version>-win64.msi` | 当前用户安装（per-user），默认 `%LOCALAPPDATA%\my_dock`，安装向导可改目录；开始菜单快捷方式 + 卸载项，可选桌面快捷方式与开机自启动 |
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

## 2.1 代码签名（可选，默认自动）

打包脚本会在配置了证书时自动签名，不需要每次手动跑 signtool。

在 `.env` 里配置（`.env` 不入库，模板见 `.env.example`）：

```dotenv
MYDOCK_SIGN_THUMBPRINT=40FA68969C4BA90D99313E147560F86CFCAA787B
# 可选；留空时自动查找 PATH 与 Windows Kits\10\bin\*\x64\signtool.exe
MYDOCK_SIGNTOOL=
```

行为：

- `build.ps1 -Preset release` 构建成功后签 `my_dock.exe`、`my_dock_widgets.exe`、
  `my_dock_wallpaper.exe`；Debug 构建不签。
- `package.ps1` 在整理 staging 之前再确认三个 exe 已签，**先签 exe 再压 ZIP**；
  ZIP 本身不能签名，解压出来的 exe 才带签名。
- `package.ps1` 在 cpack 生成 MSI、做完 MSI 语义校验后单独签 MSI，再计算
  `SHA256SUMS.txt`。
- `-NoSign` 可完全跳过自动签名（build.ps1 与 package.ps1 都支持）。
- 未配置 `MYDOCK_SIGN_THUMBPRINT` 时只打一条警告并跳过，不阻塞普通开发构建。
- 已由同一张证书签过且校验有效的文件会被跳过，避免 build.ps1 与 package.ps1
  重复访问时间戳服务器；需要强制重签时用 `sign.ps1 -Force`。

单独签名：

```powershell
.\scripts\sign.ps1 -Files .\build\release\my_dock.exe -Force
.\scripts\sign.ps1 -Files .\dist\my_dock-0.2.1-win64.msi
```

`sign.ps1` 使用 SHA-256 摘要和 RFC3161 时间戳，签完立即
`signtool verify /pa /q` 校验，失败会中止脚本。重建 exe/MSI 会覆盖签名，必须重新签。

自签名证书只能让安装了该根证书的电脑信任；公开分发仍需 CA 签发的代码签名证书。
证书私钥与 PFX 密码不得提交到仓库或写进 `.env`；`.env` 只放指纹。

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

- `my_dock.exe`、`my_dock_widgets.exe`、`my_dock_wallpaper.exe`（两个辅助进程都必须与 dock
  同级，否则小部件 / 动态壁纸无法拉起）；
- 产物目录根下的运行库 DLL（Qt、vcpkg 依赖、VC 运行库），排除只在测试里用的 `Qt6Test.dll`；
  其中 FFmpeg 的 `avcodec-*.dll` / `avformat-*.dll` / `avutil-*.dll` / `swresample-*.dll` /
  `swscale-*.dll`（LGPL-2.1+ 动态链接）与 `lz4.dll` 只被壁纸辅助进程加载，脚本按前缀断言
  五个 FFmpeg DLL 都在；`vcpkg.json` 的 ffmpeg 开 `avcodec` / `avformat` / `swscale` /
  `swresample` 四个特性——前三个负责出帧，`swresample` 负责壁纸音轨重采样
  （`src/wallpaper/media/AudioDecoder`）；
  Vulkan 走 volk 运行时加载系统的 `vulkan-1.dll`，volk / VMA / glslang 静态链接进
  `my_dock_wallpaper.exe`，不产生额外 DLL；
- Qt 插件目录 `platforms` / `styles` / `imageformats` / `iconengines` / `tls`；
  其中 `platforms/qwindowsdcomp.dll` 是本仓库自编译的平台插件（vcpkg overlay port
  `overlay_ports/mydock-qwindows-dcomp`，官方 qtbase 6.11.2 源码 + patch），dock 默认加载它，
  包里**不再带** stock `qwindows.dll`：脚本把它列为必需文件，缺它直接打包失败（宁可打不出来，
  也不要打出一个「能装但起不来」的包）
- `LICENSE` 与 `THIRD_PARTY_NOTICES.md`（MIT 许可要求随分发保留声明）。

测试可执行文件（`tst_*.exe`、`FakeWidgetHost.exe`）一律不进包，脚本会断言。卸载自定义动作
`my_dock_uninstall.dll` 输出在 `build/<preset>/installer/`，只嵌进 MSI 的 Binary 表，不进安装
目录与 ZIP；运行时目录里出现它同样直接失败，运行时目录里的 exe 必须恰好是上面三个。
ZIP 校验同样检查三个 exe 与五个 FFmpeg DLL。

三个 exe 都嵌入了应用图标与版本信息：构建时 `scripts/make-app-icon.ps1` 从
`assets/icons/app/app-launcher.png` 生成 16/24/32/48/64/256 六个条目的 ICO
（`build/<preset>/generated/my_dock/app.ico`，不入库），经 `cmake/AppResource.rc.in` 编进 exe；
MSI 的产品图标复用同一份 ICO。构建需要 PowerShell 7（`pwsh`），CMake 配置时找不到会直接报错。

## 4 MSI 的语义

- **安装范围 perUser**：默认目录 `%LOCALAPPDATA%\my_dock`，不需要管理员；安装向导的
  「目标文件夹」页可以改到任意可写目录。
- **升级**：`UpgradeCode` 固定为 `273E17AB-B73B-404E-94F0-6E29E062A1B5`，`MajorUpgrade`
  + `AllowSameVersionUpgrades`：同版本可重装、新版本覆盖旧版。ProductCode 每次构建由
  CPack 自动生成（不要手写固定 ProductCode，否则两个构建会互相判定为同一产品）。
- **快捷方式**：开始菜单 → `my_dock` 组（程序 + 卸载项），以及可选的桌面快捷方式。两者都
  指向 `my_dock.exe`，图标取 exe 嵌入的图标。
- **卸载**：开始菜单「Uninstall my_dock」、「设置 → 应用」或 `msiexec /x <ProductCode>`；
  清理范围见 4.3。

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

### 4.2 安装选项页与开机自启动

`cmake/wix-installer-options.wxs.in`（`CPACK_WIX_EXTRA_SOURCES`）定义了 `MyDockUI_InstallDir`：
沿用 WixUI_InstallDir 的流程，在「目标文件夹」页与「准备安装」页之间插入「安装选项」页
（`MyDockOptionsDlg`），两个复选框：

| 复选框 | 属性 | 默认 | 对应组件 |
|---|---|---|---|
| 创建桌面快捷方式 | `MYDOCK_DESKTOP_SHORTCUT` | 勾选 | `MyDockDesktopShortcut` |
| 开机自启动 | `MYDOCK_AUTOSTART` | 不勾；HKCU Run 值 `my_dock` 已存在时为勾 | `MyDockAutoStartOn` / `MyDockAutoStartOff` |

自启动复选框的初值来自 `RegistrySearch`：升级或重装时 Run 值还在，复选框保持勾选。
静默安装用命令行属性控制：`MYDOCK_DESKTOP_SHORTCUT=""` 不建桌面快捷方式，
`MYDOCK_AUTOSTART=1` 打开自启动。

勾选结果写进注册表（全部在 HKCU）：

- 勾选：Run 值 `my_dock="<安装目录>\my_dock.exe"`（带引号）与
  `Software\btsd321\my_dock\InstallerAutoStart=1`。该组件是 Permanent：卸载时 MSI 不删
  Run 值，由卸载自定义动作判断归属后再删（见 4.3）；
- 不勾：`InstallerAutoStart=0`。

**采纳流程**：dock 的真实设置是 `dock.json` 的 `settings.autoStart`，启动时
`syncAutoStart()` 按它对账 Run 值。`main.cpp` 在对账之前调用
`DockWindow::adoptInstallerOptions()`（`src/win/system/InstallerOptions.*`）：

1. 读 `InstallerAutoStart`，没有该值时什么都不做；
2. 配置读失败（`DockModel::loadFailed()`）时既不采纳也不删值，留给下次成功加载；
3. 否则把值写进 `settings.autoStart` 并落盘，落盘成功后删除 `InstallerAutoStart`；
   落盘失败时保留该值，下次启动再采纳；
4. 值类型不是 REG_DWORD 时直接删除，配置不变。

之后的对账按采纳后的设置写或删 Run 值。用户之后在「Dock 设置」里改的开关不会被安装器的
值覆盖，因为一次性值已经删除。

### 4.3 卸载清理

卸载自定义动作在 `src/installer/`（`my_dock_uninstall.dll`，只链接 Win32 与 msi.lib，CRT
静态链接）。条件都是 `REMOVE~="ALL" AND NOT UPGRADINGPRODUCTCODE`：只在真正卸载时运行，
升级时旧版本的卸载阶段不清理。

1. **`MyDockUninstallPrompt`（立即阶段，`InstallInitialize` 之前）**：`UILevel >= 3` 时
   （完整界面，以及从「设置 → 应用」卸载时的基本界面）弹「是 / 否」询问框，默认「否」：
   「是否同时删除 my_dock 的用户数据（dock 配置、启动台、小部件数据；便携版也共用这份
   数据）？」。静默卸载（`/qn`）一律保留数据。结果与 `INSTALL_ROOT` 经 CustomActionData
   交给 commit 阶段的清理动作。
2. **`MyDockUninstallCleanup`（commit 阶段、以当前用户身份运行）**：
   这是一个 commit 自定义动作：在 `InstallExecuteSequence` 里排在 `InstallInitialize` 之后、
   `InstallFinalize` 之前（MSI 的 ICE77 要求），实际由 Windows Installer 在 `InstallFinalize`
   成功、安装事务提交之后才执行（[Commit Custom Actions](https://learn.microsoft.com/windows/win32/msi/commit-custom-actions)）。
   因此用户在进度页取消、或后续标准动作失败触发回滚时，下面这些删除一条都不会发生，
   程序文件回滚回来时配置与 Run 值仍然在。
   - Run 值 `my_dock`：只有命令行指向 `<安装目录>\my_dock.exe`（不区分大小写、去引号比较）
     时才删除；指向便携版或其他目录时保留；
   - `DesktopIconsHiddenByDock` 标记存在时，先恢复桌面图标显示；
   - 删除整个 `HKCU\Software\btsd321\my_dock` 子树（含 `Components` 子键），父键
     `Software\btsd321` 为空时一并删除。此时 MSI 自己的文件与注册表值已经删完，组件登记
     在 Windows Installer 自己的存储里，不受影响；
   - 用户选「是」时删除 `%LOCALAPPDATA%\my_dock\my_dock\`：路径由
     `SHGetKnownFolderPath(FOLDERID_LocalAppData)` 推出，不可信时为空串、直接放弃删除；
     路径只有这一个来源，所以不再拿同一个推导结果做「二次校验」（那样比较必然为真）。
     真正独立的把关在文件系统层：目标必须是普通目录（不是文件、不是重解析点），递归删除
     不进入目录型重解析点（只删链接本身）；
   - 安装目录与 `%LOCALAPPDATA%\my_dock` 为空时删除，非空时保留。

所有失败只写 MSI 日志（`msiexec /x ... /l*v log.txt` 里以 `my_dock uninstall:` 开头），
动作始终返回成功，清理失败不会让安装会话失败或触发回滚；动作开头还会检查
`MsiGetMode(MSIRUNMODE_ROLLBACK)`，万一它被当作回滚动作执行就整体跳过、什么都不删。
没有用 `util:RemoveFolderEx`（WiX v4 有回归，wixtoolset/issues#8199）。

| 位置 | 卸载后 |
|---|---|
| 安装目录里的程序文件、开始菜单 / 桌面快捷方式 | 删除（MSI） |
| `HKCU\...\CurrentVersion\Run` 的 `my_dock` | 指向本安装目录时删除，否则保留 |
| `HKCU\Software\btsd321\my_dock` | 整棵删除 |
| `%LOCALAPPDATA%\my_dock\my_dock\`（dock.json、launchpad-items.json、widgets.json、widget-data\ 等） | 询问框选「是」才删除；默认与静默卸载保留 |
| 安装目录、`%LOCALAPPDATA%\my_dock` | 为空时删除 |

## 5 已知限制

- **ARP 注册位置**：当前包在「Windows 设置 → 应用」里的卸载项写在
  `HKLM\...\Uninstall`，而程序文件装在当前用户目录。这是 Windows Installer 对
  「不要求提权 + 未在 UI 里发布 ALLUSERS」的包的实际行为；卸载与升级都按记录的安装
  目录工作，单用户机器上无感。若要严格 HKCU 注册，需要在安装界面发布
  `ALLUSERS=2` + `MSIINSTALLPERUSER=1`，当前没有这样做。
- **未签名**：MSI 与 exe 都没有数字签名，首次运行会触发 SmartScreen 提示。签名需要
  代码签名证书，当前不在项目范围内；发布页应保留 SHA256SUMS 供校验。
- **不含 Qt 翻译/调试符号**：产物只带运行所需文件，便于体积控制。
- **自启动依赖首次启动采纳**：安装向导勾了自启动但装完从未运行 dock 时，`dock.json` 里还是
  旧值；下次登录时 Run 值会拉起 dock，dock 启动时先采纳再对账，结果一致。
- **桌面图标恢复依赖资源管理器**：卸载时资源管理器没有运行（或桌面视图拿不到）时恢复失败，
  只记日志；用户可在桌面右键「查看 → 显示桌面图标」手动恢复。
- **关闭回滚时卸载清理整体跳过**：清理是 commit 自定义动作，Windows Installer 只在
  `InstallFinalize` 成功之后执行它。用 `msiexec /x ... DISABLEROLLBACK=1`（或组策略关闭回滚）
  时 rollback / commit 动作都不执行，Run 值、`HKCU\Software\btsd321\my_dock` 与用户数据都会
  留在原处，只能手工清理。默认卸载不受影响。
- **清理中途被打断会留下部分残留**：动作逐项删除，某一项失败（文件被占用，例如 dock 或
  壁纸辅助进程还在运行）只写日志、其余项继续；如果进程在删除途中被结束，已完成的部分不会
  恢复（提交之后没有回滚），残余需要手工清理。这与「用户数据只在询问框选『是』时删除」是
  两件事：没选「是」时数据不碰。
- **安装选项页只有 x64 界面**：CPack 固定以 `-arch x64` 调用 `wix build`，wxs 只定义了
  `MyDockUI_InstallDir_X64`。
- **询问框文案只有中文**：`MsiProcessMessage` 的文本写在 DLL 里，不随 MSI 语言切换。
- **`wix msi validate` 的已知告警**：ICE91（per-user 目录，纯 per-user 包的预期结果）、ICE61、
  ICE90，以及开始菜单 / 桌面快捷方式与 Run 值引用 `my_dock.exe` 所在组件产生的 ICE69
  （同一 Feature 内，无害）。

## 6 CI

两个工作流分工：`deps-cache.yml` 预热依赖，`release.yml` 只在推 `v*` 标签时发布。

`.github/workflows/release.yml` **只在推送 `v*` 标签时**触发（没有 `workflow_dispatch`：
需要重跑某次发布时用该次运行的 "Re-run jobs"），流程为：
检出 → 写 `\.env`（vswhere 找 VS、`VCPKG_INSTALLATION_ROOT` 作为 `VCPKG_ROOT`）→
校验标签与 `project(VERSION)` 一致 → 缓存仓库根 `vcpkg_installed` → 记录 C:/D: 可用空间
与缓存体积 → `build.ps1 -Preset release -CleanVcpkgAfterBuild` → `pack-runtime.ps1` → 装 WiX →
`package.ps1 -SkipBuild -SkipRuntime` → 上传 `dist/*` 并创建 / 更新 GitHub Release。

`.github/workflows/deps-cache.yml` 在 **push 到 main**（改到 `vcpkg.json` /
`vcpkg-configuration.json` / `CMakePresets.json` / `overlay_ports/**` 时）、**每周一**以及手动
`workflow_dispatch` 时，只跑 `build.ps1 -Preset release -ConfigureOnly -CleanVcpkgAfterBuild`：
configure 就是 vcpkg 安装 manifest 依赖的那一步，预热完把 `vcpkg_installed` 存进缓存，不编译
项目、不发布。每周那次是防 GitHub 的 7 天未访问淘汰——缓存条目被清掉时它会退化成一次冷构建。

缓存键里带一个手工递增的 `v1` 版本段：`actions/cache` 对同一个键从不覆盖旧条目，所以凡是会
改变预热结果、又没被 `hashFiles` 覆盖的输入（`.env` 里的 triplet、`build.ps1` 传给 vcpkg 的
参数）都要把 `v1` 加一，两个工作流必须同步改。

两条缓存约束决定了这个分工，改动前先看清楚：

- **缓存按 ref 隔离**：一次 run 只能恢复「自己所在分支/标签」或「默认分支」的缓存，
  **不同标签之间互相不可见**（GitHub 文档 "Caching dependencies to speed up workflows"
  → Restrictions for accessing a cache）。标签 run 命中不了别的标签存的树，所以必须由 main
  上的 `deps-cache.yml` 预热；两个工作流的 `key` 必须逐字一致，否则标签 run 拿不到。
- **冷构建会撑满 runner 的系统盘**：vcpkg 的中间产物在 `VCPKG_INSTALLATION_ROOT`
  （runner 上是 `C:\vcpkg`），本机同版本实测 `buildtrees/` 22.2 GB（其中 qtbase 12.0 GB）、
  `downloads/` 4.4 GB、`packages/` 5.8 GB。一次冷构建曾在 1h31m 时因 C: 写满失败
  （runner 连自己的诊断日志都写不下去）。`-CleanVcpkgAfterBuild` 让 vcpkg 每建完一个端口
  就清它的 buildtrees 与 packages（对应官方 `--clean-buildtrees-after-build` /
  `--clean-packages-after-build`），峰值降到最大单端口；本机不带这个开关，增量重建照旧。

首次在 CI 上构建 Qt 需要较长时间（缓存未命中时约 1.5–2.5 小时）；缓存命中后是分钟级。
发布前先在本机跑一遍 `scripts/package.ps1` 并验证 ZIP 可运行、MSI 可安装/卸载，
CI 只负责复现同一流程。
