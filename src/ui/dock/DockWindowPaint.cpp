/**
 * @file   DockWindowPaint.cpp
 * @brief  Dock 的绘制与皮肤应用：皮肤 metrics、背景合成、图标贴图与缓存预热。
 *
 * @details
 * `DockWindow` 的成员函数按职责拆成多个编译单元（单文件 600 行上限，见 docs/cpp-typle.md）：
 * - `DockWindow.cpp`：生命周期、几何、鼠标与隐藏动画（窗口本体）；
 * - 本文件：`applySkin()`（皮肤 → 版面 metrics）、`applyBackdrop()`、`paintEvent()`、
 *   `drawItem()` 与 `warmIconCache()`；
 * - `DockWindowMenu.cpp`：右键菜单与设置 / 图标对话框入口；
 * - `DockWindowSystem.cpp`：条目增删、启动、回收站、桌面图标等系统集成；
 * - `DockWindowHost.cpp`：小部件宿主、全局热键与快捷键动作。
 *
 * @warning `paintEvent()` 每帧调用：只贴缓存位图与预格式化字符串，
 *          禁止在绘制路径里读图、分配画布或格式化字符串。唯一例外是帧率自适应降档
 *          （`notePaintCost()`）——它只在连续慢帧真正触发降档时记一条 info 日志，很罕见。
 */

#include <QElapsedTimer>
#include <QPainter>
#include <QPixmap>
#include <QtMath>
#include <algorithm>
#include <utility>

#include "core/ItemClassTraits.hpp"
#include "dock/DockLayout.hpp"
#include "render/SkinPainter.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DropIndicatorPainter.hpp"
#include "win/system/WindowBackdrop.hpp"

namespace my_dock::ui
{
namespace
{
/// 单个条目最多预热的尺寸档位数（未放大尺寸 … 放大上限）。
/// 超出就按等步长抽样：未覆盖的中间尺寸首次悬停各多一次解码并写入缓存，之后命中
constexpr qint32 kWarmIconSizeSteps = 32;
}  // namespace

void DockWindow::applySkin()
{
    const render::SkinSpec& skin = m_skinManager.skin();

    // 换皮肤必然换缓存键：setSkin() 同时清空背景与运行点图片缓存
    m_skinPainter.setSkin(skin);

    // 版面参数：用户在 Dock 设置里的选择优先，皮肤只提供交叉轴内边距与默认值
    const core::DockSettings& settings = m_model.settings();
    dock::DockLayout::Metrics metrics;
    metrics.iconSize = settings.iconSize;
    // -1 表示跟随皮肤（皮肤里给的是设计值，用户没改过就沿用）
    metrics.spacing = settings.iconSpacing >= 0 ? settings.iconSpacing : skin.metrics.iconSpacing;
    metrics.horizontalPadding =
        settings.mainAxisPadding >= 0 ? settings.mainAxisPadding : skin.metrics.mainAxisPadding;
    metrics.verticalPadding = skin.metrics.crossAxisPadding;
    metrics.magnifyScale = 1.0 + static_cast<qreal>(settings.magnifyPercent) / 100.0;
    m_layout = dock::DockLayout(metrics);
    m_layout.setOrientation(dock::DockLayout::orientationFor(dockEdge()));
    // 分隔符比图标窄：哪些下标是分隔符要告诉布局，否则它按整格宽度算几何
    m_layout.setDividerIndexes(dividerIndexes());

    // 预览条与启动台跟随换色
    m_thumbnail.setSkin(skin);
    m_launchPad.setSkin(skin);
    m_launchPad.setDockEdge(dockEdge());

    // 文件夹子菜单可能正开着：只换配色，不打断用户的菜单操作
    if (m_folderMenu != nullptr)
    {
        m_folderMenu->setSkin(skin);
    }

    // 亚克力只在窗口可见时设置：winId() 会强制创建原生窗口
    if (isVisible())
    {
        applyBackdrop();
    }

    // 版面参数（图标边长 / 间距 / 两侧内边距 / 放大倍率 / 停靠边）没变时不必重算几何：
    // 透明度档位与纯配色热加载都走这条便宜路径。停靠边必须纳入比较，否则在设置里改
    // 「停靠位置」只会换布局方向、窗口还留在旧的屏幕边上；放大倍率也要比，否则
    // 新的放大档位没有预热，首次悬停会在绘制路径里解析图标
    const bool layoutUnchanged =
        m_layoutMetricsValid && m_layoutMetrics.iconSize == metrics.iconSize &&
        m_layoutMetrics.spacing == metrics.spacing &&
        m_layoutMetrics.horizontalPadding == metrics.horizontalPadding &&
        m_layoutMetrics.verticalPadding == metrics.verticalPadding &&
        qFuzzyCompare(m_layoutMetrics.magnifyScale, metrics.magnifyScale) &&
        m_layoutEdge == dockEdge();
    // m_layoutMetrics 只用于「版面是否变化」的比较：m_layout 上面已经换成新参数，
    // 预热读的是 m_layout::contentHeight()，不会再用到上一版内边距
    m_layoutMetrics = metrics;
    m_layoutMetricsValid = true;
    m_layoutEdge = dockEdge();
    if (layoutUnchanged)
    {
        // setSkin() 已清空背景缓存：在绘制路径之外重新合成一次（按量化长度，
        // 与逐帧增长的绘制路径同一口径），再按当前放大强度重算本帧布局
        warmBackgroundForFrame(m_visibleRect.isEmpty() ? rect() : m_visibleRect);
        updateMagnifyFrame();
    }
    else
    {
        // 内边距变了，窗口尺寸与图标矩形都要重算（内部会预热图标与背景位图）
        updateScreenGeometry();
    }
    // 皮肤转发给宿主：小部件窗口由宿主进程创建，dock 只负责把「哪套皮肤 + 用户覆盖值」告诉它
    pushSkinToHost();
    update();
    // 皮肤加载失败会被 SkinManager 静默退回 Default：这里补一条一次性提示，
    // 否则用户只会看到「换了皮肤没反应」，日志里才有原因
    const QString skinError = m_skinManager.lastError();
    if (!skinError.isEmpty() && !m_skinErrorShown)
    {
        m_skinErrorShown = true;
        showTransientHint(tr("皮肤加载失败：%1，已退回默认皮肤").arg(skinError));
    }
}

QSet<qsizetype> DockWindow::dividerIndexes() const
{
    QSet<qsizetype> indexes;
    const QList<core::DockItem>& items = m_model.items();
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        if (core::traitsOf(items.at(index).itemClass).paintsAsDivider)
        {
            indexes.insert(index);
        }
    }
    return indexes;
}

void DockWindow::applyBackdrop()
{
    if (!isVisible())
    {
        return;
    }

    const qintptr handle = static_cast<qintptr>(winId());
    // 亚克力是可选效果：enableAcrylic() 内部按系统能力依次尝试 DWM 系统背景与
    // SetWindowCompositionAttribute 回退，失败返回 false 时静默退回纯色半透明
    if (m_skinManager.skin().backdrop == render::BackdropKind::Acrylic)
    {
        if (!win::WindowBackdrop::enableAcrylic(handle))
        {
            qCInfo(lcDock) << "acrylic backdrop unavailable, falling back to skin colors";
        }
        return;
    }
    win::WindowBackdrop::disable(handle);
}

void DockWindow::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)  // 透明窗口每次整块重绘，忽略局部区域

    // 帧节奏的起点：requestFrameRepaint() 按「距上一帧多久」决定下一帧何时画
    m_frames.markPainted();

    // 帧成本只喂给帧率自适应：读一次单调时钟即可，不分配、不格式化
    QElapsedTimer frameClock;
    frameClock.start();

    // 下面这套探针只在 mydock.paint 调试日志开启时才记录与输出，平时不做任何格式化
    m_frameProbe.beginFrame();

    {
        // 独立作用域：QPainter 析构（end）也计入本帧耗时
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        // 背景：皮肤驱动的三段式贴图，没有图片的皮肤按圆角加颜色绘制。
        // 悬停放大时窗口逐帧变长，按精确尺寸缓存会每帧重新合成（读图 + 全尺寸画布），
        // 因此背景按 kBackgroundQuantumPx 量化缓存、再沿主轴拉伸到当前宽度：
        // 逐帧成本只剩一次 drawPixmap，合成只发生在 updateMagnifyFrame() 的预热里
        const QRect frameRect = rect();
        const bool horizontal = m_layout.orientation() == Qt::Horizontal;
        const qint32 quantized =
            quantizedBackgroundLength(horizontal ? frameRect.width() : frameRect.height());
        const QSize cachedSize =
            horizontal ? QSize(quantized, frameRect.height()) : QSize(frameRect.width(), quantized);
        const qreal dpr = devicePixelRatioF();
        if (cachedSize == frameRect.size())
        {
            m_skinPainter.paintBackground(painter, frameRect, dockEdge(), dpr);
        }
        else
        {
            m_skinPainter.paintBackgroundStretched(painter, frameRect, cachedSize, dockEdge(), dpr);
        }

        const qsizetype count = itemCount();
        // 本帧的倍率与位移已由 updateMagnifyFrame() 算好（成员 m_frameLayout），
        // 这里不再重算布局：绘制路径只读缓存、只做一次矩形变换
        // 拖动中的条目最后画：它要压在被让位的邻居之上，才有"拿起来了"的观感
        const qsizetype draggedIndex = (m_dragging ? m_pressIndex : -1);
        for (qsizetype index = 0; index < count; ++index)
        {
            if (index == draggedIndex)
            {
                continue;
            }
            drawItem(painter, index);
        }
        if (draggedIndex >= 0 && draggedIndex < count)
        {
            drawItem(painter, draggedIndex);
        }

        // 外部拖入的落点提示：插入位虚框（其后的图标已按让位偏移画开），
        // 或容器图标（Folder / 启动台）上的高亮环与「＋」角标。两者都只读预存状态，不重算布局
        DropIndicatorState dropState;
        dropState.active = m_drop.indicatorActive();
        dropState.insertMode = m_drop.insertMode();
        dropState.insertIndex = m_drop.insertIndex();
        dropState.badgeIndex = m_drop.badgeIndex();
        dropState.open = m_drop.animation().open();
        paintDropPlaceholder(painter, m_layout, rect(), itemCount(), dropSlotStride(), dropState,
                             m_skinPainter.skin());
        paintDropTargetBadge(painter, m_layout, itemCount(), dropState, m_skinPainter);
    }

    // 帧率自适应：只在让位动画期间采样，连续超预算时 notePaintCost() 会降一档
    notePaintCost(static_cast<qint32>(frameClock.nsecsElapsed() / 1000000));
    // 采样写入探针的预分配缓冲：绘制路径内零分配、零 IO，批量输出在定时器里完成
    m_frameProbe.endFrame();
}

void DockWindow::drawItem(QPainter& painter, qsizetype index)
{
    const qsizetype count = itemCount();
    // 每个条目始终画在自己的格子上；内部拖动的让位由 m_drop.animation().offsets() 缓动出来，
    // 松手后的落位再用 FLIP 接回新版面（见 commitDragReorder）
    QRect iconRect = m_layout.iconRect(index, count);
    if (iconRect.isEmpty())
    {
        return;
    }
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    // 本帧窗口按起点侧增长左移了 m_frameLeadingShift：静止矩形要补回同样的像素，
    // 否则放大后的图标会相对窗口整体偏一段（内核的 offset 是相对静止中心的）
    if (m_frameLeadingShift != 0)
    {
        iconRect.translate(horizontal ? QPoint(m_frameLeadingShift, 0)
                                      : QPoint(0, m_frameLeadingShift));
    }
    // 让位的偏移（外部拖入的插位、内部拖动换位、松手后的 FLIP 残余）：沿主轴平移。
    // 四舍五入与 translate，不在绘制路径里重算布局
    // （拖拽期间放大强度为 0，所以这里的让位平移与放大 offset 不会双算）
    const QList<qreal>& dropOffsets = m_drop.animation().offsets();
    const qint32 dropShift = (index < dropOffsets.size()) ? qRound(dropOffsets.at(index)) : 0;
    const QPoint dropDelta = horizontal ? QPoint(dropShift, 0) : QPoint(0, dropShift);
    if (dropShift != 0)
    {
        iconRect.translate(dropDelta);
    }
    const bool dragged = m_dragging && index == m_pressIndex;
    if (dragged && m_dragCursorMain >= 0)
    {
        // 只沿主轴平移：交叉轴位置不变，图标不会跳出 dock 条
        const qint32 delta = m_dragCursorMain - m_layout.mainAxis(m_pressPosition);
        iconRect.translate(horizontal ? QPoint(delta, 0) : QPoint(0, delta));
    }

    // 放大变换：主轴按 offset 平移、两轴按 scale 缩放。分隔符的 scale 恒为 1，
    // 因此它只跟着邻居平移、不会被拉粗
    const qreal scale = m_frameLayout.scales.value(index, 1.0);
    const qreal offset = m_frameLayout.offsets.value(index, 0.0);
    const QRect drawRect = dock::magnifiedItemRect(iconRect, scale, offset, m_layout.orientation());
    if (drawRect.isEmpty())
    {
        return;
    }

    const core::DockItem& item = m_model.items().at(index);
    const Qt::Edge edge = dockEdge();

    // 只画分隔线的类型：不参与命中，也不做悬停高亮
    if (core::traitsOf(item.itemClass).paintsAsDivider)
    {
        // 间隔符沿交叉轴：水平 dock 画竖线、竖直 dock 画横线，主轴居中、两端按皮肤内缩
        m_skinPainter.paintSeparator(painter, drawRect, edge);
        return;
    }

    // 图标位图按缩放后的边长取：预热档位就是 iconSize × 倍率，与这里同口径
    const qint32 scaledSize = qRound(static_cast<qreal>(m_layout.iconSize()) * scale);

    if (index == m_hoverIndex && !m_drop.externalDragActive())
    {
        // 高亮的外扩量与圆角取自皮肤 metrics（绘制器内部按 hoverInset 外扩）
        m_skinPainter.paintHover(painter, drawRect);
    }

    // 贴预热好的位图：QIcon::paint 每帧都会重新缩放源图，是绘制耗时的主要来源。
    // 未命中时调用 pixmap() 写入缓存再贴图（首次鼠标悬停只发生一次），保证图标不缺失
    const qreal dpr = painter.device()->devicePixelRatioF();
    // 内置矢量图标（电源 / 设置等）按皮肤文字色染色，浅色皮肤上才是深色描边
    const QRgb tint = menuTextColor(m_skinManager.skin()).rgba();
    QPixmap pixmap =
        m_iconCache.pixmap(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint);
    if (pixmap.isNull() &&
        !m_iconCache.contains(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint))
    {
        // 预热没覆盖到的尺寸（例如悬停中途改了图标边长）：补一次并写入缓存；
        // 解析失败也会留下负缓存，后续帧不会重复打 shell
        m_iconCache.warm(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint);
        pixmap =
            m_iconCache.pixmap(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint);
    }
    if (pixmap.isNull())
    {
        m_iconLoader.icon(item.target, item.iconPath, item.itemClass, tint)
            .paint(&painter, drawRect, Qt::AlignCenter);
    }
    else
    {
        const QSizeF logical = pixmap.deviceIndependentSize();
        const QPointF topLeft(static_cast<qreal>(drawRect.x()) +
                                  (static_cast<qreal>(drawRect.width()) - logical.width()) / 2.0,
                              static_cast<qreal>(drawRect.y()) +
                                  (static_cast<qreal>(drawRect.height()) - logical.height()) / 2.0);
        painter.drawPixmap(topLeft, pixmap);
    }

    // 运行指示点：只给已固定的 App 条目在交叉轴的屏幕外侧画一个小圆点（样式取自皮肤）
    if (m_model.settings().showRunDot && isItemRunning(item))
    {
        // 几何与绘制都用绘制器手里那一份皮肤，避免两处各自取 spec 后不一致
        const render::SkinSpec& skin = m_skinPainter.skin();
        // 圆心位置由 DockLayout 按停靠边算，绘制层只在给定矩形里画圆或贴图。
        // 基准必须是**变换后**的 drawRect：图标放大后未放大的矩形会被整个盖住，
        // 圆点就画进图标里了
        const QRect dotRect =
            m_layout.runDotRect(drawRect, edge, skin.runDot.size, skin.runDot.offset);
        m_skinPainter.paintRunDot(painter, dotRect, dpr);
    }
}

void DockWindow::warmIconCache()
{
    // 悬停放大时 scaledSize 落在 [iconSize, iconSize × 上限倍率] 内，这里把常用的
    // 尺寸档位提前生成，paintEvent 只做缓存查找。已缓存的档位再次调用只是一次哈希查找
    const qreal dpr = devicePixelRatioF();
    // 像素比变化（跨屏移动、系统缩放调整）时清掉旧 DPR 对应的位图，防止缓存单调增长
    m_iconCache.syncDevicePixelRatio(dpr);
    const qint32 minSize = m_layout.iconSize();
    // 预热到「用户设置的放大倍率」「硬上限」「dock 条厚度允许的上限」三者较小值。
    // 逐帧强度只会在 [0,1] 之间插值，峰值必然不超过配置倍率，所以按配置倍率预热一次即可，
    // 不要每帧重算档位（那会在绘制路径里现解析图标）
    const qreal settingsScale = 1.0 + static_cast<qreal>(m_model.settings().magnifyPercent) / 100.0;
    const qreal byThickness =
        static_cast<qreal>(m_layout.contentHeight()) / static_cast<qreal>(minSize);
    const qreal maxScale =
        std::min({settingsScale, dock::DockLayout::kMaxMagnifyScale, byThickness});
    const qint32 maxSize = qCeil(static_cast<qreal>(minSize) * maxScale);
    // 档位多时等步长抽样（不逐像素铺满）：未覆盖的中间尺寸首次悬停各多一次解码并写入
    // 缓存，之后命中；IconWarmCache 没有条目上限，按每像素预热会让缓存随倍数平方增长
    const QList<qint32> warmSizes = dock::warmIconSizes(minSize, maxSize, kWarmIconSizeSteps);

    // 图标大小可在设置里反复改：旧档位不会再用，范围变化时整体清空，
    // 否则缓存会随每次拖动单调增长（IconWarmCache 没有条目上限）
    if (m_warmedMinSize != minSize || m_warmedMaxSize != maxSize)
    {
        // 只裁剪尺寸区间外的位图：QIcon 与尺寸无关，整表清空会让每个档位重新走一遍
        // shell 解析；而新旧区间通常只差 1–2 档，整表清空会把还能用的位图也丢掉
        m_iconCache.retainSizeRange(minSize, maxSize);
        m_warmedMinSize = minSize;
        m_warmedMaxSize = maxSize;
    }
    // 与绘制同一口径的描边色：预热与绘制必须用同一个 tint，否则预热全部落空
    const QRgb tint = menuTextColor(m_skinManager.skin()).rgba();
    if (m_lastIconTint != tint)
    {
        // 换肤后文字色变了：旧的染色位图全部作废，否则缓存会按皮肤数量无限增长
        m_iconCache.clear();
        m_lastIconTint = tint;
    }
    for (const core::DockItem& item : m_model.items())
    {
        if (core::traitsOf(item.itemClass).paintsAsDivider)
        {
            continue;
        }
        for (const qint32 size : warmSizes)
        {
            m_iconCache.warm(item.target, item.iconPath, item.itemClass, size, dpr, tint);
        }
    }
}

}  // namespace my_dock::ui
