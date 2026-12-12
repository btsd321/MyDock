/**
 * @file   VkRenderDevice.hpp
 * @brief  `rhi::RenderDevice` 的 Vulkan 实现：资源表、管线缓存、帧命令录制与回读。
 *
 * @details
 * - 资源以 id → `QSharedPointer` 对象表管理；本帧录制里引用到的对象另存一份强引用，
 *   帧内 `destroy()` 只把对象移出资源表，真正的释放推迟到提交完成之后；
 * - 一帧的全部 pass 录进同一个命令缓冲，`readback()` 时一次提交并等待；
 * - uniform 数据写进主机可见的分块缓冲，每次绘制分配一个描述符集；两者在提交完成后整体复位；
 * - 管线按「cacheKey + 源码哈希 + 混合模式 + 目标格式 + uniform 块大小 + 纹理槽数」缓存，
 *   重复创建共享同一份底层管线；
 * - 裁剪空间按 Vulkan 约定（y 向下、深度 0..1），与 rhi 契约一致，本后端不做翻转；
 *   帧缓冲第 0 行即图像顶行，回读直接得到自上而下的图像。
 *
 * @note 内部头：只允许 `scene/vulkan/` 下的 .cpp 包含。只在创建它的线程上使用。
 */
#pragma once

#include <QHash>
#include <QImage>
#include <QList>
#include <QSharedPointer>
#include <QString>
#include <QWeakPointer>
#include <QtGlobal>
#include <memory>
#include <optional>
#include <vector>

#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/vulkan/VkContext.hpp"
#include "wallpaper/common/render/vulkan/VkHandles.hpp"
#include "wallpaper/common/render/vulkan/VkPipelineBuilder.hpp"
#include "wallpaper/common/render/vulkan/VkResources.hpp"

namespace my_dock::wallpaper::vulkan
{
/**
 * @brief 一块 uniform 数据缓冲及其已用字节数。
 */
struct UniformChunk
{
    AllocatedBuffer buffer;  ///< 主机可见、持久映射的 uniform 缓冲
    VkDeviceSize used{0};    ///< 本帧已用字节数
};

/**
 * @brief Vulkan 渲染设备。
 */
class VkRenderDevice final : public rhi::RenderDevice
{
public:
    /**
     * @brief 创建设备。
     * @param error 失败原因，可为 nullptr。
     * @return 设备；上下文或基础资源创建失败返回空指针。
     */
    static std::unique_ptr<VkRenderDevice> create(QString* error);

    ~VkRenderDevice() override;

    VkRenderDevice(const VkRenderDevice&) = delete;
    VkRenderDevice& operator=(const VkRenderDevice&) = delete;

    /// @brief 后端种类，恒为 Vulkan。
    RenderBackendKind kind() const override;

    /// @brief 后端与适配器描述。
    QString description() const override;

    /**
     * @brief 判断格式能否直接上传并采样。
     * @param format 像素格式。
     * @return Rgba8 恒为 true；BC 格式需要设备启用 textureCompressionBC 且格式可采样。
     */
    bool supportsFormat(rhi::PixelFormat format) const override;

    /**
     * @brief 创建纹理并上传数据（同步完成）。
     * @param desc 纹理描述。
     * @param data mip 数据。
     * @param error 失败原因，可为 nullptr。
     * @return 句柄；参数非法、格式不支持或分配失败返回无效句柄。
     */
    rhi::TextureHandle createTexture(const rhi::TextureDesc& desc, const rhi::TextureData& data,
                                     QString* error) override;

    /**
     * @brief 创建顶点 / 索引缓冲并上传数据。
     * @param kind 缓冲用途。
     * @param data 缓冲内容。
     * @param error 失败原因，可为 nullptr。
     * @return 句柄；数据为空或分配失败返回无效句柄。
     */
    rhi::BufferHandle createBuffer(rhi::BufferKind kind, const QByteArray& data, qint32 strideBytes,
                                   QString* error) override;

    /**
     * @brief 改写已有缓冲内容（宿主可见内存 + 刷新）。
     * @param handle 缓冲句柄。
     * @param data 新内容；字节数不得超过创建时的容量。
     * @param error 失败原因；可为 nullptr。
     * @return 成功返回 true；句柄无效、数据为空、容量不够或刷新失败返回 false。
     * @note 拷贝立即生效：同一帧里先前录制的绘制也会读到新数据。
     */
    bool updateBuffer(rhi::BufferHandle handle, const QByteArray& data, QString* error) override;

    /**
     * @brief 创建离屏渲染目标（初始内容全零）。
     * @param size 像素尺寸。
     * @param format 像素格式（只支持 Rgba8）。
     * @param error 失败原因，可为 nullptr。
     * @return 句柄；失败返回无效句柄。
     */
    rhi::TargetHandle createRenderTarget(QSize size, rhi::PixelFormat format,
                                         QString* error) override;

    /**
     * @brief 用 D3D11 共享纹理（NT 句柄）创建可渲染目标。
     * @param size 像素尺寸。
     * @param format 像素格式；只支持 `Bgra8`（与 D3D11/DComp 共享纹理一致）。
     * @param sharedHandle 共享纹理 NT 句柄（调用方持有，目标不关闭它）。
     * @param error 失败原因，可为 nullptr。
     * @return 句柄；设备未启用外部内存、句柄无效或导入失败时返回无效句柄。
     */
    rhi::TargetHandle createImportedTarget(QSize size, rhi::PixelFormat format, void* sharedHandle,
                                           QString* error) override;

    /**
     * @brief 取渲染目标的可采样纹理。
     * @param target 渲染目标。
     * @return 纹理句柄；目标无效返回无效句柄。
     */
    rhi::TextureHandle targetTexture(rhi::TargetHandle target) const override;

    /**
     * @brief 编译并创建管线（带缓存）。
     * @param desc 固定功能状态。
     * @param program 着色器程序。
     * @param error 失败原因，可为 nullptr。
     * @return 句柄；校验或编译失败返回无效句柄。
     */
    rhi::PipelineHandle createPipeline(const rhi::PipelineDesc& desc,
                                       const rhi::ShaderProgram& program, QString* error) override;

    /// @brief 释放纹理；渲染目标的采样纹理随目标释放，这里忽略。
    void destroy(rhi::TextureHandle handle) override;

    /// @brief 释放渲染目标与其采样纹理。
    void destroy(rhi::TargetHandle handle) override;

    /// @brief 释放管线句柄；底层管线在最后一个句柄释放后销毁。
    void destroy(rhi::PipelineHandle handle) override;

    /// @brief 释放顶点 / 索引缓冲；本帧已引用过的缓冲要等提交完成后再释放。
    void destroy(rhi::BufferHandle handle) override;

    /**
     * @brief 开始向目标绘制。
     * @param target 渲染目标。
     * @param clear 有值时先清屏。
     * @return 成功返回 true。
     */
    bool beginPass(rhi::TargetHandle target, std::optional<QColor> clear) override;

    /**
     * @brief 录制一次绘制；非法参数跳过并记日志。
     * @param call 绘制参数。
     */
    void draw(const rhi::DrawCall& call) override;

    /// @brief 结束当前 pass。
    void endPass() override;

    /**
     * @brief 提交本帧并回读目标。
     * @param target 渲染目标。
     * @param out 输出图像（RGBA8888 预乘，自上而下）。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；失败返回 false（`out` 为空、目标无效、还有未结束的 pass、
     *         回读缓冲分配失败、提交失败或设备丢失）。
     * @note 参数错误（`out` 为空、未 `endPass`、目标无效）不改录制状态，修正后可以重试；
     *       回读缓冲分配失败与提交失败会丢弃本帧未提交的录制。
     */
    bool readback(rhi::TargetHandle target, QImage* out, QString* error) override;

    /**
     * @brief 提交本帧已录制的全部 pass 并等待 GPU 完成，不回读。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；没有待提交内容时也是 true。
     * @note 失败语义与 `readback()` 一致：还有未 `endPass()` 的 pass 时返回 false 且不改录制状态
     *       （修正后可以重试）；`vkEndCommandBuffer` 或提交失败时丢弃本帧录制并写 `error`。
     */
    bool flush(QString* error) override;

private:
    /**
     * @brief 接管上下文。
     * @param context 已创建的上下文。
     */
    explicit VkRenderDevice(std::unique_ptr<VkContext> context);

    /**
     * @brief 创建 render pass、默认纹理与帧命令缓冲。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool initialize(QString* error);

    /**
     * @brief 一次绘制在录制过程中收集到的管线、描述符与缓冲。
     *
     * @details
     * `draw()` 拆成「校验并准备资源 → 写描述符 → 解析缓冲 → 录命令 → 登记本帧强引用」几步，
     * 中间结果用这个结构在几步之间传递，避免每步都重复查表。
     */
    struct DrawResources
    {
        QSharedPointer<PipelineObject> pipeline;        ///< 绘制用的管线
        QList<QSharedPointer<TextureObject>> textures;  ///< 各纹理槽解析出的纹理
        VkBuffer uniformBuffer{VK_NULL_HANDLE};         ///< 本帧 uniform 缓冲
        VkDeviceSize uniformOffset{0};                  ///< uniform 数据在缓冲里的偏移
        VkDescriptorSet descriptorSet{VK_NULL_HANDLE};  ///< 本帧分配到的描述符集
        QSharedPointer<BufferObject> vertices;          ///< 顶点缓冲（可为空）
        QSharedPointer<BufferObject> indices;           ///< 索引缓冲（粒子绘制时为空）
        bool particleDraw{false};                       ///< true 时按顶点缓冲直接画
    };

    /**
     * @brief 校验绘制参数并准备管线、纹理、uniform 与描述符集。
     * @param call 绘制参数。
     * @param out 收集到的资源；失败时内容未定义。
     * @return 可以继续录制返回 true；参数非法时记日志并返回 false。
     */
    bool prepareDraw(const rhi::DrawCall& call, DrawResources* out);

    /**
     * @brief 把 uniform 与纹理槽写进描述符集。
     * @param resources 已准备好的资源。
     */
    void writeDrawDescriptors(const DrawResources& resources);

    /**
     * @brief 解析并校验顶点 / 索引缓冲。
     * @param call 绘制参数。
     * @param out 资源结构；成功时填入缓冲。
     * @return 缓冲用途与越界检查全部通过返回 true。
     */
    bool resolveDrawBuffers(const rhi::DrawCall& call, DrawResources* out);

    /**
     * @brief 把绑定与绘制命令录进本帧命令缓冲。
     * @param call 绘制参数。
     * @param resources 已准备好的资源。
     * @note 录制一旦开始就必定完成：参数已在 `prepareDraw()` 与 `resolveDrawBuffers()` 校验过，
     *       这里没有失败路径，因此返回 void。调用方紧接着要调 `retainDrawReferences()` 登记
     *       本帧强引用，不能中途跳过。
     */
    void recordDrawCommands(const rhi::DrawCall& call, const DrawResources& resources);

    /**
     * @brief 把本次绘制用到的对象登记进本帧强引用。
     * @param resources 已准备好的资源。
     */
    void retainDrawReferences(const DrawResources& resources);

    /**
     * @brief 取（必要时创建）采样器。
     * @param address 寻址方式。
     * @param linear 是否线性过滤。
     * @param error 失败原因，可为 nullptr。
     * @return 采样器；失败返回 VK_NULL_HANDLE。
     */
    VkSampler samplerFor(rhi::AddressMode address, bool linear, QString* error);

    /// @brief 分配下一个资源 id（跳过 0）。
    quint32 nextId();

    /**
     * @brief 确保本帧命令缓冲处于录制状态。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool ensureRecording(QString* error);

    /**
     * @brief 在本帧 uniform 缓冲里分配一段空间并写入数据。
     * @param bytes 数据。
     * @param buffer 输出缓冲。
     * @param offset 输出偏移。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool allocateUniform(const QByteArray& bytes, VkBuffer* buffer, VkDeviceSize* offset,
                         QString* error);

    /**
     * @brief 从本帧描述符池分配一个描述符集。
     * @param layout 描述符集布局。
     * @param error 失败原因，可为 nullptr。
     * @return 描述符集；失败返回 VK_NULL_HANDLE。
     */
    VkDescriptorSet allocateDescriptorSet(VkDescriptorSetLayout layout, QString* error);

    /**
     * @brief 创建一个描述符池并加入本设备的池列表。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool addDescriptorPool(QString* error);

    /**
     * @brief 解析绘制要绑定的纹理槽。
     * @param call 绘制参数。
     * @param slotCount 管线的纹理槽数。
     * @param textures 输出：每个槽的纹理对象（无效句柄用默认纹理）。
     * @param error 失败原因，可为 nullptr。
     * @return 全部槽合法返回 true；句柄不存在或采样当前目标返回 false。
     */
    bool resolveTextures(const rhi::DrawCall& call, qint32 slotCount,
                         QList<QSharedPointer<TextureObject>>* textures, QString* error) const;

    /// @brief 提交完成或放弃本帧后复位 uniform、描述符池与本帧强引用。
    void resetFrame();

    /**
     * @brief 丢弃本帧未提交的录制：结束未完成的 render pass、重置命令缓冲，再 `resetFrame()`。
     * @note 失败路径与析构都要调用它：录了一半的命令缓冲仍引用着帧内的帧缓冲 / 视图 / 管线，
     *       不丢弃就继续录制会把上一帧的残留混进下一帧，析构时还会在对象仍被引用时销毁它们。
     */
    void discardFrame();

    std::unique_ptr<VkContext> m_context;        ///< 上下文（最后析构）
    DeviceObject<VkRenderPass> m_clearPass;      ///< loadOp = CLEAR 的 render pass（Rgba8）
    DeviceObject<VkRenderPass> m_loadPass;       ///< loadOp = LOAD 的 render pass（Rgba8）
    DeviceObject<VkRenderPass> m_clearPassBgra;  ///< 外部导入目标（Bgra8）的 CLEAR pass
    DeviceObject<VkRenderPass> m_loadPassBgra;   ///< 外部导入目标（Bgra8）的 LOAD pass
    QHash<qint32, QSharedPointer<DeviceObject<VkSampler>>> m_samplers;  ///< 采样器缓存
    QSharedPointer<TextureObject> m_defaultTexture;            ///< 未绑定槽使用的 1×1 不透明白纹理
    QHash<quint32, QSharedPointer<TextureObject>> m_textures;  ///< 纹理表
    QHash<quint32, QSharedPointer<TargetObject>> m_targets;    ///< 渲染目标表
    QHash<quint32, QSharedPointer<PipelineObject>> m_pipelines;    ///< 管线句柄表
    QHash<QString, QWeakPointer<PipelineObject>> m_pipelineCache;  ///< 管线缓存
    QHash<quint32, QSharedPointer<BufferObject>> m_buffers;        ///< 顶点 / 索引缓冲表
    quint32 m_lastId{0};                                           ///< 上一个分配的资源 id

    VkCommandBuffer m_frameCmd{VK_NULL_HANDLE};  ///< 本帧命令缓冲（常驻）
    bool m_recording{false};                     ///< 本帧命令缓冲是否在录制
    QSharedPointer<TargetObject> m_passTarget;   ///< 当前 pass 的目标；无 pass 为空
    quint32 m_passTargetId{0};                   ///< 当前 pass 的目标 id
    // 元素只能移动不能拷贝（持有 Vulkan 对象），QList 的隐式共享要求可拷贝，这里用 std::vector
    std::vector<UniformChunk> m_uniformChunks;                      ///< uniform 分块缓冲
    std::vector<DeviceObject<VkDescriptorPool>> m_descriptorPools;  ///< 描述符池
    qsizetype m_currentPool{0};                                     ///< 本帧正在使用的池下标
    QList<QSharedPointer<TextureObject>> m_frameTextures;           ///< 本帧引用的纹理
    QList<QSharedPointer<TargetObject>> m_frameTargets;             ///< 本帧引用的目标
    QList<QSharedPointer<PipelineObject>> m_framePipelines;         ///< 本帧引用的管线
    QList<QSharedPointer<BufferObject>> m_frameBuffers;             ///< 本帧引用的缓冲
};
}  // namespace my_dock::wallpaper::vulkan
