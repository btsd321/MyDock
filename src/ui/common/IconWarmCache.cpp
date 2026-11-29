/**
 * @file   IconWarmCache.cpp
 * @brief  图标位图预热缓存实现。
 */
#include <QtMath>

#include "ui/common/IconWarmCache.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
IconWarmCache::IconWarmCache(win::IconLoader& loader) : m_loader(loader)
{
}

void IconWarmCache::setEntryLimit(qsizetype limit)
{
    m_entryLimit = qMax<qsizetype>(0, limit);
}

QString IconWarmCache::cacheKey(const QString& target, const QString& iconPath, QRgb tint,
                                core::ItemClass itemClass, qint32 logicalSize,
                                qreal devicePixelRatio)
{
    // 染色进键：内置矢量图标按皮肤文字色染色，换肤后不能复用旧描边色的位图
    return QStringLiteral("%1|%2|%3|%4|%5|%6")
        .arg(QString::number(static_cast<qint32>(itemClass)), target, iconPath,
             QString::number(logicalSize), QString::number(qRound(devicePixelRatio * 100.0)),
             QString::number(tint));
}

QPixmap IconWarmCache::pixmap(const QString& target, const QString& iconPath,
                              core::ItemClass itemClass, qint32 logicalSize, qreal devicePixelRatio,
                              QRgb tint) const
{
    return m_pixmaps.value(
        cacheKey(target, iconPath, tint, itemClass, logicalSize, devicePixelRatio));
}

bool IconWarmCache::contains(const QString& target, const QString& iconPath,
                             core::ItemClass itemClass, qint32 logicalSize, qreal devicePixelRatio,
                             QRgb tint) const
{
    return m_pixmaps.contains(
        cacheKey(target, iconPath, tint, itemClass, logicalSize, devicePixelRatio));
}

bool IconWarmCache::warm(const QString& target, const QString& iconPath, core::ItemClass itemClass,
                         qint32 logicalSize, qreal devicePixelRatio, QRgb tint)
{
    const QString key = cacheKey(target, iconPath, tint, itemClass, logicalSize, devicePixelRatio);
    // 已缓存（含失败）直接返回：重复预热不重复解析，也不该占用上限额度
    if (m_pixmaps.contains(key))
    {
        return true;
    }
    if (m_entryLimit > 0 && m_pixmaps.size() >= m_entryLimit)
    {
        return false;
    }
    // 解析失败也写入空位图：IconLoader 只缓存成功结果，不记负缓存的话
    // 每个绘制帧都会重新走一次 shell 解析
    const QPixmap pixmap =
        m_loader.pixmap(target, iconPath, logicalSize, devicePixelRatio, itemClass, tint);
    m_pixmaps.insert(key, pixmap);
    return true;
}

bool IconWarmCache::syncDevicePixelRatio(qreal devicePixelRatio)
{
    // 与键规则用同一个档位（×100 取整）：1.001 这类抖动会落进同一档，不该触发整表清空
    const qint32 bucket = qRound(devicePixelRatio * 100.0);
    if (m_lastDprBucket > 0 && bucket != m_lastDprBucket)
    {
        clear();
        m_lastDprBucket = bucket;
        return true;
    }
    m_lastDprBucket = bucket;
    return false;
}

qsizetype IconWarmCache::invalidateClass(core::ItemClass itemClass)
{
    // 键以类型编号开头（见 cacheKey），按前缀剔除即可，不动 IconLoader 的共享缓存
    const QString prefix = QString::number(static_cast<qint32>(itemClass)) + QLatin1Char('|');
    qsizetype removed = 0;
    for (auto it = m_pixmaps.begin(); it != m_pixmaps.end();)
    {
        if (it.key().startsWith(prefix))
        {
            it = m_pixmaps.erase(it);
            ++removed;
        }
        else
        {
            ++it;
        }
    }
    return removed;
}

void IconWarmCache::clear()
{
    m_pixmaps.clear();
    // 同时清 IconLoader 的成功结果缓存：两边键都含像素比/尺寸，只清一边会留下过期位图
    m_loader.clear();
}

qsizetype IconWarmCache::retainSizeRange(qint32 minSize, qint32 maxSize)
{
    // 区间写反时不删任何条目：整表清空恰好是本次改动要避免的开销
    if (minSize > maxSize)
    {
        return 0;
    }
    // 键规则见 cacheKey：class|target|iconPath|size|dpr|tint。
    // 从尾部取（tint 最后、dpr 倒数第二、size 倒数第三）：target 可能是含分隔符的 URI
    qsizetype removed = 0;
    for (auto it = m_pixmaps.begin(); it != m_pixmaps.end();)
    {
        const QStringList parts = it.key().split(QLatin1Char('|'));
        bool ok = false;
        const qint32 size = parts.size() >= 3 ? parts.at(parts.size() - 3).toInt(&ok) : -1;
        // 键格式异常时不猜：保留条目（宁可多占一点内存，也不要误删有效位图）
        if (ok && (size < minSize || size > maxSize))
        {
            it = m_pixmaps.erase(it);
            ++removed;
        }
        else
        {
            ++it;
        }
    }
    if (removed > 0)
    {
        m_loader.clearPixmapCache();
    }
    return removed;
}

qsizetype IconWarmCache::dropFailedEntries()
{
    qsizetype dropped = 0;
    for (auto it = m_pixmaps.begin(); it != m_pixmaps.end();)
    {
        if (it.value().isNull())
        {
            it = m_pixmaps.erase(it);
            ++dropped;
        }
        else
        {
            ++it;
        }
    }
    return dropped;
}

qsizetype IconWarmCache::size() const
{
    return m_pixmaps.size();
}
}  // namespace my_dock::ui
