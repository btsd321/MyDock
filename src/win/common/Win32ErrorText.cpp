/**
 * @file   Win32ErrorText.cpp
 * @brief  Win32 错误码与 HRESULT 可读文本的实现。
 *
 * @details 系统错误文本按 `LANG_NEUTRAL` 取，跟随系统界面语言；文本首尾的换行由 `trimmed()` 去掉。
 */

#include <QCoreApplication>

#include "win/common/Win32ErrorText.hpp"

// clang-format off
// windows.h 不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/**
 * @brief 本模块的翻译上下文。
 * @return 固定的上下文名：本文件是自由函数集合，没有 `tr()` 可用。
 */
const char* translateContext()
{
    return "my_dock::win::Win32ErrorText";
}
}  // namespace

QString systemErrorText(quint32 code)
{
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    QString text;
    if (length > 0 && buffer != nullptr)
    {
        text = QString::fromWCharArray(buffer, static_cast<qsizetype>(length)).trimmed();
    }
    if (buffer != nullptr)
    {
        LocalFree(buffer);
    }
    if (text.isEmpty())
    {
        return QCoreApplication::translate(translateContext(), "错误码 %1").arg(code);
    }
    // 一次替换两个占位符：链式 .arg() 会重扫已插入的系统文本，把文本里的 %1 当成占位符
    return QCoreApplication::translate(translateContext(), "%1（错误码 %2）")
        .arg(text, QString::number(code));
}

QString hresultHex(qint32 result)
{
    return QStringLiteral("0x%1").arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0'));
}
}  // namespace my_dock::win
