/**
 * @file   WidgetContextImpl.hpp
 * @brief  宿主侧的 `WidgetContext` 实现：设置、皮肤、存储、定时器、日志与网络。
 *
 * @details
 * 契约 [docs/widget-host.md] §10.4 要求「小部件通过 ctx 注册的一切由宿主统一回收」。
 * 本类就是那个 ctx 的宿主侧实现：定时器全部由它托管（`QTimer` 子对象）、存储句柄由它
 * 持有并在 `teardown()` 里 flush + 释放、皮肤与设置变化经 `notifySkinChanged()` /
 * `notifySettingsChanged()` 广播给订阅者（`WidgetWindow` 在 `setContext()` 时订阅）。
 *
 * 卸载顺序（契约 §4 与 §10.4，宿主必须按这个顺序做）：
 * 1. `WidgetWindow::dispose()` —— 内部调 `onDispose()`，小部件在这里 flush 自己的数据、
 *    停掉外部数据源；
 * 2. `WidgetContextImpl::teardown()` —— 停止并回收全部定时器、按需 flush 并释放存储句柄；
 * 3. 销毁窗口（`deleteLater()` 或随父对象回收）；
 * 4. 销毁上下文（`std::unique_ptr` 出作用域）。
 *
 * **实例被删除（`widget.remove`）时是另一条路径**，顺序固定为：
 * 1. `WidgetWindow::dispose()`；
 * 2. `WidgetContextImpl::teardown(&error, false)` —— 第二个参数传 `false`，丢弃待写数据；
 * 3. `WidgetStore::removeInstance()` —— 删实例记录与 `widget-data/<id>.json`；
 * 4. 销毁窗口与上下文。
 * 先 teardown 再删文件，是因为两者都碰同一个数据文件：反过来的话防抖定时器可能在删除
 * 之后又把文件写回来，留下一个没有实例的僵尸数据文件。
 *
 * @note
 * - `network()` 走注入的 provider：**本模块不 include 也不实例化
 *   `QNetworkAccessManager`**，只有天气小部件所在的模块才持有它，`scripts/offline-check.ps1`
 *   因此只需放行那一个文件。未注入 provider 或注册信息未声明 `requiresNetwork` 时返回
 *   nullptr。
 * - 日志分类固定 `mydock.widgets.<type>`（如 `mydock.widgets.weather`），与契约 §10.4 一致。
 * - 所有方法只在 GUI 线程调用；本类继承 `QObject` 只是为了给宿主托管的定时器提供父子树。
 */

#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <functional>
#include <memory>

#include "render/Skin.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"

class QLoggingCategory;
class QNetworkAccessManager;
class QTimer;

namespace my_dock::widgets
{
/**
 * @brief 一个实例的宿主上下文。
 *
 * @details 每个实例一个，生命周期从「窗口创建前」到「窗口销毁后」，由宿主独占持有。
 */
class WidgetContextImpl final : public QObject, public WidgetContext
{
    Q_OBJECT

public:
    /**
     * @brief 构造上下文所需的全部输入。
     *
     * @note 字段都是值语义，构造后不再依赖调用方对象，避免宿主与实例之间出现悬垂引用。
     */
    struct Options
    {
        QString instanceId;                  ///< 实例 id（`w-3f2a`）
        WidgetType type{WidgetType::Clock};  ///< 内置类型，同时决定日志分类
        QJsonObject settings;                ///< 已归一化的设置（宿主负责归一化）
        render::SkinSpec skin;               ///< 当前皮肤（含用户覆盖的圆角与透明度）
        bool requiresNetwork{false};         ///< 注册信息里的 `requiresNetwork`
        std::function<QNetworkAccessManager*()> networkProvider;  ///< 网络管理器来源，可为空
        QString dataFilePath;  ///< `widget-data/<id>.json`；空串表示不提供存储
        /// 用户在小部件右键菜单里点「删除」时调用；宿主在这里安排实例删除
        std::function<void()> removeRequestHandler;
        qint32 storageDebounceMs{kWidgetStorageDebounceMs};  ///< 存储防抖时长（毫秒）
    };

    /**
     * @brief 构造上下文。
     * @param options 构造输入，按值拷贝保存。
     * @param parent 可选的 QObject 父对象；宿主通常传 nullptr 并用 `std::unique_ptr` 持有。
     */
    explicit WidgetContextImpl(Options options, QObject* parent = nullptr);

    ~WidgetContextImpl() override;

    // ---- WidgetContext 接口 ----

    /// @brief 实例 id。
    QString instanceId() const override;

    /// @brief 实例类型。
    WidgetType type() const override;

    /// @brief 当前设置（已归一化）。
    QJsonObject settings() const override;

    /// @brief 订阅设置变化；传空函数对象取消订阅。
    void setSettingsChangedHandler(std::function<void(const QJsonObject&)> handler) override;

    /// @brief 当前皮肤。
    const render::SkinSpec& skin() const override;

    /// @brief 订阅皮肤变化；传空函数对象取消订阅。
    void setSkinChangedHandler(std::function<void(const render::SkinSpec&)> handler) override;

    /// @brief 本实例的数据文件接口；构造时未给数据路径（或已 teardown）时返回 nullptr。
    WidgetStorage* storage() override;

    /// @brief 注册周期定时器；参数非法或已 teardown 时返回 0。
    WidgetTimerId setInterval(qint32 intervalMs, std::function<void()> callback) override;

    /// @brief 注册一次性定时器；参数非法或已 teardown 时返回 0。
    WidgetTimerId setTimeout(qint32 timeoutMs, std::function<void()> callback) override;

    /// @brief 停止并回收一个定时器；句柄无效时无操作。
    void clearTimer(WidgetTimerId id) override;

    /// @brief 写一条日志，分类固定 `mydock.widgets.<type>`。
    void log(WidgetLogLevel level, QStringView message) override;

    /// @brief 网络访问接口；未声明 `requiresNetwork` 或未注入 provider 时返回 nullptr。
    QNetworkAccessManager* network() override;

    /// @brief 请求宿主删除本实例（时序要求见 WidgetContext::requestRemove）。
    void requestRemove() override;

    // ---- 宿主侧专用 ----

    /**
     * @brief 更新设置并通知订阅者。
     * @param settings 新设置；调用方（宿主）负责先做归一化。
     * @note 内容与当前设置相同时不重复通知，避免坏掉小部件的刷新节奏。
     */
    void setSettings(const QJsonObject& settings);

    /**
     * @brief 更新皮肤并通知订阅者。
     * @param skin 新皮肤。
     * @note **总是通知**，不做去重：`render::SkinSpec` 是契约里的类型、没有 `operator==`，
     *       逐字段比较既脆弱又和「换肤是低频事件」的事实不符。订阅方必须自己幂等
     *       （`WidgetWindow` 的做法是重算配色缓存 + `update()`，重复通知只多一次重绘）。
     * @note 宿主只在收到 dock 的 `host.setSkin` 时调用一次本函数；通知回调里不要再调
     *       `setSkin()`，避免形成递归。
     */
    void setSkin(const render::SkinSpec& skin);

    /// @brief 手动触发皮肤通知（宿主换肤后如果不走 `setSkin()` 就用它）。
    void notifySkinChanged();

    /// @brief 手动触发设置通知。
    void notifySettingsChanged();

    /**
     * @brief 卸载：停止并回收全部定时器，按 `flushStorage` 决定落盘还是丢弃待写数据。
     * @param error 可选错误输出；存储 flush 失败时写入原因（同时记一条 warning）。
     * @param flushStorage true 表示先 flush 存储再释放（正常退出、宿主关闭）；
     *                     false 表示丢弃待写数据（实例被 `widget.remove` 删除）。
     * @return 存储 flush 成功（或没有存储 / 没有待写内容 / 明确丢弃）返回 true。
     * @note 必须在窗口销毁**之前**调用（见文件头的卸载顺序）；teardown 之后再调用
     *       任何方法都不会崩溃，但 `storage()` 与 `network()` 返回 nullptr、
     *       定时器注册返回 0。
     * @warning 「实例被删除」的路径必须传 `flushStorage = false`：该实例的数据文件
     *          马上就要被 `WidgetStore::removeInstance()` 删掉，先落盘只会白写一次，
     *          还会在删除失败时留下一个「僵尸」数据文件。
     */
    bool teardown(QString* error = nullptr, bool flushStorage = true);

    /// @brief 是否已经 teardown。
    bool isTornDown() const;

    /// @brief 当前仍存活的定时器数量（宿主诊断与用例断言用）。
    qsizetype activeTimerCount() const;

private:
    /**
     * @brief 注册一个定时器（周期或一次性）。
     * @param intervalMs 间隔或延时，必须大于 0。
     * @param callback 到期回调。
     * @param singleShot true 表示一次性。
     * @return 句柄；参数非法或已 teardown 时返回 0。
     */
    WidgetTimerId createTimer(qint32 intervalMs, std::function<void()> callback, bool singleShot);

    /**
     * @brief 回收一个定时器并从句柄表里摘掉。
     * @param id 定时器句柄。
     * @note 始终从 `m_timers` 里 erase 后再停表与 `deleteLater()`：回调里清掉自己的句柄
     *       是合法用法，若把「已摘除的条目」留在表里，后续再查会拿到已析构的定时器。
     */
    void releaseTimer(WidgetTimerId id);

    Options m_options;                             ///< 构造输入（值拷贝）
    QJsonObject m_settings;                        ///< 当前设置
    render::SkinSpec m_skin;                       ///< 当前皮肤
    std::unique_ptr<WidgetDataStorage> m_storage;  ///< 数据文件接口，teardown 时释放
    QHash<WidgetTimerId, QTimer*> m_timers;        ///< 托管定时器；值是本对象的子对象
    WidgetTimerId m_nextTimerId{1};                ///< 自增句柄，0 永远表示无效
    bool m_tornDown{false};                        ///< 是否已经卸载
    std::function<void(const QJsonObject&)> m_settingsChangedHandler;   ///< 设置订阅者
    std::function<void(const render::SkinSpec&)> m_skinChangedHandler;  ///< 皮肤订阅者
};

/**
 * @brief 取内置类型的日志分类（`mydock.widgets.<type>`）。
 * @param type 内置类型。
 * @return 该类型的日志分类引用；生命周期是进程级，可直接传给 qCDebug 等宏。
 */
const QLoggingCategory& widgetLogCategory(WidgetType type);
}  // namespace my_dock::widgets
