/**
 * @file   AutoStart.cpp
 * @brief  开机自启动的 Win32 注册表实现。
 *
 * @details
 * 全部读写都走 `RegGetValueW` / `RegCreateKeyExW` + `RegSetValueExW` / `RegDeleteValueW`，
 * 根键固定 `HKEY_CURRENT_USER`：改当前用户的自启动项不需要提权，也不会影响其他账户。
 * 注册表 API 的错误码统一换成中文提示，避免上层只拿到一个数字。
 *
 * @note 查询区分「没有这个值」（`Disabled`）与「读失败」（`Error`）：前者是正常状态，
 *       后者说明注册表被策略/安全软件挡住，上层不能当成「没开」。
 */
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QString>

#include "core/PathText.hpp"
#include "win/system/AutoStart.hpp"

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

#include <string>

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcAutoStart, "mydock.win.autostart")

namespace
{
/**
 * @brief 本模块的翻译上下文。
 * @return 固定的上下文名：本文件是自由函数集合，没有 `tr()` 可用。
 */
const char* translateContext()
{
    return "my_dock::win::AutoStart";
}

/**
 * @brief 把 Win32 错误码转成可读的中文提示。
 * @param code Win32 错误码（注册表 API 的 `LSTATUS`）。
 * @return `系统错误文本（错误码 N）`；系统没有对应文本时只给错误码。
 */
QString systemErrorText(DWORD code)
{
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPWSTR>(&buffer),
        0, nullptr);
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
    return QCoreApplication::translate(translateContext(), "%1（错误码 %2）").arg(text).arg(code);
}

/**
 * @brief 给路径加双引号，作为 Run 项的命令行。
 * @param path exe 绝对路径。
 * @return 首尾各一个双引号；路径分隔符统一成 Windows 原生反斜杠。
 * @note Run 的值按命令行解析：路径带空格时不加引号会被拆成多个参数。
 */
QString quotedCommand(const QString& path)
{
    return QStringLiteral("\"") + core::toUserPath(path) + QStringLiteral("\"");
}

/**
 * @brief 取实际生效的注册表子键。
 * @param target 调用方给的目标，`subKey` 为空表示用生产路径。
 * @return 子键文本。
 */
QString resolvedSubKey(const AutoStartTarget& target)
{
    return target.subKey.isEmpty() ? autoStartSubKey() : target.subKey;
}

/**
 * @brief 取实际生效的值名。
 * @param target 调用方给的目标，`valueName` 为空表示用生产值名。
 * @return 值名文本。
 */
QString resolvedValueName(const AutoStartTarget& target)
{
    return target.valueName.isEmpty() ? autoStartValueName() : target.valueName;
}

/**
 * @brief 取实际生效的命令行。
 * @param target 调用方给的目标，`command` 为空表示由当前 exe 生成。
 * @return 命令行文本。
 */
QString resolvedCommand(const AutoStartTarget& target)
{
    return target.command.isEmpty() ? autoStartCommand() : target.command;
}

/**
 * @brief 写出参错误文本。
 * @param error 可选出参，可以为 nullptr。
 * @param text 要写入的文本；空串表示清空。
 */
void writeError(QString* error, const QString& text)
{
    if (error != nullptr)
    {
        *error = text;
    }
}

/**
 * @brief 读注册表里存的自启动命令行。
 * @param subKey 注册表子键。
 * @param valueName 值名。
 * @param command 成功时写入实际命令行。
 * @param error 失败时的中文原因。
 * @return 值不存在返回 `Disabled`；读到返回 `Enabled`（路径是否过期由调用方比较）；
 *         读失败返回 `Error`。
 */
AutoStartState readCommand(const QString& subKey, const QString& valueName, QString* command,
                           QString* error)
{
    const std::wstring keyPath = subKey.toStdWString();
    const std::wstring name = valueName.toStdWString();

    // 第一次只问长度（含结尾 NUL），第二次才取数据：值长度没有上限，不能猜一个固定缓冲
    DWORD size = 0;
    LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, keyPath.c_str(), name.c_str(), RRF_RT_REG_SZ,
                                  nullptr, nullptr, &size);
    if (status == ERROR_FILE_NOT_FOUND)
    {
        return AutoStartState::Disabled;
    }
    if (status != ERROR_SUCCESS)
    {
        writeError(error, QCoreApplication::translate(translateContext(), "读取自启动项失败：%1")
                              .arg(systemErrorText(status)));
        return AutoStartState::Error;
    }

    // 畸形 REG_SZ 的字节数可能是奇数（注册表不强制 2 字节对齐），多留一个 wchar
    // 才能保证第二次调用的缓冲容量一定不小于它要写入的 size 字节
    std::wstring buffer(static_cast<size_t>(size / sizeof(wchar_t) + 1), L'\0');
    status = RegGetValueW(HKEY_CURRENT_USER, keyPath.c_str(), name.c_str(), RRF_RT_REG_SZ, nullptr,
                          buffer.data(), &size);
    if (status != ERROR_SUCCESS)
    {
        writeError(error, QCoreApplication::translate(translateContext(), "读取自启动项失败：%1")
                              .arg(systemErrorText(status)));
        return AutoStartState::Error;
    }
    if (command != nullptr)
    {
        *command = QString::fromWCharArray(buffer.c_str());
    }
    return AutoStartState::Enabled;
}
}  // namespace

QString autoStartSubKey()
{
    return QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Run");
}

QString autoStartValueName()
{
    return QStringLiteral("my_dock");
}

QString autoStartCommand()
{
    return quotedCommand(QCoreApplication::applicationFilePath());
}

AutoStartState queryAutoStart(const AutoStartTarget& target, QString* registeredCommand,
                              QString* error)
{
    writeError(error, QString());
    if (registeredCommand != nullptr)
    {
        registeredCommand->clear();
    }

    QString command;
    const AutoStartState state =
        readCommand(resolvedSubKey(target), resolvedValueName(target), &command, error);
    if (state != AutoStartState::Enabled)
    {
        return state;
    }
    if (registeredCommand != nullptr)
    {
        *registeredCommand = command;
    }
    // 同一路径只是大小写不同时不必重写注册表，所以比较不区分大小写
    if (QString::compare(command, resolvedCommand(target), Qt::CaseInsensitive) == 0)
    {
        return AutoStartState::Enabled;
    }
    return AutoStartState::StalePath;
}

bool setAutoStart(bool enabled, const AutoStartTarget& target, QString* error)
{
    writeError(error, QString());
    const std::wstring keyPath = resolvedSubKey(target).toStdWString();
    const std::wstring name = resolvedValueName(target).toStdWString();

    if (!enabled)
    {
        HKEY key = nullptr;
        LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, KEY_SET_VALUE, &key);
        if (status == ERROR_FILE_NOT_FOUND)
        {
            // 连 Run 子键都没有，值必然不存在：删除是幂等的
            return true;
        }
        if (status != ERROR_SUCCESS)
        {
            writeError(error,
                       QCoreApplication::translate(translateContext(), "打开自启动注册表项失败：%1")
                           .arg(systemErrorText(status)));
            return false;
        }
        status = RegDeleteValueW(key, name.c_str());
        RegCloseKey(key);
        if (status == ERROR_FILE_NOT_FOUND)
        {
            return true;
        }
        if (status != ERROR_SUCCESS)
        {
            writeError(error,
                       QCoreApplication::translate(translateContext(), "删除自启动项失败：%1")
                           .arg(systemErrorText(status)));
            return false;
        }
        qCInfo(lcAutoStart) << "autostart disabled";
        return true;
    }

    // 命令行的转换放在打开注册表句柄之前：QString 转换会分配内存、可能抛 std::bad_alloc，
    // 在句柄打开期间抛出会跳过下面的 RegCloseKey()，泄漏注册表句柄
    const QString command = resolvedCommand(target);
    const std::wstring value = command.toStdWString();
    HKEY key = nullptr;
    LSTATUS status =
        RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                        KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr);
    if (status != ERROR_SUCCESS)
    {
        writeError(error,
                   QCoreApplication::translate(translateContext(), "创建自启动注册表项失败：%1")
                       .arg(systemErrorText(status)));
        return false;
    }
    // REG_SZ 的字节数包含结尾 NUL，按 wchar_t 宽度算
    const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    status = RegSetValueExW(key, name.c_str(), 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS)
    {
        writeError(error, QCoreApplication::translate(translateContext(), "写入自启动项失败：%1")
                              .arg(systemErrorText(status)));
        return false;
    }
    qCInfo(lcAutoStart).noquote() << "autostart enabled:" << command;
    return true;
}

bool applyAutoStart(bool enabled, QString* error)
{
    return setAutoStart(enabled, AutoStartTarget{}, error);
}
}  // namespace my_dock::win
