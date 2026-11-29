/**
 * @file   WidgetDataStorage.cpp
 * @brief  单实例数据文件的读写与防抖落盘实现（契约见头文件）。
 */
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QSaveFile>
#include <utility>

#include "core/JsonFile.hpp"
#include "core/PathText.hpp"
#include "widgets/host/JsonPayloadIO.hpp"
#include "widgets/host/WidgetDataStorage.hpp"

namespace my_dock::widgets
{
Q_LOGGING_CATEGORY(lcWidgetStore, "mydock.widgets.store")

WidgetDataStorage::WidgetDataStorage(QString filePath, qint32 debounceMs)
    : m_filePath(std::move(filePath))
{
    // 单次触发：每次 write() 重新计时，连续编辑只在最后一次之后落盘
    m_timer.setSingleShot(true);
    m_timer.setInterval(qMax<qint32>(0, debounceMs));
    // 上下文对象用 m_timer 本身：连接的生命周期与定时器一致，不需要手工 disconnect
    QObject::connect(&m_timer, &QTimer::timeout, &m_timer,
                     [this]()
                     {
                         QString error;
                         if (!flush(&error))
                         {
                             qCWarning(lcWidgetStore) << "widget data flush failed:" << error;
                         }
                     });
}

WidgetDataStorage::~WidgetDataStorage()
{
    // 兜底：正常情况下宿主卸载时会显式 flush()，这里只处理「忘了 flush」的路径
    QString error;
    if (m_dirty && !flush(&error))
    {
        qCWarning(lcWidgetStore) << "widget data lost on destroy:" << error;
    }
}

QJsonObject WidgetDataStorage::read()
{
    // 防抖窗口内磁盘还是旧内容：按「读取当前内容」的约定返回内存里的最新副本
    if (m_dirty)
    {
        return m_pending;
    }

    const core::JsonFileResult read = core::readJsonObjectFile(m_filePath, kWidgetStorageMaxBytes);
    switch (read.status)
    {
        case core::JsonFileStatus::Ok:
            break;
        case core::JsonFileStatus::Missing:
            return {};
        case core::JsonFileStatus::OpenFailed:
        case core::JsonFileStatus::ReadFailed:
            qCWarning(lcWidgetStore) << "cannot read widget data:" << m_filePath;
            return {};
        case core::JsonFileStatus::TooLarge:
            qCWarning(lcWidgetStore)
                << "widget data file exceeds limit, ignored:" << m_filePath << read.size;
            return {};
        case core::JsonFileStatus::ParseFailed:
        case core::JsonFileStatus::NotObject:
            qCWarning(lcWidgetStore) << "widget data is not valid json:" << m_filePath;
            return {};
    }
    return read.object;
}

bool WidgetDataStorage::write(const QJsonObject& data)
{
    QByteArray payload = QJsonDocument(data).toJson(QJsonDocument::Compact);
    if (payload.size() > static_cast<qsizetype>(kWidgetStorageMaxBytes))
    {
        // 拒绝而不是截断：静默丢弃内容再返回 true 会让用户的数据无声消失
        qCWarning(lcWidgetStore) << "widget data rejected, exceeds limit:" << m_filePath
                                 << payload.size() << static_cast<qint32>(kWidgetStorageMaxBytes);
        return false;
    }

    m_pending = data;
    m_payload = std::move(payload);
    m_dirty = true;
    m_timer.start();
    return true;
}

bool WidgetDataStorage::flush(QString* error)
{
    m_timer.stop();
    if (!m_dirty)
    {
        return true;
    }

    if (!writeJsonPayload(m_filePath, m_payload, error))
    {
        return false;
    }
    m_dirty = false;
    // 落盘后磁盘内容与内存副本一致：清掉副本，让后续 read() 回落到磁盘
    m_pending = QJsonObject();
    return true;
}

QString WidgetDataStorage::filePath() const
{
    return m_filePath;
}

bool WidgetDataStorage::hasPendingWrite() const
{
    return m_dirty;
}

void WidgetDataStorage::discardPendingWrite()
{
    m_timer.stop();
    m_dirty = false;
    m_pending = QJsonObject();
    m_payload.clear();
}
}  // namespace my_dock::widgets
