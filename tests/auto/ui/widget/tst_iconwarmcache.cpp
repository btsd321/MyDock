/**
 * @file   tst_iconwarmcache.cpp
 * @brief  共用图标预热缓存用例：键规则、上限、DPR 失效与负缓存。
 *
 * @details 缓存不依赖窗口，但 `win::IconLoader` 内部持有 QFileIconProvider，
 *          因此用 QTEST_MAIN 并在未开启 GUI 用例时跳过（与其它 GUI 用例一致）。
 */
#include <QtTest/QtTest>

#include "ui/common/IconWarmCache.hpp"
#include "win/shell/IconLoader.hpp"

/**
 * @brief 图标预热缓存用例。
 */
class IconWarmCacheTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 未开启 GUI 用例时跳过：需要 QGuiApplication 的 shell 图标提供者。
     */
    void initTestCase();

    /**
     * @brief 预热后能查到同一键的位图，且不同尺寸互不命中。
     */
    void warm_thenLookupHitsSameKey();

    /**
     * @brief 达到条目上限后 warm() 返回 false 且不再增长。
     */
    void entryLimit_isHardBound();

    /**
     * @brief 像素比变化时清空缓存并返回 true；同值返回 false。
     */
    void syncDevicePixelRatio_invalidatesOnChange();

    /**
     * @brief 解析失败写入空位图：contains 为 true 但 pixmap 为空。
     */
    void failedResolve_isNegativelyCached();

    /**
     * @brief dropFailedEntries 剔除失败项，让它们可以重试。
     */
    void dropFailedEntries_removesOnlyFailures();

    /**
     * @brief retainSizeRange() 只删区间外的尺寸，区间内的位图继续命中。
     */
    void retainSizeRange_keepsOverlappingSizes();
};

void IconWarmCacheTest::initTestCase()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
}

void IconWarmCacheTest::warm_thenLookupHitsSameKey()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);

    QVERIFY(cache.warm(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                       my_dock::core::ItemClass::App, 64, 1.0));
    QVERIFY(cache.contains(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                           my_dock::core::ItemClass::App, 64, 1.0));

    // 尺寸不同即换键：未预热过
    QVERIFY(!cache.contains(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                            my_dock::core::ItemClass::App, 72, 1.0));
    QCOMPARE(cache.size(), static_cast<qsizetype>(1));
}

void IconWarmCacheTest::entryLimit_isHardBound()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);
    cache.setEntryLimit(1);

    QVERIFY(cache.warm(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                       my_dock::core::ItemClass::App, 64, 1.0));
    QVERIFY(!cache.warm(QStringLiteral("C:/Windows/calc.exe"), QString(),
                        my_dock::core::ItemClass::App, 64, 1.0));
    QCOMPARE(cache.size(), static_cast<qsizetype>(1));
}

void IconWarmCacheTest::syncDevicePixelRatio_invalidatesOnChange()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);

    // 首次调用只记录基准，不算失效
    QVERIFY(!cache.syncDevicePixelRatio(1.0));
    QVERIFY(cache.warm(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                       my_dock::core::ItemClass::App, 64, 1.0));
    QCOMPARE(cache.size(), static_cast<qsizetype>(1));

    QVERIFY(!cache.syncDevicePixelRatio(1.0));
    QCOMPARE(cache.size(), static_cast<qsizetype>(1));

    QVERIFY(cache.syncDevicePixelRatio(1.5));
    QCOMPARE(cache.size(), static_cast<qsizetype>(0));
}

void IconWarmCacheTest::failedResolve_isNegativelyCached()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);

    // 尺寸非法时 IconLoader 直接返回空位图，正好模拟解析失败
    QVERIFY(cache.warm(QString(), QString(), my_dock::core::ItemClass::App, 0, 1.0));
    QVERIFY(cache.contains(QString(), QString(), my_dock::core::ItemClass::App, 0, 1.0));
    QVERIFY(cache.pixmap(QString(), QString(), my_dock::core::ItemClass::App, 0, 1.0).isNull());
}

void IconWarmCacheTest::dropFailedEntries_removesOnlyFailures()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);

    QVERIFY(cache.warm(QString(), QString(), my_dock::core::ItemClass::App, 0, 1.0));
    QVERIFY(cache.warm(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                       my_dock::core::ItemClass::App, 64, 1.0));
    QCOMPARE(cache.size(), static_cast<qsizetype>(2));

    QCOMPARE(cache.dropFailedEntries(), static_cast<qsizetype>(1));
    QCOMPARE(cache.size(), static_cast<qsizetype>(1));
    QVERIFY(cache.contains(QStringLiteral("C:/Windows/notepad.exe"), QString(),
                           my_dock::core::ItemClass::App, 64, 1.0));
}

void IconWarmCacheTest::retainSizeRange_keepsOverlappingSizes()
{
    my_dock::win::IconLoader loader;
    my_dock::ui::IconWarmCache cache(loader);
    const QString target = QStringLiteral("C:/Windows/notepad.exe");
    QVERIFY(cache.warm(target, QString(), my_dock::core::ItemClass::App, 48, 1.0));
    QVERIFY(cache.warm(target, QString(), my_dock::core::ItemClass::App, 60, 1.0));
    QVERIFY(cache.warm(target, QString(), my_dock::core::ItemClass::App, 72, 1.0));

    // 新区间 [60,72]：48 被裁掉，60 / 72 保留
    QCOMPARE(cache.retainSizeRange(60, 72), qsizetype(1));
    QVERIFY(!cache.contains(target, QString(), my_dock::core::ItemClass::App, 48, 1.0));
    QVERIFY(cache.contains(target, QString(), my_dock::core::ItemClass::App, 60, 1.0));
    QVERIFY(cache.contains(target, QString(), my_dock::core::ItemClass::App, 72, 1.0));
    QCOMPARE(cache.size(), qsizetype(2));

    // 区间写反时不删任何条目
    QCOMPARE(cache.retainSizeRange(72, 60), qsizetype(0));
    QCOMPARE(cache.size(), qsizetype(2));
}

QTEST_MAIN(IconWarmCacheTest)

#include "tst_iconwarmcache.moc"
