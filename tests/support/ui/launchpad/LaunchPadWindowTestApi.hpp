/**
 * @file   LaunchPadWindowTestApi.hpp
 * @brief  `LaunchPadWindow` 的测试入口：一个 friend 结构体收全部观察与驱动接口。
 *
 * @details
 * 与 `DockWindowTestApi` 同一套约定：
 * - 声明集中在本文件（`tests/support/ui/launchpad/`，与 `src/ui/launchpad/` 同构），
 * - `LaunchPadWindow.hpp` 只留前置声明与 `friend struct LaunchPadWindowTestApi;`，
 * - 只在定义了 `MYDOCK_TESTING` 的测试目标里编译。
 *
 * 方法都是 `static`，接收者作第一个参数（观察用 `const LaunchPadWindow&`，驱动用
 * `LaunchPadWindow&`），调用形如 `LaunchPadWindowTestApi::cellCenter(window, 0)`。
 *
 * @note 实现内联：测试目标用 `MYDOCK_TESTING` 重编 `src/ui/launchpad/*.cpp`，不能再混链
 *       不带该宏的静态库（会拿到两套类布局）。
 * @warning 生产代码不得包含本文件。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "LaunchPadWindowTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

// 用例要观察成员状态（`d->m_*`），必须有 `LaunchPadWindow::Private` 的完整定义；
// 这是内部头 `LaunchPadWindow_p.hpp` 在生产代码之外的唯一包含方。
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindow_p.hpp"
#include "ui/launchpad/StubLaunchPadSource.hpp"

namespace my_dock::ui
{
/**
 * @brief 启动台窗口的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct LaunchPadWindowTestApi
{
    // ---- 场景注入 ----

    /**
     * @brief 用内存条目替换数据源（不碰真实索引与配置文件）。
     * @param window 目标窗口。
     * @param entries 全量条目列表。
     * @note 内部建一个只存在于测试目标里的假数据源并 `setSource()` 到它。
     */
    static void setEntries(LaunchPadWindow& window, const QList<launcher::LaunchEntry>& entries)
    {
        if (window.d->m_testSource == nullptr)
        {
            window.d->m_testSource = std::make_unique<StubLaunchPadSource>();
        }
        static_cast<StubLaunchPadSource*>(window.d->m_testSource.get())->setEntries(entries);
        window.setSource(window.d->m_testSource.get());
    }

    /**
     * @brief 改写假数据源里的外观设置（不影响真实配置文件）。
     * @param window 目标窗口。
     * @param settings 新设置。
     * @note 只写设置、不触发额外刷新（数据源尚未绑定时会顺带绑定）；用例自己决定何时
     *       调用 refresh()，才能断言「改设置后刷新会重绘背景 / 重算放置区域」。
     * @note 窗口已绑定别的数据源时明确拒绝，避免把真实模型 / 用例自己的 FakeSource
     *       替换成空 stub、把条目丢掉。
     */
    static void setSettings(LaunchPadWindow& window, const launcher::LaunchPadSettings& settings)
    {
        if (window.d->m_source != nullptr && window.d->m_source != window.d->m_testSource.get())
        {
            qCWarning(lcLaunchpad)
                << "setSettingsForTesting ignored: window is bound to another source";
            return;
        }
        if (window.d->m_testSource == nullptr)
        {
            window.d->m_testSource = std::make_unique<StubLaunchPadSource>();
        }
        static_cast<StubLaunchPadSource*>(window.d->m_testSource.get())->setSettings(settings);
        if (window.d->m_source == nullptr)
        {
            window.setSource(window.d->m_testSource.get());
        }
    }

    /**
     * @brief 构建右键菜单但不 exec()。
     * @param window 目标窗口。
     * @param globalIndex 条目下标；-1 表示空白处。
     * @return 新菜单，调用方用 `QScopedPointer` 管理生命周期。
     */
    static QMenu* createContextMenu(LaunchPadWindow& window, qsizetype globalIndex)
    {
        return window.createContextMenu(globalIndex);
    }

    /**
     * @brief 打开 / 关闭批量编辑态。
     * @param window 目标窗口。
     * @param enabled true 进入批量编辑。
     */
    static void setBatchEditing(LaunchPadWindow& window, bool enabled)
    {
        window.setBatchEditing(enabled);
    }

    /**
     * @brief 让接下来的空白处点击在给定时间内不退出。
     * @param window 目标窗口。
     * @param milliseconds 抑制时长（毫秒）。
     */
    static void suppressBlankClick(LaunchPadWindow& window, qint64 milliseconds)
    {
        window.d->m_blankClickSuppressMs = milliseconds;
        window.d->m_blankClickGuard.restart();
    }

    // ---- 状态观察 ----

    /// @brief 选中项在过滤结果里的下标（没有选中为 -1）。
    static qsizetype selectedIndex(const LaunchPadWindow& window)
    {
        return window.d->m_selected;
    }

    /// @brief 当前是否处于批量编辑模式。
    static bool isBatchEditing(const LaunchPadWindow& window)
    {
        return window.d->m_batchEditing;
    }

    /// @brief 当前滚动偏移。
    static qint32 scrollOffset(const LaunchPadWindow& window)
    {
        return window.d->m_scrollOffset;
    }

    /// @brief 最大滚动偏移。
    static qint32 maxScroll(const LaunchPadWindow& window)
    {
        return window.d->m_maxScroll;
    }

    /**
     * @brief 设置滚动偏移（走与滚轮同一条夹取路径）。
     * @param window 目标窗口。
     * @param offset 目标偏移；会被夹到 `0..maxScroll`。
     */
    static void setScrollOffset(LaunchPadWindow& window, qint32 offset)
    {
        window.setScrollOffset(offset);
    }

    /// @brief 当前每行列数。
    static qsizetype gridColumns(const LaunchPadWindow& window)
    {
        return window.d->m_flowColumns;
    }

    /// @brief 当前放置区矩形（窗口坐标）。
    static QRect gridArea(const LaunchPadWindow& window)
    {
        return window.d->m_gridArea;
    }

    /// @brief 滚动条矩形（窗口坐标）。
    static QRect scrollBarRect(const LaunchPadWindow& window)
    {
        return window.d->m_scrollBarRect;
    }

    /// @brief 最近一次绘制壁纸时叠加的不透明度（-1 表示最近一次绘制没有壁纸）。
    static qint32 lastPaintedBackgroundOpacity(const LaunchPadWindow& window)
    {
        return window.d->m_lastPaintedBackgroundOpacity;
    }

    /// @brief 背景真正重新生成过几次。
    static qint32 backgroundReloadCount(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.reloadCount();
    }

    /// @brief 当前背景位图的缓存键（没有位图时为空串）。
    static QString backgroundKey(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.staticBackdrop().key();
    }

    /// @brief 当前纯色背景颜色（不是纯色来源时无效）。
    static QColor solidBackdropColor(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.solidColor();
    }

    // ---- 动态背景 ----

    /**
     * @brief 替换背景来源判定用的探测函数（不读本机 Wallpaper Engine 与系统壁纸）。
     * @param window 目标窗口。
     * @param probes 探测函数集；用例负责让被捕获的状态比窗口活得久。
     */
    static void setBackdropProbes(LaunchPadWindow& window, wallpaper::BackdropProbes probes)
    {
        window.d->m_backdropPresenter.probes() = std::move(probes);
    }

    /// @brief 当前动态背景帧（首帧到达前与静态背景时为空图）。
    static QImage backdropFrame(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.frame();
    }

    /// @brief 是否有动态背景播放器在工作。
    static bool hasBackdropPlayer(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.hasPlayer();
    }

    /// @brief 动态背景帧轮询定时器是否在运行。
    static bool framePollActive(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.framePollActive();
    }

    /// @brief 动态背景帧率上限。
    static qint32 backdropMaxFps(const LaunchPadWindow& window)
    {
        return window.d->m_backdropPresenter.maxFps();
    }

    /// @brief 立即执行一次帧轮询（不等定时器）。
    static void pollBackdropFrame(LaunchPadWindow& window)
    {
        window.d->m_backdropPresenter.pollFrame();
    }

    /// @brief 立即执行一次背景刷新（不等去抖定时器）。
    static void reloadBackground(LaunchPadWindow& window)
    {
        window.d->m_backdropPresenter.reload();
    }

    // ---- 几何与命中 ----

    /**
     * @brief 命中测试：与鼠标事件走同一个函数。
     * @param window 目标窗口。
     * @param position 窗口坐标。
     * @return 条目下标；没有命中返回 -1。
     */
    static qsizetype hitTest(const LaunchPadWindow& window, const QPoint& position)
    {
        return window.indexAt(position);
    }

    /**
     * @brief 某一格的中心（窗口坐标）。
     * @param window 目标窗口。
     * @param pageLocalIndex 页面内下标。
     * @return 格子中心。
     */
    static QPoint cellCenter(const LaunchPadWindow& window, qsizetype pageLocalIndex)
    {
        return window.flowCellRect(pageLocalIndex).center();
    }

    /**
     * @brief 某条目角标的中心点。
     * @param window 目标窗口。
     * @param globalIndex 条目下标。
     * @param editBadge true 取「编辑」角标，false 取「删除」角标。
     * @return 角标中心；下标非法时返回空点。
     */
    static QPoint badgeCenter(const LaunchPadWindow& window, qsizetype globalIndex, bool editBadge)
    {
        return badgeRect(window, globalIndex, editBadge).center();
    }

    /**
     * @brief 某条目角标的矩形。
     * @param window 目标窗口。
     * @param globalIndex 条目下标。
     * @param editBadge true 取「编辑」角标，false 取「删除」角标。
     * @return 角标矩形；下标非法时返回空矩形。
     */
    static QRect badgeRect(const LaunchPadWindow& window, qsizetype globalIndex, bool editBadge)
    {
        // 单页布局：全局下标就是页内下标
        const qsizetype local = globalIndex;
        if (local < 0)
        {
            return {};
        }
        return window.badgeRect(local, editBadge ? LaunchPadWindow::BadgeKind::Edit
                                                 : LaunchPadWindow::BadgeKind::Delete);
    }

    /**
     * @brief 取网格区内一个不属于任何格子与角标的空白点。
     * @param window 目标窗口。
     * @return 窗口坐标；网格铺满找不到空白时退回网格区中心。
     */
    static QPoint blankAreaPoint(const LaunchPadWindow& window)
    {
        // 网格整体在可用区居中，条目不满一页时左上角一定是空白；
        // 先试这个点，命中不到（极端布局：网格铺满）再按 8px 步长扫描整个网格区
        const QPoint preferred = window.d->m_gridArea.topLeft() + QPoint(2, 2);
        const auto isEmptyAt = [&window](const QPoint& candidate)
        {
            return window.indexAt(candidate) < 0 && window.badgeAt(candidate).globalIndex < 0;
        };
        if (window.d->m_gridArea.contains(preferred) && isEmptyAt(preferred))
        {
            return preferred;
        }

        for (qint32 y = window.d->m_gridArea.top(); y <= window.d->m_gridArea.bottom(); y += 8)
        {
            for (qint32 x = window.d->m_gridArea.left(); x <= window.d->m_gridArea.right(); x += 8)
            {
                const QPoint candidate(x, y);
                if (isEmptyAt(candidate))
                {
                    return candidate;
                }
            }
        }
        return window.d->m_gridArea.center();
    }

    // ---- 外部拖入 ----

    /// @brief 当前插入下标（-1 表示没有拖入）。
    static qint32 dropInsertionIndex(const LaunchPadWindow& window)
    {
        return window.d->m_dropInsertion;
    }

    /// @brief 让位动画的进度 0..1。
    static qreal dropAnimationProgress(const LaunchPadWindow& window)
    {
        return window.d->m_dropProgress;
    }

    /// @brief 占位格矩形（没有拖入时为空）。
    static QRect dropPreviewCellRect(const LaunchPadWindow& window)
    {
        return window.d->m_dropInsertion >= 0
                   ? window.dropPreviewCellRect(window.d->m_dropInsertion)
                   : QRect();
    }

    /**
     * @brief 某条目这一帧实际画在哪（含让位位移）。
     * @param window 目标窗口。
     * @param index 条目下标。
     * @return 绘制矩形。
     */
    static QRect drawnCellRect(const LaunchPadWindow& window, qsizetype index)
    {
        return window.drawnCellRect(index);
    }

    /// @brief 拖动预览允许绘制的区域（窗口坐标）。
    static QRect dropPaintArea(const LaunchPadWindow& window)
    {
        return window.paintClipRect();
    }

    // ---- 帧间隔与波浪动画 ----

    /// @brief 入场 / 让位定时器的当前间隔（毫秒）。
    static qint32 animationFrameInterval(const LaunchPadWindow& window)
    {
        // 两个定时器由 setRenderFps() 一起改；返回入场定时器的值即可
        return window.d->m_slideTimer.interval();
    }

    /**
     * @brief 打开 / 关闭波浪动画（默认关闭，用例需要时显式打开）。
     * @param window 目标窗口。
     * @param enabled true 允许入场 / 退场波浪。
     */
    static void setSlideAnimationEnabled(LaunchPadWindow& window, bool enabled)
    {
        window.d->m_testSlideAnimationEnabled = enabled;
    }

    /// @brief 当前是否在播放入场 / 退场动画。
    static bool slideAnimationActive(const LaunchPadWindow& window)
    {
        return window.d->m_slidePhase != launcher::SlidePhase::Idle;
    }

    /**
     * @brief 冻结动画进度后读取某格可见度。
     * @param window 目标窗口。
     * @param index 格子下标。
     * @return 1 表示在位，0 表示完全滑出。
     */
    static qreal cellSlideVisibility(const LaunchPadWindow& window, qsizetype index)
    {
        return window.cellSlideVisibility(index);
    }

    /**
     * @brief 把动画进度直接推进到指定毫秒（不依赖真实等待）。
     * @param window 目标窗口。
     * @param ms 动画已播放时间。
     */
    static void setSlideElapsed(LaunchPadWindow& window, qint64 ms)
    {
        window.d->m_slideElapsedMs = ms;
        window.update();
    }

    /**
     * @brief 某一格当前的滑入 / 滑出位移。
     * @param window 目标窗口。
     * @param index 格子下标。
     * @return 位移（逻辑像素）。
     */
    static QPoint cellSlideOffset(const LaunchPadWindow& window, qsizetype index)
    {
        return window.cellSlideOffset(index);
    }
};
}  // namespace my_dock::ui
