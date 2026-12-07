/**
 * @file   RhiBackdropWidget.cpp
 * @brief  RhiBackdropWidget 的实现：全屏 quad + 采样宿主共享纹理。
 */
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLoggingCategory>

#include <rhi/qrhi.h>
#include <rhi/qshader.h>

#include "ui/launchpad/RhiBackdropWidget.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
// clang-format on

#include <wrl/client.h>

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcRhiBackdrop, "mydock.launchpad.rhibackdrop")

using Microsoft::WRL::ComPtr;

/// @brief 把诊断信息追加到 %TEMP%\my_dock-perf\dock-dcomp.log（MYDOCK_DOCK_LOG=1 时）。
void logToFile(const QString& text)
{
    if (qEnvironmentVariableIntValue("MYDOCK_DOCK_LOG") != 1)
    {
        return;
    }
    const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
    QDir().mkpath(dir);
    QFile file(QDir(dir).filePath(QStringLiteral("dock-dcomp.log")));
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
    {
        file.write(text.toUtf8());
        file.write("\n");
        file.flush();
    }
}

/**
 * @brief 把字符串形式的共享句柄解析成 HANDLE。
 * @param text 十进制或 0x 前缀的十六进制。
 * @return 解析成功返回句柄；非法返回空。
 */
HANDLE parseHandle(const QString& text)
{
    bool ok = false;
    const qulonglong value = text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)
                                 ? text.mid(2).toULongLong(&ok, 16)
                                 : text.toULongLong(&ok, 10);
    return ok ? reinterpret_cast<HANDLE>(static_cast<quintptr>(value)) : nullptr;
}

/// @brief 从 Qt 资源读取 .qsb 字节并解析成 QShader。
QShader loadShader(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        logToFile(QStringLiteral("shader missing: %1").arg(path));
        return QShader();
    }
    const QByteArray bytes = file.readAll();
    const QShader shader = QShader::fromSerialized(bytes);
    logToFile(QStringLiteral("shader loaded: %1 bytes=%2 valid=%3")
                  .arg(path)
                  .arg(bytes.size())
                  .arg(shader.isValid()));
    return shader;
}
}  // namespace

/// @brief 控件的实现细节（D3D11 与 QRhi 资源都在这里，头文件不碰 Win32 类型）。
struct RhiBackdropWidget::Impl
{
    /// @brief 环里的一张共享纹理及其采样绑定。
    struct Slot
    {
        ComPtr<ID3D11Texture2D> native;            ///< dock 进程内打开的共享纹理
        ComPtr<IDXGIKeyedMutex> mutex;             ///< 与宿主同步用的键控互斥量
        QRhiTexture* texture{nullptr};             ///< QRhi 包装（不拥有 GPU 内存）
        QRhiShaderResourceBindings* srb{nullptr};  ///< 绑定这张纹理的采样资源组
    };

    QColor clear{30, 30, 34};                             ///< 无纹理时的填充色
    QRhiBuffer* vertexBuffer{nullptr};                    ///< 全屏 quad 顶点
    QRhiTexture* placeholder{nullptr};                    ///< 占位纹理（纹理环就绪前显示）
    QRhiSampler* sampler{nullptr};                        ///< 线性采样
    QRhiShaderResourceBindings* placeholderSrb{nullptr};  ///< 占位纹理的采样资源组
    QRhiGraphicsPipeline* pipeline{nullptr};              ///< 图形管线
    std::vector<Slot> ring;                               ///< 纹理环
    bool pipelineReady{false};                            ///< 管线是否已创建成功
    qint32 generation{-1};                                ///< 当前纹理环代号
    qint32 wantedSlot{-1};                                ///< 最近一次帧事件指定的环下标
    qint32 heldSlot{-1};                                  ///< 当前仍持有键控互斥量的环下标
    qint32 drawnSlot{-1};                                 ///< 最近一次实际绘制的环下标
    QSize textureSize;                                    ///< 共享纹理像素尺寸
    quint64 frameCount{0};                                ///< 已渲染帧数（诊断）
    bool grabRequested{false};                            ///< 是否已排过读回（诊断）
    bool hasPendingHandles{false};                        ///< 是否有待建立的纹理环
    QStringList pendingHandles;                           ///< 待建立的句柄
    QStringList ringHandles;                              ///< 当前环的句柄（QRhi 换代后按它重建）
    QSize ringSize;                                       ///< 当前环的纹理像素尺寸
    qint32 ringGeneration{-1};                            ///< 当前环的代号
    QSize pendingSize;                                    ///< 待建立的纹理像素尺寸
    qint32 pendingGeneration{-1};                         ///< 待建立的环代号
    QRhiResourceUpdateBatch* pendingUpdates{nullptr};     ///< 未能在 initialize 里提交的上传批次

    /// @brief 释放当前持有的键控互斥量（换环或清空纹理前调用）。
    void releaseHeldMutex()
    {
        if (heldSlot >= 0 && heldSlot < static_cast<qint32>(ring.size()) &&
            ring[static_cast<size_t>(heldSlot)].mutex != nullptr)
        {
            ring[static_cast<size_t>(heldSlot)].mutex->ReleaseSync(0);
        }
        heldSlot = -1;
    }

    /// @brief 只释放纹理环（换环 / 停止播放），管线与采样器保留。
    void releaseRing()
    {
        releaseHeldMutex();
        for (Slot& slot : ring)
        {
            if (slot.srb != nullptr)
            {
                slot.srb->destroy();
                delete slot.srb;
                slot.srb = nullptr;
            }
            if (slot.texture != nullptr)
            {
                slot.texture->destroy();
                delete slot.texture;
                slot.texture = nullptr;
            }
            slot.mutex.Reset();
            slot.native.Reset();
        }
        ring.clear();
        generation = -1;
        wantedSlot = -1;
        drawnSlot = -1;
    }

    /// @brief 释放全部 QRhi 资源（QRhi 换代或控件销毁前调用）。
    void releaseRhiResources()
    {
        releaseRing();
        if (placeholderSrb != nullptr)
        {
            placeholderSrb->destroy();
            delete placeholderSrb;
            placeholderSrb = nullptr;
        }
        if (placeholder != nullptr)
        {
            placeholder->destroy();
            delete placeholder;
            placeholder = nullptr;
        }
        if (sampler != nullptr)
        {
            sampler->destroy();
            delete sampler;
            sampler = nullptr;
        }
        if (vertexBuffer != nullptr)
        {
            vertexBuffer->destroy();
            delete vertexBuffer;
            vertexBuffer = nullptr;
        }
        if (pipeline != nullptr)
        {
            pipeline->destroy();
            delete pipeline;
            pipeline = nullptr;
        }
        pipelineReady = false;
    }
};

/// @brief 构造：只设控件属性，GPU 资源等 initialize() 再建。
RhiBackdropWidget::RhiBackdropWidget(QWidget* parent) : QRhiWidget(parent), m_impl(new Impl)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
}

/// @brief 析构：QRhi 资源留在自己手里，必须在控件销毁前释放。
RhiBackdropWidget::~RhiBackdropWidget()
{
    m_impl->releaseRhiResources();
}

void RhiBackdropWidget::setClearColor(const QColor& color)
{
    m_impl->clear = color;
    update();
}

bool RhiBackdropWidget::setSharedTextures(const QSize& pixelSize, const QStringList& handles,
                                          qint32 generation)
{
    if (pixelSize.isEmpty() || handles.isEmpty())
    {
        return false;
    }
    // 纹理必须在 rhi() 可用的时机创建（initialize/render 内），这里先记下请求。
    // 旧环不在这里释放：等新环导入成功再换，换环期间屏幕上是上一帧而不是占位色
    m_impl->textureSize = pixelSize;
    m_impl->generation = generation;
    m_impl->ringHandles = handles;
    m_impl->ringSize = pixelSize;
    m_impl->ringGeneration = generation;
    m_impl->pendingHandles = handles;
    m_impl->pendingSize = pixelSize;
    m_impl->pendingGeneration = generation;
    m_impl->hasPendingHandles = true;
    update();
    return true;
}

void RhiBackdropWidget::presentFrame(qint32 index, qint32 generation)
{
    if (generation != m_impl->generation || index < 0 ||
        index >= static_cast<qint32>(m_impl->ring.size()))
    {
        return;
    }
    m_impl->wantedSlot = index;
    update();
}

void RhiBackdropWidget::clearSharedTextures()
{
    m_impl->releaseRing();
    m_impl->hasPendingHandles = false;
    m_impl->pendingHandles.clear();
    m_impl->ringHandles.clear();
    m_impl->ringSize = QSize();
    m_impl->ringGeneration = -1;
    m_impl->textureSize = QSize();
    update();
}

bool RhiBackdropWidget::hasVideoTexture() const
{
    return !m_impl->ring.empty();
}

/**
 * @brief 第一次渲染前（以及纹理尺寸/格式变化后）建管线并提交待建的纹理环。
 * @param cb 当前帧的命令缓冲，用于立刻提交顶点与占位纹理上传。
 */
void RhiBackdropWidget::initialize(QRhiCommandBuffer* cb)
{
    ensurePipeline(cb);
    applyPendingHandles(cb);
}

void RhiBackdropWidget::ensurePipeline(QRhiCommandBuffer* cb)
{
    QRhi* r = rhi();
    if (r == nullptr || m_impl->pipeline != nullptr || renderTarget() == nullptr)
    {
        logToFile(QStringLiteral("ensurePipeline skipped: rhi=%1 pipeline=%2 target=%3")
                      .arg(r != nullptr)
                      .arg(m_impl->pipeline != nullptr)
                      .arg(renderTarget() != nullptr));
        return;
    }

    logToFile(QStringLiteral("rhi backend=%1 target=%2x%3 dpr=%4")
                  .arg(static_cast<qint32>(r->backend()))
                  .arg(renderTarget()->pixelSize().width())
                  .arg(renderTarget()->pixelSize().height())
                  .arg(devicePixelRatioF()));

    // 全屏 quad：两个三角形共 6 个顶点（裁剪空间坐标），uv 由顶点着色器按位置换算
    static const float vertices[] = {
        -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,  // 左下、右下、左上
        -1.0f, 1.0f,  1.0f, -1.0f, 1.0f,  1.0f,  // 左上、右下、右上
    };
    m_impl->vertexBuffer = r->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                        static_cast<quint32>(sizeof(vertices)));
    logToFile(QStringLiteral("vertexBuffer created=%1").arg(m_impl->vertexBuffer->create()));

    QRhiResourceUpdateBatch* updates = r->nextResourceUpdateBatch();
    updates->uploadStaticBuffer(m_impl->vertexBuffer, vertices);

    // 占位纹理：纹理环没到或还没打开时显示，避免黑屏
    m_impl->placeholder = r->newTexture(QRhiTexture::RGBA8, QSize(2, 2));
    logToFile(QStringLiteral("placeholder created=%1").arg(m_impl->placeholder->create()));
    QImage placeholderImage(2, 2, QImage::Format_RGBA8888);
    placeholderImage.fill(m_impl->clear);
    updates->uploadTexture(m_impl->placeholder, placeholderImage);

    m_impl->sampler = r->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                    QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    logToFile(QStringLiteral("sampler created=%1").arg(m_impl->sampler->create()));

    m_impl->placeholderSrb = r->newShaderResourceBindings();
    m_impl->placeholderSrb->setBindings({QRhiShaderResourceBinding::sampledTexture(
        0, QRhiShaderResourceBinding::FragmentStage, m_impl->placeholder, m_impl->sampler)});
    logToFile(QStringLiteral("placeholderSrb created=%1").arg(m_impl->placeholderSrb->create()));

    const QShader vertexShader =
        loadShader(QStringLiteral(":/shaders/launchpad/shaders/backdrop.vert.qsb"));
    const QShader fragmentShader =
        loadShader(QStringLiteral(":/shaders/launchpad/shaders/backdrop.frag.qsb"));

    m_impl->pipeline = r->newGraphicsPipeline();
    m_impl->pipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vertexShader},
        {QRhiShaderStage::Fragment, fragmentShader},
    });
    QRhiVertexInputLayout layout;
    layout.setBindings({{2 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
    m_impl->pipeline->setVertexInputLayout(layout);
    m_impl->pipeline->setShaderResourceBindings(m_impl->placeholderSrb);
    m_impl->pipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    m_impl->pipelineReady = m_impl->pipeline->create();
    logToFile(QStringLiteral("pipeline created=%1").arg(m_impl->pipelineReady));

    // 顶点与占位纹理上传必须在这一帧就提交，否则首帧要等下一次 render 才生效
    if (cb != nullptr)
    {
        cb->resourceUpdate(updates);
    }
    else
    {
        m_impl->pendingUpdates = updates;
    }
}

bool RhiBackdropWidget::applyPendingHandles(QRhiCommandBuffer* cb)
{
    Q_UNUSED(cb)
    if (!m_impl->hasPendingHandles)
    {
        return !m_impl->ring.empty();
    }
    m_impl->hasPendingHandles = false;

    QRhi* r = rhi();
    if (r == nullptr || m_impl->sampler == nullptr || r->backend() != QRhi::D3D11)
    {
        logToFile(QStringLiteral("import skipped: backend=%1 sampler=%2")
                      .arg(r == nullptr ? -1 : static_cast<qint32>(r->backend()))
                      .arg(m_impl->sampler != nullptr));
        return false;
    }
    const auto* native = static_cast<const QRhiD3D11NativeHandles*>(r->nativeHandles());
    if (native == nullptr || native->dev == nullptr)
    {
        logToFile(QStringLiteral("import skipped: no d3d11 device"));
        return false;
    }
    ComPtr<ID3D11Device1> device;
    if (FAILED(static_cast<ID3D11Device*>(native->dev)->QueryInterface(IID_PPV_ARGS(&device))))
    {
        logToFile(QStringLiteral("import failed: no ID3D11Device1"));
        return false;
    }

    // 先建新环、成功后再换下旧环：换环期间屏幕上仍是上一帧，不会闪出占位色
    std::vector<Impl::Slot> built;
    for (const QString& text : m_impl->pendingHandles)
    {
        const HANDLE handle = parseHandle(text);
        if (handle == nullptr)
        {
            continue;
        }
        Impl::Slot slot;
        if (FAILED(device->OpenSharedResource1(handle, IID_PPV_ARGS(&slot.native))))
        {
            logToFile(QStringLiteral("OpenSharedResource1 failed"));
            continue;
        }
        slot.native->QueryInterface(IID_PPV_ARGS(&slot.mutex));
        slot.texture = r->newTexture(QRhiTexture::BGRA8, m_impl->pendingSize);
        if (!slot.texture->createFrom({reinterpret_cast<quint64>(slot.native.Get()), 0}))
        {
            logToFile(QStringLiteral("QRhiTexture::createFrom failed"));
            delete slot.texture;
            continue;
        }
        slot.srb = r->newShaderResourceBindings();
        slot.srb->setBindings({QRhiShaderResourceBinding::sampledTexture(
            0, QRhiShaderResourceBinding::FragmentStage, slot.texture, m_impl->sampler)});
        if (!slot.srb->create())
        {
            logToFile(QStringLiteral("slot srb create failed"));
            slot.texture->destroy();
            delete slot.texture;
            delete slot.srb;
            continue;
        }
        built.push_back(std::move(slot));
    }
    logToFile(QStringLiteral("imported %1 of %2 shared textures %3x%4 generation=%5")
                  .arg(built.size())
                  .arg(m_impl->pendingHandles.size())
                  .arg(m_impl->pendingSize.width())
                  .arg(m_impl->pendingSize.height())
                  .arg(m_impl->pendingGeneration));
    m_impl->pendingHandles.clear();
    if (built.empty())
    {
        return !m_impl->ring.empty();
    }
    m_impl->releaseRing();
    m_impl->ring = std::move(built);
    m_impl->generation = m_impl->pendingGeneration;
    m_impl->textureSize = m_impl->pendingSize;
    return true;
}

/**
 * @brief 画一帧：清屏、按环下标切换采样纹理、画整屏 quad。
 * @param cb 当前帧的命令缓冲；调用时没有活动的 render pass，由本函数自己 begin/end。
 */
void RhiBackdropWidget::render(QRhiCommandBuffer* cb)
{
    QRhiRenderTarget* target = renderTarget();
    if (target == nullptr || cb == nullptr)
    {
        return;
    }
    if (m_impl->pipeline == nullptr)
    {
        ensurePipeline(cb);
    }
    applyPendingHandles(cb);

    // 换帧：拿到键控互斥量才换，拿不到继续画上一张（不阻塞 GUI 线程）。
    // 互斥量持有到下一帧，保证宿主不会在 GPU 还在读这张纹理时覆写它。
    if (m_impl->wantedSlot >= 0 && m_impl->wantedSlot < static_cast<qint32>(m_impl->ring.size()))
    {
        const qint32 wanted = m_impl->wantedSlot;
        m_impl->wantedSlot = -1;
        Impl::Slot& slot = m_impl->ring[static_cast<size_t>(wanted)];
        // 只调一次 AcquireSync：WAIT_ABANDONED 也代表「已经持有了」，再调一次会重复加锁
        bool acquired = slot.mutex == nullptr;
        if (slot.mutex != nullptr)
        {
            const HRESULT lockResult = slot.mutex->AcquireSync(0, 0);
            acquired = lockResult == S_OK || lockResult == WAIT_ABANDONED;
        }
        if (acquired)
        {
            m_impl->releaseHeldMutex();
            m_impl->heldSlot = wanted;
            m_impl->drawnSlot = wanted;
        }
    }

    QRhiShaderResourceBindings* srb = m_impl->placeholderSrb;
    if (m_impl->drawnSlot >= 0 && m_impl->drawnSlot < static_cast<qint32>(m_impl->ring.size()))
    {
        srb = m_impl->ring[static_cast<size_t>(m_impl->drawnSlot)].srb;
    }

    QRhiResourceUpdateBatch* updates = m_impl->pendingUpdates;
    m_impl->pendingUpdates = nullptr;
    cb->beginPass(target, m_impl->clear, {1.0f, 0}, updates);
    if (m_impl->pipelineReady)
    {
        const QSize pixels = target->pixelSize();
        cb->setViewport(QRhiViewport(0, 0, pixels.width(), pixels.height()));
        cb->setGraphicsPipeline(m_impl->pipeline);
        cb->setShaderResources(srb);
        const QRhiCommandBuffer::VertexInput input(m_impl->vertexBuffer, 0);
        cb->setVertexInput(0, 1, &input);
        cb->draw(6);
    }
    cb->endPass();

    ++m_impl->frameCount;
    if (m_impl->frameCount <= 2 || m_impl->frameCount % 120 == 0)
    {
        logToFile(QStringLiteral("render frame=%1 pipelineReady=%2 slot=%3 ring=%4 target=%5x%6")
                      .arg(m_impl->frameCount)
                      .arg(m_impl->pipelineReady)
                      .arg(m_impl->drawnSlot)
                      .arg(m_impl->ring.size())
                      .arg(target->pixelSize().width())
                      .arg(target->pixelSize().height()));
    }
    if (m_impl->frameCount == 3 && qEnvironmentVariableIntValue("MYDOCK_RHI_GRAB") == 1)
    {
        m_impl->grabRequested = true;
        // 不能在 render() 里直接读回：grabFramebuffer() 会再录一帧，等回到事件循环再抓
        QMetaObject::invokeMethod(
            this,
            [this]()
            {
                const QImage image = grabFramebuffer();
                const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
                QDir().mkpath(dir);
                const QString path = QDir(dir).filePath(QStringLiteral("rhi-grab.png"));
                logToFile(QStringLiteral("grabFramebuffer null=%1 size=%2x%3 save=%4")
                              .arg(image.isNull())
                              .arg(image.width())
                              .arg(image.height())
                              .arg(image.save(path)));
            },
            Qt::QueuedConnection);
    }
}

void RhiBackdropWidget::releaseResources()
{
    // QRhi 换代（reparent 或换了窗口）：手上所有 GPU 资源都属于旧的 QRhi，必须当场丢掉
    m_impl->releaseRhiResources();
    m_impl->pendingUpdates = nullptr;
    // 句柄本身还有效（宿主那边没重建环）：留着，等新的 QRhi 就绪后按同一批句柄重建纹理，
    // 否则后续 presentFrame() 会因为环代号被清空而全部丢弃，画面再也回不来
    if (!m_impl->ringHandles.isEmpty())
    {
        m_impl->hasPendingHandles = true;
        m_impl->pendingHandles = m_impl->ringHandles;
        m_impl->pendingSize = m_impl->ringSize;
        m_impl->pendingGeneration = m_impl->ringGeneration;
        m_impl->generation = m_impl->ringGeneration;
    }
}
}  // namespace my_dock::ui
