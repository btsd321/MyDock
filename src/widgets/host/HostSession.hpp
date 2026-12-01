/**
 * @file   HostSession.hpp
 * @brief  宿主侧的实例管理：`widgets.json` + 小部件窗口 + `widget.*` 的方法语义。
 *
 * @details
 * 契约 [docs/widget-host.md] §4、§5、§10.4 在宿主侧的落地。`WidgetHostConnection` 只负责协议，
 * 本类负责「命令到底做什么」：按 `widgets.json` 建实例、增删改、显示隐藏、换皮肤、
 * 拖动后回写位置、退出时落盘。两者用 `std::function` 连接，互不知道对方实现。
 *
 * 实例的卸载顺序固定为（见 `WidgetContextImpl.hpp` 的文件头）：
 * `WidgetWindow::dispose()` → `WidgetContextImpl::teardown()` → 解绑上下文 → 销毁窗口，
 * 顺序反了会丢掉待落盘的待办与便签正文。
 *
 * @note
 * - 所有方法只在 GUI 线程调用；本类不是 `QObject`，也不持有定时器。
 * - 配置文件用 `WidgetStore::defaultConfigDirectory()`（与 dock 同一个应用名，因此是同一个
 *   目录）；用例要换目录就自己构造 `WidgetStore` 的入参，生产路径不接受外部注入。
 * - **只读保护**：`widgets.json` 读取失败时整轮运行转为只读——拒绝增删改、不回写拖动位置、
 *   退出时不 `save()`，避免把用户手改坏的文件覆盖成空列表。
 *
 * @warning 宿主入口必须在 `WidgetContextImpl` 之前创建本对象、在它之后销毁：
 *          窗口与上下文都由本类持有。
 */

#pragma once

#include <QJsonObject>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <vector>

#include "render/Skin.hpp"
#include "widgets/host/WidgetHostConnection.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"

class QLocalSocket;

namespace my_dock::widgets
{
class WidgetContextImpl;
class WidgetWindow;

/**
 * @brief 一个存活实例的窗口与上下文。
 *
 * @note 上下文用 `unique_ptr` 独占（生命周期长于窗口）；窗口没有父对象，因此用
 *       `QPointer` 弱引用并在卸载时 `deleteLater()`，避免与 Qt 的对象树打架。
 */
struct HostLiveInstance
{
    QString id;                                  ///< 实例 id
    std::unique_ptr<WidgetContextImpl> context;  ///< 宿主上下文
    QPointer<WidgetWindow> window;               ///< 实例窗口（弱引用）
};

/**
 * @brief 宿主侧实例管理：`widgets.json` + 窗口 + 请求语义。
 */
class HostSession final
{
public:
    /// @brief 构造一个尚未加载实例的会话（不做任何 IO）。
    HostSession();

    /// @brief 卸载：落盘并销毁全部窗口（内部调用 `shutdown()`，幂等）。
    ~HostSession();

    Q_DISABLE_COPY(HostSession)

    /**
     * @brief 绑定连接：装上请求处理器与退出前落盘回调。
     * @param connection 宿主连接；生命周期必须长于本对象。
     */
    void attach(WidgetHostConnection* connection);

    /// @brief 建立 store、加载实例并创建窗口（握手成功后调用一次，幂等）。
    void start();

    /// @brief 落盘并销毁全部窗口；可重复调用。
    void shutdown();

    /**
     * @brief 处理一条 dock → 宿主的请求。
     * @param method 方法。
     * @param params 参数。
     * @return 处理结果；心跳与关闭由连接层直接处理，其余不认识的方法返回 `unknown_method`。
     */
    HostReply handleRequest(WidgetMethod method, const QJsonObject& params);

private:
    /**
     * @brief 按记录创建实例窗口（含崩溃隔离标记的写入与清除）。
     * @param instance 实例记录。
     * @param reveal 是否在创建后临时浮到最前；用户刚添加时为 true，启动恢复为 false。
     * @return 创建成功返回 true；类型未注册或工厂返回空返回 false。
     */
    bool createInstance(const WidgetInstance& instance, bool reveal = false);

    /**
     * @brief 卸载并销毁一个实例。
     * @param id 实例 id。
     * @param flushStorage true 落盘待写数据（正常卸载）；false 丢弃（实例被删除）。
     * @return 找到并卸载返回 true。
     */
    bool destroyInstance(const QString& id, bool flushStorage);

    /**
     * @brief 卸载一个活实例：窗口 dispose → 上下文落盘 → 解绑上下文并安排销毁。
     * @param live 目标实例（调用方负责从 m_live 移除）。
     * @param flushStorage true 时把待写数据落盘；删除实例传 false（数据随记录一起删）。
     * @note 卸载顺序固定：dispose → teardown → setContext(nullptr) → hide → deleteLater；
     *       反过来会让窗口在上下文析构后仍持有悬空指针。
     */
    static void disposeLive(HostLiveInstance& live, bool flushStorage);

    /**
     * @brief 按实例记录同步窗口几何、缩放、锁定与可见性。
     * @param instance 实例记录。
     */
    void applyInstanceState(const WidgetInstance& instance);

    /// @brief 推 `widget.changed`（全量实例列表）给 dock。
    void pushChanged();

    /**
     * @brief 应用一套皮肤并广播给全部实例。
     * @param skin 皮肤描述（已叠加用户覆盖的圆角与不透明度）。
     */
    void applySkin(const render::SkinSpec& skin);

    /**
     * @brief 拖动结束后回写位置（与所在屏幕）并推事件。
     * @param id 实例 id。
     * @param pos 新的窗口左上角（逻辑像素）。
     */
    void onWindowMoved(const QString& id, const QPoint& pos);

    /**
     * @brief 按实例 id 找存活实例。
     * @param id 实例 id。
     * @return 找到返回指针；否则 nullptr。
     */
    HostLiveInstance* findLive(const QString& id);

    /**
     * @brief 写操作的前置检查：实例列表已加载，且本次运行允许写回。
     * @param refusal 不允许时写入可返回的失败响应。
     * @return 可以继续写返回 true。
     */
    bool canWrite(HostReply* refusal) const;

    /// @brief `widget.list`：回全量实例。
    HostReply handleList();

    /**
     * @brief 构造「实例不存在」的失败回复。
     * @param instanceId 请求里的实例 id。
     * @return `UnknownInstance` + 用户可见文案。
     */
    static HostReply unknownInstanceReply(const QString& instanceId);

    /// @brief `widget.add`：新增实例并创建窗口。
    HostReply handleAdd(const QJsonObject& params);

    /// @brief `widget.remove`：卸载实例、删记录与数据文件。
    HostReply handleRemove(const QJsonObject& params);

    /**
     * @brief 立即删除一个实例（卸载窗口、丢弃待写数据、删记录与数据文件）。
     * @param instanceId 实例 id。
     * @return 真的删掉返回 true；实例不存在或不允许写回时返回 false。
     * @note 小部件右键菜单的「删除」经 `WidgetContext::requestRemove()` 走到这里，
     *       并且被推迟到下一轮事件循环（见 HostSession.cpp 的注入处）。
     */
    bool removeInstanceNow(const QString& instanceId);

    /// @brief `widget.setVisible`：单个或 `"*"` 全部。
    HostReply handleSetVisible(const QJsonObject& params);

    /// @brief `widget.configure`：合并设置并回归一化后的结果。
    HostReply handleConfigure(const QJsonObject& params);

    /// @brief `host.setSkin`：换皮肤并广播。
    HostReply handleSetSkin(const QJsonObject& params);

    /**
     * @brief 给新实例挑一个初始位置：光标所在屏幕（桌面）的中心，按数量轻微级联。
     * @param type 小部件类型（用于按默认尺寸居中）。
     * @return 屏幕坐标下的左上角位置，已夹在当前屏幕可用区内。
     */
    QPoint defaultPositionForNewInstance(WidgetType type) const;

    WidgetHostConnection* m_connection{nullptr};            ///< 宿主连接；不持有所有权
    std::unique_ptr<WidgetStore> m_store;                   ///< `widgets.json` 的唯一读写者
    render::SkinSpec m_skin;                                ///< 当前皮肤
    std::vector<std::unique_ptr<HostLiveInstance>> m_live;  ///< 存活实例（≤ 8 个）
    bool m_started{false};                                  ///< 是否已创建实例
    bool m_shutDown{false};                                 ///< 是否已卸载
    bool m_canPersist{false};                               ///< 是否允许写回（load 成功才允许）
};
}  // namespace my_dock::widgets
