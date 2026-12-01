/**
 * @file   HotkeyKeyNames.hpp
 * @brief  测试专用：列出全部规范键名（生产代码不需要，因此不放在 `src/core/HotkeyText.hpp`）。
 *
 * @details
 * 用例用它断言「DockModel 落盘的规范键名」都能被 `QKeySequence::fromString()` 解析回来。
 * 数据来自 `core::HotkeyText.hpp` 里的别名表（公开的 `hotkey_text_detail` 命名空间），
 * 因此这里不需要任何友元，也不用改生产头。
 */
#pragma once

#include <QList>
#include <QString>

#include "core/HotkeyText.hpp"

namespace my_dock::core
{
/**
 * @brief 列出全部规范键名（仅测试目标使用）。
 * @return 受支持的键名（含具名键、字母、数字与 F1–F24）。
 */
inline QList<QString> hotkeyKeyNames()
{
    const QString letters = QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    const QString digits = QStringLiteral("0123456789");

    QList<QString> names;
    names.reserve(hotkey_text_detail::kKeyAliases.size() + letters.size() + digits.size() +
                  hotkey_text_detail::kMaxFunctionKey);
    for (const hotkey_text_detail::KeyAlias& alias : hotkey_text_detail::kKeyAliases)
    {
        const QString name = QString::fromLatin1(alias.canonical);
        if (!names.contains(name))
        {
            names.append(name);
        }
    }
    for (const QChar& letter : letters)
    {
        names.append(QString(letter));
    }
    for (const QChar& digit : digits)
    {
        names.append(QString(digit));
    }
    for (qint32 number = hotkey_text_detail::kMinFunctionKey;
         number <= hotkey_text_detail::kMaxFunctionKey; ++number)
    {
        names.append(QStringLiteral("F%1").arg(number));
    }
    return names;
}
}  // namespace my_dock::core
