/**
 * @file   LaunchPadIndexScanner.hpp
 * @brief  启动台索引扫描：开始菜单 / 桌面 / PATH 的扫描策略与去重结果。
 *
 * @details
 * 从 `LaunchPadModel` 抽出来的协作者：只做「给定根目录 → 条目列表」这一件事，
 * 不持有启动计数、不排序热度、不碰设置。模型把扫描结果拿回去后自己按常用度排序。
 *
 * @note 只依赖 QtCore；快捷方式解析与「只留用户应用」过滤由调用方通过 Options 注入，
 *       数据层因此不依赖 Win32。
 */
#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

#include "launcher/LaunchPadModel.hpp"

namespace my_dock::launcher
{
/**
 * @brief 索引扫描器：开始菜单（递归）、桌面（当前层）、PATH（当前层 *.exe）。
 */
class LaunchPadIndexScanner final
{
public:
    /**
     * @brief 扫描根目录集合。
     *
     * @details 正常运行时由 `defaultRoots()` 填充；用例通过注入临时目录时把 `injected`
     *          置 true，扫描不再读取系统默认位置。
     */
    struct Roots
    {
        QStringList programs;  ///< 开始菜单根目录（递归）
        QStringList desktops;  ///< 桌面根目录（只扫当前层）
        QStringList pathDirs;  ///< PATH 目录（只扫当前层的 *.exe）
        bool injected{false};  ///< 是否由测试注入；true 时只扫给定目录
    };

    /// @brief 扫描选项。
    struct Options
    {
        std::function<QString(const QString&)> shortcutResolver;  ///< .lnk/.url 解析器；可为空
        bool filterUserApps{false};  ///< true 时过滤卸载入口与 Windows 组件
    };

    /**
     * @brief 系统默认扫描根目录。
     * @return 用户 + 公共开始菜单、用户 + 公共桌面、PATH 目录。
     */
    static Roots defaultRoots();

    /**
     * @brief 执行一遍扫描。
     * @param roots 扫描根目录。
     * @param options 解析器与过滤开关。
     * @return 去重后的条目列表（顺序为扫描顺序，未按热度排序）。
     */
    static QList<LaunchEntry> scan(const Roots& roots, const Options& options);
};
}  // namespace my_dock::launcher
