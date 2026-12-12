/**
 * @file   D3d11FrameScaler.cpp
 * @brief  D3d11FrameScaler 实现：视频处理器创建、逐帧 Blt、staging 回读与 alpha 兜底。
 *
 * @details
 * 设备、`ID3D11VideoDevice` 与 `ID3D11VideoContext` 都从 FFmpeg 的
 * `AVD3D11VADeviceContext` 直接取用（FFmpeg 已经在设备初始化时 QueryInterface 好），
 * 因此不需要自己建 D3D11 设备，解码纹理与本模块的纹理天然同设备。
 *
 * 视频处理器按「源尺寸 + 源格式 + 目标尺寸」缓存：三者不变时复用同一个
 * enumerator / processor / 输出纹理 / staging 纹理，只有输入视图每帧新建（它绑定到
 * 当帧的解码纹理与数组切片）。
 *
 * @note
 * - 回读是**双缓冲 + 非阻塞**的：本拍把缩放结果 `CopyResource` 进一块 staging 并 `Flush()`，
 *   同一拍用 `D3D11_MAP_FLAG_DO_NOT_WAIT` 试读上一拍提交的那一块；没拷完就放弃这一帧
 *   （`Pending`），发布循环不会被 GPU 拖住。同步取帧接口（`blocking`）才等这一次。
 * - 回读的是目标尺寸的小帧，总代价远低于「回读 4K 再用 swscale」。
 * - 视频没有 alpha：正常输出 255；个别驱动给出 0 时在首帧探测到并补成不透明，
 *   否则启动台按预乘合成会得到全透明画面。
 */
#include <QLoggingCategory>
#include <array>
#include <cstring>
#include <utility>

#include <d3d11.h>
#include <wrl/client.h>

extern "C"
{
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

#include "ipc/FrameBufferPool.hpp"
#include "wallpaper/common/media/D3d11FrameScaler.hpp"
#include "wallpaper/common/media/FfmpegUtils.hpp"
#include "wallpaper/common/media/FrameScaler.hpp"

using Microsoft::WRL::ComPtr;

namespace my_dock::wallpaper::media::detail
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcD3d11Scaler, "mydock.wallpaper.media")

/// 视频处理器只有一路输入流。
constexpr UINT kStreamIndex = 0;

/// 每像素字节数（BGRA8）。
constexpr qint32 kBytesPerPixel = 4;

/// 连续这么多拍都没读到回读缓冲时，退回一次阻塞读（避免画面冻住、队列越堆越长）。
constexpr qint32 kMaxPendingStreak = 5;

/// 输出纹理格式：与 `QImage::Format_ARGB32_Premultiplied` 的内存布局一致。
constexpr DXGI_FORMAT kOutputFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

/**
 * @brief 把 HRESULT 转成可读文本。
 * @param result 返回值。
 * @return 形如 `0x80070057` 的字符串。
 */
QString hresultText(HRESULT result)
{
    return QStringLiteral("0x%1")
        .arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0'))
        .toUpper()
        .replace(QStringLiteral("0X"), QStringLiteral("0x"));
}

/**
 * @brief 按 DXGI 格式给出色度下采样对齐粒度。
 * @param format 源纹理格式。
 * @param alignX 横向对齐粒度输出。
 * @param alignY 纵向对齐粒度输出。
 * @note 只有 RGB 系格式没有色度平面；NV12 / P010 等都是 2×2 下采样。
 */
void chromaAlignment(DXGI_FORMAT format, qint32* alignX, qint32* alignY)
{
    switch (format)
    {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            *alignX = 1;
            *alignY = 1;
            return;
        default:
            *alignX = 2;
            *alignY = 2;
            return;
    }
}
}  // namespace

/**
 * @brief D3D11 设备引用、视频处理器缓存与回读缓冲。
 */
struct D3d11FrameScaler::Impl
{
    ComPtr<ID3D11Device> device;                        ///< 解码器使用的设备
    ComPtr<ID3D11DeviceContext> context;                ///< 立即上下文（Blt / 拷贝 / Map）
    ComPtr<ID3D11VideoDevice> videoDevice;              ///< 视频处理器接口
    ComPtr<ID3D11VideoContext> videoContext;            ///< 视频处理器命令接口
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;  ///< 处理器能力枚举
    ComPtr<ID3D11VideoProcessor> processor;             ///< 视频处理器
    ComPtr<ID3D11Texture2D> outputTexture;              ///< 目标尺寸的 BGRA 输出
    ComPtr<ID3D11VideoProcessorOutputView> outputView;  ///< 输出纹理的视图
    ComPtr<ID3D11Texture2D> stagingTextures[2];         ///< CPU 可读的回读缓冲（双缓冲）
    qint32 writeIndex{0};                               ///< 本拍把拷贝写进哪一块
    qint32 readIndex{-1};                               ///< 上一拍提交、本拍可试读的那一块
    qint32 pendingStreak{0};                            ///< 连续「没读到」的拍数（读到即清零）
    QSize sourceSize;                                   ///< 当前处理器的源尺寸
    QSize targetSize;                                   ///< 当前处理器的目标尺寸
    DXGI_FORMAT sourceFormat{DXGI_FORMAT_UNKNOWN};      ///< 当前处理器的源格式
    bool bound{false};                                  ///< 是否已取到设备接口
    bool alphaChecked{false};                           ///< 是否已探测过输出 alpha
    bool forceOpaqueAlpha{false};                       ///< 驱动输出 alpha 不是 255 时置位

    /**
     * @brief 从解码设备的硬件上下文取设备与视频处理器接口。
     * @param deviceRef 解码设备（`AVD3D11VADeviceContext` 所在的缓冲引用）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool bind(const AVBufferRef* deviceRef, QString* error);

    /// @brief 释放视频处理器、输出纹理与回读缓冲（设备引用保留）。
    void releaseProcessor();

    /**
     * @brief 按源尺寸 / 源格式 / 目标尺寸准备视频处理器，参数不变时复用。
     * @param source 源纹理尺寸。
     * @param format 源纹理格式。
     * @param target 输出尺寸。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool ensureProcessor(const QSize& source, DXGI_FORMAT format, const QSize& target,
                         QString* error);

    /**
     * @brief 把一张硬解纹理 Blt 到输出纹理，并试读上一拍提交的拷贝。
     * @param request 输入：设备、硬解帧、输出尺寸、是否同步取帧、可选的直写目标纹理。
     * @param result 输出：图像（给了 `presentTarget` 时为空）、它落后当前帧几帧、失败原因。
     * @return 读到图像返回 `Frame`；拷贝还没完成返回 `Pending`；出错返回 `Failed`。
     */
    ScalerStatus convertFrame(const ScaleRequest& request, ScaleResult* result);

    /**
     * @brief 把 staging 里的拷贝读成图像。
     * @param staging 要读的回读缓冲（调用方保证它不属于「本拍刚提交」的那一块）。
     * @param wait true 表示阻塞到 GPU 完成（同步取帧、以及连续丢帧兜底时使用）。
     * @param result 输出：图像与失败原因。
     * @return 读到返回 `Frame`；`wait == false` 且还没拷完返回 `Pending`；出错返回 `Failed`。
     */
    ScalerStatus readBack(ID3D11Texture2D* staging, bool wait, ScaleResult* result);

    /**
     * @brief 首帧探测输出 alpha，必要时补成不透明。
     * @param image 已回读的图像。
     */
    void fixAlpha(QImage* image);
};

bool D3d11FrameScaler::Impl::bind(const AVBufferRef* deviceRef, QString* error)
{
    if (bound)
    {
        return true;
    }
    if (deviceRef == nullptr || deviceRef->data == nullptr)
    {
        setError(error, QStringLiteral("没有可用的 D3D11 解码设备"));
        return false;
    }
    const auto* hwDevice = reinterpret_cast<const AVHWDeviceContext*>(deviceRef->data);
    if (hwDevice->type != AV_HWDEVICE_TYPE_D3D11VA || hwDevice->hwctx == nullptr)
    {
        setError(error, QStringLiteral("解码设备不是 d3d11va"));
        return false;
    }
    auto* d3dContext = static_cast<AVD3D11VADeviceContext*>(hwDevice->hwctx);
    if (d3dContext->device == nullptr || d3dContext->device_context == nullptr)
    {
        setError(error, QStringLiteral("d3d11va 设备没有初始化"));
        return false;
    }
    if (d3dContext->video_device == nullptr || d3dContext->video_context == nullptr)
    {
        setError(error, QStringLiteral("设备不支持 D3D11 视频处理器"));
        return false;
    }
    device = d3dContext->device;
    context = d3dContext->device_context;
    videoDevice = d3dContext->video_device;
    videoContext = d3dContext->video_context;
    bound = true;
    return true;
}

void D3d11FrameScaler::Impl::releaseProcessor()
{
    stagingTextures[0].Reset();
    stagingTextures[1].Reset();
    writeIndex = 0;
    readIndex = -1;
    outputView.Reset();
    outputTexture.Reset();
    processor.Reset();
    enumerator.Reset();
    sourceSize = QSize();
    targetSize = QSize();
    sourceFormat = DXGI_FORMAT_UNKNOWN;
}

bool D3d11FrameScaler::Impl::ensureProcessor(const QSize& source, DXGI_FORMAT format,
                                             const QSize& target, QString* error)
{
    if (processor && sourceSize == source && sourceFormat == format && targetSize == target)
    {
        return true;
    }
    releaseProcessor();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputWidth = static_cast<UINT>(source.width());
    content.InputHeight = static_cast<UINT>(source.height());
    content.OutputWidth = static_cast<UINT>(target.width());
    content.OutputHeight = static_cast<UINT>(target.height());
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    HRESULT result = videoDevice->CreateVideoProcessorEnumerator(&content, &enumerator);
    if (FAILED(result))
    {
        setError(error, QStringLiteral("创建视频处理器枚举失败：%1").arg(hresultText(result)));
        releaseProcessor();
        return false;
    }
    // 输入格式必须在硬件支持列表里：不支持时用软解，别让 Blt 每帧失败
    UINT support = 0;
    result = enumerator->CheckVideoProcessorFormat(format, &support);
    if (FAILED(result) || (support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0)
    {
        setError(error,
                 QStringLiteral("视频处理器不支持输入格式 %1").arg(static_cast<qint32>(format)));
        releaseProcessor();
        return false;
    }
    support = 0;
    result = enumerator->CheckVideoProcessorFormat(kOutputFormat, &support);
    if (FAILED(result) || (support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0)
    {
        setError(error, QStringLiteral("视频处理器不支持 BGRA 输出"));
        releaseProcessor();
        return false;
    }
    result = videoDevice->CreateVideoProcessor(enumerator.Get(), 0, &processor);
    if (FAILED(result))
    {
        setError(error, QStringLiteral("创建视频处理器失败：%1").arg(hresultText(result)));
        releaseProcessor();
        return false;
    }

    D3D11_TEXTURE2D_DESC textureDesc{};
    textureDesc.Width = static_cast<UINT>(target.width());
    textureDesc.Height = static_cast<UINT>(target.height());
    textureDesc.MipLevels = 1;
    textureDesc.ArraySize = 1;
    textureDesc.Format = kOutputFormat;
    textureDesc.SampleDesc.Count = 1;
    textureDesc.Usage = D3D11_USAGE_DEFAULT;
    textureDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    result = device->CreateTexture2D(&textureDesc, nullptr, &outputTexture);
    if (FAILED(result))
    {
        setError(error, QStringLiteral("创建输出纹理失败：%1").arg(hresultText(result)));
        releaseProcessor();
        return false;
    }
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{};
    outputDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outputDesc.Texture2D.MipSlice = 0;
    result = videoDevice->CreateVideoProcessorOutputView(outputTexture.Get(), enumerator.Get(),
                                                         &outputDesc, &outputView);
    if (FAILED(result))
    {
        setError(error, QStringLiteral("创建输出视图失败：%1").arg(hresultText(result)));
        releaseProcessor();
        return false;
    }

    // 回读缓冲：默认用途的纹理不能 Map，必须单独建一块 staging
    D3D11_TEXTURE2D_DESC stagingDesc = textureDesc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    // 双缓冲：本拍往一块里拷，另一块留给「上一拍那份拷贝」被非阻塞地试读，
    // 这样 Map 永远不会等 GPU，GPU 忙的时候只是丢一帧
    for (auto& staging : stagingTextures)
    {
        result = device->CreateTexture2D(&stagingDesc, nullptr, &staging);
        if (FAILED(result))
        {
            setError(error, QStringLiteral("创建回读缓冲失败：%1").arg(hresultText(result)));
            releaseProcessor();
            return false;
        }
    }
    writeIndex = 0;
    readIndex = -1;

    sourceSize = source;
    targetSize = target;
    sourceFormat = format;
    return true;
}

ScalerStatus D3d11FrameScaler::Impl::convertFrame(const ScaleRequest& request, ScaleResult* result)
{
    AVFrame* frame = request.frame;
    const QSize& target = request.target;
    auto* texture = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
    if (texture == nullptr)
    {
        setError(&result->error, QStringLiteral("硬解帧没有纹理"));
        return ScalerStatus::Failed;
    }
    D3D11_TEXTURE2D_DESC textureDesc{};
    texture->GetDesc(&textureDesc);
    // 硬解纹理按 coded / 对齐尺寸分配（1080p 常见 1920×1088），可见区域由帧尺寸与 crop_*
    // 给出：拿纹理尺寸当源会把填充行一起缩放，画面被拉伸且边缘露出填充数据
    const qint32 cropLeft = static_cast<qint32>(frame->crop_left);
    const qint32 cropTop = static_cast<qint32>(frame->crop_top);
    const qint32 visibleWidth =
        qMax<qint32>(1, frame->width - cropLeft - static_cast<qint32>(frame->crop_right));
    const qint32 visibleHeight =
        qMax<qint32>(1, frame->height - cropTop - static_cast<qint32>(frame->crop_bottom));
    const qint32 textureWidth = static_cast<qint32>(textureDesc.Width);
    const qint32 textureHeight = static_cast<qint32>(textureDesc.Height);
    const QSize source(qMin(visibleWidth, textureWidth), qMin(visibleHeight, textureHeight));
    if (!ensureProcessor(source, textureDesc.Format, target, &result->error))
    {
        return ScalerStatus::Failed;
    }

    // 解码纹理可能是数组纹理：data[1] 是切片下标；单纹理池强制用第 0 层
    const qint32 slice = textureDesc.ArraySize > 1
                             ? static_cast<qint32>(reinterpret_cast<intptr_t>(frame->data[1]))
                             : 0;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};
    inputDesc.FourCC = 0;
    inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inputDesc.Texture2D.MipSlice = 0;
    inputDesc.Texture2D.ArraySlice = static_cast<UINT>(qMax(0, slice));
    ComPtr<ID3D11VideoProcessorInputView> inputView;
    HRESULT hr = videoDevice->CreateVideoProcessorInputView(texture, enumerator.Get(), &inputDesc,
                                                            inputView.GetAddressOf());
    if (FAILED(hr))
    {
        setError(&result->error, QStringLiteral("创建输入视图失败：%1").arg(hresultText(hr)));
        return ScalerStatus::Failed;
    }

    // 色彩空间：与 FrameScaler 的系数选择一致——BT.601 系、以及「未标注且不足 720 行」
    // 用 601，其余用 709。YCbCr_Matrix 表达不了 BT.2020，10-bit HDR 源按 709 处理
    // （已知限制，见 docs/wallpaper-host.md）
    const bool useBt601 = frame->colorspace == AVCOL_SPC_BT470BG ||
                          frame->colorspace == AVCOL_SPC_SMPTE170M ||
                          (frame->colorspace == AVCOL_SPC_UNSPECIFIED && frame->height < 720);
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE inputColorSpace{};
    inputColorSpace.RGB_Range = 0;
    inputColorSpace.YCbCr_Matrix = useBt601 ? 0 : 1;
    inputColorSpace.YCbCr_xvYCC = 0;
    inputColorSpace.Nominal_Range = frame->color_range == AVCOL_RANGE_JPEG
                                        ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                                        : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE outputColorSpace{};
    outputColorSpace.RGB_Range = 0;  // 全范围 RGB：直接给 QPainter 用，不做 studio range 映射
    outputColorSpace.YCbCr_Matrix = 1;
    outputColorSpace.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;

    // 「等比铺满 + 居中裁切」：源矩形交给硬件按目标尺寸拉满。矩形用的是纹理坐标，
    // 因此要加上可见区域在纹理里的偏移（crop_left / crop_top）
    qint32 alignX = 2;
    qint32 alignY = 2;
    chromaAlignment(textureDesc.Format, &alignX, &alignY);
    const QRect crop = coverCropRect(source, target, alignX, alignY);
    const qint32 sourceLeft = qMin(cropLeft + crop.x(), textureWidth);
    const qint32 sourceTop = qMin(cropTop + crop.y(), textureHeight);
    RECT sourceRect{static_cast<LONG>(sourceLeft), static_cast<LONG>(sourceTop),
                    static_cast<LONG>(qMin(sourceLeft + crop.width(), textureWidth)),
                    static_cast<LONG>(qMin(sourceTop + crop.height(), textureHeight))};
    RECT destRect{0, 0, static_cast<LONG>(target.width()), static_cast<LONG>(target.height())};

    videoContext->VideoProcessorSetStreamFrameFormat(processor.Get(), kStreamIndex,
                                                     D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), kStreamIndex, FALSE);
    videoContext->VideoProcessorSetStreamOutputRate(
        processor.Get(), kStreamIndex, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
    videoContext->VideoProcessorSetStreamColorSpace(processor.Get(), kStreamIndex,
                                                    &inputColorSpace);
    videoContext->VideoProcessorSetOutputColorSpace(processor.Get(), &outputColorSpace);
    videoContext->VideoProcessorSetStreamSourceRect(processor.Get(), kStreamIndex, TRUE,
                                                    &sourceRect);
    videoContext->VideoProcessorSetStreamDestRect(processor.Get(), kStreamIndex, TRUE, &destRect);
    videoContext->VideoProcessorSetOutputTargetRect(processor.Get(), FALSE, nullptr);

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView.Get();
    hr = videoContext->VideoProcessorBlt(processor.Get(), outputView.Get(), 0, 1, &stream);
    if (FAILED(hr))
    {
        setError(&result->error, QStringLiteral("视频处理器缩放失败：%1").arg(hresultText(hr)));
        return ScalerStatus::Failed;
    }

    // 给了 presentTarget：直接把缩放结果拷进调用方的纹理（共享纹理环里写进环纹理的代理），
    // 不做 staging、也不回读 —— 整条链路不经过 CPU
    if (request.presentTarget != nullptr)
    {
        // CopyResource 与 CopySubresourceRegion 在描述不匹配时都不返回错误、只在调试层报错，
        // 表现是「通知了对端有新帧但画面不动」；因此先核对描述，再决定怎么拷
        D3D11_TEXTURE2D_DESC presentDesc{};
        request.presentTarget->GetDesc(&presentDesc);
        if (presentDesc.Format != kOutputFormat || presentDesc.MipLevels != 1 ||
            presentDesc.ArraySize != 1 || presentDesc.SampleDesc.Count != 1)
        {
            qCWarning(lcD3d11Scaler) << "present target format not compatible"
                                     << static_cast<qint32>(presentDesc.Format);
            return ScalerStatus::Pending;
        }
        const qint32 presentWidth = static_cast<qint32>(presentDesc.Width);
        const qint32 presentHeight = static_cast<qint32>(presentDesc.Height);
        if (presentWidth == target.width() && presentHeight == target.height())
        {
            context->CopyResource(request.presentTarget, outputTexture.Get());
        }
        else
        {
            // 尺寸不同（环刚按新尺寸重建、解码器下一拍才跟上）：只拷交集，避免整帧静默失败
            const D3D11_BOX box{0,
                                0,
                                0,
                                static_cast<UINT>(qMin(presentWidth, target.width())),
                                static_cast<UINT>(qMin(presentHeight, target.height())),
                                1};
            context->CopySubresourceRegion(request.presentTarget, 0, 0, 0, 0, outputTexture.Get(),
                                           0, &box);
        }
        context->Flush();
        result->image = QImage();
        result->framesBehind = 0;
        pendingStreak = 0;
        return ScalerStatus::Frame;
    }

    // 本拍的缩放结果先拷进 staging（异步提交），再去试读上一拍提交的那一份。
    // 试读用 DO_NOT_WAIT：读到时返回上一拍的图（落后一帧），没读到就放弃这一拍
    const qint32 submitted = writeIndex;
    context->CopyResource(stagingTextures[submitted].Get(), outputTexture.Get());
    // 必须主动 Flush：Map(DO_NOT_WAIT) 不会像阻塞版 Map 那样把命令提交给 GPU，
    // 不刷的话拷贝一直留在驱动队列里，下一拍永远读到「还在画」，帧全被丢掉
    context->Flush();
    // 下一拍写另一块；这一块留给之后的拍去读
    writeIndex = 1 - submitted;
    const qint32 readable = readIndex;
    readIndex = submitted;

    // 同步取帧（一次要一帧的调用方）：直接等这一帧的图，语义与阻塞版一致，
    // 不会引入「晚一拍」，也不会把同一次提交读两遍
    if (request.blocking)
    {
        const ScalerStatus status = readBack(stagingTextures[submitted].Get(), true, result);
        // 这份已经被消费：下一拍不要再去读它
        readIndex = -1;
        if (status == ScalerStatus::Frame)
        {
            pendingStreak = 0;
            result->framesBehind = 0;
        }
        return status;
    }

    // 冷路径（刚建好处理器 / 刚换尺寸）：这一拍没有可读的旧拷贝
    if (readable < 0)
    {
        return ScalerStatus::Pending;
    }

    const ScalerStatus status = readBack(stagingTextures[readable].Get(), false, result);
    if (status == ScalerStatus::Frame)
    {
        pendingStreak = 0;
        // 读的是上一拍提交的拷贝：像素比当前这一帧旧一帧
        result->framesBehind = 1;
        return status;
    }
    if (status == ScalerStatus::Failed)
    {
        return status;
    }
    // 连续多拍都读不到（GPU 长时间完不成）：退回一次阻塞读，避免画面一直冻着
    ++pendingStreak;
    if (pendingStreak < kMaxPendingStreak)
    {
        return ScalerStatus::Pending;
    }
    qCWarning(lcD3d11Scaler) << "gpu readback stalled for" << pendingStreak
                             << "frames, waiting once";
    pendingStreak = 0;
    // 这一张在这里被阻塞读掉了：可读下标必须清空，否则下一拍会把它当成「上一拍的拷贝」
    // 再读一遍 —— 对端拿到的是一张重复的旧图，而真正在写的那一张一直轮不到被读
    readIndex = -1;
    const ScalerStatus blocking = readBack(stagingTextures[submitted].Get(), true, result);
    if (blocking == ScalerStatus::Frame)
    {
        result->framesBehind = 0;
    }
    return blocking;
}

ScalerStatus D3d11FrameScaler::Impl::readBack(ID3D11Texture2D* staging, bool wait,
                                              ScaleResult* result)
{
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const UINT flags = wait ? 0U : static_cast<UINT>(D3D11_MAP_FLAG_DO_NOT_WAIT);
    const HRESULT hr = context->Map(staging, 0, D3D11_MAP_READ, flags, &mapped);
    if (!wait && hr == DXGI_ERROR_WAS_STILL_DRAWING)
    {
        return ScalerStatus::Pending;
    }
    if (FAILED(hr))
    {
        setError(&result->error, QStringLiteral("回读纹理失败：%1").arg(hresultText(hr)));
        return ScalerStatus::Failed;
    }
    const qint32 width = targetSize.width();
    const qint32 height = targetSize.height();
    const qsizetype rowBytes = qsizetype{width} * kBytesPerPixel;
    // 回读目标从进程内池里取：同一尺寸复用同一块像素缓冲，避免每帧分配几十 MB
    QImage output = ipc::sharedFrameBufferPool().acquire(QSize(width, height),
                                                         QImage::Format_ARGB32_Premultiplied);
    if (output.isNull())
    {
        context->Unmap(staging, 0);
        setError(&result->error, QStringLiteral("分配输出图像失败"));
        return ScalerStatus::Failed;
    }
    const auto* pixels = static_cast<const uchar*>(mapped.pData);
    for (qint32 row = 0; row < height; ++row)
    {
        std::memcpy(output.scanLine(row),
                    pixels + qsizetype{row} * static_cast<qsizetype>(mapped.RowPitch),
                    static_cast<size_t>(rowBytes));
    }
    context->Unmap(staging, 0);
    fixAlpha(&output);
    result->image = std::move(output);
    return ScalerStatus::Frame;
}

void D3d11FrameScaler::Impl::fixAlpha(QImage* image)
{
    if (image == nullptr || image->isNull())
    {
        return;
    }
    if (!alphaChecked)
    {
        alphaChecked = true;
        // 视频没有 alpha，正常输出应当全 255；个别驱动给 0，会让预乘合成整幅透明。
        // 只在首帧采样几个点，命中异常才做整幅补写，正常路径零额外开销
        const std::array<QPoint, 4> samples{QPoint(0, 0), QPoint(image->width() - 1, 0),
                                            QPoint(0, image->height() - 1),
                                            QPoint(image->width() / 2, image->height() / 2)};
        for (const QPoint& sample : samples)
        {
            if (qAlpha(image->pixel(sample)) != 255)
            {
                forceOpaqueAlpha = true;
                break;
            }
        }
        if (forceOpaqueAlpha)
        {
            qCInfo(lcD3d11Scaler) << "video processor output alpha is not opaque, fixing up";
        }
    }
    if (!forceOpaqueAlpha)
    {
        return;
    }
    for (qint32 row = 0; row < image->height(); ++row)
    {
        auto* line = reinterpret_cast<QRgb*>(image->scanLine(row));
        for (qint32 column = 0; column < image->width(); ++column)
        {
            line[column] |= 0xff000000u;
        }
    }
}

D3d11FrameScaler::D3d11FrameScaler() : m_impl(std::make_unique<Impl>())
{
}

D3d11FrameScaler::~D3d11FrameScaler() = default;

ScalerStatus D3d11FrameScaler::convert(const ScaleRequest& request, ScaleResult* result)
{
    if (result == nullptr)
    {
        return ScalerStatus::Failed;
    }
    result->image = QImage();
    result->framesBehind = 0;
    result->error.clear();
    if (!m_impl->bind(request.hardwareDevice, &result->error))
    {
        return ScalerStatus::Failed;
    }
    AVFrame* frame = request.frame;
    if (frame == nullptr || frame->format != AV_PIX_FMT_D3D11)
    {
        setError(&result->error, QStringLiteral("不是可缩放的硬解帧"));
        return ScalerStatus::Failed;
    }
    if (!isFrameSizeValid(request.target))
    {
        setError(&result->error, QStringLiteral("输出尺寸无效"));
        return ScalerStatus::Failed;
    }
    return m_impl->convertFrame(request, result);
}

void D3d11FrameScaler::reset()
{
    m_impl->releaseProcessor();
    m_impl->videoContext.Reset();
    m_impl->videoDevice.Reset();
    m_impl->context.Reset();
    m_impl->device.Reset();
    m_impl->bound = false;
    m_impl->alphaChecked = false;
    m_impl->forceOpaqueAlpha = false;
}
}  // namespace my_dock::wallpaper::media::detail
