/**
 * @file   RunningApps.hpp
 * @brief  运行中应用监听：枚举可切换的顶层窗口，并在窗口增删时发出变化信号。
 *
 * @details
 * - 窗口事件走 SetWinEventHook（WINEVENT_OUTOFCONTEXT），回调由 GUI 线程的消息循环派发，
 *   不需要额外线程；事件非常密集，统一去抖后再重新枚举。
 * - 枚举用 EnumWindows + core::isSwitchableWindow 过滤，进程路径用
 *   QueryFullProcessImageNameW（PROCESS_QUERY_LIMITED_INFORMATION，普通权限即可）。
 * - 另有低频兜底轮询：WinEvent 在部分提权进程、UWP 宿主上可能丢事件。
 *
 * @note
 * - 只能在 GUI 线程使用。
 * - 窗口句柄以 quintptr 暴露，不向 ui 层泄露 windows.h。
 * - 无法查询路径的进程（提权进程、受保护进程）不会出现在快照里，对应条目不亮点。
 */
#pragma once

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QtGlobal>
#include <optional>

namespace my_dock::win
{
/**
 * @brief 一个可切换的顶层窗口。
 */
struct RunningWindow
{
    quintptr handle{0};  ///< 窗口句柄（HWND）
    QString pathKey;     ///< 所属进程映像路径键，见 core::processPathKey
    QString title;       ///< 窗口标题
};

/**
 * @brief 一次枚举的结果。
 */
struct RunningSnapshot
{
    QList<RunningWindow> windows;  ///< 按 Z 序（自顶向下）排列的可切换窗口
    QSet<QString> pathKeys;        ///< windows 中出现过的进程路径键
    QSet<QString> nameKeys;        ///< 同上进程的文件名键

    /**
     * @brief 进程集合是否相同（不比较标题与句柄）。
     * @param other 另一份快照。
     * @return 运行指示需要重绘时返回 false。
     */
    bool sameProcesses(const RunningSnapshot& other) const;
};

/**
 * @brief 同步枚举当前可切换窗口。
 * @return 枚举结果；调用方线程无关，但通常在 GUI 线程调用。
 */
RunningSnapshot enumerateRunningWindows();

/**
 * @brief 在快照里按进程路径键找可切换的窗口。
 * @param snapshot 一次枚举的结果。
 * @param pathKey `core::processPathKey()` 归一后的路径键。
 * @return 命中的第一个窗口句柄（快照按 Z 序自顶向下，因此是最近用过的那个）；
 *         没有命中或键为空时返回 `nullopt`。
 * @note 纯逻辑：只读快照，不调用任何窗口 API，便于单测。
 */
std::optional<quintptr> findWindowForPathKey(const RunningSnapshot& snapshot,
                                             const QString& pathKey);

/**
 * @brief 在快照里按「条目目标」找可切换的窗口，含 `%SystemRoot%` 下的文件名兜底。
 * @param snapshot 一次枚举的结果。
 * @param targetKey 条目目标的路径键（`.lnk` 已解析）。
 * @param systemRootKey `%SystemRoot%` 的路径键；为空时不做文件名兜底。
 * @return 命中的窗口句柄；没有命中返回 `nullopt`。
 * @note 与 `core::isTargetRunning()` 用同一套规则：Win11 的记事本 / 画图等条目指向
 *       `%SystemRoot%` 下的启动器存根，真实进程在 WindowsApps 里，只按完整路径找不到窗口，
 *       运行指示与「点图标前置」必须给出一致的结果。
 */
std::optional<quintptr> findWindowForTargetKey(const RunningSnapshot& snapshot,
                                               const QString& targetKey,
                                               const QString& systemRootKey);

/**
 * @brief 把指定窗口弄到最前面：最小化先恢复，否则逐级绕过前台锁置前。
 * @param handle 目标窗口句柄（HWND 的 quintptr 形式，即 RunningWindow::handle）。
 * @param error  可选错误输出；失败时写入可读中文原因，成功时不清空。
 * @return 已拿到前台焦点、或已用置顶翻转把窗口提到最前、或已对最小化窗口投递恢复请求时
 *         返回 true；完全失败返回 false。
 * @note 前台锁只允许前台进程调用 `SetForegroundWindow`，而点击 dock 时前台进程不保证是 dock，
 *       因此这里会按「直接置前 → 合成 ALT 解锁 → 异步置顶翻转」逐级绕过，见
 *       `RunningWindows.cpp` 里 `bringToForeground()` 的说明。
 * @note 句柄为 0 或窗口已销毁时直接返回 false，不调用任何窗口 API。
 * @note 已最小化的窗口必须先恢复：对它直接 SetForegroundWindow 只会让任务栏闪一下，
 *       窗口仍旧缩在任务栏里。恢复走 `ShowWindowAsync`（异步投递），因为用户要切过去的
 *       往往是「未响应」的应用，同步的 ShowWindow 会等目标进程处理完消息，把 dock 的
 *       GUI 线程一起冻住；它的返回值是「窗口此前是否可见」，不代表请求是否投递成功。
 * @note 判据按「窗口当时是否最小化」分开：最小化窗口只投递 `ShowWindowAsync(SW_RESTORE)`
 *       并返回 true（恢复请求是 fire-and-forget，返回值只表示窗口此前是否可见，不能当失败信号；
 *       恢复请求本身会激活窗口）；普通窗口依次尝试「直接置前 → 合成 ALT 解锁 → 异步置顶翻转」，
 *       任何一级成功即返回 true。
 * @note 置顶翻转是异步投递，拿到前台焦点做不到同步确认：这一级只保证把窗口提到最前，
 *       因此会把「是否拿到焦点」报告为 false，由 `activateWindow` 记一行 `qCWarning`。
 * @note 置前与置顶都失败时把原因写进 error 并返回 false，由调用方记日志。
 * @note 置前前会复查窗口可见性：窗口在枚举之后被隐藏（缩略图残留、菜单项已关）时同样返回
 *       false，error 写明「窗口已不可见（快照已过期）」，调用方据此把目标当作不在运行处理。
 */
bool activateWindow(quintptr handle, QString* error = nullptr);

/**
 * @brief 运行中应用监听器。
 */
class RunningAppsMonitor : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造未启动的监听器。
     * @param parent 父对象。
     */
    explicit RunningAppsMonitor(QObject* parent = nullptr);

    /**
     * @brief 析构时卸载窗口事件钩子。
     */
    ~RunningAppsMonitor() override;

    Q_DISABLE_COPY(RunningAppsMonitor)

    /**
     * @brief 安装窗口事件钩子并立即枚举一次。
     * @param error 可选错误输出。
     * @return 启动成功返回 true；钩子安装失败时仍返回 true，只靠兜底轮询工作。
     */
    bool start(QString* error = nullptr);

    /**
     * @brief 卸载钩子并停止轮询。
     */
    void stop();

    /**
     * @brief 是否已启动。
     * @return 已启动返回 true。
     */
    bool isActive() const;

    /**
     * @brief 请求重新枚举；去抖间隔内的多次请求合并为一次。
     */
    void refresh();

    /**
     * @brief 获取最近一次枚举结果。
     * @return 只读引用，在下一次 changed 信号前有效。
     */
    const RunningSnapshot& snapshot() const;

signals:
    /**
     * @brief 运行中进程集合发生变化（含首次枚举）。
     */
    void processesChanged();

private:
    /**
     * @brief 立即枚举并在进程集合变化时发出信号。
     */
    void rescan();

    QList<quintptr> m_hooks;     ///< 已安装的 HWINEVENTHOOK
    QTimer m_debounce;           ///< 合并密集窗口事件
    QTimer m_fallback;           ///< 兜底轮询
    RunningSnapshot m_snapshot;  ///< 最近一次结果
    bool m_active{false};        ///< 是否已启动
    bool m_hasSnapshot{false};   ///< 是否已完成首次枚举
};
}  // namespace my_dock::win
