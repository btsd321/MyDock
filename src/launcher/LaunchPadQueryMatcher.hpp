/**
 * @file   LaunchPadQueryMatcher.hpp
 * @brief  启动台搜索匹配：关键词的三种形态（原文 / 紧凑串 / 分词）与名称匹配等级。
 *
 * @details
 * 从 `LaunchPadModel` 抽出来的协作者：只做「条目列表 + 关键词 → 排好序的命中列表」，
 * 匹配等级（完全相等 / 前缀 / 首字母缩写 / 子串）与同档内的「常用优先」规则都在这里，
 * 模型只负责持有条目与启动计数。
 *
 * @note 名称键（分词 / 拉丁首字母 / 拼音首字母）按名称缓存；缓存随索引重建清空。
 */
#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace my_dock::launcher
{
struct LaunchEntry;  ///< 条目类型（定义在 LaunchPadModel.hpp，避免头文件循环）
/**
 * @brief 关键词匹配器：过滤 + 相关度排序。
 */
class LaunchPadQueryMatcher final
{
public:
    /**
     * @brief 「常用优先」比较：启动次数降序，其次名称不区分大小写升序。
     * @param left 左条目。
     * @param leftCount 左条目的启动次数。
     * @param right 右条目。
     * @param rightCount 右条目的启动次数。
     * @return left 排在 right 之前返回 true。
     * @note 名称完全相同时再按 target 比较，保证排序是全序、结果稳定。
     */
    static bool lessByPopularity(const LaunchEntry& left, qint32 leftCount,
                                 const LaunchEntry& right, qint32 rightCount);

    /**
     * @brief 按关键词过滤并按相关度排序。
     * @param entries 全量条目。
     * @param query 关键词；空串或只含空白时返回全部条目（顺序与输入一致）。
     * @param launchCounts id → 启动次数，用于同档排序。
     * @return 过滤后的条目副本。
     */
    QList<LaunchEntry> filter(const QList<LaunchEntry>& entries, const QString& query,
                              const QHash<QString, qint32>& launchCounts) const;

    /// @brief 清空名称键缓存（索引重建后调用）。
    void clearCache();

private:
    /// @brief 过滤结果的匹配等级，数值越小越相关（排序时按升序）。
    enum class MatchRank : qint32
    {
        None = -1,         ///< 不匹配
        Substring = 3,     ///< 子串命中
        Abbreviation = 2,  ///< 拉丁首字母缩写 / 词首字母 / 拼音首字母命中
        Prefix = 1,        ///< 名称前缀命中
        Exact = 0,         ///< 名称完全相等
    };

    /// @brief 一次过滤请求的预计算键。
    struct QueryKeys
    {
        QString keyword;    ///< 去空白后的原文
        QString compact;    ///< 去掉分隔符的紧凑串（用于首字母缩写）
        QStringList words;  ///< 分词结果
    };

    /// @brief 名称的三种展开形式。
    struct NameKeys
    {
        QStringList words;        ///< 名称分词
        QString latinInitials;    ///< 拉丁首字母缩写
        QString pinyinInitials;   ///< 拼音首字母（主读音）
        QString pinyinAlternate;  ///< 拼音首字母（多音字第二读音）
    };

    /// @brief 取名称键（带缓存）。
    NameKeys nameKeysFor(const QString& name) const;

    /// @brief 计算名称相对查询键的匹配等级。
    MatchRank rankOf(const QString& name, const QueryKeys& query, const NameKeys& keys) const;

    mutable QHash<QString, NameKeys> m_cache;  ///< 名称 → 展开键的缓存（const filter 也会填充）
};
}  // namespace my_dock::launcher
