/**
 * @file   SystemLocation.cpp
 * @brief  Windows 定位实现：C++/WinRT 申请权限 + 取一次坐标 + 拒绝记忆落盘。
 *
 * @details
 * - 公寓初始化只在「尚未初始化」时进行，绝不把已在用的 STA 改成 MTA；
 * - `RequestAccessAsync()` / `GetGeopositionAsync()` 都用 `Completed()` 回调接结果，
 *   不使用 `.get()`：GUI 线程上同步等待会卡住消息泵，系统权限对话框永远等不回来；
 * - 每次请求分配一个自增代号；`cancel()` / 超时把「当前有效代号」置 0，迟到的
 *   `AsyncStatus::Canceled` 回调因此被整条丢弃（`cancel()` 一条信号都不发，超时只发一次）；
 * - Completed 回调可能落在线程池线程上：回调里**不解引用 `this`**，只取结果数据与代号，
 *   再用 `QMetaObject::invokeMethod` 排队回对象线程；「检查存活 + 投递」与析构的
 *   「置死 + 取消」共用一把互斥量，因此不存在 UAF 窗口；
 * - 拒绝（`Denied`）与系统开关关闭（`Unspecified`）才写 `locationConsent: "denied"`，
 *   超时之类的瞬时失败不改写已记录的状态。
 *
 * @note 日志分类固定 `mydock.location.system`。坐标不进日志（属于用户位置信息）。
 *
 * @warning WinRT 头必须排在 Qt 头之前，并且要么 `init_apartment()` 两次、要么用
 *          `CoGetApartmentType()` 判一次——重复初始化 STA 会返回 `S_FALSE`，而把 STA 改成
 *          MTA 会直接 `RPC_E_CHANGED_MODE`，还会连累剪贴板与拖放。
 */
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

// MSVC 的 <experimental/coroutine> 已被标记为「即将移除」并会直接静态断言失败，而 C++/WinRT
// 的头仍会包含它。本项目不使用协程（全部走 Completed 回调），只需要关掉这条 STL 断言。
#ifndef _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#define _SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS
#endif

#include <combaseapi.h>
#include <windows.h>

// Windows SDK 的 C++/WinRT 头在 /W4 /WX 下会带出若干无害告警（例如 C4265 虚析构），
// 项目一律把它们当第三方代码静音；模板实例化点的告警仍会照常报出。
#pragma warning(push, 0)
#include <winrt/Windows.Devices.Geolocation.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/base.h>
#pragma warning(pop)

#include <QLoggingCategory>
#include <QMetaObject>
#include <QString>
#include <QTimer>
#include <QtGlobal>
#include <memory>
#include <mutex>
#include <utility>

#include "win/system/LocationCache.hpp"
#include "win/system/SystemLocation.hpp"

Q_LOGGING_CATEGORY(lcSystemLocation, "mydock.location.system")

namespace my_dock::win
{
namespace
{
/// 期望精度（米）。天气只需要城市级精度，取粗一点更快出结果、也更省电。
constexpr qint32 kDesiredAccuracyMeters = 500;

/**
 * @brief 初始化 WinRT 公寓（仅在尚未初始化时）。
 * @param error 失败时写入原因。
 * @return 公寓可用返回 true。
 * @note Qt 主线程通常已被 `OleInitialize` 初始化成 STA；此时什么都不做。
 */
bool ensureApartment(QString* error)
{
    APTTYPE apartmentType = APTTYPE_CURRENT;
    APTTYPEQUALIFIER qualifier = APTTYPEQUALIFIER_NONE;
    const HRESULT result = ::CoGetApartmentType(&apartmentType, &qualifier);
    if (result == CO_E_NOTINITIALIZED)
    {
        try
        {
            winrt::init_apartment(winrt::apartment_type::single_threaded);
        }
        catch (const winrt::hresult_error& exception)
        {
            if (error != nullptr)
            {
                *error = QString::fromWCharArray(exception.message().c_str());
            }
            return false;
        }
        return true;
    }
    if (FAILED(result))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("0x%1").arg(
                static_cast<qulonglong>(static_cast<unsigned long>(result)), 8, 16);
        }
        return false;
    }
    return true;
}
}  // namespace

/**
 * @brief WinRT 句柄、在途操作与生命周期握手状态。
 *
 * @note 定义在 .cpp 里，头文件因此完全不依赖 winrt，也不会把平台头扩散到 `widgets/`。
 */
struct SystemLocation::Impl
{
    /// 定位器；默认空，第一次 `requestLocation()` 时才创建。
    winrt::Windows::Devices::Geolocation::Geolocator geolocator{nullptr};

    /// 在途的权限申请。
    winrt::Windows::Foundation::IAsyncOperation<
        winrt::Windows::Devices::Geolocation::GeolocationAccessStatus>
        accessOperation{nullptr};

    /// 在途的位置请求。
    winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Devices::Geolocation::Geoposition>
        positionOperation{nullptr};

    /// 定位器是否已创建成功。
    bool runtimeReady{false};

    /**
     * @brief 回调线程与析构之间的握手。
     *
     * @note 光有一个原子标志挡不住 UAF：回调里「读标志」与「invokeMethod(this)」之间，
     *       析构可能已经开始。因此把「检查存活 + 投递事件」放在这把锁里，析构在同一个锁里
     *       置 `alive = false`，两者因此串行：要么回调先把事件投进队列（此时对象必然还活着，
     *       投递完成后析构才开始；未处理的事件会被 ~QObject 丢弃），要么析构先置死、回调
     *       直接返回、连 `this` 都不再触碰。
     */
    struct Lifetime
    {
        std::mutex mutex;  ///< 只在「检查 + 投递」与「置死」两处短暂持有
        bool alive{true};  ///< 对象是否还活着
    };

    /// 与 Completed 回调共享的生命周期状态。
    std::shared_ptr<Lifetime> lifetime{std::make_shared<Lifetime>()};

    /**
     * @brief 取消在途操作。
     * @note `Cancel()` 在操作已完成时会抛 `hresult_error`，这里直接忽略：取消本来就没有失败语义。
     */
    void cancelAll()
    {
        try
        {
            if (accessOperation != nullptr)
            {
                accessOperation.Cancel();
            }
        }
        catch (const winrt::hresult_error&)
        {
            // 已经结束的操作取消会抛异常，忽略。
        }
        try
        {
            if (positionOperation != nullptr)
            {
                positionOperation.Cancel();
            }
        }
        catch (const winrt::hresult_error&)
        {
            // 同上。
        }
    }
};

SystemLocation::SystemLocation(QObject* parent)
    : SystemLocation(LocationCache::defaultFilePath(), parent)
{
}

SystemLocation::SystemLocation(QString cacheFilePath, QObject* parent)
    : QObject(parent), m_impl(std::make_unique<Impl>()), m_cacheFilePath(std::move(cacheFilePath))
{
    m_timeoutTimer = new QTimer(this);
    m_timeoutTimer->setSingleShot(true);
    connect(m_timeoutTimer, &QTimer::timeout, this, &SystemLocation::handleTimeout);

    // 构造只读缓存，不碰 WinRT：用例因此可以在不触发系统交互的前提下验证拒绝记忆。
    if (!m_cacheFilePath.isEmpty())
    {
        LocationCache cache(m_cacheFilePath);
        LocationConsent consent = LocationConsent::Unknown;
        cache.loadConsent(&consent);
        if (consent == LocationConsent::Denied)
        {
            m_access = LocationAccess::Denied;
        }
        else if (consent == LocationConsent::Allowed)
        {
            m_access = LocationAccess::Allowed;
        }
    }
}

SystemLocation::~SystemLocation()
{
    // 在锁内置死：任何正在「检查 + 投递」的回调要么已经投递完（事件会被 ~QObject 丢掉），
    // 要么拿到锁后看到 alive == false 直接返回。锁外再取消 WinRT 操作，避免持锁调用外部代码。
    if (m_impl != nullptr)
    {
        std::lock_guard<std::mutex> lock(m_impl->lifetime->mutex);
        m_impl->lifetime->alive = false;
    }
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
    if (m_impl != nullptr)
    {
        m_impl->cancelAll();
    }
}

QString SystemLocation::defaultCacheFilePath()
{
    return LocationCache::defaultFilePath();
}

QString SystemLocation::cacheFilePath() const
{
    return m_cacheFilePath;
}

LocationAccess SystemLocation::accessState() const
{
    return m_access;
}

bool SystemLocation::isDenied() const
{
    return m_access == LocationAccess::Denied || m_access == LocationAccess::Disabled;
}

bool SystemLocation::isBusy() const
{
    return m_busy;
}

void SystemLocation::requestLocation()
{
    if (m_busy)
    {
        qCDebug(lcSystemLocation) << "已有在途系统定位请求，忽略本次调用";
        return;
    }
    if (isDenied())
    {
        // 契约 §8 第 3 条：拒绝之后不再弹窗，也不再调用 WinRT。
        qCInfo(lcSystemLocation) << "已记住拒绝，不再申请定位权限";
        emit locationFailed(m_access, tr("定位权限已被关闭，可在天气小部件设置里重新开启"));
        return;
    }

    if (!ensureApartment(nullptr))
    {
        fail(LocationAccess::Unknown, tr("系统定位不可用：无法初始化 WinRT"));
        return;
    }

    if (!m_impl->runtimeReady)
    {
        try
        {
            m_impl->geolocator = winrt::Windows::Devices::Geolocation::Geolocator();
            m_impl->geolocator.DesiredAccuracyInMeters(kDesiredAccuracyMeters);
            m_impl->runtimeReady = true;
        }
        catch (const winrt::hresult_error& exception)
        {
            qCWarning(lcSystemLocation) << "创建 Geolocator 失败";
            fail(
                LocationAccess::Unknown,
                tr("系统定位不可用：%1").arg(QString::fromWCharArray(exception.message().c_str())));
            return;
        }
    }

    m_busy = true;
    m_activeGeneration = ++m_generationCounter;
    m_timeoutTimer->start(qMax(m_timeoutMs, 1));

    if (m_access == LocationAccess::Allowed)
    {
        beginPositionRequest(m_activeGeneration);
        return;
    }
    beginAccessRequest(m_activeGeneration);
}

void SystemLocation::cancel()
{
    if (!m_busy)
    {
        return;
    }
    // 先作废代号再取消：Cancel() 之后回调仍会到达，但代号对不上就整条丢弃。
    m_activeGeneration = 0;
    m_impl->cancelAll();
    finishRequest();
    qCDebug(lcSystemLocation) << "系统定位请求已取消（不发信号）";
}

void SystemLocation::forgetConsent()
{
    setAccess(LocationAccess::Unknown);
    persistConsent(LocationAccess::Unknown);
    qCInfo(lcSystemLocation) << "已清除定位许可记忆，下次会重新申请";
}

qint32 SystemLocation::timeoutMs() const
{
    return m_timeoutMs;
}

void SystemLocation::setTimeoutMs(qint32 timeoutMs)
{
    m_timeoutMs = qMax(timeoutMs, 1);
}

void SystemLocation::beginAccessRequest(quint64 generation)
{
    try
    {
        auto operation = m_impl->geolocator.RequestAccessAsync();
        m_impl->accessOperation = operation;
        // 回调可能落在线程池线程上：这里只取结果数据，然后在生命周期锁里做「检查 + 投递」。
        // 投递之后由对象线程执行 handle*，事件未处理就被 ~QObject 丢弃，因此 functor 里
        // 不需要（也无法）再做存活检查。
        const std::shared_ptr<Impl::Lifetime> lifetime = m_impl->lifetime;
        operation.Completed(
            [this, lifetime, generation](auto&& sender,
                                         winrt::Windows::Foundation::AsyncStatus status)
            {
                // -1 表示操作没有正常完成（取消、出错）：不改许可，只报失败。
                qint32 accessStatus = -1;
                if (status == winrt::Windows::Foundation::AsyncStatus::Completed)
                {
                    try
                    {
                        accessStatus = static_cast<qint32>(sender.GetResults());
                    }
                    catch (const winrt::hresult_error&)
                    {
                        accessStatus = -1;
                    }
                }
                std::lock_guard<std::mutex> lock(lifetime->mutex);
                if (!lifetime->alive)
                {
                    return;
                }
                QMetaObject::invokeMethod(
                    this,
                    [this, generation, accessStatus]()
                    {
                        handleAccessStatus(accessStatus, generation);
                    },
                    Qt::QueuedConnection);
            });
    }
    catch (const winrt::hresult_error& exception)
    {
        qCWarning(lcSystemLocation) << "申请定位权限失败";
        fail(LocationAccess::Unknown,
             tr("申请定位权限失败：%1").arg(QString::fromWCharArray(exception.message().c_str())));
    }
}

void SystemLocation::beginPositionRequest(quint64 generation)
{
    if (!m_impl->runtimeReady)
    {
        fail(LocationAccess::Unknown, tr("系统定位未就绪"));
        return;
    }
    try
    {
        auto operation = m_impl->geolocator.GetGeopositionAsync();
        m_impl->positionOperation = operation;
        const std::shared_ptr<Impl::Lifetime> lifetime = m_impl->lifetime;
        operation.Completed(
            [this, lifetime, generation](auto&& sender,
                                         winrt::Windows::Foundation::AsyncStatus status)
            {
                bool succeeded = false;
                qreal latitude = 0.0;
                qreal longitude = 0.0;
                qreal accuracyMeters = -1.0;
                if (status == winrt::Windows::Foundation::AsyncStatus::Completed)
                {
                    try
                    {
                        const auto coordinate = sender.GetResults().Coordinate();
                        latitude = coordinate.Latitude();
                        longitude = coordinate.Longitude();
                        accuracyMeters = coordinate.Accuracy();
                        succeeded = true;
                    }
                    catch (const winrt::hresult_error&)
                    {
                        succeeded = false;
                    }
                }
                std::lock_guard<std::mutex> lock(lifetime->mutex);
                if (!lifetime->alive)
                {
                    return;
                }
                QMetaObject::invokeMethod(
                    this,
                    [this, generation, succeeded, latitude, longitude, accuracyMeters]()
                    {
                        handlePositionResult(succeeded, latitude, longitude, accuracyMeters,
                                             generation);
                    },
                    Qt::QueuedConnection);
            });
    }
    catch (const winrt::hresult_error& exception)
    {
        qCWarning(lcSystemLocation) << "发起位置请求失败";
        fail(LocationAccess::Unknown,
             tr("发起定位请求失败：%1").arg(QString::fromWCharArray(exception.message().c_str())));
    }
}

void SystemLocation::handleAccessStatus(qint32 accessStatus, quint64 generation)
{
    if (generation == 0 || generation != m_activeGeneration)
    {
        // 已取消、已超时，或被更晚的请求顶替：迟到的结果直接丢弃。
        qCDebug(lcSystemLocation) << "丢弃过期的权限申请结果";
        return;
    }
    if (accessStatus < 0)
    {
        fail(LocationAccess::Unknown, tr("定位权限申请未完成"));
        return;
    }
    const auto status =
        static_cast<winrt::Windows::Devices::Geolocation::GeolocationAccessStatus>(accessStatus);
    switch (status)
    {
        case winrt::Windows::Devices::Geolocation::GeolocationAccessStatus::Allowed:
            setAccess(LocationAccess::Allowed);
            persistConsent(LocationAccess::Allowed);
            // 同一轮请求继续取坐标，代号不变。
            beginPositionRequest(generation);
            return;
        case winrt::Windows::Devices::Geolocation::GeolocationAccessStatus::Denied:
            // 契约 §8：用户拒绝后记住选择，之后不再弹窗。
            setAccess(LocationAccess::Denied);
            persistConsent(LocationAccess::Denied);
            fail(LocationAccess::Denied, tr("用户拒绝了定位权限，天气将只显示未知图标"));
            return;
        case winrt::Windows::Devices::Geolocation::GeolocationAccessStatus::Unspecified:
            // 系统的「允许桌面应用访问你的位置」处于关闭状态：同样记住，之后不再申请。
            setAccess(LocationAccess::Disabled);
            persistConsent(LocationAccess::Denied);
            fail(LocationAccess::Disabled, tr("系统的定位开关处于关闭状态，天气将只显示未知图标"));
            return;
        default:
            break;
    }
    fail(LocationAccess::Unknown, tr("定位权限状态无法识别"));
}

void SystemLocation::handlePositionResult(bool succeeded, qreal latitude, qreal longitude,
                                          qreal accuracyMeters, quint64 generation)
{
    if (generation == 0 || generation != m_activeGeneration)
    {
        qCDebug(lcSystemLocation) << "丢弃过期的定位结果";
        return;
    }
    if (!succeeded || !isValidCoordinate(latitude, longitude))
    {
        fail(LocationAccess::Unknown, tr("没能取到系统定位坐标"));
        return;
    }
    finishRequest();
    SystemPosition position;
    position.valid = true;
    position.latitude = latitude;
    position.longitude = longitude;
    position.accuracyMeters = accuracyMeters;
    qCInfo(lcSystemLocation) << "系统定位成功";
    emit locationResolved(position);
}

void SystemLocation::handleTimeout()
{
    if (!m_busy)
    {
        return;
    }
    qCWarning(lcSystemLocation) << "系统定位超时";
    // 先作废代号，再取消：随后的 Canceled 回调不会再发第二个失败信号。
    m_activeGeneration = 0;
    m_impl->cancelAll();
    fail(LocationAccess::Unknown, tr("系统定位超时"));
}

void SystemLocation::setAccess(LocationAccess access)
{
    if (m_access == access)
    {
        return;
    }
    m_access = access;
    emit accessChanged(m_access);
}

void SystemLocation::finishRequest()
{
    m_busy = false;
    m_activeGeneration = 0;
    if (m_timeoutTimer != nullptr)
    {
        m_timeoutTimer->stop();
    }
}

void SystemLocation::fail(LocationAccess access, const QString& message)
{
    finishRequest();
    // 只广播失败，**不改写**已记录的许可：超时、WinRT 错误都是瞬时失败，不能把 denied
    // 冲成 Unknown（否则用户下次会被重新弹窗）。
    qCWarning(lcSystemLocation) << message;
    emit locationFailed(access, message);
}

void SystemLocation::persistConsent(LocationAccess access)
{
    if (m_cacheFilePath.isEmpty())
    {
        return;
    }
    LocationConsent consent = LocationConsent::Unknown;
    if (access == LocationAccess::Allowed)
    {
        consent = LocationConsent::Allowed;
    }
    else if (access == LocationAccess::Denied || access == LocationAccess::Disabled)
    {
        consent = LocationConsent::Denied;
    }
    LocationCache cache(m_cacheFilePath);
    if (!cache.saveConsent(consent))
    {
        qCWarning(lcSystemLocation) << "写入定位许可记忆失败";
    }
}
}  // namespace my_dock::win
