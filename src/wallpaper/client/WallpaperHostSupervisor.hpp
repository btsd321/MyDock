/**
 * @file   WallpaperHostSupervisor.hpp
 * @brief  dock 侧的壁纸辅助进程监督者：组合 `ipc::ProcessSupervisor`，只负责壁纸命令与事件。
 *
 * @details
 * 拉起、令牌、管道监听、握手、心跳、退避重启与正常关闭都由 `ipc::ProcessSupervisor` 完成
 * （契约 docs/ipc.md）。本类把它配成壁纸协议（契约 docs/wallpaper-host.md）：
 * - 程序是 dock 同目录的 `my_dock_wallpaper.exe`，令牌写入 `MYDOCK_WALLPAPER_TOKEN`，
 *   管道名 `my_dock-wallpaper-<用户名>-<会话号>`（与辅助进程共用 `wallpaperHostPipeName()`）；
 * - `ensureStarted()` 懒启动：第一次需要动态背景时才拉起，已在运行或重启中时为空操作；
 * - 事件 `wallpaper.firstFrame` / `wallpaper.error` 解码后转成信号，参数按不可信输入校验；
 * - 进入 `GaveUp`（程序缺失、崩溃超预算）时发 `gaveUp()`，播放器据此回退到下一级来源。
 *
 * @note 全部方法只在 GUI 线程调用。不链接 FFmpeg / Vulkan：帧数据走共享内存，不经过本类。
 * @warning 启动过之后，dock 退出前必须调 `shutdown()`；仅靠析构会强制结束辅助进程。
 */
#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include "ipc/ProcessSupervisor.hpp"
#include "wallpaper/client/WallpaperHostLink.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"

namespace my_dock::wallpaper
{
/**
 * @brief 壁纸辅助进程监督者。
 */
class WallpaperHostSupervisor final : public WallpaperHostLink
{
    Q_OBJECT

public:
    /**
     * @brief 可注入的运行参数（用例用它把程序路径、握手 / 请求 / 关闭超时、退避与崩溃预算
     *        换成小值）。
     * @note 心跳间隔、单次心跳超时与连续超时次数不在这里暴露，固定取 `ipc` 的默认值。
     */
    struct Options
    {
        QString executablePath;  ///< 辅助进程绝对路径；空表示 dock 同目录下的默认名
        QString pipeName;        ///< 管道名；空表示按 `wallpaperHostPipeName()` 计算
        qint32 handshakeTimeoutMs{ipc::kDefaultHandshakeTimeoutMs};    ///< 握手超时
        qint32 requestTimeoutMs{ipc::kDefaultRequestTimeoutMs};        ///< 请求超时
        qint32 shutdownTimeoutMs{ipc::kDefaultShutdownTimeoutMs};      ///< 正常退出等待
        qint32 backoffBaseMs{ipc::kDefaultBackoffBaseMs};              ///< 退避起始间隔
        qint32 backoffMaxMs{ipc::kDefaultBackoffMaxMs};                ///< 退避上限
        qint32 crashBudgetWindowMs{ipc::kDefaultCrashBudgetWindowMs};  ///< 崩溃预算窗口
        qint32 crashBudgetCount{ipc::kDefaultCrashBudgetCount};        ///< 崩溃预算次数
    };

    /**
     * @brief 用默认参数构造（不拉起进程）。
     * @param parent 父对象。
     */
    explicit WallpaperHostSupervisor(QObject* parent = nullptr);

    /**
     * @brief 用显式参数构造（不拉起进程）。
     * @param options 运行参数。
     * @param parent 父对象。
     */
    explicit WallpaperHostSupervisor(const Options& options, QObject* parent = nullptr);

    /// @brief 析构：摘掉通用监督者的连接后销毁它（会强制结束仍在运行的辅助进程）。
    ~WallpaperHostSupervisor() override;

    Q_DISABLE_COPY(WallpaperHostSupervisor)

    /// @brief 懒启动：只在 `Stopped` 状态下拉起，其余状态为空操作。
    void ensureStarted() override;

    /// @brief 正常关闭（发 `host.shutdown`，超时由通用监督者 kill）。立即返回。
    void shutdown();

    /// @brief 是否已握手、可以发命令。
    bool isReady() const override;

    /// @brief 是否已进入终态 `GaveUp`。
    bool hasGivenUp() const override;

    /// @brief 最近一次 `processError` 的说明（`gaveUp()` 的原因）。
    QString lastError() const override;

    /**
     * @brief 发一条 dock → 宿主请求。
     * @param method 方法。
     * @param params 参数。
     * @note 未就绪时由通用监督者同步发 `requestFailed()`（错误码 `not_ready`）。
     */
    void sendRequest(WallpaperMethod method, const QJsonObject& params = {}) override;

    // 信号（ready / gaveUp / firstFrame / hostError / requestFailed）由 WallpaperHostLink 声明

private:
    /**
     * @brief 通用监督参数。
     * @return 已填好壁纸方法表、令牌变量与文本的参数。
     */
    ipc::ProcessSupervisor::Options supervisorOptions() const;

    /**
     * @brief 解码并分发一条宿主事件。
     * @param method 事件方法名。
     * @param params 事件参数（不可信）。
     */
    void onEvent(const QString& method, const QJsonObject& params);

    Options m_options;                              ///< 运行参数
    ipc::ProcessSupervisor* m_supervisor{nullptr};  ///< 通用监督者（子对象）
    QString m_lastError;                            ///< 最近一次进程错误说明
};
}  // namespace my_dock::wallpaper
