# Git 分支管理与提交规范

本文档是 `my_dock` 仓库的 Git 工作流约定。AI agent 与人类开发者在本仓库中创建分支、提交代码、合并变更时**必须**遵循本规范。

> 技术栈：C++17 + Qt 6（vcpkg manifest 构建，MSVC / VS 2026）。
> 代码规范见 [cpp-typle.md](cpp-typle.md)。本文只管分支、提交与发布。

---

## 一、分支模型

本项目采用**短生命周期特性分支 + 主干发布**模型（参考 Trunk-Based Development），适配 AI agent 并行协作场景。

### 1.1 长期分支

| 分支 | 用途 | 保护规则 |
|------|------|---------|
| `main` | 发布分支，始终可构建、可打包 | 只接受从 `develop` 的 `--no-ff` merge |
| `develop` | 集成分支，所有特性在此汇聚 | 只接受从特性分支的 `--no-ff` merge |

**核心约束：合并方向单向——`develop → main`，禁止反向合并。**

```
特性分支 ──→ develop ──→ main
              ↑
         （唯一入口）
```

- ✅ `git checkout main && git merge develop --no-ff`
- ❌ `git checkout develop && git merge main`（禁止）

当 main 上有 develop 没有的 commit 时（如 hotfix），应通过 cherry-pick 或重新在 develop 上做相同改动来同步，而非反向 merge。

### 1.2 特性分支

命名格式：`<type>/<short-description>`，全小写连字符。

| 前缀 | 用途 | 示例 |
|------|------|------|
| `feat/` | 新功能 | `feat/dock-magnify`、`feat/launchpad-grid` |
| `fix/` | Bug 修复 | `fix/appbar-restore`、`fix/dpi-switch` |
| `refactor/` | 重构（不改行为） | `refactor/split-dock-window` |
| `docs/` | 纯文档更新 | `docs/magnify-notes` |
| `test/` | 纯测试补充 | `test/dock-layout` |
| `chore/` | 构建/工具/配置/依赖 | `chore/vcpkg-baseline`、`chore/clang-tidy` |

**生命周期规则：**

1. 从 `develop` 的最新 HEAD 创建：`git checkout develop && git branch <name>`
2. 完成后以 `--no-ff` merge 回 `develop`
3. merge 后立即删除本地特性分支
4. 特性分支**不直接 merge 到 main**
5. 特性分支之间**不互相 merge**——如有依赖，先合并上游分支到 develop，再从 develop rebase
6. **特性分支不 push 到远程**：特性分支只在**本地**创建、提交、merge；merge 回 `develop` 后立即 `git branch -d`。远程只保留 `develop`/`main`/tag 三类引用——推特性分支只会造成分支堆积与「幽灵分支」

> 远程只保留长期分支 `develop`/`main` 与版本 tag。特性分支若需远端可见（如走 PR 评审），也**不**作为本仓库的常规流程——merge 由 Lead 在本地执行，见 1.3 与第三节。

### 1.3 AI Agent 分支约定

1. **每个 agent 任务使用独立分支**：避免多个 agent 在同一分支上并发写入导致冲突
2. **写作用户不重叠**：Lead 分配任务时确保不同 agent 修改的文件集合不相交（尤其 `CMakeLists.txt`、`CMakePresets.json`、`vcpkg.json` 这类全局文件）
3. **agent 不自行 merge 到 develop/main**：完成工作后提交到特性分支，由 Lead 审核并执行 merge
4. **agent 不做反向 merge**：需要同步其他分支改动时通知 Lead 处理
5. **特性分支命名加编号**：便于追踪，如 `refactor/smell-1-icon-cache`
6. **agent 不 push 特性分支到远程**：推送是 Lead 的职责

### 1.4 git worktree 与 Agent 团队协作

使用 Agent 团队或多 agent 并行协作时，**必须**用 `git worktree` 为每个 agent 创建独立工作区，而不是共享同一工作目录。

#### 1.4.1 为什么必须用 worktree

多 agent 共享同一工作目录时，任何一次 `git checkout` 会**改变整个工作区的分支引用**：

- agent A 在 `feat/a` 上编辑 `src/ui/dock/DockWindow.cpp`，agent B 执行 `git checkout develop`，A 的未提交改动可能被覆盖
- `build/` 是工作区级状态，切分支后 CMake 缓存与 moc 产物与源码不匹配，构建结果会误导人
- 并发 `git checkout` 存在竞态：索引与 HEAD 的更新不是原子的，可能损坏 `.git/index`

`git worktree` 为每个分支创建**独立工作目录**，共享同一 `.git` 对象库，从根本上消除上述问题。

#### 1.4.2 worktree 工作流

**Lead（创建）：**

```bash
# 1. 确认 develop 最新
git checkout develop && git pull

# 2. 为每个 agent 从 develop 创建独立 worktree + 特性分支
#    worktree 放在仓库内部 .worktrees/，不写到仓库外
git worktree add .worktrees/agent-a -b feat/dock-magnify develop
git worktree add .worktrees/agent-b -b refactor/split-dock-window develop
```

**Agent（在 worktree 中工作）：**

1. 进入 Lead 指定的 worktree 目录（如 `.worktrees/agent-a`）作为工作目录
2. 在该目录内完成所有编辑、构建、测试、commit——**不要切换分支**，worktree 已绑定特性分支
3. 构建时使用**本 worktree 自己的 `build/` 目录**（CMakeCache 记录源码绝对路径，不能复用主工作区的 `build/`）
4. 完成后向 Lead 报告 commit hash 与 worktree 路径，**不要自行 merge**

**Lead（收集与合并）：**

```bash
git -C .worktrees/agent-a log --oneline develop..HEAD

git checkout develop
git merge --no-ff feat/dock-magnify -m "merge: develop ← feat/dock-magnify — 悬停放大与余弦权重"
git merge --no-ff refactor/split-dock-window -m "merge: develop ← refactor/split-dock-window — 拆分绘制与命中测试"

git worktree remove .worktrees/agent-a
git worktree remove .worktrees/agent-b
git branch -d feat/dock-magnify refactor/split-dock-window
```

#### 1.4.3 worktree 约定

| 约定 | 说明 |
|------|------|
| **worktree 位置** | 仓库内部 `.worktrees/<agent名>`，**不写到仓库外部**——同级目录可能因权限不足导致 `git worktree add` 失败 |
| 分支来源 | 一律从 `develop` 最新 HEAD 创建，不从 main |
| 单一归属 | 每个 worktree 只分配给一个 agent，不跨 agent 复用 |
| 构建目录 | 每个 worktree 独立 `build/`；**不要**把主工作区的 `build/` 软链或复制过来 |
| vcpkg | 共享 `VCPKG_ROOT`（环境变量指定），已安装的端口与二进制缓存跨 worktree 复用，无需重复 `vcpkg install` |
| Qt 工具链 | `CMAKE_PREFIX_PATH` 指向 vcpkg 安装目录，由 `CMakePresets.json` 统一解析，不在 worktree 里手改 |
| 清理 | 合并回 develop 后 Lead 立即 `git worktree remove`，不残留 |
| 不提交 | `.worktrees/` 与 `build/` 均在 `.gitignore` 中排除 |

#### 1.4.4 何时用 worktree

| 场景 | 是否用 worktree |
|------|----------------|
| Agent Teams 多 agent 并行修改不同文件 | ✅ 必须用 |
| Lead 单 agent 串行完成全部工作 | ❌ 不用，直接在特性分支工作 |
| 两个 agent 修改同一文件 | ❌ 不用——先拆分任务让写作用户不重叠 |
| 对比两个分支的运行效果（如两版放大曲线） | ✅ 适合并行跑两个构建 |

### 1.5 发布流程

```
develop (稳定) ──merge──→ main ──tag──→ v0.x.y
```

1. 确认 develop 上改动已通过：构建零警告、`ctest` 全绿、`scripts/format.ps1` 通过、手工验收清单（见第四节）
2. `git checkout main && git merge develop --no-ff -m "merge: develop → main — <摘要>"`
3. 版本号**单点修改**：`CMakeLists.txt` 的 `project(my_dock VERSION x.y.z)`（CI 与资源版本信息都从这里取），提交到 main
4. `git tag -a v0.x.y -m "v0.x.y: <发布摘要>"`
5. push main 与 tag
6. CI 产出 `my_dock-v0.x.y-win64.zip`：exe + `windeployqt` 生成的 Qt 运行库 + `LICENSES/`；产物不入库，只挂 Release

---

## 二、提交规范

采用 [Conventional Commits](https://www.conventionalcommits.org/zh-hans/v1.0.0/)，提交信息一律**中文描述**。

### 2.1 格式

```
<类型>(<范围>): <中文描述>

[可选正文]

[可选脚注]
```

### 2.2 类型

| 类型 | 含义 | SemVer 对应 |
|------|------|------------|
| `feat` | 新功能 | MINOR |
| `fix` | Bug 修复 | PATCH |
| `refactor` | 重构（不改外部行为） | — |
| `docs` | 文档更新 | — |
| `test` | 测试增删改 | — |
| `chore` | 构建/工具/配置/依赖 | — |
| `perf` | 性能优化 | PATCH |
| `style` | 代码格式（不影响逻辑） | — |
| `ci` | CI/CD 配置 | — |
| `revert` | 回滚 | — |

### 2.3 范围（scope）

与 `src/` 目录分层对齐：

| 范围 | 对应位置 |
|------|---------|
| `core` | src/core/（条目模型、能力表、配置、设置、运行匹配） |
| `dock` | src/dock/（布局、放大、命中测试、自动隐藏几何） |
| `render` | src/render/（皮肤契约、加载、当前皮肤、绘制） |
| `launcher` | src/launcher/（启动台数据层与网格几何） |
| `win` | src/win/，按子域分 shell/、audio/、system/、input/ |
| `widgets` | src/widgets/，分 host/、items/ |
| `widgethost` | src/widgethost/（宿主进程入口） |
| `ui` | src/ui/，按子域分 dock/、launchpad/、dialogs/、common/ |
| `tests` | tests/auto/、tests/support/ |
| `assets` | assets/（图标、内置皮肤） |
| `build` | CMakeLists.txt、CMakePresets.json、vcpkg.json、cmake/ |
| `scripts` | scripts/ |
| `docs` | docs/ |

省略范围也可以，改动集中在单个模块时推荐标注。

### 2.4 描述要求

- 中文，简洁明了（≤ 50 字为佳）
- 祈使语气："新增…"、"修复…"、"拆分…"，不用"了"、"过"
- 不以句号结尾

### 2.5 正文与脚注

- 正文用空行与标题分隔，解释"为什么"而非"做了什么"
- 破坏性变更在标题加 `!` 或在脚注写 `BREAKING CHANGE:`
- 引用 issue/PR 用 `Refs: #123`
- 补充行为或参数结论时，脚注写明依据来源（issue / PR / 上游文档）

### 2.6 示例

```
feat(dock): 新增悬停放大与余弦权重曲线

权重以光标为中心做余弦衰减，两端截断为 1.0；曲线参数外置到皮肤配置，
便于按录屏或截图比对后调参。
```

```
fix(win): AppBar 注册失败时回退为普通置顶窗口

任务栏重建（explorer 重启）后 ABM_SETPOS 会失败，原逻辑直接退出，
导致 dock 消失。改为保留窗口并重试注册。

Refs: #42
```

```
perf(dock): 图标预解码进 QPixmapCache，paintEvent 零分配

每帧在 paintEvent 内缩放 QPixmap 导致 60fps 下达 12% CPU；
改为后台线程解码 + devicePixelRatio 预缩放。
```

```
chore(build): 固定 vcpkg baseline 并启用二进制缓存

baseline 锁定到 2026-09 版本，CI 通过 VCPKG_BINARY_SOURCES 复用
NuGet 缓存，冷构建从 40 分钟降到 8 分钟。
```

```
docs(dock): 补充放大曲线参数的说明

权重函数只依赖基准尺寸与光标距离，参数统一放在皮肤配置里。
```

### 2.7 Merge Commit 格式

```
merge: develop → main — <本次合并的摘要>
```

或带范围：`merge(dock): develop → main — 放大曲线与拖拽重排`

---

## 三、Agent 工作流检查清单

### 开始前

- [ ] 确认当前在正确的特性分支上（不在 main/develop 上直接改）
- [ ] 确认特性分支从 develop 最新 HEAD 创建
- [ ] 确认写作用户与其他 agent 不重叠
- [ ] **Agent 团队协作时**：确认已分配独立 worktree，且当前目录在 worktree 内
- [ ] 已执行 `scripts/env.ps1` 加载 `.env`（`VCPKG_ROOT`、`CMAKE_EXE` 等），否则 CMake 找不到 vcpkg 工具链

### 工作中

- [ ] 每个逻辑独立的改动单独 commit，不攒大提交
- [ ] commit message 符合 Conventional Commits，中文描述
- [ ] 新增 `.cpp`/`.hpp` 有文件头 Doxygen 块与函数注释（见 [cpp-typle.md](cpp-typle.md) 第十三章）
- [ ] `scripts/format.ps1` 通过（只检查 C++ 源码；不要对 Markdown 等文件直接运行 clang-format）
- [ ] `scripts/clang-tidy.ps1` 无新增告警（脚本会自动把 MSVC 参数转换成 clang 可消费的形式）
- [ ] 改动涉及 GUI 时运行 `scripts/run-gui-tests-sandbox.ps1`（在 Windows 沙盒中执行，完全不干扰宿主桌面与已运行的 dock）
- [ ] `cmake --build build --config Debug` 零警告（`/WX` 下警告即失败）
- [ ] `ctest --test-dir build --output-on-failure` 全绿
- [ ] 改动涉及资源时，确认 `THIRD_PARTY_NOTICES.md` 已登记来源与许可

### 完成后

- [ ] 所有改动已 commit 到特性分支
- [ ] 向 Lead 报告完成状态、commit hash、构建与测试结果
- [ ] **不自行 merge 到 develop 或 main**
- [ ] **不做 main → develop 的反向 merge**
- [ ] **不 push 特性分支到远程**
- [ ] **Agent 团队协作时**：报告 worktree 路径，由 Lead 合并后清理

---

## 四、禁止事项

### 4.1 分支与合并

| 禁止操作 | 原因 |
|---------|------|
| 直接在 main/develop 上 commit | 所有改动必须经特性分支 |
| 从 main 创建特性分支 | 特性分支只能从 develop 创建 |
| main → develop 的 merge | 破坏单向合并规则 |
| 特性分支之间互相 merge | 应通过 develop 中转 |
| **push 特性分支到远程** | 远程只保留 develop/main/tag |
| **共享工作区切分支** | 多 agent 时必须用 worktree 隔离 |
| **worktree 创建到仓库外部** | 同级目录可能权限不足，必须放 `.worktrees/` |
| **worktree 未清理残留** | 合并后 Lead 立即 `git worktree remove` |
| 提交 `.worktrees/` | 临时工作区，已 gitignore |
| force push 已推送的分支 | 除非 Lead 明确要求重写历史 |
| `git merge --squash` | 保留完整历史，merge 用 `--no-ff` |

### 4.2 内容与资产

| 禁止操作 | 原因 |
|---------|------|
| 提交 `.env` | 含本机绝对路径与 vcpkg 位置，只有 `.env.example` 入库 |
| 提交 `build/`、`.cache/`、`.worktrees/` | 构建产物与临时缓存，已 gitignore |
| 提交 `vcpkg_installed/`、`D:\Library\vcpkg` 下的任何内容 | 依赖由 manifest 解析 |
| 提交 Qt DLL、MSVC 运行库、第三方二进制 | 由 `windeployqt` 在打包阶段生成 |
| 提交反编译产物或二进制副本 | 逆向工作区，不入库 |
| 提交第三方 Dock 的图标、皮肤或其解包内容 | 版权风险，见素材许可门禁 |
| 提交 GPL 项目（如 HaloBar）的素材 | 许可不兼容，只允许读交互 |
| 新增图标不登记许可 | 每份素材必须有 `LICENSE-<source>.txt` + `THIRD_PARTY_NOTICES.md` 条目 |
| 提交签名证书、密钥、账号信息 | 安全 |
| 提交单文件 > 5 MB 的资产 | 图标统一 256px PNG + 多尺寸 ICO，超限说明处理方式错误 |
| 提交信息用英文 | 本仓库一律中文 |


