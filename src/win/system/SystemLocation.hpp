/**
 * @file   SystemLocation.hpp
 * @brief  Windows 定位：申请定位权限、取一次坐标、记住用户的拒绝（契约 §8 第 3 条）。
 *
 * @details
 * 实现路线是 **C++/WinRT**：`winrt::Windows::Devices::Geolocation::Geolocator`，链接
 * `windowsapp`。选它是因为 Windows SDK 自带的 `winrt/Windows.Devices.Geolocation.h` 已经声明
 * 了 `RequestAccessAsync` / `GetGeopositionAsync` 与 `GeolocationAccessStatus`，而 SDK 不提供
 * 等价的 C 风格 `IGeolocator` 头文件——走 WRL 路线得自己声明 ABI 接口，反而更容易写错。
 *
 * 流程（全部异步，任何一步都不阻塞 GUI 线程）：
 * 1. 读 `location-cache.json` 的 `locationConsent`；`denied` 则直接失败、**不再申请**；
 * 2. 否则调 `RequestAccessAsync()`，把 `Allowed` / `Denied` / `Unspecified` 映射成三态；
 * 3. 拿到许可后调 `GetGeopositionAsync()` 取一次坐标；
 * 4. 拒绝或系统开关关闭时把 `denied` 写进缓存（用户可在设置里用 `forgetConsent()` 重新开启）。
 *
 * **请求代号（generation）**：每次 `requestLocation()` 分配一个自增的 `quint64`。`cancel()`
 * 与超时会把「当前有效代号」置 0 并取消 WinRT 操作；`IAsyncOperation::Cancel()` 之后回调仍会
 * 以 `AsyncStatus::Canceled` 到达，回调里发现代号不再匹配就整条丢弃。因此：
 * - 每次请求最多一个结果信号（`locationResolved` 或 `locationFailed`）；
 * - `cancel()` **一条信号都不发**；
 * - 超时只发一次 `locationFailed`，随后到达的取消回调被丢掉。
 *
 * @note
 * - **只在 GUI 线程构造与调用**：`IAsyncOperation::Completed` 的回调可能落在线程池线程上，
 *   实现里只捕获「不可变代号 + 结果数据 + 生命周期状态」，在**生命周期锁内**检查存活并
 *   `QMetaObject::invokeMethod` 把结果排队回对象线程，在那里校验代号并改状态；回调本身
 *   **不解引用** `this`。析构在同一把锁里置 `alive = false`，因此「检查 + 投递」与
 *   「置死 + 取消」不会交错——原子标志单独挡不住这个窗口。
 * - 公寓（apartment）处理：Qt 主线程通常已被 `OleInitialize` 初始化成 STA，此处只在
 *   `CoGetApartmentType()` 报 `CO_E_NOTINITIALIZED` 时才 `init_apartment(single_threaded)`，
 *   不会把已经在用的 STA 改成 MTA（那会弄坏剪贴板与拖放）。
 * - 对未打包的桌面程序，Windows **不会**弹系统权限对话框：`RequestAccessAsync()` 直接返回
 *   全局开关的状态（`Denied` 或 `Unspecified`）。因此契约 §8 说的「弹窗说明用途」必须由
 *   小部件自己实现（见 E3），本类只负责申请与回报状态。
 * - 任何失败都经 `locationFailed()` 返回明确原因，不抛异常；失败**不改写**已记录的许可状态
 *   （超时之类的瞬时失败不能把 `denied` 冲成 `Unknown`）。
 *
 * @warning 传入的缓存路径只由本类与 `LocationCache` 使用；用例用 `QTemporaryDir` 注入，
 *          生产代码用 `defaultCacheFilePath()`（与 `widgets.json` 同目录）。
 */

#pragma once

#include <QObject>
#include <QString>
#include <QtGlobal>
#include <memory>

class QTimer;

namespace my_dock::win
{
/// 系统定位权限申请的超时（毫秒）。授权通常瞬间返回，取值只防「系统不回应」。
inline constexpr qint32 kDefaultSystemLocationTimeoutMs = 15000;

/**
 * @brief 系统定位的许可状态（契约 §8 要求的三态）。
 *
 * @note `Disabled` 只在本次运行内区分「系统开关关闭」与「用户拒绝」；两者都写进缓存
 *       `locationConsent: "denied"`，下次启动一律按 `Denied` 处理（不再弹窗）。
 */
enum class LocationAccess : qint32
{
    Unknown = 0,  ///< 未申请过，或申请未完成
    Allowed = 1,  ///< 已授权
    Denied = 2,   ///< 用户拒绝，或上次已记为拒绝
    Disabled = 3  ///< 系统的「允许桌面应用访问你的位置」处于关闭状态
};

/**
 * @brief 一次系统定位结果。
 */
struct SystemPosition
{
    bool valid{false};           ///< 是否有效
    qreal latitude{0.0};         ///< 纬度（度）
    qreal longitude{0.0};        ///< 经度（度）
    qreal accuracyMeters{-1.0};  ///< 精度（米）；未知为负
};

/**
 * @brief Windows 定位封装（异步、无阻塞）。
 */
class SystemLocation final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 用默认缓存路径构造。
     * @param parent 父对象。
     */
    explicit SystemLocation(QObject* parent = nullptr);

    /**
     * @brief 用显式缓存路径构造。
     * @param cacheFilePath `location-cache.json` 路径；空串表示不读写缓存。
     * @param parent 父对象。
     * @note 构造只读缓存里的许可记录，**不碰 WinRT**：因此用例可以在不触发任何系统交互的
     *       前提下检查「拒绝记忆」。
     */
    explicit SystemLocation(QString cacheFilePath, QObject* parent = nullptr);

    ~SystemLocation() override;

    /// @brief `location-cache.json` 的默认路径（与 `widgets.json` 同目录）。
    static QString defaultCacheFilePath();

    /// @brief 当前使用的缓存文件路径。
    QString cacheFilePath() const;

    /// @brief 当前许可状态；构造时来自缓存。
    LocationAccess accessState() const;

    /// @brief 是否已记住拒绝（`Denied` 或本次运行内的 `Disabled`）。
    bool isDenied() const;

    /// @brief 是否有在途的权限申请或定位请求。
    bool isBusy() const;

    /**
     * @brief 申请权限并取一次坐标。
     * @note 已记住拒绝时立刻发 `locationFailed(Denied, …)`，不调用任何 WinRT 接口（契约 §8：
     *       之后不再弹窗）。已有在途请求时忽略本次调用。一次请求最多一个结果信号。
     */
    void requestLocation();

    /**
     * @brief 取消在途请求。
     * @note **不发任何信号**，也不改写许可状态；随后到达的 WinRT 完成回调按代号丢弃。
     */
    void cancel();

    /**
     * @brief 忘记之前的拒绝，允许下次重新申请（小部件设置里的「重新开启」）。
     * @note 直接从缓存里删除 `locationConsent` 键，并复位内存状态。
     */
    void forgetConsent();

    /// @brief 单次定位超时（毫秒）。
    qint32 timeoutMs() const;

    /**
     * @brief 设置单次定位超时。
     * @param timeoutMs 毫秒，内部夹到不小于 1。
     */
    void setTimeoutMs(qint32 timeoutMs);

signals:
    /**
     * @brief 许可状态变化。
     * @param access 最新状态。
     */
    void accessChanged(my_dock::win::LocationAccess access);

    /**
     * @brief 定位成功。
     * @param position 坐标；`valid` 恒为 true。
     */
    void locationResolved(const my_dock::win::SystemPosition& position);

    /**
     * @brief 定位失败。
     * @param access 失败时的许可状态（只用于提示，不会因此改写已记录的状态）。
     * @param message 面向用户的中文原因。
     */
    void locationFailed(my_dock::win::LocationAccess access, const QString& message);

private:
    /**
     * @brief 申请定位权限（内部用 C++/WinRT）。
     * @param generation 本次请求的代号，用于丢弃迟到结果。
     */
    void beginAccessRequest(quint64 generation);

    /**
     * @brief 发起一次位置请求（内部用 C++/WinRT）。
     * @param generation 本次请求的代号，用于丢弃迟到结果。
     */
    void beginPositionRequest(quint64 generation);

    /**
     * @brief 处理权限申请结果（对象线程上执行）。
     * @param accessStatus WinRT 的 `GeolocationAccessStatus` 数值（-1 表示操作未完成）。
     * @param generation 结果所属请求代号；与当前有效代号不符时整条丢弃。
     */
    void handleAccessStatus(qint32 accessStatus, quint64 generation);

    /**
     * @brief 处理位置请求结果（对象线程上执行）。
     * @param succeeded 是否取到坐标。
     * @param latitude 纬度（度）。
     * @param longitude 经度（度）。
     * @param accuracyMeters 精度（米）。
     * @param generation 结果所属请求代号；与当前有效代号不符时整条丢弃。
     */
    void handlePositionResult(bool succeeded, qreal latitude, qreal longitude, qreal accuracyMeters,
                              quint64 generation);

    /**
     * @brief 超时回调：作废代号、取消在途操作，并只报一次超时。
     */
    void handleTimeout();

    /**
     * @brief 更新并广播许可状态（只用于确定性的许可结果，不用于瞬时失败）。
     * @param access 新状态。
     */
    void setAccess(LocationAccess access);

    /**
     * @brief 结束本轮请求：清在途标记、停超时定时器、作废请求代号。
     */
    void finishRequest();

    /**
     * @brief 记一次失败并发信号。
     * @param access 失败时的许可状态，只作为信号参数，**不改写** `m_access`。
     * @param message 面向用户的原因。
     */
    void fail(LocationAccess access, const QString& message);

    /**
     * @brief 把许可写进缓存（`granted` / `denied`）。
     * @param access 许可状态。
     */
    void persistConsent(LocationAccess access);

    /// WinRT 句柄等实现细节；头文件不包含任何 winrt 头，避免把平台头扩散出去。
    struct Impl;

    /// WinRT 实现细节。
    std::unique_ptr<Impl> m_impl;

    /// 缓存文件路径。
    QString m_cacheFilePath;

    /// 当前许可状态。
    LocationAccess m_access{LocationAccess::Unknown};

    /// 单次定位超时（毫秒）。
    qint32 m_timeoutMs{kDefaultSystemLocationTimeoutMs};

    /// 是否有在途请求。
    bool m_busy{false};

    /// 超时定时器。
    QTimer* m_timeoutTimer{nullptr};

    /// 当前有效请求代号；0 表示「没有需要接收结果的请求」。
    quint64 m_activeGeneration{0};

    /// 请求代号发号器，只增不减。
    quint64 m_generationCounter{0};
};
}  // namespace my_dock::win

/// 让 `QVariant` 与队列连接认识系统定位结果与许可状态。
Q_DECLARE_METATYPE(my_dock::win::SystemPosition)
Q_DECLARE_METATYPE(my_dock::win::LocationAccess)
