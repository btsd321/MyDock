/**
 * @file   UninstallLogic.cpp
 * @brief  卸载自定义动作纯逻辑的实现：只做字符串处理，不访问注册表与文件系统。
 *
 * @details
 * 路径比较统一走 `CompareStringOrdinal(..., bIgnoreCase = TRUE)`：按 Unicode 码位做
 * 不区分大小写比较，与 NTFS 默认的文件名比较语义一致，不受当前区域设置影响。
 *
 * @note
 * - 本文件编进 MSI 自定义动作 DLL，不能链接 Qt；下标与长度用 `std::wstring::size_type`，
 *   属于 `src/installer/` 的既定例外（见头文件说明）。
 * - 校验宁严勿宽：任何看不懂的路径一律判为不可信，调用方据此放弃删除，
 *   多留一点残留远好于误删用户文件。
 */
#include "installer/UninstallLogic.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::installer
{
namespace
{
/// 长路径前缀 `\\?\`。
constexpr std::wstring_view kLongPathPrefix = L"\\\\?\\";

/// 长路径 UNC 前缀 `\\?\UNC\`，规范化后换回 `\\`。
constexpr std::wstring_view kLongUncPrefix = L"\\\\?\\UNC\\";

/// dock 可执行文件名：Run 值只有指向它才算本安装写的。
constexpr std::wstring_view kDockExeName = L"my_dock.exe";

/// 用户数据目录相对 `%LOCALAPPDATA%` 的部分（Qt 的 AppConfigLocation：组织名\应用名）。
constexpr std::wstring_view kUserDataRelative = L"my_dock\\my_dock";

/// CustomActionData 里两个字段的分隔符：`|` 不能出现在 Windows 路径里。
constexpr wchar_t kFieldSeparator = L'|';

/**
 * @brief 不区分大小写比较两段文本是否完全相同。
 * @param left 第一段文本。
 * @param right 第二段文本。
 * @return 码位层面忽略大小写后相同返回 true。
 */
bool equalsIgnoreCase(std::wstring_view left, std::wstring_view right)
{
    if (left.size() != right.size())
    {
        return false;
    }
    if (left.empty())
    {
        return true;
    }
    return ::CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                  static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

/**
 * @brief 文本是否以给定后缀结尾（不区分大小写）。
 * @param text 被检查的文本。
 * @param suffix 后缀。
 * @return 以 suffix 结尾返回 true。
 */
bool endsWithIgnoreCase(std::wstring_view text, std::wstring_view suffix)
{
    return text.size() >= suffix.size() &&
           equalsIgnoreCase(text.substr(text.size() - suffix.size()), suffix);
}

/**
 * @brief 是否是 ASCII 盘符字母。
 * @param ch 待判断字符。
 * @return `A`~`Z` 或 `a`~`z` 返回 true。
 */
bool isDriveLetter(wchar_t ch)
{
    return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

/**
 * @brief 是否是命令行里的空白字符。
 * @param ch 待判断字符。
 * @return 空格或制表符返回 true。
 */
bool isBlank(wchar_t ch)
{
    return ch == L' ' || ch == L'\t';
}

/**
 * @brief 去掉文本首尾的空白。
 * @param text 原文本。
 * @return 去掉首尾空格与制表符后的视图。
 */
std::wstring_view trimBlank(std::wstring_view text)
{
    while (!text.empty() && isBlank(text.front()))
    {
        text.remove_prefix(1);
    }
    while (!text.empty() && isBlank(text.back()))
    {
        text.remove_suffix(1);
    }
    return text;
}

/**
 * @brief 路径（已规范化）是否是盘符形式 `X:` 开头。
 * @param path 规范化后的路径。
 * @return 前两个字符是「字母 + 冒号」返回 true。
 */
bool hasDrivePrefix(std::wstring_view path)
{
    return path.size() >= 2 && isDriveLetter(path[0]) && path[1] == L':';
}

/**
 * @brief 路径（已规范化）是否是 UNC 形式 `\\` 开头。
 * @param path 规范化后的路径。
 * @return 以两个反斜杠开头返回 true。
 */
bool hasUncPrefix(std::wstring_view path)
{
    return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

/**
 * @brief 单个路径段是否可信。
 * @param segment 两个反斜杠之间的文本。
 * @return 非空、不是 `.` / `..`、不以点或空格结尾（Windows 会静默去掉它们，造成别名）时返回 true。
 */
bool isTrustedSegment(std::wstring_view segment)
{
    if (segment.empty() || segment == L"." || segment == L"..")
    {
        return false;
    }
    const wchar_t last = segment.back();
    return last != L'.' && last != L' ';
}

/**
 * @brief 逐段校验路径的剩余部分。
 * @param rest 去掉盘符或 UNC 前缀后的部分（不以反斜杠开头）。
 * @return 每一段都可信返回 true；空串（即根目录本身）返回 true。
 */
bool segmentsTrusted(std::wstring_view rest)
{
    while (!rest.empty())
    {
        const std::wstring_view::size_type separator = rest.find(L'\\');
        const std::wstring_view segment = rest.substr(0, separator);
        if (!isTrustedSegment(segment))
        {
            return false;
        }
        if (separator == std::wstring_view::npos)
        {
            break;
        }
        rest.remove_prefix(separator + 1);
        if (rest.empty())
        {
            // 末尾的反斜杠已被 normalizePath() 去掉，这里再出现说明中间有空段
            return false;
        }
    }
    return true;
}

/**
 * @brief 路径里是否有不允许出现的字符。
 * @param path 规范化后的路径。
 * @return 含控制字符、`<>"|?*`，或盘符之外的 `:`（备用数据流）时返回 true。
 */
bool hasForbiddenCharacter(std::wstring_view path)
{
    for (std::wstring_view::size_type index = 0; index < path.size(); ++index)
    {
        const wchar_t ch = path[index];
        if (ch < 0x20 || ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|' || ch == L'?' ||
            ch == L'*')
        {
            return true;
        }
        if (ch == L':' && !(index == 1 && isDriveLetter(path[0])))
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 把 UNC 路径拆成「\\server\share」之后的剩余部分。
 * @param path 规范化后的 UNC 路径。
 * @param rest 输出：share 之后的部分（不以反斜杠开头）；没有更多段时为空。
 * @return server 与 share 都非空返回 true。
 */
bool splitUnc(std::wstring_view path, std::wstring_view* rest)
{
    std::wstring_view body = path.substr(2);
    const std::wstring_view::size_type serverEnd = body.find(L'\\');
    if (serverEnd == 0 || serverEnd == std::wstring_view::npos)
    {
        return false;
    }
    body.remove_prefix(serverEnd + 1);
    const std::wstring_view::size_type shareEnd = body.find(L'\\');
    const std::wstring_view share = body.substr(0, shareEnd);
    if (share.empty())
    {
        return false;
    }
    *rest = shareEnd == std::wstring_view::npos ? std::wstring_view() : body.substr(shareEnd + 1);
    return true;
}

/**
 * @brief 在目录后面拼一个相对部分。
 * @param directory 规范化后的目录（盘符根目录带结尾反斜杠）。
 * @param relative 相对部分（不以反斜杠开头）。
 * @return 拼接结果，中间只有一个反斜杠。
 */
std::wstring joinPath(const std::wstring& directory, std::wstring_view relative)
{
    std::wstring result = directory;
    if (!result.empty() && result.back() != L'\\')
    {
        result.push_back(L'\\');
    }
    result.append(relative);
    return result;
}
}  // namespace

std::wstring normalizePath(std::wstring_view path)
{
    std::wstring result(trimBlank(path));
    for (wchar_t& ch : result)
    {
        if (ch == L'/')
        {
            ch = L'\\';
        }
    }

    // 长路径前缀只影响 API 的解析方式，不改变指向的位置：比较前统一去掉
    if (result.size() >= kLongUncPrefix.size() &&
        equalsIgnoreCase(std::wstring_view(result).substr(0, kLongUncPrefix.size()),
                         kLongUncPrefix))
    {
        result = L"\\\\" + result.substr(kLongUncPrefix.size());
    }
    else if (result.compare(0, kLongPathPrefix.size(), kLongPathPrefix) == 0)
    {
        result.erase(0, kLongPathPrefix.size());
    }

    // 去掉末尾反斜杠，但盘符根目录保留成 `C:\`，避免变成表示「当前目录」的 `C:`
    while (result.size() > 1 && result.back() == L'\\')
    {
        if (result.size() == 3 && hasDrivePrefix(result))
        {
            break;
        }
        result.pop_back();
    }
    return result;
}

bool samePath(std::wstring_view left, std::wstring_view right)
{
    const std::wstring normalizedLeft = normalizePath(left);
    const std::wstring normalizedRight = normalizePath(right);
    if (normalizedLeft.empty() || normalizedRight.empty())
    {
        return false;
    }
    return equalsIgnoreCase(normalizedLeft, normalizedRight);
}

bool isTrustedAbsolutePath(std::wstring_view path)
{
    const std::wstring normalized = normalizePath(path);
    if (normalized.empty() || hasForbiddenCharacter(normalized))
    {
        return false;
    }
    const std::wstring_view view(normalized);
    if (hasDrivePrefix(view))
    {
        // `C:foo` 是相对于该盘当前目录的路径，不是绝对路径
        if (view.size() < 3 || view[2] != L'\\')
        {
            return false;
        }
        return segmentsTrusted(view.substr(3));
    }
    if (hasUncPrefix(view))
    {
        std::wstring_view rest;
        return splitUnc(view, &rest) && segmentsTrusted(rest);
    }
    return false;
}

bool isRootPath(std::wstring_view path)
{
    const std::wstring normalized = normalizePath(path);
    const std::wstring_view view(normalized);
    if (hasDrivePrefix(view))
    {
        return view.size() == 2 || (view.size() == 3 && view[2] == L'\\');
    }
    if (hasUncPrefix(view))
    {
        std::wstring_view rest;
        // `\\server` 或 `\\server\share` 都算根；拆不开的 UNC 同样按根处理，禁止删除
        return !splitUnc(view, &rest) || rest.empty();
    }
    return false;
}

std::wstring executableFromCommand(std::wstring_view command)
{
    const std::wstring_view trimmed = trimBlank(command);
    if (trimmed.empty())
    {
        return std::wstring();
    }
    if (trimmed.front() == L'"')
    {
        const std::wstring_view inner = trimmed.substr(1);
        const std::wstring_view::size_type closing = inner.find(L'"');
        return std::wstring(inner.substr(0, closing));
    }
    // 不带引号的路径可能含空格（Windows 会按「最长可执行前缀」猜测）：整串以 .exe 结尾时
    // 按整串处理，否则取第一个空白之前的部分
    if (endsWithIgnoreCase(trimmed, L".exe"))
    {
        return std::wstring(trimmed);
    }
    std::wstring_view::size_type end = 0;
    while (end < trimmed.size() && !isBlank(trimmed[end]))
    {
        ++end;
    }
    return std::wstring(trimmed.substr(0, end));
}

bool commandTargetsInstallDir(std::wstring_view command, std::wstring_view installDir)
{
    if (!isTrustedAbsolutePath(installDir))
    {
        return false;
    }
    const std::wstring executable = executableFromCommand(command);
    if (executable.empty())
    {
        return false;
    }
    const std::wstring expected = joinPath(normalizePath(installDir), kDockExeName);
    return samePath(executable, expected);
}

std::wstring userDataDirectory(std::wstring_view localAppData)
{
    if (!isTrustedAbsolutePath(localAppData) || isRootPath(localAppData))
    {
        return std::wstring();
    }
    return joinPath(normalizePath(localAppData), kUserDataRelative);
}

bool isUserDataDirectory(std::wstring_view candidate, std::wstring_view localAppData)
{
    const std::wstring expected = userDataDirectory(localAppData);
    if (expected.empty() || !isTrustedAbsolutePath(candidate))
    {
        return false;
    }
    return samePath(candidate, expected);
}

bool isRemovableInstallDirectory(std::wstring_view installDir, std::wstring_view localAppData)
{
    if (!isTrustedAbsolutePath(installDir) || isRootPath(installDir))
    {
        return false;
    }
    return !samePath(installDir, localAppData);
}

std::wstring parentKeyPath(std::wstring_view subKey)
{
    while (!subKey.empty() && subKey.back() == L'\\')
    {
        subKey.remove_suffix(1);
    }
    const std::wstring_view::size_type separator = subKey.rfind(L'\\');
    if (separator == std::wstring_view::npos || separator == 0)
    {
        return std::wstring();
    }
    return std::wstring(subKey.substr(0, separator));
}

std::wstring encodeCleanupRequest(const CleanupRequest& request)
{
    std::wstring data;
    data.push_back(request.removeUserData ? L'1' : L'0');
    data.push_back(kFieldSeparator);
    data.append(request.installDir);
    return data;
}

std::optional<CleanupRequest> decodeCleanupRequest(std::wstring_view data)
{
    if (data.size() < 2 || (data[0] != L'0' && data[0] != L'1') || data[1] != kFieldSeparator)
    {
        return std::nullopt;
    }
    CleanupRequest request;
    request.removeUserData = data[0] == L'1';
    request.installDir = std::wstring(data.substr(2));
    return request;
}
}  // namespace my_dock::installer
