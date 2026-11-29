/**
 * @file   WidgetContextImpl.cpp
 * @brief  `WidgetContext` 的宿主侧实现：定时器托管、健康日志、皮肤与设置广播。
 *
 * @details
 * - 定时器：句柄是自增 `qint32`（0 无效），`QTimer` 作为本对象的子对象创建，
 *   到期后按需自我回收（一次性定时器）或在 `clearTimer()` / `teardown()` 时统一停止；
 * - 存储：`WidgetDataStorage` 由本对象持有，`teardown()` 时先 flush 再释放；
 * - 日志：每个内置类型一个 `QLoggingCategory`（`mydock.widgets.<type>`），
 *   名字必须是静态存储期字符串，因此用 `Q_LOGGING_CATEGORY` 定义后按类型查表；
 * - 网络：只转发注入的 provider，**本文件不 include 也不实例化
 *   `QNetworkAccessManager`**，保证离线检查只需要放过天气模块。
 *
 * @note 全部方法都在 GUI 线程调用；本类不是线程安全的。
 *
 * @warning `teardown()` 之后 `storage()` 返回 nullptr：宿主必须保证卸载顺序是
 *          「`WidgetWindow::dispose()` → `teardown()` → 销毁窗口 → 销毁上下文」，
 *          否则小部件会在 `onDispose()` 里拿到空存储。
 */
#include <QLoggingCategory>
#include <QTimer>
#include <limits>
#include <utility>

#include "widgets/host/WidgetContextImpl.hpp"

namespace my_dock::widgets
{
// 8 个内置类型各一个分类：QLoggingCategory 只保存传入的字符串指针，名字必须是静态存储期
Q_LOGGING_CATEGORY(lcWidgetClock, "mydock.widgets.clock")
Q_LOGGING_CATEGORY(lcWidgetCalendar, "mydock.widgets.calendar")
Q_LOGGING_CATEGORY(lcWidgetSysMon, "mydock.widgets.sysmon")
Q_LOGGING_CATEGORY(lcWidgetSpectrum, "mydock.widgets.spectrum")
Q_LOGGING_CATEGORY(lcWidgetBattery, "mydock.widgets.battery")
Q_LOGGING_CATEGORY(lcWidgetTodo, "mydock.widgets.todo")
Q_LOGGING_CATEGORY(lcWidgetNotes, "mydock.widgets.notes")
Q_LOGGING_CATEGORY(lcWidgetWeather, "mydock.widgets.weather")

const QLoggingCategory& widgetLogCategory(WidgetType type)
{
    switch (type)
    {
        case WidgetType::Clock:
            return lcWidgetClock();
        case WidgetType::Calendar:
            return lcWidgetCalendar();
        case WidgetType::SysMon:
            return lcWidgetSysMon();
        case WidgetType::Spectrum:
            return lcWidgetSpectrum();
        case WidgetType::Battery:
            return lcWidgetBattery();
        case WidgetType::Todo:
            return lcWidgetTodo();
        case WidgetType::Notes:
            return lcWidgetNotes();
        case WidgetType::Weather:
            return lcWidgetWeather();
        case WidgetType::Count:
            // 哨兵与非法值：记在时钟分类下，日志不至于丢失。
            // 显式列 Count 而不是 default，保留 -Wswitch 对「漏掉的新变体」的告警
            break;
    }
    return lcWidgetClock();
}

WidgetContextImpl::WidgetContextImpl(Options options, QObject* parent)
    : QObject(parent),
      m_options(std::move(options)),
      m_settings(m_options.settings),
      m_skin(m_options.skin)
{
    // 存储按需创建：没有数据路径的实例（例如未来的第三方视图模型）不占文件句柄
    if (!m_options.dataFilePath.isEmpty())
    {
        m_storage = std::make_unique<WidgetDataStorage>(m_options.dataFilePath,
                                                        m_options.storageDebounceMs);
    }
}

WidgetContextImpl::~WidgetContextImpl()
{
    // 兜底：正常卸载由宿主显式调 teardown()；这里保留 flush，避免宿主漏调时把用户数据
    // 留在内存里丢掉。flush 失败的原因由 teardown() 内部记 warning。
    teardown(nullptr);
}

QString WidgetContextImpl::instanceId() const
{
    return m_options.instanceId;
}

WidgetType WidgetContextImpl::type() const
{
    return m_options.type;
}

QJsonObject WidgetContextImpl::settings() const
{
    return m_settings;
}

void WidgetContextImpl::setSettingsChangedHandler(std::function<void(const QJsonObject&)> handler)
{
    m_settingsChangedHandler = std::move(handler);
}

const render::SkinSpec& WidgetContextImpl::skin() const
{
    return m_skin;
}

void WidgetContextImpl::setSkinChangedHandler(std::function<void(const render::SkinSpec&)> handler)
{
    m_skinChangedHandler = std::move(handler);
}

WidgetStorage* WidgetContextImpl::storage()
{
    return m_storage.get();
}

WidgetTimerId WidgetContextImpl::setInterval(qint32 intervalMs, std::function<void()> callback)
{
    return createTimer(intervalMs, std::move(callback), false);
}

WidgetTimerId WidgetContextImpl::setTimeout(qint32 timeoutMs, std::function<void()> callback)
{
    return createTimer(timeoutMs, std::move(callback), true);
}

void WidgetContextImpl::clearTimer(WidgetTimerId id)
{
    if (id <= 0)
    {
        return;
    }
    if (!m_timers.contains(id))
    {
        return;
    }
    releaseTimer(id);
}

void WidgetContextImpl::log(WidgetLogLevel level, QStringView message)
{
    const QLoggingCategory& category = widgetLogCategory(m_options.type);
    // 先按级别判断再转 QString：调试日志默认关闭，每帧路径上的 ctx.log() 不该付格式化的钱
    switch (level)
    {
        case WidgetLogLevel::Debug:
            if (category.isDebugEnabled())
            {
                qCDebug(category).noquote() << message.toString();
            }
            break;
        case WidgetLogLevel::Info:
            if (category.isInfoEnabled())
            {
                qCInfo(category).noquote() << message.toString();
            }
            break;
        case WidgetLogLevel::Warning:
            if (category.isWarningEnabled())
            {
                qCWarning(category).noquote() << message.toString();
            }
            break;
        case WidgetLogLevel::Critical:
            if (category.isCriticalEnabled())
            {
                qCCritical(category).noquote() << message.toString();
            }
            break;
    }
}

QNetworkAccessManager* WidgetContextImpl::network()
{
    // 卸载后不再发网络请求：宿主可能已经销毁了 provider 指向的管理器
    if (m_tornDown)
    {
        return nullptr;
    }
    // 未声明 requiresNetwork 或宿主没有注入 provider 时一律返回 nullptr：
    // widgets 模块自身不创建 QNetworkAccessManager（离线检查只放过天气模块）
    if (!m_options.requiresNetwork || !m_options.networkProvider)
    {
        return nullptr;
    }
    return m_options.networkProvider();
}
void WidgetContextImpl::requestRemove()
{
    // 先拷一份 handler 到局部：宿主收到请求后会删除本实例（连带销毁本对象），
    // 之后的语句不能再读取任何成员
    const std::function<void()> handler = m_options.removeRequestHandler;
    if (handler)
    {
        handler();
    }
}

void WidgetContextImpl::setSettings(const QJsonObject& settings)
{
    if (m_settings == settings)
    {
        return;
    }
    m_settings = settings;
    notifySettingsChanged();
}

void WidgetContextImpl::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    // 总是通知一次：render::SkinSpec 是 Lead 维护的契约类型，没有 operator==，这里不比较。
    // 订阅方（WidgetWindow）用「重算缓存 + update()」消费通知，重复通知只多一次重绘；
    // 宿主只在收到 dock 的 host.setSkin 时调用一次本函数，不会因为通知回调里再调 setSkin
    // 而形成递归（回调里禁止改皮肤，这是宿主侧的约定）。
    notifySkinChanged();
}

void WidgetContextImpl::notifySkinChanged()
{
    if (m_skinChangedHandler)
    {
        m_skinChangedHandler(m_skin);
    }
}

void WidgetContextImpl::notifySettingsChanged()
{
    if (m_settingsChangedHandler)
    {
        m_settingsChangedHandler(m_settings);
    }
}

bool WidgetContextImpl::teardown(QString* error, bool flushStorage)
{
    if (m_tornDown)
    {
        return true;
    }
    m_tornDown = true;

    // 先停定时器再释放存储：回调里可能还在用存储
    for (QTimer* timer : std::as_const(m_timers))
    {
        if (timer != nullptr)
        {
            timer->stop();
            timer->deleteLater();
        }
    }
    m_timers.clear();

    bool flushed = true;
    if (m_storage != nullptr)
    {
        if (flushStorage)
        {
            QString flushError;
            flushed = m_storage->flush(&flushError);
            if (!flushed)
            {
                // 数据写不进去是用户可见的损失，不能静默返回 false 就算完
                qCWarning(widgetLogCategory(m_options.type))
                    << "widget data lost on teardown:" << flushError;
                if (error != nullptr)
                {
                    *error = flushError;
                }
            }
        }
        else
        {
            // 实例即将被 widget.remove 删除：它的数据文件马上就要删掉，落盘只会白写
            m_storage->discardPendingWrite();
        }
        // 句柄随上下文一起消失：小部件在 teardown 之后再访问 storage() 会拿到 nullptr
        m_storage.reset();
    }

    // 订阅者往往是窗口的回调：卸载后不应再有通知
    m_settingsChangedHandler = nullptr;
    m_skinChangedHandler = nullptr;
    return flushed;
}

bool WidgetContextImpl::isTornDown() const
{
    return m_tornDown;
}

qsizetype WidgetContextImpl::activeTimerCount() const
{
    return m_timers.size();
}

WidgetTimerId WidgetContextImpl::createTimer(qint32 intervalMs, std::function<void()> callback,
                                             bool singleShot)
{
    if (m_tornDown || intervalMs <= 0 || !callback)
    {
        return 0;
    }

    const WidgetTimerId id = m_nextTimerId;
    // 句柄用尽（2^31 次注册）时回绕到 1：极端情况下会与存活句柄冲突，但那需要
    // 单个实例注册二十亿个定时器，实际不可能发生
    m_nextTimerId =
        (m_nextTimerId == std::numeric_limits<WidgetTimerId>::max()) ? 1 : (m_nextTimerId + 1);

    auto* timer = new QTimer(this);
    timer->setSingleShot(singleShot);
    timer->setInterval(intervalMs);
    m_timers.insert(id, timer);

    // 回调存进连接：Qt 在连接被销毁（含定时器析构）时自动断开，不持有裸 std::function
    QObject::connect(timer, &QTimer::timeout, this,
                     [this, id, singleShot, callback]()
                     {
                         const auto iterator = m_timers.constFind(id);
                         if (iterator == m_timers.cend())
                         {
                             // 已经 clearTimer 过：回调不再执行
                             return;
                         }
                         callback();
                         // 一次性定时器执行完即回收；回调里可能已经 clearTimer，这里再查一次
                         if (singleShot && m_timers.contains(id))
                         {
                             releaseTimer(id);
                         }
                     });
    timer->start();
    return id;
}

void WidgetContextImpl::releaseTimer(WidgetTimerId id)
{
    const auto iterator = m_timers.find(id);
    if (iterator == m_timers.end())
    {
        return;
    }
    // 先摘表再停表：摘表之后的任何查找都不会再拿到这个（即将析构的）定时器
    QTimer* timer = iterator.value();
    m_timers.erase(iterator);
    if (timer != nullptr)
    {
        timer->stop();
        // 可能正处于该定时器的 timeout 回调里：deleteLater 比 delete 安全
        timer->deleteLater();
    }
}
}  // namespace my_dock::widgets
