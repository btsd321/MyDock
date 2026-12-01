/**
 * @file   WallpaperEngineProbe.cpp
 * @brief  Wallpaper Engine 的 Win32 探测实现：注册表、进程快照与显示器枚举。
 *
 * @details
 * - 安装目录以 `HKCU\Software\WallpaperEngine` 的 `installPath` 为准：本机实测该值是
 *   `wallpaper64.exe` 的完整路径，取其父目录；也兼容直接写安装目录的版本（路径本身是目录
 *   时就用它）。值缺失或不像安装目录时再看 `HKCU\Software\Valve\Steam` 的 `SteamPath`
 *   下的 `steamapps/common/wallpaper_engine`。两者都要求目录里真的有 config.json 或可执行
 *   文件才算安装；
 * - 进程检测用 Toolhelp32 快照，只比较 `szExeFile`，不打开任何进程句柄；
 * - 显示器序号按 `EnumDisplayMonitors` 回调顺序计数。
 *
 * @note
 * - `makeBackdropProbes()` 的 `readFile` 最多读 `kMaxJsonDocumentBytes + 1` 字节：
 *   超限的文件不整块读进内存，解析器看到超长输入后按上限拒绝。
 * - 进程处于 Per-Monitor V2 感知时 `rcMonitor` 是物理像素，与 `monitorIndexAt` 的入参口径一致。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringView>
#include <QtGlobal>
#include <optional>
#include <string>

#include "wallpaper/format/FormatLimits.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

// clang-format off
// windows.h 必须先于 tlhelp32.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/// WE 写安装路径的注册表子键（HKCU）。
constexpr wchar_t kWallpaperEngineSubKey[] = L"Software\\WallpaperEngine";
/// WE 安装路径值名：本机实测值是 wallpaper32/64.exe 的完整路径，也兼容安装目录。
constexpr wchar_t kInstallPathValue[] = L"installPath";
/// Steam 写安装根目录的注册表子键（HKCU）。
constexpr wchar_t kSteamSubKey[] = L"Software\\Valve\\Steam";
/// Steam 安装根目录值名（正斜杠路径）。
constexpr wchar_t kSteamPathValue[] = L"SteamPath";
/// WE 在 Steam 库里的默认相对目录。
constexpr QStringView kSteamWallpaperEngineDir = u"steamapps/common/wallpaper_engine";

/**
 * @brief 读 HKCU 下的字符串值。
 * @param subKey 子键路径。
 * @param valueName 值名。
 * @return 值内容；不存在、类型不符或读失败返回空串。
 */
QString readUserRegistryString(const wchar_t* subKey, const wchar_t* valueName)
{
    // 先问长度再取数据：值长度没有上限，不能猜固定缓冲
    DWORD size = 0;
    LSTATUS status = ::RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ, nullptr,
                                    nullptr, &size);
    if (status != ERROR_SUCCESS || size == 0)
    {
        return {};
    }
    // 畸形 REG_SZ 的字节数可能是奇数，多留一个 wchar 保证容量不小于 size 字节
    std::wstring buffer(static_cast<std::size_t>(size / sizeof(wchar_t) + 1), L'\0');
    status = ::RegGetValueW(HKEY_CURRENT_USER, subKey, valueName, RRF_RT_REG_SZ, nullptr,
                            buffer.data(), &size);
    if (status != ERROR_SUCCESS)
    {
        return {};
    }
    return QString::fromWCharArray(buffer.c_str());
}

/**
 * @brief 判断目录像不像 WE 安装目录。
 * @param dir 候选目录。
 * @return 目录里有 config.json、wallpaper64.exe 或 wallpaper32.exe 之一返回 true。
 */
bool looksLikeInstallDir(const QString& dir)
{
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
    {
        return false;
    }
    const QDir root(dir);
    return QFileInfo(root.filePath(QStringLiteral("config.json"))).isFile() ||
           QFileInfo(root.filePath(QStringLiteral("wallpaper64.exe"))).isFile() ||
           QFileInfo(root.filePath(QStringLiteral("wallpaper32.exe"))).isFile();
}

/**
 * @brief 判断进程名是不是 WE 的壁纸进程。
 * @param exeName 进程可执行文件名。
 * @return wallpaper32.exe / wallpaper64.exe（大小写不敏感）返回 true。
 */
bool isWallpaperEngineExe(const QString& exeName)
{
    return exeName.compare(QStringLiteral("wallpaper64.exe"), Qt::CaseInsensitive) == 0 ||
           exeName.compare(QStringLiteral("wallpaper32.exe"), Qt::CaseInsensitive) == 0;
}

/**
 * @brief `EnumDisplayMonitors` 回调的上下文。
 */
struct MonitorSearch
{
    POINT point{};      ///< 要找的点（物理像素）
    qint32 visited{0};  ///< 已枚举的显示器数
    qint32 found{-1};   ///< 命中的序号，-1 表示未命中
};

/**
 * @brief `EnumDisplayMonitors` 回调：按枚举顺序计数，找到包含目标点的显示器即停止。
 * @param monitor 显示器句柄。
 * @param hdc 未使用。
 * @param rect 未使用（用 GetMonitorInfoW 取完整矩形）。
 * @param data `MonitorSearch*`。
 * @return 继续枚举返回 TRUE，命中后返回 FALSE 结束。
 */
BOOL CALLBACK findMonitorProc(HMONITOR monitor, HDC hdc, LPRECT rect, LPARAM data)
{
    Q_UNUSED(hdc);
    Q_UNUSED(rect);
    auto* search = reinterpret_cast<MonitorSearch*>(data);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const qint32 index = search->visited;
    ++search->visited;
    if (::GetMonitorInfoW(monitor, &info) != 0 && ::PtInRect(&info.rcMonitor, search->point) != 0)
    {
        search->found = index;
        return FALSE;
    }
    return TRUE;
}

/**
 * @brief 读文件全部字节，最多读到 JSON 上限多一个字节。
 * @param path 文件路径。
 * @return 文件字节；打不开返回 `nullopt`。
 */
std::optional<QByteArray> readFileLimited(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::nullopt;
    }
    // 多读一个字节：解析器据此识别超限，而超大文件不会被整块读进内存
    QByteArray bytes = file.read(wallpaper::format::kMaxJsonDocumentBytes + 1);
    if (file.error() != QFileDevice::NoError)
    {
        return std::nullopt;
    }
    return bytes;
}
}  // namespace

QString wallpaperEngineInstallDir()
{
    // 注册表里通常写可执行文件的完整路径（本机实测是 ...\wallpaper_engine\wallpaper64.exe），
    // 也有版本直接写安装目录：路径本身是目录就用它，否则取父目录
    const QString installPath = readUserRegistryString(kWallpaperEngineSubKey, kInstallPathValue);
    if (!installPath.isEmpty())
    {
        const QString nativePath = QDir::fromNativeSeparators(installPath);
        const QFileInfo info(nativePath);
        const QString dir = info.isDir() ? nativePath : info.absolutePath();
        if (looksLikeInstallDir(dir))
        {
            return QDir::cleanPath(dir);
        }
    }

    // 注册表缺失（老版本或手动拷贝）时退到 Steam 默认库路径
    const QString steamPath = readUserRegistryString(kSteamSubKey, kSteamPathValue);
    if (!steamPath.isEmpty())
    {
        const QString dir = QDir::cleanPath(QDir::fromNativeSeparators(steamPath) +
                                            QLatin1Char('/') + kSteamWallpaperEngineDir);
        if (looksLikeInstallDir(dir))
        {
            return dir;
        }
    }
    return {};
}

bool isWallpaperEngineRunning()
{
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    if (::Process32FirstW(snapshot, &entry) != 0)
    {
        do
        {
            if (isWallpaperEngineExe(QString::fromWCharArray(entry.szExeFile)))
            {
                found = true;
                break;
            }
        } while (::Process32NextW(snapshot, &entry) != 0);
    }
    ::CloseHandle(snapshot);
    return found;
}

qint32 monitorIndexAt(const QPoint& globalPoint)
{
    MonitorSearch search;
    search.point.x = static_cast<LONG>(globalPoint.x());
    search.point.y = static_cast<LONG>(globalPoint.y());
    ::EnumDisplayMonitors(nullptr, nullptr, &findMonitorProc, reinterpret_cast<LPARAM>(&search));
    return search.found >= 0 ? search.found : 0;
}

wallpaper::BackdropProbes makeBackdropProbes()
{
    wallpaper::BackdropProbes probes;
    probes.wallpaperEngineInstallDir = &wallpaperEngineInstallDir;
    probes.wallpaperEngineRunning = &isWallpaperEngineRunning;
    probes.readFile = &readFileLimited;
    probes.isFile = [](const QString& path)
    {
        return QFileInfo(path).isFile();
    };
    probes.systemWallpaperPath = &systemWallpaperPath;
    probes.currentUserName = []()
    {
        return qEnvironmentVariable("USERNAME");
    };
    return probes;
}
}  // namespace my_dock::win
