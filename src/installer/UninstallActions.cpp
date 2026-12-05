/**
 * @file   UninstallActions.cpp
 * @brief  MSI 卸载自定义动作：询问是否删除用户数据，并清理自启动项、桌面图标状态、
 *         注册表子树、用户数据目录与空安装目录。
 *
 * @details
 * 两个导出函数，都只在真正卸载时运行（`REMOVE~="ALL" AND NOT UPGRADINGPRODUCTCODE`，
 * 条件写在 `cmake/wix-installer-options.wxs.in`）：
 * - `MyDockUninstallPrompt`（立即阶段）：`UILevel >= 3` 时用 `MsiProcessMessage` 弹「是 /
 *   否」询问框，默认「否」；静默卸载一律保留数据。结果与 `INSTALL_ROOT` 编码后写进与
 *   清理动作同名的属性，Windows Installer 把它作为清理动作的 `CustomActionData`。
 * - `MyDockUninstallCleanup`（commit 阶段，以当前用户身份运行）：
 *   1. Run 值 `my_dock` 指向本安装目录下的 `my_dock.exe` 时才删除；
 *   2. `DesktopIconsHiddenByDock` 标记存在时恢复桌面图标显示；
 *   3. 删除整个 `HKCU\Software\btsd321\my_dock` 子树，父键为空时一并删除；
 *   4. 用户选了「是」才删除 `%LOCALAPPDATA%\my_dock\my_dock`（严格校验路径，不跟随重解析点）；
 *   5. 安装目录与 `%LOCALAPPDATA%\my_dock` 为空时删除。
 *
 * 清理动作是 commit 自定义动作：MSI 要求它在序列里排在 `InstallInitialize` 之后、
 * `InstallFinalize` 之前（ICE77），Windows Installer 却只在 `InstallFinalize` 成功、事务
 * 提交之后才执行它。因此用户在进度页取消或后续动作失败触发回滚时，这些删除一条都不会
 * 发生，不会出现「程序文件回滚回来、配置与 Run 值已经没了」。代价是关闭回滚
 * （`DISABLEROLLBACK`）时 commit 动作不执行，清理整体跳过、只留残留，见
 * docs/packaging.md「已知限制」。
 *
 * commit 动作执行时 `RemoveFolders` 已经跑完：MSI 自己的文件与注册表值（含 `Components`
 * 子键里的组件 keypath）都已删掉，组件登记信息在 Windows Installer 自己的存储里，删子树
 * 不影响它。
 *
 * @note
 * - 所有失败只写 MSI 日志（`INSTALLMESSAGE_INFO`），函数一律返回 `ERROR_SUCCESS`：
 *   清理失败只会留下残留，不能让卸载回滚。
 * - 本文件不链接 Qt（运行在 msiexec 的自定义动作进程里，安装目录里的 Qt DLL 此时可能已被删除），
 *   字符串用 `std::wstring`，属于 `src/installer/` 的既定例外；CRT 静态链接，见 CMakeLists.txt。
 */
#include "core/AppRegistryKeys.hpp"
#include "installer/UninstallLogic.hpp"

// clang-format off
// 系统头文件必须按依赖顺序引入
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <msi.h>
#include <msiquery.h>
#include <objbase.h>
#include <exdisp.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>
// clang-format on

#include <cwchar>
#include <optional>
#include <string>

namespace
{
using my_dock::installer::CleanupRequest;

/// 清理动作的 Id：立即阶段把 CustomActionData 写进同名属性。
constexpr wchar_t kCleanupActionId[] = L"MyDockUninstallCleanup";

/// 询问框文案：默认按钮是「否」，静默卸载不会弹出。
constexpr wchar_t kRemoveDataQuestion[] =
    L"是否同时删除 my_dock 的用户数据（dock 配置、启动台、小部件数据；便携版也共用这份数据）？";

/// `UILevel` 达到这个值（基本界面）才弹询问框；2 是静默卸载。
constexpr int kMinimumPromptUiLevel = 3;

/// `SID_STopLevelBrowser`：桌面 `IServiceProvider` 上顶层浏览器的服务 ID（与 DesktopIcons.cpp
/// 同值）。
constexpr GUID kTopLevelBrowserServiceId = {
    0x4C96BE40, 0x915C, 0x11CF, {0x99, 0xD3, 0x00, 0xAA, 0x00, 0x4A, 0xE8, 0x37}};

/// `%LOCALAPPDATA%` 下 dock 的组织目录（用户数据目录的父目录）。
constexpr wchar_t kOrganizationDirectory[] = L"my_dock";

/**
 * @brief 写一行 MSI 日志。
 * @param install 安装会话句柄。
 * @param text 日志文本。
 * @note 文本放在字段 1、模板写 `[1]`：路径里的方括号不会被当成属性引用展开。
 */
void logInfo(MSIHANDLE install, const std::wstring& text)
{
    PMSIHANDLE record = ::MsiCreateRecord(1);
    if (record == 0)
    {
        return;
    }
    const std::wstring line = L"my_dock uninstall: " + text;
    ::MsiRecordSetStringW(record, 0, L"[1]");
    ::MsiRecordSetStringW(record, 1, line.c_str());
    ::MsiProcessMessage(install, INSTALLMESSAGE_INFO, record);
    // PMSIHANDLE 只是 MSIHANDLE 的 typedef（不是自动关闭的智能句柄），必须自己关
    ::MsiCloseHandle(record);
}

/**
 * @brief 把 Win32 错误码拼成日志文本。
 * @param action 失败的动作。
 * @param code 错误码（`LSTATUS` / `GetLastError()` / `HRESULT`）。
 * @return 形如 `delete Run value failed (code 5)` 的文本。
 */
std::wstring failure(const std::wstring& action, long code)
{
    return action + L" failed (code " + std::to_wstring(code) + L")";
}

/**
 * @brief 读取一个 MSI 属性。
 * @param install 安装会话句柄。
 * @param name 属性名。
 * @return 属性值；读取失败或不存在返回空串。
 */
std::wstring getProperty(MSIHANDLE install, const wchar_t* name)
{
    // 先用零长度缓冲区探测：值为空时直接成功，非空时返回 ERROR_MORE_DATA 并给出长度
    DWORD length = 0;
    wchar_t probe[1] = {L'\0'};
    UINT status = ::MsiGetPropertyW(install, name, probe, &length);
    if (status != ERROR_MORE_DATA)
    {
        return std::wstring();
    }
    // 返回的长度不含结尾 NUL，缓冲区要多留一个
    std::wstring value(static_cast<std::wstring::size_type>(length) + 1, L'\0');
    DWORD capacity = length + 1;
    status = ::MsiGetPropertyW(install, name, value.data(), &capacity);
    if (status != ERROR_SUCCESS)
    {
        return std::wstring();
    }
    value.resize(capacity);
    return value;
}

/**
 * @brief 解析 `UILevel` 属性。
 * @param text 属性文本。
 * @return 数值；不是数字时返回 0（按静默处理，不弹框）。
 */
int parseUiLevel(const std::wstring& text)
{
    int level = 0;
    for (const wchar_t ch : text)
    {
        if (ch < L'0' || ch > L'9')
        {
            break;
        }
        level = level * 10 + (ch - L'0');
    }
    return level;
}

/**
 * @brief 读取 HKCU 下的字符串值。
 * @param subKey 子键。
 * @param valueName 值名。
 * @param value 输出：值内容。
 * @return Win32 状态码；值不存在时是 `ERROR_FILE_NOT_FOUND`。
 */
LSTATUS readStringValue(const wchar_t* subKey, const wchar_t* valueName, std::wstring* value)
{
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
    DWORD bytes = 0;
    LSTATUS status =
        ::RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, flags, nullptr, nullptr, &bytes);
    if (status != ERROR_SUCCESS)
    {
        return status;
    }
    std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
    bytes = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    status =
        ::RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, flags, nullptr, buffer.data(), &bytes);
    if (status != ERROR_SUCCESS)
    {
        return status;
    }
    buffer.resize(::wcsnlen(buffer.c_str(), buffer.size()));
    *value = buffer;
    return ERROR_SUCCESS;
}

/**
 * @brief Run 值指向本安装目录时删除它，否则保留。
 * @param install 安装会话句柄（写日志）。
 * @param installDir 本次卸载的安装目录。
 */
void removeOwnRunValue(MSIHANDLE install, const std::wstring& installDir)
{
    std::wstring command;
    const LSTATUS read =
        readStringValue(my_dock::core::kRunSubKey, my_dock::core::kRunValueName, &command);
    if (read == ERROR_FILE_NOT_FOUND)
    {
        return;
    }
    if (read != ERROR_SUCCESS)
    {
        logInfo(install, failure(L"read Run value", read));
        return;
    }
    // 只删本安装写的：便携版或另一份安装的自启动项不归这次卸载管
    if (!my_dock::installer::commandTargetsInstallDir(command, installDir))
    {
        logInfo(install, L"Run value points elsewhere, kept: " + command);
        return;
    }
    const LSTATUS removed = ::RegDeleteKeyValueW(HKEY_CURRENT_USER, my_dock::core::kRunSubKey,
                                                 my_dock::core::kRunValueName);
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND)
    {
        logInfo(install, failure(L"delete Run value", removed));
        return;
    }
    logInfo(install, L"Run value removed");
}

/**
 * @brief `DesktopIconsHiddenByDock` 标记是否存在。
 * @return 值存在（任意类型）返回 true。
 */
bool desktopIconsHiddenByDock()
{
    return ::RegGetValueW(HKEY_CURRENT_USER, my_dock::core::kAppRegistrySubKey,
                          my_dock::core::kDesktopIconsHiddenByDockValueName, RRF_RT_ANY, nullptr,
                          nullptr, nullptr) == ERROR_SUCCESS;
}

/**
 * @brief 取桌面视图并清掉「不显示图标」标志。
 * @return 成功返回 `S_OK`，否则返回失败步骤的 HRESULT。
 * @note 【有意重复】本 DLL 明确**不链接 Qt**（见 src/installer/CMakeLists.txt），因此不能复用
 *       my_dock_win 里的 openDesktopFolderView()；这条 COM 取视图链在本文件保留一份副本，
 *       改动时两处要一起改。
 * @note 取视图链与 src/win/shell/DesktopIcons.cpp 相同：ShellWindows → FindWindowSW →
 *       IServiceProvider → IShellBrowser → IShellView → IFolderView2。调用前需已初始化 COM。
 */
HRESULT showDesktopIcons()
{
    Microsoft::WRL::ComPtr<IShellWindows> shellWindows;
    HRESULT result = ::CoCreateInstance(__uuidof(ShellWindows), nullptr, CLSCTX_ALL,
                                        IID_PPV_ARGS(&shellWindows));
    if (FAILED(result))
    {
        return result;
    }

    VARIANT location{};
    ::VariantInit(&location);
    location.vt = VT_I4;
    location.lVal = CSIDL_DESKTOP;
    VARIANT root{};
    ::VariantInit(&root);
    long desktopHandle = 0;
    Microsoft::WRL::ComPtr<IDispatch> dispatch;
    result = shellWindows->FindWindowSW(&location, &root, SWC_DESKTOP, &desktopHandle,
                                        SWFO_NEEDDISPATCH, &dispatch);
    if (FAILED(result) || dispatch == nullptr)
    {
        return FAILED(result) ? result : E_NOINTERFACE;
    }

    Microsoft::WRL::ComPtr<IServiceProvider> provider;
    result = dispatch.As(&provider);
    if (FAILED(result))
    {
        return result;
    }
    Microsoft::WRL::ComPtr<IShellBrowser> browser;
    result = provider->QueryService(kTopLevelBrowserServiceId, IID_PPV_ARGS(&browser));
    if (FAILED(result) || browser == nullptr)
    {
        return FAILED(result) ? result : E_NOINTERFACE;
    }
    Microsoft::WRL::ComPtr<IShellView> view;
    result = browser->QueryActiveShellView(&view);
    if (FAILED(result) || view == nullptr)
    {
        return FAILED(result) ? result : E_NOINTERFACE;
    }
    Microsoft::WRL::ComPtr<IFolderView2> folderView;
    result = view.As(&folderView);
    if (FAILED(result))
    {
        return result;
    }
    return folderView->SetCurrentFolderFlags(static_cast<DWORD>(FWF_NOICONS), 0);
}

/**
 * @brief 标记存在时恢复桌面图标显示；失败只记日志。
 * @param install 安装会话句柄（写日志）。
 * @note 必须在删除注册表子树之前调用：标记就在子树里。
 */
void restoreDesktopIcons(MSIHANDLE install)
{
    if (!desktopIconsHiddenByDock())
    {
        return;
    }
    const HRESULT init = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
    {
        logInfo(install, failure(L"CoInitializeEx", init));
        return;
    }
    const HRESULT result = showDesktopIcons();
    if (SUCCEEDED(init))
    {
        ::CoUninitialize();
    }
    if (FAILED(result))
    {
        logInfo(install, failure(L"restore desktop icons", result));
        return;
    }
    logInfo(install, L"desktop icons restored");
}

/**
 * @brief 键下没有任何子键与值时删除它。
 * @param subKey HKCU 下的子键。
 */
void deleteKeyIfEmpty(const std::wstring& subKey)
{
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subKey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS)
    {
        return;
    }
    DWORD subKeys = 0;
    DWORD values = 0;
    const LSTATUS info = ::RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subKeys, nullptr,
                                            nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    ::RegCloseKey(key);
    // RegDeleteKeyW 会连值一起删：只有确认既无子键也无值时才删，不误伤同厂商的其他程序
    if (info == ERROR_SUCCESS && subKeys == 0 && values == 0)
    {
        ::RegDeleteKeyW(HKEY_CURRENT_USER, subKey.c_str());
    }
}

/**
 * @brief 删除 `HKCU\Software\btsd321\my_dock` 整棵子树，父键为空时一并删除。
 * @param install 安装会话句柄（写日志）。
 */
void removeAppRegistryTree(MSIHANDLE install)
{
    const LSTATUS status = ::RegDeleteTreeW(HKEY_CURRENT_USER, my_dock::core::kAppRegistrySubKey);
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND)
    {
        logInfo(install, failure(L"delete app registry tree", status));
        return;
    }
    // RegDeleteTreeW 只删子键的内容，键本身还在
    const LSTATUS self = ::RegDeleteKeyW(HKEY_CURRENT_USER, my_dock::core::kAppRegistrySubKey);
    if (self != ERROR_SUCCESS && self != ERROR_FILE_NOT_FOUND)
    {
        logInfo(install, failure(L"delete app registry key", self));
        return;
    }
    const std::wstring parent =
        my_dock::installer::parentKeyPath(my_dock::core::kAppRegistrySubKey);
    if (!parent.empty())
    {
        deleteKeyIfEmpty(parent);
    }
    logInfo(install, L"app registry tree removed");
}

/**
 * @brief 取当前用户的 `%LOCALAPPDATA%`。
 * @return 绝对路径；失败返回空串。
 */
std::wstring localAppDataPath()
{
    PWSTR path = nullptr;
    const HRESULT result =
        ::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &path);
    std::wstring value;
    if (SUCCEEDED(result) && path != nullptr)
    {
        value = path;
    }
    ::CoTaskMemFree(path);
    return value;
}

/**
 * @brief 给盘符路径加长路径前缀，避免深层目录超过 MAX_PATH。
 * @param path 规范化后的绝对路径。
 * @return `\\?\C:\...`；不是盘符路径时原样返回。
 */
std::wstring withLongPathPrefix(const std::wstring& path)
{
    if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\')
    {
        return L"\\\\?\\" + path;
    }
    return path;
}

/**
 * @brief 清掉只读属性，否则 DeleteFileW / RemoveDirectoryW 会失败。
 * @param path 文件或目录路径。
 * @param attributes 当前属性。
 */
void clearReadOnly(const std::wstring& path, DWORD attributes)
{
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0)
    {
        ::SetFileAttributesW(path.c_str(),
                             attributes & ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY));
    }
}

/**
 * @brief 递归删除目录内容，不跟随重解析点。
 * @param install 安装会话句柄（写日志）。
 * @param directory 要清空并删除的目录（带长路径前缀）。
 * @return 目录本身删除成功返回 true。
 * @note 目录型重解析点（junction / 目录符号链接）只删链接本身，不进入它指向的位置。
 */
bool deleteTree(MSIHANDLE install, const std::wstring& directory)
{
    WIN32_FIND_DATAW entry{};
    const std::wstring pattern = directory + L"\\*";
    HANDLE find = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &entry,
                                     FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            const std::wstring name = entry.cFileName;
            if (name == L"." || name == L"..")
            {
                continue;
            }
            const std::wstring full = directory + L"\\" + name;
            const DWORD attributes = entry.dwFileAttributes;
            clearReadOnly(full, attributes);
            const bool isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const bool isReparse = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            bool removed = false;
            if (isDirectory && isReparse)
            {
                removed = ::RemoveDirectoryW(full.c_str()) != FALSE;
            }
            else if (isDirectory)
            {
                removed = deleteTree(install, full);
            }
            else
            {
                removed = ::DeleteFileW(full.c_str()) != FALSE;
            }
            if (!removed)
            {
                logInfo(install, failure(L"delete " + full, static_cast<long>(::GetLastError())));
            }
        } while (::FindNextFileW(find, &entry) != FALSE);
        ::FindClose(find);
    }
    if (::RemoveDirectoryW(directory.c_str()) == FALSE)
    {
        logInfo(install,
                failure(L"remove directory " + directory, static_cast<long>(::GetLastError())));
        return false;
    }
    return true;
}

/**
 * @brief 删除 dock 的用户数据目录（用户在询问框里选了「是」时调用）。
 * @param install 安装会话句柄（写日志）。
 * @param localAppData `%LOCALAPPDATA%`。
 */
void removeUserData(MSIHANDLE install, const std::wstring& localAppData)
{
    const std::wstring dataDir = my_dock::installer::userDataDirectory(localAppData);
    // 不做「二次校验」：路径只有 userDataDirectory() 这一个来源，返回值不可信时已经是空串；
    // 再拿 isUserDataDirectory() 与同一个推导结果比较必然为真，不能拦住任何情况。
    // 真正独立的把关在文件系统层：目标必须是普通目录（不是文件、不是重解析点），
    // 且 deleteTree() 不进入重解析点、只删该目录内的内容。
    if (dataDir.empty())
    {
        logInfo(install, L"user data path not trusted, kept: " + localAppData);
        return;
    }
    const std::wstring target = withLongPathPrefix(dataDir);
    const DWORD attributes = ::GetFileAttributesW(target.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        return;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        // 数据目录本身是文件或链接：不是 dock 建的目录，不碰
        logInfo(install, L"user data path is not a plain directory, kept: " + dataDir);
        return;
    }
    if (deleteTree(install, target))
    {
        logInfo(install, L"user data removed: " + dataDir);
    }
}

/**
 * @brief 目录为空时删除它（`RemoveDirectoryW` 遇到非空目录会失败，不会删内容）。
 * @param install 安装会话句柄（写日志）。
 * @param directory 目录。
 * @param localAppData `%LOCALAPPDATA%`，不允许删除它本身。
 */
void removeDirectoryIfEmpty(MSIHANDLE install, const std::wstring& directory,
                            const std::wstring& localAppData)
{
    if (!my_dock::installer::isRemovableInstallDirectory(directory, localAppData))
    {
        return;
    }
    const std::wstring target = withLongPathPrefix(my_dock::installer::normalizePath(directory));
    const DWORD attributes = ::GetFileAttributesW(target.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
        return;
    }
    if (::RemoveDirectoryW(target.c_str()) != FALSE)
    {
        logInfo(install, L"empty directory removed: " + directory);
    }
}
}  // namespace

/**
 * @brief 立即阶段：按界面级别询问是否删除用户数据，并把结果交给 commit 阶段的清理动作。
 * @param install 安装会话句柄。
 * @return 固定 `ERROR_SUCCESS`：询问失败按「保留数据」处理，不阻断卸载。
 */
extern "C" UINT __stdcall MyDockUninstallPrompt(MSIHANDLE install)
{
    CleanupRequest request;
    request.installDir = getProperty(install, L"INSTALL_ROOT");

    const int uiLevel = parseUiLevel(getProperty(install, L"UILevel"));
    if (uiLevel >= kMinimumPromptUiLevel)
    {
        PMSIHANDLE record = ::MsiCreateRecord(1);
        if (record != 0)
        {
            ::MsiRecordSetStringW(record, 0, L"[1]");
            ::MsiRecordSetStringW(record, 1, kRemoveDataQuestion);
            const int answer =
                ::MsiProcessMessage(install,
                                    static_cast<INSTALLMESSAGE>(INSTALLMESSAGE_USER | MB_YESNO |
                                                                MB_ICONQUESTION | MB_DEFBUTTON2),
                                    record);
            request.removeUserData = answer == IDYES;
            // PMSIHANDLE 不是自动关闭的智能句柄，用完必须自己关
            ::MsiCloseHandle(record);
        }
    }
    logInfo(install, std::wstring(L"remove user data: ") +
                         (request.removeUserData ? L"yes" : L"no") + L", UILevel " +
                         std::to_wstring(uiLevel));

    const std::wstring data = my_dock::installer::encodeCleanupRequest(request);
    const UINT status = ::MsiSetPropertyW(install, kCleanupActionId, data.c_str());
    if (status != ERROR_SUCCESS)
    {
        logInfo(install, failure(L"set CustomActionData", static_cast<long>(status)));
    }
    return ERROR_SUCCESS;
}

/**
 * @brief commit 阶段：清理自启动项、桌面图标状态、注册表子树、用户数据与空目录。
 * @param install 安装会话句柄（commit 阶段只能读 `CustomActionData`）。
 * @return 固定 `ERROR_SUCCESS`：清理失败只留下残留，不触发回滚。
 */
extern "C" UINT __stdcall MyDockUninstallCleanup(MSIHANDLE install)
{
    // 只在 commit 模式下做删除：MSI 也会把 commit 动作写进回滚脚本，万一被当作回滚动作
    // 执行（MSIRUNMODE_ROLLBACK），删掉的配置与 Run 值就再也回不来了，直接退出
    if (::MsiGetMode(install, MSIRUNMODE_ROLLBACK) != FALSE)
    {
        logInfo(install, L"rollback mode, cleanup skipped");
        return ERROR_SUCCESS;
    }

    const std::optional<CleanupRequest> request =
        my_dock::installer::decodeCleanupRequest(getProperty(install, L"CustomActionData"));
    if (!request.has_value())
    {
        logInfo(install, L"CustomActionData missing or malformed, Run value and files kept");
    }
    else
    {
        removeOwnRunValue(install, request->installDir);
    }

    // 标记在注册表子树里：先恢复桌面图标，再删子树
    restoreDesktopIcons(install);
    removeAppRegistryTree(install);

    if (!request.has_value())
    {
        return ERROR_SUCCESS;
    }
    const std::wstring localAppData = localAppDataPath();
    if (localAppData.empty())
    {
        logInfo(install, L"cannot resolve LocalAppData, user data kept");
        return ERROR_SUCCESS;
    }
    if (request->removeUserData)
    {
        removeUserData(install, localAppData);
    }
    // 默认安装目录 %LOCALAPPDATA%\my_dock 同时是数据目录的父目录：数据删掉后它才可能为空
    removeDirectoryIfEmpty(install, request->installDir, localAppData);
    std::wstring organization = my_dock::installer::normalizePath(localAppData);
    organization += L"\\";
    organization += kOrganizationDirectory;
    removeDirectoryIfEmpty(install, organization, localAppData);
    return ERROR_SUCCESS;
}
