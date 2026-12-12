/**
 * @file   IconWarmCache.hpp
 * @brief  图标位图预热缓存：两个窗口共用的「键规则 + DPR 失效 + 负缓存 + 上限」。
 *
 * @details
 * DockWindow 与 LaunchPadWindow 各自实现过一遍同样的东西：按「条目 × 尺寸 × 像素比」
 * 拼键、像素比变化时清缓存、解析失败时用空位图占位。这里把三件事收成一处：
 * - **键规则**：见 `IconCacheKey`（目标 + 自定义图标 + 语义类型 + 尺寸 + 像素比 ×100 +
 *   描边色）。键是 POD，绘制路径每次查询只拷贝两个 `QString` 引用，不拼字符串；
 * - **DPR 失效**：`syncDevicePixelRatio()` 在像素比档位变化时同时清本缓存与 IconLoader 的位图缓存；
 * - **负缓存**：解析失败写入空位图，绘制侧因此不会每帧重试 shell 解析；
 * - **上限**：`setEntryLimit()` 给分批预热一个硬上界，达到后由调用方自行清空重建。
 *
 * @note 本类不做线程同步：只在 GUI 线程使用（预热由定时器分批驱动）。
 * @note 分隔线没有图标，调用方按 `ItemClassTraits::paintsAsDivider` 跳过预热。
 */
#pragma once

#include <qglobal.h>

#include <QHash>
#include <QPixmap>
#include <QString>
#include <cstddef>

#include "core/DockItem.hpp"

namespace my_dock::win
{
class IconLoader;
}

namespace my_dock::ui
{
/**
 * @brief 图标位图缓存的键（POD）。
 *
 * @details
 * 六个字段都参与相等判断：同一个条目在不同尺寸、像素比与描边色下是不同位图。
 * 键刻意不拼成字符串——绘制路径每帧都要为每个条目查一次，格式化 6 个字段会让
 * 每个条目每帧都分配若干临时字符串。
 * 图标与回收站的空 / 满状态无关（回收站图标已统一为固定玻璃砖），因此键里不含状态帧。
 */
struct IconCacheKey
{
    QString target;                                   ///< 启动目标：本地路径或 URI
    QString iconPath;                                 ///< 自定义图标路径，可为空
    core::ItemClass itemClass{core::ItemClass::App};  ///< 语义类型，决定是否取专属图标
    qint32 logicalSize{0};                            ///< 图标边长（逻辑像素）
    qint32 dprHundred{100};                           ///< 设备像素比 ×100 取整
    QRgb tint{0};                                     ///< 内置矢量图标的描边色

    /**
     * @brief 判断两个键是否相同。
     * @param other 另一个键。
     * @return 六个字段都相等时返回 true。
     */
    bool operator==(const IconCacheKey& other) const;
};

/**
 * @brief IconCacheKey 的哈希函数。
 * @param key 缓存键。
 * @param seed 上层混入的种子。
 * @return 组合后的哈希值。
 * @note `QString` 的哈希首次计算后由 Qt 缓存在字符串内部，重复查询不重复扫描；
 *       整数是内建类型、没有关联命名空间，ADL 找不到全局命名空间里的 `qHash`，
 *       因此这几个字段显式写成 `::qHash`。
 */
inline size_t qHash(const IconCacheKey& key, size_t seed = 0)
{
    size_t result = qHash(key.target, seed);
    result = qHash(key.iconPath, result);
    result = ::qHash(static_cast<quint32>(key.itemClass), result);
    result = ::qHash(static_cast<quint32>(key.logicalSize), result);
    result = ::qHash(static_cast<quint32>(key.dprHundred), result);
    return ::qHash(static_cast<quint32>(key.tint), result);
}

/**
 * @brief 图标位图预热缓存，见文件头说明。
 */
class IconWarmCache
{
public:
    /**
     * @brief 构造缓存。
     * @param loader 实际的图标解析器，本类不拥有它。
     */
    explicit IconWarmCache(win::IconLoader& loader);

    /**
     * @brief 设置缓存条目上限（0 表示不限制）。
     * @param limit 最大条目数。
     * @note 只用于「分批预热」场景：达到上限后 `warm()` 直接返回 false，
     *       由调用方决定清空重建，避免缓存随条目增多无限增长。
     */
    void setEntryLimit(qsizetype limit);

    /**
     * @brief 获取已缓存的位图。
     * @param target 启动目标。
     * @param iconPath 自定义图标路径。
     * @param itemClass 语义类型。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 设备像素比。
     * @return 缓存的位图；未缓存返回空位图（已缓存失败也是空位图，用 contains 区分）。
     */
    QPixmap pixmap(const QString& target, const QString& iconPath, core::ItemClass itemClass,
                   qint32 logicalSize, qreal devicePixelRatio, QRgb tint = 0) const;

    /**
     * @brief 是否已有该键的结果（成功或失败）。
     */
    bool contains(const QString& target, const QString& iconPath, core::ItemClass itemClass,
                  qint32 logicalSize, qreal devicePixelRatio, QRgb tint = 0) const;

    /**
     * @brief 解析并缓存一个条目（失败也缓存空位图）。
     * @return 写入成功返回 true；达到条目上限时返回 false 且不解析。
     */
    bool warm(const QString& target, const QString& iconPath, core::ItemClass itemClass,
              qint32 logicalSize, qreal devicePixelRatio, QRgb tint = 0);

    /**
     * @brief 像素比变化时清空本缓存与 IconLoader 的位图缓存。
     * @param devicePixelRatio 当前像素比。
     * @return 发生了失效返回 true（调用方据此重新预热）。
     */
    bool syncDevicePixelRatio(qreal devicePixelRatio);

    /**
     * @brief 清空全部缓存内容（条目上限与像素比档位保留）。
     * @note 同时调用 `IconLoader::clear()`，会一并失效共享 loader 的 QIcon 与位图缓存。
     */
    void clear();

    /**
     * @brief 只保留给定尺寸区间的位图条目（区间外的连同 loader 位图一起失效）。
     * @param minSize 保留的最小逻辑尺寸。
     * @param maxSize 保留的最大逻辑尺寸。
     * @return 被移除的条目数。
     * @note 图标大小改变时新旧区间几乎重叠，整表清空会让每个档位重新光栅化；
     *       这里按尺寸裁剪，只丢掉真正不再需要的档位。
     */
    qsizetype retainSizeRange(qint32 minSize, qint32 maxSize);

    /**
     * @brief 剔除解析失败的条目（空位图），给它们一次重试机会。
     * @return 剔除的条目数。
     * @note 由调用方在「重新显示 / 过滤重建 / 换页」时触发，重试频率不会退化成
     *       每个绘制帧都打一次 shell 解析。
     */
    qsizetype dropFailedEntries();

    /**
     * @brief 当前缓存条目数。
     */
    qsizetype size() const;

private:
    /**
     * @brief 把查询参数组装成缓存键。
     * @param target 启动目标。
     * @param iconPath 自定义图标路径，可为空。
     * @param itemClass 语义类型。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 设备像素比，按百分之一取整进键，与 IconLoader 的档位一致。
     * @param tint 内置矢量图标的描边色。
     * @return 缓存键；只做字段赋值，不拼接字符串。
     */
    static IconCacheKey makeKey(const QString& target, const QString& iconPath,
                                core::ItemClass itemClass, qint32 logicalSize,
                                qreal devicePixelRatio, QRgb tint);

    win::IconLoader& m_loader;               ///< 图标解析器（不拥有）
    QHash<IconCacheKey, QPixmap> m_pixmaps;  ///< 键 → 位图（空位图表示解析失败）
    qint32 m_lastDprBucket{0};               ///< 上一次预热使用的像素比档位（×100 取整）
    qsizetype m_entryLimit{0};               ///< 条目上限，0 表示不限制
};
}  // namespace my_dock::ui
