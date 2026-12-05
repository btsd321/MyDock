/**
 * @file   RunningMatch.hpp
 * @brief  运行指示的纯逻辑：进程路径归一化、可切换窗口判定与条目匹配规则。
 *
 * @details
 * 运行指示只给已固定的 App 条目画点，不把未固定的运行中应用临时加到 dock 上。判定分两步：
 * 1. 枚举「用户能在 Alt+Tab 里切换到的」顶层窗口，取其进程映像路径；
 * 2. 把条目目标（.lnk 已解析为 exe）与这些路径比对。
 *
 * 匹配规则：
 * - 默认按完整路径比较（大小写不敏感、分隔符统一）；
 * - 目标位于 %SystemRoot% 下时额外按文件名比较：Win11 的 notepad.exe / mspaint.exe
 *   只是启动桩，真正的进程在 WindowsApps 目录下，完整路径永远对不上。
 *   其他目录不做文件名兜底，避免不同软件的同名 exe 误亮。
 *
 * @note 本文件不依赖 Win32，窗口属性由 win 层采集后填入 WindowTraits。
 */
#pragma once

#include <QSet>
#include <QString>
#include <QStringList>

namespace my_dock::core
{
/**
 * @brief 判定「是否可切换窗口」所需的窗口属性，由 win 层采集。
 */
struct WindowTraits
{
    bool visible{false};     ///< IsWindowVisible
    bool cloaked{false};     ///< DWM 隐藏（其他虚拟桌面、挂起的 UWP 窗口等）
    bool toolWindow{false};  ///< WS_EX_TOOLWINDOW
    bool appWindow{false};   ///< WS_EX_APPWINDOW：强制出现在任务栏
    bool noActivate{false};  ///< WS_EX_NOACTIVATE
    bool hasOwner{false};    ///< 有所有者窗口（对话框、浮动面板）
    bool hasTitle{false};    ///< 标题非空
    QString className;       ///< 窗口类名
};

/**
 * @brief 把进程或目标路径转成比较用的键。
 * @param path 本地路径，可为原生分隔符或带 \\?\ 前缀。
 * @return 统一为正斜杠、去掉冗余段并大小写折叠后的路径；输入为空时返回空串。
 */
QString processPathKey(const QString& path);

/**
 * @brief 取路径键的文件名部分。
 * @param pathKey processPathKey 的结果。
 * @return 折叠后的文件名，如 "notepad.exe"。
 */
QString processNameKey(const QString& pathKey);

/**
 * @brief 桌面外壳窗口的窗口类名（桌面与任务栏）。
 * @return 类名列表；比较时大小写敏感，与 `GetClassName` 的返回值一致。
 * @note 这些窗口属于 explorer.exe 并铺满屏幕，既不该计入运行指示，也不是「全屏应用」；
 *       win 层的前台全屏判定与运行指示共用这一份表，避免两处各抄一遍。
 */
const QStringList& shellWindowClasses();

/**
 * @brief 判断窗口是否属于「用户可切换的应用窗口」（近似 Alt+Tab 列表）。
 * @param traits 窗口属性。
 * @return 应计入运行指示返回 true。
 * @note 桌面（Progman / WorkerW）与任务栏窗口属于 explorer.exe，必须排除，
 *       否则「资源管理器」条目会永远显示为运行中。
 */
bool isSwitchableWindow(const WindowTraits& traits);

/**
 * @brief 判断条目目标是否正在运行。
 * @param targetKey 条目目标的路径键（.lnk 已解析）；为空表示无法判定。
 * @param runningPathKeys 当前可切换窗口所属进程的路径键集合。
 * @param runningNameKeys 同上进程的文件名键集合。
 * @param systemRootKey %SystemRoot% 的路径键；为空时不做文件名兜底。
 * @return 运行中返回 true。
 */
bool isTargetRunning(const QString& targetKey, const QSet<QString>& runningPathKeys,
                     const QSet<QString>& runningNameKeys, const QString& systemRootKey);
}  // namespace my_dock::core
