/**
 * @file   tst_systemlocation.cpp
 * @brief  SystemLocation 的单元测试：拒绝记忆、许可读取、默认值与析构安全。
 *
 * @details
 * **本文件的用例一律不申请真实定位权限**：对未打包桌面程序，`RequestAccessAsync()` 会读
 * 系统的全局定位开关，测试里调用它等于去碰宿主机的隐私设置（某些配置下还会弹系统对话框），
 * 因此在自动化测试里完全不碰。
 *
 * 覆盖的是「与 WinRT 无关、但错了一定会出问题」的那部分：
 * - 构造只读缓存、不初始化 WinRT（`accessState()` 来自缓存）；
 * - 已记住 `denied` 时 `requestLocation()` 立刻失败、不再弹窗、不阻塞；
 * - `forgetConsent()` 清除记忆并允许下次重新申请；
 * - `cancel()` / 析构在没有在途请求时安全；
 * - 超时值的默认与下界。
 *
 * @note `QTEST_GUILESS_MAIN`：本类不创建窗口。缓存路径一律用 `QTemporaryDir` 注入。
 */

#include <QElapsedTimer>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>
#include <memory>

#include <QtTest/QtTest>

#include "win/system/LocationCache.hpp"
#include "win/system/SystemLocation.hpp"

using my_dock::win::CachedLocation;
using my_dock::win::LocationAccess;
using my_dock::win::LocationCache;
using my_dock::win::LocationConsent;
using my_dock::win::LocationSource;
using my_dock::win::SystemLocation;
using my_dock::win::SystemPosition;

namespace
{
/// @brief 测试用缓存文件名。
QString cacheFileName()
{
    return QStringLiteral("location-cache.json");
}
}  // namespace

/**
 * @brief SystemLocation 测试夹具。
 */
class SystemLocationTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 注册自定义类型，供 QSignalSpy 取值。
     */
    void initTestCase();

    /**
     * @brief 每个用例前准备独立的临时缓存目录。
     */
    void init();

    /**
     * @brief 每个用例后清掉临时目录。
     */
    void cleanup();

    /**
     * @brief 构造只读缓存：默认状态是 Unknown，且不碰 WinRT。
     */
    void construct_defaultsToUnknownWithoutSystemAccess();

    /**
     * @brief 缓存里的 `denied` 会被读到，并短路 `requestLocation()`。
     */
    void deniedMemory_blocksPromptAndFailsFast();

    /**
     * @brief 缓存里的 `granted` 会被读成 Allowed，且不算「已拒绝」。
     */
    void grantedMemory_loadedAsAllowed();

    /**
     * @brief 瞬时失败（超时）不改写已记录的许可记忆。
     */
    void transientFailure_keepsRecordedConsent();

    /**
     * @brief `forgetConsent()` 清掉缓存里的键，之后可以重新申请。
     */
    void forgetConsent_clearsDeniedMemory();

    /**
     * @brief 没有在途请求时 `cancel()` 是空操作。
     */
    void cancelWithoutRequest_isNoop();

    /**
     * @brief 超时默认值是 15 秒，设置时下界为 1 毫秒。
     */
    void timeoutMs_hasDefaultAndLowerBound();

    /**
     * @brief 构造与析构不崩溃（含已记住拒绝的情况）。
     */
    void destructor_isSafe();

    /**
     * @brief 缓存路径为空时也不崩溃（不读写缓存）。
     */
    void emptyCachePath_isTolerated();

private:
    /// @brief 本用例的缓存路径。
    QString cacheFilePath() const;

    /// 临时目录：每个用例独立。
    std::unique_ptr<QTemporaryDir> m_tempDir;
};

void SystemLocationTest::initTestCase()
{
    qRegisterMetaType<SystemPosition>("my_dock::win::SystemPosition");
    qRegisterMetaType<LocationAccess>("my_dock::win::LocationAccess");
}

void SystemLocationTest::init()
{
    m_tempDir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_tempDir->isValid());
}

void SystemLocationTest::cleanup()
{
    m_tempDir.reset();
}

QString SystemLocationTest::cacheFilePath() const
{
    if (!m_tempDir || !m_tempDir->isValid())
    {
        return QString();
    }
    return m_tempDir->filePath(cacheFileName());
}

void SystemLocationTest::construct_defaultsToUnknownWithoutSystemAccess()
{
    SystemLocation location{cacheFilePath()};
    QCOMPARE(location.accessState(), LocationAccess::Unknown);
    QVERIFY(!location.isDenied());
    QVERIFY(!location.isBusy());
    QCOMPARE(location.cacheFilePath(), cacheFilePath());
    QVERIFY(!SystemLocation::defaultCacheFilePath().isEmpty());
}

void SystemLocationTest::deniedMemory_blocksPromptAndFailsFast()
{
    LocationCache cache{cacheFilePath()};
    QVERIFY(cache.saveConsent(LocationConsent::Denied));

    SystemLocation location{cacheFilePath()};
    QCOMPARE(location.accessState(), LocationAccess::Denied);
    QVERIFY(location.isDenied());

    // 契约 §8 第 3 条：拒绝之后不再弹窗，直接失败
    QSignalSpy failedSpy(&location, &SystemLocation::locationFailed);
    location.requestLocation();
    QTRY_COMPARE_WITH_TIMEOUT(failedSpy.count(), 1, 2000);
    QCOMPARE(failedSpy.at(0).at(0).value<LocationAccess>(), LocationAccess::Denied);
    QVERIFY(!failedSpy.at(0).at(1).toString().isEmpty());
    QVERIFY(!location.isBusy());
    // 失败不得把已记录的 denied 冲成 Unknown（否则下次又会申请一次）
    QCOMPARE(location.accessState(), LocationAccess::Denied);
}

void SystemLocationTest::grantedMemory_loadedAsAllowed()
{
    LocationCache cache{cacheFilePath()};
    QVERIFY(cache.saveConsent(LocationConsent::Allowed));

    SystemLocation location{cacheFilePath()};
    QCOMPARE(location.accessState(), LocationAccess::Allowed);
    QVERIFY(!location.isDenied());
}

void SystemLocationTest::transientFailure_keepsRecordedConsent()
{
    // 已记录 granted：本轮走的是 GetGeopositionAsync，**不会**调用 RequestAccessAsync，
    // 因此不会弹系统对话框（未打包桌面程序本来也没有系统弹窗）。
    LocationCache cache{cacheFilePath()};
    QVERIFY(cache.saveConsent(LocationConsent::Allowed));

    SystemLocation location{cacheFilePath()};
    QCOMPARE(location.accessState(), LocationAccess::Allowed);

    // 1 毫秒超时：这一轮要么报失败要么（极少见地）拿到坐标，但都不能改写已记录的许可。
    location.setTimeoutMs(1);
    QSignalSpy accessSpy(&location, &SystemLocation::accessChanged);
    QSignalSpy resolvedSpy(&location, &SystemLocation::locationResolved);
    QSignalSpy failedSpy(&location, &SystemLocation::locationFailed);
    location.requestLocation();

    // 本机可能根本没有定位服务（虚拟机、关了定位功能的桌面）：那属于环境问题，跳过而不是
    // 失败。这里只等信号，不依赖任何具体结果。
    QElapsedTimer timer;
    timer.start();
    while (resolvedSpy.isEmpty() && failedSpy.isEmpty() && timer.elapsed() < 5000)
    {
        QTest::qWait(20);
    }
    if (resolvedSpy.isEmpty() && failedSpy.isEmpty())
    {
        QSKIP("本机没有可用的系统定位服务，跳过瞬时失败用例");
    }

    QCOMPARE(location.accessState(), LocationAccess::Allowed);
    QVERIFY(!location.isDenied());
    // 一次请求最多一个结果信号：再等一个窗口，确认没有第二个
    const qsizetype resultCount = resolvedSpy.count() + failedSpy.count();
    QTest::qWait(200);
    QCOMPARE(resolvedSpy.count() + failedSpy.count(), resultCount);
    QCOMPARE(accessSpy.count(), 0);
    location.cancel();
}

void SystemLocationTest::forgetConsent_clearsDeniedMemory()
{
    {
        LocationCache cache{cacheFilePath()};
        QVERIFY(cache.saveConsent(LocationConsent::Denied));
    }

    SystemLocation location{cacheFilePath()};
    QVERIFY(location.isDenied());
    location.forgetConsent();
    QCOMPARE(location.accessState(), LocationAccess::Unknown);
    QVERIFY(!location.isDenied());

    LocationConsent stored = LocationConsent::Allowed;
    QVERIFY(!LocationCache(cacheFilePath()).loadConsent(&stored));
    QCOMPARE(stored, LocationConsent::Unknown);
}

void SystemLocationTest::cancelWithoutRequest_isNoop()
{
    SystemLocation location{cacheFilePath()};
    location.cancel();
    QVERIFY(!location.isBusy());
    QCOMPARE(location.accessState(), LocationAccess::Unknown);
}

void SystemLocationTest::timeoutMs_hasDefaultAndLowerBound()
{
    SystemLocation location{cacheFilePath()};
    QCOMPARE(location.timeoutMs(), my_dock::win::kDefaultSystemLocationTimeoutMs);

    location.setTimeoutMs(2500);
    QCOMPARE(location.timeoutMs(), 2500);

    location.setTimeoutMs(0);
    QCOMPARE(location.timeoutMs(), 1);

    location.setTimeoutMs(-100);
    QCOMPARE(location.timeoutMs(), 1);
}

void SystemLocationTest::destructor_isSafe()
{
    {
        auto location = std::make_unique<SystemLocation>(cacheFilePath());
        QVERIFY(location != nullptr);
    }
    {
        LocationCache cache{cacheFilePath()};
        QVERIFY(cache.saveConsent(LocationConsent::Denied));
        auto location = std::make_unique<SystemLocation>(cacheFilePath());
        QVERIFY(location->isDenied());
    }
}

void SystemLocationTest::emptyCachePath_isTolerated()
{
    SystemLocation location{QString()};
    QCOMPARE(location.accessState(), LocationAccess::Unknown);
    QVERIFY(location.cacheFilePath().isEmpty());
    // 空路径下 forgetConsent() 只改内存状态，不落盘也不崩
    location.forgetConsent();
    QCOMPARE(location.accessState(), LocationAccess::Unknown);
    location.cancel();
    QVERIFY(!location.isBusy());
    // 注意：这里**不调用** requestLocation()——没有 `denied` 记忆时它会真的去申请系统定位权限。
}

QTEST_GUILESS_MAIN(SystemLocationTest)

#include "tst_systemlocation.moc"
