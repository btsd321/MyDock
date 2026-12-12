/**
 * @file   WallpaperHostSession.cpp
 * @brief  壁纸辅助进程会话的实现：请求解码与校验、转交工作线程、事件转发。
 *
 * @details
 * 方法分发：
 * - `wallpaper.open`：解码 descriptor / spec / surface，核对帧尺寸后转交
 * `FrameProducer::openSource()`；
 * - `wallpaper.updateSpec`：解码 spec / surface，核对后转交 `applySpec()`；
 * - `wallpaper.pause` / `resume`：转交 `setPaused()`；
 * - `wallpaper.close`：转交 `closeSource()`；
 * - 其他方法回 `unknown_method`（连接层只会把 dock → 宿主方向的方法交过来）。
 * 未打开来源时收到 `updateSpec` / `pause` / `resume` 回成功（没有可调整的对象，不当作错误）。
 */
#include <QJsonValue>
#include <QLoggingCategory>
#include <QMetaObject>
#include <utility>
#include <variant>
#include <vector>

#include "wallpaper/client/WallpaperIpc.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaperhost/FrameProducer.hpp"
// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

#include "wallpaperhost/WallpaperHostSession.hpp"

namespace my_dock::wallpaperhost
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcWallpaperSession, "mydock.wallpaper.host")

/// 工作线程退出的等待上限（毫秒）：解码中的一帧通常远小于此值。
constexpr qint32 kThreadStopTimeoutMs = 3000;

/**
 * @brief 生成失败响应。
 * @param code 线上错误码。
 * @param message 说明。
 * @return 响应。
 */
ipc::Reply failure(const QString& code, const QString& message)
{
    ipc::Reply reply;
    reply.ok = false;
    reply.code = code;
    reply.message = message;
    return reply;
}

/**
 * @brief 生成成功响应。
 * @param result 结果。
 * @return 响应。
 */
ipc::Reply success(const QJsonValue& result = QJsonValue())
{
    ipc::Reply reply;
    reply.ok = true;
    reply.result = result;
    return reply;
}

/**
 * @brief 解码参数里的 spec 与 surface，并核对帧尺寸。
 * @param params 请求参数。
 * @param spec 成功时写入。
 * @param surface 成功时写入。
 * @param error 失败原因。
 * @return 两者都合法且 `surface.frameSize == backdropFrameSize(spec)` 返回 true。
 */
bool decodeSpecAndSurface(const QJsonObject& params, wallpaper::PlaybackSpec* spec,
                          wallpaper::SurfaceInfo* surface, QString* error)
{
    const QJsonValue specValue = params.value(wallpaper::kParamSpec);
    const QJsonValue surfaceValue = params.value(wallpaper::kParamSurface);
    if (!specValue.isObject() || !surfaceValue.isObject())
    {
        *error = QStringLiteral("缺少 spec 或 surface");
        return false;
    }
    if (!wallpaper::decodePlaybackSpec(specValue.toObject(), spec, error) ||
        !wallpaper::decodeSurfaceInfo(surfaceValue.toObject(), surface, error))
    {
        return false;
    }
    const QSize expected = wallpaper::backdropFrameSize(*spec);
    if (expected.isEmpty() || expected != surface->frameSize)
    {
        *error = QStringLiteral("共享内存尺寸与播放参数不一致");
        return false;
    }
    return true;
}
}  // namespace

WallpaperHostSession::WallpaperHostSession(const QString& cacheDir, QObject* parent)
    : QObject(parent)
{
    m_thread.setObjectName(QStringLiteral("wallpaper-producer"));
    m_producer = new FrameProducer(cacheDir);
    m_producer->moveToThread(&m_thread);
    // 出帧器属于工作线程：线程事件循环结束时在该线程里删除
    connect(&m_thread, &QThread::finished, m_producer, &QObject::deleteLater);
    connect(m_producer, &FrameProducer::firstFrame, this,
            &WallpaperHostSession::onProducerFirstFrame, Qt::QueuedConnection);
    connect(m_producer, &FrameProducer::framePublished, this,
            &WallpaperHostSession::onProducerFramePublished, Qt::QueuedConnection);
    connect(
        m_producer, &FrameProducer::frameTexture, this,
        [this](qint32 index, qint32 generation)
        {
            if (m_connection == nullptr)
            {
                return;
            }
            m_connection->sendEvent(
                wallpaper::wallpaperMethodName(wallpaper::WallpaperMethod::FrameTexture),
                wallpaper::wallpaperFrameTexturePayload(index, generation));
        },
        Qt::QueuedConnection);
    connect(m_producer, &FrameProducer::textureRingReady, this,
            &WallpaperHostSession::onTextureRingReady, Qt::QueuedConnection);
    connect(m_producer, &FrameProducer::failed, this, &WallpaperHostSession::onProducerFailed,
            Qt::QueuedConnection);
    m_thread.start();
}

WallpaperHostSession::~WallpaperHostSession()
{
    // 连接的生命周期长于会话：先摘掉捕获 this 的回调，避免之后回调进已销毁的会话
    if (m_connection != nullptr)
    {
        m_connection->setRequestHandler({});
        m_connection->setShutdownHandler({});
    }
    shutdown();
    m_thread.quit();
    if (!m_thread.wait(kThreadStopTimeoutMs))
    {
        // 线程还在跑时销毁 QThread 是 Qt 的致命错误：先终止再等，避免整个进程 abort
        qCWarning(lcWallpaperSession) << "producer thread did not stop in time";
        m_thread.terminate();
        m_thread.wait();
    }
}

void WallpaperHostSession::attach(ipc::ChildConnection* connection)
{
    m_connection = connection;
    m_connection->setRequestHandler(
        [this](const QString& method, const QJsonObject& params)
        {
            return handleRequest(method, params);
        });
    m_connection->setShutdownHandler(
        [this]()
        {
            shutdown();
        });
}

ipc::Reply WallpaperHostSession::handleRequest(const QString& method, const QJsonObject& params)
{
    wallpaper::WallpaperMethod parsed = wallpaper::WallpaperMethod::Close;
    if (!wallpaper::wallpaperMethodFromName(method, &parsed))
    {
        return failure(ipc::errorUnknownMethod(), QStringLiteral("不认识的方法：%1").arg(method));
    }
    switch (parsed)
    {
        case wallpaper::WallpaperMethod::Open:
            return handleOpen(params);
        case wallpaper::WallpaperMethod::UpdateSpec:
            return handleUpdateSpec(params);
        case wallpaper::WallpaperMethod::Pause:
        case wallpaper::WallpaperMethod::Resume:
        {
            const bool paused = parsed == wallpaper::WallpaperMethod::Pause;
            QMetaObject::invokeMethod(
                m_producer,
                [producer = m_producer, paused]()
                {
                    producer->setPaused(paused);
                },
                Qt::QueuedConnection);
            return success();
        }
        case wallpaper::WallpaperMethod::Close:
            m_opened = false;
            QMetaObject::invokeMethod(
                m_producer,
                [producer = m_producer]()
                {
                    producer->closeSource();
                },
                Qt::QueuedConnection);
            return success();
        case wallpaper::WallpaperMethod::FirstFrame:
        case wallpaper::WallpaperMethod::Error:
        default:
            // 事件方向的方法不会被当作请求交过来（连接层已按方向拦截）
            return failure(ipc::errorUnknownMethod(), QStringLiteral("事件方法不能作为请求"));
    }
}

ipc::Reply WallpaperHostSession::handleOpen(const QJsonObject& params)
{
    const QJsonValue descriptorValue = params.value(wallpaper::kParamDescriptor);
    if (!descriptorValue.isObject())
    {
        return failure(ipc::errorInvalidParams(), QStringLiteral("缺少 descriptor"));
    }
    wallpaper::WallpaperDescriptor descriptor;
    QString error;
    if (!wallpaper::decodeDescriptor(descriptorValue.toObject(), &descriptor, &error))
    {
        return failure(ipc::errorInvalidParams(), error);
    }
    if (wallpaper::isStaticImageSource(descriptor.source))
    {
        // 静态图片留在 dock 进程里解码，宿主不接
        return failure(wallpaper::wallpaperErrorCodeKey(wallpaper::WallpaperErrorCode::Unsupported),
                       QStringLiteral("宿主不处理静态图片"));
    }
    wallpaper::PlaybackSpec spec;
    wallpaper::SurfaceInfo surface;
    if (!decodeSpecAndSurface(params, &spec, &surface, &error))
    {
        return failure(ipc::errorInvalidParams(), error);
    }

    m_opened = true;
    QMetaObject::invokeMethod(
        m_producer,
        [producer = m_producer, descriptor, spec, surface]()
        {
            producer->openSource(descriptor, spec, surface);
        },
        Qt::QueuedConnection);

    const bool expectAnimated = std::holds_alternative<wallpaper::VideoSource>(descriptor.source);
    QJsonObject result;
    result.insert(wallpaper::kParamAnimated, expectAnimated);
    return success(result);
}

ipc::Reply WallpaperHostSession::handleUpdateSpec(const QJsonObject& params)
{
    wallpaper::PlaybackSpec spec;
    wallpaper::SurfaceInfo surface;
    QString error;
    if (!decodeSpecAndSurface(params, &spec, &surface, &error))
    {
        return failure(ipc::errorInvalidParams(), error);
    }
    if (!m_opened)
    {
        return success();
    }
    QMetaObject::invokeMethod(
        m_producer,
        [producer = m_producer, spec, surface]()
        {
            producer->applySpec(spec, surface);
        },
        Qt::QueuedConnection);
    return success();
}

void WallpaperHostSession::shutdown()
{
    if (m_shutDown)
    {
        return;
    }
    m_shutDown = true;
    m_opened = false;
    // 阻塞到工作线程执行完关闭：退出前必须先放开共享内存与解码器
    if (m_thread.isRunning())
    {
        QMetaObject::invokeMethod(
            m_producer,
            [producer = m_producer]()
            {
                producer->closeSource();
            },
            Qt::BlockingQueuedConnection);
    }
}

void WallpaperHostSession::onProducerFailed(const QString& code, const QString& message, bool fatal)
{
    qCWarning(lcWallpaperSession).noquote()
        << "producer failed:" << code << message << (fatal ? "(fatal)" : "");
    if (fatal)
    {
        m_opened = false;
    }
    if (m_connection == nullptr)
    {
        return;
    }
    QJsonObject params;
    params.insert(wallpaper::kParamCode, code);
    params.insert(wallpaper::kParamMessage, message);
    params.insert(wallpaper::kParamFatal, fatal);
    m_connection->sendEvent(wallpaper::wallpaperMethodName(wallpaper::WallpaperMethod::Error),
                            params);
}

void WallpaperHostSession::onProducerFirstFrame(bool animated, const QString& backend)
{
    qCInfo(lcWallpaperSession).noquote()
        << "first frame published, animated" << animated << "backend" << backend;
    if (m_connection == nullptr)
    {
        return;
    }
    QJsonObject params;
    params.insert(wallpaper::kParamAnimated, animated);
    params.insert(wallpaper::kParamBackend, backend);
    m_connection->sendEvent(wallpaper::wallpaperMethodName(wallpaper::WallpaperMethod::FirstFrame),
                            params);
}

void WallpaperHostSession::onTextureRingReady(QSize frameSize, qint32 generation)
{
    if (m_connection == nullptr)
    {
        return;
    }
    // 句柄必须复制进 dock 进程：CreateSharedHandle 的原值只在本进程有效
    const qint64 parentPid = ipc::parentProcessId();
    if (parentPid <= 0)
    {
        qCWarning(lcWallpaperSession) << "texture ring ready but parent pid unknown";
        return;
    }
    const HANDLE parent = OpenProcess(PROCESS_DUP_HANDLE, FALSE, static_cast<DWORD>(parentPid));
    if (parent == nullptr)
    {
        qCWarning(lcWallpaperSession) << "OpenProcess(PROCESS_DUP_HANDLE) failed";
        return;
    }
    // 读环（句柄表 / 代号 / 尺寸）必须回到出帧线程做：create() 与 destroy() 都在那个线程执行，
    // 在本线程直接读会和环重建撞上，可能拿到半新半旧的句柄表。阻塞等待的代价只是复制几张句柄，
    // 远小于一帧解码，不会拖住 dock。
    std::vector<void*> handles;
    if (m_thread.isRunning())
    {
        QMetaObject::invokeMethod(
            m_producer,
            [producer = m_producer, parent]()
            {
                return producer->textureHandles(parent);
            },
            Qt::BlockingQueuedConnection, &handles);
    }
    CloseHandle(parent);
    QStringList encoded;
    for (void* handle : handles)
    {
        encoded.append(QString::number(reinterpret_cast<quintptr>(handle)));
    }
    if (encoded.isEmpty())
    {
        return;
    }
    QJsonObject params = wallpaper::wallpaperTextureHandlesPayload(frameSize, encoded);
    params.insert(wallpaper::kParamTextureGeneration, generation);
    m_connection->sendEvent(
        wallpaper::wallpaperMethodName(wallpaper::WallpaperMethod::TextureHandles), params);
}

void WallpaperHostSession::onProducerFramePublished(quint64 sequence)
{
    if (m_connection == nullptr)
    {
        return;
    }
    // 只带序号：像素已经在共享内存里，这条事件只负责「叫醒」dock 去取帧
    QJsonObject params;
    params.insert(wallpaper::kParamSequence, static_cast<double>(sequence));
    m_connection->sendEvent(wallpaper::wallpaperMethodName(wallpaper::WallpaperMethod::FrameReady),
                            params);
}
}  // namespace my_dock::wallpaperhost
