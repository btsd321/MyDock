/**
 * @file   IconWarmCache.cpp
 * @brief  图标位图预热缓存实现。
 */
#include <QtMath>

#include "ui/common/IconWarmCache.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
bool IconCacheKey::operator==(const IconCacheKey& other) const
{
    return itemClass == other.itemClass && logicalSize == other.logicalSize &&
           dprHundred == other.dprHundred && tint == other.tint && target == other.target &&
           iconPath == other.iconPath;
}

IconWarmCache::IconWarmCache(win::IconLoader& loader) : m_loader(loader)
{
}

void IconWarmCache::setEntryLimit(qsizetype limit)
{
    m_entryLimit = qMax<qsizetype>(0, limit);
}

IconCacheKey IconWarmCache::makeKey(const QString& target, const QString& iconPath,
                                    core::ItemClass itemClass, qint32 logicalSize,
                                    qreal devicePixelRatio, QRgb tint)
{
    IconCacheKey key;
    // 只赋值不拼串：绘制路径每帧为每个条目查一次，字符串格式化会带来临时分配。
    // 染色进键：内置矢量图标按皮肤文字色染色，换肤后不能复用旧描边色的位图
    key.target = target;
    key.iconPath = iconPath;
    key.itemClass = itemClass;
    key.logicalSize = logicalSize;
    // 像素比按百分之一取整，与 syncDevicePixelRatio 的档位一致
    key.dprHundred = qRound(devicePixelRatio * 100.0);
    key.tint = tint;
    return key;
}

QPixmap IconWarmCache::pixmap(const QString& target, const QString& iconPath,
                              core::ItemClass itemClass, qint32 logicalSize, qreal devicePixelRatio,
                              QRgb tint) const
{
    return m_pixmaps.value(
        makeKey(target, iconPath, itemClass, logicalSize, devicePixelRatio, tint));
}

bool IconWarmCache::contains(const QString& target, const QString& iconPath,
                             core::ItemClass itemClass, qint32 logicalSize, qreal devicePixelRatio,
                             QRgb tint) const
{
    return m_pixmaps.contains(
        makeKey(target, iconPath, itemClass, logicalSize, devicePixelRatio, tint));
}

bool IconWarmCache::warm(const QString& target, const QString& iconPath, core::ItemClass itemClass,
                         qint32 logicalSize, qreal devicePixelRatio, QRgb tint)
{
    const IconCacheKey key =
        makeKey(target, iconPath, itemClass, logicalSize, devicePixelRatio, tint);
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
    // 键里直接带尺寸：键是 POD，不需要再从字符串里解析
    qsizetype removed = 0;
    for (auto it = m_pixmaps.begin(); it != m_pixmaps.end();)
    {
        const qint32 size = it.key().logicalSize;
        if (size < minSize || size > maxSize)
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
