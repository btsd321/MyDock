/**
 * @file   UninstallLogic.hpp
 * @brief  卸载自定义动作的纯逻辑：路径规范化、Run 命令行归属判断、数据目录校验与
 *         立即阶段与清理动作（commit 阶段）之间的参数编解码。
 *
 * @details
 * 这些函数不访问注册表与文件系统，只做字符串判断，供 `UninstallActions.cpp` 调用，
 * 也由 `tests/auto/installer/unit/tst_uninstalllogic.cpp` 直接编译测试。
 *
 * @note
 * - 本模块编进 MSI 的自定义动作 DLL，运行在 msiexec 进程里，**不能链接 Qt**：
 *   接口用 `std::wstring` / `std::wstring_view` 与 `bool`，这是 cpp-typle.md「Qt 优先」
 *   规则的既定例外，只限 `src/installer/`。
 * - 路径比较不区分大小写（`CompareStringOrdinal` 忽略大小写），与 NTFS 默认语义一致；
 *   不解析符号链接、不访问磁盘，`.` / `..` 段直接视为不可信路径。
 */
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace my_dock::installer
{
/**
 * @brief 立即阶段交给 commit 阶段清理动作的卸载参数（经 CustomActionData 传递）。
 */
struct CleanupRequest
{
    bool removeUserData{false};  ///< 用户在询问框里选了「是」：删除 dock 的用户数据目录
    std::wstring installDir;     ///< 本次卸载的安装目录（INSTALL_ROOT）
};

/**
 * @brief 规范化路径文本：`/` 换成 `\`，去掉 `\\?\` 前缀与末尾多余的 `\`。
 * @param path 任意路径文本。
 * @return 规范化后的路径；盘符根目录保留结尾反斜杠（`C:\`）。
 * @note 只做文本处理，不解析 `.` / `..`，不访问磁盘。
 */
std::wstring normalizePath(std::wstring_view path);

/**
 * @brief 两段路径文本是否相同（先规范化，再不区分大小写比较）。
 * @param left 第一段路径。
 * @param right 第二段路径。
 * @return 规范化后相同返回 true；任一为空返回 false。
 */
bool samePath(std::wstring_view left, std::wstring_view right);

/**
 * @brief 判断路径是否是可信的绝对本地路径。
 * @param path 待判断路径。
 * @return `X:\...` 或 UNC `\\server\share\...` 形式、且不含 `.` / `..` 段、不含通配符与
 *         引号等非法字符时返回 true。
 */
bool isTrustedAbsolutePath(std::wstring_view path);

/**
 * @brief 判断路径是否是盘符根目录或 UNC 共享根。
 * @param path 待判断路径。
 * @return `C:\`、`C:`、`\\server\share` 这类根路径返回 true。
 */
bool isRootPath(std::wstring_view path);

/**
 * @brief 从 Run 值的命令行里取出可执行文件路径。
 * @param command 注册表里的命令行，例如 `"C:\x\my_dock.exe" --flag`。
 * @return 带引号时取引号内的部分；不带引号时整串以 `.exe` 结尾则取整串，否则取第一个
 *         空白之前的部分。命令行为空返回空串。
 */
std::wstring executableFromCommand(std::wstring_view command);

/**
 * @brief 判断 Run 值的命令行是否指向本安装目录下的 `my_dock.exe`。
 * @param command 注册表里的命令行。
 * @param installDir 本次卸载的安装目录。
 * @return 可执行文件路径与 `<installDir>\my_dock.exe` 相同（不区分大小写、去引号）返回
 *         true；安装目录不可信或命令行为空返回 false。
 * @note 返回 false 时调用方必须保留 Run 值：它可能属于便携版或另一份安装。
 */
bool commandTargetsInstallDir(std::wstring_view command, std::wstring_view installDir);

/**
 * @brief 由 `%LOCALAPPDATA%` 推出 dock 的用户数据目录。
 * @param localAppData `SHGetKnownFolderPath(FOLDERID_LocalAppData)` 的结果。
 * @return `<localAppData>\my_dock\my_dock`；`localAppData` 不可信或是根目录时返回空串。
 * @note 目录名来自 Qt 的 `QStandardPaths::AppConfigLocation`（组织名与应用名都是
 *       `my_dock`），dock.json、启动台与小部件数据都在这里，便携版也共用这份数据。
 */
std::wstring userDataDirectory(std::wstring_view localAppData);

/**
 * @brief 候选路径是否恰好是用户数据目录（对任意候选路径的独立校验）。
 * @param candidate 候选路径，例如来自外部输入的路径。
 * @param localAppData `%LOCALAPPDATA%`。
 * @return 规范化后与 `userDataDirectory(localAppData)` 相同返回 true；期望值为空或候选不
 *         可信时为 false。
 * @note 卸载流程不调用它：`removeUserData()` 的候选路径就是 `userDataDirectory()` 的返回值，
 *       再比较一次必然为真，所以在那里改成只校验「推导结果非空」；本函数留作对独立来源候选
 *       路径的校验，由单测覆盖。
 */
bool isUserDataDirectory(std::wstring_view candidate, std::wstring_view localAppData);

/**
 * @brief 判断安装目录在卸载末尾能否尝试删除（只删空目录）。
 * @param installDir 安装目录。
 * @param localAppData `%LOCALAPPDATA%`，用来排除它本身。
 * @return 可信绝对路径、不是根目录、也不等于 `%LOCALAPPDATA%` 时返回 true。
 */
bool isRemovableInstallDirectory(std::wstring_view installDir, std::wstring_view localAppData);

/**
 * @brief 取注册表子键的父键路径。
 * @param subKey 例如 `Software\btsd321\my_dock`。
 * @return `Software\btsd321`；没有父键时返回空串。
 */
std::wstring parentKeyPath(std::wstring_view subKey);

/**
 * @brief 把卸载参数编码成 CustomActionData 文本。
 * @param request 卸载参数。
 * @return `<0|1>|<安装目录>`；`|` 不是合法路径字符，不会与目录内容混淆。
 */
std::wstring encodeCleanupRequest(const CleanupRequest& request);

/**
 * @brief 解析 CustomActionData 文本。
 * @param data `encodeCleanupRequest()` 的结果。
 * @return 格式正确返回参数；首字符不是 `0` / `1` 或缺少分隔符时返回空。
 */
std::optional<CleanupRequest> decodeCleanupRequest(std::wstring_view data);
}  // namespace my_dock::installer
