/**
 * @file   GlobalHotkey.cpp
 * @brief  全局快捷键的 Win32 实现：键码换算、注册/注销与 WM_HOTKEY 分发。
 *
 * @details
 * 键码换算分两层：`Qt::Key` ↔ `VK_*`（虚拟键码）与 `Qt::KeyboardModifiers` ↔ `MOD_*`。
 * 只覆盖键盘上真正能当热键用的键：字母、数字、F1–F24 与导航键；
 * 符号键（`VK_OEM_*`）与键盘布局强相关，不做映射——映射错了会变成"按了没反应"，
 * 不如直接报错让用户换一个组合。
 *
 * `WM_HOTKEY` 的接收方式：`RegisterHotKey(nullptr, id, ...)` 把热键绑到**调用线程**的
 * 消息队列，系统随后把 `WM_HOTKEY` 投递到该线程；Qt 的 Windows 事件分发器会把线程消息
 * 通过 `windows_generic_MSG` 交给原生事件过滤器，因此不需要创建隐藏窗口。
 *
 * @note 注册时额外带上 `MOD_NOREPEAT`：长按组合键不再连续触发 `activated()`，
 *       与用户在设置里"按一次生效一次"的预期一致。
 *
 * @warning 全局热键在全系统范围内独占。注册 Alt+D 这类常用组合期间，浏览器与资源管理器
 *          都收不到该按键；这是契约 §9 已记录的代价，不是本模块的缺陷。
 */
#include <QCoreApplication>
#include <QLoggingCategory>
#include <QString>
#include <array>

#include "core/DockSettings.hpp"
#include "core/HotkeyText.hpp"
#include "win/input/GlobalHotkey.hpp"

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
Q_LOGGING_CATEGORY(lcHotkey, "mydock.win.hotkey")

namespace
{
/// 第一个热键 id：动作 0 用 1，便于把 0 留给"未注册"。
constexpr quint32 kFirstHotkeyId = 1;
/// 无修饰键时 `RegisterHotKey` 也接受，但那样会独占一个裸按键，界面侧应尽量要求带修饰键。
constexpr quint32 kNoModifiers = 0;

/**
 * @brief 一个 `Qt::Key` 到 `VK_*` 的固定映射项。
 */
struct KeyMapping
{
    Qt::Key key;         ///< Qt 键值
    quint32 virtualKey;  ///< 对应的虚拟键码
};

/**
 * @brief 没有算术规律的键：表格驱动，正反两个方向都用它。
 * @note 锁定键（CapsLock / NumLock / ScrollLock）刻意不在表里：把它们注册成全局热键会让
 *       该键失去原本的开关作用，属于"能按但会毁掉键盘"的组合。
 */
constexpr std::array<KeyMapping, 19> kSpecialKeys = {{
    {Qt::Key_Space, VK_SPACE},   {Qt::Key_Tab, VK_TAB},       {Qt::Key_Return, VK_RETURN},
    {Qt::Key_Enter, VK_RETURN},  {Qt::Key_Escape, VK_ESCAPE}, {Qt::Key_Backspace, VK_BACK},
    {Qt::Key_Insert, VK_INSERT}, {Qt::Key_Delete, VK_DELETE}, {Qt::Key_Home, VK_HOME},
    {Qt::Key_End, VK_END},       {Qt::Key_PageUp, VK_PRIOR},  {Qt::Key_PageDown, VK_NEXT},
    {Qt::Key_Left, VK_LEFT},     {Qt::Key_Right, VK_RIGHT},   {Qt::Key_Up, VK_UP},
    {Qt::Key_Down, VK_DOWN},     {Qt::Key_Pause, VK_PAUSE},   {Qt::Key_Print, VK_SNAPSHOT},
    {Qt::Key_Menu, VK_APPS},
}};

/**
 * @brief 判断是否是不允许单独注册的修饰键。
 * @param key Qt 键值。
 * @return 纯修饰键返回 true。
 * @note `RegisterHotKey` 需要"修饰键 + 普通键"，`Alt` 单独一个键在 Qt 里是 Key_Alt，
 *       照原样换算会得到空的虚拟键，必须在入口处拦掉并说明原因。
 */
bool isModifierKey(Qt::Key key)
{
    switch (key)
    {
        case Qt::Key_Shift:
        case Qt::Key_Control:
        case Qt::Key_Alt:
        case Qt::Key_Meta:
        case Qt::Key_AltGr:
        case Qt::Key_Super_L:
        case Qt::Key_Super_R:
        case Qt::Key_Hyper_L:
        case Qt::Key_Hyper_R:
            return true;
        default:
            return false;
    }
}

/**
 * @brief 把 Qt 键换算成虚拟键码。
 * @param key Qt 键值。
 * @return `VK_*` 虚拟键码；不支持时返回 0。
 * @note 字母与数字的 Qt 键值恰好等于 ASCII 码，与 `VK_A`–`VK_Z` / `VK_0`–`VK_9` 一致；
 *       `F1`–`F24` 在 Qt 与 Win32 里都是连续的，按偏移算。
 */
quint32 virtualKeyOf(Qt::Key key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
    {
        return static_cast<quint32>(key);
    }
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
    {
        return static_cast<quint32>(key);
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24)
    {
        const qint32 offset = static_cast<qint32>(key) - static_cast<qint32>(Qt::Key_F1);
        return static_cast<quint32>(VK_F1) + static_cast<quint32>(offset);
    }
    for (const KeyMapping& mapping : kSpecialKeys)
    {
        if (mapping.key == key)
        {
            return mapping.virtualKey;
        }
    }
    return 0;
}

/**
 * @brief 把虚拟键码换算回 Qt 键。
 * @param virtualKey `VK_*` 虚拟键码。
 * @return Qt 键值；不支持时返回 `Qt::Key_unknown`。
 */
Qt::Key keyOfVirtualKey(quint32 virtualKey)
{
    if ((virtualKey >= static_cast<quint32>('A') && virtualKey <= static_cast<quint32>('Z')) ||
        (virtualKey >= static_cast<quint32>('0') && virtualKey <= static_cast<quint32>('9')))
    {
        return static_cast<Qt::Key>(virtualKey);
    }
    if (virtualKey >= static_cast<quint32>(VK_F1) && virtualKey <= static_cast<quint32>(VK_F24))
    {
        const quint32 offset = virtualKey - static_cast<quint32>(VK_F1);
        return static_cast<Qt::Key>(static_cast<qint32>(Qt::Key_F1) + static_cast<qint32>(offset));
    }
    for (const KeyMapping& mapping : kSpecialKeys)
    {
        if (mapping.virtualKey == virtualKey)
        {
            // 回车在 Qt 里有 Key_Return / Key_Enter 两个等价键，统一取序号更靠前的那个
            return mapping.key;
        }
    }
    return Qt::Key_unknown;
}

/**
 * @brief 把 Qt 修饰键换算成 Win32 的 `MOD_*` 组合。
 * @param modifiers Qt 修饰键组合。
 * @param error 可选错误输出。
 * @return `MOD_*` 组合；遇到无法表达的修饰键（如小键盘标志）返回 0 并写错误。
 * @note Windows 键（Super / Meta）在 Qt 里是 `Qt::MetaModifier`，对应 `MOD_WIN`。
 */
quint32 winModifiersOf(Qt::KeyboardModifiers modifiers, QString* error)
{
    // 小键盘标志不是"按住了哪个修饰键"，Win32 没有对应标志位，投影后会得到错误的组合
    if (modifiers.testFlag(Qt::KeypadModifier))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("不支持带小键盘标志的快捷键，请换一个组合");
        }
        return kNoModifiers;
    }

    quint32 result = kNoModifiers;
    if (modifiers.testFlag(Qt::ShiftModifier))
    {
        result |= MOD_SHIFT;
    }
    if (modifiers.testFlag(Qt::ControlModifier))
    {
        result |= MOD_CONTROL;
    }
    if (modifiers.testFlag(Qt::AltModifier))
    {
        result |= MOD_ALT;
    }
    if (modifiers.testFlag(Qt::MetaModifier))
    {
        result |= MOD_WIN;
    }
    return result;
}

/**
 * @brief 把 Win32 的 `MOD_*` 组合换算回 Qt 修饰键。
 * @param modifiers `MOD_*` 组合。
 * @return Qt 修饰键组合；不认识的标志位（如 `MOD_NOREPEAT`）被忽略。
 */
Qt::KeyboardModifiers qtModifiersOf(quint32 modifiers)
{
    Qt::KeyboardModifiers result = Qt::NoModifier;
    if ((modifiers & MOD_SHIFT) != 0)
    {
        result |= Qt::ShiftModifier;
    }
    if ((modifiers & MOD_CONTROL) != 0)
    {
        result |= Qt::ControlModifier;
    }
    if ((modifiers & MOD_ALT) != 0)
    {
        result |= Qt::AltModifier;
    }
    if ((modifiers & MOD_WIN) != 0)
    {
        result |= Qt::MetaModifier;
    }
    return result;
}

/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 生成「快捷键 X 无法注册」的统一前缀。
 * @param sequence 按键序列。
 * @return 形如「快捷键 Ctrl+Alt+Shift+F9 」的前缀（含结尾空格）。
 */
QString hotkeyLabel(const QKeySequence& sequence)
{
    return QStringLiteral("快捷键 %1 ").arg(sequence.toString(QKeySequence::PortableText));
}
}  // namespace

QList<HotkeyAction> allHotkeyActions()
{
    static_assert(static_cast<qsizetype>(HotkeyAction::OpenSettings) + 1 == kHotkeyActionCount,
                  "HotkeyAction 的枚举值必须从 0 连续排列到 OpenSettings");
    return {
        HotkeyAction::ToggleDock,         HotkeyAction::LaunchPad, HotkeyAction::ToggleWidgets,
        HotkeyAction::ToggleDesktopIcons, HotkeyAction::PowerMenu, HotkeyAction::SystemSettings,
        HotkeyAction::OpenSettings,
    };
}

QString hotkeyActionTitle(HotkeyAction action)
{
    switch (action)
    {
        case HotkeyAction::ToggleDock:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "显示/隐藏 dock");
        case HotkeyAction::LaunchPad:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "打开启动台");
        case HotkeyAction::ToggleWidgets:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "显示/隐藏全部小部件");
        case HotkeyAction::ToggleDesktopIcons:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "显示/隐藏桌面图标");
        case HotkeyAction::PowerMenu:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "电源菜单");
        case HotkeyAction::SystemSettings:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "打开 Windows 设置");
        case HotkeyAction::OpenSettings:
            return QCoreApplication::translate("my_dock::win::GlobalHotkey", "打开 Dock 设置");
    }
    return {};
}

QString hotkeyText(const core::HotkeySettings& settings, HotkeyAction action)
{
    // 字段顺序与动作枚举一一对应，映射逻辑集中在 core::hotkeyFieldText()（QtCore-only，
    // 因为 DockModel 也要按下标读写这些字段）
    return core::hotkeyFieldText(settings, static_cast<qsizetype>(action));
}

void setHotkeyText(core::HotkeySettings* settings, HotkeyAction action, const QString& text)
{
    core::setHotkeyFieldText(settings, static_cast<qsizetype>(action), text);
}

GlobalHotkey::GlobalHotkey(QObject* parent) : QObject(parent)
{
    // 队列连接需要元类型；这里统一注册一次，调用方不必自己记住
    qRegisterMetaType<HotkeyAction>("my_dock::win::HotkeyAction");

    if (QCoreApplication* application = QCoreApplication::instance())
    {
        application->installNativeEventFilter(this);
        m_filterInstalled = true;
        qCDebug(lcHotkey) << "全局快捷键原生事件过滤器已安装";
    }
    else
    {
        qCWarning(lcHotkey) << "没有 QCoreApplication 实例，全局快捷键将收不到 WM_HOTKEY";
    }
}

GlobalHotkey::~GlobalHotkey()
{
    // 先注销热键再卸载过滤器：顺序反了会留下没有接收者的系统级热键
    unregisterAll();
    if (m_filterInstalled)
    {
        if (QCoreApplication* application = QCoreApplication::instance())
        {
            application->removeNativeEventFilter(this);
        }
        m_filterInstalled = false;
    }
}

bool GlobalHotkey::toNative(const QKeySequence& sequence, HotkeyBinding* binding, QString* error)
{
    if (binding == nullptr)
    {
        setError(error, QStringLiteral("内部错误：没有提供键码输出参数"));
        return false;
    }
    *binding = HotkeyBinding{};

    if (sequence.isEmpty())
    {
        setError(error, QStringLiteral("快捷键为空，无法注册"));
        return false;
    }
    if (sequence.count() > 1)
    {
        setError(error, QStringLiteral("不支持多段式快捷键（如 Ctrl+A, Ctrl+B）"));
        return false;
    }

    const QKeyCombination combination = sequence[0];
    Qt::Key key = combination.key();

    // Shift+Tab 在 Qt 里可能被规范化成 Key_Backtab（本身就带 Shift 语义），
    // 换算成 VK_TAB + MOD_SHIFT 才能与 Win32 的行为一致
    quint32 extraModifiers = kNoModifiers;
    if (key == Qt::Key_Backtab)
    {
        key = Qt::Key_Tab;
        extraModifiers = MOD_SHIFT;
    }

    if (isModifierKey(key))
    {
        setError(error, QStringLiteral("修饰键不能单独注册为全局快捷键"));
        return false;
    }

    const quint32 virtualKey = virtualKeyOf(key);
    if (virtualKey == 0)
    {
        setError(error, QStringLiteral("不支持的按键：%1").arg(hotkeyLabel(sequence)));
        return false;
    }

    QString modifierError;
    const quint32 modifiers = winModifiersOf(combination.keyboardModifiers(), &modifierError);
    if (!modifierError.isEmpty())
    {
        setError(error, modifierError);
        return false;
    }

    binding->virtualKey = virtualKey;
    binding->modifiers = modifiers | extraModifiers;
    return true;
}

QKeySequence GlobalHotkey::fromNative(const HotkeyBinding& binding)
{
    if (binding.virtualKey == 0)
    {
        return {};
    }
    const Qt::Key key = keyOfVirtualKey(binding.virtualKey);
    if (key == Qt::Key_unknown)
    {
        return {};
    }
    return QKeySequence(QKeyCombination(qtModifiersOf(binding.modifiers), key));
}

bool GlobalHotkey::registerHotkey(HotkeyAction action, const QKeySequence& sequence, QString* error)
{
    // 空序列 = 禁用该动作：注销成功即视为成功；注销失败要如实回报（默认值不等于「已禁用」）
    if (sequence.isEmpty())
    {
        if (unregisterHotkey(action))
        {
            return true;
        }
        setError(
            error,
            QStringLiteral("%1无法禁用：注销失败，请重启后再试").arg(hotkeyActionTitle(action)));
        return false;
    }

    HotkeyBinding binding;
    if (!toNative(sequence, &binding, error))
    {
        return false;
    }

    for (auto it = m_registrations.cbegin(); it != m_registrations.cend(); ++it)
    {
        if (it.key() == action || it.value().binding != binding)
        {
            continue;
        }
        const QString message = QStringLiteral("%1已被「%2」占用，请换一个组合")
                                    .arg(hotkeyLabel(sequence), hotkeyActionTitle(it.key()));
        setError(error, message);
        qCWarning(lcHotkey) << message;
        return false;
    }

    const bool hadPrevious = m_registrations.contains(action);
    const Registration previous = hadPrevious ? m_registrations.value(action) : Registration{};
    if (hadPrevious)
    {
        // 同一动作换键：先注销旧 id，否则 RegisterHotKey 会撞上「id 已存在」而失败。
        // 注销失败时直接放弃本次改键：系统里旧热键还在，用同一个 id 再注册一定失败，
        // 强行往下走只会白丢一次注册机会。
        if (!unregisterHotkey(action))
        {
            const QString message = QStringLiteral("%1无法更换：旧快捷键注销失败，请重启后再试")
                                        .arg(hotkeyActionTitle(action));
            setError(error, message);
            qCWarning(lcHotkey) << message;
            return false;
        }
    }

    const quint32 id = hotkeyId(action);
    const UINT modifiers = static_cast<UINT>(binding.modifiers | MOD_NOREPEAT);
    const UINT virtualKey = static_cast<UINT>(binding.virtualKey);
    if (::RegisterHotKey(nullptr, static_cast<qint32>(id), modifiers, virtualKey) == FALSE)
    {
        const DWORD code = ::GetLastError();
        QString message;
        if (code == ERROR_HOTKEY_ALREADY_REGISTERED)
        {
            message = QStringLiteral("%1已被其他程序占用，请换一个组合").arg(hotkeyLabel(sequence));
        }
        else
        {
            message =
                QStringLiteral("%1注册失败（错误码 %2）").arg(hotkeyLabel(sequence)).arg(code);
        }
        setError(error, message);
        qCWarning(lcHotkey) << message;

        // 尽力把旧注册恢复回来：不回滚的话用户改键失败一次就丢了原来的热键
        if (hadPrevious)
        {
            const UINT previousModifiers =
                static_cast<UINT>(previous.binding.modifiers | MOD_NOREPEAT);
            if (::RegisterHotKey(nullptr, static_cast<qint32>(previous.id), previousModifiers,
                                 static_cast<UINT>(previous.binding.virtualKey)) == FALSE)
            {
                qCWarning(lcHotkey) << "恢复旧快捷键失败：" << hotkeyActionTitle(action);
            }
            else
            {
                m_registrations.insert(action, previous);
            }
        }
        return false;
    }

    Registration registration;
    registration.id = id;
    registration.binding = binding;
    registration.sequence = sequence;
    m_registrations.insert(action, registration);
    qCInfo(lcHotkey) << "已注册全局快捷键" << sequence.toString(QKeySequence::PortableText) << "→"
                     << hotkeyActionTitle(action);
    return true;
}

void GlobalHotkey::unregisterAll()
{
    // 先取出动作列表再逐个注销：注销过程会修改哈希表，不能直接遍历
    const QList<HotkeyAction> actions = m_registrations.keys();
    for (const HotkeyAction action : actions)
    {
        unregisterHotkey(action);
    }
}

bool GlobalHotkey::isRegistered(HotkeyAction action) const
{
    return m_registrations.contains(action);
}

QKeySequence GlobalHotkey::hotkey(HotkeyAction action) const
{
    const auto it = m_registrations.constFind(action);
    return it == m_registrations.cend() ? QKeySequence{} : it.value().sequence;
}

bool GlobalHotkey::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
    // WM_HOTKEY 没有返回值，也不需要回写 result
    Q_UNUSED(result)
    // 热键的 hWnd 传的是 nullptr，消息因此走线程消息队列：Qt 的事件分发器把从消息循环取到的
    // 消息（含线程消息）以 windows_generic_MSG 交给原生事件过滤器；windows_dispatcher_MSG 是
    // 消息分发到 Qt 内部窗口时用的类型（见 qtbase 的 qeventdispatcher_win.cpp）。两种都接受，
    // 免得将来分发路径变化后热键静默失效。
    const bool isHotkeyMessageType = eventType == QByteArrayLiteral("windows_generic_MSG") ||
                                     eventType == QByteArrayLiteral("windows_dispatcher_MSG");
    if (m_registrations.isEmpty() || message == nullptr || !isHotkeyMessageType)
    {
        return false;
    }

    const MSG* msg = static_cast<const MSG*>(message);
    // 本模块只用 RegisterHotKey(nullptr, ...) 注册，热键消息必然投递给线程队列（hwnd 为空）。
    // hwnd 非空说明是别的窗口用相同 id 注册的热键，不能按自己的 id 映射去触发动作。
    if (msg->message != WM_HOTKEY || msg->hwnd != nullptr)
    {
        return false;
    }

    const quint32 id = static_cast<quint32>(msg->wParam);
    for (auto it = m_registrations.cbegin(); it != m_registrations.cend(); ++it)
    {
        if (it.value().id != id)
        {
            continue;
        }
        emit activated(it.key());
        // 吞掉消息：WM_HOTKEY 交给 DefWindowProc 也没有任何处理
        return true;
    }
    // id 不认识（例如上一个实例残留的注册）：放行，不误触发任何动作
    return false;
}

bool GlobalHotkey::unregisterHotkey(HotkeyAction action)
{
    const auto it = m_registrations.find(action);
    if (it == m_registrations.end())
    {
        // 本来就没注册：目标状态已经是「未注册」，按成功处理
        return true;
    }
    if (::UnregisterHotKey(nullptr, static_cast<qint32>(it.value().id)) == FALSE)
    {
        // 注销失败时保留记录：系统里该热键仍在独占，删掉记录会让 isRegistered() 说谎，
        // 之后也没法再用同一个 id 重新注册，只能重启进程
        qCWarning(lcHotkey) << "注销全局快捷键失败：" << hotkeyActionTitle(action);
        return false;
    }
    m_registrations.erase(it);
    return true;
}

quint32 GlobalHotkey::hotkeyId(HotkeyAction action)
{
    return kFirstHotkeyId + static_cast<quint32>(action);
}
}  // namespace my_dock::win
