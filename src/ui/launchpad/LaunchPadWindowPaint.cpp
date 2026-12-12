/**
 * @file   LaunchPadWindowPaint.cpp
 * @brief  启动台窗口的绘制：壁纸铺底、格子与图标、拖放占位格、滚动条。
 *
 * @details
 * 从 LaunchPadWindow.cpp 拆出：整窗重绘（paintEvent）、按格子绘制、拖放虚线占位格与
 * 网格缓存失效。几何计算在 `LaunchPadWindowInteraction.cpp`，这里只负责画。
 *
 * @note 绘制路径不做 IO、不解析图标：图标位图来自预热缓存，缺图时跳过。
 */
#include <QFontMetrics>
#include <QImage>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QtMath>

#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindow_p.hpp"

namespace my_dock::ui
{
void LaunchPadWindow::paintEvent(QPaintEvent* event)
{
    // 透明窗口整块重绘：Qt 已按更新区域裁剪画笔，这里不需要再读 event
    Q_UNUSED(event)
    // 窗口呈现方式下背景是覆盖整窗的 GPU 子控件，窗口自己画出来的内容会被它盖住；
    // 内容改由内容层绘制（层序由控件树决定）。这里只把重绘请求转给它，
    // 这样现有的每一处 update() 都不需要改。
    if (d->m_contentOverlay != nullptr)
    {
        d->m_contentOverlay->update();
        return;
    }
    QPainter windowPainter(this);
    paintContent(windowPainter);
}

void LaunchPadWindow::paintContent(QPainter& painter)
{
    // 第一帧才真正启动入场时钟：showEvent 之后的首帧可能被版面/索引/壁纸拖慢，
    // 提前起表会让动画在不可见时先走掉一截，看起来像「闪几下直接到终点」。
    // 只在入场阶段吃这个标记：退场先于首帧开始时（用户开完立刻关）不能重启动画时钟
    if (d->m_slidePending && d->m_slidePhase == SlidePhase::Opening)
    {
        d->m_slidePending = false;
        d->m_slideElapsedMs = 0;
        d->m_slideClock.restart();
        d->m_slideTimer.start();
    }

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // 输入不透明底（必须每帧画、必须铺满整窗）：Windows 的透明顶层窗口按像素 alpha 做命中
    // 测试，alpha 完全为 0 的像素会把鼠标消息直接透给下层窗口。背景不透明度调到 0 时整屏都是
    // alpha 0，用户于是能「穿透」启动台点到桌面上被盖住的图标 / 窗口 —— 这与「启动台显示期间
    // 禁止操作下面的东西」正好相反。这里先铺一层 alpha = 1 的底色：肉眼完全看不出（1/255），
    // 但每个像素都不再是完全透明，命中测试就回到本窗口。
    // 用 CompositionMode_Source 直接替换像素（含上一帧残留）：窗口设了 WA_NoSystemBackground，
    // 不依赖系统背景是否会清屏，也不会出现「上一帧的不透明壁纸叠在底色上」。
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), QColor(0, 0, 0, kInputFloorAlpha));
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

#if defined(MYDOCK_TESTING)
    // 每次绘制先复位：本次若走兜底渐变，用例应当读到 -1 而不是上一次壁纸的不透明度
    d->m_lastPaintedBackgroundOpacity = -1;
#endif  // MYDOCK_TESTING

    paintBackdrop(painter);
    paintCells(painter);
    if (d->m_filtered.isEmpty())
    {
        paintEmptyState(painter);
    }
}

QRect LaunchPadWindow::paintClipRect() const
{
    if (d->m_slidePhase != SlidePhase::Idle)
    {
        // 滑入滑出时格子会跨到网格区外，裁剪整窗才能看到「从 dock 边滑进来」
        return rect();
    }
    if (d->m_dropInsertion >= 0 && d->m_cellSize.height() > 0 && d->m_gridArea.isValid())
    {
        // 预览期间让位可能把最后一行推出放置区域：把裁剪区向下扩一格，被让位的条目与
        // 末尾追加位的占位格才不会整行被裁掉。放置区域本身没有可见边框，多画一格不改变观感
        return d->m_gridArea.adjusted(0, 0, 0, d->m_cellSize.height());
    }
    return d->m_gridArea;
}

void LaunchPadWindow::drawCell(QPainter& painter, qsizetype pageLocalIndex, bool forceDraw)
{
    // 单页布局：页内下标就是过滤结果里的全局下标
    const qsizetype globalIndex = pageLocalIndex;
    if (globalIndex < 0 || globalIndex >= d->m_filtered.size())
    {
        return;
    }

    // 拖动预览：被拖条目按光标位移跟着走，其余条目按落点平移让位
    const QRect cell = drawnCellRect(pageLocalIndex);
    if (cell.isEmpty() || (!forceDraw && !cell.intersects(paintClipRect())))
    {
        return;
    }

    // 外部拖入期间不画选中 / 悬停高亮：此刻用户关心的是「新图标落在哪」，
    // 高亮只会和虚线占位格抢视线；拖动进入时上层已经清掉这两个状态，这里再兜一道
    const bool externalDropActive = d->m_dropInsertion >= 0;
    if (!externalDropActive && (globalIndex == d->m_selected || pageLocalIndex == d->m_hoverIndex))
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(globalIndex == d->m_selected ? d->m_skin.colors.selection
                                                      : d->m_skin.colors.hover);
        painter.drawRoundedRect(cell.adjusted(1, 1, -1, -1), kCellRadius, kCellRadius);
    }

    const launcher::LaunchEntry& entry = d->m_filtered.at(globalIndex);
    const qint32 iconSize = renderIconExtent();
    // 图标矩形与命中测试 / 角标几何共用一个算法（entryIconRect），三者不会错位
    const QRect iconRect = entryIconRect(pageLocalIndex);

    // 只贴预热好的位图：paintEvent 内绝不做图标解析（shell 解析 + 缩放是毫秒级）。
    // 三种状态统一在这里分流：已缓存 → 贴图；未预热（首帧、滚动后的头一两帧）或
    // 解析失败（负缓存里的空位图）→ 画同尺寸占位方块，等分批预热补齐
    const qreal dpr = devicePixelRatioF();
    // 选定过系统图标的条目走单独缓存；其余仍走 IconWarmCache（含负缓存）
    const QPixmap pixmap = (entry.iconPath.isEmpty() && entry.iconIndex >= 0)
                               ? d->m_indexedIcons.value(entry.id)
                               : d->m_iconCache.pixmap(entry.target, entry.iconPath,
                                                       core::ItemClass::App, iconSize, dpr);
    if (!pixmap.isNull())
    {
        const QSizeF logical = pixmap.deviceIndependentSize();
        const QPointF topLeft(static_cast<qreal>(iconRect.x()) +
                                  (static_cast<qreal>(iconRect.width()) - logical.width()) / 2.0,
                              static_cast<qreal>(iconRect.y()) +
                                  (static_cast<qreal>(iconRect.height()) - logical.height()) / 2.0);
        painter.drawPixmap(topLeft, pixmap);
    }
    else
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(d->m_skin.colors.placeholder);
        painter.drawRoundedRect(iconRect, kCellRadius, kCellRadius);
    }

    if (settings().showNames)
    {
        // 名称：宽度受限时用省略号截断，避免长名字压到相邻格子；
        // 先画一层偏移 1px 的深色阴影再画白字，浅色壁纸上也能看清
        const QRect labelRect(cell.x() + kCellPadH, iconRect.bottom() + 1 + kLabelGap,
                              qMax<qint32>(0, cell.width() - kCellPadH * 2),
                              qMax<qint32>(0, cell.height() - kCellPadV - iconSize - kLabelGap));
        const qint32 labelFlags = Qt::AlignHCenter | Qt::AlignTop;
        const QString name =
            painter.fontMetrics().elidedText(entry.name, Qt::ElideRight, labelRect.width());
        painter.setPen(d->m_skin.colors.labelShadow);
        painter.drawText(labelRect.adjusted(1, 1, 1, 1), labelFlags, name);
        painter.setPen(d->m_skin.colors.label);
        painter.drawText(labelRect, labelFlags, name);
    }

    // 批量编辑角标画在最后：压在图标与名称之上，命中测试也优先于图标本体。
    // 放在 showNames 分支之外：不显示名称时角标同样要画；外部拖入期间一律不画
    if (!externalDropActive)
    {
        drawBadges(painter, pageLocalIndex);
    }
}

void LaunchPadWindow::invalidateDragGridCache()
{
    d->m_dragGridCache = QPixmap();
    d->m_dragGridCacheKey = 0;
}

void LaunchPadWindow::drawDragGrid(QPainter& painter)
{
    if (!d->m_dragActive || d->m_cellSize.width() <= 0 || d->m_cellSize.height() <= 0 ||
        d->m_flowColumns < 1 || d->m_gridArea.isEmpty())
    {
        return;
    }
    // 网格里每个格子长得一样：只缓存「一个格子」的小位图，每帧按格子贴图。
    // 这样既不逐帧重画上百个虚线圆角，也不会为了缓存整块网格分配几十 MB
    const quint32 key = static_cast<quint32>(d->m_cellSize.width()) * 10007u ^
                        static_cast<quint32>(d->m_cellSize.height()) * 1009u ^
                        d->m_skin.colors.panelBorder.rgba() ^
                        (static_cast<quint32>(d->m_skin.opacity) << 24);
    if (d->m_dragGridCache.isNull() || key != d->m_dragGridCacheKey)
    {
        QColor grid = d->m_skin.colors.panelBorder.isValid() ? d->m_skin.colors.panelBorder
                                                             : QColor(255, 255, 255, 90);
        grid.setAlpha(110);
        grid = render::blendedOpacity(grid, d->m_skin.opacity);

        const qreal dpr = devicePixelRatioF();
        QPixmap tile(QSize(d->m_cellSize.width(), d->m_cellSize.height()) * dpr);
        tile.setDevicePixelRatio(dpr);
        tile.fill(Qt::transparent);
        {
            QPainter tilePainter(&tile);
            tilePainter.setRenderHint(QPainter::Antialiasing, true);
            tilePainter.setPen(QPen(grid, 1.0, Qt::DashLine));
            tilePainter.setBrush(Qt::NoBrush);
            tilePainter.drawRoundedRect(QRectF(QRect(QPoint(0, 0), d->m_cellSize)
                                                   .adjusted(kDragGridInset, kDragGridInset,
                                                             -kDragGridInset, -kDragGridInset)),
                                        kCellRadius, kCellRadius);
        }
        d->m_dragGridCache = tile;
        d->m_dragGridCacheKey = key;
    }

    // 行数要把滚动偏移算进去：m_gridOrigin.y 已经减去 m_scrollOffset
    const qsizetype rows = qMax<qsizetype>(1, (d->m_gridArea.bottom() - d->m_gridOrigin.y()) /
                                                      qMax<qint32>(1, d->m_cellSize.height()) +
                                                  1);
    for (qsizetype row = 0; row < rows; ++row)
    {
        for (qsizetype column = 0; column < d->m_flowColumns; ++column)
        {
            const QPoint topLeft(
                d->m_gridOrigin.x() + static_cast<qint32>(column) * d->m_cellSize.width(),
                d->m_gridOrigin.y() + static_cast<qint32>(row) * d->m_cellSize.height());
            if (!QRect(topLeft, d->m_cellSize).intersects(d->m_gridArea))
            {
                continue;
            }
            painter.drawPixmap(topLeft, d->m_dragGridCache);
        }
    }
}

void LaunchPadWindow::repaintDragArea()
{
    // 拖动只重画「被拖图标走过的区域」+「目标格」，而不是整窗（4K
    // 全窗重绘壁纸与全部图标就是卡顿来源）
    if (d->m_dragFrom < 0)
    {
        return;
    }
    // 图标可能被拖到窗口任意位置：用「上一次脏矩形 ∪ 当前图标矩形 ∪ 目标格」并集
    QRect dirty = d->m_lastDragDirtyRect;
    const QRect iconRect = drawnCellRect(d->m_dragFrom).adjusted(-4, -4, 4, 4);
    dirty |= iconRect;
    const QRect targetCell = flowCellRect(d->m_dragFrom);  // 原格（拖动后需要重画回原样）
    dirty |= targetCell;
    if (d->m_dragTarget >= 0)
    {
        // 目标格若被占用，图标要重画（它没移动，只是虚线高亮变了）
        for (qsizetype index = 0; index < d->m_filtered.size(); ++index)
        {
            if (slotOf(index) == d->m_dragTarget)
            {
                dirty |= flowCellRect(index).adjusted(-4, -4, 4, 4);
                break;
            }
        }
    }
    dirty &= rect();
    if (dirty.isEmpty())
    {
        return;
    }
    d->m_lastDragDirtyRect = iconRect;
    update(dirty);
}

void LaunchPadWindow::drawScrollBar(QPainter& painter)
{
    if (d->m_maxScroll <= 0 || d->m_scrollBarRect.isEmpty())
    {
        return;
    }
    const QColor track =
        render::blendedOpacity(d->m_skin.colors.panelBorder.isValid() ? d->m_skin.colors.panelBorder
                                                                      : QColor(255, 255, 255, 60),
                               d->m_skin.opacity);
    QColor thumb = d->m_skin.colors.selection.isValid() ? d->m_skin.colors.selection
                                                        : QColor(120, 160, 255, 200);
    thumb = render::blendedOpacity(thumb, d->m_skin.opacity);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal radius = static_cast<qreal>(kScrollBarWidth) / 2.0;

    // 轨道：整条绘制范围高，低对比度
    painter.setPen(Qt::NoPen);
    painter.setBrush(track);
    painter.drawRoundedRect(QRectF(d->m_scrollBarRect), radius, radius);

    // 滑块：高度按可见比例，位置按滚动偏移线性映射
    const qreal visibleRatio =
        qBound<qreal>(0.08,
                      static_cast<qreal>(d->m_gridArea.height()) /
                          qMax<qreal>(1.0, static_cast<qreal>(d->m_contentHeight)),
                      1.0);
    const qint32 trackHeight = d->m_scrollBarRect.height();
    const qint32 thumbHeight =
        qMax<qint32>(kScrollBarWidth * 2, qRound(static_cast<qreal>(trackHeight) * visibleRatio));
    const qint32 travel = qMax<qint32>(0, trackHeight - thumbHeight);
    const qint32 thumbTop = d->m_scrollBarRect.top() +
                            (d->m_maxScroll > 0 ? qRound(static_cast<qreal>(travel) *
                                                         static_cast<qreal>(d->m_scrollOffset) /
                                                         static_cast<qreal>(d->m_maxScroll))
                                                : 0);
    painter.setBrush(thumb);
    painter.drawRoundedRect(
        QRectF(d->m_scrollBarRect.left(), thumbTop, kScrollBarWidth, thumbHeight), radius, radius);
    painter.restore();
}

/**
 * @brief 绘制背景：动态帧 / 静态位图 / 纯色，三者都没有时退化为深色渐变。
 * @param painter 画笔。
 * @note 窗口呈现方式下视频由平台插件的 DComp visual 提供，合成器就绪时不画背景像素。
 */
void LaunchPadWindow::paintBackdrop(QPainter& painter)
{
    // 静态壁纸位图已按当前尺寸与像素比生成，直接按逻辑坐标贴图；纯色直接铺一块颜色。
    // 不透明度来自设置（窗口是 WA_TranslucentBackground，降低后就会透出桌面）。
    // 三者都没有时退化为深色渐变，保证浅色壁纸/无壁纸时图标与文字依然可读。
    // 窗口呈现方式下视频由平台插件的 DComp visual 提供，合成器就绪时不再画自己的背景像素。
    // isCompositorReady() 只说明交换链存在，不说明背后仍是视频源（重绑时会用缓存句柄重开），
    // 因此再要求有动态播放器；来源切到静态图 / 纯色、播放器失败或被替换时
    // BackdropPresenter::stopDynamicBackdrop() 会摘掉合成器，ready 与播放器同时归零，
    // 绘制因此回到静态壁纸 / 纯色 / 兜底渐变，不会出现背景全空
    const bool hasVideoLayer = usesWindowPresentation() && d->m_backdropPresenter.hasPlayer() &&
                               d->m_backdropPresenter.isCompositorReady();
    const bool transparentBackdrop = hasVideoLayer;
    const bool hasDynamicFrame = !transparentBackdrop && !d->m_backdropPresenter.frame().isNull();
    const bool hasStaticBackdrop =
        !transparentBackdrop && !d->m_backdropPresenter.staticBackdrop().isNull();
    // 纯色不需要读盘：首帧可能在去抖的 reloadBackground() 之前就画了，这里直接按设置取色，
    // 避免先闪一下深色渐变再变成用户选的纯色
    QColor solidBackdrop = d->m_backdropPresenter.solidColor();
    if (!solidBackdrop.isValid() &&
        settings().backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor)
    {
        solidBackdrop = QColor(settings().backgroundColor);
        if (!solidBackdrop.isValid())
        {
            solidBackdrop = QColor(launcher::defaultBackgroundColor());
        }
    }
    const bool hasSolidBackdrop = !transparentBackdrop && solidBackdrop.isValid();
    if (hasDynamicFrame || hasStaticBackdrop || hasSolidBackdrop)
    {
        const qint32 opacity =
            qBound<qint32>(launcher::kMinBackgroundOpacity, settings().backgroundOpacity,
                           launcher::kMaxBackgroundOpacity);
#if defined(MYDOCK_TESTING)
        // 记录本次绘制用的不透明度：用例在没有像素断言能力时据此验证滑杆生效
        d->m_lastPaintedBackgroundOpacity = opacity;
#endif  // MYDOCK_TESTING
        painter.setOpacity(static_cast<qreal>(opacity) / 100.0);
        if (hasDynamicFrame)
        {
            painter.drawImage(QRectF(rect()), d->m_backdropPresenter.frame());
        }
        else if (hasStaticBackdrop)
        {
            painter.drawPixmap(QPointF(0.0, 0.0), d->m_backdropPresenter.staticBackdrop().pixmap());
        }
        else
        {
            painter.fillRect(rect(), solidBackdrop);
        }
        // 复位画笔不透明度：后续图标、文字、滚动条都必须按原色绘制
        painter.setOpacity(1.0);
    }
    else if (!transparentBackdrop)
    {
        // 兜底渐变始终不透明：它是「壁纸不可用」时的可读性降级路径，
        // 跟着调透会变成深色底透桌面、白字直接看不清
        QLinearGradient gradient(QPointF(0.0, 0.0), QPointF(0.0, static_cast<qreal>(height())));
        gradient.setColorAt(0.0, d->m_skin.colors.wallpaperFallbackTop);
        gradient.setColorAt(1.0, d->m_skin.colors.wallpaperFallbackBottom);
        painter.fillRect(rect(), gradient);
    }
}

/**
 * @brief 绘制网格、条目与滚动条（拖动中的条目单独绘制在裁剪区之外）。
 * @param painter 画笔。
 */
void LaunchPadWindow::paintCells(QPainter& painter)
{
    // 外部拖入预览期间裁剪区会向下多一格（见 paintClipRect），让被让位的末行与末尾占位格可见
    const QRect clipRect = paintClipRect();
    painter.save();
    painter.setClipRect(clipRect, Qt::IntersectClip);
    drawDragGrid(painter);
    // 外部拖入的虚线占位格画在条目之前：让位的条目从它上面滑出去，不会和虚线互相打架
    drawDropPlaceholder(painter);
    const qsizetype count = d->m_filtered.size();
    const qsizetype draggedLocal = d->m_dragActive ? d->m_dragFrom : -1;
    for (qsizetype local = 0; local < count; ++local)
    {
        // 拖动中的条目不在这里画：它要能跟着光标画出放置区域，见下面的裁剪区外绘制
        if (local == draggedLocal)
        {
            continue;
        }
        // 只画与绘制范围相交的格子：条目多时滚动一屏就几百个，全画没必要。
        // 用绘制矩形而不是原位矩形：外部拖入的让位/回位动画会让条目跨格移动，
        // 按原位裁剪会把「从上面一行滑进视野」的条目、以及被让位到末行之外的条目漏掉
        if (!drawnCellRect(local).intersects(clipRect))
        {
            continue;
        }
        drawCell(painter, local);
    }
    painter.restore();
    if (draggedLocal >= 0 && draggedLocal < count)
    {
        // 被拖图标不受放置区域裁剪：拖到区域外也完整显示，松手时再判断落在哪个格子
        drawCell(painter, draggedLocal, true);
    }
    drawScrollBar(painter);
}

/**
 * @brief 绘制空态提示（无条目与过滤无结果两种文案）。
 * @param painter 画笔。
 */
void LaunchPadWindow::paintEmptyState(QPainter& painter)
{
    // 两种空态文案不同：数据源一条条目都没有是「还没添加图标」，过滤后没结果是「没搜到」。
    // 空态下上面一个格子都没画，因此不会留下空网格线或占位方块
    const QString hint = d->m_sourceHasEntries ? tr("没有匹配的应用") : tr("右键空白处添加图标");
    // 文案同样带一层阴影，保证浅色壁纸上可读
    painter.setPen(d->m_skin.colors.labelShadow);
    painter.drawText(d->m_gridArea.adjusted(1, 1, 1, 1), Qt::AlignCenter, hint);
    painter.setPen(d->m_skin.colors.emptyText);
    painter.drawText(d->m_gridArea, Qt::AlignCenter, hint);
}

}  // namespace my_dock::ui
