/**
 * @file   FolderMenuLayout.cpp
 * @brief  FolderMenuLayout 的实现：从条目与屏幕可用区域推导窗口与每个条目的矩形。
 */
#include <algorithm>

#include "ui/common/FolderMenuLayout.hpp"

namespace my_dock::ui
{
void FolderMenuLayout::compute(const QList<FolderMenuEntry>& entries, const QFontMetrics& metrics,
                               qint32 maxVisibleItems, qsizetype firstVisible, Qt::Edge anchorEdge,
                               const QRect& anchorRect, const QRect& availableGeometry)
{
    m_horizontal = anchorEdge == Qt::LeftEdge || anchorEdge == Qt::RightEdge;
    m_pillWidths.clear();
    m_entryRects = QList<QRect>(entries.size());
    m_pillWidths.reserve(entries.size());
    for (const FolderMenuEntry& entry : entries)
    {
        if (entry.isSeparator)
        {
            m_pillWidths.append(0);
            continue;
        }
        // 名称再长也只在药丸里显示前 kFolderPillMaxTextWidth 像素，绘制按同一上限省略
        const qint32 textWidth =
            std::min(metrics.horizontalAdvance(entry.name), kFolderPillMaxTextWidth);
        m_pillWidths.append(textWidth + kFolderPillPadH * 2);
    }

    // 可见条目数同时被「设置上限」与「屏幕能放下多少」限制，否则小屏 / 高 DPI 上会被裁到
    // 屏幕外，而滚轮又滚不到被裁的部分
    const qint32 budget = std::max<qint32>(
        kFolderRowHeight, (m_horizontal ? availableGeometry.width() : availableGeometry.height()) -
                              kFolderPadding * 2);
    const qsizetype requested =
        std::min<qsizetype>(entries.size(), std::max<qint32>(1, maxVisibleItems));
    // 先按设置上限把起点夹回合法区间：条目被删 / 刷新变少时，旧起点可能已经越界
    m_firstVisible =
        std::clamp(firstVisible, qsizetype(0), std::max<qsizetype>(0, entries.size() - requested));

    qsizetype fit = 0;
    qint32 axis = 0;
    for (qsizetype i = m_firstVisible; i < entries.size() && fit < requested; ++i)
    {
        const qint32 extent = cellExtent(i);
        if (fit > 0 && axis + extent > budget)
        {
            break;
        }
        axis += extent;
        ++fit;
    }
    if (fit == 0 && !entries.isEmpty())
    {
        fit = 1;
    }
    m_visibleCount = fit;
    const qsizetype maxFirst = std::max<qsizetype>(0, entries.size() - fit);
    m_firstVisible = std::clamp(m_firstVisible, qsizetype(0), maxFirst);

    // 竖排内宽取「所有条目」的最大内容宽度（不只看可见条目：滚动时宽度不该跳）；
    // 横排内宽是当前可见内容的总长。需要滚动时给滚动条留宽度，否则它正压在图标上
    qint32 widestContent = 0;
    qint32 visibleExtent = 0;
    for (qsizetype i = 0; i < entries.size(); ++i)
    {
        widestContent = std::max(widestContent, contentExtent(i));
        if (i >= m_firstVisible && i < m_firstVisible + fit)
        {
            visibleExtent += cellExtent(i);
        }
    }
    m_innerWidth = std::max<qint32>(kFolderIconSize, m_horizontal ? visibleExtent : widestContent);
    if (!m_horizontal && entries.size() > fit)
    {
        m_innerWidth += kFolderScrollBarWidth + 1;
    }

    const qint32 width = m_innerWidth + kFolderPadding * 2;
    const qint32 height = (m_horizontal ? kFolderRowHeight : visibleExtent) + kFolderPadding * 2;

    // 按弹出方向定位；交叉轴方向与锚点图标居中对齐
    qint32 x = 0;
    qint32 y = 0;
    // 竖排时子图标与 dock 上的锚点图标同列：图标贴窗口右边缘，名字长短只让窗口向左伸长
    const qint32 anchoredX = anchorRect.center().x() - width + kFolderPadding + kFolderIconSize / 2;
    switch (anchorEdge)
    {
        case Qt::TopEdge:
            x = anchoredX;
            y = anchorRect.bottom() + kFolderGap;
            break;
        case Qt::LeftEdge:
            x = anchorRect.right() + kFolderGap;
            y = anchorRect.center().y() - height / 2;
            break;
        case Qt::RightEdge:
            x = anchorRect.left() - width - kFolderGap;
            y = anchorRect.center().y() - height / 2;
            break;
        case Qt::BottomEdge:
        default:
            x = anchoredX;
            y = anchorRect.top() - height - kFolderGap;
            break;
    }
    // 夹紧到屏幕可用区域：贴边时宁可偏一点也不跑到屏幕外
    x = std::clamp(x, availableGeometry.left(),
                   std::max(availableGeometry.left(), availableGeometry.right() - width + 1));
    y = std::clamp(y, availableGeometry.top(),
                   std::max(availableGeometry.top(), availableGeometry.bottom() - height + 1));
    m_windowRect = QRect(x, y, width, height);

    // 计算可见条目的本地矩形：竖排时每行占满内宽（药丸靠左、图标靠右对齐成一列），
    // 横排时按各自内容宽度依次排开
    qint32 offset = kFolderPadding;
    for (qsizetype i = m_firstVisible; i < m_firstVisible + m_visibleCount; ++i)
    {
        const qint32 extent = cellExtent(i);
        m_entryRects[i] = m_horizontal ? QRect(offset, kFolderPadding, extent, kFolderRowHeight)
                                       : QRect(kFolderPadding, offset, m_innerWidth, extent);
        offset += extent;
    }
}

QRect FolderMenuLayout::windowRect() const
{
    return m_windowRect;
}

qsizetype FolderMenuLayout::firstVisible() const
{
    return m_firstVisible;
}

qsizetype FolderMenuLayout::visibleCount() const
{
    return m_visibleCount;
}

qint32 FolderMenuLayout::innerWidth() const
{
    return m_innerWidth;
}

bool FolderMenuLayout::isHorizontal() const
{
    return m_horizontal;
}

QRect FolderMenuLayout::entryRect(qsizetype index) const
{
    if (index < 0 || index >= m_entryRects.size())
    {
        return {};
    }
    return m_entryRects.at(index);
}

QRect FolderMenuLayout::pillRect(qsizetype index) const
{
    const qint32 pill = pillWidth(index);
    const QRect row = entryRect(index);
    if (pill <= 0 || row.isEmpty())
    {
        return {};
    }
    // 药丸紧贴图标左侧、间距固定；名字长短只让它向左伸长
    const qint32 pillRight = row.right() + 1 - kFolderIconSize - kFolderPillGap;
    return QRect(pillRight - pill + 1, row.center().y() - kFolderPillHeight / 2, pill,
                 kFolderPillHeight);
}

QRect FolderMenuLayout::iconRect(qsizetype index) const
{
    const QRect row = entryRect(index);
    if (row.isEmpty() || index < 0 || index >= m_pillWidths.size() || m_pillWidths.at(index) <= 0)
    {
        return {};
    }
    // 贴条目右边缘：竖排时整列对齐（滚动条宽度已算进内宽，不会压住图标）
    return QRect(row.right() + 1 - kFolderIconSize, row.center().y() - kFolderIconSize / 2,
                 kFolderIconSize, kFolderIconSize);
}

qint32 FolderMenuLayout::pillWidth(qsizetype index) const
{
    if (index < 0 || index >= m_pillWidths.size())
    {
        return 0;
    }
    return m_pillWidths.at(index);
}

qint32 FolderMenuLayout::contentExtent(qsizetype index) const
{
    if (index < 0 || index >= m_pillWidths.size())
    {
        return 0;
    }
    if (m_pillWidths.at(index) <= 0)
    {
        return kFolderSeparatorExtent;
    }
    return m_pillWidths.at(index) + kFolderPillGap + kFolderIconSize;
}

qint32 FolderMenuLayout::cellExtent(qsizetype index) const
{
    if (index < 0 || index >= m_pillWidths.size())
    {
        return 0;
    }
    if (m_pillWidths.at(index) <= 0)
    {
        return kFolderSeparatorExtent;
    }
    // 竖排时主轴是高度：每行等高；横排时主轴是宽度，按各自内容长度
    return m_horizontal ? contentExtent(index) : kFolderRowHeight;
}

qsizetype FolderMenuLayout::indexAt(const QPoint& position) const
{
    for (qsizetype i = 0; i < m_entryRects.size(); ++i)
    {
        if (!m_entryRects.at(i).isEmpty() && m_entryRects.at(i).contains(position))
        {
            return i;
        }
    }
    return -1;
}
}  // namespace my_dock::ui
