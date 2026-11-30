/**
 * @file   StubLaunchPadSource.hpp
 * @brief  测试用的内存数据源：把注入的条目列表当作启动台的全量索引。
 *
 * @details
 * 窗口层只认 `launcher::LaunchPadSource` 接口，因此用例可以完全不碰真实数据层
 * （不做开始菜单扫描、不写配置文件）就把条目塞进窗口。
 *
 * @note 只在定义了 `MYDOCK_TESTING` 的测试目标里编译；生产目标没有该宏。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "StubLaunchPadSource 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include <QStringList>

#include "launcher/LaunchPadModel.hpp"

namespace my_dock::ui
{
/**
 * @brief 测试用数据源：条目与设置都只存在内存里。
 */
class StubLaunchPadSource final : public launcher::LaunchPadSource
{
public:
    /**
     * @brief 替换全量条目。
     * @param entries 新条目列表。
     */
    void setEntries(const QList<launcher::LaunchEntry>& entries)
    {
        m_entries = entries;
    }

    /// @brief 全量条目（过滤词为空时）。
    QList<launcher::LaunchEntry> entries() const override
    {
        return m_entries;
    }

    /**
     * @brief 按名称做一次大小写不敏感的过滤。
     * @param query 过滤词；空白表示不过滤。
     * @return 命中名称的条目。
     */
    QList<launcher::LaunchEntry> filter(const QString& query) const override
    {
        const QString keyword = query.trimmed();
        if (keyword.isEmpty())
        {
            return m_entries;
        }
        QList<launcher::LaunchEntry> matched;
        for (const launcher::LaunchEntry& entry : m_entries)
        {
            if (entry.name.contains(keyword, Qt::CaseInsensitive))
            {
                matched.append(entry);
            }
        }
        return matched;
    }

    /// @brief 当前外观设置。
    const launcher::LaunchPadSettings& settings() const override
    {
        return m_settings;
    }

    /**
     * @brief 替换外观设置（用例改背景 / 放置区域后调用 refresh() 生效）。
     * @param settings 新设置。
     */
    void setSettings(const launcher::LaunchPadSettings& settings)
    {
        m_settings = settings;
    }

    /// @brief 记录一次启动（用例据此断言"点了哪个条目"）。
    void recordLaunch(const QString& id) override
    {
        m_launchedIds.append(id);
    }

private:
    launcher::LaunchPadSettings m_settings;  ///< 外观设置（默认图标 72、放置区域 80%）
    QList<launcher::LaunchEntry> m_entries;  ///< 注入的条目
    QStringList m_launchedIds;               ///< recordLaunch 依次记录的条目 id
};
}  // namespace my_dock::ui
