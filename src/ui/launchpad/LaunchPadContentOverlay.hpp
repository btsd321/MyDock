/**
 * @file   LaunchPadContentOverlay.hpp
 * @brief  启动台内容层：把图标网格、搜索框与滚动条画在 GPU 背景之上。
 *
 * @details
 * 启动台在窗口呈现方式下用一个 `QRhiWidget` 画整屏背景视频。子控件总是画在父窗口的
 * `paintEvent` 输出之上，所以背景控件会把窗口自己画的内容盖住。这里用一个铺满窗口的透明子
 * 控件承载原来的 QPainter 内容：层序由控件树决定（背景控件在下、内容层在上），绘制代码仍是
 * 启动台那一份。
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
    /// @brief 绘制启动台内容（图标网格、文字、搜索框、滚动条、拖放指示）。
    void paintEvent(QPaintEvent* event) override;

private:
    LaunchPadWindow* m_window;  ///< 所属启动台窗口
};
}  // namespace my_dock::ui
