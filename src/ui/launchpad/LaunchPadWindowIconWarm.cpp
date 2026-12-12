/**
 * @file   LaunchPadWindowIconWarm.cpp
 * @brief   LaunchPad 的图标预热：分批光栅化与调度。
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

void LaunchPadWindow::warmIconBatch()
{
    d->m_warmScheduled = false;

    // 隐藏时不做预热：窗口不可见时解析结果没人看，也可能是刚 close() 掉的窗口；
    // 下次 showEvent 的 refresh() 会重新排一次预热
    if (!isVisible())
    {
        return;
    }

    const qreal dpr = devicePixelRatioF();
    // 像素比变化（跨屏、系统缩放调整）时清空旧档位，避免位图按过时的像素比贴图；
    // 清空后游标归零，本轮重新从第一个条目开始
    if (d->m_iconCache.syncDevicePixelRatio(dpr))
    {
        d->m_warmCursor = 0;
    }

    // 分帧预热全部条目：启动台可能有几百个条目，全量解析图标会让打开动作明显变慢。
    // 每轮最多解析 kIconWarmBatch 个，剩下的排到下一轮事件循环，首帧因此不会被
    // 一整屏的 shell 解析卡住；未预热到的格子在绘制时画占位方块
    const qsizetype count = d->m_filtered.size();
    const qint32 iconSize = renderIconExtent();
    qsizetype warmed = 0;
    while (d->m_warmCursor < count && warmed < kIconWarmBatch)
    {
        const qsizetype local = d->m_warmCursor;
        ++d->m_warmCursor;
        // 单页布局下条目下标即绘制下标，不需要「页起点 + 页内下标」的换算
        const launcher::LaunchEntry& entry = d->m_filtered.at(local);
        // 已缓存（含解析失败的负缓存）：不占本批配额
        if (d->m_iconCache.contains(entry.target, entry.iconPath, core::ItemClass::App, iconSize,
                                    dpr) ||
            d->m_indexedIcons.contains(entry.id))
        {
            continue;
        }
        // 用户在「修正图标」里选定了第 N 个系统图标：IconWarmCache 只认 target + iconPath，
        // 这里单独取一次并留在 m_indexedIcons 里，绘制路径仍然只贴位图
        if (entry.iconPath.isEmpty() && entry.iconIndex >= 0)
        {
            // iconIndex 是「图标来源文件」里的索引：快捷方式要先解析到它指向的应用
            const QIcon icon = win::shellIconAt(win::iconSourcePath(entry.target), entry.iconIndex);
            const QPixmap pixmap =
                icon.isNull() ? QPixmap() : icon.pixmap(QSize(iconSize, iconSize), dpr);
            d->m_indexedIcons.insert(entry.id, pixmap);
            ++warmed;
            continue;
        }
        // 硬上界：条目数比缓存上限还大时不能一路涨到整列表，达到上限就结束本轮，
        // 剩余格子保持占位，下次 scheduleIconWarm() 清空重建
        if (!d->m_iconCache.warm(entry.target, entry.iconPath, core::ItemClass::App, iconSize, dpr))
        {
            // 达到上限：把游标推到末尾，本轮真正结束，避免逐格空转后续排定时器
            d->m_warmCursor = count;
            break;
        }
        ++warmed;
    }

    if (warmed > 0)
    {
        update();
    }
    if (d->m_warmCursor < count)
    {
        d->m_warmScheduled = true;
        QTimer::singleShot(0, this, &LaunchPadWindow::warmIconBatch);
    }
}

void LaunchPadWindow::scheduleIconWarm()
{
    // 给解析失败留一次重试机会：负缓存里的空位图在每次重新预热（重新显示 / 过滤重建 /
    // 重新过滤 / DPR 变化）时剔除，再由本轮重试。重试频率由这些用户动作决定，
    // 不会退化成每个绘制帧都打一次 shell
    d->m_iconCache.dropFailedEntries();

    // 缓存只增不减：开始新一轮预热前按上限判断，超了就整体清空重建。
    // 放在这里而不是批次中间，避免条目数超过上限时「清空 → 又填满」的反复循环
    if (d->m_iconCache.size() >= kMaxIconCacheEntries)
    {
        d->m_iconCache.clear();
        d->m_indexedIcons.clear();
    }
    // 从第一个条目重新开始：重新过滤、改图标尺寸都会走到这里
    d->m_warmCursor = 0;
    if (d->m_warmScheduled)
    {
        return;  // 已经排入下一批，批次内部会按新游标继续
    }
    d->m_warmScheduled = true;
    QTimer::singleShot(0, this, &LaunchPadWindow::warmIconBatch);
}

}  // namespace my_dock::ui
