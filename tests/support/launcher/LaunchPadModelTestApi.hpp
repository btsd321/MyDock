/**
 * @file   LaunchPadModelTestApi.hpp
 * @brief  `launcher::LaunchPadModel` 的测试入口。
 *
 * @details
 * 模型把扫描根目录、条目列表与启动计数都藏在私有成员里：用例要在临时目录里构造可预期的
 * 扫描结果、要直接注入条目跳过文件系统、还要断言「常用优先」的计数。这些入口收在这里，
 * `LaunchPadModel.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联（测试目标用该宏重编 launcher
 *       实现，不能再混链不带宏的静态库）。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "LaunchPadModelTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "launcher/LaunchPadModel.hpp"

namespace my_dock::launcher
{
/**
 * @brief 模型的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct LaunchPadModelTestApi
{
    /**
     * @brief 注入索引扫描根目录，替代系统默认位置。
     * @param model 目标模型。
     * @param programRoots 开始菜单根目录列表（递归扫描）。
     * @param desktopRoots 桌面根目录列表（只扫当前层）。
     * @param pathDirs PATH 目录列表（只扫当前层的 *.exe）。
     * @note 注入后 rebuildIndex() 不再读取真实开始菜单与 PATH。
     */
    static void setScanRoots(LaunchPadModel& model, const QStringList& programRoots,
                             const QStringList& desktopRoots, const QStringList& pathDirs)
    {
        model.m_scanRoots.programs = programRoots;
        model.m_scanRoots.desktops = desktopRoots;
        model.m_scanRoots.pathDirs = pathDirs;
        model.m_scanRoots.injected = true;
    }

    /**
     * @brief 直接替换索引条目，跳过文件系统扫描。
     * @param model 目标模型。
     * @param entries 新条目列表。
     * @note 与重建索引后的状态一致：清空名称匹配键缓存并按常用优先排序。
     */
    static void setEntries(LaunchPadModel& model, const QList<LaunchEntry>& entries)
    {
        model.m_entries = entries;
        model.m_matcher.clearCache();
        model.sortEntriesByPopularity();
    }

    /**
     * @brief 查询某个条目累计启动次数。
     * @param model 目标模型。
     * @param id 条目稳定标识。
     * @return 启动次数；从未记录过时返回 0。
     */
    static qint32 launchCount(const LaunchPadModel& model, const QString& id)
    {
        return model.m_launchCounts.value(id, 0);
    }
};
}  // namespace my_dock::launcher
