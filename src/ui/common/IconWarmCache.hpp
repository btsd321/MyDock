/**
 * @file   IconWarmCache.hpp
 * @brief  图标位图预热缓存：两个窗口共用的「键规则 + DPR 失效 + 负缓存 + 上限」。
 *
 * @details
 * DockWindow 与 LaunchPadWindow 各自实现过一遍同样的东西：按「条目 × 尺寸 × 像素比」
 * 拼键、像素比变化时清缓存、解析失败时用空位图占位。这里把三件事收成一处：
 * - **键规则**：`class|target|iconPath|size|dpr(×100)|tint`。注意它**不含**回收站空/满帧：
 *   回收站换帧后调用方必须用 `invalidateClass(ItemClass::Recycle)` 失效该类型条目，
 *   否则会贴到旧帧（`IconLoader` 的键含帧状态，所以重新预热会拿到新帧）；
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

#include "core/DockItem.hpp"

namespace my_dock::win
{
class IconLoader;
}

namespace my_dock::ui
{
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
     *       只想失效某一类型（例如回收站换帧）时用 `invalidateClass()`。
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
     * @brief 失效某一类型的所有缓存条目（不动 IconLoader 的缓存）。
     * @param itemClass 要失效的类型。
     * @return 被移除的条目数。
     * @note 键以类型编号开头，这里按前缀匹配；用于回收站换帧等「只有部分条目过期」的场景，
     *       避免整表清空导致所有条目重新走 shell 解析。
     */
    qsizetype invalidateClass(core::ItemClass itemClass);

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
     * @brief 生成缓存键。
     * @note 像素比按百分之一取整，与 IconLoader 的档位一致；一次性多参数替换，
     *       避免路径里的 `%1` 之类字面量被链式 arg 误替换。
     */
    static QString cacheKey(const QString& target, const QString& iconPath, QRgb tint,
                            core::ItemClass itemClass, qint32 logicalSize, qreal devicePixelRatio);

    win::IconLoader& m_loader;          ///< 图标解析器（不拥有）
    QHash<QString, QPixmap> m_pixmaps;  ///< 键 → 位图（空位图表示解析失败）
    qint32 m_lastDprBucket{0};          ///< 上一次预热使用的像素比档位（×100 取整）
    qsizetype m_entryLimit{0};          ///< 条目上限，0 表示不限制
};
}  // namespace my_dock::ui
