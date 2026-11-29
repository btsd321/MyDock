/**
 * @file   WidgetContext.hpp
 * @brief  小部件宿主 API：上下文、存储、注册信息与内置小部件工厂。
 *
 * @details
 * 本文件是内置小部件与宿主之间的**生命周期契约**（见 [docs/widget-host.md] §10.4，
 * 参照 Cordis 的 `ctx`）：小部件在创建时拿到一个 `WidgetContext`，通过它取设置、皮肤、
 * 存储、定时器、日志与网络；通过它注册的一切由宿主在卸载时统一回收。
 * `WidgetFactory` / `WidgetRegistrar` 是内置小部件的注册入口；契约只覆盖 `kind: "builtin"`，
 * 第三方进程不在本契约范围内。
 *
 * @note
 * - 只依赖 QtCore + render/Skin.hpp；`WidgetWindow` 只在注册函数签名里以指针出现，
 *   因此这里只做前置声明，具体窗口由子模块 B（WidgetWindow）实现。
 * - 纯接口 + 工厂：`WidgetContext` / `WidgetStorage` 的实现由宿主提供，
 *   `WidgetFactory` 的实现见 `WidgetFactory.cpp`。
 * - 所有方法只在 GUI 线程调用；回调也在 GUI 线程执行。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QSize>
#include <QString>
#include <QStringView>
#include <QtGlobal>
#include <functional>
#include <memory>

#include "render/Skin.hpp"
#include "widgets/host/WidgetTypes.hpp"

class QNetworkAccessManager;

namespace my_dock::widgets
{
class WidgetWindow;

/**
 * @brief 定时器句柄：由宿主分配，0 表示无效。
 */
using WidgetTimerId = qint32;

/**
 * @brief 小部件日志级别：与 QLoggingCategory 的级别一一对应。
 */
enum class WidgetLogLevel : qint32
{
    Debug = 0,    ///< 开发细节
    Info = 1,     ///< 生命周期节点
    Warning = 2,  ///< 可恢复异常
    Critical = 3  ///< 不可恢复
};

/**
 * @brief 单个实例的数据文件访问接口（`widget-data/<instanceId>.json`）。
 *
 * @details
 * 由宿主实现并随 `WidgetContext` 交给小部件：`read()` 同步取当前内容，
 * `write()` 请求写回（实现内部做 1 秒防抖），`flush()` 立即落盘。
 * 待办与便签的正文都存在这里，`widget.remove` 时整个文件随实例删除（契约 §5）。
 *
 * @note 单实例上限 `kWidgetStorageMaxBytes`（512 KiB，见 WidgetTypes.hpp）。超限时
 *       `write()` 返回 false 并记日志，调用方必须据此提示用户或截断内容，
 *       不能假设写入成功。实现必须保证只能在 GUI 线程调用。
 */
class WidgetStorage
{
public:
    virtual ~WidgetStorage() = default;

    /// @brief 读取当前内容；文件不存在或损坏时返回空对象。
    virtual QJsonObject read() = 0;

    /// @brief 请求写回内容（实现做 1 秒防抖）。
    /// @param data 待写入内容。
    /// @return 接受写入返回 true；超过 `kWidgetStorageMaxBytes` 返回 false（内容被丢弃）。
    virtual bool write(const QJsonObject& data) = 0;

    /// @brief 立即落盘并取消防抖定时器。
    /// @param error 可选错误输出。
    /// @return 成功返回 true。
    virtual bool flush(QString* error = nullptr) = 0;
};

/**
 * @brief 内置小部件的宿主上下文（契约 §10.4，参照 Cordis 的 `ctx`）。
 *
 * @details
 * 每个实例在创建时拿到一个上下文，通过它注册的一切（定时器、存储句柄、网络请求、
 * 皮肤订阅）都由宿主在卸载时统一回收，小部件自己不需要写清理代码。
 *
 * @note
 * - 当前只实现内置小部件；`network()` 需要注册信息里声明 `requiresNetwork`，
 *   未声明时返回 nullptr（天气小部件是唯一的联网实例）。
 * - 所有方法只在 GUI 线程调用；回调也在 GUI 线程执行。
 * - 上下文生命周期与实例窗口一致：窗口析构后不得再使用。
 * - 卸载钩子是窗口基类的 `WidgetWindow::onDispose()`（契约 §10.4 的 `onDispose()`，
 *   由子模块 B 实现）：宿主先调它，再回收定时器、存储与网络请求，最后销毁窗口。
 */
class WidgetContext
{
public:
    virtual ~WidgetContext() = default;

    /// @brief 实例 id（`widgets.json` 里的 `id`）。
    virtual QString instanceId() const = 0;

    /// @brief 实例类型。
    virtual WidgetType type() const = 0;

    /// @brief 当前设置（已归一化：缺失补默认值、越界截断）。
    virtual QJsonObject settings() const = 0;

    /// @brief 订阅设置变化；传空函数对象取消订阅。
    virtual void setSettingsChangedHandler(std::function<void(const QJsonObject&)> handler) = 0;

    /// @brief 当前皮肤（含用户覆盖的圆角与透明度）。
    virtual const render::SkinSpec& skin() const = 0;

    /// @brief 订阅皮肤变化；传空函数对象取消订阅。
    virtual void setSkinChangedHandler(std::function<void(const render::SkinSpec&)> handler) = 0;

    /// @brief 本实例的数据文件访问接口；不可用（如创建失败）时返回 nullptr。
    virtual WidgetStorage* storage() = 0;

    /// @brief 注册一个周期定时器，由宿主托管（卸载时统一停止并回收）。
    /// @param intervalMs 周期，毫秒；必须大于 0。
    /// @param callback 到期回调，在 GUI 线程执行。
    /// @return 定时器句柄；参数非法或已卸载时返回 0。
    virtual WidgetTimerId setInterval(qint32 intervalMs, std::function<void()> callback) = 0;

    /// @brief 注册一个一次性定时器，由宿主托管。
    /// @param timeoutMs 延时，毫秒；必须大于 0。
    /// @param callback 到期回调，在 GUI 线程执行。
    /// @return 定时器句柄；参数非法或已卸载时返回 0。
    virtual WidgetTimerId setTimeout(qint32 timeoutMs, std::function<void()> callback) = 0;

    /// @brief 停止并释放一个定时器；句柄无效时无操作。
    virtual void clearTimer(WidgetTimerId id) = 0;

    /// @brief 写一条日志，分类固定为 `mydock.widgets.<type>`。
    virtual void log(WidgetLogLevel level, QStringView message) = 0;

    /// @brief 网络访问接口；注册信息未声明 `requiresNetwork` 时返回 nullptr。
    virtual QNetworkAccessManager* network() = 0;

    /**
     * @brief 请求宿主删除本实例（小部件右键菜单里的「删除」）。
     * @note 宿主负责完整删除流程：卸载窗口、丢弃待写数据、删 `widgets.json` 记录与
     *       `widget-data/<id>.json`。实现必须 **推迟到下一轮事件循环** 再真正删除，
     *       否则本函数返回前上下文就被销毁，调用栈上还引用着它。
     */
    /// @note 默认空实现：宿主不支持删除（或测试用的假上下文）时什么也不做，
    ///       这样新增这个能力不会打断已有实现。
    virtual void requestRemove()
    {
    }
};

/**
 * @brief 内置小部件的注册信息。
 */
struct WidgetDescriptor
{
    WidgetType type{WidgetType::Clock};  ///< 类型
    bool requiresNetwork{false};         ///< 是否需要网络；false 时 `ctx.network()` 返回 nullptr
    QSize defaultSize;                   ///< 默认窗口尺寸；无效时用 widgetTypeDefaultSize()
    bool singleInstance{true};           ///< 单实例：同类型只允许一个窗口（内置小部件默认单实例）
};

/**
 * @brief 创建实例窗口的工厂函数：返回堆上的窗口，所有权交给宿主（父子树回收）。
 */
using WidgetCreateFn = std::function<WidgetWindow*(WidgetContext*)>;

/**
 * @brief 内置小部件注册表。
 *
 * @details
 * 每个内置小部件在自己的 .cpp 里用一个文件内静态 `WidgetRegistrar` 完成注册，
 * 宿主不需要维护一份「有哪些小部件」的清单：
 * @code
 * namespace
 * {
 * const ::my_dock::widgets::WidgetRegistrar s_registrar(descriptor, &ClockWidget::create);
 * }
 * @endcode
 *
 * @note 注册发生在静态初始化期，只能存描述与函数指针，不得碰 QWidget 或文件系统。
 *       测试目标只链接自己模块的 .cpp，因此测试里看到的注册表也只含该模块。
 */
class WidgetFactory
{
public:
    /**
     * @brief 取全局唯一注册表。
     * @return 进程内单例引用。
     */
    static WidgetFactory& instance();

    /**
     * @brief 注册一个内置小部件。
     * @param descriptor 注册信息。
     * @param creator 创建函数。
     * @return 首次注册返回 true；重复注册返回 false（保留先注册者）并记日志。
     */
    bool registerBuiltin(const WidgetDescriptor& descriptor, WidgetCreateFn creator);

    /**
     * @brief 判断类型是否已注册。
     * @param type 内置类型。
     * @return 已注册返回 true。
     */
    bool contains(WidgetType type) const;

    /**
     * @brief 取注册信息。
     * @param type 内置类型。
     * @return 注册信息；未注册时返回默认构造值（`type` 仍为入参）。
     */
    WidgetDescriptor descriptor(WidgetType type) const;

    /**
     * @brief 列出已注册类型，按注册顺序。
     * @return 类型列表。
     */
    QList<WidgetType> types() const;

    /**
     * @brief 创建一个实例窗口。
     * @param type 内置类型。
     * @param context 宿主上下文，生命周期必须长于返回的窗口。
     * @return 新窗口（所有权交给宿主）；类型未注册或创建函数返回空时返回 nullptr。
     */
    WidgetWindow* create(WidgetType type, WidgetContext* context) const;

private:
    WidgetFactory();
    ~WidgetFactory();

    Q_DISABLE_COPY(WidgetFactory)

    struct Impl;                   ///< 注册表实现细节（见 WidgetFactory.cpp）
    std::unique_ptr<Impl> m_impl;  ///< 指向实现的对象
};

/**
 * @brief 把内置小部件登记进 `WidgetFactory` 的静态注册器。
 *
 * @note 只能在 .cpp 的文件内匿名命名空间里定义静态对象，每个小部件一个实例。
 *       构造顺序无关：`WidgetFactory::instance()` 用函数内静态对象，首次调用时初始化。
 */
class WidgetRegistrar
{
public:
    /**
     * @brief 构造即注册。
     * @param descriptor 注册信息。
     * @param creator 创建函数。
     */
    WidgetRegistrar(const WidgetDescriptor& descriptor, WidgetCreateFn creator);
};

}  // namespace my_dock::widgets
