/**
 * @file   TestShortcut.hpp
 * @brief  测试专用的 .lnk 创建工具。
 *
 * @details
 * 快捷方式相关用例需要真实 `.lnk` 文件才能验证「取目标图标」「按目标解析图标索引」等行为，
 * 但生产代码 `win::Shortcut` 只读不写。这里用 `IShellLinkW` + `IPersistFile` 造一个指向
 * 指定文件的快捷方式，供 win 与 ui 的 widget 用例共用，避免每个用例各写一份 COM 代码。
 *
 * @note 只能在 Windows 上编译（项目本身只支持 Windows）。调用方负责后续清理临时文件：
 *       通常把 shortcutPath 放在 `QTemporaryDir` 里。
 * @warning 创建前会自行按 STA 初始化 COM 并在结束时成对释放；若线程已是 MTA
 *          （`RPC_E_CHANGED_MODE`）则不释放但照常使用 ShellLink。
 */
#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>
#include <array>

// clang-format off
// 系统头文件必须按依赖顺序单独引入，且不能被 clang-format 重排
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

namespace my_dock::test
{
/**
 * @brief 创建一个指向 target 的本地 .lnk。
 * @param target 快捷方式指向的文件（必须已存在）。
 * @param shortcutPath 要创建的 .lnk 路径。
 * @return 创建成功返回 shortcutPath，失败返回空串。
 * @note `SetPath` 与 `Save` 都检查 HRESULT，并用 `GetPath` 回读比对目标路径：任一环节失败
 *       都返回空串，调用方据此 QSKIP，避免拿「空目标快捷方式」的默认图标假绿。
 * @note 文件后缀建议用大写 `.LNK`：个别安全软件只拦截小写后缀的快捷方式创建，
 *       而 Windows 的扩展名匹配不区分大小写，不影响被测逻辑。
 */
inline QString createShortcut(const QString& target, const QString& shortcutPath)
{
    const HRESULT comResult = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    QString result;
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(&link))))
    {
        const QString nativeTarget = QDir::toNativeSeparators(target);
        // SetPath 失败时 Save 仍可能写出空目标 .lnk，必须把设置结果纳入成功判定
        if (SUCCEEDED(link->SetPath(reinterpret_cast<LPCWSTR>(nativeTarget.utf16()))))
        {
            IPersistFile* file = nullptr;
            if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))))
            {
                const QString nativeLink = QDir::toNativeSeparators(shortcutPath);
                if (SUCCEEDED(file->Save(reinterpret_cast<LPCOLESTR>(nativeLink.utf16()), TRUE)))
                {
                    // 回读目标路径：只有确实指向 target 的快捷方式才有测试价值
                    std::array<wchar_t, MAX_PATH> readBack{};
                    if (link->GetPath(readBack.data(), static_cast<int>(readBack.size()), nullptr,
                                      0) == S_OK)
                    {
                        const QString saved =
                            QDir::fromNativeSeparators(QString::fromWCharArray(readBack.data()));
                        const QString savedCanonical = QFileInfo(saved).canonicalFilePath();
                        const QString targetCanonical = QFileInfo(target).canonicalFilePath();
                        // Windows 路径大小写不敏感，canonical 会保留各自的大小写写法
                        if (!savedCanonical.isEmpty() &&
                            savedCanonical.compare(targetCanonical, Qt::CaseInsensitive) == 0)
                        {
                            result = shortcutPath;
                        }
                    }
                }
                file->Release();
            }
        }
        link->Release();
    }

    // S_FALSE 表示当前线程已经以 STA 初始化过，同样需要成对 CoUninitialize
    if (SUCCEEDED(comResult))
    {
        ::CoUninitialize();
    }
    return QFileInfo(result).isFile() ? result : QString();
}
}  // namespace my_dock::test
