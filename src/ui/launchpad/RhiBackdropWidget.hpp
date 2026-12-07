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

class QRhiBuffer;
class QRhiCommandBuffer;
class QRhiGraphicsPipeline;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;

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
    /// @brief 建顶点缓冲、占位纹理、采样器与图形管线（只建一次）。
    void ensurePipeline();

    QColor m_clear{30, 30, 34};                   ///< 无纹理时的填充色
    QRhiBuffer* m_vertexBuffer{nullptr};          ///< 全屏 quad 顶点
    QRhiTexture* m_texture{nullptr};              ///< 占位纹理
    QRhiSampler* m_sampler{nullptr};              ///< 线性采样
    QRhiShaderResourceBindings* m_srb{nullptr};   ///< 纹理绑定
    QRhiGraphicsPipeline* m_pipeline{nullptr};    ///< 图形管线
    QRhiResourceUpdateBatch* m_updates{nullptr};  ///< 首帧提交的上传批次
};
}  // namespace my_dock::ui
