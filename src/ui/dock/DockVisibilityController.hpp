/**
 * @file   DockVisibilityController.hpp
 * @brief  自动隐藏的状态机：dock 什么时候该收起、什么时候不能收起、免打扰怎么进出。
 *
 * @details
 * 这套状态原先以五个成员（`m_hidden` / `m_doNotDisturb` / `m_userHidden` /
 * `m_contextMenuOpen` / 按下状态）散在 `DockWindow` 里，判定条件又与「自动隐藏开关、
 * 启动台是否占屏、几何是否就绪」交叉，任何一条漏判都会变成「隐藏后唤不出来」。
 * 抽成独立状态机之后：
 * - 判定是纯函数 `shouldScheduleHide()`，可以无 GUI 单测；
 * - 状态只在控制器里改，窗口通过 `hideTimerFired()` 收到「该收起了」；
 * - 动画、几何、工作区预留仍留在窗口里（那些是绘制与 Win32 的事）。
 *
 * @note 控制器不碰 QWidget / Win32：只发信号，由窗口决定怎么滑出、怎么释放工作区。
 */

#pragma once

#include <QObject>
#include <QTimer>
#include <QtGlobal>

namespace my_dock::ui
{
/**
 * @brief dock 可见性状态机。
 */
class DockVisibilityController : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造控制器（隐藏延迟先用默认值，由 `setHideDelayMs()` 覆盖）。
     * @param parent 可选的 QObject 父对象。
     */
    explicit DockVisibilityController(QObject* parent = nullptr);

    // ---- 外部事实（窗口在状态变化时同步进来） ----

    /// @brief 设置鼠标离开后的延迟隐藏时长（毫秒）。
    void setHideDelayMs(qint32 milliseconds);
    /// @brief 当前延迟隐藏时长。
    qint32 hideDelayMs() const;

    /// @brief 自动隐藏开关（来自 dock 设置）。
    void setAutoHide(bool enabled);
    /// @brief 启动台是否正在占用屏幕（占用期间不隐藏）。
    void setLaunchPadActive(bool active);
    /// @brief 可见矩形是否已经算好（未就绪时不排队隐藏）。
    void setGeometryReady(bool ready);
    /// @brief 是否有外部拖拽（资源管理器 / 桌面拖入）正压在 dock 上。
    /// @note 拖放期间 dock 必须留在原位：收起后用户无处释放，`dragMoved` 也再收不到。
    ///       进入该状态会立即取消待执行的隐藏。窗口在 `dragActiveChanged` 里同步它。
    void setExternalDragActive(bool active);

    // ---- 状态查询 ----

    /// @brief dock 当前是否处于隐藏态。
    bool isHidden() const;
    /// @brief 是否处于免打扰（隐藏后不再随光标唤出）。
    bool isDoNotDisturb() const;
    /// @brief 是否是用户主动隐藏（免打扰 / 热键），而不是自动隐藏。
    bool isUserHidden() const;
    /// @brief 右键菜单是否打开（打开期间不隐藏）。
    bool isContextMenuOpen() const;

    /// @brief 是否有外部拖拽正压在 dock 上（拖放期间不隐藏）。
    bool isExternalDragActive() const;

    // ---- 事件 ----

    /// @brief 右键菜单开合。
    void setContextMenuOpen(bool open);
    /// @brief 文件夹列表菜单（FolderMenu）开合。
    /// @param open true 表示菜单展开中。
    /// @note 与右键菜单同样「打开期间不自动隐藏」：在列表菜单的「选择状态」下指针会移到
    ///       别的 dock 图标上去点它，此时 dock 滑走会把菜单留在空处。打开时会顺带撤销
    ///       已经排队的隐藏。
    void setFolderMenuOpen(bool open);
    /// @brief 条目按下状态（按下开始 / 结束）。
    void setPressActive(bool active);
    /// @brief 记录「这次隐藏是用户主动要求的」。
    void setUserHidden(bool hidden);

    /**
     * @brief 现在是否应该排队隐藏（纯判定，不启动定时器）。
     * @return 应当隐藏返回 true。
     * @note 判据：自动隐藏开着、当前可见、没有菜单/按下/外部拖放、几何就绪、启动台没占屏。
     */
    bool shouldScheduleHide() const;

    /**
     * @brief 按 `shouldScheduleHide()` 的判断启动延迟隐藏定时器。
     * @return 真的启动了定时器返回 true。
     */
    bool scheduleHide();

    /**
     * @brief 是否有待执行的延迟隐藏。
     * @return 隐藏定时器正在计时返回 true。
     * @note 供轮询使用：重复 scheduleHide() 会每次重启定时器，延迟隐藏就永远等不到，
     *       所以轮询只在没有待执行隐藏时才排。
     */
    bool isHidePending() const;

    /// @brief 取消待执行的隐藏。
    void cancelHide();

    /// @brief 进入免打扰：立刻取消待隐藏，并标记为用户主动隐藏。
    void enterDoNotDisturb();

    /// @brief 退出免打扰。
    void leaveDoNotDisturb();

    /// @brief 记录「已经收起了」：清掉待隐藏定时器。
    void markHidden();

    /// @brief 记录「已经唤出」：清掉隐藏与免打扰标记。
    void markShown();

Q_SIGNALS:
    /// @brief 延迟到期：窗口在这里播放滑出动画。
    void hideTimerFired();

private:
    QTimer m_hideTimer;                ///< 延迟隐藏定时器
    qint32 m_hideDelayMs{400};         ///< 当前延迟（毫秒）
    bool m_autoHide{true};             ///< 自动隐藏开关
    bool m_launchPadActive{false};     ///< 启动台是否占屏
    bool m_geometryReady{true};        ///< 可见矩形是否就绪
    bool m_hidden{false};              ///< 是否已隐藏
    bool m_doNotDisturb{false};        ///< 免打扰
    bool m_userHidden{false};          ///< 用户主动隐藏
    bool m_contextMenuOpen{false};     ///< 右键菜单打开中
    bool m_folderMenuOpen{false};      ///< 文件夹列表菜单打开中
    bool m_externalDragActive{false};  ///< 外部拖拽压在 dock 上（拖放期间不隐藏）
};
}  // namespace my_dock::ui
