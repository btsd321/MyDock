/**
 * @file   GlobalHotkey.hpp
 * @brief  全局快捷键：RegisterHotKey 注册/注销、WM_HOTKEY 分发与 QKeySequence ↔ 原生键码互转。
 *
 * @details
 * 契约见 [docs/widget-host.md] §9：每个动作各存一条 `QKeySequence::PortableText` 文本，
 * 由 dock 用 `RegisterHotKey` 注册成系统级热键，不经过小部件宿主。
 *
 * 本类做三件事：
 * - 把配置里的 PortableText 解析成「修饰键 + 虚拟键」，并翻译成 Win32 的 `MOD_*` / `VK_*`；
 *   这一步是**纯计算**（`toNative()` / `fromNative()`），不调用任何 Win32 API，可确定性单测；
 * - 用 `QAbstractNativeEventFilter` 接收 `WM_HOTKEY`，把 `wParam`（热键 id）映射回动作枚举后
 *   发出 `activated()`；注册时 `hWnd` 传 `nullptr`，消息投递到线程消息队列，
 *   因此不需要创建任何窗口；
 * - 维护「动作 → 已注册绑定」的映射，注册失败与动作间冲突都用中文原因回报给调用方。
 *
 * @note
 * - 所有方法都只在 GUI 线程调用：`RegisterHotKey(nullptr, ...)` 绑定的是**调用线程**的
 *   消息队列，换线程注册就收不到 `WM_HOTKEY`。
 * - 传给系统的修饰键额外带上 `MOD_NOREPEAT`（Win7+），长按不会连续发 `activated()`；
 *   该标志不参与 `toNative()` 的结果，避免影响纯函数的往返断言。
 * - 只支持单段式快捷键：`Ctrl+A, Ctrl+B` 这种多段序列会被拒绝。
 *
 * @warning 全局热键是**独占**的：注册成功期间其他程序收不到该按键组合。默认值里的 Alt+D
 *          会抢掉浏览器与资源管理器的「定位地址栏」，只能由用户在设置里改键或清空。
 */
#pragma once

#include <QAbstractNativeEventFilter>
#include <QByteArray>
#include <QHash>
#include <QKeySequence>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include "core/DockSettings.hpp"
#include "core/HotkeyText.hpp"

namespace my_dock::win
{
/**
 * @brief 全局快捷键动作。
 *
 * @note 枚举值参与热键 id 计算（`id = kFirstHotkeyId + 枚举值`），只能追加、不能插值。
 */
enum class HotkeyAction : qint32
{
    ToggleDock = 0,          ///< 显示/隐藏 dock
    LaunchPad = 1,           ///< 打开启动台
    ToggleWidgets = 2,       ///< 显示/隐藏全部小部件
    ToggleDesktopIcons = 3,  ///< 显示/隐藏桌面图标
    PowerMenu = 4,           ///< 弹出电源菜单
    SystemSettings = 5,      ///< 打开 Windows 设置
    OpenSettings = 6,        ///< 打开 Dock 设置窗口
};

/// 动作总数，与 HotkeyAction 的取值个数一致（与 HotkeySettings 的字段数同源）。
constexpr qsizetype kHotkeyActionCount = core::kHotkeyCount;

/**
 * @brief 一次原生按键绑定：Win32 修饰键标志位 + 虚拟键码。
 *
 * @details
 * 字段刻意用 `quint32` 而不是 `UINT`：本结构出现在头文件里，不能把 Win32 类型
 * 带进上层模块的编译单元（`MOD_ALT` 等常量只在 .cpp 里出现）。
 */
struct HotkeyBinding
{
    quint32 modifiers{0};   ///< `MOD_ALT` / `MOD_CONTROL` / `MOD_SHIFT` / `MOD_WIN` 的组合
    quint32 virtualKey{0};  ///< `VK_*` 虚拟键码；0 表示未解析

    /// 逐字段比较，供冲突检测与用例断言使用。
    bool operator==(const HotkeyBinding& other) const noexcept
    {
        return modifiers == other.modifiers && virtualKey == other.virtualKey;
    }

    /// 逐字段比较，供冲突检测与用例断言使用。
    bool operator!=(const HotkeyBinding& other) const noexcept
    {
        return !(*this == other);
    }
};

/**
 * @brief 按枚举顺序列出全部动作。
 * @return 全部动作，顺序与 `HotkeyAction` 的取值一致。
 * @note 界面建行、dock 注册默认键都按这个顺序遍历，避免三处各写一遍 case。
 */
QList<HotkeyAction> allHotkeyActions();

/**
 * @brief 取动作的中文名，用于对话框行标题、错误提示与日志。
 * @param action 目标动作。
 * @return 形如「显示/隐藏 dock」的可读文本；未知动作返回空串。
 * @note 文本一律走翻译函数，保证 `.ts` 能覆盖到；对话框与 `GlobalHotkey` 共用同一份文案。
 */
QString hotkeyActionTitle(HotkeyAction action);

/**
 * @brief 按动作读出配置里的快捷键文本。
 * @param settings 快捷键设置。
 * @param action 目标动作。
 * @return PortableText 文本（如 `Alt+D`）；未配置或动作未知时返回空串。
 * @note 空串表示禁用该动作，是合法配置。
 */
QString hotkeyText(const core::HotkeySettings& settings, HotkeyAction action);

/**
 * @brief 把快捷键文本写回配置。
 * @param settings 目标设置，必须非空。
 * @param action 目标动作。
 * @param text PortableText 文本；空串表示禁用。
 * @note 只改内存，落盘由调用方决定；动作未知时静默忽略。
 */
void setHotkeyText(core::HotkeySettings* settings, HotkeyAction action, const QString& text);

/**
 * @brief 全局快捷键注册器与 `WM_HOTKEY` 分发器。
 *
 * @note 用法：构造（自动安装原生事件过滤器）→ 对 每个动作 逐个 `registerHotkey()` →
 *       连接 `activated()` 到 dock 的槽。析构时自动注销全部热键并卸载过滤器。
 */
class GlobalHotkey final : public QObject, public QAbstractNativeEventFilter
{
    Q_OBJECT

public:
    /**
     * @brief 构造注册器并安装原生事件过滤器。
     * @param parent 父对象。
     * @note 没有 `QCoreApplication` 实例时（极少数静态初始化场景）不安装过滤器并记警告，
     *       此时注册仍然成功但收不到 `activated()`。
     */
    explicit GlobalHotkey(QObject* parent = nullptr);

    /**
     * @brief 析构：注销全部热键并卸载原生事件过滤器。
     */
    ~GlobalHotkey() override;

    Q_DISABLE_COPY(GlobalHotkey)

    /**
     * @brief 注册一个动作的全局热键。
     * @param action 目标动作。
     * @param sequence 按键序列；空序列表示注销该动作。
     * @param error 可选错误输出，失败时写入中文原因。
     * @return 注册（或注销）成功返回 true。
     *
     * @note 四种失败都会返回 false 并写明原因：
     *       - 序列为空以外的非法输入（纯修饰键、多段序列、无法映射的键）；
     *       - 该组合已被本模块的其他动作占用（本模块自己先拦下，不打扰系统）；
     *       - `RegisterHotKey` 失败，例如被其他程序占用（`ERROR_HOTKEY_ALREADY_REGISTERED`）；
     *       - 空序列注销时 `UnregisterHotKey` 失败（此时动作仍处于注册状态，不能报成功）。
     *
     * @warning 同一动作重复注册同一序列是幂等的；改成新序列时旧注册会先被注销，
     *          注销失败就直接放弃本次改键（保留旧注册），新注册失败则尽力把旧注册恢复回来
     *          （恢复失败只记日志）。
     */
    bool registerHotkey(HotkeyAction action, const QKeySequence& sequence,
                        QString* error = nullptr);

    /**
     * @brief 注销全部已注册热键。
     * @note 可重复调用；某个动作注销失败时只记警告并保留它的记录（不让内存状态与系统状态分叉）。
     */
    void unregisterAll();

    /**
     * @brief 查询某个动作是否已注册。
     * @param action 目标动作。
     * @return 已注册返回 true。
     */
    bool isRegistered(HotkeyAction action) const;

    /**
     * @brief 查询某个动作当前注册的序列。
     * @param action 目标动作。
     * @return 已注册的序列；未注册时返回空序列。
     */
    QKeySequence hotkey(HotkeyAction action) const;

    /**
     * @brief 把按键序列换算成 Win32 的修饰键 + 虚拟键。
     * @param sequence 按键序列，必须非空且单段式。
     * @param binding 输出参数，成功时写入换算结果。
     * @param error 可选错误输出，失败时写入中文原因。
     * @return 可注册返回 true。
     * @note 纯计算，不碰任何 Win32 API，可在无桌面会话下单测。
     */
    static bool toNative(const QKeySequence& sequence, HotkeyBinding* binding,
                         QString* error = nullptr);

    /**
     * @brief 把 Win32 的修饰键 + 虚拟键换算回按键序列。
     * @param binding 原生绑定。
     * @return 对应的按键序列；虚拟键无法映射或为 0 时返回空序列。
     * @note `MOD_NOREPEAT` 不参与换算（它只是"不要重复"的行为标志，不是按键的一部分）。
     */
    static QKeySequence fromNative(const HotkeyBinding& binding);

signals:
    /**
     * @brief 用户按下已注册的全局热键。
     * @param action 被触发的动作。
     * @note 在原生事件过滤器里同步发出，槽里不要做重活、也不要再注册热键。
     */
    void activated(my_dock::win::HotkeyAction action);

protected:
    /**
     * @brief 原生事件过滤器：只认本模块注册的 `WM_HOTKEY`，其余消息原样放行。
     * @param eventType 事件类型，Windows 上的用户输入消息为 `windows_generic_MSG`。
     * @param message 指向 `MSG` 的指针。
     * @param result 消息处理结果；`WM_HOTKEY` 没有返回值，本过滤器不写它。
     * @return 命中已注册热键返回 true（吞掉消息），其余返回 false。
     * @note 只处理 `msg->hwnd` 为空的热键消息：本模块统一用 `RegisterHotKey(nullptr, ...)`
     *       注册，消息投递到线程队列；`hwnd` 非空说明是别的窗口用相同 id 注册的热键。
     */
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    /**
     * @brief 一条已生效的注册记录。
     */
    struct Registration
    {
        quint32 id{0};          ///< 传给 RegisterHotKey 的热键 id
        HotkeyBinding binding;  ///< 原生绑定，用于冲突检测
        QKeySequence sequence;  ///< 原始序列，供 hotkey() 回读
    };

    /**
     * @brief 注销单个动作的注册（内部使用，不检查旧序列）。
     * @param action 目标动作。
     * @return 注销成功（或本来就没注册）返回 true；`UnregisterHotKey` 失败返回 false，
     *         此时保留注册记录——系统里该热键仍在独占，删掉记录只会让状态说谎。
     */
    bool unregisterHotkey(HotkeyAction action);

    /**
     * @brief 计算动作对应的热键 id。
     * @param action 目标动作。
     * @return 从 1 开始的稳定 id。
     */
    static quint32 hotkeyId(HotkeyAction action);

    QHash<HotkeyAction, Registration> m_registrations;  ///< 动作 → 已生效的注册
    bool m_filterInstalled{false};                      ///< 原生事件过滤器是否已安装
};
}  // namespace my_dock::win

// 跨线程（或队列连接）需要元类型支持；构造函数里会注册一次
Q_DECLARE_METATYPE(my_dock::win::HotkeyAction)
