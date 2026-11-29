/**
 * @file   HotkeyText.hpp
 * @brief  快捷键文本的解析与规范化（只用 QtCore，不依赖 QtGui）。
 *
 * @details
 * 配置里的快捷键存成 `QKeySequence::PortableText` 文本（如 `Alt+D`），空串表示禁用
 * （契约见 [docs/widget-host.md] §9）。这里实现一份**保守**的 PortableText 子集解析：
 *
 * - 修饰键（大小写不敏感、顺序任意、重复无害）：Ctrl（也接受 Control）、Alt、Shift、
 *   Meta（也接受 Win / Super）；
 * - 键名：A–Z、0–9、F1–F24，以及 Space、Tab、Esc、Backspace、Return、Ins、Del、
 *   Home、End、Left、Right、Up、Down、PgUp、PgDown、Pause、Print、Menu（同时接受
 *   Escape / Insert / Delete / PageUp / PageDown 这些常见写法）。
 *
 * 别名一律折算到唯一规范写法，保证「同一个热键只有一种落盘文本」：
 * `Enter` → `Return`、`Delete` → `Del`、`Backtab` → `Shift+Tab`。
 *
 * 之所以不用 `QKeySequence`：它属于 QtGui，而 `core/` 刻意只依赖 QtCore（配置与模型层
 * 不引入 GUI 依赖）。这里的键名集合刻意与 `win::GlobalHotkey` 能换算成 `VK_*` 的键对齐，
 * 因此「DockModel 认为合法」与「运行期能注册」是同一套口径；真正的注册仍由
 * `win::GlobalHotkey::toNative()` 用 `QKeySequence` 再校验一次。
 *
 * 规范化输出：修饰键按 `Ctrl+Alt+Shift+Meta` 顺序、键名用规范写法，拼成 `Ctrl+Alt+D`。
 * 规范写法都是 `QKeySequence::fromString()` 能解析回来的名字（有用例守着这一点）。
 *
 * @note 全部函数都是 `inline`：`core/` 的源码由多个目标各自编译，这样不必新增编译单元、
 *       也不必改任何 CMake 文件。
 */
#pragma once

#include <QChar>
#include <QList>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <array>

#include <QLatin1Char>
#include <QLatin1StringView>

#include "core/DockSettings.hpp"

namespace my_dock::core
{
/// 快捷键动作数，与 `HotkeySettings` 的字段个数一致。
constexpr qsizetype kHotkeyCount = 7;

/**
 * @brief 一条快捷键文本的解析结果。
 */
enum class HotkeyTextState : qint32
{
    Disabled = 0,  ///< 空串：合法，表示禁用该动作
    Valid = 1,     ///< 解析成功，规范化文本已写入输出参数
    Invalid = 2,   ///< 非空但无法解析，调用方应回落到默认值
};

namespace hotkey_text_detail
{
/// 修饰键位掩码：Ctrl。
constexpr qint32 kModifierCtrl = 1;
/// 修饰键位掩码：Alt。
constexpr qint32 kModifierAlt = 2;
/// 修饰键位掩码：Shift。
constexpr qint32 kModifierShift = 4;
/// 修饰键位掩码：Meta（Windows 键）。
constexpr qint32 kModifierMeta = 8;
/// 一段快捷键最多几个 token：4 个修饰键 + 1 个键。
constexpr qsizetype kMaxTokens = 5;
/// 功能键编号范围：F1–F24。
constexpr qint32 kMinFunctionKey = 1;
constexpr qint32 kMaxFunctionKey = 24;

/**
 * @brief 修饰键的写法表。
 */
struct ModifierAlias
{
    const char* alias;  ///< 小写写法
    qint32 bit;         ///< 对应的位掩码
};

/**
 * @brief 具名键的写法表：第一个是规范写法，后面是额外接受的别名。
 */
struct KeyAlias
{
    const char* alias;      ///< 可接受的写法（比较时忽略大小写）
    const char* canonical;  ///< 规范化后的写法，必须能被 QKeySequence 解析
};

/// 修饰键写法表。
constexpr std::array<ModifierAlias, 7> kModifierAliases = {{
    {"ctrl", kModifierCtrl},
    {"control", kModifierCtrl},
    {"alt", kModifierAlt},
    {"shift", kModifierShift},
    {"meta", kModifierMeta},
    {"win", kModifierMeta},
    {"super", kModifierMeta},
}};

/// 具名键写法表。
/// @note 别名一律折算到唯一规范写法：`Enter` → `Return`、`Delete` → `Del` 等。
///       `Backtab` 不在这张表里——它在 Qt 里等价于 `Shift+Tab`（同一个 `VK_TAB + MOD_SHIFT`），
///       由 `parseHotkeyText()` 单独处理成 `Shift+Tab`，否则同一组合会有两种落盘写法。
constexpr std::array<KeyAlias, 25> kKeyAliases = {{
    {"space", "Space"},
    {"tab", "Tab"},
    {"esc", "Esc"},
    {"escape", "Esc"},
    {"backspace", "Backspace"},
    {"return", "Return"},
    {"enter", "Return"},
    {"ins", "Ins"},
    {"insert", "Ins"},
    {"del", "Del"},
    {"delete", "Del"},
    {"home", "Home"},
    {"end", "End"},
    {"left", "Left"},
    {"right", "Right"},
    {"up", "Up"},
    {"down", "Down"},
    {"pgup", "PgUp"},
    {"pageup", "PgUp"},
    {"pgdown", "PgDown"},
    {"pagedown", "PgDown"},
    {"pause", "Pause"},
    {"print", "Print"},
    {"menu", "Menu"},
    {"spacebar", "Space"},
}};

/**
 * @brief 忽略大小写比较一个 token 与一个 ASCII 名字。
 * @param token 待比较的 token。
 * @param name 小写 ASCII 名字。
 * @return 相等返回 true。
 */
inline bool equalsIgnoreCase(QStringView token, const char* name)
{
    return token.compare(QLatin1StringView(name), Qt::CaseInsensitive) == 0;
}

/**
 * @brief 把 token 换算成规范化后的键名。
 * @param token 用户写的键名 token（已去掉修饰键）。
 * @return 规范键名；不是受支持的键时返回空串。
 */
inline QString canonicalKeyToken(QStringView token)
{
    if (token.isEmpty())
    {
        return {};
    }
    for (const KeyAlias& alias : kKeyAliases)
    {
        if (equalsIgnoreCase(token, alias.alias))
        {
            return QString::fromLatin1(alias.canonical);
        }
    }

    // 单个字母或数字：Qt 与 Win32 的键值一致，规范写法就是大写形式
    if (token.size() == 1)
    {
        const QChar upper = token.at(0).toUpper();
        const ushort code = upper.unicode();
        if ((code >= static_cast<ushort>('A') && code <= static_cast<ushort>('Z')) ||
            (code >= static_cast<ushort>('0') && code <= static_cast<ushort>('9')))
        {
            return QString(upper);
        }
        return {};
    }

    // F1–F24：F0 / F25 与其他后缀一律拒绝，"F01" 这类带前导零的写法会被规范化成 F1
    if (token.at(0).toUpper().unicode() == u'F')
    {
        bool ok = false;
        const qint32 number = token.mid(1).toInt(&ok);
        if (ok && number >= kMinFunctionKey && number <= kMaxFunctionKey)
        {
            return QStringLiteral("F%1").arg(number);
        }
    }
    return {};
}

/**
 * @brief 把 token 换算成修饰键位掩码。
 * @param token 待识别的 token。
 * @return 位掩码；不是受支持的修饰键时返回 0。
 */
inline qint32 modifierBitOf(QStringView token)
{
    for (const ModifierAlias& alias : kModifierAliases)
    {
        if (equalsIgnoreCase(token, alias.alias))
        {
            return alias.bit;
        }
    }
    return 0;
}
}  // namespace hotkey_text_detail

/**
 * @brief 解析一条快捷键文本并给出规范化写法。
 * @param text 配置里的原始文本，允许首尾空白。
 * @param canonicalText 可选输出：`Valid` 时写入规范化文本，其余情况清空。
 * @return 解析结果：禁用（空串）、合法、无法解析。
 * @note 纯函数，不碰任何配置与系统状态。
 */
inline HotkeyTextState parseHotkeyText(const QString& text, QString* canonicalText)
{
    if (canonicalText != nullptr)
    {
        canonicalText->clear();
    }

    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return HotkeyTextState::Disabled;
    }

    const QList<QStringView> tokens = QStringView(trimmed).split(QLatin1Char('+'));
    if (tokens.size() > hotkey_text_detail::kMaxTokens)
    {
        return HotkeyTextState::Invalid;
    }

    // 最后一个 token 是键，其余必须都是修饰键；任何一个认不出来就算非法
    qint32 bits = 0;
    for (qsizetype index = 0; index + 1 < tokens.size(); ++index)
    {
        const qint32 bit = hotkey_text_detail::modifierBitOf(tokens.at(index));
        if (bit == 0)
        {
            return HotkeyTextState::Invalid;
        }
        bits |= bit;
    }

    // Backtab 是 Qt 给 Shift+Tab 起的名字（与 win::GlobalHotkey::toNative 的换算一致），
    // 统一折成 Shift+Tab，避免「Alt+Backtab」与「Alt+Shift+Tab」两种写法指同一个热键
    QString keyName;
    if (hotkey_text_detail::equalsIgnoreCase(tokens.last(), "backtab"))
    {
        bits |= hotkey_text_detail::kModifierShift;
        keyName = QStringLiteral("Tab");
    }
    else
    {
        keyName = hotkey_text_detail::canonicalKeyToken(tokens.last());
    }
    if (keyName.isEmpty())
    {
        return HotkeyTextState::Invalid;
    }

    if (canonicalText != nullptr)
    {
        // 修饰键固定顺序输出，保证同一组合只有一种落盘写法
        QString canonical;
        if ((bits & hotkey_text_detail::kModifierCtrl) != 0)
        {
            canonical += QStringLiteral("Ctrl+");
        }
        if ((bits & hotkey_text_detail::kModifierAlt) != 0)
        {
            canonical += QStringLiteral("Alt+");
        }
        if ((bits & hotkey_text_detail::kModifierShift) != 0)
        {
            canonical += QStringLiteral("Shift+");
        }
        if ((bits & hotkey_text_detail::kModifierMeta) != 0)
        {
            canonical += QStringLiteral("Meta+");
        }
        canonical += keyName;

        // 只有修饰键、没有键的输入已经在上面被拒绝，这里不会拼出 "Ctrl+"
        *canonicalText = canonical;
    }
    return HotkeyTextState::Valid;
}

/**
 * @brief 按动作下标读出快捷键文本。
 * @param settings 快捷键设置。
 * @param index 动作下标，0 起，顺序与 `win::HotkeyAction` 的枚举值一致。
 * @return PortableText 文本；下标越界时返回空串。
 */
inline QString hotkeyFieldText(const HotkeySettings& settings, qsizetype index)
{
    switch (index)
    {
        case 0:
            return settings.toggleDock;
        case 1:
            return settings.launchPad;
        case 2:
            return settings.toggleWidgets;
        case 3:
            return settings.toggleDesktopIcons;
        case 4:
            return settings.powerMenu;
        case 5:
            return settings.systemSettings;
        case 6:
            return settings.openSettings;
        default:
            return {};
    }
}

/**
 * @brief 按动作下标写入快捷键文本。
 * @param settings 目标设置，必须非空。
 * @param index 动作下标，0 起。
 * @param text 新文本；空串表示禁用。
 * @note 下标越界时静默忽略。
 */
inline void setHotkeyFieldText(HotkeySettings* settings, qsizetype index, const QString& text)
{
    if (settings == nullptr)
    {
        return;
    }
    switch (index)
    {
        case 0:
            settings->toggleDock = text;
            break;
        case 1:
            settings->launchPad = text;
            break;
        case 2:
            settings->toggleWidgets = text;
            break;
        case 3:
            settings->toggleDesktopIcons = text;
            break;
        case 4:
            settings->powerMenu = text;
            break;
        case 5:
            settings->systemSettings = text;
            break;
        case 6:
            settings->openSettings = text;
            break;
        default:
            break;
    }
}

/**
 * @brief 取某个动作的默认快捷键文本。
 * @param index 动作下标，0 起。
 * @return `HotkeySettings` 的成员初始值；电源菜单与系统设置的默认值是空串。
 * @note 默认值只有 `HotkeySettings` 一处事实来源，这里不另抄一份文本。
 */
inline QString hotkeyDefaultText(qsizetype index)
{
    const HotkeySettings defaults;
    return hotkeyFieldText(defaults, index);
}

/**
 * @brief 取某个动作在 `settings.hotkeys` 子对象里的 JSON 键名。
 * @param index 动作下标，0 起。
 * @return 形如 `toggleDock` 的 camelCase 键名；下标越界时返回空串。
 * @note 顺序必须与 `hotkeyFieldText()` 一致，否则读写的不是同一个字段。
 */
inline QString hotkeyJsonKey(qsizetype index)
{
    switch (index)
    {
        case 0:
            return QStringLiteral("toggleDock");
        case 1:
            return QStringLiteral("launchPad");
        case 2:
            return QStringLiteral("toggleWidgets");
        case 3:
            return QStringLiteral("toggleDesktopIcons");
        case 4:
            return QStringLiteral("powerMenu");
        case 5:
            return QStringLiteral("systemSettings");
        case 6:
            return QStringLiteral("openSettings");
        default:
            return {};
    }
}

#ifdef MYDOCK_TESTING
/**
 * @brief 列出全部规范键名（**仅测试目标可见**）。
 * @return 受支持的键名（含具名键、字母、数字与 F1–F24）。
 * @note 用例用它断言「DockModel 落盘的规范键名」都能被 `QKeySequence::fromString()` 解析回来。
 *       生产代码不需要这份清单，所以用 MYDOCK_TESTING 门控，不在生产头文件里导出测试辅助
 *       （与 LaunchPadModel 等测试专用 API 的门控约定一致）。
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
#endif  // MYDOCK_TESTING
}  // namespace my_dock::core
