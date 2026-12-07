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
 */
class BackdropTextureRing
{
public:
    BackdropTextureRing();
    ~BackdropTextureRing();

    BackdropTextureRing(const BackdropTextureRing&) = delete;
    BackdropTextureRing& operator=(const BackdropTextureRing&) = delete;

    /**
     * @brief 创建（或按新尺寸/新设备重建）纹理环。
     * @param device D3D11 设备（与解码器同一块）。
     * @param size 帧像素尺寸。
     * @param count 环内纹理数（至少 2）。
     * @return 全部创建成功返回 true。
     */
    bool create(const QSize& size, qint32 count = 3);

    /**
     * @brief 在解码器设备上打开本环全部纹理的代理（供 `CopySubresourceRegion` 写入）。
     * @param device 解码器设备。
     * @return 全部代理打开成功返回 true。
     * @note 必须在 `create()` 之后调用；代理只在解码器设备上有效。
     */
    bool attachProxies(ID3D11Device* device);

    /// @brief 环代号：每次重建（尺寸/设备变化）递增，用于判断对端手上的句柄是否过期。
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
     * @brief 某张环纹理（供渲染目标直接写入）。
     * @param index 下标。
     * @return 纹理指针；下标越界或未创建返回 nullptr。
     */
    ID3D11Texture2D* texture(qint32 index) const;

    /**
     * @brief 把「当前可读」下标推进到下一张（调用方已自己写进那张纹理时使用）。
     * @return 新的可读下标；未创建返回 -1。
     */
    qint32 advance();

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
