/**
 * @file   RhiBackdropWidget.hpp
 * @brief  启动台背景的 GPU 控件：用 QRhi（D3D11）把视频帧画成全屏 quad。
 *
 * @details
 * 启动台是一个窗口、一层合成：本控件只负责背景，图标网格与搜索框由上层控件用 QPainter 叠在
 * 它之上。因此不需要 DirectComposition 的独立 visual，也就没有「visual 盖住 QPainter 内容」
 * 的问题。
 *
 * @note 只在 Windows + D3D11 后端下创建；初始化失败时上层回退到像素路径。
 */
#pragma once

#include <QColor>
#include <QRhiWidget>
#include <QtGlobal>

class QRhiCommandBuffer;

namespace my_dock::ui
{
/**
 * @brief 启动台背景的 QRhi 控件。
 */
class RhiBackdropWidget final : public QRhiWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造。
     * @param parent 父控件。
     */
    explicit RhiBackdropWidget(QWidget* parent = nullptr);

    /**
     * @brief 设置背景填充色（在没有视频纹理时显示）。
     * @param color 颜色。
     */
    void setClearColor(const QColor& color);

protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void render(QRhiCommandBuffer* cb) override;

private:
    QColor m_clear{30, 30, 34};  ///< 无纹理时的填充色
};
}  // namespace my_dock::ui
