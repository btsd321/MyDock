# 窗口视觉规范（UI Style）

本文件定义 my_dock 对话框与面板的视觉令牌与组件用法。令牌由 `src/ui/common/UiStyle.hpp`
从当前皮肤派生，组件只认语义名（surface / text / accent），不直接读 `SkinSpec`。

## 1. 为什么有这一层

dock 主体是自绘的，但设置对话框、应用中心、图标选择器长期是 Qt 默认控件堆叠：没有层级、
没有统一间距，深色皮肤下输入框与按钮的对比度不足。这一层把「看起来一致」变成可执行的规则：

- 颜色只从皮肤派生，换肤（含 4 套内置皮肤与用户皮肤）自动跟随；
- 圆角 / 间距 / 字号固定成刻度，不在各对话框里手写像素；
- 组件自绘，避免 QSS 在深色皮肤上的圆角锯齿与子控件渗透。

## 2. 令牌

| 令牌 | 含义 | 取值来源 |
|---|---|---|
| `window` | 窗口底（surface 0） | `colors.panelBackground` × `opacity` |
| `card` | 卡片 / 分组底（surface 1） | `window` 向 `text` 混 5%（浅色皮肤）或 7%（深色） |
| `cardHover` | 输入框 / 悬停底（surface 2） | `window` 向 `text` 混 10% / 13% |
| `border` | 分隔线与卡片描边 | `colors.panelBorder`（缺省退回 `border`） |
| `text` / `textDim` | 主 / 次文字 | `colors.text` / `colors.textDim` |
| `accent` | 强调色（选中、焦点环） | `colors.selection`（缺省 `#58C8E8`） |

| 刻度 | 值 | 用途 |
|---|---|---|
| `radiusWindow` | 14 | 对话框外框 |
| `radiusCard` | 10 | 设置卡片 |
| `radiusControl` | 8 | 输入框、按钮、分段选择器 |
| `space1…space5` | 4 / 8 / 12 / 16 / 24 | 控件内、控件间、卡片内、卡片间、页边距 |
| `titleSize` / `sectionSize` / `bodySize` / `captionSize` | 20 / 15 / 13 / 12 | 页标题 / 分组标题 / 正文 / 辅助 |

字体：`Segoe UI Variable Text`，回退 `Microsoft YaHei UI`；标题 `DemiBold`，正文 `Normal`。

## 3. 组件

| 组件 | 文件 | 用途 |
|---|---|---|
| `PageHeader` | `src/ui/common/PageHeader.hpp` | 页标题 + 说明 + 右侧主操作，底部 1 px 分隔线 |
| `SettingCard` | `src/ui/common/SettingCard.hpp` | 分组卡片：标题、说明、`contentLayout()` |
| `SegmentedControl` | `src/ui/common/SegmentedControl.hpp` | 2–5 段单选；鼠标 / ←→ / Home / End，发 `currentChanged` |
| `EmptyState` | `src/ui/common/EmptyState.hpp` | 居中图标 + 说明 + 可选主按钮，发 `actionTriggered` |

统一用法：

```cpp
auto* header = new ui::PageHeader(this);
header->setStyle(ui::uiStyleFromSkin(skin));
header->setTitle(QStringLiteral("Dock 设置"));
header->setSubtitle(QStringLiteral("外观、行为与快捷键"));

auto* card = new ui::SettingCard(this);
card->setStyle(style);
card->setTitle(QStringLiteral("外观"));
card->contentLayout()->addWidget(skinRow);
```

换肤时对已创建控件重新 `setStyle()` 即可，不需要重建。

## 4. 规则

- **一个页面一个 `PageHeader`**，标题不超过 12 个汉字，说明一句话。
- **一组相关设置一张 `SettingCard`**；卡片之间用 `space4`，不要靠空行分隔。
- 主要操作放页头右侧或卡片底部右对齐；一页最多一个强调色按钮。
- 文案用动词短语（「保存更改」），不用「提交」；空态说明要给出下一步。
- 键盘可达：所有可点控件必须能 Tab 到达，焦点环 2 px 强调色；分段选择器支持方向键。
- 不做逐项入场动画；只有页面切换做 160 ms 淡入（`QGraphicsOpacityEffect` 可选，默认关闭）。

## 5. 验收

1. 4 套内置皮肤各截图一次：卡片、文字、描边在浅色皮肤下不丢失对比度。
2. `ctest -L widget` 中 `tst_uikit` 通过；分段选择器越界钳制与信号计数有断言。
3. 150% DPI 下截图检查圆角与 1 px 线不发虚。
4. 不在 `paintEvent` 里创建 `QFont` / 读文件；颜色计算只在 `setStyle()`。
