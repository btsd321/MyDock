/**
 * @file   DockItemPainter.cpp
 * @brief  dock 条目绘制实现：背景贴图、图标位图、悬停高亮、分隔符、运行点与落点提示。
 *
 * @details
 * 绘制顺序固定为「背景 → 全部条目 → 拖入落点提示」：拖动中的条目最后画，才能压在
 * 被让位的邻居之上。条目矩形、放大变换与让位偏移都由调用方算好，本文件只读快照。
 *
 * @warning 每帧调用：绘制只贴缓存位图，不做布局重算、不格式化字符串。唯一的例外是
 *          图标尺寸没被预热覆盖时的一次按需解析（见 `drawItem()`），它只在某个尺寸首次
 *          出现时发生；背景与其它尺寸的图标都必须由窗口在绘制之外预热。
 */

#include <QList>
#include <QPainter>
#include <QPixmap>
#include <QSize>
#include <QtMath>
#include <algorithm>

#include "core/DockModel.hpp"
#include "core/ItemClassTraits.hpp"
#include "dock/DockLayout.hpp"
#include "dock/MagnifyLayout.hpp"
#include "render/SkinManager.hpp"
#include "render/SkinPainter.hpp"
#include "ui/common/IconWarmCache.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/dock/DockDropController.hpp"
#include "ui/dock/DockItemPainter.hpp"
#include "ui/dock/DropIndicatorPainter.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
namespace
{
/// 单个条目最多预热的尺寸档位数（未放大尺寸 … 放大上限）。
/// 超出就按等步长抽样：未覆盖的中间尺寸首次悬停各多一次解码并写入缓存，之后命中
constexpr qint32 kWarmIconSizeSteps = 32;
}  // namespace

DockItemPainter::DockItemPainter(Dependencies dependencies)
    : m_model(dependencies.model),
      m_layout(dependencies.layout),
      m_skinManager(dependencies.skinManager),
      m_skinPainter(dependencies.skinPainter),
      m_iconCache(dependencies.iconCache),
      m_iconLoader(dependencies.iconLoader),
      m_drop(dependencies.drop)
{
}

void DockItemPainter::paint(QPainter& painter, const dock::MagnifyLayout& magnify,
                            const FrameState& frame)
{
    paintBackground(painter, frame);

    // 本帧的倍率与位移已由窗口的放大内核算好，这里不再重算布局：
    // 绘制路径只读缓存、只做一次矩形变换
    // 拖动中的条目最后画：它要压在被让位的邻居之上，才有"拿起来了"的观感
    const qsizetype draggedIndex = frame.dragging ? frame.pressIndex : -1;
    for (qsizetype index = 0; index < frame.itemCount; ++index)
    {
        if (index == draggedIndex)
        {
            continue;
        }
        drawItem(painter, index, magnify, frame);
    }
    if (draggedIndex >= 0 && draggedIndex < frame.itemCount)
    {
        drawItem(painter, draggedIndex, magnify, frame);
    }

    paintDropIndicator(painter, frame);
}

void DockItemPainter::paintBackground(QPainter& painter, const FrameState& frame)
{
    // 背景：皮肤驱动的三段式贴图，没有图片的皮肤按圆角加颜色绘制。
    // 悬停放大时窗口逐帧变长，按精确尺寸缓存会每帧重新合成（读图 + 全尺寸画布），
    // 因此背景按固定步长量化缓存（DockWindow::quantizedBackgroundLength）、再沿主轴拉伸
    // 到当前宽度：逐帧成本只剩一次 drawPixmap，合成只发生在窗口的按帧预热里
    const QRect frameRect = frame.frameRect;
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    const QSize cachedSize = horizontal ? QSize(frame.quantizedMainLength, frameRect.height())
                                        : QSize(frameRect.width(), frame.quantizedMainLength);
    if (cachedSize == frameRect.size())
    {
        m_skinPainter.paintBackground(painter, frameRect, frame.edge, frame.devicePixelRatio);
    }
    else
    {
        m_skinPainter.paintBackgroundStretched(painter, frameRect, cachedSize, frame.edge,
                                               frame.devicePixelRatio);
    }
}

void DockItemPainter::drawItem(QPainter& painter, qsizetype index,
                               const dock::MagnifyLayout& magnify, const FrameState& frame)
{
    const qsizetype count = frame.itemCount;
    // 每个条目始终画在自己的格子上；内部拖动的让位由 m_drop.animation().offsets() 缓动出来，
    // 松手后的落位再用 FLIP 接回新版面（见 commitDragReorder）
    QRect iconRect = m_layout.iconRect(index, count);
    if (iconRect.isEmpty())
    {
        return;
    }
    const bool horizontal = m_layout.orientation() == Qt::Horizontal;
    // 本帧窗口按起点侧增长左移了 frameLeadingShift：静止矩形要补回同样的像素，
    // 否则放大后的图标会相对窗口整体偏一段（内核的 offset 是相对静止中心的）
    if (frame.frameLeadingShift != 0)
    {
        iconRect.translate(horizontal ? QPoint(frame.frameLeadingShift, 0)
                                      : QPoint(0, frame.frameLeadingShift));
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
    const bool dragged = frame.dragging && index == frame.pressIndex;
    if (dragged && frame.dragCursorMain >= 0)
    {
        // 只沿主轴平移：交叉轴位置不变，图标不会跳出 dock 条
        const qint32 delta = frame.dragCursorMain - m_layout.mainAxis(frame.pressPosition);
        iconRect.translate(horizontal ? QPoint(delta, 0) : QPoint(0, delta));
    }

    // 放大变换：主轴按 offset 平移、两轴按 scale 缩放。分隔符的 scale 恒为 1，
    // 因此它只跟着邻居平移、不会被拉粗
    const qreal scale = magnify.scales.value(index, 1.0);
    const qreal offset = magnify.offsets.value(index, 0.0);
    const QRect drawRect = dock::magnifiedItemRect(iconRect, scale, offset, m_layout.orientation());
    if (drawRect.isEmpty())
    {
        return;
    }

    const core::DockItem& item = m_model.items().at(index);
    const Qt::Edge edge = frame.edge;

    // 只画分隔线的类型：不参与命中，也不做悬停高亮
    if (core::traitsOf(item.itemClass).paintsAsDivider)
    {
        // 间隔符沿交叉轴：水平 dock 画竖线、竖直 dock 画横线，主轴居中、两端按皮肤内缩
        m_skinPainter.paintSeparator(painter, drawRect, edge);
        return;
    }

    // 图标位图按缩放后的边长取：预热档位就是 iconSize × 倍率，与这里同口径
    const qint32 scaledSize = qRound(static_cast<qreal>(m_layout.iconSize()) * scale);

    if (index == frame.hoverIndex && !m_drop.externalDragActive())
    {
        // 高亮的外扩量与圆角取自皮肤 metrics（绘制器内部按 hoverInset 外扩）
        m_skinPainter.paintHover(painter, drawRect);
    }

    // 贴预热好的位图：QIcon::paint 每帧都会重新缩放源图，是绘制耗时的主要来源。
    // 缓存键是 POD，绘制路径只为查询拷贝两个 QString 引用，不拼字符串
    const qreal dpr = painter.device()->devicePixelRatioF();
    // 内置矢量图标（电源 / 设置等）按皮肤文字色染色，浅色皮肤上才是深色描边
    const QRgb tint = menuTextColor(m_skinManager.skin()).rgba();
    QPixmap pixmap =
        m_iconCache.pixmap(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint);
    if (pixmap.isNull())
    {
        // 未缓存或上次解析失败：warm() 对已缓存的键（含失败）直接返回 true，不会重复打 shell；
        // 预热没覆盖到的尺寸（例如悬停中途改了图标边长）在这里补一次并写入缓存
        if (m_iconCache.warm(item.target, item.iconPath, item.itemClass, scaledSize, dpr, tint))
        {
            pixmap = m_iconCache.pixmap(item.target, item.iconPath, item.itemClass, scaledSize, dpr,
                                        tint);
        }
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

    // 运行指示点：只给已固定的 App 条目在交叉轴的屏幕外侧画一个小圆点（样式取自皮肤）。
    // 运行态是窗口在组装快照时按条目查好的布尔值（已含「是否显示运行点」的开关），
    // 绘制期间不再反查运行集合
    if (index < frame.runningFlags.size() && frame.runningFlags.at(index))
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

void DockItemPainter::paintDropIndicator(QPainter& painter, const FrameState& frame)
{
    // 外部拖入的落点提示：插入位虚框（其后的图标已按让位偏移画开），
    // 或容器图标（Folder / 启动台）上的高亮环与「＋」角标。两者都只读预存状态，不重算布局
    DropIndicatorState dropState;
    dropState.active = m_drop.indicatorActive();
    dropState.insertMode = m_drop.insertMode();
    dropState.insertIndex = m_drop.insertIndex();
    dropState.badgeIndex = m_drop.badgeIndex();
    dropState.open = m_drop.animation().open();
    paintDropPlaceholder(painter, m_layout, frame.frameRect, frame.itemCount, frame.slotStride,
                         dropState, m_skinPainter.skin());
    paintDropTargetBadge(painter, m_layout, frame.itemCount, dropState, m_skinPainter);
}

void DockItemPainter::warmIconCache(qreal devicePixelRatio)
{
    // 悬停放大时 scaledSize 落在 [iconSize, iconSize × 上限倍率] 内，这里把常用的
    // 尺寸档位提前生成，绘制只做缓存查找。已缓存的档位再次调用只是一次哈希查找
    const qreal dpr = devicePixelRatio;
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
