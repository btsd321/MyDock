/**
 * @file   WallpaperHostLink.hpp
 * @brief  远程播放器看到的壁纸辅助进程链路接口：生产实现是
 * WallpaperHostSupervisor，用例可替换成假实现。
 *
 * @note 只在 GUI 线程使用；一个链路同时只服务一个远程播放器（启动台同一时刻只有一个背景）。
 */
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "wallpaper/common/protocol/WallpaperProtocol.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 播放器看到的辅助进程链路（由监督者实现，用例可替换）。
 *
 * @details 信号语义与 `WallpaperHostSupervisor` 相同：`ready` 每次握手完成都发；
 *          `gaveUp` 表示不会再拉起；`hostError` / `firstFrame` / `frameReady` /
 *          `textureHandles` / `frameTexture` 是辅助进程事件；`requestFailed` 是某条请求失败。
 */
class WallpaperHostLink : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造链路。
     * @param parent 父对象。
     */
    explicit WallpaperHostLink(QObject* parent = nullptr) : QObject(parent)
    {
    }

    ~WallpaperHostLink() override = default;

    /// @brief 懒启动辅助进程（已在运行或重启中时为空操作）。
    virtual void ensureStarted() = 0;

    /// @brief 是否已握手、可以发命令。
    virtual bool isReady() const = 0;

    /// @brief 是否已进入终态（不会再拉起）。
    virtual bool hasGivenUp() const = 0;

    /// @brief 放弃的原因（`hasGivenUp()` 为 true 时有效）。
    virtual QString lastError() const = 0;

    /**
     * @brief 发一条 dock → 宿主请求。
     * @param method 方法。
     * @param params 参数。
     */
    virtual void sendRequest(WallpaperMethod method, const QJsonObject& params) = 0;

signals:
    /// @brief 握手完成。
    void ready();

    /**
     * @brief 进入终态。
     * @param reason 原因。
     */
    void gaveUp(QString reason);

    /**
     * @brief 第一帧已发布。
     * @param animated 是否持续出帧。
     * @param backend 后端。
     */
    void firstFrame(bool animated, QString backend);

    /**
     * @brief 又发布了一帧（含第一帧）。
     * @param sequence 帧序号（单调递增；0 表示宿主没给出序号）。
     * @note 播放器收到后立即去共享内存取帧即可，不需要按固定周期轮询。
     */
    void frameReady(quint64 sequence);

    /**
     * @brief 辅助进程交付了一组共享纹理句柄。
     * @param frameSize 帧像素尺寸。
     * @param handles 已复制进本进程的句柄（字符串形式）。
     * @param generation 环代号；变化说明旧句柄已失效。
     */
    void textureHandles(QSize frameSize, QStringList handles, qint32 generation);

    /**
     * @brief 共享纹理环里写好了一帧。
     * @param index 当前可读的环下标。
     * @param generation 环代号。
     */
    void frameTexture(qint32 index, qint32 generation);

    /**
     * @brief 辅助进程上报错误。
     * @param code 错误码。
     * @param message 说明。
     * @param fatal 是否不可恢复。
     */
    void hostError(QString code, QString message, bool fatal);

    /**
     * @brief 请求失败。
     * @param method 方法名。
     * @param code 错误码。
     * @param message 说明。
     */
    void requestFailed(QString method, QString code, QString message);
};

}  // namespace my_dock::wallpaper