/**
 * @file   AppRegistryKeys.hpp
 * @brief  my_dock 在 HKCU 下的注册表键名契约：dock、MSI 安装包与卸载自定义动作三方共用。
 *
 * @details
 * 键分两处，改动前先看清是谁在读写：
 * - `HKCU\Software\btsd321\my_dock`（厂商名与 `cmake/Package.cmake` 的
 *   `CPACK_PACKAGE_VENDOR` 一致）下的三个值，卸载自定义动作用 `RegDeleteTreeW` 整棵删除：
 *   - `InstallLocation`（REG_SZ）：MSI 安装时写入（`cmake/wix-install-location.wxs` 的
 *     `RegistryValue`），卸载 / 修复时由同一 wxs 的 `RegistrySearch` 读回并赋给 `INSTALL_ROOT`；
 *     本头的 `kInstallLocationValueName` 只是与 wxs 同步的值名，编译进二进制的代码没有消费者
 *     （卸载自定义动作读的是 MSI 属性 `INSTALL_ROOT`，不读这个注册表值）；
 *   - `InstallerAutoStart`（REG_DWORD）：MSI 按安装选项页的勾选结果写入
 *     （`cmake/wix-installer-options.wxs.in`），dock 首次启动由 `win::adoptInstallerAutoStart()`
 *     读走；一次性值，dock 采纳后写进 `settings.autoStart` 并删除；
 *   - `DesktopIconsHiddenByDock`（REG_DWORD）：dock 隐藏桌面图标时写 1、恢复显示后删除。
 *     dock 实际读写的是带 `-<会话号>` 后缀的值名（按登录会话隔离，见该常量的注释），
 *     不带后缀的这一个由 dock 同步维护，卸载自定义动作按它恢复桌面图标。
 * - `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`（`kRunSubKey`）下的 `my_dock`
 *   （`kRunValueName`）：开机自启动项，不在上面那棵子键里，所以不会被整棵删除——卸载自定义动作
 *   只在命令指向本安装目录时单独删它（`UninstallActions.cpp` 的 `removeOwnRunValue()`）。
 *
 * 子键 `Components` 由 CPack 生成的组件 keypath 使用，不属于本契约。
 *
 * @note
 * - 本头**刻意不依赖 Qt**：卸载自定义动作 DLL 只链接 msi.lib 与 Win32，不能带 QtCore。
 *   这里只用 `wchar_t` 字面量常量，Qt 侧用 `QString::fromWCharArray()` 转换。
 * - wxs 文件里的同名字面量无法引用本头，改动键名时必须同步：
 *   `cmake/wix-install-location.wxs`、安装选项页的 wxs 片段与 `docs/packaging.md`。
 * - `kRunSubKey` / `kRunValueName` 与 `src/win/system/AutoStart.cpp` 的
 *   `win::autoStartSubKey()` / `win::autoStartValueName()` 是两份独立字面量，没有编译期关联
 *   （`win::AutoStart` 不引用本头）：改 Run 键位置或值名时两处都要改，否则 dock 写的自启动项
 *   与卸载删掉的不是同一项。
 * - 只允许追加新值名，不得改名或复用旧值名（已安装的机器上还留着旧值）。
 */
#pragma once

namespace my_dock::core
{
/// 本应用在 HKCU 下的根子键（不含 `HKEY_CURRENT_USER\` 前缀）：下面三个值都在它里面，
/// 卸载自定义动作整棵删除这个子键。
inline constexpr wchar_t kAppRegistrySubKey[] = L"Software\\btsd321\\my_dock";

/// 安装目录值名（REG_SZ）：MSI 的 wxs 写入，也由 wxs 的 `RegistrySearch` 读回后赋给
/// `INSTALL_ROOT`。
/// @note 当前没有 C++ 消费者：卸载自定义动作读的是 MSI 属性 `INSTALL_ROOT`。这里保留这个值名
///       只作为与 wxs / `docs/packaging.md` 同步的文档。
inline constexpr wchar_t kInstallLocationValueName[] = L"InstallLocation";

/// 安装器自启动选项值名（REG_DWORD，0 / 1）：唯一消费者是 `win::adoptInstallerAutoStart()`；
/// 一次性值，dock 采纳后必须删除。
inline constexpr wchar_t kInstallerAutoStartValueName[] = L"InstallerAutoStart";

/// 桌面图标由 dock 隐藏的标记值名（REG_DWORD，固定写 1）：恢复显示后删除。
/// @note dock 按登录会话隔离，实际读写的是「本值名 + `-<会话号>`」（会话号取
///       `ProcessIdToSessionId(GetCurrentProcessId())`，见 `ui::sessionScopedDesktopIconsOps()`），
///       这样同用户的另一个会话不会清掉本会话的标记。不带后缀的这个值由 dock 同步维护，
///       卸载自定义动作按它恢复桌面图标，所以恢复时两个值一起删。
inline constexpr wchar_t kDesktopIconsHiddenByDockValueName[] = L"DesktopIconsHiddenByDock";

/// 开机自启动所在子键（HKCU）：唯一 C++ 消费者是卸载自定义动作（删 Run 值）。
/// @note 与 `win::autoStartSubKey()` 是两份独立字面量，改键位置时两处都要改。
inline constexpr wchar_t kRunSubKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

/// 开机自启动值名：唯一 C++ 消费者同样是卸载自定义动作（`win::AutoStart` 用自己的字面量）。
inline constexpr wchar_t kRunValueName[] = L"my_dock";
}  // namespace my_dock::core
