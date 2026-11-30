/**
 * @file   RenderDevice.hpp
 * @brief  渲染硬件抽象层的设备接口与 RAII 句柄包装；Vulkan / OpenGL 后端各自实现。
 *
 * @details
 * 一帧的调用顺序：`beginPass(target, clear)` → 若干 `draw()` → `endPass()`，可以对多个目标
 * 依次进行（effect 的乒乓 pass）；最后对输出目标 `readback()` 取回 CPU 图像。
 * 资源创建失败返回无效句柄并写 error；`destroy()` 对无效句柄是空操作。
 *
 * @note
 * - 设备只在创建它的线程上使用（壁纸辅助进程的渲染线程），接口不做内部加锁。
 * - 设备析构时释放它创建的全部资源；`ScopedHandle` 必须先于设备析构。
 * - `readback()` 输出 `QImage::Format_RGBA8888_Premultiplied`，自上而下；坐标与深度
 *   约定的后端差异全部在实现内部校正，与后端无关的代码里不得出现按后端分支的逻辑。
 */
#pragma once

#include <QImage>
#include <QString>
#include <optional>
#include <utility>

#include "wallpaper/RenderBackend.hpp"
#include "wallpaper/scene/rhi/RenderTypes.hpp"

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
     * @brief 创建可采样的离屏渲染目标。
     * @param size 像素尺寸。
     * @param format 像素格式（目前只支持 Rgba8）。
     * @param error 失败原因，可为 nullptr。
     * @return 目标句柄；失败返回无效句柄。
     */
    virtual TargetHandle createRenderTarget(QSize size, PixelFormat format, QString* error) = 0;

    /**
     * @brief 取渲染目标对应的可采样纹理（effect 的下一个 pass 读上一个 pass 的输出）。
     * @param target 渲染目标。
     * @return 纹理句柄；目标无效返回无效句柄。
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

    /// @brief 释放纹理；无效句柄为空操作。
    virtual void destroy(TextureHandle handle) = 0;

    /// @brief 释放渲染目标（连同其可采样纹理）；无效句柄为空操作。
    virtual void destroy(TargetHandle handle) = 0;

    /// @brief 释放管线；无效句柄为空操作。
    virtual void destroy(PipelineHandle handle) = 0;

    /**
     * @brief 开始向目标绘制。
     * @param target 渲染目标。
     * @param clear 有值时先清屏为该颜色；`nullopt` 保留目标原内容。
     * @return 成功返回 true；目标无效或上一个 pass 未结束返回 false。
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
     * @return 成功返回 true；设备丢失时返回 false，调用方应销毁并重建设备。
     */
    virtual bool readback(TargetHandle target, QImage* out, QString* error) = 0;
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
