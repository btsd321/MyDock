/**
 * @file   RhiBackdropWidget.hpp
 * @brief  启动台背景的 GPU 控件：用 QRhi（D3D11）把宿主共享纹理画成全屏 quad。
 *
 * @details
 * 启动台是一个窗口、一层合成：本控件只负责背景，图标网格与搜索框由上层控件用 QPainter 叠在
 * 它之上。因此不需要 DirectComposition 的独立 visual，也就没有「visual 盖住 QPainter 内容」
 * 的问题。
 *
 * 纹理来自壁纸辅助进程：它把解码结果写进一组共享纹理，句柄经 IPC 交过来，本控件在自己的
 * QRhi 设备上打开这些纹理，每帧只切换采样目标，不做任何 CPU 回读。
 *
 * @note 只在 Windows + D3D11 后端下创建；初始化失败时上层回退到像素路径。
 */
#pragma once

#include <QColor>
#include <QRhiWidget>
#include <QSize>
#include <QStringList>
#include <QtGlobal>
#include <memory>

#include "ui/launchpad/BackdropFrameLayer.hpp"

class QRhiCommandBuffer;

namespace my_dock::ui
{
/**
 * @brief 启动台背景的 QRhi 控件。
 */
class RhiBackdropWidget final : public QRhiWidget, public BackdropFrameLayer
{
    Q_OBJECT

public:
    /**
     * @brief 构造。
     * @param parent 父控件。
     */
    explicit RhiBackdropWidget(QWidget* parent = nullptr);

    ~RhiBackdropWidget() override;

    /**
     * @brief 设置背景填充色（在没有可用纹理时显示）。
     * @param color 颜色。
     */
    void setClearColor(const QColor& color);

    bool setSharedTextures(const QSize& pixelSize, const QStringList& handles,
                           qint32 generation) override;
    void presentFrame(qint32 index, qint32 generation) override;
    void clearSharedTextures() override;

    /// @copydoc BackdropFrameLayer::hasVideoTexture
    bool hasVideoTexture() const override;

protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void render(QRhiCommandBuffer* cb) override;
    void releaseResources() override;

private:
    /**
     * @brief 建顶点缓冲、占位纹理、采样器与图形管线（只建一次）。
     * @param cb 当前帧的命令缓冲，用于立刻提交首批上传。
     */
    void ensurePipeline(QRhiCommandBuffer* cb);

    /**
     * @brief 把待处理的共享纹理句柄建成 QRhiTexture（只能在 initialize/render 内调用）。
     * @param cb 当前帧的命令缓冲。
     * @return 环里至少有一张可用纹理返回 true。
     */
    bool applyPendingHandles(QRhiCommandBuffer* cb);

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace my_dock::ui
