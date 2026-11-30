/**
 * @file   AppRegistryKeys.hpp
 * @brief  my_dock 在 HKCU 下的注册表键名契约：dock、MSI 安装包与卸载自定义动作三方共用。
 *
 * @details
 * 所有键都挂在 `HKCU\Software\btsd321\my_dock` 之下（厂商名与 `cmake/Package.cmake` 的
 * `CPACK_PACKAGE_VENDOR` 一致），卸载时由自定义动作整棵删除：
 * | 值名 | 类型 | 写入方 | 读取方 | 语义 |
 * |---|---|---|---|---|
 * | `InstallLocation` | REG_SZ | MSI（`cmake/wix-install-location.wxs`） | MSI 卸载 / 修复、卸载自定义动作 | 实际安装目录 |
 * | `InstallerAutoStart` | REG_DWORD | MSI（安装选项页勾选结果） | dock 首次启动 | 一次性：dock 读到后写进 `settings.autoStart` 并删除该值 |
 * | `DesktopIconsHiddenByDock` | REG_DWORD | dock（隐藏桌面图标时写 1） | dock 退出 / 启动、卸载自定义动作 | 只有这个标记在时才由 my_dock 恢复桌面图标 |
 * 子键 `Components` 由 CPack 生成的组件 keypath 使用，不属于本契约。
 *
 * @note
 * - 本头**刻意不依赖 Qt**：卸载自定义动作 DLL 只链接 msi.lib 与 Win32，不能带 QtCore。
 *   这里只用 `wchar_t` 字面量常量，Qt 侧用 `QString::fromWCharArray()` 转换。
 * - wxs 文件里的同名字面量无法引用本头，改动键名时必须同步：
 *   `cmake/wix-install-location.wxs`、安装选项页的 wxs 片段与 `docs/packaging.md`。
 * - 只允许追加新值名，不得改名或复用旧值名（已安装的机器上还留着旧值）。
 */
#pragma once

namespace my_dock::core
{
/// 本应用在 HKCU 下的根子键（不含 `HKEY_CURRENT_USER\` 前缀）。
inline constexpr wchar_t kAppRegistrySubKey[] = L"Software\\btsd321\\my_dock";

/// 安装目录值名（REG_SZ）：MSI 安装时写入，卸载 / 修复时读回 `INSTALL_ROOT`。
inline constexpr wchar_t kInstallLocationValueName[] = L"InstallLocation";

/// 安装器自启动选项值名（REG_DWORD，0 / 1）：一次性值，dock 采纳后必须删除。
inline constexpr wchar_t kInstallerAutoStartValueName[] = L"InstallerAutoStart";

/// 桌面图标由 dock 隐藏的标记值名（REG_DWORD，固定写 1）：恢复显示后删除。
inline constexpr wchar_t kDesktopIconsHiddenByDockValueName[] = L"DesktopIconsHiddenByDock";

/// 开机自启动所在子键（HKCU）：与 `win::autoStartSubKey()` 同值，卸载自定义动作要用。
inline constexpr wchar_t kRunSubKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

/// 开机自启动值名：与 `win::autoStartValueName()` 同值。
inline constexpr wchar_t kRunValueName[] = L"my_dock";
}  // namespace my_dock::core
