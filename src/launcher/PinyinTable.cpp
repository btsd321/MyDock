/**
 * @file   PinyinTable.cpp
 * @brief  汉字拼音首字母静态表：启动台搜索的拼音匹配数据来源。
 *
 * @details
 * 表内容由 Unicode 官方 Unihan 数据库的 kMandarin 字段离线生成，覆盖
 * GB2312 全部汉字（6763 字，一级 3755 + 二级 3008，覆盖日常应用名称里的绝大多数汉字）。
 * 每个汉字只保留**拼音首字母**（如「微」→ w、「信」→ x），因此这张表
 * 只有 6763 组 (码位, 首字母)，几乎不占体积，也没有任何动态初始化。
 *
 * 生成方式（一次性离线操作，不进入构建流程）：
 * 1. 下载 https://www.unicode.org/Public/UCD/latest/ucd/Unihan.zip；
 * 2. 从 Unihan_Readings.txt 里取每个码位的 kMandarin 主读音，去掉声调；
 * 3. 用 GB2312 编码展开全部汉字的码位集合（一级 0xB0A1–0xD7F9 + 二级 0xD8A1–0xF7FE）；
 * 4. 两者求交后按码位升序排列，写成下面的两个 std::array。
 *
 * @note
 * - 表按码位升序排列，运行时用 std::lower_bound 做二分查找，单字 O(log n)。
 * - 只做首字母、不做全拼：「weixin」这类全拼输入不参与拼音匹配，
 *   但子串匹配与拉丁首字母缩写仍然可用。
 * - 表外汉字（生僻字、异体字、扩展区汉字）不参与拼音匹配，不影响子串匹配。
 * - Unihan 的 kMandarin 只给主读音，多音字（如「乐」lè/yuè）因此只收一个首字母；
 *   文件末尾另有一张**人工维护**的备用读音表，供 pinyinAlternateInitialsOf() 使用。
 *
 * @warning 不要手工修改 kPinyinHanzi / kPinyinInitials 的内容；数据来源与许可登记见
 *          THIRD_PARTY_NOTICES.md（Unicode Character Database (Unihan) — Unicode License v3）。
 *          重新生成主表时必须保留文件末尾的人工多音字表。
 */
#include <algorithm>
#include <array>
#include <cstddef>

#include "launcher/PinyinTable.hpp"

namespace my_dock::launcher
{
namespace
{
/// GB2312 汉字总数（一级 3755 + 二级 3008）；主表应完整覆盖，长度不变量由 static_assert 钉死。
constexpr qsizetype kGb2312HanziCount = 6763;
/// 表中的汉字码位，按码位升序排列，与 kPinyinInitials 下标一一对应。
// 代码位表与首字母表都在 PinyinTableData.inc 里：数据由 scripts/gen-pinyin-table.ps1 生成，
// CI 会重新生成并比对，避免「表是人手改的、生成脚本却再也复现不出来」。
#include "launcher/PinyinTableData.inc"
/**
 * @brief 编译期检查主表长度与覆盖面。
 *
 * @details 两张主表用 CTAD 推导长度，因此「初始化列表少了几行」会让 size() 变小，
 *          在这里直接编译失败，而不是让码位与首字母静默错位。
 */
static_assert(kPinyinHanzi.size() == kPinyinInitials.size(), "码位表与首字母表长度必须一致");
static_assert(kPinyinHanzi.size() == static_cast<std::size_t>(kGb2312HanziCount),
              "主表必须覆盖全部 GB2312 汉字");

/**
 * @brief 编译期检查码位表按码位严格升序（二分查找的前提）。
 * @param table 待检查的码位表。
 * @return 严格升序返回 true。
 */
template <std::size_t N>
constexpr bool isStrictlyAscendingCodePoints(const std::array<char16_t, N>& table)
{
    for (std::size_t index = 1; index < N; ++index)
    {
        if (table.at(index) <= table.at(index - 1))
        {
            return false;
        }
    }
    return true;
}

/// 主表同样必须严格升序：查表用 std::lower_bound，乱序会让部分汉字静默查不到
static_assert(isStrictlyAscendingCodePoints(kPinyinHanzi),
              "码位表必须按码位严格升序且不重复（拼音查表用二分查找）");

/**
 * @brief 人工挑选的多音字备用读音表项。
 */
struct AlternateInitial
{
    char16_t codePoint;  ///< 汉字码位
    char initial;        ///< 第二读音的拼音首字母（小写）
};

/**
 * @brief 人工挑选的常见多音字「第二读音首字母」表，按码位严格升序。
 *
 * @details
 * Unihan 的 kMandarin 只给主读音，多音字的另一个读音就被丢掉了，例如「音乐」的
 * 「乐」被收成 lè（l），用户按 yuè 输入 yy 就匹配不上。这张表为常见多音字补上
 * 第二读音的首字母，pinyinAlternateInitialsOf() 用它生成「替换后」的首字母串，
 * 过滤时与主串一起参与前缀 / 子串判定。
 *
 * 挑选依据：
 * 1. 只收**两个读音首字母不同**的字。像「应 yīng/yìng」「相 xiāng/xiàng」
 *    「载 zài/zǎi」「曲 qū/qǔ」「少 shǎo/shào」「数 shù/shǔ」「与 yǔ/yù」这类
 *    两个读音同首字母的字，对「首字母匹配」没有任何增益，故不收。
 * 2. 优先收软件名、设置项里高频出现的字（乐/行/长/重/调/校/卡/参/降/藏/率/系…），
 *    例如「网易云音乐」「银行」「校准」「参数」「降级」。
 * 3. 每种读音的取舍依据现代汉语常用读音（kMandarin 主读音 + 人工确认的第二读音）。
 *
 * @note 这张表**不是完整多音字库**（现代汉语常见多音字约 700 个），只覆盖上面
 *       挑选出的 25 个字；表外多音字仍按主读音匹配，可能漏掉第二读音的输入。
 */
constexpr std::array kAlternateInitials = {
    AlternateInitial{0x4E50, 'y'},  // 乐 lè / yuè
    AlternateInitial{0x4F1A, 'k'},  // 会 huì / kuài（会计）
    AlternateInitial{0x4F20, 'z'},  // 传 chuán / zhuàn（传记）
    AlternateInitial{0x4FBF, 'p'},  // 便 biàn / pián（便宜）
    AlternateInitial{0x5355, 's'},  // 单 dān / shàn（单县）
    AlternateInitial{0x5361, 'q'},  // 卡 kǎ / qiǎ（关卡）
    AlternateInitial{0x53C2, 's'},  // 参 cān / shēn（人参）
    AlternateInitial{0x5947, 'j'},  // 奇 qí / jī（奇数）
    AlternateInitial{0x5C5E, 'z'},  // 属 shǔ / zhǔ（属望）
    AlternateInitial{0x5F39, 't'},  // 弹 dàn（Unihan 主读音）/ tán（弹琴）
    AlternateInitial{0x6076, 'w'},  // 恶 è / wù（厌恶）
    AlternateInitial{0x6298, 's'},  // 折 zhé / shé（折本）
    AlternateInitial{0x66DD, 'b'},  // 曝 pù（Unihan 主读音）/ bào（曝光）
    AlternateInitial{0x66FE, 'z'},  // 曾 céng / zēng（姓曾）
    AlternateInitial{0x671D, 'z'},  // 朝 cháo / zhāo（朝阳）
    AlternateInitial{0x6821, 'j'},  // 校 xiào / jiào（校准）
    AlternateInitial{0x7387, 's'},  // 率 lǜ / shuài（概率）
    AlternateInitial{0x79D8, 'b'},  // 秘 mì / bì（秘鲁）
    AlternateInitial{0x7CFB, 'j'},  // 系 xì / jì（系鞋带）
    AlternateInitial{0x85CF, 'z'},  // 藏 cáng / zàng（西藏）
    AlternateInitial{0x884C, 'h'},  // 行 xíng / háng（银行）
    AlternateInitial{0x8C03, 't'},  // 调 diào（Unihan 主读音）/ tiáo（调节）
    AlternateInitial{0x91CD, 'c'},  // 重 zhòng / chóng（重新）
    AlternateInitial{0x957F, 'c'},  // 长 zhǎng（Unihan 主读音）/ cháng（长江）
    AlternateInitial{0x964D, 'x'},  // 降 jiàng / xiáng（投降）
};

/**
 * @brief 编译期检查备用表按码位严格升序（二分查找的前提）。
 * @param table 待检查的表。
 * @return 严格升序返回 true。
 */
template <std::size_t N>
constexpr bool isStrictlyAscending(const std::array<AlternateInitial, N>& table)
{
    for (std::size_t index = 1; index < N; ++index)
    {
        if (table.at(index).codePoint <= table.at(index - 1).codePoint)
        {
            return false;
        }
    }
    return true;
}

static_assert(isStrictlyAscending(kAlternateInitials), "多音字备用表必须按码位严格升序且不重复");

/**
 * @brief 查汉字的第二读音首字母。
 * @param ch 待查询字符。
 * @return 小写首字母；非多音字或表未收录时返回 '\0'。
 */
char alternateInitialOf(QChar ch)
{
    const char16_t codePoint = ch.unicode();
    if (codePoint < 0x80)
    {
        return '\0';
    }
    const auto begin = kAlternateInitials.cbegin();
    const auto end = kAlternateInitials.cend();
    const auto found = std::lower_bound(begin, end, codePoint,
                                        [](const AlternateInitial& item, char16_t value)
                                        {
                                            return item.codePoint < value;
                                        });
    if (found == end || found->codePoint != codePoint)
    {
        return '\0';
    }
    return found->initial;
}
}  // namespace

char pinyinInitialOf(QChar ch)
{
    const char16_t codePoint = ch.unicode();
    if (codePoint < 0x80)
    {
        // 拉丁字母与标点不是汉字，直接返回未收录
        return '\0';
    }
    const auto begin = kPinyinHanzi.cbegin();
    const auto end = kPinyinHanzi.cend();
    const auto found = std::lower_bound(begin, end, codePoint);
    if (found == end || *found != codePoint)
    {
        return '\0';
    }
    const auto index = static_cast<std::size_t>(found - begin);
    return kPinyinInitials.at(index);
}

QString pinyinInitialsOf(const QString& text)
{
    QString initials;
    initials.reserve(text.size());
    for (const QChar ch : text)
    {
        const char initial = pinyinInitialOf(ch);
        if (initial != '\0')
        {
            initials.append(QLatin1Char(initial));
        }
    }
    return initials;
}

QString pinyinAlternateInitialsOf(const QString& text)
{
    QString initials;
    initials.reserve(text.size());
    for (const QChar ch : text)
    {
        const char primary = pinyinInitialOf(ch);
        if (primary == '\0')
        {
            // 主表未收录的字符两个串都跳过，保证与主串等长、逐字对齐
            continue;
        }
        const char alternate = alternateInitialOf(ch);
        initials.append(QLatin1Char(alternate != '\0' ? alternate : primary));
    }
    return initials;
}
}  // namespace my_dock::launcher
