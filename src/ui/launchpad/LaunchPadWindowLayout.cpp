/**
 * @file   LaunchPadWindowLayout.cpp
 * @brief   LaunchPad 的几何与内容：屏幕几何、网格布局、槽缓存与内容高度。
 *
 * @note 与 `LaunchPadWindow.cpp` 同属窗口实现，按子职责分文件；窗口状态仍由 LaunchPadWindow 持有。
 */
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QScreen>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "core/DockSettings.hpp"
#include "launcher/LaunchPadGrid.hpp"
#include "launcher/LaunchPadLayout.hpp"
#include "launcher/LaunchPadSlide.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindow_p.hpp"
#include "ui/launchpad/PlatformNativeBridge.hpp"
#include "ui/launchpad/detail/WindowPresentation.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

namespace my_dock::ui
{
using detail::windowPresentationEnabled;

void LaunchPadWindow::updateScreenGeometry()
{
    // 以光标所在屏幕为准，取不到时退回主屏：多屏下各屏尺寸与 DPI 都可能不同
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr)
    {
        return;
    }
    // 用完整几何而不是 availableGeometry：启动台要覆盖任务栏所在的区域
    setGeometry(screen->geometry());
}

const launcher::LaunchPadSettings& LaunchPadWindow::settings() const
{
    // 未绑定数据源时用一份默认设置，保证布局与绘制仍然可算
    static const launcher::LaunchPadSettings fallback;
    return d->m_source != nullptr ? d->m_source->settings() : fallback;
}

qint32 LaunchPadWindow::iconExtent() const
{
    return qMax<qint32>(kMinIconSize, settings().iconSize);
}

qint32 LaunchPadWindow::renderIconExtent() const
{
    // 布局算过就用按可用区缩小后的边长，否则退回设置值（例如构造后立刻预热图标）
    return d->m_effectiveIconSize >= kMinIconSize ? d->m_effectiveIconSize : iconExtent();
}

void LaunchPadWindow::updateLayout()
{
    const launcher::LaunchPadSettings& current = settings();
    const QRect window = rect();
    if (window.width() <= 0 || window.height() <= 0)
    {
        // 窗口还没拿到有效尺寸（构造阶段），等 resizeEvent 再来一次
        return;
    }

    // 放置区、格子尺寸与列数的换算全在 launcher::computeLaunchPadLayout()（纯几何、可单测）：
    // 这里只把设置与窗口尺寸整理成输入，并处理「图标边长变了」的副作用
    launcher::LaunchPadLayoutInput layoutInput;
    layoutInput.windowSize = window.size();
    layoutInput.areaPercent =
        qBound<qint32>(launcher::kMinAreaPercent, current.areaPercent, launcher::kMaxAreaPercent);
    layoutInput.iconExtent = iconExtent();
    layoutInput.labelExtent = this->labelExtent();
    layoutInput.cellSizePercent = qBound<qint32>(
        launcher::kMinCellSizePercent, current.cellSizePercent, launcher::kMaxCellSizePercent);
    layoutInput.minIconSize = kMinIconSize;
    layoutInput.cellPadH = kCellPadH;
    layoutInput.cellPadV = kCellPadV;
    const launcher::LaunchPadLayout layout = launcher::computeLaunchPadLayout(layoutInput);

    d->m_gridArea = layout.gridArea;
    d->m_cellSize = layout.cellSize;
    d->m_flowColumns = layout.columns;
    if (layout.effectiveIconSize != d->m_effectiveIconSize)
    {
        // 图标边长变了，旧尺寸的位图没有复用价值；随后按新尺寸分帧重预热
        d->m_effectiveIconSize = layout.effectiveIconSize;
        d->m_iconCache.clear();
        d->m_indexedIcons.clear();
        scheduleIconWarm();
    }

    // 版面参数可能变了：拖动虚线网格缓存（按格子尺寸做键）作废后重算内容范围
    invalidateDragGridCache();
    // 内容高度、滚动范围、排版原点与滚动条由「条目数 + 预览是否多一格」决定
    updateContentExtent();
}

void LaunchPadWindow::rebuildSlotCache()
{
    d->m_slotToIndex.clear();
    d->m_occupiedSlots.clear();
    d->m_maxSlot = -1;
    for (qsizetype index = 0; index < d->m_filtered.size(); ++index)
    {
        const qint32 slot = slotOf(index);
        if (slot < 0)
        {
            continue;
        }
        d->m_slotToIndex.insert(slot, index);
        d->m_occupiedSlots.append(slot);
        d->m_maxSlot = qMax(d->m_maxSlot, slot);
    }
    std::sort(d->m_occupiedSlots.begin(), d->m_occupiedSlots.end());
}

void LaunchPadWindow::updateContentExtent()
{
    // 槽位缓存只依赖条目集合，几何不合法时也要建好，否则命中测试会读到上一批缓存
    rebuildSlotCache();
    if (!d->m_gridArea.isValid() || d->m_cellSize.width() <= 0 || d->m_cellSize.height() <= 0 ||
        d->m_flowColumns < 1)
    {
        return;
    }

    // 行数按「最大槽位」算：槽位可以不连续，内容高度由最下面那个图标决定
    const qint32 maxSlot = d->m_maxSlot;
    // 外部拖入预览期间多算一格：让位把插入位之后的条目整体后移一格，末尾还要留一格
    // 给占位格；不补这一格时最后一行会被推到滚动范围之外，滚动条与内容高度都少一行。
    // 拖离 / 松手后回到真实条目数（否则底部会多出一行空白、滚动条多一档）
    const qsizetype extraCells = d->m_dropInsertion >= 0 ? kPreviewExtraCells : 0;
    const qsizetype cells = (maxSlot < 0 ? 0 : static_cast<qsizetype>(maxSlot) + 1) + extraCells;
    const qsizetype rows = (cells + d->m_flowColumns - 1) / d->m_flowColumns;
    d->m_contentHeight = static_cast<qint32>(rows) * d->m_cellSize.height();
    d->m_maxScroll = qMax<qint32>(0, d->m_contentHeight - d->m_gridArea.height());
    const qint32 clampedScroll = qBound<qint32>(0, d->m_scrollOffset, d->m_maxScroll);
    if (clampedScroll != d->m_scrollOffset)
    {
        d->m_scrollOffset = clampedScroll;
        // 滚动偏移变了，拖动虚线网格缓存（按网格原点贴图）必须重画
        invalidateDragGridCache();
    }

    // 水平居中：整行格子数 × 格子宽度（与条目数无关），行内左对齐，多行时自然成列
    const qint32 usedWidth = static_cast<qint32>(d->m_flowColumns) * d->m_cellSize.width();
    d->m_gridOrigin =
        QPoint(d->m_gridArea.left() + qMax<qint32>(0, (d->m_gridArea.width() - usedWidth) / 2),
               d->m_gridArea.top() - d->m_scrollOffset);

    // 右侧滚动条：只在需要滚动时占位（宽度固定，不挤压网格）。
    // 放置区域等于整个窗口时（areaPercent == 100），按「区域右边缘 + 间距」算会把轨道整个
    // 放到 rect() 之外被裁掉，单页布局就失去了唯一的滚动提示；这里夹进窗口内
    d->m_scrollBarRect = QRect();
    if (d->m_maxScroll > 0)
    {
        const qint32 barX =
            qMin(d->m_gridArea.right() + kScrollBarGap, rect().right() - kScrollBarWidth);
        d->m_scrollBarRect =
            QRect(barX, d->m_gridArea.top(), kScrollBarWidth, d->m_gridArea.height());
    }
}

}  // namespace my_dock::ui
