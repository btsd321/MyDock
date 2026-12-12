/**
 * @file   RenderDevice.hpp
 * @brief  渲染硬件抽象层的设备接口与 RAII 句柄包装；目前只有 Vulkan 后端实现。
 *
 * @details
 * 一帧的调用顺序：`beginPass(target, clear)` → 若干 `draw()` → `endPass()`，可以对多个目标
 * 依次进行（effect 的乒乓 pass）；最后对输出目标 `readback()` 取回 CPU 图像。
 * 资源创建失败返回无效句柄并写 error；`destroy()` 对无效句柄是空操作。
 * OpenGL 后端没有实现（`createRenderDevice(OpenGL)` 恒返回空并写「未实现」），
 * 因此本接口今天只有一个实现需要满足。
 *
 * @note
 * - 设备只在创建它的线程上使用（壁纸辅助进程的渲染线程），接口不做内部加锁。
 * - 设备析构时释放它创建的全部资源；`ScopedHandle` 必须先于设备析构。
 * - `destroy()` 会从 `ScopedHandle` 的析构与 `noexcept` 的移动赋值里调用，实现不得抛出异常
 *   （抛出会让进程直接 `std::terminate`）。
 * - `readback()` 输出 `QImage::Format_RGBA8888_Premultiplied`，自上而下；坐标与深度
 *   约定的后端差异全部在实现内部校正，与后端无关的代码里不得出现按后端分支的逻辑。
 */
#pragma once

#include <QImage>
#include <QString>
#include <optional>
#include <utility>

#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"

namespace my_dock::wallpaper::rhi
{
/**
 * @brief 渲染设备接口。
 */
class RenderDevice
{
public:
    virtual ~RenderDevice() = default;

    /// @brief 实际后端种类。
    virtual RenderBackendKind kind() const = 0;

    /// @brief 后端与适配器的可读描述（日志用，如 `vulkan 1.3 / NVIDIA GeForce RTX 4090`）。
    virtual QString description() const = 0;

    /**
     * @brief 判断后端是否支持某种纹理格式（BC 压缩在少数核显上不可用）。
     * @param format 像素格式。
     * @return 可以直接上传返回 true；false 时调用方需在 CPU 侧解压成 Rgba8。
     */
    virtual bool supportsFormat(PixelFormat format) const = 0;

    /**
     * @brief 创建纹理并上传数据。
     * @param desc 纹理描述。
     * @param data 每级 mip 的数据。
     * @param error 失败原因，可为 nullptr。
     * @return 纹理句柄；失败返回无效句柄。
     */
    virtual TextureHandle createTexture(const TextureDesc& desc, const TextureData& data,
                                        QString* error) = 0;

    /**
     * @brief 创建顶点 / 索引缓冲并上传数据。
     * @param kind 缓冲用途（顶点或 16 位索引）。
     * @param data 缓冲内容；空数据视为失败。
     * @param strideBytes 顶点步长（字节）：网格传 `kSkinnedVertexBytes`、粒子传
     *        `kParticleVertexBytes`、索引缓冲传 2；其它值没有对应的管线布局。
     * @param error 失败原因，可为 nullptr。
     * @return 缓冲句柄；失败返回无效句柄。
     * @note 数据在创建时上传；网格缓冲之后只读，粒子缓冲按上限预分配后每帧用
     *        `updateBuffer()` 改写。销毁前不得复用同一块内存。
     */
    virtual BufferHandle createBuffer(BufferKind kind, const QByteArray& data, qint32 strideBytes,
                                      QString* error) = 0;

    /**
     * @brief 创建可采样的离屏渲染目标。
     * @param size 像素尺寸。
     * @param format 像素格式（只支持 Rgba8；Bgra8 只用于 `createImportedTarget()`）。
     * @param error 失败原因，可为 nullptr。
     * @return 目标句柄；失败返回无效句柄。
     */
    virtual TargetHandle createRenderTarget(QSize size, PixelFormat format, QString* error) = 0;

    /**
     * @brief 用外部共享纹理创建可渲染目标（D3D11 共享纹理 → 导入为后端图像）。
     * @param size 像素尺寸。
     * @param format 像素格式（与共享纹理一致，例如 `Bgra8`）。
     * @param sharedHandle 共享纹理的原生句柄（Windows 上是 NT 句柄）。
     * @param error 失败原因，可为 nullptr。
     * @return 目标句柄；后端不支持外部目标、驱动不支持导入或尺寸/格式不符时返回无效句柄。
     * @note 句柄归调用方所有：目标销毁只释放后端自己的 image/view，不关闭句柄。
     * @note 导入目标只保证「可渲染」：`targetTexture()` 返回的是导入图像自身的视图，
     *       `readback()` 会被拒绝（回读应由共享纹理的消费方用原生 API 完成）。
     * @note 写入方只负责把内容渲染进该目标；跨进程/跨 API 的同步由调用方处理。
     */
    virtual TargetHandle createImportedTarget(QSize size, PixelFormat format, void* sharedHandle,
                                              QString* error) = 0;

    /**
     * @brief 取渲染目标对应的可采样纹理（effect 的下一个 pass 读上一个 pass 的输出）。
     * @param target 渲染目标。
     * @return 纹理句柄；目标无效返回无效句柄。
     * @note 返回的是**借用**句柄：纹理（图像与视图）归目标所有，`destroy(TargetHandle)`
     *       一并释放；调用方不得对借用的句柄调用 `destroy(TextureHandle)`（实现按
     *       「纹理属于某个目标」忽略这种调用，但句柄本身会随目标销毁而失效）。
     */
    virtual TextureHandle targetTexture(TargetHandle target) const = 0;

    /**
     * @brief 编译着色器并创建管线。
     * @param desc 固定功能状态。
     * @param program 规范化的着色器程序。
     * @param error 编译 / 链接失败原因，可为 nullptr。
     * @return 管线句柄；失败返回无效句柄。
     * @note 实现按 `program.cacheKey` + `desc` 缓存，重复创建返回同一份底层对象的新句柄。
     */
    virtual PipelineHandle createPipeline(const PipelineDesc& desc, const ShaderProgram& program,
                                          QString* error) = 0;

    /**
     * @brief 释放纹理；无效句柄为空操作。
     * @note `targetTexture()` 返回的借用句柄不属于调用方：对它的调用是空操作，
     *       真正的释放随 `destroy(TargetHandle)` 发生。调用方也不得在目标销毁后继续使用
     *       当时取到的纹理句柄（`isValid()` 仍为 true，但后端资源已不存在）。
     */
    virtual void destroy(TextureHandle handle) = 0;

    /// @brief 释放渲染目标（连同其可采样纹理）；无效句柄为空操作。
    virtual void destroy(TargetHandle handle) = 0;

    /// @brief 释放管线；无效句柄为空操作。
    virtual void destroy(PipelineHandle handle) = 0;

    /**
     * @brief 改写已有缓冲的内容（每帧变化的粒子顶点用它，不重新分配）。
     * @param handle 缓冲句柄。
     * @param data 新内容；字节数不得超过创建时的容量。
     * @param error 失败原因；可为 nullptr。
     * @return 成功返回 true；句柄无效、容量不够或映射 / 刷新失败返回 false。
     */
    virtual bool updateBuffer(BufferHandle handle, const QByteArray& data, QString* error) = 0;

    /// @brief 释放顶点 / 索引缓冲；无效句柄为空操作。
    virtual void destroy(BufferHandle handle) = 0;

    /**
     * @brief 开始向目标绘制。
     * @param target 渲染目标。
     * @param clear 有值时先清屏为该颜色；`nullopt` 保留目标原内容。
     * @return 成功返回 true；目标无效或上一个 pass 未结束返回 false。
     * @note 目标内容按预乘 alpha 存放：`clear` 是直通 alpha 的颜色，实现负责把 RGB 乘上
     *       自己的 alpha 再写入（`QColor(255, 255, 255, 128)` 清屏后是 128,128,128,128）。
     */
    virtual bool beginPass(TargetHandle target, std::optional<QColor> clear) = 0;

    /**
     * @brief 在当前 pass 里绘制一次。
     * @param call 绘制参数。
     * @note 必须在 `beginPass()` 与 `endPass()` 之间调用；参数不合法的绘制被跳过并记日志。
     */
    virtual void draw(const DrawCall& call) = 0;

    /// @brief 结束当前 pass。
    virtual void endPass() = 0;

    /**
     * @brief 提交本帧全部 pass 并把目标内容读回 CPU。
     * @param target 渲染目标。
     * @param out 成功时写入自上而下的 RGBA8 预乘图像。
     * @param error 失败原因（含设备丢失），可为 nullptr。
     * @return 成功返回 true；以下情况返回 false：
     *         - `out` 为空、目标句柄无效（调用方参数错误）；
     *         - 还有未 `endPass()` 的 pass、本次录制的提交失败或设备丢失；
     *         - 回读缓冲或 `QImage` 分配失败（可恢复，重建不一定有用）。
     * @note 只有设备丢失时才需要销毁并重建设备；分配失败、参数错误重建设备没有帮助，
     *       调用方应先看 `error`。参数错误（`out` 为空、还有未结束的 pass、目标无效）不改录制
     *       状态，调用方修正后可以重试；回读缓冲分配失败或提交失败时实现丢弃本帧未提交的
     *       录制，下一次 `beginPass()` 从干净的命令缓冲开始。
     * @note 导入的共享纹理目标不可回读（回读由共享纹理的消费方用原生 API 完成），
     *       `target` 指向导入目标时直接返回 false。
     */
    virtual bool readback(TargetHandle target, QImage* out, QString* error) = 0;

    /**
     * @brief 提交本帧已录制的全部 pass 并等待 GPU 完成，不回读。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；没有待提交内容时也是 true。
     * @note 直接把结果渲染进共享/导入目标（`createImportedTarget()`）时用它收尾：
     *       `readback()` 会多一次 GPU→CPU 拷贝，`flush()` 只等待 GPU 写完。
     */
    virtual bool flush(QString* error) = 0;
};

/**
 * @brief 设备资源句柄的 RAII 包装：析构时调用 `device.destroy(handle)`。
 * @tparam Handle `TextureHandle` / `TargetHandle` / `PipelineHandle`。
 * @note 只能移动不能拷贝；必须先于设备析构。
 */
template <typename Handle>
class ScopedHandle final
{
public:
    ScopedHandle() = default;

    /**
     * @brief 接管一个句柄。
     * @param device 创建该句柄的设备；可以为 nullptr（此时句柄必须无效）。
     * @param handle 要接管的句柄。
     */
    ScopedHandle(RenderDevice* device, Handle handle) : m_device(device), m_handle(handle)
    {
    }

    ~ScopedHandle()
    {
        reset();
    }

    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;

    /// @brief 移动构造：源对象变为空。
    ScopedHandle(ScopedHandle&& other) noexcept
        : m_device(std::exchange(other.m_device, nullptr)),
          m_handle(std::exchange(other.m_handle, {}))
    {
    }

    /// @brief 移动赋值：先释放自己持有的句柄。
    ScopedHandle& operator=(ScopedHandle&& other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_device = std::exchange(other.m_device, nullptr);
            m_handle = std::exchange(other.m_handle, {});
        }
        return *this;
    }

    /// @brief 取原始句柄（所有权不变）。
    Handle get() const
    {
        return m_handle;
    }

    /// @brief 是否持有有效句柄。
    bool isValid() const
    {
        return m_handle.isValid();
    }

    /// @brief 释放持有的句柄并置空。
    void reset()
    {
        if (m_device != nullptr && m_handle.isValid())
        {
            m_device->destroy(m_handle);
        }
        m_device = nullptr;
        m_handle = {};
    }

private:
    RenderDevice* m_device{nullptr};  ///< 创建句柄的设备（不拥有）
    Handle m_handle{};                ///< 被接管的句柄
};
}  // namespace my_dock::wallpaper::rhi