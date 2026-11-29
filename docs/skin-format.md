# 皮肤格式（skin.json）

> 本文件是皮肤系统的数据契约，与 [src/render/Skin.hpp](../src/render/Skin.hpp) 一一对应，**两者必须同步修改**。
> 编码约定见 [cpp-typle.md](cpp-typle.md)。

## 1. 概述

一套皮肤 = 一个目录 + 一个 `skin.json` + 若干 PNG。目录名就是皮肤标识（`SkinSpec::id`），
持久化只存这个标识。app 里有两种皮肤来源：

| 来源 | 位置 | 说明 |
|---|---|---|
| 内置 | Qt 资源 `:/skins/<id>/`，源码在 `assets/skins/<id>/` | 随程序分发，用户不可改 |
| 用户 | `%LOCALAPPDATA%\my_dock\skins\<id>\` | 用户自己放进去的皮肤 |

- **同名时用户目录优先**：用户在用户目录放一个 `default` 就能覆盖内置观感。
  用户皮肤加载失败时**不会**回退到内置同名皮肤，而是退回代码内置的 Default 皮肤并记日志，
  避免「用户以为改的是内置皮肤」的歧义。
- 解析顺序：先找用户目录，再找内置资源；都没有时退回 Default。
- 热加载：`SkinManager` 用 `QFileSystemWatcher` 监视用户皮肤目录、每套用户皮肤目录
  （一层）以及各目录里的 `skin.json` 文件本身 —— Windows 上监视目录只跟踪子项增删，
  改已有文件内容收不到通知，所以文件要单独挂监视。收到变化后延迟 300 ms 重新加载当前皮肤；
  正在使用的皮肤目录被删掉时退回 Default（停留在 Default，直到用户重新选择）。
- 皮肤目录里的其他文件（README、PSD 等）会被忽略，不做校验。

```
assets/skins/<id>/
├── skin.json
├── background/
│   ├── bottom-left.png
│   ├── bottom-middle.png
│   └── bottom-right.png
└── ...
```

## 2. 顶层字段

`skin.json` 顶层必须是 JSON 对象。

| 键 | 类型 | 默认值 | 取值范围 | 说明 |
|---|---|---|---|---|
| `schema` | int | `1` | 仅支持 `1` | 格式版本；不是 1 时记 warning，仍按 1 解析 |
| `id` | string | 目录名 | 1–64 字符 | 与目录名不一致时以目录名为准，并记 warning |
| `name` | string | 等于 `id` | 1–64 字符 | 右键菜单里显示的名字（`SkinSpec::displayName`） |
| `opacity` | int | `100` | 0–100 | 背景不透明度百分比 |
| `backdrop` | string | `"none"` | `none` / `acrylic` | 背景模糊方式，见 §7 |

`opacity` 是皮肤自带的基准值，用户通过右键菜单调的档位由 `SkinManager` 写回
`SkinSpec::opacity`，不落进 `skin.json`。

## 3. `metrics`：尺寸与间距

全部为逻辑像素（Qt 会在高 DPI 下自动缩放，皮肤不要自行乘缩放因子）。

| 键 | 类型 | 默认值 | 取值范围 | 对应字段 |
|---|---|---|---|---|
| `mainAxisPadding` | int | `16` | 0–96 | 主轴两端内边距 |
| `crossAxisPadding` | int | `12` | 0–96 | 交叉轴两端内边距（dock 条厚度方向） |
| `iconSpacing` | int | `12` | 0–96 | 相邻图标间距 |
| `cornerRadius` | int | `18` | 0–48 | 背景圆角；图片皮肤也在绘制时按此值统一裁剪，改设置立即生效 |
| `borderWidth` | int | `1` | 0–4 | 颜色绘制的边框宽度，0 表示不描边 |
| `hoverInset` | int | `4` | 0–16 | 悬停高亮相对图标矩形的外扩量 |
| `hoverRadius` | int | `10` | 0–48 | 悬停高亮圆角 |
| `separatorInset` | int | `8` | 0–48 | 间隔符两端相对图标矩形的内缩量 |

主轴 = 图标排列方向（水平 dock 的 x、竖直 dock 的 y）。`mainAxisPadding` 与
`crossAxisPadding` 分别对应 `dock::DockLayout::Metrics` 的 `horizontalPadding`
与 `verticalPadding`。

## 4. `backgrounds`：三段式背景

四个方向各一组，一组三段：

```json
"backgrounds": {
    "bottom": {"left": "background/bottom-left.png",
               "middle": "background/bottom-middle.png",
               "right": "background/bottom-right.png",
               "fill": "stretch"},
    "top":    {"left": "", "middle": "", "right": "", "fill": "stretch"},
    "left":   {"left": "", "middle": "", "right": "", "fill": "stretch"},
    "right":  {"left": "", "middle": "", "right": "", "fill": "stretch"}
}
```

| 键 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `left` / `middle` / `right` | string | `""` | 相对皮肤目录的 PNG 路径；空串表示没有 |
| `fill` | string | `"stretch"` | `stretch`（中段拉伸）或 `tile`（中段平铺） |

### 4.1 三段语义

- 水平 dock（底/顶）：`left` / `right` 是屏幕左右两端，`middle` 是中间可伸缩段。
- 竖直 dock（左/右）：`left` 是主轴起始端（上端），`right` 是结束端（下端），
  `middle` 是中间可伸缩段。
- 绘制尺寸：两端图片**宽度固定**（取图片自身宽度），交叉轴拉伸到 dock 条厚度；
  中段按 `fill` 平铺或拉伸。整条背景高度（或竖边的宽度）= dock 条厚度。

### 4.2 方向回退规则

皮肤可以只给部分方向配图，缺图方向按下面顺序推导（在 `SkinPainter` 内实现）：

1. 该方向三段齐全 → 用该方向自己的图片。
2. 否则以 **bottom** 为基准：
   - `top` = bottom 三段**垂直翻转**；
   - `left` = bottom 三段**顺时针旋转 90°**；
   - `right` = bottom 三段**逆时针旋转 90°**。
3. bottom 也不齐全 → 该方向**按颜色绘制**（忽略其他方向的图片）。

旋转/翻转只改变位图方向，不改变 `fill`（继承基准方向）。旋转前后「外侧边」
（贴屏幕边缘的那条边）必须对应，这样圆角才会落在屏幕外侧。

> 圆角落在哪些角上：端段图片按**方角**生成（`scripts/make-skins.ps1` 的 `Radius` 为 0），圆角由绘制层按 `cornerRadius` 统一裁剪，\n> 因此四套内置皮肤与非自定义皮肤改「圆角」时都会一起变。
> 内置皮肤由 `scripts/make-skins.ps1` 生成，两端各圆两个角、中段不圆角，拼起来就是
> 一条四角圆润的条；只圆外侧角会让朝屏幕内侧的两个角是直角，dock 看起来只有两个角是圆的。

> 副作用：`right` 由「逆时针旋转 90°」得到，旋转会把基准方向的**起始段带到下方**，
> 也就是竖直条上三段顺序与 `left` 方向相反。两端图片在对角上互为镜像的皮肤看不出差别
> （内置 4 套皮肤都是这种情况）；如果自定义皮肤的两个端头有明显不对称的图案，请按此
> 预期设计，或直接给 `right` 方向单独配一套图片。

## 5. `colors`：各状态颜色

颜色写法：`"#RRGGBB"` 或 `"#AARRGGBB"`（Alpha 在前，与 `QColor::HexArgb` 一致）。
不带 Alpha 时按不透明处理。非法字符串用默认值并记 warning。

| 键 | 默认值 | 用途 |
|---|---|---|
| `background` | `#CD121216` | dock 背景填充（无背景图片时使用） |
| `border` | `#26FFFFFF` | dock 边框 |
| `hover` | `#1AFFFFFF` | 悬停 / 选中高亮底色 |
| `separator` | `#3CFFFFFF` | 间隔符线条 |
| `text` | `#FFE6E6EB` | 主文字（图标名、菜单项） |
| `textDim` | `#B4A0A0AA` | 次要文字（占位提示、禁用项） |
| `panelBackground` | `#D7121216` | 弹出面板背景（文件夹菜单、窗口预览条） |
| `panelBorder` | `#26FFFFFF` | 弹出面板边框 |
| `selection` | `#34FFFFFF` | 启动台选中项底色 |
| `placeholder` | `#1EFFFFFF` | 启动台图标未预热时的占位块 |
| `label` | `#EBF2F2F6` | 启动台图标名文字 |
| `labelShadow` | `#AA000000` | 启动台图标名阴影 |
| `emptyText` | `#BEECECF2` | 启动台空结果提示文字 |
| `pageDot` | `#6EFFFFFF` | 启动台分页点（未选中） |
| `pageDotActive` | `#EBFFFFFF` | 启动台分页点（当前页） |
| `wallpaperFallbackTop` | `#F022242A` | 壁纸不可用时渐变底色（上） |
| `wallpaperFallbackBottom` | `#F80A0B0E` | 壁纸不可用时渐变底色（下） |

`opacity` 的叠加方式：颜色绘制的实际 Alpha = `round(color.alpha() * opacity / 100)`；
图片背景按 `QPainter::setOpacity(opacity / 100.0)` 绘制（与调用方已有透明度相乘）。
折叠子菜单、窗口预览条与启动台这些直接用 `QPainter` 画颜色的窗口，用
`render::blendedOpacity()` 做同一套折算，因此换档位对它们同样生效。

## 6. `runDot`：运行指示

```json
"runDot": {"kind": "dot", "color": "#DCFFFFFF", "image": "", "size": 4, "offset": 6}
```

| 键 | 类型 | 默认值 | 取值范围 | 说明 |
|---|---|---|---|---|
| `kind` | string | `"dot"` | `dot` / `image` | 圆点或图片 |
| `color` | color | `#DCFFFFFF` | — | 圆点颜色（`image` 模式忽略） |
| `image` | string | `""` | — | 图片路径（`dot` 模式忽略），`image` 模式必填 |
| `size` | int | `4` | 1–32 | 圆点直径或图片边长 |
| `offset` | int | `6` | 0–32 | 图标矩形外缘到运行点中心的距离，沿**屏幕外侧**方向 |

`kind` 为 `image` 但 `image` 为空/不存在时，退回 `dot` 并记 warning。

> 已知代价：`image` 模式的图片在**换肤后的第一帧**才加载并缓存（之后只贴图），
> 这一帧的加载发生在绘制路径里。内置 4 套皮肤都用 `dot` 模式，不受影响；
> 自定义皮肤若用 `image`，建议把图片做小（≤ 32×32）。

## 7. `backdrop`：背景模糊

- `none`：不调用任何系统模糊。
- `acrylic`：Win11 22H2+ 用 `DWMWA_SYSTEMBACKDROP_TYPE`，旧系统退回
  `SetWindowCompositionAttribute`；系统不支持或调用失败时**退回纯色半透明**，
  不报错、不阻塞启动（见 `win::WindowBackdrop`）。

## 8. 校验规则

加载器（`render::SkinLoader`）按下面顺序校验，任何一项失败都只降级该字段或该方向，
不抛异常、不让 dock 启动失败：

1. 文件缺失 / JSON 解析失败 / 顶层不是对象 → 整体加载失败，退回 Default 皮肤，`error` 写明原因。
2. 未知键 → 忽略。
3. 类型不符（例如 `opacity` 写成字符串）→ 用默认值，记 warning。
4. 数值越界 → **截断**到取值范围（clamp），记 warning。
5. 颜色字符串非法 → 用默认值，记 warning。
6. 图片路径：
   - 必须是相对路径；
   - 规范化后不得跳出皮肤目录（拒绝 `..` 逃逸与绝对路径）；
   - 只接受 `.png` 扩展名；
   - 文件不存在或为空 → 该方向整组图片作废（按颜色绘制），记 warning。
7. 某方向只配了 1–2 段 → 该方向整组作废（当成空），记 warning。

## 9. 完整示例

```json
{
  "schema": 1,
  "id": "default",
  "name": "默认",
  "opacity": 100,
  "backdrop": "none",
  "metrics": {
    "mainAxisPadding": 16,
    "crossAxisPadding": 12,
    "iconSpacing": 12,
    "cornerRadius": 18,
    "borderWidth": 1,
    "hoverInset": 4,
    "hoverRadius": 10,
    "separatorInset": 8
  },
  "backgrounds": {
    "bottom": {
      "left": "background/bottom-left.png",
      "middle": "background/bottom-middle.png",
      "right": "background/bottom-right.png",
      "fill": "stretch"
    }
  },
  "colors": {
    "background": "#CD121216",
    "border": "#26FFFFFF",
    "hover": "#1AFFFFFF",
    "separator": "#3CFFFFFF",
    "text": "#FFE6E6EB",
    "textDim": "#B4A0A0AA",
    "panelBackground": "#D7121216",
    "panelBorder": "#26FFFFFF",
    "selection": "#34FFFFFF",
    "placeholder": "#1EFFFFFF",
    "label": "#EBF2F2F6",
    "labelShadow": "#AA000000",
    "emptyText": "#BEECECF2",
    "pageDot": "#6EFFFFFF",
    "pageDotActive": "#EBFFFFFF",
    "wallpaperFallbackTop": "#F022242A",
    "wallpaperFallbackBottom": "#F80A0B0E"
  },
  "runDot": {"kind": "dot", "color": "#DCFFFFFF", "image": "", "size": 4, "offset": 6}
}
```

## 10. 与代码的对应关系

| 文件 | 职责 |
|---|---|
| `src/render/Skin.hpp` | 数据结构（本文件的类型化版本） |
| `src/render/SkinLoader.*` | 读 JSON、校验、降级、扫描皮肤目录 |
| `src/render/SkinPainter.*` | 三段式绘制、方向回退、缓存 |
| `assets/skins/**` | 4 套自绘皮肤与生成脚本 |
| `src/render/SkinManager.*` | 当前皮肤、热加载、`skinChanged` 信号 |
| `src/core/DockSettings.hpp` | `skin` / `cornerRadius` / `opacity` 持久化 |
