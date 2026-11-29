/**
 * @file   ShellIcons.cpp
 * @brief  外壳取图标的 Win32 实现：多图标枚举（`ExtractIconExW`）与无叠加图标（`SHGetFileInfoW`）。
 *
 * @details
 * 多图标部分只做三件事：校验路径是本地文件、把 Qt 路径转成宽字符、逐项调用 `ExtractIconExW`
 * 并把 HICON 转成 QIcon。所有失败路径都返回空值并记 qCWarning，不抛异常——
 * 「修正图标」是用户点一下就要有反馈的交互，不能让它把对话框弄崩。
 *
 * 数量查询与单项提取用的是 `ExtractIconExW` 的两套语义（详见头文件）：
 * 数量用 `(-1, nullptr, nullptr, 0)`；单项用 `(index, &large, &small, 1)`，
 * 成功与否只看句柄是否非空。
 *
 * `shellIconWithoutOverlays()` 走 `SHGetFileInfoW` + `ImageList_GetIcon`，分两步取图标：
 * 不能直接要 `SHGFI_ICON`，因为 `SHGetFileInfo` 对快捷方式有特殊处理，**无论是否传
 * `SHGFI_ADDOVERLAYS`** 都会把快捷方式箭头合成进 HICON（Raymond Chen 的说明：
 * https://devblogs.microsoft.com/oldnewthing/20110127-00/?p=11653/）。这里先用
 * `SHGFI_SYSICONINDEX | SHGFI_LARGEICON` 取系统图像列表与图标索引，再用
 * `ImageList_GetIcon(..., ILD_NORMAL)` 取基础图像——覆盖图标在单独的 overlay 图像列表里，
 * 结果不带箭头。也不能带 `SHGFI_USEFILEATTRIBUTES`：那样只按扩展名给通用图标，
 * 拿不到快捷方式的目标图标。
 *
 * @note 本文件不做缓存：图标选择器打开时取一次即可，重复调用由调用方自己收敛。
 *
 * @warning `QPixmap` 只能在 GUI 线程构造，因此本文件的函数也只能在 GUI 线程调用。
 */
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QLoggingCategory>
#include <QPixmap>
#include <algorithm>
#include <limits>
#include <string>
#include <utility>

#include "win/shell/ShellIcons.hpp"

// clang-format off
// 系统头文件必须按依赖顺序单独引入，且不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <shellapi.h>
// ImageList_GetIcon / HIMAGELIST / ILD_NORMAL 在 commctrl.h
#include <commctrl.h>
// clang-format on

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcShellIcons, "mydock.win.shellicons")

namespace
{
/// `ExtractIconExW` 打不开文件时返回的哨兵值（UINT 全 1），不是有效数量。
constexpr UINT kInvalidIconCount = 0xFFFFFFFFU;

/**
 * @brief 把 Qt 路径转成 Win32 宽字符绝对路径写法。
 * @param path Qt 路径（可含正斜杠）。
 * @return 用 `\` 分隔的宽字符路径。
 * @note `QDir::toNativeSeparators` 只改分隔符；`ExtractIconExW` 本身接受相对路径，
 *       但调用方传来的都是绝对路径，这里不做 `absoluteFilePath()`（避免多一次 IO）。
 */
std::wstring nativePath(const QString& path)
{
    return QDir::toNativeSeparators(path).toStdWString();
}

/**
 * @brief 判断路径是否值得交给 shell 提取图标，不满足时记日志说明跳过原因。
 * @param path 候选路径。
 * @return 是已存在的本地文件返回 true。
 * @note 目录、空路径、不存在的路径都直接跳过：`ExtractIconExW` 对它们只会返回 0，
 *       日志里写清原因比让调用方猜「0 个图标」更有用。
 */
bool isIconSourceFile(const QString& path)
{
    if (path.isEmpty())
    {
        qCWarning(lcShellIcons) << "图标提取跳过：路径为空";
        return false;
    }
    if (!QFileInfo(path).isFile())
    {
        qCWarning(lcShellIcons) << "图标提取跳过：不是已存在的文件" << path;
        return false;
    }
    return true;
}

/**
 * @brief 查询宽字符路径里的图标数量（不做路径校验）。
 * @param widePath 已转好的本地路径。
 * @param path 原始 Qt 路径，仅用于日志。
 * @return 图标个数；没有图标返回 0，查询失败（哨兵值）也返回 0 并记 qCWarning。
 */
qint32 iconCountOf(const std::wstring& widePath, const QString& path)
{
    // 只有「-1 + 两个 nullptr 出参 + nIcons = 0」是查数量；
    // 负索引一旦配了非空出参就变成「按资源 ID 提取」，不能混用
    const UINT count = ::ExtractIconExW(widePath.c_str(), -1, nullptr, nullptr, 0);
    if (count == kInvalidIconCount)
    {
        qCWarning(lcShellIcons) << "图标数量查询失败（ExtractIconExW 返回 0xFFFFFFFF）" << path;
        return 0;
    }
    if (count == 0)
    {
        // Windows 11 上不少「应用执行别名」占位 exe（如 System32\mspaint.exe）没有图标资源，
        // 这是正常情况，不算失败
        qCDebug(lcShellIcons) << "文件里没有图标资源" << path;
        return 0;
    }
    // 现实中图标数量是几十到几百；超过 qint32 上限只可能来自损坏文件，夹住而不是溢出成负数
    if (count > static_cast<UINT>(std::numeric_limits<qint32>::max()))
    {
        qCWarning(lcShellIcons) << "图标数量异常（" << count << "），按 qint32 上限处理" << path;
        return std::numeric_limits<qint32>::max();
    }
    return static_cast<qint32>(count);
}

/**
 * @brief HICON 句柄守卫：作用域结束时销毁非空句柄。
 * @note 析构与成功返回共用同一条清理路径，避免每个调用点手写 DestroyIcon 漏掉。
 */
struct IconHandleGuard
{
    HICON large{nullptr};  ///< large 图标句柄
    HICON small{nullptr};  ///< small 图标句柄

    ~IconHandleGuard()
    {
        if (large != nullptr)
        {
            ::DestroyIcon(large);
        }
        if (small != nullptr)
        {
            ::DestroyIcon(small);
        }
    }
};

/**
 * @brief 把 HICON 转成 QIcon（不销毁句柄，由 IconHandleGuard 负责）。
 * @param handle 图标句柄，可为空。
 * @param path 原始 Qt 路径，仅用于日志。
 * @return 图标；句柄为空、解码失败或位图转换失败时返回空 QIcon 并记日志。
 * @note 透明区域由图标自带 alpha 或 AND 掩码给出，贴到 dock 背景上不会出现黑底；
 *       旧式图标没有 alpha 通道时只记 debug，结果仍然可用。
 */
QIcon iconFromHicon(HICON handle, const QString& path)
{
    if (handle == nullptr)
    {
        return QIcon();
    }
    const QImage image = QImage::fromHICON(handle);
    if (image.isNull())
    {
        qCWarning(lcShellIcons) << "图标解码失败（QImage::fromHICON）" << path;
        return QIcon();
    }
    if (!image.hasAlphaChannel())
    {
        qCDebug(lcShellIcons) << "图标没有 alpha 通道（旧式图标，按掩码合成）" << path;
    }
    // QPixmap 需要 GUI 线程与 QGuiApplication：转换失败时返回空图标而不是静默成功
    const QPixmap pixmap = QPixmap::fromImage(image);
    if (pixmap.isNull())
    {
        qCWarning(lcShellIcons) << "图标位图转换失败（需在 GUI 线程调用）" << path;
        return QIcon();
    }
    return QIcon(pixmap);
}

/**
 * @brief 提取第 index 个图标（调用方保证 index >= 0 且路径已校验）。
 * @param widePath 已转好的本地路径。
 * @param path 原始 Qt 路径，仅用于日志。
 * @param index 图标索引。
 * @return 图标；索引越界、shell 提取失败或 HICON 解码失败时返回空 QIcon 并记 qCWarning。
 */
QIcon extractIconAt(const std::wstring& widePath, const QString& path, qint32 index)
{
    HICON large = nullptr;
    HICON small = nullptr;
    // nIcons = 1：只取一组；两个出参都请求，large 缺失时还能拿 small 兜底
    const UINT extracted = ::ExtractIconExW(widePath.c_str(), index, &large, &small, 1);
    const IconHandleGuard guard{large, small};

    if (large != nullptr)
    {
        const QIcon icon = iconFromHicon(large, path);
        if (!icon.isNull())
        {
            return icon;
        }
    }
    if (small != nullptr)
    {
        // 个别资源只带小图标：退回 16×16，至少不把「有这个图标」报成失败
        const QIcon icon = iconFromHicon(small, path);
        if (!icon.isNull())
        {
            return icon;
        }
    }

    // 成功时返回 2（large + small 两个句柄），越界返回 0 且句柄为空，
    // 打不开文件时返回 0xFFFFFFFF：三种情况都在这里落成同一条日志
    qCWarning(lcShellIcons) << "图标提取失败" << path << "索引" << index << "ExtractIconExW 返回"
                            << static_cast<quint32>(extracted);
    return QIcon();
}
}  // namespace

qint32 shellIconCount(const QString& path)
{
    if (!isIconSourceFile(path))
    {
        return 0;
    }
    return iconCountOf(nativePath(path), path);
}

QIcon shellIconAt(const QString& path, qint32 index)
{
    if (index < 0)
    {
        // 负索引在 ExtractIconExW 里是「资源 ID 起点」，不是倒数第几个：
        // 不挡掉的话 shellIconAt(path, -1) 会悄悄取到 1 号资源，与调用方的预期相反
        qCDebug(lcShellIcons) << "拒绝负索引" << path << index;
        return QIcon();
    }
    if (!isIconSourceFile(path))
    {
        return QIcon();
    }
    return extractIconAt(nativePath(path), path, index);
}

QList<QIcon> shellIcons(const QString& path, qsizetype limit)
{
    if (limit <= 0)
    {
        return {};
    }
    if (!isIconSourceFile(path))
    {
        return {};
    }

    const std::wstring widePath = nativePath(path);
    const qint32 total = iconCountOf(widePath, path);
    if (total <= 0)
    {
        return {};
    }

    // 夹上限：调用方要 1000 个也只是白白解码上百张大图标
    const qint32 wanted = static_cast<qint32>(std::min(limit, kShellIconBatchLimit));
    const qint32 last = std::min(total, wanted);
    QList<QIcon> icons;
    icons.reserve(last);
    for (qint32 index = 0; index < last; ++index)
    {
        QIcon icon = extractIconAt(widePath, path, index);
        if (!icon.isNull())
        {
            // 只收提取成功的图标；失败的索引已经在 extractIconAt 里记过日志
            icons.append(std::move(icon));
        }
    }
    return icons;
}

QIcon shellIconWithoutOverlays(const QString& path)
{
    if (!isIconSourceFile(path))
    {
        return QIcon();
    }

    const std::wstring widePath = nativePath(path);
    SHFILEINFOW info{};
    // 不能直接要 SHGFI_ICON：SHGetFileInfo 对快捷方式有特殊处理，**无论是否传
    // SHGFI_ADDOVERLAYS** 都会把快捷方式箭头合成进返回的 HICON（Raymond Chen 的说明：
    // https://devblogs.microsoft.com/oldnewthing/20110127-00/?p=11653/）。
    // 因此只取「系统图像列表 + 图标索引」：覆盖图标是单独一张 overlay 图像列表，
    // 拿到基础图标后用 ImageList_GetIcon 取出，不会带上箭头。
    // SHGFI_SYSICONINDEX 的返回值是 HIMAGELIST，必须与 SHGFI_LARGEICON 搭配使用。
    // 同理不能带 SHGFI_USEFILEATTRIBUTES——它按扩展名返回通用图标，不再解析快捷方式目标。
    // cbFileInfo 是 UINT，sizeof 是 size_t，必须显式收窄（/W4 /WX）。
    const DWORD_PTR result =
        ::SHGetFileInfoW(widePath.c_str(), 0, &info, static_cast<UINT>(sizeof(info)),
                         SHGFI_SYSICONINDEX | SHGFI_LARGEICON);
    const HIMAGELIST imageList = reinterpret_cast<HIMAGELIST>(result);
    if (imageList == nullptr || info.iIcon < 0)
    {
        qCWarning(lcShellIcons) << "图标提取失败（SHGetFileInfoW 未返回系统图像列表）" << path;
        return QIcon();
    }

    // ILD_NORMAL：只取基础图像，不叠加 overlay；HICON 由 IconHandleGuard 负责销毁
    HICON handle = ::ImageList_GetIcon(imageList, info.iIcon, ILD_NORMAL);
    if (handle == nullptr)
    {
        qCWarning(lcShellIcons) << "图标提取失败（ImageList_GetIcon）" << path;
        return QIcon();
    }
    const IconHandleGuard guard{handle, nullptr};
    return iconFromHicon(handle, path);
}
}  // namespace my_dock::win
