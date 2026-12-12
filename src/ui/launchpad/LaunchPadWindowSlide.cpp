/**
 * @file   LaunchPadWindowSlide.cpp
 * @brief   LaunchPad 的滑入/滑出动画：启动、推进、停止与格子位移。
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

bool LaunchPadWindow::slideAnimationEnabled() const
{
#ifdef MYDOCK_TESTING
    return d->m_testSlideAnimationEnabled;
#else
    return true;
#endif
}

void LaunchPadWindow::startSlideAnimation(bool opening)
{
    if (!slideAnimationEnabled() || d->m_filtered.isEmpty())
    {
        d->m_slidePhase = SlidePhase::Idle;
        return;
    }

    const qsizetype count = d->m_filtered.size();
    // 波浪只覆盖「实际用到的列区间」：最后一排不满、或过滤后只剩几列结果时，
    // 不从第 0 列 / 网格最后一列起算，否则开头或结尾会有一段「屏幕不动但仍在屏蔽输入」的空等。
    // 首列与跨度在这里拍快照：动画期间列数若被 resize / DPI 变化改掉，
    // 逐列延迟与总时长仍按同一份口径（否则总时长会先到头：退场提前 close、入场提前放行输入）
    qint32 firstColumn = -1;
    qint32 lastColumn = -1;
    // 行宽也在起播时快照：列号由「槽位 % 行宽」算出，逐帧用实时行宽会让同一格在 resize 后
    // 跳到别的波浪位置，与下面的跨度快照对不上
    const qint32 layoutColumns = static_cast<qint32>(qMax<qsizetype>(1, d->m_flowColumns));
    d->m_slideLayoutColumns = layoutColumns;
    d->m_slideStartOpen.resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        d->m_slideStartOpen[index] = opening ? 0.0 : cellSlideVisibility(index);
        const qint32 column = columnOf(index, layoutColumns);
        firstColumn = (firstColumn < 0) ? column : qMin(firstColumn, column);
        lastColumn = qMax(lastColumn, column);
    }
    d->m_slideFirstColumn = qMax<qint32>(0, firstColumn);
    d->m_slideColumns = qMax<qint32>(1, lastColumn - d->m_slideFirstColumn + 1);
    d->m_slidePhase = opening ? SlidePhase::Opening : SlidePhase::Closing;
    d->m_slideElapsedMs = 0;
    if (opening)
    {
        // 首帧还没画出来：此刻启动时钟会让动画在真正可见前就跑掉一截，
        // 用户看到的是「闪几下直接出现在终点」。等第一次 paintEvent 再起表
        d->m_slidePending = true;
        d->m_slideTimer.stop();
    }
    else
    {
        // 退场先于入场首帧开始时（打开后立刻关）标记必须清掉，
        // 否则下一次 paintEvent 会重启动画时钟、把退场波浪倒回去
        d->m_slidePending = false;
        d->m_slideClock.restart();
        d->m_slideTimer.start();
    }
    update();
}

void LaunchPadWindow::advanceSlideAnimation()
{
    if (d->m_slidePhase == SlidePhase::Idle)
    {
        d->m_slideTimer.stop();
        return;
    }

    d->m_slideElapsedMs = d->m_slideClock.elapsed();
    // 总时长按起播时快照的横向跨度算，与逐列可见度同一份口径
    const qint64 total = launcher::slideTotalMs(d->m_slideColumns);
    if (d->m_slideElapsedMs >= total)
    {
        d->m_slideTimer.stop();
        if (d->m_slidePhase == SlidePhase::Closing)
        {
            // 退场播完才真正关闭：closed() 只发一次，dock 此时才恢复自动隐藏
            d->m_slidePhase = SlidePhase::Idle;
            d->m_allowClose = true;
            update();
            close();
            return;
        }
        d->m_slidePhase = SlidePhase::Idle;
        d->m_slideElapsedMs = 0;
    }
    update();
}

void LaunchPadWindow::stopSlideAnimation()
{
    d->m_slideTimer.stop();
    d->m_slidePhase = SlidePhase::Idle;
    d->m_slideElapsedMs = 0;
    d->m_slidePending = false;
    d->m_slideStartOpen.clear();
    d->m_slideFirstColumn = 0;
    d->m_slideColumns = 1;
    d->m_slideLayoutColumns = 1;
    d->m_allowClose = false;
}

qreal LaunchPadWindow::cellSlideVisibility(qsizetype index) const
{
    // 纯计算在 launcher::LaunchPadSlide 里（逐列延迟、缓动、退场起点都在那一处）
    launcher::SlideWaveState state;
    state.phase = d->m_slidePhase == SlidePhase::Opening   ? launcher::SlidePhase::Opening
                  : d->m_slidePhase == SlidePhase::Closing ? launcher::SlidePhase::Closing
                                                           : launcher::SlidePhase::Idle;
    state.elapsedMs = d->m_slideElapsedMs;
    // 跨度取起播时的快照（不是实时列数）：总时长与逐列延迟必须同一份口径
    state.columns = d->m_slideColumns;
    state.firstColumn = d->m_slideFirstColumn;
    state.cellCount = d->m_filtered.size();
    state.startOpen = d->m_slideStartOpen;
    // 波浪单位是「列」不是「条目下标」：槽位允许留空，列号必须由槽位算（见 columnOf）
    return launcher::cellSlideVisibility(state, index, columnOf(index, d->m_slideLayoutColumns));
}

QPoint LaunchPadWindow::cellSlideOffset(qsizetype index) const
{
    const qreal visible = cellSlideVisibility(index);
    if (visible >= 1.0)
    {
        return {};
    }

    // 从 dock 所在的边滑进来：底边 dock 从下方上滑，左边 dock 从左侧右滑
    const qreal hidden = 1.0 - visible;
    switch (d->m_dockEdge)
    {
        case Qt::TopEdge:
            return QPoint(0, -qRound(hidden * height()));
        case Qt::LeftEdge:
            return QPoint(-qRound(hidden * width()), 0);
        case Qt::RightEdge:
            return QPoint(qRound(hidden * width()), 0);
        case Qt::BottomEdge:
        default:
            return QPoint(0, qRound(hidden * height()));
    }
}

}  // namespace my_dock::ui
