/**
 * @file   StaticImagePlayer.cpp
 * @brief  静态图片播放器与线程安全解码函数的实现。
 *
 * @details
 * 解码先读元数据算出「铺满帧尺寸」的缩放解码尺寸，交给 `QImageReader::setScaledSize()`，
 * 大图不按原分辨率进内存；带 90 / 270 度 EXIF 旋转的图片跳过缩放解码（缩放作用在旋转前的
 * 像素网格上，按旋转后宽高算会把画面压扁），整图解码后再缩放。
 */
#include <QImageReader>
#include <QLoggingCategory>
#include <QRect>
#include <QtMath>
#include <utility>

#include <QtConcurrent/QtConcurrentRun>

#include "wallpaper/client/StaticImagePlayer.hpp"

namespace my_dock::wallpaper
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcStaticPlayer, "mydock.wallpaper.client")

/**
 * @brief 按统一配置解码图片。
 * @param path 图片路径。
 * @param scaledSize 缩放解码尺寸；为空表示整图解码。
 * @return 解码结果；失败返回空图。
 */
QImage readImage(const QString& path, const QSize& scaledSize)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    if (!scaledSize.isEmpty())
    {
        reader.setScaledSize(scaledSize);
    }
    return reader.read();
}
}  // namespace

QImage renderStaticFrame(const QString& path, const QSize& frameSize)
{
    if (path.isEmpty() || frameSize.isEmpty() ||
        qint64{frameSize.width()} * qint64{frameSize.height()} > kMaxBackdropFramePixels)
    {
        return {};
    }

    QImage decoded;
    {
        QImageReader probe(path);
        const QSize sourceSize = probe.size();
        QSize scaledSize;
        const bool quarterTurn =
            probe.transformation().testFlag(QImageIOHandler::TransformationRotate90);
        if (!quarterTurn && sourceSize.isValid() && !sourceSize.isEmpty())
        {
            const qreal scale = qMax(
                static_cast<qreal>(frameSize.width()) / static_cast<qreal>(sourceSize.width()),
                static_cast<qreal>(frameSize.height()) / static_cast<qreal>(sourceSize.height()));
            scaledSize =
                QSize(qMax<qint32>(1, qCeil(static_cast<qreal>(sourceSize.width()) * scale)),
                      qMax<qint32>(1, qCeil(static_cast<qreal>(sourceSize.height()) * scale)));
        }
        decoded = readImage(path, scaledSize);
    }
    if (decoded.isNull())
    {
        // 少数格式不支持缩放解码：退回整图解码一次
        decoded = readImage(path, QSize());
    }
    if (decoded.isNull())
    {
        return {};
    }

    const QImage scaled =
        decoded.scaled(frameSize, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const qint32 cropX = (scaled.width() - frameSize.width()) / 2;
    const qint32 cropY = (scaled.height() - frameSize.height()) / 2;
    return scaled.copy(QRect(cropX, cropY, frameSize.width(), frameSize.height()))
        .convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

StaticImagePlayer::StaticImagePlayer(QString path) : m_path(std::move(path))
{
}

// 线程池任务只持有按值拷贝的路径与尺寸，不引用本对象：析构时不必等待它结束
StaticImagePlayer::~StaticImagePlayer() = default;

bool StaticImagePlayer::start(const PlaybackSpec& spec, QString* error)
{
    const QSize frameSize = backdropFrameSize(spec);
    if (m_path.isEmpty() || frameSize.isEmpty())
    {
        if (error != nullptr)
        {
            *error = m_path.isEmpty() ? QStringLiteral("图片路径为空")
                                      : QStringLiteral("帧尺寸无效或超过上限");
        }
        return false;
    }
    if (frameSize != m_frameSize || !m_future.isValid())
    {
        schedule(frameSize);
    }
    return true;
}

void StaticImagePlayer::updateSpec(const PlaybackSpec& spec)
{
    const QSize frameSize = backdropFrameSize(spec);
    if (frameSize.isEmpty() || frameSize == m_frameSize)
    {
        return;
    }
    schedule(frameSize);
}

void StaticImagePlayer::pause()
{
}

void StaticImagePlayer::resume()
{
}

bool StaticImagePlayer::isAnimated() const
{
    return false;
}

bool StaticImagePlayer::hasFailed(QString* error) const
{
    if (m_failed && error != nullptr)
    {
        *error = QStringLiteral("图片无法解码");
    }
    return m_failed;
}

std::optional<QImage> StaticImagePlayer::takeFrame()
{
    if (!m_pending || !m_future.isFinished())
    {
        return std::nullopt;
    }
    m_pending = false;
    const QImage frame = m_future.result();
    if (frame.isNull())
    {
        m_failed = true;
        qCWarning(lcStaticPlayer) << "static wallpaper unavailable";
        return std::nullopt;
    }
    m_failed = false;
    return frame;
}

void StaticImagePlayer::schedule(const QSize& frameSize)
{
    m_frameSize = frameSize;
    m_failed = false;
    m_pending = true;
    // 旧任务不可取消也不必等待：它的结果随旧 future 一起被丢弃，不阻塞 GUI 线程
    m_future = QtConcurrent::run(&renderStaticFrame, m_path, frameSize);
}
}  // namespace my_dock::wallpaper
