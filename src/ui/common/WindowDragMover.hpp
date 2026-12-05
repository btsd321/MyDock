/**
 * @file   WindowDragMover.hpp
 * @brief  无边框对话框的拖动：按下记偏移、移动时反推窗口左上角、松开结束。
 *
 * @details
 * `Qt::FramelessWindowHint` 的对话框没有系统标题栏可拖。各设置 / 选择对话框原先各自
 * 实现同一套 `m_dragging / m_dragOffset` 逻辑（6 份），这里抽成组合对象：
 * - `press()`：左键按下（且调用方的命中条件满足）时记录「光标全局坐标 - 窗口左上角」；
 * - `move()`：拖动中按左键移动窗口位置；
 * - `release()`：左键松开时结束拖动（不结束会让标志一直为真，之后任何移动都拖动窗口）。
 *
 * @note 只处理左键；右击 / 中键与子控件自己消费的事件都交给调用方的基类处理。
 * @note 不是 QObject：没有信号，也不参与事件分发，由调用方在三个鼠标事件里显式调用。
 */
#pragma once

#include <QPoint>
#include <QtGlobal>

class QMouseEvent;
class QWidget;

namespace my_dock::ui
{
/**
 * @brief 无边框窗口的拖动状态机。
 */
class WindowDragMover final
{
public:
    WindowDragMover() = default;

    /**
     * @brief 处理鼠标按下：满足条件时开始拖动。
     * @param window 要拖动的窗口。
     * @param event 鼠标事件。
     * @param allowed 调用方的命中条件（例如「必须按在面板本体上」）；false 时不开始拖动。
     * @return 事件已被消费（调用方应直接返回）返回 true。
     */
    bool press(QWidget* window, QMouseEvent* event, bool allowed = true);

    /**
     * @brief 处理鼠标移动：拖动中把窗口移到新位置。
     * @param window 要拖动的窗口。
     * @param event 鼠标事件。
     * @return 事件已被消费返回 true（拖动中且左键仍按下）。
     */
    bool move(QWidget* window, QMouseEvent* event);

    /**
     * @brief 处理鼠标松开：左键松开时结束拖动。
     * @param event 鼠标事件。
     */
    void release(QMouseEvent* event);

    /// @brief 是否正在拖动。
    bool isDragging() const;

private:
    bool m_dragging{false};  ///< 是否正在拖动窗口
    QPoint m_offset;         ///< 拖动时「光标全局坐标 - 窗口左上角」的偏移
};
}  // namespace my_dock::ui
