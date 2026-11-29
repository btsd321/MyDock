/**
 * @file   LaunchTarget.hpp
 * @brief  启动目标分类：一次性判定「空 / 本地绝对路径 / 网址 / 不可用」。
 *
 * @details
 * 启动目标在四处被判定过（启动台条目的落盘校验、图标设置对话框的保存按钮、
 * 右键菜单的「在资源管理器中定位」、条目图标解析），各处规则大同小异却各写一份，
 * 于是出现过「对话框不让保存、存储层其实认这条」这类死角。这里把判定收敛成一次
 * 分类 + 两个布尔标记，各处只读自己关心的那一项：
 * - `LocalPath`：`QFileInfo::isAbsolute()` 为真（盘符路径与 UNC 都算），
 *   `exists` 再单独说明它当前在不在；
 * - `Url`：`QUrl` 解析出长度大于 1 的 scheme；
 * - `Unusable`：其余输入（相对路径、打错的盘符等），调用方各自决定拒绝还是兜底。
 *
 * @note 盘符会被 `QUrl` 解析成单字母 scheme（`C:` → `c`），因此「scheme 长度 > 1」
 *       是网址判定不可省略的一步；用 `QUrl::fromUserInput()` 反而会把不存在的本地
 *       路径归一成 `file://`，于是打错的路径也被判成合法网址。
 * @note 只依赖 QtCore，不碰 Win32 与 UI：可在无 GUI 单测里直接断言分类结果。
 */
#pragma once

#include <QFileInfo>
#include <QString>
#include <QUrl>

namespace my_dock::core
{
/**
 * @brief 启动目标的种类。
 */
enum class LaunchTargetKind
{
    Empty,      ///< 去空白后为空串
    LocalPath,  ///< 本地绝对路径（盘符或 UNC）
    Url,        ///< 带合法 scheme 的网址（含 `steam:` / `mailto:` 等自定义协议）
    Unusable,   ///< 既不是绝对路径也不是网址
};

/**
 * @brief 一次分类的结果。
 */
struct LaunchTarget
{
    LaunchTargetKind kind{LaunchTargetKind::Empty};  ///< 目标种类
    QString text;                                    ///< 去首尾空白后的原文
    bool exists{false};                              ///< `LocalPath` 时路径当前是否存在
};

/**
 * @brief 给启动目标分类。
 * @param target 用户输入或配置里的原始目标文本（允许首尾空白）。
 * @return 分类结果；`text` 已去掉首尾空白，后续逻辑不要再 trim 一遍。
 */
inline LaunchTarget analyzeLaunchTarget(const QString& target)
{
    LaunchTarget result;
    result.text = target.trimmed();
    if (result.text.isEmpty())
    {
        result.kind = LaunchTargetKind::Empty;
        return result;
    }

    const QFileInfo info(result.text);
    if (info.isAbsolute())
    {
        result.kind = LaunchTargetKind::LocalPath;
        result.exists = info.exists();
        return result;
    }

    const QUrl url(result.text);
    result.kind = url.isValid() && url.scheme().size() > 1 ? LaunchTargetKind::Url
                                                           : LaunchTargetKind::Unusable;
    return result;
}
}  // namespace my_dock::core
