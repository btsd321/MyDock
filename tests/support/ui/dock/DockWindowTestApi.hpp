/**
 * @file   DockWindowTestApi.hpp
 * @brief  `DockWindow` 的测试入口：一个 friend 结构体收全部观察与驱动接口。
 *
 * @details
 * 用例需要看窗口的帧布局、拖放落点、皮肤转发这些内部状态，也需要直接注入条目、设置与
 * 隐藏状态来驱动场景。这些接口不该出现在生产头文件里，也不该散落在 30 多个成员函数上：
 * - 声明集中在本文件（`tests/support/ui/dock/`，与 `src/ui/dock/` 同构），
 * - `DockWindow.hpp` 只留前置声明与 `friend struct DockWindowTestApi;`（生产构建不编译），
 * - 本文件只在定义了 `MYDOCK_TESTING` 的测试目标里编译。
 *
 * 接口形如 `DockWindowTestApi::iconRect(window, 0)`：方法都是 `static`，接收者作第一个参数
 * （观察用 `const DockWindow&`，驱动用 `DockWindow&`），便于 grep 与批量迁移。
 *
 * @note 实现是内联的。不能做成独立静态库：测试目标用 `MYDOCK_TESTING` 重编 `src/ui/dock/*.cpp`，
 *       再链一个不带该宏的库会拿到两套类布局（见 tests/auto/ui/desktop/CMakeLists.txt 的说明）。
 * @warning 生产代码不得包含本文件：`touch` 到它就说明依赖方向错了。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "DockWindowTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include <utility>

#include "dock/MagnifyFrame.hpp"
#include "ui/dock/DockWindow.hpp"
// 用例要观察成员状态（`d->m_*`），必须有 `DockWindow::Private` 的完整定义；这是内部头
// `DockWindow_p.hpp` 在生产代码之外的唯一包含方。
#include "ui/dock/DockWindow_p.hpp"
#include "win/shell/DesktopIconsGuard.hpp"

namespace my_dock::ui
{
/**
 * @brief 目标窗口的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct DockWindowTestApi
{
    // ---- 场景注入 ----

    /**
     * @brief 关掉「首次显示自动拉起宿主」。
     * @param window 目标窗口。
     * @param enable false 表示 showEvent 不再调 `WidgetHostSupervisor::start()`。
     * @note 必须在 `show()` **之前**调用：测试机上不一定有 `my_dock_widgets.exe`，
     *       而 `start()` 会真的 `QProcess` 起一个进程。
     */
    static void setHostAutoStart(DockWindow& window, bool enable)
    {
        window.d->m_widgetHost.setAutoStart(enable);
    }

    /**
     * @brief 替换桌面图标显隐与标记读写的操作集。
     * @param window 目标窗口。
     * @param ops 假实现；用例借此驱动 Alt+I 与退出恢复，不碰真实桌面与注册表。
     * @note 必须在 `toggleDesktopIcons()` / `close()` 之前调用。
     */
    static void setDesktopIconsOps(DockWindow& window, win::DesktopIconsOps ops)
    {
        window.d->m_desktopIcons = win::DesktopIconsGuard(std::move(ops));
    }

    /**
     * @brief 执行一次 Alt+I 的动作。
     * @param window 目标窗口。
     */
    static void toggleDesktopIcons(DockWindow& window)
    {
        window.toggleDesktopIcons();
    }

    /**
     * @brief 按持久化偏好应用一次桌面图标显隐（等价于启动时的 main.cpp 调用）。
     * @param window 目标窗口。
     * @return 与应用方法一致：偏好已满足或成功应用返回 true，查询 / 切换失败返回 false。
     */
    static bool applyDesktopIconsPreference(DockWindow& window)
    {
        return window.applyDesktopIconsPreference(u"test");
    }

    /**
     * @brief 立即重新应用一次皮肤（触发皮肤转发记录）。
     * @param window 目标窗口。
     */
    static void applySkin(DockWindow& window)
    {
        window.applySkin();
    }

    /**
     * @brief 注入条目列表（等价于一次配置加载，不写盘）。
     * @param window 目标窗口。
     * @param items 新的条目列表。
     * @note 与「加载配置后」走同一条几何 / 重绘路径。
     */
    static void setItems(DockWindow& window, const QList<core::DockItem>& items)
    {
        window.d->m_model.setItems(items);
        window.updateScreenGeometry();
        window.warmIconCache();
        window.update();
    }

    /**
     * @brief 当前条目列表（含子项）。
     * @param window 目标窗口。
     * @return 条目列表，供拖放用例断言落库结果。
     */
    static QList<core::DockItem> items(const DockWindow& window)
    {
        return window.d->m_model.items();
    }

    /**
     * @brief 写入设置并立即应用。
     * @param window 目标窗口。
     * @param settings 新设置。
     */
    static void setSettings(DockWindow& window, const core::DockSettings& settings)
    {
        window.d->m_model.setSettings(settings);
        window.applySettings();
    }

    /**
     * @brief 当前设置。
     * @param window 目标窗口。
     * @return 模型里的设置副本。
     */
    static core::DockSettings settings(const DockWindow& window)
    {
        return window.d->m_model.settings();
    }

    // ---- 几何与命中 ----

    /**
     * @brief 第 index 个图标的局部矩形（未叠加让位 / 放大偏移）。
     * @param window 目标窗口。
     * @param index 条目下标。
     * @return 图标矩形；越界时返回空矩形。
     * @note 拖放用例靠它把合成事件的落点放在「某个图标中心」或「两个图标之间」。
     */
    static QRect iconRect(const DockWindow& window, qsizetype index)
    {
        return window.d->m_layout.iconRect(index, window.itemCount());
    }

    /**
     * @brief 命中测试入口：与鼠标事件 / 右键菜单走同一个函数。
     * @param window 目标窗口。
     * @param localPosition 窗口局部坐标。
     * @return 条目下标；落在交叉轴留白或整条之外返回 -1。
     */
    static qsizetype hitIndex(const DockWindow& window, const QPoint& localPosition)
    {
        return dock::hitIndexAt(window.d->m_layout, window.d->m_frameLayout,
                                window.d->m_frameLeadingShift, localPosition, window.itemCount(),
                                window.isDragGeometry());
    }

    /**
     * @brief 条目在当前帧的视觉矩形（含放大缩放与平移，不含让位 / 拖动位移）。
     * @param window 目标窗口。
     * @param index 条目下标；越界返回空矩形。
     * @return 视觉矩形。
     */
    static QRect frameItemRect(const DockWindow& window, qsizetype index)
    {
        return dock::frameItemRect(window.d->m_layout, window.d->m_frameLayout,
                                   window.d->m_frameLeadingShift, index, window.itemCount());
    }

    /// @brief 当前按下的条目下标（-1 表示无）。
    static qsizetype pressedIndex(const DockWindow& window)
    {
        return window.d->m_pressIndex;
    }

    // ---- 帧布局（统一放大内核的输出） ----

    /// @brief 本帧逐条目视觉倍率。
    static QList<qreal> frameScales(const DockWindow& window)
    {
        return window.d->m_frameLayout.scales;
    }

    /// @brief 本帧实际生效的最大倍率（被屏幕余量压过之后的值）。
    static qreal frameMaxScale(const DockWindow& window)
    {
        return window.d->m_frameLayout.effectiveMaxScale;
    }

    /// @brief 本帧起点侧增长量（逻辑像素）。
    static qreal frameLeadingGrowth(const DockWindow& window)
    {
        return window.d->m_frameLayout.leadingGrowth;
    }

    /// @brief 本帧终点侧增长量（逻辑像素）。
    static qreal frameTrailingGrowth(const DockWindow& window)
    {
        return window.d->m_frameLayout.trailingGrowth;
    }

    /// @brief 放大动画器（只读）：断言 amount 的收敛、初始值与被拖拽压住的行为。
    static const MagnifyAnimator& animator(const DockWindow& window)
    {
        return window.d->m_magnify;
    }

    /**
     * @brief 直接写入光标弹簧状态并重算本帧（模拟弹簧过冲）。
     * @param window 目标窗口。
     * @param cursor 条内坐标的光标值，可以故意传负值。
     * @note 会冻结动画定时器：用例据此刻的帧布局断言「负值被夹回条范围」，
     *       而不是被下一帧弹簧覆盖。
     */
    static void forceMagnifyCursor(DockWindow& window, qreal cursor)
    {
        window.d->m_magnifyPointerValid = true;
        window.d->m_magnify.setActive(false);
        window.d->m_magnify.snapTo(cursor, 1.0);
        window.updateMagnifyFrame();
    }

    // ---- 外部拖入落点 ----

    /// @brief 外部拖拽是否正压在窗口上。
    static bool externalDragActive(const DockWindow& window)
    {
        return window.d->m_drop.externalDragActive();
    }

    /// @brief 当前插入下标（0..条目数）；不在插入模式时返回 -1。
    static qsizetype externalDropInsertIndex(const DockWindow& window)
    {
        return window.d->m_drop.insertMode() ? window.d->m_drop.insertIndex() : -1;
    }

    /// @brief 落点所在的 Folder 下标（-1 表示不是文件夹落点）。
    static qsizetype externalDropFolderIndex(const DockWindow& window)
    {
        return window.d->m_drop.folderIndex();
    }

    /// @brief 落点所在的启动台图标下标（-1 表示不是启动台落点）。
    static qsizetype externalDropLaunchPadIndex(const DockWindow& window)
    {
        return window.d->m_drop.launchpadIndex();
    }

    /// @brief 落点提示（插入位虚框 / 容器高亮）是否可见。
    static bool externalDropIndicatorActive(const DockWindow& window)
    {
        return window.d->m_drop.indicatorActive();
    }

    /// @brief 占位块的展开进度 0..1。
    static qreal externalDropOpen(const DockWindow& window)
    {
        return window.d->m_drop.animation().open();
    }

    /**
     * @brief 某个条目的让位偏移。
     * @param window 目标窗口。
     * @param index 条目下标；越界返回 0。
     * @return 主轴偏移（逻辑像素）。
     */
    static qreal externalDropOffset(const DockWindow& window, qsizetype index)
    {
        const QList<qreal>& offsets = window.d->m_drop.animation().offsets();
        return (index >= 0 && index < offsets.size()) ? offsets.at(index) : 0.0;
    }

    /// @brief 让位步进（相邻条目的主轴距离）。
    static qreal dropSlotStride(const DockWindow& window)
    {
        return window.dropSlotStride();
    }

    /// @brief 让位动画定时器的间隔（毫秒）。
    static qint32 dropAnimationInterval(const DockWindow& window)
    {
        return window.d->m_drop.animation().timer().interval();
    }

    // ---- 可见性与帧节奏 ----

    /// @brief 窗口当前是否处于隐藏（自动隐藏 / 用户隐藏）状态。
    static bool dockHidden(const DockWindow& window)
    {
        return window.d->m_visibility.isHidden();
    }

    /// @brief 触发一次隐藏（等价于自动隐藏到边缘）。
    static void hideDock(DockWindow& window)
    {
        window.d->m_visibility.setUserHidden(false);
        window.hideDock();
    }

    /// @brief 触发一次显示。
    static void showDock(DockWindow& window)
    {
        window.showDock();
    }

    /// @brief 切换隐藏 / 显示。
    static void toggleDock(DockWindow& window)
    {
        window.toggleDockVisibility();
    }

    /// @brief 当前生效的渲染帧率（帧率自适应降档后的值）。
    static qint32 effectiveRenderFps(const DockWindow& window)
    {
        return window.d->m_frames.effectiveFps();
    }

    /**
     * @brief 喂一次绘制耗时给帧率自适应逻辑。
     * @param window 目标窗口。
     * @param costMs 本次绘制的耗时（毫秒）。
     * @note 用例里 dock 通常不可见，按「已绘制」喂给它，可见性判定不参与这段逻辑。
     */
    static void notePaintCost(DockWindow& window, qint32 costMs)
    {
        window.d->m_frames.notePaintCost(costMs, true);
    }

    // ---- 皮肤转发 ----

    /// @brief 最近一次转发给宿主的皮肤标识。
    static QString lastSkinPushId(const DockWindow& window)
    {
        return window.d->m_appearance.lastSkinId();
    }

    /// @brief 最近一次转发给宿主的圆角覆盖值。
    static qint32 lastSkinPushCornerRadius(const DockWindow& window)
    {
        return window.d->m_appearance.lastSkinCornerRadius();
    }

    /// @brief 最近一次转发给宿主的不透明度覆盖值。
    static qint32 lastSkinPushOpacity(const DockWindow& window)
    {
        return window.d->m_appearance.lastSkinOpacity();
    }

    /// @brief 皮肤转发的累计次数（构造期至少一次）。
    static qint32 skinPushCount(const DockWindow& window)
    {
        return window.d->m_appearance.pushCount();
    }

    // ---- 菜单 ----

    /**
     * @brief 构建与 `contextMenuEvent` 相同内容的右键菜单，但不 exec()。
     * @param window 目标窗口。
     * @param index 条目下标；-1 表示空白处。
     * @return 新菜单；父对象是窗口，调用方用 `QScopedPointer` 管理生命周期。
     */
    static QMenu* createContextMenu(DockWindow& window, qsizetype index)
    {
        auto* menu = new QMenu(&window);
        window.buildContextMenu(*menu, index);
        return menu;
    }
};
}  // namespace my_dock::ui
