/**
 * @file   DockHoverPreview.hpp
 * @brief  Dock 的悬停切换与窗口预览条：图标名提示、预览锚点与存续轮询。
 *
 * @details
 * 悬停是 dock 上的一层鼠标交互状态：光标停在哪个条目、指针形状、停稳后的图标名提示，
 * 以及悬停在运行中的 App 条目上时弹出的 DWM 预览条（`ThumbnailView`）。
 *
 * 预览条是独立顶层窗口，光标穿到它上面时 dock 会收到 leaveEvent，所以「还要不要保留预览」
 * 不能只看窗口的 enter / leave：由保活带（纯几何在 `dock::previewKeepAliveZone`）与预览条
 * 自身矩形一起兜住，存续轮询只在「既不在 dock 上、也不在保活带或预览条上」时才收起。
 * 两处判定的坐标系都是**屏幕坐标**，dock 的客户区坐标换算不过来。
 *
 * 条目数据、布局几何、指针形状、悬停下标、重绘与自动隐藏都属于窗口：本类只持有预览自己的
 * 状态（预览锚点、提示与轮询两个定时器的启停），其余一律通过 `Callbacks` 注入，
 * 因此不直接依赖 `DockWindow`。
 *
 * @note
 * - 只在 GUI 线程使用。
 * - `ThumbnailView` 与两个定时器由窗口持有并配置（间隔、单次、超时槽都在窗口侧），
 *   生命周期必须长于本对象。
 * - `updateHover()` 在悬停下标未变化时直接返回，指针形状 / 预览 / 提示都不会被重算。
 */
#pragma once

#include <QList>
#include <QPair>
#include <QPoint>
#include <QRect>
#include <QString>
#include <Qt>
#include <QtGlobal>
#include <functional>

class QTimer;
class QWidget;

namespace my_dock::ui
{
class ThumbnailView;

/**
 * @brief 悬停切换与预览条状态的持有者。
 */
class DockHoverPreview final
{
public:
    /**
     * @brief 窗口侧与悬停相关的上下文快照。
     * @note 每次判定都重新取一次：这些都是窗口的即时状态，缓存下来会读到过期值。
     */
    struct Context
    {
        qsizetype itemCount{0};             ///< 条目总数
        qsizetype hoverIndex{-1};           ///< 当前悬停下标，-1 表示无悬停
        Qt::Edge dockEdge{Qt::BottomEdge};  ///< dock 停靠边，决定预览方向与提示锚点偏移
        bool dragging{false};               ///< 是否已进入拖动排序
        bool externalDragActive{false};     ///< 是否有外部拖入正压在 dock 上
        bool contextMenuOpen{false};        ///< 右键菜单 / 模态是否打开
        bool namesHidden{false};            ///< 设置里是否隐藏图标名
        bool underMouse{false};             ///< 光标是否压在本窗口上
    };

    /// @brief 窗口侧需要提供的回调。
    struct Callbacks
    {
        /// @brief 读取窗口当前上下文。
        std::function<Context()> context;
        /// @brief 写入悬停下标，-1 表示无悬停。
        std::function<void(qsizetype)> setHoverIndex;
        /// @brief 悬停高亮的指针形状：true 用手型，false 恢复默认。
        std::function<void(bool)> setPointingCursor;
        /// @brief 该条目此时是否要弹窗口预览（设置允许且条目在运行）。
        std::function<bool(qsizetype)> wantsPreview;
        /// @brief 该条目的可切换窗口句柄与标题；没有可展示窗口时为空。
        std::function<QList<QPair<quintptr, QString>>(qsizetype)> previewWindows;
        /// @brief 预览锚点（屏幕坐标）：交叉轴取整条 dock 厚度，主轴跟随该条目本帧矩形。
        std::function<QRect(qsizetype)> previewAnchorGlobal;
        /// @brief 条目显示名。
        std::function<QString(qsizetype)> itemName;
        /// @brief 提示框锚点（屏幕坐标），参数为提示框宽度估算（0 表示不需要左移）。
        std::function<QPoint(qsizetype, qint32)> tipAnchor;
        /// @brief 清掉悬停残留（光标主轴位置与放大强度）。
        std::function<void()> clearHoverResidue;
        /// @brief 请求窗口重绘一帧。
        std::function<void()> repaint;
        /// @brief 排一次延迟自动隐藏。
        std::function<void()> scheduleHide;
        /// @brief 提示框的宿主窗口（tooltip 跟随它显隐）。
        std::function<QWidget*()> hostWindow;
    };

    /**
     * @brief 构造悬停与预览协作者。
     * @param thumbnail 窗口预览条，由窗口持有。
     * @param tipTimer 图标名提示的延迟定时器，窗口已设为单次并配好间隔。
     * @param previewTimer 预览存续轮询定时器，窗口已配好间隔与超时槽。
     */
    DockHoverPreview(ThumbnailView& thumbnail, QTimer& tipTimer, QTimer& previewTimer);

    /**
     * @brief 注入窗口侧回调（构造后立即调用一次，全部字段都要填）。
     * @param callbacks 回调集合。
     * @note 注入之前不得调用本类的业务方法：空回调会被直接调用。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 切换悬停下标，并在变化时更新指针形状、预览条与（延迟显示的）提示文本。
     * @param index 新的悬停下标，-1 表示无。
     * @note 提示框不在悬停切换的那一刻显示，而是交给窗口侧 kTipDelayMs 的单次定时器，
     *       避免扫过图标时反复创建 / 移动 tooltip 窗口（右侧停靠会因此掉帧）。
     * @note 光标离开所有条目（index < 0 或超出条目数）时，只要它还停在预览保活带里就保留
     *       预览与存续轮询，否则用户穿过图标与预览条之间的间隙时预览会立刻消失，永远点不到
     *       缩略图。
     * @note 切到有效条目时按该条目自身的判据处理、**不看**保活带：要弹预览就建预览条并按
     *       新锚点继续轮询，不弹预览（设置关闭或条目未运行）则直接收起预览。
     */
    void updateHover(qsizetype index);

    /**
     * @brief 光标是否还该保留预览（屏幕坐标）。
     * @return 预览可见，且光标落在保活带内或预览条自身上返回 true。
     * @note 进入预览条时 dock 会收到 leaveEvent、`underMouse()` 也会变成 false，
     *       存续轮询只能靠它判断「用户还停在预览上」。
     */
    bool cursorOverPreview() const;

    /**
     * @brief 收起预览条并停止存续轮询，同时清空记录下来的触发图标矩形。
     */
    void hidePreview();

    /**
     * @brief 激活预览条里被点中的窗口，然后收起预览。
     * @param handle 目标窗口句柄（HWND 的 quintptr 形式）。
     * @note 激活失败只记 qCWarning 日志，预览照样收起：点过了就不该再挡在桌面上。
     * @note 激活后清掉悬停残留并重排自动隐藏，避免 dock 挂在桌面上不走。
     */
    void activatePreviewWindow(quintptr handle);

    /**
     * @brief 轮询：只有当光标既不在 dock 上也不在保活带 / 预览条上时才收起预览。
     */
    void pollPreviewHover();

    /**
     * @brief 悬停停稳后显示图标名提示。
     * @note 由窗口侧的提示定时器触发；拖拽中、外部拖入、右键菜单打开或隐藏图标名时不显示。
     */
    void showHoverTip();

private:
    /**
     * @brief 当前预览的保活带：覆盖「触发图标 → 间隙 → 预览条近边」的窄带（屏幕坐标）。
     * @return 保活带矩形；预览不可见或没有记录锚点图标时返回空矩形。
     * @note 几何由纯函数 dock::previewKeepAliveZone 计算，可无 GUI 单测。
     * @note 保活带只覆盖间隙方向上的通道，**不含预览条整条宽度**：预览条通常比图标宽
     *       一个数量级，一个装下两者的矩形会横向铺满整条 dock，光标沿同排移动就会被误判。
     *       因此「光标是否还该保留预览」要同时看保活带与预览条自身矩形。
     */
    QRect previewKeepAliveZone() const;

    ThumbnailView& m_thumbnail;  ///< 窗口预览条（窗口持有）
    QTimer& m_tipTimer;          ///< 图标名提示的延迟定时器（窗口持有并配置）
    QTimer& m_previewTimer;      ///< 预览存续轮询定时器（窗口持有并配置）
    Callbacks m_callbacks;       ///< 窗口侧回调
    /// 触发当前预览的图标矩形（**屏幕坐标**），保活带的起点；预览未显示时为空。
    /// 用屏幕坐标是因为预览条是独立顶层窗口，无法用 dock 的客户区坐标换算
    QRect m_previewAnchor;

    /// 提示框相对文字宽度的额外余量（边框 + 内边距，逻辑像素）。
    /// 它决定右侧停靠时锚点左移多少：估小了提示框仍会压住图标与光标，
    /// 掉帧会复现，因此宁可略大；换字体或系统缩放后要复核右侧边的帧计时。
    static constexpr qint32 kTipPaddingEstimate = 28;
};
}  // namespace my_dock::ui
