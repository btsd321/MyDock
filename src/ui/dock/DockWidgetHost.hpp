/**
 * @file   DockWidgetHost.hpp
 * @brief  dock 侧的小部件宿主状态缓存：实例列表、隔离原因、在途新增与宿主状态。
 *
 * @details
 * `WidgetHostSupervisor` 是协议与进程的唯一入口，但 dock 还需要一份**可查询的缓存**：
 * Alt+W 要判断「现在是否全可见」、菜单要点出被隔离的实例、`widget.add` 还没回包时
 * 不能重复发同一条命令。这几件事原先以四个成员散在 `DockWindow` 里，判据（尤其是
 * 「在途去重」）没法单测。
 *
 * 抽成纯缓存之后：
 * - 命令仍由窗口发给 `WidgetHostSupervisor`，缓存只记录「已经发生了什么」；
 * - `beginAdd()` / `finishAdd()` 把「在途去重」变成可断言的状态迁移；
 * - 不依赖 QWidget / 套接字，可在纯逻辑用例里覆盖。
 *
 * @note 本类拥有 `WidgetHostSupervisor`：进程生命周期与命令入口都在这里，窗口只保留 UI 反馈。
 */

#pragma once

#include <QHash>
#include <QList>
#include <QScopedPointer>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WidgetHostSupervisor.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace my_dock::ui
{
/**
 * @brief 小部件宿主的只读缓存 + 在途新增去重。
 */
class DockWidgetHost : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 宿主生命周期状态。
     * @note 缓存存的是自己的枚举而不是
     * `WidgetHostSupervisor::HostState`：宿主状态是「协议层概念」，
     *       缓存只需要「是否就绪」这类判断。窗口在 `hostStateChanged` 里做一次映射。
     */
    enum class HostState
    {
        Stopped,     ///< 未启动
        Starting,    ///< 正在拉起 / 握手
        Ready,       ///< 握手完成，可以发命令
        Restarting,  ///< 崩溃后正在重启
        GaveUp,      ///< 已放弃重启
    };

    /// @brief 构造缓存，并创建它持有的监督者。
    /// @param parent 可选的 QObject 父对象。
    explicit DockWidgetHost(QObject* parent = nullptr);

    /// @brief 监督者（协议与进程的唯一入口）。
    widgets::WidgetHostSupervisor& supervisor();

    /// @brief 是否已经走过首次启动流程。
    bool isStarted() const;
    /// @brief 记录首次启动流程已走完。
    void markStarted();
    /// @brief 是否允许自动拉起宿主（用例可关掉）。
    bool autoStart() const;
    /// @brief 设置是否允许自动拉起宿主。
    void setAutoStart(bool enabled);

    /// @brief 当前宿主状态。
    HostState state() const;
    /// @brief 记录宿主状态变化。
    void setState(HostState state);

    /// @brief 宿主是否已完成握手（可以发命令）。
    bool isReady() const;

    /// @brief 最近一次 `widget.changed` 推送的实例列表。
    const QList<widgets::WidgetInstance>& instances() const;
    /// @brief 记录最新实例列表。
    void setInstances(QList<widgets::WidgetInstance> instances);

    /// @brief 是否所有实例都可见（没有实例时返回 false，与 Alt+W 的取反语义一致）。
    bool allVisible() const;

    /// @brief 按类型找一个未被隔离的实例。
    /// @param type 小部件类型。
    /// @return 实例指针；没有可用实例时返回 nullptr。
    const widgets::WidgetInstance* findVisibleCandidate(widgets::WidgetType type) const;

    /// @brief 被隔离实例的原因（`instanceId` → 原因）。
    const QHash<QString, QString>& quarantineReasons() const;
    /// @brief 记录一次隔离。
    void recordQuarantined(const QString& instanceId, const QString& reason);

    // ---- 在途新增（连点去重） ----

    /**
     * @brief 登记一次 `widget.add`：已在途时返回 false。
     * @param type 小部件类型。
     * @return 首次登记返回 true；重复登记返回 false（调用方不应再发命令）。
     */
    bool beginAdd(widgets::WidgetType type);

    /// @brief 该类型是否还有未回包的新增请求。
    bool isAddPending(widgets::WidgetType type) const;

    /// @brief 结束一次新增（收到 `widgetAdded`，或命令失败）。
    void finishAdd(widgets::WidgetType type);

    /// @brief 清空在途登记（宿主放弃 / 停止时调用）。
    void clearPendingAdds();

    /**
     * @brief 宿主放弃重启时清空全部缓存。
     * @note 进程都没了：实例列表、隔离原因与在途登记都不可信，留着会让 Alt+W 发出
     *       必然失败的命令、让某个类型再也建不出来。
     */
    void clearAll();

private:
    bool m_started{false};   ///< 是否已走过首次启动流程
    bool m_autoStart{true};  ///< 是否允许自动拉起宿主

    HostState m_state{HostState::Stopped};        ///< 宿主状态
    QList<widgets::WidgetInstance> m_instances;   ///< 实例缓存
    QHash<QString, QString> m_quarantineReasons;  ///< 隔离原因
    QList<widgets::WidgetType> m_pendingAdds;     ///< 在途新增类型
    /// 监督者：声明在最后 → 析构时**最先**释放（它的析构会结束宿主进程并可能再发状态变化，
    /// 此时上面的缓存字段必须仍然有效）。不传 parent：所有权只归这个智能指针，
    /// 否则 QObject 子对象树与 QScopedPointer 会各删一次
    QScopedPointer<widgets::WidgetHostSupervisor> m_supervisor;
};
}  // namespace my_dock::ui
