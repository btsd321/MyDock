/**
 * @file   HostSession.cpp
 * @brief  宿主侧实例管理的实现：加载 / 建窗口 / 处理 `widget.*` / 卸载落盘。
 *
 * @details
 * 一次典型的存活周期：`start()` → 建 `WidgetStore`、注入屏幕、`load()`、按记录建窗口
 * （创建前写隔离标记、创建后清除）→ 收请求并按方法处理 → `shutdown()` 卸载窗口并落盘。
 *
 * @note
 * - `widget.add` 对未在 `WidgetFactory` 注册的类型回 `unknown_type` 并回滚记录：内置小部件
 *   还没合入时注册表可能是空的，不能假装添加成功、更不能留下没有窗口的僵尸实例。
 * - 拖动只回写「最终位置 + 所在屏幕」，拖动过程中不落盘（契约 §6 的拖动性能要求）。
 *
 * @warning 卸载顺序不能改：`dispose()` → `teardown()` → 解绑上下文 → `deleteLater()`。
 *          `widget.remove` 那条路径还要传 `flushStorage = false`，否则会先白写一次再删文件。
 */
#include <QCursor>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QPoint>
#include <QScreen>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <utility>
#include <vector>

#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"
#include "widgets/host/HostConnection.hpp"
#include "widgets/host/HostSession.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"

Q_LOGGING_CATEGORY(lcHostSession, "mydock.widgets.host")

namespace my_dock::widgets
{
HostSession::HostSession() = default;
HostSession::~HostSession()
{
    shutdown();
}

void HostSession::attach(HostConnection* connection)
{
    m_connection = connection;
    if (m_connection == nullptr)
    {
        return;
    }
    m_connection->setRequestHandler(
        [this](WidgetMethod method, const QJsonObject& params)
        {
            return handleRequest(method, params);
        });
    m_connection->setShutdownHandler(
        [this]()
        {
            shutdown();
        });
}

void HostSession::start()
{
    if (m_started)
    {
        return;
    }
    m_started = true;

    m_store = std::make_unique<WidgetStore>(WidgetStore::defaultConfigDirectory());
    // 屏幕信息必须在 load() 之前注入：断屏拉回与位置夹取都依赖它
    m_store->setScreens(WidgetStore::screensFromGui());
    // 残留的「正在加载」标记说明上次创建该实例时宿主崩了：load() 会消费标记并把它隔离
    const QString pendingId = m_store->pendingInstanceLoad();

    QString error;
    m_canPersist = m_store->load(&error);
    if (!m_canPersist)
    {
        // 读失败时**禁止**写回：退出时 save() 会把用户手改坏的文件覆盖成空列表
        qCWarning(lcHostSession).noquote() << "读取 widgets.json 失败，本次运行不写回：" << error;
    }

    m_skin = render::SkinLoader::defaultSpec();
    QSet<WidgetType> loadedSingleInstanceTypes;
    for (const WidgetInstance& instance : m_store->instances())
    {
        if (instance.quarantined)
        {
            qCInfo(lcHostSession) << "skipping quarantined widget instance" << instance.id;
            continue;
        }
        // 单实例类型的历史重复记录只恢复第一个，避免旧配置绕过新约束继续出两个窗口
        if (WidgetFactory::instance().descriptor(instance.type).singleInstance)
        {
            if (loadedSingleInstanceTypes.contains(instance.type))
            {
                qCInfo(lcHostSession) << "skipping duplicate single-instance widget" << instance.id;
                continue;
            }
            loadedSingleInstanceTypes.insert(instance.type);
        }
        createInstance(instance);
    }
    qCInfo(lcHostSession) << "widget host ready, live instances" << m_live.size();

    // 隔离事件：只报本次因残留标记被隔离的那个实例（其余实例的状态由 widget.list 带出）
    if (!pendingId.isEmpty() && m_connection != nullptr && m_store->instance(pendingId).quarantined)
    {
        QJsonObject params;
        params.insert(QStringLiteral("instanceId"), pendingId);
        params.insert(QStringLiteral("reason"), QStringLiteral("上次创建该实例时宿主崩溃，已跳过"));
        m_connection->sendEvent(WidgetMethod::WidgetQuarantined, params);
    }
}

void HostSession::shutdown()
{
    if (m_shutDown)
    {
        return;
    }
    m_shutDown = true;

    for (const std::unique_ptr<HostLiveInstance>& live : m_live)
    {
        if (live->window != nullptr)
        {
            live->window->dispose();
        }
        if (live->context != nullptr)
        {
            QString error;
            if (!live->context->teardown(&error, true))
            {
                qCWarning(lcHostSession).noquote() << "卸载实例时落盘失败：" << error;
            }
        }
        if (live->window != nullptr)
        {
            live->window->setContext(nullptr);
            live->window->hide();
            live->window->deleteLater();
        }
    }
    m_live.clear();

    if (m_store != nullptr && !m_canPersist)
    {
        // 本次运行是只读的（load 失败）：明确跳过写回，避免把坏文件覆盖成空列表
        qCInfo(lcHostSession) << "skipping widgets.json save because the load failed";
    }
    else if (m_store != nullptr)
    {
        QString error;
        if (!m_store->save(&error))
        {
            qCWarning(lcHostSession).noquote() << "退出前保存 widgets.json 失败：" << error;
        }
    }
    qCInfo(lcHostSession) << "widget host session closed";
}

HostReply HostSession::handleRequest(WidgetMethod method, const QJsonObject& params)
{
    switch (method)
    {
        case WidgetMethod::WidgetList:
            return handleList();
        case WidgetMethod::WidgetAdd:
            return handleAdd(params);
        case WidgetMethod::WidgetRemove:
            return handleRemove(params);
        case WidgetMethod::WidgetSetVisible:
            return handleSetVisible(params);
        case WidgetMethod::WidgetConfigure:
            return handleConfigure(params);
        case WidgetMethod::HostSetSkin:
            return handleSetSkin(params);
        case WidgetMethod::HostPing:
        case WidgetMethod::HostShutdown:
        case WidgetMethod::HostHello:
        case WidgetMethod::WidgetChanged:
        case WidgetMethod::WidgetQuarantined:
        case WidgetMethod::HostError:
            break;
    }
    // 心跳与关闭由连接层直接处理，不该走到这里；其余是宿主 → dock 的方法
    return HostReply::failure(ErrorCode::UnknownMethod,
                              QStringLiteral("宿主不处理该方法：%1").arg(methodName(method)));
}

HostReply HostSession::handleList()
{
    QJsonArray array;
    if (m_store != nullptr)
    {
        for (const WidgetInstance& instance : m_store->instances())
        {
            array.append(instance.toJson());
        }
    }
    return HostReply::success(QJsonObject{{QStringLiteral("instances"), array}});
}

HostReply HostSession::handleAdd(const QJsonObject& params)
{
    HostReply refusal;
    if (!canWrite(&refusal))
    {
        return refusal;
    }

    WidgetType type = WidgetType::Clock;
    const QString typeName = params.value(QStringLiteral("type")).toString();
    if (!parseWidgetType(typeName, &type))
    {
        return HostReply::failure(ErrorCode::UnknownType,
                                  QStringLiteral("未知的小部件类型：%1").arg(typeName));
    }
    if (!WidgetFactory::instance().contains(type))
    {
        // 内置注册表为空时（例如只合入了框架）不能假装添加成功
        return HostReply::failure(
            ErrorCode::UnknownType,
            QStringLiteral("宿主没有注册该类型：%1").arg(widgetTypeName(type)));
    }
    // 单实例类型（内置小部件默认）拒绝第二个窗口：再点一次应复用桌面上的已有实例
    if (WidgetFactory::instance().descriptor(type).singleInstance)
    {
        for (const auto& live : m_live)
        {
            if (live != nullptr && live->window != nullptr && live->window->widgetType() == type)
            {
                return HostReply::failure(ErrorCode::AlreadyExists,
                                          QStringLiteral("该小部件只允许一个实例"));
            }
        }
    }

    WidgetInstance instance;
    instance.type = type;
    instance.settings = defaultWidgetSettings(type);
    instance.pos = defaultPositionForNewInstance(type);
    // 位置按光标所在屏幕算出，但 Store 会用 instance.screen 再夹一次；不填会被按主屏拉回
    if (const QScreen* screen = QGuiApplication::screenAt(instance.pos))
    {
        instance.screen = screen->name();
    }

    QString error;
    if (!m_store->addInstance(&instance, &error))
    {
        return HostReply::failure(ErrorCode::Internal, error);
    }
    if (!createInstance(instance, true))
    {
        // 窗口创建失败：回滚记录，否则会留下一个永远没有窗口的僵尸实例
        QString removeError;
        m_store->removeInstance(instance.id, &removeError);
        return HostReply::failure(ErrorCode::Internal, QStringLiteral("无法创建小部件窗口"));
    }

    pushChanged();
    QJsonObject result;
    result.insert(QStringLiteral("instanceId"), instance.id);
    return HostReply::success(result);
}

HostReply HostSession::handleRemove(const QJsonObject& params)
{
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    if (instanceId.isEmpty())
    {
        return HostReply::failure(ErrorCode::InvalidParams, QStringLiteral("缺少 instanceId"));
    }
    HostReply refusal;
    if (!canWrite(&refusal))
    {
        return refusal;
    }
    if (!m_store->contains(instanceId))
    {
        return HostReply::failure(ErrorCode::UnknownInstance,
                                  QStringLiteral("实例不存在：%1").arg(instanceId));
    }

    if (!removeInstanceNow(instanceId))
    {
        return HostReply::failure(ErrorCode::Internal,
                                  QStringLiteral("删除实例失败：%1").arg(instanceId));
    }
    return HostReply::success();
}

bool HostSession::removeInstanceNow(const QString& instanceId)
{
    if (m_shutDown || m_store == nullptr || canWrite(nullptr) == false ||
        !m_store->contains(instanceId))
    {
        return false;
    }
    // 与 handleRemove 同一顺序：先卸载并丢弃待写数据，再删记录与数据文件
    destroyInstance(instanceId, false);
    QString error;
    if (!m_store->removeInstance(instanceId, &error))
    {
        qCWarning(lcHostSession).noquote() << "删除小部件实例失败：" << error;
        return false;
    }
    pushChanged();
    return true;
}

HostReply HostSession::handleSetVisible(const QJsonObject& params)
{
    HostReply refusal;
    if (!canWrite(&refusal))
    {
        return refusal;
    }
    const QString requested = params.value(QStringLiteral("instanceId")).toString();
    const QJsonValue visibleValue = params.value(QStringLiteral("visible"));
    if (requested.isEmpty() || !visibleValue.isBool())
    {
        return HostReply::failure(ErrorCode::InvalidParams,
                                  QStringLiteral("缺少 instanceId 或 visible"));
    }
    const bool visible = visibleValue.toBool();

    // "*" 表示全部（契约 §3）；逐个落盘并同步窗口
    const bool all = (requested == QStringLiteral("*"));
    if (!all && !m_store->contains(requested))
    {
        return HostReply::failure(ErrorCode::UnknownInstance,
                                  QStringLiteral("实例不存在：%1").arg(requested));
    }

    for (const WidgetInstance& current : m_store->instances())
    {
        if (!all && current.id != requested)
        {
            continue;
        }
        WidgetInstance updated = current;
        updated.visible = visible;
        QString error;
        if (!m_store->updateInstance(updated, &error))
        {
            return HostReply::failure(ErrorCode::Internal, error);
        }
        applyInstanceState(updated);
    }

    pushChanged();
    return HostReply::success();
}

HostReply HostSession::handleConfigure(const QJsonObject& params)
{
    HostReply refusal;
    if (!canWrite(&refusal))
    {
        return refusal;
    }
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const QJsonValue settingsValue = params.value(QStringLiteral("settings"));
    if (instanceId.isEmpty() || !settingsValue.isObject())
    {
        return HostReply::failure(ErrorCode::InvalidParams,
                                  QStringLiteral("缺少 instanceId 或 settings 不是对象"));
    }
    if (!m_store->contains(instanceId))
    {
        return HostReply::failure(ErrorCode::UnknownInstance,
                                  QStringLiteral("实例不存在：%1").arg(instanceId));
    }

    // 合并而不是整体替换：只改传来的字段，未给出的保持原值
    WidgetInstance updated = m_store->instance(instanceId);
    const QJsonObject incoming = settingsValue.toObject();
    for (auto iterator = incoming.begin(); iterator != incoming.end(); ++iterator)
    {
        updated.settings.insert(iterator.key(), iterator.value());
    }

    QString error;
    if (!m_store->updateInstance(updated, &error))
    {
        return HostReply::failure(ErrorCode::Internal, error);
    }
    // store 里的设置已经归一化：用它的结果回填上下文与响应
    const WidgetInstance normalized = m_store->instance(instanceId);
    HostLiveInstance* live = findLive(instanceId);
    if (live != nullptr && live->context != nullptr)
    {
        live->context->setSettings(normalized.settings);
    }

    pushChanged();
    QJsonObject result;
    result.insert(QStringLiteral("settings"), normalized.settings);
    return HostReply::success(result);
}

HostReply HostSession::handleSetSkin(const QJsonObject& params)
{
    const QString skinId = params.value(QStringLiteral("id")).toString();
    // 负数表示「沿用皮肤自己的值」：dock 没调过圆角/透明度时就是这个语义
    const qint32 cornerRadius = intFromJson(params.value(QStringLiteral("cornerRadius")), -1);
    const qint32 opacity = intFromJson(params.value(QStringLiteral("opacity")), -1);

    render::SkinSpec skin;
    if (skinId.isEmpty())
    {
        skin = render::SkinLoader::defaultSpec();
    }
    else
    {
        QString error;
        skin = render::SkinLoader::load(skinId, &error);
        if (!error.isEmpty())
        {
            qCWarning(lcHostSession).noquote() << "加载皮肤失败：" << error;
        }
    }
    if (cornerRadius >= 0)
    {
        skin.metrics.cornerRadius = cornerRadius;
    }
    if (opacity >= 0)
    {
        skin.opacity = qBound(0, opacity, 100);
    }
    applySkin(skin);
    return HostReply::success();
}

bool HostSession::createInstance(const WidgetInstance& instance, bool reveal)
{
    if (m_store == nullptr)
    {
        return false;
    }

    // 创建前写隔离标记：万一窗口构造过程中崩溃，下次启动能定位到具体实例（契约 §4）
    QString error;
    if (!m_store->beginInstanceLoad(instance.id, &error))
    {
        qCWarning(lcHostSession).noquote() << "写隔离标记失败：" << error;
    }

    WidgetContextImpl::Options options;
    options.instanceId = instance.id;
    options.type = instance.type;
    options.settings = instance.settings;
    options.skin = m_skin;
    options.requiresNetwork = WidgetFactory::instance().descriptor(instance.type).requiresNetwork;
    options.dataFilePath = m_store->dataFilePath(instance.id);
    // 小部件右键菜单里的「删除」：调用点已经保证在 QMenu::exec() 返回之后
    // （见 WidgetWindow::contextMenuEvent），这里直接删；窗口用 deleteLater 收尾，
    // 所以调用栈上的对象在返回前仍然有效
    const QString removeId = instance.id;
    options.removeRequestHandler = [this, removeId]()
    {
        removeInstanceNow(removeId);
    };

    auto live = std::make_unique<HostLiveInstance>();
    live->id = instance.id;
    live->context = std::make_unique<WidgetContextImpl>(options);

    WidgetWindow* window = WidgetFactory::instance().create(instance.type, live->context.get());
    if (window == nullptr)
    {
        // 类型未注册（内置小部件还没合入）或工厂自己失败：清掉标记，交给调用方决定
        m_store->endInstanceLoad();
        return false;
    }

    window->setInstanceId(instance.id);
    window->setContext(live->context.get());
    const QString id = instance.id;
    window->setPositionChangedHandler(
        [this, id](const QPoint& pos)
        {
            onWindowMoved(id, pos);
        });
    live->window = window;
    m_live.push_back(std::move(live));

    applyInstanceState(instance);
    if (reveal && instance.visible)
    {
        // 用户刚添加：小部件的常态是置底，不临时浮上来会像"点了没反应"。
        // 先确保窗口已经 show（工厂可能把 show 推迟到事件循环），再置前并重画
        window->show();
        window->raise();
        window->revealTemporarily();
    }
    // 创建完成：清掉标记，下次启动不会误判成「加载即崩溃」
    m_store->endInstanceLoad();
    return true;
}

bool HostSession::destroyInstance(const QString& id, bool flushStorage)
{
    for (auto iterator = m_live.begin(); iterator != m_live.end(); ++iterator)
    {
        if ((*iterator)->id != id)
        {
            continue;
        }
        HostLiveInstance& live = **iterator;
        if (live.window != nullptr)
        {
            live.window->dispose();
        }
        if (live.context != nullptr)
        {
            QString error;
            if (!live.context->teardown(&error, flushStorage))
            {
                qCWarning(lcHostSession).noquote() << "卸载实例时落盘失败：" << error;
            }
        }
        if (live.window != nullptr)
        {
            live.window->setContext(nullptr);
            live.window->hide();
            live.window->deleteLater();
        }
        m_live.erase(iterator);
        return true;
    }
    return false;
}

void HostSession::applyInstanceState(const WidgetInstance& instance)
{
    HostLiveInstance* live = findLive(instance.id);
    if (live == nullptr || live->window == nullptr)
    {
        return;
    }
    live->window->setScreenName(instance.screen);
    live->window->setScalePercent(instance.scale);
    live->window->setLocked(instance.locked);
    live->window->move(instance.pos);
    live->window->setVisible(instance.visible);
}

void HostSession::pushChanged()
{
    if (m_connection == nullptr || m_store == nullptr)
    {
        return;
    }
    QJsonArray array;
    for (const WidgetInstance& instance : m_store->instances())
    {
        array.append(instance.toJson());
    }
    QJsonObject params;
    params.insert(QStringLiteral("instances"), array);
    m_connection->sendEvent(WidgetMethod::WidgetChanged, params);
}

void HostSession::applySkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    for (const std::unique_ptr<HostLiveInstance>& live : m_live)
    {
        if (live->context != nullptr)
        {
            // 上下文负责通知订阅者（WidgetWindow::onSkinChanged 重算配色并重绘）
            live->context->setSkin(m_skin);
        }
    }
    qCInfo(lcHostSession) << "skin applied" << m_skin.id << "opacity" << m_skin.opacity;
}

void HostSession::onWindowMoved(const QString& id, const QPoint& pos)
{
    if (m_store == nullptr || !m_canPersist)
    {
        // 只读运行（load 失败）时位置不回写，但也不影响窗口当前显示
        return;
    }
    WidgetInstance updated = m_store->instance(id);
    if (updated.id.isEmpty())
    {
        return;
    }
    updated.pos = pos;
    // 跨屏拖动时同时更新记录的屏幕名：否则下次启动断屏拉回会按旧屏幕把窗口拽回去
    const QScreen* screen = QGuiApplication::screenAt(pos);
    if (screen != nullptr && !screen->name().isEmpty())
    {
        updated.screen = screen->name();
    }
    QString error;
    if (!m_store->updateInstance(updated, &error))
    {
        qCWarning(lcHostSession).noquote() << "回写实例位置失败：" << error;
        return;
    }
    pushChanged();
}

bool HostSession::canWrite(HostReply* refusal) const
{
    QString reason;
    if (m_store == nullptr)
    {
        reason = QStringLiteral("宿主还没有初始化实例列表");
    }
    else if (!m_canPersist)
    {
        // load 失败：实例列表不可信，任何写回都会把用户手改的文件覆盖掉
        reason = QStringLiteral("widgets.json 读取失败，本次运行不保存改动");
    }
    if (reason.isEmpty())
    {
        return true;
    }
    if (refusal != nullptr)
    {
        *refusal = HostReply::failure(ErrorCode::Internal, reason);
    }
    return false;
}

HostLiveInstance* HostSession::findLive(const QString& id)
{
    for (const std::unique_ptr<HostLiveInstance>& live : m_live)
    {
        if (live->id == id)
        {
            return live.get();
        }
    }
    return nullptr;
}

QPoint HostSession::defaultPositionForNewInstance(WidgetType type) const
{
    // 默认放在光标所在屏幕（桌面）的中心：桌面边缘常被任务栏/其它窗口挡住，新建后看不见。
    // 连续添加时按存活实例数做小级联偏移，避免像素级完全重叠。
    const QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    const QRect area = (screen != nullptr) ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);
    const QSize size = widgetTypeDefaultSize(type);
    const qint32 cascade = static_cast<qint32>(m_live.size() % 5) * 24;
    const QPoint center =
        area.center() - QPoint(size.width() / 2, size.height() / 2) + QPoint(cascade, cascade);
    const qint32 maxX = qMax(area.left(), area.right() - size.width());
    const qint32 maxY = qMax(area.top(), area.bottom() - size.height());
    return QPoint(qBound(area.left(), center.x(), maxX), qBound(area.top(), center.y(), maxY));
}
}  // namespace my_dock::widgets
