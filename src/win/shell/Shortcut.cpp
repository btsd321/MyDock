/**
 * @file   Shortcut.cpp
 * @brief  基于 IShellLinkW / IPersistFile 的 .lnk 目标读取。
 *
 * @details
 * COM 初始化策略：按 STA 初始化，S_OK / S_FALSE 都要成对 CoUninitialize；
 * GUI 线程已被 Qt 以 OLE（STA）初始化时返回 S_FALSE，同样成对释放；
 * 若线程已是 MTA（RPC_E_CHANGED_MODE），不释放但照常使用（ShellLink 两种套间都可用）。
 *
 * @warning 不调用 IShellLink::Resolve：它可能遍历磁盘或弹出「快捷方式已失效」对话框。
 */
#include <QDir>
#include <QFileInfo>
#include <array>

#include "core/DroppedPath.hpp"
#include "win/shell/Shortcut.hpp"

// clang-format off
// windows.h 必须先于 shlobj.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/**
 * @brief 成对管理当前线程 COM 初始化的 RAII 守卫。
 */
class ComScope
{
public:
    ComScope() : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))
    {
    }

    ~ComScope()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

private:
    HRESULT m_result;  ///< CoInitializeEx 的返回值，决定是否需要释放
};

/**
 * @brief 读取 .lnk 指向的文件路径（不做 Resolve）。
 * @param path 快捷方式路径。
 * @return 目标路径；失败返回空串。
 */
QString readShortcutPath(const QString& path)
{
    const ComScope com;

    IShellLinkW* link = nullptr;
    if (FAILED(
            CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
    {
        return {};
    }

    QString result;
    IPersistFile* file = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))))
    {
        const std::wstring nativePath = path.toStdWString();
        if (SUCCEEDED(file->Load(nativePath.c_str(), STGM_READ)))
        {
            std::array<wchar_t, MAX_PATH * 4> buffer{};
            // GetPath 对非文件系统目标返回 S_FALSE 且缓冲区为空，统一视为无法解析
            if (link->GetPath(buffer.data(), static_cast<int>(buffer.size()), nullptr, 0) == S_OK)
            {
                result = QString::fromWCharArray(buffer.data());
            }
        }
        file->Release();
    }
    link->Release();
    return result;
}

/**
 * @brief 取文件主名，主名为空时退回带扩展名的文件名。
 * @param info 目标文件信息。
 * @return 展示名；两者都为空时返回空串。
 * @note 用 `completeBaseName()` 而不是 `baseName()`：`archive.tar.gz` 显示成 `archive.tar`，
 *       对 `.lnk` 之外的普通文件更符合资源管理器的观感。
 */
QString baseNameOrFileName(const QFileInfo& info)
{
    const QString baseName = info.completeBaseName();
    return baseName.isEmpty() ? info.fileName() : baseName;
}

/**
 * @brief 取一个本地路径的展示名：目录用整个目录名，文件用主名。
 * @param path 本地路径（可能是目录，也可能是文件）。
 * @return 展示名；根目录等没有名字的情况退回清理后的绝对路径。
 * @note 目录名里的点不是扩展名：`D:/work/My.Project` 必须显示成 `My.Project`，
 *       按 `completeBaseName()` 处理会被截成 `My`。快捷方式指向目录时同样走这条规则。
 */
QString displayNameForPath(const QString& path)
{
    const QFileInfo info(path);
    if (info.isDir())
    {
        const QString directoryName = info.fileName();
        return directoryName.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : directoryName;
    }
    return baseNameOrFileName(info);
}

/**
 * @brief 快捷方式的展示名：优先用其指向对象的文件名。
 * @param shortcutPath 快捷方式本体路径（用于解析目标）。
 * @param shortcutInfo 快捷方式本体的文件信息（解析失败时取名字）。
 * @return 目标的名字；解析失败或为空时退回 .lnk 自己的主名。
 */
QString shortcutDisplayName(const QString& shortcutPath, const QFileInfo& shortcutInfo)
{
    const QString resolved = resolveShortcutTarget(shortcutPath);
    if (!resolved.isEmpty())
    {
        const QString name = displayNameForPath(resolved);
        if (!name.isEmpty())
        {
            return name;
        }
    }
    // UWP / 广告快捷方式拿不到 GetPath，或 .lnk 指向的对象已不存在：退回快捷方式自己的名字。
    // 这时仍然返回成功——条目可点击（由 shell 判定），只是展示名与图标退化为 .lnk 本身
    return baseNameOrFileName(shortcutInfo);
}
}  // namespace

QString resolveShortcutTarget(const QString& path)
{
    if (path.isEmpty())
    {
        return {};
    }
    if (!isShortcutPath(path))
    {
        return path;
    }
    return readShortcutPath(path);
}

bool isShortcutPath(const QString& path)
{
    return QFileInfo(path).suffix().compare(QStringLiteral("lnk"), Qt::CaseInsensitive) == 0;
}

QString iconSourcePath(const QString& target)
{
    const QString path = target.trimmed();
    if (!isShortcutPath(path))
    {
        return path;
    }
    const QString resolved = resolveShortcutTarget(path);
    return resolved.isEmpty() ? path : resolved;
}

bool describeDroppedPath(const QString& localPath, core::DroppedPath* out)
{
    if (out == nullptr || localPath.isEmpty())
    {
        return false;
    }
    const QFileInfo info(localPath);
    if (!info.exists())
    {
        return false;
    }

    core::DroppedPath dropped;
    // target 统一成绝对路径：拖放来源可能是资源管理器的相对路径（如「此电脑」里的映射盘），
    // 落盘配置必须与当前工作目录无关
    dropped.target = info.absoluteFilePath();

    // 目录先判：名字叫 “xxx.lnk” 的目录不能被当成快捷方式，否则会被 shell 直接打开失败
    if (info.isDir())
    {
        dropped.kind = core::DroppedKind::Directory;
        dropped.displayName = displayNameForPath(dropped.target);
    }
    else
    {
        const QString suffix = info.suffix();
        if (suffix.compare(QStringLiteral("lnk"), Qt::CaseInsensitive) == 0)
        {
            dropped.kind = core::DroppedKind::Shortcut;
            dropped.displayName = shortcutDisplayName(dropped.target, info);
        }
        else if (suffix.compare(QStringLiteral("url"), Qt::CaseInsensitive) == 0)
        {
            // .url 的内容不解析：target 保留 .url 本体，打开时由 shell 读里面的 URL
            dropped.kind = core::DroppedKind::InternetShortcut;
            dropped.displayName = baseNameOrFileName(info);
        }
        else
        {
            dropped.kind = core::DroppedKind::File;
            dropped.displayName = baseNameOrFileName(info);
        }
    }

    *out = dropped;
    return true;
}
}  // namespace my_dock::win
