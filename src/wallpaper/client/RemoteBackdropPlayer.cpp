/**
 * @file   RemoteBackdropPlayer.cpp
 * @brief  远程背景播放器的实现：共享内存生命周期、控制命令与链路事件处理。
 *
 * @details
 * - 映射名由 `QRandomGenerator::system()` 生成 128 位随机令牌拼成，放在 `Local\` 命名空间
 *   （会话内可见），安全描述符只允许当前用户（见 `SharedFrameReader::create`）；
 * - 链路每次 `ready()`（首次握手与重启后）都重发 `wallpaper.open`：辅助进程重启后
 *   之前的映射名与代号失效，因此先重建映射再发；
 * - `wallpaper.open` / `wallpaper.updateSpec` 的失败响应按致命处理；pause / resume 的失败
 *   只记日志（不影响已有帧）。
 */
#include <QJsonObject>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <type_traits>
#include <utility>
#include <variant>

#include "wallpaper/client/RemoteBackdropPlayer.hpp"
#include "wallpaper/client/WallpaperIpc.hpp"

namespace my_dock::wallpaper
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcRemotePlayer, "mydock.wallpaper.client")

/// 随机令牌的 32 位字数（4 × 32 = 128 位）。
constexpr qint32 kMappingTokenWords = 4;

/**
 * @brief 按来源种类预估是否动态（首帧事件到达前使用）。
 * @param source 来源。
 * @return 视频为 true；场景为 false（以辅助进程首帧事件为准）。
 */
bool expectedAnimated(const WallpaperSource& source)
{
    return std::holds_alternative<VideoSource>(source);
}
}  // namespace

QString randomSharedFrameMappingName()
{
    QString token;
    token.reserve(kMappingTokenWords * 8);
    for (qint32 index = 0; index < kMappingTokenWords; ++index)
    {
        token += QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16,
                                          QLatin1Char('0'));
    }
    return QStringLiteral("Local\\my_dock-wallpaper-fb-%1").arg(token);
}

RemoteBackdropPlayer::RemoteBackdropPlayer(WallpaperDescriptor descriptor, WallpaperHostLink* link)
    : m_descriptor(std::move(descriptor)),
      m_link(link),
      m_animated(expectedAnimated(m_descriptor.source))
{
}

RemoteBackdropPlayer::~RemoteBackdropPlayer()
{
    QObject::disconnect(m_readyConnection);
    QObject::disconnect(m_gaveUpConnection);
    QObject::disconnect(m_firstFrameConnection);
    QObject::disconnect(m_frameReadyConnection);
    QObject::disconnect(m_errorConnection);
    QObject::disconnect(m_requestConnection);
    // 共享纹理的两条连接也必须断开：链路对象比播放器活得久，残留的 lambda 会在播放器
    // 销毁后继续被调用（悬空 this），并且让旧环的句柄事件与新环交替到达
    QObject::disconnect(m_textureHandlesConnection);
    QObject::disconnect(m_frameTextureConnection);
    if (m_link != nullptr && m_opened && m_link->isReady())
    {
        // 先让辅助进程停止写入，再在析构末尾释放映射
        m_link->sendRequest(WallpaperMethod::Close, {});
    }
}

bool RemoteBackdropPlayer::start(const PlaybackSpec& spec, QString* error)
{
    if (m_started)
    {
        updateSpec(spec);
        return !m_failed;
    }
    auto setError = [error](const QString& message)
    {
        if (error != nullptr)
        {
            *error = message;
        }
    };
    if (m_link == nullptr)
    {
        setError(QStringLiteral("没有壁纸辅助进程链路"));
        return false;
    }
    if (isStaticImageSource(m_descriptor.source))
    {
        setError(QStringLiteral("静态图片不走辅助进程"));
        return false;
    }
    if (m_link->hasGivenUp())
    {
        setError(m_link->lastError());
        return false;
    }
    const QSize frameSize = backdropFrameSize(spec);
    if (frameSize.isEmpty())
    {
        setError(QStringLiteral("帧尺寸无效或超过上限"));
        return false;
    }
    m_spec = spec;
    QString surfaceError;
    if (!recreateSurface(frameSize, &surfaceError))
    {
        setError(surfaceError);
        return false;
    }
    m_started = true;

    connectLinkSignals();

    if (m_link->isReady())
    {
        sendOpen();
    }
    else
    {
        m_link->ensureStarted();
        // 懒启动可能同步判定程序缺失并进入 GaveUp（gaveUp 信号已经发过）
        if (m_link->hasGivenUp())
        {
            markFailed(m_link->lastError());
            // 契约要求失败时写入可读原因：调用方会把它记进日志
            setError(m_failure);
        }
    }
    return !m_failed;
}

void RemoteBackdropPlayer::updateSpec(const PlaybackSpec& spec)
{
    if (!m_started || m_failed)
    {
        m_spec = spec;
        return;
    }
    const QSize frameSize = backdropFrameSize(spec);
    if (frameSize.isEmpty())
    {
        return;
    }
    m_spec = spec;
    if (frameSize != m_reader->frameSize())
    {
        QString error;
        if (!recreateSurface(frameSize, &error))
        {
            markFailed(error);
            return;
        }
    }
    if (!m_opened || !m_link->isReady())
    {
        // 还没 open：open 时会带上最新的 spec 与映射
        return;
    }
    QJsonObject params;
    params.insert(kParamSpec, encodePlaybackSpec(m_spec));
    params.insert(kParamSurface, encodeSurfaceInfo(surfaceInfo()));
    m_link->sendRequest(WallpaperMethod::UpdateSpec, params);
}

/// @copydoc BackdropPlayer::setFrameReadyCallback
void RemoteBackdropPlayer::setFrameReadyCallback(FrameReadyCallback callback)
{
    m_frameReadyCallback = std::move(callback);
}

/// @brief 记下共享纹理句柄回调（GUI 线程调用）。
void RemoteBackdropPlayer::setTextureHandlesCallback(TextureHandlesCallback callback)
{
    m_textureHandlesCallback = std::move(callback);
}

/// @brief 记下共享纹理帧回调（GUI 线程调用）。
void RemoteBackdropPlayer::setFrameTextureCallback(FrameTextureCallback callback)
{
    m_frameTextureCallback = std::move(callback);
}

void RemoteBackdropPlayer::pause()
{
    // 失败后共享内存已释放：不再向宿主发控制命令
    if (m_paused || m_failed)
    {
        return;
    }
    m_paused = true;
    if (m_opened && m_link != nullptr && m_link->isReady())
    {
        m_link->sendRequest(WallpaperMethod::Pause, {});
    }
}

void RemoteBackdropPlayer::resume()
{
    if (!m_paused || m_failed)
    {
        return;
    }
    m_paused = false;
    if (m_opened && m_link != nullptr && m_link->isReady())
    {
        m_link->sendRequest(WallpaperMethod::Resume, {});
    }
}

bool RemoteBackdropPlayer::isAnimated() const
{
    return m_animated;
}

bool RemoteBackdropPlayer::hasFailed(QString* error) const
{
    if (m_failed && error != nullptr)
    {
        *error = m_failure;
    }
    return m_failed;
}

std::optional<QImage> RemoteBackdropPlayer::takeFrame()
{
    if (m_failed || !m_reader.has_value())
    {
        return std::nullopt;
    }
    return m_reader->takeLatest();
}

bool RemoteBackdropPlayer::recreateSurface(const QSize& frameSize, QString* error)
{
    // 先释放旧映射再建新的：同一时刻只占一块共享内存
    m_reader.reset();
    ++m_generation;
    m_reader = ipc::SharedFrameReader::create(randomSharedFrameMappingName(), frameSize,
                                              m_generation, error);
    return m_reader.has_value();
}

SurfaceInfo RemoteBackdropPlayer::surfaceInfo() const
{
    SurfaceInfo surface;
    if (m_reader.has_value())
    {
        surface.mappingName = m_reader->mappingName();
        surface.generation = m_reader->generation();
        surface.frameSize = m_reader->frameSize();
    }
    return surface;
}

void RemoteBackdropPlayer::sendOpen()
{
    if (m_failed || m_opened || !m_reader.has_value())
    {
        return;
    }
    QJsonObject params;
    params.insert(kParamDescriptor, encodeDescriptor(m_descriptor));
    params.insert(kParamSpec, encodePlaybackSpec(m_spec));
    params.insert(kParamSurface, encodeSurfaceInfo(surfaceInfo()));
    m_link->sendRequest(WallpaperMethod::Open, params);
    m_opened = true;
    if (m_paused)
    {
        m_link->sendRequest(WallpaperMethod::Pause, {});
    }
}

void RemoteBackdropPlayer::markFailed(const QString& reason)
{
    if (m_failed)
    {
        return;
    }
    m_failed = true;
    m_failure = reason.isEmpty() ? QStringLiteral("壁纸辅助进程不可用") : reason;
    qCWarning(lcRemotePlayer).noquote() << "remote backdrop failed:" << m_failure;
    m_reader.reset();
}

/**
 * @brief 把宿主链路的信号接到本播放器。
 * @note ready 时补一次 open（重启后旧映射失效，要先重建 surface）；错误与失败统一走 markFailed。
 */
void RemoteBackdropPlayer::connectLinkSignals()
{
    m_readyConnection =
        QObject::connect(m_link, &WallpaperHostLink::ready, m_link,
                         [this]()
                         {
                             if (m_failed || !m_reader.has_value())
                             {
                                 return;
                             }
                             // 重启后旧映射在对端已失效：换一块新的再 open
                             if (m_opened)
                             {
                                 m_opened = false;
                                 QString rebuildError;
                                 if (!recreateSurface(m_reader->frameSize(), &rebuildError))
                                 {
                                     markFailed(rebuildError);
                                     return;
                                 }
                             }
                             sendOpen();
                         });
    m_gaveUpConnection = QObject::connect(m_link, &WallpaperHostLink::gaveUp, m_link,
                                          [this](const QString& reason)
                                          {
                                              markFailed(reason);
                                          });
    m_firstFrameConnection = QObject::connect(m_link, &WallpaperHostLink::firstFrame, m_link,
                                              [this](bool animated, const QString& backend)
                                              {
                                                  m_animated = animated;
                                                  qCInfo(lcRemotePlayer).noquote()
                                                      << "remote first frame, backend" << backend
                                                      << "animated" << animated;
                                              });
    m_textureHandlesConnection =
        QObject::connect(m_link, &WallpaperHostLink::textureHandles, m_link,
                         [this](QSize frameSize, const QStringList& handles, qint32 generation)
                         {
                             const TextureHandlesCallback callback = m_textureHandlesCallback;
                             if (callback)
                             {
                                 callback(frameSize, handles, generation);
                             }
                         });
    m_frameTextureConnection = QObject::connect(m_link, &WallpaperHostLink::frameTexture, m_link,
                                                [this](qint32 index, qint32 generation)
                                                {
                                                    const FrameTextureCallback callback =
                                                        m_frameTextureCallback;
                                                    if (callback)
                                                    {
                                                        callback(index, generation);
                                                    }
                                                });
    m_frameReadyConnection = QObject::connect(m_link, &WallpaperHostLink::frameReady, m_link,
                                              [this](quint64)
                                              {
                                                  // 只做「叫醒」：真正的取帧由回调方调用
                                                  // takeFrame() 完成。宿主可能在 dock 忙于
                                                  // 绘制时连发多条事件，这里不去重 —— takeFrame()
                                                  // 本身只返回比上次更新的帧，
                                                  // 重复唤醒的代价就是一次空检查。
                                                  // 回调按值拷出来再调：回调方可能在回调里销毁本播放器（取帧时判定失败要回退到
                                                  // 静态壁纸），此时成员 m_frameReadyCallback
                                                  // 已被析构，不能再碰
                                                  const FrameReadyCallback callback =
                                                      m_frameReadyCallback;
                                                  if (callback)
                                                  {
                                                      callback();
                                                  }
                                              });
    m_errorConnection = QObject::connect(
        m_link, &WallpaperHostLink::hostError, m_link,
        [this](const QString& code, const QString& message, bool fatal)
        {
            qCWarning(lcRemotePlayer).noquote() << "wallpaper host error" << code << message;
            if (fatal)
            {
                markFailed(QStringLiteral("%1：%2").arg(code, message));
            }
        });
    m_requestConnection = QObject::connect(
        m_link, &WallpaperHostLink::requestFailed, m_link,
        [this](const QString& method, const QString& code, const QString& message)
        {
            const bool essential = method == wallpaperMethodName(WallpaperMethod::Open) ||
                                   method == wallpaperMethodName(WallpaperMethod::UpdateSpec);
            // 传输层失败（not_ready / io / timeout / disconnected）由监督者重启处理，
            // 重启后 ready 会重发 open；这里用 ipc 层的命名常量，避免两端各抄一份字面量
            const bool transport = code == ipc::errorNotReady() ||
                                   code == ipc::errorDisconnected() ||
                                   code == ipc::errorTimeout() || code == ipc::errorIo();
            if (essential && !transport)
            {
                markFailed(QStringLiteral("%1 被拒绝：%2 %3").arg(method, code, message));
                return;
            }
            qCDebug(lcRemotePlayer).noquote() << "request failed" << method << code << message;
        });
}

}  // namespace my_dock::wallpaper
