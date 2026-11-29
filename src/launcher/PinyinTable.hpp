/**
 * @file   PinyinTable.hpp
 * @brief  汉字拼音首字母查表接口，供启动台搜索做拼音匹配。
 *
 * @details
 * 启动台的搜索需要把「wx」这样的拉丁输入匹配到「微信」这样的中文名称，
 * 因此需要一张「汉字 → 拼音首字母」的静态表。表由 Unicode 官方 Unihan 数据
 * 离线生成（见 PinyinTable.cpp 文件头与 THIRD_PARTY_NOTICES.md），
 * 运行时只做只读二分查找，不读文件、不建索引，也没有任何动态初始化。
 *
 * @note
 * - 只提供**首字母**，不提供全拼：全拼表体积与维护成本更高，
 *   而启动台搜索的实际输入以首字母缩写为主。
 * - 表内汉字集合是 GB2312 全部汉字（一级 3755 + 二级 3008 = 6763 个），
 *   表外汉字（生僻字、异体字、扩展区汉字）不参与拼音匹配，仍可被子串匹配命中。
 * - 多音字只按 Unihan 的 kMandarin 主读音收录；需要按第二读音匹配时，
 *   用 pinyinAlternateInitialsOf() 取人工挑选的备用首字母串。
 * - 本组函数无状态、线程安全，可以在任意线程调用。
 */
#pragma once

#include <QChar>
#include <QString>

namespace my_dock::launcher
{
/**
 * @brief 查单个汉字的拼音首字母（主读音）。
 * @param ch 待查询字符。
 * @return 小写首字母（'a'~'z'）；非汉字或表未收录时返回 '\0'。
 */
char pinyinInitialOf(QChar ch);

/**
 * @brief 取出字符串中所有汉字的拼音首字母（主读音）。
 * @param text 待转换文本，可以混有拉丁字母与符号。
 * @return 只由汉字首字母组成的串（小写）；没有可转换汉字时返回空串。
 * @note 拉丁字母与标点会被跳过，因此「微信 8.0」→ "wx"。
 */
QString pinyinInitialsOf(const QString& text);

/**
 * @brief 取出字符串中所有汉字的拼音首字母，多音字按第二读音替换。
 * @param text 待转换文本，可以混有拉丁字母与符号。
 * @return 与 pinyinInitialsOf() 等长的首字母串，只把多音字换成第二读音的首字母。
 * @note 用途：解决「音乐」被 Unihan 主读音 lè 收成 "yl"、用户按 yuè 输入 "yy"
 *       匹配不上的问题。过滤时主串与备用串都会参与前缀 / 子串判定。
 *       覆盖范围见 PinyinTable.cpp 里的人工多音字表，**不是完整多音字库**。
 */
QString pinyinAlternateInitialsOf(const QString& text);
}  // namespace my_dock::launcher
