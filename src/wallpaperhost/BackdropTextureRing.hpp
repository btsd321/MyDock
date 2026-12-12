/**
 * @file   BackdropTextureRing.hpp
 * @brief  供跨进程呈现用的共享纹理环：宿主渲染进环，dock 侧按句柄打开并交给 DWM 合成。
 *
 * @details
 * 背景视频不再回读到 CPU，也不再经由独立窗口上屏：辅助进程把缩放结果写进一组**共享 NT 句柄**
 * 的 D3D11 纹理，dock 侧用 `ID3D11Device::OpenSharedResource1` 打开同一块显存，再交给
 * DirectComposition 与启动台窗口一起合成。
 *
 * 每张纹理带 `D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX`：写之前必须 `beginWrite()` 拿到锁，
 * 写完 `endWrite()` 释放并推进可读下标，对端只在拿到锁时才读取该张纹理。
 * `D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX` 创建后由本进程持有初始所有权，`create()` 里会主动
 * 归还，否则对端永远拿不到锁。
 *
 * @note 共享句柄是**进程内**句柄：把这个数值直接传给 dock 再 `OpenSharedResource1` 不成立，
 *       必须由宿主持有 dock 的进程句柄并 `DuplicateHandle` 复制过去（需要 `PROCESS_DUP_HANDLE`）。
 *
 * @note 只依赖 D3D11/DXGI；设备与尺寸变化时整环重建。
 * @note 环里存放的是**降采样后的帧**（`backdropFrameSize()`），由 DWM 放大到窗口尺寸。
 */
#pragma once

#include <QSize>
#include <QtGlobal>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;

namespace my_dock::wallpaperhost
{
/**
 * @brief 共享纹理环：固定几张纹理，按顺序轮换写入。
 *
 * @details 线程约定：`create()` / `destroy()` / `attachProxies()` / `beginWrite()` / `endWrite()` /
 *          `submit()` / `texture()` / `advance()` / `currentIndex()` / `sharedHandle()` 只在出帧
 *          线程调用；`generation()` / `frameSize()` / `duplicateHandlesInto()` 同样由出帧线程调用，
 *          但只有它们访问的那三个字段（代号、尺寸、句柄表）由内部互斥量保护，句柄复制在锁外做。
 */
class BackdropTextureRing
{
public:
    BackdropTextureRing();
    ~BackdropTextureRing();

    BackdropTextureRing(const BackdropTextureRing&) = delete;
    BackdropTextureRing& operator=(const BackdropTextureRing&) = delete;

    /**
     * @brief 创建（或按新尺寸重建）纹理环。
     * @param size 帧像素尺寸。
     * @param count 环内纹理数（至少 2）。
     * @return 全部创建成功返回 true；尺寸为空或数量小于 2 返回 false。
     * @note 共享纹理在本环自己的 D3D11 设备上分配，因此不需要调用方提供设备；要在解码器设备上
     *       写入，创建之后还必须调 `attachProxies()`。
     * @note 尺寸与数量都没变时直接复用现有环，`generation()` 不变。
     */
    bool create(const QSize& size, qint32 count = 3);

    /**
     * @brief 在解码器设备上打开本环全部纹理的代理（供 `CopySubresourceRegion` 写入）。
     * @param device 解码器设备。
     * @return 全部代理打开成功返回 true。
     * @note 必须在 `create()` 之后调用；代理只在解码器设备上有效。
     */
    bool attachProxies(ID3D11Device* device);

    /// @brief 环代号：每次重建（尺寸变化）递增，用于判断对端手上的句柄是否过期。
    qint32 generation() const;

    /// @brief 环的帧尺寸；未创建时为空。
    QSize frameSize() const;

    /// @brief 环内纹理数量；未创建时为 0。
    qint32 textureCount() const;

    /**
     * @brief 取得下一张可写纹理（内部 `AcquireSync`）。
     * @param index 输出：本次写入的下标。
     * @return 可写纹理；对端正持有该张时返回 nullptr（本轮跳过，不阻塞）。
     */
    ID3D11Texture2D* beginWrite(qint32* index);

    /// @brief 写完一张后释放锁并推进可读下标。
    void endWrite(qint32 index);

    /**
     * @brief 把源纹理拷进下一张环纹理。
     * @param context 设备上下文。
     * @param source 源纹理（尺寸必须与环一致）。
     * @return 写入的环下标；未创建或尺寸不符返回 -1。
     */
    qint32 submit(ID3D11DeviceContext* context, ID3D11Texture2D* source);

    /**
     * @brief 取解码器设备上对应下标的代理纹理。
     * @param index 下标。
     * @return 代理纹理指针；未创建、未 `attachProxies()` 或下标越界时返回 nullptr。
     * @note 环在自有设备上分配，写入由解码器设备上的代理完成：`beginWrite()` 交给视频处理器写的
     *       也是这同一张代理。
     */
    ID3D11Texture2D* texture(qint32 index) const;

    /**
     * @brief 把可读下标推进到下一张。
     * @return 新的可读下标；未创建返回 -1。
     * @note 窗口呈现的写入路径由 `endWrite()` 推进下标，本函数不参与该路径。
     */
    qint32 advance();

    /**
     * @brief 发布一张由外部（Vulkan）直接写入的环纹理。
     * @param index 已写好的环下标。
     * @note 只推进可读下标，不碰 keyed mutex：写入方在写之前必须通过
     *       `acquireForWrite()` 取得同一把锁，写完 `releaseAfterWrite()` 再发布。
     */
    void publish(qint32 index);

    /**
     * @brief 为外部写入（Vulkan 直出）取得某张环纹理的写锁。
     * @param index 环下标。
     * @return 拿到返回 true；对端正持有该张（超时）返回 false，本轮应跳过。
     * @note 与 `beginWrite()` 共用同一把 keyed mutex（key 0），保证消费端不会读到半成品。
     */
    bool acquireForWrite(qint32 index);

    /// @brief 外部写入完成后释放该张环纹理的写锁。
    void releaseAfterWrite(qint32 index);

    /// @brief 最近一次 `submit()` / `advance()` 后的可读下标；还没写过返回 -1。
    qint32 currentIndex() const;

    /**
     * @brief 把全部环句柄复制进目标进程。
     * @param targetProcess 目标进程句柄（需 `PROCESS_DUP_HANDLE`）。
     * @return 在目标进程里有效的句柄列表；失败返回空。
     * @note `CreateSharedHandle` 产出的是**本进程**句柄，必须经 `DuplicateHandle` 复制后才能给
     *       对端 `OpenSharedResource1` 使用。
     */
    std::vector<void*> duplicateHandlesInto(void* targetProcess) const;

    /**
     * @brief 某张环纹理的共享 NT 句柄（供对端 `OpenSharedResource1`）。
     * @param index 下标。
     * @return 句柄；下标越界或未创建返回 nullptr。
     * @note 句柄由本对象持有，析构时关闭；对端只借用。
     */
    void* sharedHandle(qint32 index) const;

    /// @brief 释放全部纹理与句柄。
    void destroy();

private:
    struct Impl;
    Impl* m_impl{nullptr};
};
}  // namespace my_dock::wallpaperhost
