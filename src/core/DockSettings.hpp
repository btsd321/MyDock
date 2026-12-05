/**
 * @file   DockSettings.hpp
 * @brief  dock 行为开关：自动隐藏、工作区预留、开机自启动、停靠边与皮肤。
 *
 * @details
 * 设置与条目分开保存：条目决定「显示什么」，设置决定「怎么显示」。
 * 目前包含自动隐藏、工作区预留、开机自启动、停靠边，皮肤相关的
 * 皮肤标识 / 圆角覆盖 / 透明度覆盖三项，以及全局快捷键。
 *
 * @note 默认值面向首次运行：自动隐藏开启、不占用工作区、不写自启动项、停靠在底边、
 *       使用 Default 皮肤且不施加任何覆盖；快捷键取 `HotkeySettings` 各字段的默认值。
 */
#pragma once

#include <QMetaType>
#include <QString>
#include <Qt>
#include <QtGlobal>
#include <array>

namespace my_dock::core
{
/// 图标边长（逻辑像素）的合法区间：DockModel 归一化与 Dock 设置窗口共用。
constexpr qint32 kMinIconSize = 16;
constexpr qint32 kMaxIconSize = 96;
/// 相邻图标间距上限（0 表示贴在一起）。
constexpr qint32 kMaxIconSpacing = 32;
/// 主轴两端内边距上限。
constexpr qint32 kMaxMainAxisPadding = 96;
/// 悬停放大百分比上限（100% 即 2.0 倍，与 DockLayout::kMaxMagnifyScale 对齐）。
constexpr qint32 kMaxMagnifyPercent = 100;
/// 自动隐藏延迟上限（毫秒）。
constexpr qint32 kMaxHideDelayMs = 3000;
/// 软件绘制帧率下限与上限：只允许 30/60/90/120 四档，越界按最近档位收敛。
constexpr qint32 kMinRenderFps = 30;
constexpr qint32 kMaxRenderFps = 120;

/**
 * @brief 软件绘制帧率的全部合法档位，顺序即设置窗口下拉顺序。
 * @return 四个档位的只读数组（30 / 60 / 90 / 120）。
 * @note 各处的档位表只认这一份：模型吸附、Dock 定时器与启动台定时器都从这里取，
 *       增删档位只需改这里。
 */
inline const std::array<qint32, 4>& renderFpsLevels()
{
    static const std::array<qint32, 4> levels{30, 60, 90, 120};
    return levels;
}

/**
 * @brief 把任意帧率吸附到最近的合法档位。
 * @param fps 任意整数帧率，可以是手改配置里的越界值（含极值）。
 * @return 30 / 60 / 90 / 120 之一；与两档等距时取较低档（45 → 30、75 → 60）。
 * @note 距离用 qint64 计算：`INT_MIN` 这类值在 qint32 里做减法会溢出。
 */
inline qint32 snapRenderFps(qint32 fps)
{
    const std::array<qint32, 4>& levels = renderFpsLevels();
    qint32 best = levels.front();
    qint64 bestDiff = -1;
    for (const qint32 candidate : levels)
    {
        const qint64 diff = qAbs(static_cast<qint64>(candidate) - static_cast<qint64>(fps));
        if (bestDiff < 0 || diff < bestDiff)
        {
            best = candidate;
            bestDiff = diff;
        }
    }
    return best;
}
/// 列表菜单一次最多显示的图标数：下限 1、上限 20（超出后滚动查看）。
constexpr qint32 kMinFolderMenuVisibleItems = 1;
constexpr qint32 kMaxFolderMenuVisibleItems = 20;
/**
 * @brief 全局快捷键设置。
 *
 * @details
 * 七个动作各存一条 `QKeySequence::PortableText` 文本（如 `Alt+D`），空串表示禁用。
 * 由 dock 用 `RegisterHotKey` 注册并处理，不经过小部件宿主：宿主没运行时
 * Alt+W 只提示「小部件宿主未运行」（契约见 [docs/widget-host.md] §9）。
 *
 * @note
 * - 默认键位只保留与功能一一对应的绑定：隐藏 dock 已有 Alt+D，不再绑定重复的 Alt+H。
 * - 落盘与读取必须用 `QKeySequence::PortableText`，避免换语言或换键盘布局后失效；
 *   无法解析的文本按禁用处理（由 DockModel 的归一化负责）。
 * - Alt+D 在浏览器与资源管理器里是「定位地址栏」，全局注册后会抢走这些程序的按键，
 *   用户可改键或清空。
 */
struct HotkeySettings
{
    QString toggleDock{QStringLiteral("Alt+D")};          ///< 显示/隐藏 dock
    QString launchPad{QStringLiteral("Alt+Q")};           ///< 打开启动台
    QString toggleWidgets{QStringLiteral("Alt+W")};       ///< 显示/隐藏全部小部件
    QString toggleDesktopIcons{QStringLiteral("Alt+I")};  ///< 显示/隐藏桌面图标
    QString powerMenu;                                    ///< 弹出电源菜单，默认不设
    QString systemSettings;                               ///< 打开 Windows 设置，默认不设
    QString openSettings{QStringLiteral("Alt+T")};        ///< 打开 Dock 设置窗口（第 7 个动作）

    /**
     * @brief 逐字段比较两份快捷键设置。
     * @param other 另一份设置。
     * @return 七个动作的文本全部相同返回 true。
     * @note C++17 没有默认比较运算符，七个字段手写一遍；空串（禁用）也是有效取值。
     *       调用方用它判断「设置窗口关闭后要不要重新注册全局热键」。
     */
    bool operator==(const HotkeySettings& other) const noexcept
    {
        return toggleDock == other.toggleDock && launchPad == other.launchPad &&
               toggleWidgets == other.toggleWidgets &&
               toggleDesktopIcons == other.toggleDesktopIcons && powerMenu == other.powerMenu &&
               systemSettings == other.systemSettings && openSettings == other.openSettings;
    }

    /**
     * @brief 逐字段比较两份快捷键设置。
     * @param other 另一份设置。
     * @return 任一动作的文本不同返回 true。
     */
    bool operator!=(const HotkeySettings& other) const noexcept
    {
        return !(*this == other);
    }
};

/**
 * @brief dock 运行时行为开关。
 */
struct DockSettings
{
    bool autoHide{true};          ///< 鼠标离开后自动滑出隐藏
    bool reserveWorkArea{false};  ///< 通过 AppBar 预留屏幕工作区（仅非自动隐藏模式生效）
    /// 用户意图：是否随 Windows 登录启动（只对当前用户生效）。程序启动与打开设置窗口前
    /// 用 win::applyAutoStart() 把本值对账到 HKCU 的 Run 项；任务管理器记录的禁用状态
    /// 由系统单独保存，本值不反映它
    bool autoStart{false};
    /// 上次 Alt+I 选择的桌面图标状态：true 表示 dock 运行期间隐藏桌面图标。退出 / 注销时
    /// 仍会恢复图标（不把空桌面留给用户），但该值保留，下次启动再隐藏；只有再次 Alt+I
    /// 显示，或用户在 dock 运行期间从资源管理器手动显示（退出时检测到已可见），才清除。
    bool desktopIconsHidden{false};
    Qt::Edge edge{Qt::BottomEdge};            ///< dock 停靠的屏幕边
    QString skin{QStringLiteral("default")};  ///< 当前皮肤标识，空串按 "default" 处理
    qint32 cornerRadius{-1};                  ///< 圆角覆盖（0–48），-1 表示跟随皮肤
    qint32 opacity{-1};                       ///< 透明度覆盖（0–100），-1 表示跟随皮肤
    qint32 iconSize{48};                      ///< 图标边长（16–96），与皮肤无关的用户偏好
    qint32 iconSpacing{-1};                   ///< 相邻图标间距（0–32），-1 表示跟随皮肤
    qint32 mainAxisPadding{-1};               ///< 主轴两端内边距（0–96），-1 表示跟随皮肤
    /// 悬停放大上限（0–100%），0 表示不放大。默认 60%
    qint32 magnifyPercent{60};
    qint32 hideDelayMs{450};  ///< 鼠标离开到开始隐藏的延迟（0–3000ms）
    /// 软件绘制帧率（30/60/90/120）；同一帧率同时用于 dock 与启动台动画
    qint32 renderFps{60};
    bool showRunDot{true};        ///< 是否绘制运行指示点
    bool showHoverPreview{true};  ///< 悬停时是否显示窗口预览条
    bool hideItemNames{false};    ///< 是否隐藏图标名提示
    /// 列表菜单一次最多显示的图标数（1–20，默认 5）；超出后滚轮滚动
    qint32 folderMenuVisibleItems{5};
    HotkeySettings hotkeys;  ///< 7 个全局快捷键
};
}  // namespace my_dock::core

// 信号 / QVariant 需要元类型：DockSettingsDialog::settingsEdited 按值传递整份设置
Q_DECLARE_METATYPE(my_dock::core::DockSettings)
