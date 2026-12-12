# AGENTS.md

本文件写给在本仓库工作的编码 agent（Claude Code、Codex、Cursor 等）。面向使用者的说明在 [README.md](README.md)；本文件只放 agent 需要、但会让 README 变臃肿的内容：构建测试命令、约束与流程。`CLAUDE.md` 通过 `@AGENTS.md` 引用本文件，只维护这一份。

细则以下列文档为准，本文件只列要点，冲突时以细则文档为准：

- 编码规范：[docs/cpp-typle.md](docs/cpp-typle.md)
- 分支与提交：[docs/git-workflow.md](docs/git-workflow.md)
- 皮肤格式：[docs/skin-format.md](docs/skin-format.md)；小部件宿主契约：[docs/widget-host.md](docs/widget-host.md)；窗口视觉：[docs/ui-style.md](docs/ui-style.md)

## 项目概述

my_dock 是离线运行的 Windows Dock，用 C++17 + Qt 6 Widgets（QPainter 自绘）实现。没有账号、遥测、广告、自动更新；除「天气」小部件外不联网（只有宿主进程里的天气模块访问 Open-Meteo 与 ipwho.is，`scripts/offline-check.ps1` 会检查这一点）。

- 只参考同类 Dock 的**交互行为**，不复制其代码、皮肤、图标或任何二进制内容。
- 新增第三方素材必须登记到 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，禁止 GPL / AGPL 素材。

## 仓库结构

```
src/
├─ core/   条目模型、类型能力表（ItemClassTraits）、JSON 配置（DockModel）、设置、运行匹配（纯逻辑，不依赖 Widgets）
├─ dock/   布局与命中测试（DockLayout）、自动隐藏几何（AutoHide）（纯逻辑，可单测）
├─ launcher/  启动台数据层：索引（开始菜单/桌面/PATH）、过滤与拼音首字母（数据在 PinyinTableData.inc，
│             由 scripts/gen-pinyin-table.ps1 生成）、网格几何与波浪动画（LaunchPadLayout / LaunchPadSlide）、设置
│             （纯 QtCore，可无 GUI 单测）
├─ render/ 皮肤层：数据契约（Skin.hpp）、JSON 校验与加载（SkinJson / SkinLoader）、
│          当前皮肤与热加载（SkinManager）、三段式绘制与位图缓存（SkinPainter）
│          （只依赖 QtCore + QtGui，可无 GUI 单测）
├─ win/    Win32 封装，按子域分四个目录：
│          shell/（IconLoader / ShellIcons / Shortcut / DesktopIcons / RecycleBin）
│          audio/（AudioLoopback / AudioLoopbackWorker / AudioDeviceWatcher / AudioCallbackGuard）
│          system/（AppBar / DesktopWallpaper / WindowBackdrop / PowerActions / PowerStatus /
│                   SystemStats / SystemLocation / LocationCache）
│          input/（GlobalHotkey / StartMenu / RunningApps）
├─ widgets/ 小部件宿主，分两个目录：
│          host/（协议与数据契约 WidgetProtocol / WidgetTypes / WidgetContext、宿主连接与监督 WidgetHostConnection / WidgetHostSupervisor、
│                 窗口基类与注册表 WidgetWindow / WidgetFactory、上下文与持久化
│                 WidgetContextImpl / WidgetStore / WidgetDataStorage（单实例数据文件）、
│                 天气与定位 WeatherClient / IpLocator）
│          items/（8 个内置小部件）
├─ widgethost/ 宿主进程入口 main.cpp（产物 my_dock_widgets.exe）
├─ wallpaper/  启动台背景：common/（通用层：值类型、协议、几何、来源判定、渲染抽象、着色器工具、
│              FFmpeg 封装）、format/（PKG/TEX/JSON 解析）、source/（WE 配置发现）、
│              media/（视频/音频解码）、scene/（场景图与渲染器）、client/（dock 侧 IPC 与播放器）
├─ ui/     界面层，按子域分四个目录：
│          dock/（DockWindow 家族与动作表、可见性状态机、拖放 / 帧节奏 / 菜单外壳等协作对象、
│                 小部件宿主缓存、ThumbnailView）
│          launchpad/（LaunchPadWindow / LaunchPadController / LaunchPadBackdrop 与两个设置对话框）
│          dialogs/（应用中心、Dock 设置、快捷键、图标选择/设置、文件夹编辑）
│          common/（MenuTheme / MenuActionIcons / PanelDialog / FrameTimingProbe / IconWarmCache / FolderMenu）
└─ main.cpp  入口与单实例（KDSingleApplication）
tests/     Qt Test 用例：tests/auto/<模块>/<层>/tst_*.cpp（层 = unit / widget / desktop，决定 ctest label 与运行环境），公共夹具与测试支撑库在 tests/support/，约定见 tests/README.md
scripts/   env / build / format / clang-tidy / pack-runtime / package / 沙盒 GUI 测试 / metrics / offline-check / make-skins / gen-pinyin-table
cmake/     版本头模板、MSVC /showIncludes 前缀修正、Qt 插件与插件依赖部署
docs/      规范（cpp-typle）、Git 流程、皮肤格式（skin-format.md）、小部件宿主契约（widget-host.md）
.agents/   本地工作区（不入库）：plan / design / tasks / reviews / archive，见「本地工作区」一节
assets/    图标与内置皮肤（skins/<id>/skin.json + 背景 PNG，PNG 由 scripts/make-skins.ps1 生成）
```

模块依赖单向，由各模块 `CMakeLists.txt` 的 `target_link_libraries` 强制：`core → （无）`、`render → core`、`win → render + core`、`docklayer → core`、`launcher → core`、`widgets_proto → core`、`widgets_host → widgets_proto + render + win`、`ui → docklayer + render + launcher + win + widgets_proto`。反向 include 会编译失败。`launcher` / `render` / `core` / `docklayer` 都不依赖 Widgets 与 Win32，可无 GUI 单测；`ui/LaunchPadWindow` 只通过 `launcher::LaunchPadSource` 接口取数据。Win32 类型（`HWND` 等）不出现在这些纯层的接口里。

## 本地工作区（`.agents/`）

`.agents/` 是本机开发工作区，被 `.gitignore` 忽略，不入库、不随仓库分发：

| 目录 | 内容 |
|---|---|
| `plan/` | 里程碑、进行中与未完成事项、收口门禁 |
| `design/` | 方案与取舍：现状度量、备选方案、被否原因、影响面 |
| `tasks/` | 任务清单、进度与收口记录（原仓库根 `tasks/` 已并入） |
| `reviews/` | 代码审查、smell 扫描等报告 |
| `archive/` | 已完成的计划与过期调研 |
| `decisions/` | 决策草稿；定稿的决策写进 `docs/` |

它只是过程记录，**不是规范来源**：编码规范、契约与流程以 `docs/` 和本文件为准；文档与代码冲突时以代码为准并回写。定稿的契约、格式、流程类内容要回流 `docs/`（入库），`plan/` 完成后移入 `archive/`；目录缺失时按需新建，不要在 `docs/` 里保留同名副本，也不要把这里的文件 `git add` 进仓库。

## 环境与构建

所有命令在仓库根目录的 PowerShell 7 中执行。脚本会先加载 `.env`（本机路径，不入库，模板 `.env.example`）并导入 MSVC 环境。

```powershell
.\scripts\build.ps1                   # Debug：configure + build
.\scripts\build.ps1 -Test             # Debug：build + ctest
.\scripts\build.ps1 -Preset release -Test
.\scripts\build.ps1 -Preset release -Clean   # 删除 build/release 后重建
```

- 生成器 Ninja，产物在 `build/<preset>/`；依赖由 vcpkg manifest（`vcpkg.json`，triplet `x64-windows` 动态链接）安装。
- 运行中的 `my_dock.exe` / `my_dock_widgets.exe` 会锁住自己的输出文件，链接阶段报 `LNK1168`。`build.ps1` 会先检测并给出提示；要就地构建加 `-StopRunning`，由脚本结束进程后再构建。
- **用 `Copy-Item` / `robocopy` 恢复源文件会保留旧的修改时间**：Ninja 按「产物比源码新」判定无需重编，于是构建"成功"但产物仍是旧代码（实测：恢复备份后 `my_dock.exe` 还在跑上一版逻辑，新增用例也根本没编进测试程序，ctest 照样全绿）。恢复备份后要么逐个 `(Get-Item <文件>).LastWriteTime = Get-Date`，要么用 `build.ps1 -Clean` 重建；怀疑产物不新时用字符串特征（如新函数名、临时日志标记）直接搜二进制核对。
- 编译选项 `/W4 /WX /permissive- /utf-8`：**警告即失败**，提交前 Debug 必须零警告。
- 新增依赖要同时改 `vcpkg.json` 与 `CMakeLists.txt`（主程序和需要它的测试目标），并确认 windeployqt / pack-runtime 把 DLL 带进产物目录。

## 打包

```powershell
.\scripts\package.ps1                          # Release 构建 + 运行库 + dist/ 下的 ZIP 与 MSI
.\scripts\package.ps1 -Format zip              # 只出便携包（不需要 WiX）
.\scripts\package.ps1 -SkipBuild -SkipRuntime  # 复用已构建 / 已部署的运行库
```

- MSI 需要 WiX 4（.NET SDK 8）：`dotnet tool install --global wix --version 4.0.4` 与
  `wix extension add --global WixToolset.UI.wixext/4.0.4`。产物契约、安装范围、升级 /
  卸载语义与两处必需的后处理见 [docs/packaging.md](docs/packaging.md)。
- 产物落在 `dist/`（`SHA256SUMS.txt` 一并生成）。发布前在本机验证：ZIP 解压可直接运行；
  MSI 分别装到默认目录与自定义目录各一次，确认开始菜单快捷方式、卸载后程序文件清空、
  `%LOCALAPPDATA%\my_dock\my_dock\` 下的用户配置保留。
- 代码签名：在 `.env` 设置 `MYDOCK_SIGN_THUMBPRINT` 后，`build.ps1 -Preset release` 与
  `package.ps1` 会自动签三个 exe 与 MSI（package 先签 exe 再压 ZIP，MSI 单独签）；
  `-NoSign` 可跳过。`scripts/sign.ps1` 可单独签；私钥/PFX 密码不入库，`.env` 只放指纹。
- CI：`.github/workflows/release.yml` **只在推送 `v*` 标签时**触发（没有 `workflow_dispatch`，重跑用该次运行的 “Re-run jobs”）：
  校验标签与 `project(VERSION)` 一致 → 构建并创建 / 更新 GitHub Release；缓存命中后是分钟级。
  依赖由 `.github/workflows/deps-cache.yml` 在 main 上预热——Actions 缓存按 ref 隔离，标签 run
  命中不到别的标签的缓存。CI 的构建步骤带 `-CleanVcpkgAfterBuild`：vcpkg 每建完一个端口就清
  buildtrees/packages，否则冷构建的 20+ GB 中间产物会把 runner 的系统盘写满（本机不带这个开关）。
  只预热依赖、不编译：`build.ps1 -Preset release -ConfigureOnly`。

## 测试

```powershell
.\scripts\build.ps1 -Test                    # Debug ctest，当前 77 组（unit 38 / widget 35 / desktop 4）
.\scripts\build.ps1 -Preset release -Test    # Release ctest
```

测试按三层组织（目录即语义，`tests/auto/<模块>/<层>/tst_*.cpp`）：

| 层 | 命令 | 环境 | 内容 |
|---|---|---|---|
| `unit` | `ctest --test-dir build/debug -L unit` | 无 QtGui | 纯逻辑，毫秒级 |
| `widget` | `ctest --test-dir build/debug -L widget` | `QT_QPA_PLATFORM=minimal`（helper 自动注入） | 真 QWidget / 对话框，**不需要沙盒** |
| `desktop` | 沙盒脚本 | 真实桌面 | AppBar 工作区、全局热键、dock 主窗口、运行窗口枚举 |

GUI 用例内部仍按 `MYDOCK_GUI_TESTS=1` 门控；`widget` 层的目标由 `mydock_add_test(... LABELS widget)` 自动带上该环境变量与无头平台。改动涉及 `desktop` 层的行为时必须在 Windows 沙盒中跑，零失败零跳过：

```powershell
.\scripts\build.ps1 -Preset release
.\scripts\pack-runtime.ps1
.\scripts\run-gui-tests-sandbox.ps1 -TimeoutMinutes 8   # 默认只跑 desktop 层：DockWindow/AppBar/RunningApps/WindowBackdrop
```

- 沙盒同一时间只能有一个会话。首次弹出「无法初始化」时脚本会清理残留并自动重试第 2 次，不要手动再开一个。
- 宿主上快速自查用 `ctest --test-dir build/debug -L unit` 与 `-L widget`（widget 层由 helper 自动设 `QT_QPA_PLATFORM=minimal`）。`desktop` 层（AppBar 改工作区、全局热键、dock 主窗口）只能在沙盒里跑。
- 纯逻辑模块（core / dock）的改动必须带单元测试；修 bug 先补能复现的用例。
- **测试入口用 friend TestApi 结构**：新增测试观察 / 驱动接口时，不要往生产类里加成员函数，
  而是在 `tests/support/<模块>/<层>/<类名>TestApi.hpp` 写一个 `friend struct`（静态方法 + 接收者参数、
  名字不带 `ForTesting`），生产头只留前置声明与 `friend`；该头必须 header-only（混链不带
  `MYDOCK_TESTING` 的静态库会 ODR 冲突）。示例：`tests/support/ui/dock/DockWindowTestApi.hpp`。
- **测试专用接口用编译开关门控**：LaunchPadModel::setScanRootsForTesting/setEntriesForTesting/launchCount、LaunchPadWindow::selectedIndex/setSettingsForTesting/backgroundReloadCountForTesting 等测试观察接口只在定义了 MYDOCK_TESTING 的目标里可见（	ests/CMakeLists.txt 末尾统一给测试目标加这个宏）。新增测试专用 API 时同步加门控与宏，不要在 src/ 生产代码里调用它们——生产目标没有该宏，误用会直接编译失败。
- 改动绘制路径（`paintEvent` / `drawItem` / 图标加载）后，在**宿主真实桌面**跑帧计时，沙盒与无头平台测不出原生绘制速度。执行前退出已运行的 my_dock，期间脚本会移动光标约 10 秒（不点击）：

```powershell
.\scripts\metrics.ps1 -FrameOnly -AutoSweep    # 判定：绘制耗时 P99 < 8 ms，帧间隔 > 33.3 ms 的比例 < 1%
.\scripts\metrics.ps1 -Widgets -DurationSeconds 30   # 小部件宿主私有工作集 < 60 MB、平均 CPU < 1%
.\scripts\offline-check.ps1                          # 只有天气模块允许联网，dock 目标不得含网络实现
```

## 代码规范要点

完整规则见 [docs/cpp-typle.md](docs/cpp-typle.md)。最常出错的几条：

- C++17，不用 C++20 特性；只用 `enum class`；用 `std::array` 代替 C 数组。
- 接口类型用 `qint32` / `qsizetype` / `qreal`，不用裸 `int`。
- 成员 `m_` 前缀，常量 `k` 前缀；不要定义命名空间级 `QString` 常量，改用返回 `QStringLiteral` 的函数。
- 每个文件有中文 Doxygen 文件头，每个函数有中文注释；用户可见文本走 `tr()`。
- 日志用 `QLoggingCategory`；耗时操作用 `QtConcurrent` / `QFutureWatcher`，不阻塞 GUI 线程。
- **一个类一个文件对，按职责抽协作类，不要按 TU 切同一个类**：把可分离的职责抽成独立类
  （各自 `.hpp` / `.cpp`），而不是把同一个类的方法搬到 `XxxPaint.cpp` / `XxxLayout.cpp`。
  判据看**职责边界与公开面**，不设文件行数阈值——成熟 Qt 项目的主窗口实现文件普遍在
  2000–4500 行（qBittorrent 2152、Krita 3479、Kdenlive 4471、Qt Creator 2324），它们靠的是
  让公开面保持小而把功能外移，不是把窗口类压成几百行。
- **窗口类（`QWidget` / `QDialog` 子类）额外允许两件事**，因为 `QWidget` 虚函数必须留在
  窗口类、且窗口天然是装配者：
  1. 实现可按职责分成 `XxxEvents.cpp` / `XxxGeometry.cpp` 等，但每片的文件头注释要写明这片
     负责什么、边界在哪；虚函数覆盖一律留在主文件；
  2. 成员与只服务实现的依赖头收进同名内部头 `Xxx_p.hpp` 的 `class Xxx::Private`（KDE 惯例），
     公开头只留窗口语义、公开入口与常量。参考 `src/ui/dock/DockWindow.hpp` 与
     `DockWindow_p.hpp`：内部头只被 `Xxx*.cpp` 与测试支撑头包含。
- 内部实现头两类命名并存，按用途选：纯算法/辅助函数的用 `detail` 命名空间；类的 pimpl 用
  `Xxx_p.hpp`。同一个类不要两种都用。
- 新增协作类时，先把它的**接口**设计窄——接口与实现等宽的「浅模块」不值得抽，直接留在
  原处并说明理由。
- 格式与静态检查：

```powershell
.\scripts\format.ps1          # 检查，有差异退出码 1
.\scripts\format.ps1 -Fix     # 修正
.\scripts\clang-tidy.ps1
```

## 文档规范

- `README.md` 只写给使用者：功能、安装构建、使用、配置、常见问题。开发流程与约束写在本文件或 `docs/`。
- 代码行为变化时同步更新 `README.md`（用户可见部分）与相关 `docs/`（契约、格式），描述必须与代码一致；被跟踪文档不留过时内容与开发阶段叙述。
- **不要对 Markdown、JSON、PowerShell 运行 clang-format。** `.clang-format` 声明 `Language: Cpp`，传入任何文件都会按 C++ 重排，Markdown 的标题、表格和代码块会被破坏。格式化一律用 `scripts/format.ps1`，它只处理 `git ls-files` 中的 `*.cpp` / `*.hpp` / `*.h`。

## Git 与提交

完整规则见 [docs/git-workflow.md](docs/git-workflow.md)。

- 分支：`feature/fix → develop → main`，只用 `--no-ff` 合并。每个改动从 `develop` 开 `feat/` 或 `fix/` 分支，**不直接在 develop 上提交**。
- 提交信息：Conventional Commits，中文描述，`git commit -s` 带 Signed-off-by，不加 AI 署名。多行信息写进临时文件用 `git commit -s -F <file>`。
- 合并：`git merge --no-ff --signoff <branch>`，合并后 `git branch -D <branch>`。
- 合并前的门禁：
  1. `scripts/format.ps1` 通过
  2. Debug 零警告构建，Debug 与 Release ctest 全部通过
  3. 涉及 GUI 时沙盒 GUI 用例零失败零跳过
  4. 代码审查（`ocr review --audience agent --from develop --format json --output <file>`，小改动加 `--effort low`），修复 critical / high / medium 问题
  5. README 与相关 `docs/` 已同步
- 推送远程（任何分支）前先征得维护者确认。

## 安全与宿主约束

- 不在开发机上触发睡眠、注销、重启、关机或清空回收站；电源和回收站功能只在沙盒里验证。
- 删除、覆盖等破坏性操作先确认目标路径。
- 不在仓库里提交 `.env`、凭据或任何第三方 Dock 的资源文件。
