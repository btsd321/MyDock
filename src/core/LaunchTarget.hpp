/**
 * @file   LaunchTarget.hpp
 * @brief  启动目标分类：把「空 / 本地绝对路径 / 网址 / 不可用」判定集中到一处。
 *
 * @details
 * 启动台的落盘校验、图标设置对话框的保存按钮、右键菜单的「在资源管理器中定位」
 * 与条目打开共用这里的分类：`analyzeLaunchTarget()` 只做词法判定（不碰文件系统），
 * 需要「这个路径现在在不在」的调用方再单独调 `launchTargetExists()`。
 * - `LocalPath`：`QFileInfo::isAbsolute()` 为真（盘符路径与 UNC 都算）。该判定是
 *   词法的，盘符写错（`X:/app/app.exe`）也属于这一类，是否可用由存在性决定；
 * - `Url`：`QUrl` 解析出长度大于 1 的 scheme（`steam:` / `mailto:` 也算）；
 * - `Unusable`：其余输入，例如相对路径与驱动器相对路径（`C:app`）；
 * - `Empty`：去空白后为空串。
 *
 * @note 盘符会被 `QUrl` 解析成单字母 scheme（`C:` → `c`），因此「scheme 长度 > 1」
 *       是网址判定不可省略的一步；用 `QUrl::fromUserInput()` 反而会把不存在的本地
 *       路径归一成 `file://`，于是打错的路径也被判成合法网址。
 * @note 分类不查文件系统：右键菜单构建与 `paintEvent` 这类路径不能有 I/O，目标在
 *       离线 UNC 共享上时 `exists()` 会阻塞 UI 线程，只有确实需要存在性的调用方
 *       （落盘校验、保存按钮）才调 `launchTargetExists()`。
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
    LocalPath,  ///< 本地绝对路径（盘符或 UNC）；是否可用另看存在性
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
};

/**
 * @brief 给启动目标分类（纯词法，不查文件系统）。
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

    if (QFileInfo(result.text).isAbsolute())
    {
        result.kind = LaunchTargetKind::LocalPath;
        return result;
    }

    const QUrl url(result.text);
    result.kind = url.isValid() && url.scheme().size() > 1 ? LaunchTargetKind::Url
                                                           : LaunchTargetKind::Unusable;
    return result;
}

/**
 * @brief 目标是不是当前存在的本地路径。
 * @param target 已分类的目标。
 * @return `LocalPath` 且路径存在返回 true；其他种类一律 false。
 * @warning 会做一次 `QFileInfo::exists()`（stat）。不要从绘制、命中测试或菜单构建
 *          这类路径调用：目标指向离线的 UNC 共享或未就绪的可移动盘时会阻塞。
 */
inline bool launchTargetExists(const LaunchTarget& target)
{
    return target.kind == LaunchTargetKind::LocalPath && QFileInfo(target.text).exists();
}
}  // namespace my_dock::core
