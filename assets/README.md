# assets

本目录存放可随程序分发的静态素材。所有素材必须满足以下规则后才允许提交。

## 目录结构

```
assets/
├─ icons/
│   ├─ app/                 条目、功能与应用图标（31 个，256×256 RGBA 透明底圆角）
│   │   └─ <name>.png       → dock 条目、应用中心条目、小部件入口、程序窗口图标（app-launcher）
│   ├─ ui/                  界面线性图标（24 网格、2px 描边、currentColor，52 个）
│   │   └─ <name>.svg       → 右键菜单、设置页、状态行（16–24 px）
│   └─ glyph/               砖内字形源（24 网格，合成脚本的输入，不直接进 qrc）
└─ skins/                   内置皮肤（自绘，scripts/make-skins.ps1 生成背景图）
    ├─ default/             深色半透明
    │   ├─ skin.json
    │   └─ background/      底边与顶边各三段 PNG
    ├─ light/               浅色
    │   ├─ skin.json
    │   └─ background/      只配底边三段，其余方向由绘制层回退
    ├─ glass/               亚克力磨砂，高透明
    │   ├─ skin.json
    │   └─ background/      只配底边三段，中段 fill 为 tile
    └─ minimal/             无边框、小圆角、纯色
        └─ skin.json        不含图片
```

## 图标体系

两套图标分工明确，视觉同族（同一 24 网格、同一色板）：

| 套 | 文件 | 形态 | 尺寸 | 用在哪 |
|---|---|---|---|---|
| 玻璃砖 | `icons/app/<name>.png` | 深海军蓝玻璃圆角砖 + 单色霓虹线字形 | 256（1024 母版） | dock 条目、应用中心条目、小部件入口 |
| 线性 | `icons/ui/<name>.svg` | 纯线、`currentColor`、无发光 | 16–24 逻辑像素 | 右键菜单、设置页、状态行 |

`icons/app/` 的 31 个名字：`app-center`、`app-launcher`、`battery`、`calculator`、`calendar`、`clock`、`computer`、`cpu`、`folder`、`launchpad`、`list-menu`、`lock`、`logout`、`network`、`note`、`notepad`、`power`、`restart`、`screenshot`、`separator`、`settings`、`shutdown`、`sleep`、`spectrum`、`start-menu`、`task-manager`、`terminal`、`todo`、`trash`、`weather`、`widgets`。

分类色：电源/文件夹/便签/锁/计算器用琥珀 `#F2A64C`；设置/启动台/CPU/网络/应用中心/重启/截图用青 `#58C8E8`；时钟/日历/睡眠/天气用暖白 `#F5EAD7`；回收站/注销/关机用珊瑚 `#E2645A`；电池/频谱/待办/小部件用青绿 `#3FB6A8`。

所有 PNG 都是透明底 + 19% 圆角的玻璃砖；砖外区域全透明，桌面/浅色界面上不会出现黑边。访问路径：`:/icons/app/<name>.png` 与 `:/icons/ui/<name>.svg`，均在根 `CMakeLists.txt` 的 `MYDOCK_APP_ASSETS` 里登记，两个目标（dock 与 widgets 宿主）共用同一份清单。程序窗口与任务栏图标用 `icons/app/app-launcher.png`；MSI 安装包的产品图标由 `scripts/package.ps1` 在打包时从同一张 PNG 生成 .ico，不单独入库。

### 许可与来源

- `icons/app/*.png`：本地 ComfyUI（Qwen-Image 2512）生成共享玻璃砖母版，字形由自绘 SVG 合成；生成参数与风格规则见 `.agents/design/2026-11-29-icon-and-window-style-v1.md`，合成脚本在 `.agents/tasks/`（不入库）。**不含任何第三方图标素材。**
- `icons/ui/*.svg` 与 `icons/glyph/*.svg`：项目自绘（24 网格、2 px 描边、圆头端点），SVG 里写 `currentColor`，由 `IconLoader` / `MenuActionIcons` 按主题色染色。
- 两者都随仓库以 MIT 分发，不需要在 `THIRD_PARTY_NOTICES.md` 里登记第三方来源。

## 皮肤

内置 4 套皮肤，每套一个目录，**目录名就是皮肤标识**（`skin.json` 的 `id` 必须与之一致）。
字段、取值范围与回退规则见 [docs/skin-format.md](../docs/skin-format.md)。

| 皮肤 | 显示名 | 特点 | `opacity` | `backdrop` | 背景图片 |
|---|---|---|---|---|---|
| `default` | 默认 | 深色半透明 | 100 | `none` | 底边、顶边各三段，中段 `stretch` |
| `light` | 浅色 | 浅色渐变 + 1px 深色边框，适合浅色壁纸 | 100 | `none` | 只有底边三段，顶 / 左 / 右按回退规则推导 |
| `glass` | 玻璃 | 高透明白色磨砂，配合系统亚克力 | 85 | `acrylic` | 只有底边三段，中段 `tile` |
| `minimal` | 极简 | 无边框、小圆角、纯色 | 100 | `none` | 没有图片，按 `cornerRadius` + 颜色绘制 |

三段式背景的图片规格（逻辑像素，Qt 在高 DPI 下统一缩放，图片不要自己乘缩放因子）：

| 段 | 文件 | 尺寸 | 说明 |
|---|---|---|---|
| 起始端 | `background/bottom-left.png` | 24×72 | 左侧两个角都圆（左上、左下），右侧两个角是直角（与中段拼接） |
| 中段 | `background/bottom-middle.png` | 8×72（`glass` 是 16×72） | 不圆角，和两端拼成一条连续的条 |
| 结束端 | `background/bottom-right.png` | 24×72 | 右侧两个角都圆（右上、右下），左侧两个角是直角（与中段拼接） |

- 高度 72 = 图标 48 + 交叉轴内边距 12×2，也就是 dock 条厚度；两端段宽度固定，中段按 `fill`
  拉伸（`stretch`）或平铺（`tile`）。
- 端段的**四个角都圆**：外侧（贴屏幕边缘）、内侧（朝屏幕内容）对称，整条 dock 才是四角圆润；圆角外区域必须透明，
  否则绘制层贴图时会带出方块底色。
- `default` 另有 `top-left.png` / `top-middle.png` / `top-right.png` 三段，是 `bottom-*` 的逐像素
  垂直镜像，用来验证「每个方向可以有自己的一组图」；`light` 与 `glass` 只配底边，其余方向交给
  绘制层按 [docs/skin-format.md](../docs/skin-format.md) §4.2 推导。
- 单张 PNG 一律 32 位 ARGB、抗锯齿，体积小于 50 KB。

重新生成背景图（幂等，同样输入产出同样字节，可用哈希比对是否被手改过）：

```powershell
.\scripts\make-skins.ps1                    # 写入 assets/skins
.\scripts\make-skins.ps1 -OutDir D:\tmp\skins   # 写到别处预览
```

脚本用 .NET `System.Drawing` 绘制，配色与圆角参数集中在脚本中部的皮肤参数表里。`skin.json` 是
**手写**的契约文件，脚本不生成也不覆盖它——改了脚本里的圆角或描边颜色，要同步改对应
`skin.json` 的 `metrics.cornerRadius` 与 `colors.border`，否则悬停高亮的圆角会和背景圆角对不齐。

## 许可规则

1. 自绘素材：版权归本项目，随仓库以 MIT 分发。
2. 第三方素材：只接受 MIT / Apache-2.0 / BSD / CC0 / OFL，且必须在
   [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) 登记来源 URL、原始路径、SHA256。
3. **禁止**引入任何第三方 Dock 的图标、皮肤或其解包内容。
4. **禁止**引入 GPL / AGPL 项目（如 HaloBar）的素材，只允许阅读其交互实现。

## 构建集成

`assets/icons/*` 通过 CMake 的 `qt_add_resources` 编译进可执行文件，
运行时以 `:/icons/<文件名>` 访问，不依赖工作目录。

`assets/skins/**` 同样随 qrc 编译进可执行文件，运行时以 `:/skins/<id>/` 访问（格式见 [docs/skin-format.md](../docs/skin-format.md) §1）。新增皮肤目录时要同步更新 qrc 的文件清单。
