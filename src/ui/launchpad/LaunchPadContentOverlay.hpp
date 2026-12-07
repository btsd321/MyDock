/**
 * @file   LaunchPadContentOverlay.hpp
 * @brief  启动台内容层：把图标网格、文字与滚动条画在 DComp 视频层之上。
 *
 * @details
 * 窗口呈现方式下的背景视频由平台插件的 DComp visual 提供，位于 Qt 内容之下；启动台的
 * QPainter 内容（图标网格、文字、滚动条、拖放指示）由本控件绘制。控件铺满窗口并保持透明，
 * LaunchPadWindow::paintEvent 只把重绘请求转给它，绘制实现仍是 LaunchPadWindow::paintContent()。
 *
 * @note 内容层不接收鼠标：命中测试、拖放与键盘交互仍由启动台窗口处理，所以设了
 *       `WA_TransparentForMouseEvents`。
 */
#pragma once

#include <QWidget>

namespace my_dock::ui
{
class LaunchPadWindow;

/**
 * @brief 启动台的内容绘制层。
 */
class LaunchPadContentOverlay final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造。
     * @param window 所属启动台窗口（内容绘制与状态都在它那里）。
     */
    explicit LaunchPadContentOverlay(LaunchPadWindow* window);

protected:
    /// @brief 绘制启动台内容（图标网格、文字、滚动条、拖放指示）。
    void paintEvent(QPaintEvent* event) override;

private:
    LaunchPadWindow* m_window;  ///< 所属启动台窗口
};
}  // namespace my_dock::ui
