/**
 * @file   D3d11FrameScaler.hpp
 * @brief  硬解帧的 GPU 缩放与回读：视频处理器把 4K 纹理缩到目标尺寸后再过内存总线。
 *
 * @details
 * 硬解帧（`AV_PIX_FMT_D3D11`）本来躺在 GPU 纹理里，把它交给 `ID3D11VideoProcessor`：
 * 1. 按「等比铺满 + 居中裁切」算出源矩形（与 CPU 路径共用 `coverCropRect()`）；
 * 2. `VideoProcessorBlt()` 输出到目标尺寸的 BGRA 纹理——缩放、YUV→RGB 与色彩范围
 *    全部由固定功能硬件完成；
 * 3. `CopyResource()` 到 staging 纹理并 `Map()` 回读，只拷目标尺寸的像素。
 *
 * 这样每帧 CPU 只做一次行拷贝，不必再让 swscale 处理 4K 画面：实测 4K→2560×1600 的
 * CPU 缩放要 12~17 ms，是 60fps 的主要障碍，而「硬解 + 回读 4K NV12 再缩放」比软解
 * 还慢（NV12→BGRA 的 swscale 更吃 CPU）。
 *
 * @note
 * - 内部头：只允许 media/ 下的实现文件包含。
 * - 不自己建 D3D11 设备：用解码器已经建好的那个，纹理才能直接共用、不需要跨设备拷贝。
 * - 输入视图直接用解码器输出的纹理（`D3D11_BIND_DECODER`）：解码纹理不能再叠加
 *   `D3D11_BIND_RENDER_TARGET`，否则 `CreateTexture2D` 会以 `E_INVALIDARG` 失败。
 * - 不是线程安全的：与所属 VideoDecoder 在同一线程使用。
 */
#pragma once

struct ID3D11Device;
struct ID3D11Texture2D;

#include <QImage>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <memory>

struct AVBufferRef;
struct AVFrame;

namespace my_dock::wallpaper::media::detail
{
/**
 * @brief 一次缩放 + 回读的结果。
 */
enum class ScalerStatus : qint32
{
    Frame = 0,    ///< 已产出图像
    Pending = 1,  ///< 图像还在 GPU 上（本次不阻塞等待），下一拍再取
    Failed = 2    ///< 失败：设备 / 视频处理器不可用，调用方应改用软解
};

/**
 * @brief 带缓存的 D3D11 视频处理器缩放器。
 */
class D3d11FrameScaler final
{
public:
    D3d11FrameScaler();
    ~D3d11FrameScaler();

    D3d11FrameScaler(const D3d11FrameScaler&) = delete;
    D3d11FrameScaler& operator=(const D3d11FrameScaler&) = delete;

    /**
     * @brief 一次缩放 + 回读的输入。
     */
    struct ScaleRequest
    {
        const AVBufferRef* hardwareDevice{
            nullptr};             ///< 解码器的 D3D11 设备（`AVD3D11VADeviceContext`）
        AVFrame* frame{nullptr};  ///< `AV_PIX_FMT_D3D11` 格式的硬解帧
        QSize target;             ///< 输出尺寸，调用方保证已通过尺寸校验
        bool blocking{false};     ///< true：同步等到这一帧的图；false：非阻塞，晚一拍出图
        ID3D11Texture2D* presentTarget{nullptr};  ///< 非空时把缩放结果直接拷进这块纹理（不回读）
    };

    /**
     * @brief 一次缩放 + 回读的结果。
     */
    struct ScaleResult
    {
        QImage image;            ///< 输出图像；给了 `presentTarget` 时为空（画面已在纹理里）
        qint32 framesBehind{0};  ///< 这张图比当前帧旧几帧：0 = 当前帧（冷路径 / 兜底），1 = 上一拍
        QString error;           ///< 失败原因（只记日志与日志文本，不作为控制流）
    };

    /**
     * @brief 把一张硬解纹理缩放到目标尺寸并回读成图像。
     * @param request 输入：设备、硬解帧、输出尺寸。
     * @param result 输出：图像、它落后当前帧几帧、失败原因。
     * @return `Frame` 时 `result->image` 已填好；`Pending` 表示这一帧还没回读到（不阻塞，下一拍
     *         再试）；`Failed` 时调用方应改用软解（原因在 `result->error`）。
     * @note 回读是**非阻塞**的：staging 缓冲双缓冲，本拍提交拷贝、上一拍的拷贝用
     *       `D3D11_MAP_FLAG_DO_NOT_WAIT` 试读，没就绪就放弃这一帧。GPU 忙（或驱动降档）时
     *       表现为丢掉一帧，而不是把发布节奏一起拖垮（原地等 `Map()` 会让每拍越等越久）。
     */
    ScalerStatus convert(const ScaleRequest& request, ScaleResult* result);

    /// @brief 释放设备引用与视频处理器缓存，下一帧重新创建。
    void reset();

    /**
     * @brief 上一次 `convert()` 使用的 D3D11 设备。
     * @return 设备指针；还没成功处理过硬解帧时返回 nullptr。
     * @note 呈现到 swapchain 必须用同一块设备。这里返回的是已经验证过类型与 `hwctx` 的
     *       `AVD3D11VADeviceContext::device`，调用方不必自己拆 `AVHWDeviceContext`。
     */
    ID3D11Device* device() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;  ///< D3D11 状态与缓存
};
}  // namespace my_dock::wallpaper::media::detail
