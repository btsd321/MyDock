/**
 * @file   LaunchPadQueryMatcher.cpp
 * @brief  搜索匹配实现：名称展开（分词 / 拉丁首字母 / 拼音首字母）、匹配等级与排序。
 */
#include <algorithm>

#include "launcher/LaunchPadModel.hpp"
#include "launcher/LaunchPadQueryMatcher.hpp"
#include "launcher/PinyinTable.hpp"

namespace my_dock::launcher
{
namespace
{
/**
 * @brief 把文本切成小写字母数字词。
 * @param text 待切分文本。
 * @return 按非字母数字分隔、逐词小写的列表；汉字连写算一个词。
 */
QStringList splitWords(const QString& text)
{
    QStringList words;
    QString current;
    current.reserve(text.size());
    for (const QChar ch : text)
    {
        if (ch.isLetterOrNumber())
        {
            current.append(ch.toLower());
            continue;
        }
        if (!current.isEmpty())
        {
            words.append(current);
            current.clear();
        }
    }
    if (!current.isEmpty())
    {
        words.append(current);
    }
    return words;
}
/**
 * @brief 取名称里各词的首字母（只取 ASCII 字母）。
 * @param name 条目显示名。
 * @return 小写首字母串，例如 "Visual Studio Code" → "vsc"。
 * @note 词边界包括标点、空白，以及「小写字母后跟大写字母」的驼峰边界。
 */
QString latinInitials(const QString& name)
{
    QString initials;
    bool atBoundary = true;
    bool previousLower = false;
    for (const QChar ch : name)
    {
        const bool asciiAlnum = ch.isLetterOrNumber() && ch.unicode() < 0x80;
        if (!asciiAlnum)
        {
            atBoundary = true;
            previousLower = false;
            continue;
        }
        if (atBoundary || (ch.isUpper() && previousLower))
        {
            initials.append(ch.toLower());
        }
        previousLower = ch.isLower();
        atBoundary = false;
    }
    return initials;
}
/**
 * @brief 去掉空白与标点并转小写，得到用于首字母匹配的紧凑关键词。
 * @param text 原始关键词。
 * @return 只含字母数字的小写串。
 */
QString compactKeyword(const QString& text)
{
    QString compact;
    compact.reserve(text.size());
    for (const QChar ch : text)
    {
        if (ch.isLetterOrNumber())
        {
            compact.append(ch.toLower());
        }
    }
    return compact;
}
/**
 * @brief 递归判断关键词各词能否依次命中名称里的一段词或一段词的首字母串。
 * @param queryWords 关键词按空白切分后的词列表。
 * @param queryIndex 当前处理的关键词下标。
 * @param nameWords 名称按非字母数字切分后的词列表。
 * @param nameIndex 当前可用的名称词起点。
 * @return 剩余关键词都能命中返回 true。
 * @note 每个关键词有两种命中方式，且允许跳过前面的名称词：
 *       - 是某个名称词的前缀（"code" ← Code）；
 *       - 是若干个连续名称词的首字母串（"vs" ← Visual Studio）。
 *       名称词数量很少（一般不超过 10 个），这里的回溯代价可以忽略。
 */
bool matchWordsAt(const QStringList& queryWords, qsizetype queryIndex, const QStringList& nameWords,
                  qsizetype nameIndex)
{
    if (queryIndex >= queryWords.size())
    {
        return true;
    }
    const QString& queryWord = queryWords.at(queryIndex);
    for (qsizetype start = nameIndex; start < nameWords.size(); ++start)
    {
        const QString& candidate = nameWords.at(start);
        if (candidate.isEmpty())
        {
            continue;
        }
        if (candidate.startsWith(queryWord) &&
            matchWordsAt(queryWords, queryIndex + 1, nameWords, start + 1))
        {
            return true;
        }
        // 关键词也可以是若干连续名称词的首字母串（"vs" ← Visual Studio）。
        // 这里直接比字符，不拼串：过滤路径每按键都要跑，避免 O(词数²) 次分配。
        for (qsizetype end = start; end < nameWords.size(); ++end)
        {
            const qsizetype span = end - start + 1;
            if (span > queryWord.size())
            {
                break;
            }
            const QString& word = nameWords.at(end);
            if (word.isEmpty() || word.at(0) != queryWord.at(span - 1))
            {
                break;
            }
            if (span == queryWord.size() &&
                matchWordsAt(queryWords, queryIndex + 1, nameWords, end + 1))
            {
                return true;
            }
        }
    }
    return false;
}
/**
 * @brief 判断关键词各词能否按顺序命中名称。
 * @param queryWords 关键词按空白切分后的词列表。
 * @param nameWords 名称按非字母数字切分后的词列表。
 * @return 全部关键词都能命中返回 true。
 * @note 用于 "vs code" 命中 "Visual Studio Code"：先由 "vs" 吃掉 Visual + Studio
 *       的首字母，再由 "code" 命中第三段词。
 */
bool matchesWordPrefixes(const QStringList& queryWords, const QStringList& nameWords)
{
    if (queryWords.isEmpty() || nameWords.isEmpty())
    {
        return false;
    }
    return matchWordsAt(queryWords, 0, nameWords, 0);
}

}  // namespace

bool LaunchPadQueryMatcher::lessByPopularity(const LaunchEntry& left, qint32 leftCount,
                                             const LaunchEntry& right, qint32 rightCount)
{
    if (leftCount != rightCount)
    {
        return leftCount > rightCount;
    }
    const qint32 byName = QString::compare(left.name, right.name, Qt::CaseInsensitive);
    if (byName != 0)
    {
        return byName < 0;
    }
    const qint32 byNameExact = QString::compare(left.name, right.name);
    if (byNameExact != 0)
    {
        return byNameExact < 0;
    }
    return QString::compare(left.target, right.target, Qt::CaseInsensitive) < 0;
}

void LaunchPadQueryMatcher::clearCache()
{
    m_cache.clear();
}

LaunchPadQueryMatcher::NameKeys LaunchPadQueryMatcher::nameKeysFor(const QString& name) const
{
    // 以名称为键：缓存内容完全由名称决定，因此不依赖条目 id 的非空与唯一性
    const auto it = m_cache.constFind(name);
    if (it != m_cache.constEnd())
    {
        return it.value();
    }
    NameKeys keys;
    keys.latinInitials = latinInitials(name);
    keys.pinyinInitials = pinyinInitialsOf(name);
    keys.pinyinAlternate = pinyinAlternateInitialsOf(name);
    keys.words = splitWords(name);
    m_cache.insert(name, keys);
    return keys;
}

LaunchPadQueryMatcher::MatchRank LaunchPadQueryMatcher::rankOf(const QString& name,
                                                               const QueryKeys& query,
                                                               const NameKeys& keys) const
{
    if (name.compare(query.keyword, Qt::CaseInsensitive) == 0)
    {
        return MatchRank::Exact;
    }
    if (name.startsWith(query.keyword, Qt::CaseInsensitive))
    {
        return MatchRank::Prefix;
    }
    if (!query.compact.isEmpty())
    {
        if (keys.latinInitials.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        // 主读音与多音字第二读音都参与判定：「音乐」既能被 yl 也能被 yy 命中
        if (!keys.pinyinInitials.isEmpty() && keys.pinyinInitials.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        if (!keys.pinyinAlternate.isEmpty() && keys.pinyinAlternate.startsWith(query.compact))
        {
            return MatchRank::Abbreviation;
        }
        if (!query.words.isEmpty() && matchesWordPrefixes(query.words, keys.words))
        {
            return MatchRank::Abbreviation;
        }
        if (!keys.pinyinInitials.isEmpty() && keys.pinyinInitials.contains(query.compact))
        {
            return MatchRank::Substring;
        }
        if (!keys.pinyinAlternate.isEmpty() && keys.pinyinAlternate.contains(query.compact))
        {
            return MatchRank::Substring;
        }
    }
    if (name.contains(query.keyword, Qt::CaseInsensitive))
    {
        return MatchRank::Substring;
    }
    return MatchRank::None;
}

QList<LaunchEntry> LaunchPadQueryMatcher::filter(const QList<LaunchEntry>& entries,
                                                 const QString& query,
                                                 const QHash<QString, qint32>& launchCounts) const
{
    const QString keyword = query.trimmed();
    if (keyword.isEmpty())
    {
        // 空关键词返回全部条目，顺序与 entries() 一致
        return entries;
    }

    QueryKeys queryKeys;
    queryKeys.keyword = keyword;
    queryKeys.compact = compactKeyword(keyword);
    queryKeys.words = splitWords(keyword);

    /// 候选条目：过滤后还要按等级与启动次数排序，先记下标避免复制条目。
    struct Candidate
    {
        MatchRank rank;
        qsizetype index;
    };

    QList<Candidate> candidates;
    candidates.reserve(entries.size());
    for (qsizetype index = 0; index < entries.size(); ++index)
    {
        const LaunchEntry& entry = entries.at(index);
        const MatchRank rank = rankOf(entry.name, queryKeys, nameKeysFor(entry.name));
        if (rank != MatchRank::None)
        {
            candidates.append(Candidate{rank, index});
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [&entries, &launchCounts](const Candidate& left, const Candidate& right)
              {
                  if (left.rank != right.rank)
                  {
                      return left.rank < right.rank;
                  }
                  // 同档按「启动次数降序、名称升序」，与索引排序规则保持一致
                  const LaunchEntry& leftEntry = entries.at(left.index);
                  const LaunchEntry& rightEntry = entries.at(right.index);
                  return lessByPopularity(leftEntry, launchCounts.value(leftEntry.id, 0),
                                          rightEntry, launchCounts.value(rightEntry.id, 0));
              });

    QList<LaunchEntry> result;
    result.reserve(candidates.size());
    for (const Candidate& candidate : candidates)
    {
        result.append(entries.at(candidate.index));
    }
    return result;
}
}  // namespace my_dock::launcher
