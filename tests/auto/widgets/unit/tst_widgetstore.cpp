/**
 * @file   tst_widgetstore.cpp
 * @brief  宿主侧数据与生命周期实现的单元测试：`WidgetStore`、`WidgetDataStorage`、
 *         `WidgetContextImpl` 与 `WidgetFactory`。
 *
 * @details
 * 覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §4、§5、§10.4 的读写与兜底规则：
 * - `widgets.json` 往返、缺字段补默认、越界截断、坏文件容错、未知 type 丢弃；
 * - 屏幕断开后的位置拉回（用注入的 `WidgetScreen`，不依赖 GUI 会话）；
 * - `widget-data/<id>.json` 的 1 秒防抖、超限拒绝、删除实例时一并删除；
 * - 崩溃隔离标记：残留的「正在加载」标记让实例 `quarantined = true` 并被清除；
 * - `WidgetContextImpl`：宿主托管的定时器与存储回收、皮肤 / 设置通知、网络声明；
 * - `WidgetFactory`：注册规则与未注册类型的分派结果。
 *
 * @note 全部路径走 `QTemporaryDir` 注入，不碰 `%LOCALAPPDATA%` 下的真实配置；
 *       用例不创建任何 QWidget，因此用 `QTEST_GUILESS_MAIN` 即可，不需要真实桌面。
 */

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"

using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetCreateFn;
using my_dock::widgets::WidgetDataStorage;
using my_dock::widgets::WidgetDescriptor;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetInstance;
using my_dock::widgets::WidgetRegistrar;
using my_dock::widgets::WidgetScreen;
using my_dock::widgets::WidgetStore;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;

namespace
{
/// 测试用主屏名（对应 `QScreen::name()` 的形态）。
QString primaryScreenName()
{
    return QStringLiteral("\\\\.\\DISPLAY1");
}

/// 测试用已断开的屏幕名。
QString removedScreenName()
{
    return QStringLiteral("\\\\.\\DISPLAY2");
}

/// 测试用主屏可用区：1920×1080，左上角在原点。
QRect primaryScreenRect()
{
    return QRect(0, 0, 1920, 1080);
}

/**
 * @brief 造一份只含主屏的屏幕列表。
 * @return 单元素列表，第一项即主屏。
 */
QList<WidgetScreen> primaryOnlyScreens()
{
    return QList<WidgetScreen>{WidgetScreen{primaryScreenName(), primaryScreenRect()}};
}

/**
 * @brief 直接写一段原始字节到文件（用来造坏文件与手写 JSON）。
 * @param path 目标路径。
 * @param payload 内容。
 * @return 写入成功返回 true。
 */
bool writeRawFile(const QString& path, const QByteArray& payload)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }
    return file.write(payload) == payload.size();
}

/**
 * @brief 读一个文件的原始字节（用来断言「原文件没被覆盖」）。
 * @param path 目标路径。
 * @return 文件内容；打不开时返回空。
 */
QByteArray readRawFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    return file.readAll();
}

/**
 * @brief 造一条可用的实例记录。
 * @param id 实例 id。
 * @param type 内置类型。
 * @return 位置在 (100, 200)、缩放 100 的实例。
 */
WidgetInstance makeInstance(const QString& id, WidgetType type)
{
    WidgetInstance instance;
    instance.id = id;
    instance.type = type;
    instance.screen = primaryScreenName();
    instance.pos = QPoint(100, 200);
    return instance;
}
}  // namespace

/**
 * @brief `WidgetStore` 测试夹具。
 */
class WidgetStoreTest : public QObject
{
    Q_OBJECT

private slots:
    /// 把 QStandardPaths 切到测试模式，避免默认路径分析污染真实配置
    void initTestCase();

    /// 文件不存在时按「没有实例」处理，不报错
    void load_missingFile_isEmptyList();

    /// 往返读写：字段全量保留，归一化不改变合法值
    void roundTrip_preservesFields();

    /// 缺字段补默认值（设置、缩放、可见性、位置）
    void missingFields_filledWithDefaults();

    /// 越界值截断到区间边界，而不是回落默认值
    void outOfRangeValues_clampedNotReset();

    /// 未知 type 与空 id 的实例被丢弃，其余照常加载
    void unknownTypeAndEmptyId_dropped();

    /// 坏 JSON 容错：load 返回 false 但不抛异常，随后 save 能覆盖回去
    void brokenJson_tolerated();

    /// 截断文件被拒绝，且原文件不被覆盖
    void load_truncatedFileRejected();

    /// 不认识的版本号被拒绝，原文件不被覆盖
    void load_unsupportedVersionRejected();

    /// instances 不是数组时被拒绝，原文件不被覆盖
    void load_instancesMustBeArray();

    /// 超过读取上限的 widgets.json 被拒绝（先判大小再读）
    void load_oversizeFileRejected();

    /// 屏幕断开时拉回主屏可见区，保证整窗可见
    void screenDisconnected_pulledBackToPrimary();

    /// 位置越界时夹进可见区（不换屏）
    void position_clampedFullyVisible();

    /// 手改出的极端坐标被夹到安全区间，不触发整数溢出
    void position_hugeValuesClamped();

    /// 数据文件写入有 1 秒防抖，之后自动落盘
    void storage_writeDebounced();

    /// 防抖窗口内 read() 返回内存里的最新值，而不是磁盘旧内容
    void storage_readReturnsPendingValue();

    /// flush() 立即落盘并取消防抖
    void storage_flushWritesImmediately();

    /// 超过 kWidgetStorageMaxBytes 的写入被拒绝，磁盘内容不变
    void storage_rejectsOversizeWrite();

    /// 磁盘上的超大 / 损坏数据文件被拒绝读取（先判大小再读）
    void storage_readsGuardOversizeFile();

    /// 删除实例时数据文件一并删除
    void removeInstance_deletesDataFile();

    /// 残留的「正在加载」标记让实例被隔离，并清除标记
    void crashMarker_quarantinesInstance();

    /// 新增实例时自动生成 id 并把位置拉进可见区
    void addInstance_assignsIdAndClampsPosition();

    /// 实例 id 在所有入口统一 trim，落盘后仍能对得上
    void instanceId_trimmedConsistently();

    /// setInstances() 与 load() 用同一套校验：空 id 丢弃、重复 id 只留第一条
    void setInstances_dropsBlankAndDuplicate();

    /// 数据文件名走白名单，路径分隔符与 Windows 保留名都被处理
    void dataFileName_sanitized();

    /// 生成的实例 id 不与已占用的 id 冲突
    void generateInstanceId_avoidsCollisions();

    /// 缩放档位对齐与尺寸折算
    void scalePercent_andSizeAreConsistent();

    /// 上下文：定时器由宿主托管，回调在事件循环里触发且可被 clearTimer 取消
    void context_timersAreHostedAndCancellable();

    /// 上下文：teardown() 回收定时器与存储，之后不再注册定时器
    void context_teardownReleasesTimersAndStorage();

    /// 上下文：teardown(flushStorage=false) 丢弃待写数据（实例被删除的路径）
    void context_teardownCanDiscardStorage();

    /// 上下文：未声明 requiresNetwork 或未注入 provider 时 network() 返回 nullptr
    void context_networkRequiresDeclaration();

    /// 上下文：设置 / 皮肤变化通知订阅者，内容相同时设置不重复通知
    void context_notifiesSettingsAndSkin();

    /// 工厂：重复注册被拒绝且保留先注册者，未注册类型 create() 返回 nullptr
    void factory_registrationRules();

    /// 工厂：types() 按枚举值排序，与静态注册顺序无关
    void factory_typesAreSorted();
};

void WidgetStoreTest::initTestCase()
{
    // 只影响 defaultFilePath() 这类静态入口；本用例的其它路径都由 QTemporaryDir 注入
    QStandardPaths::setTestModeEnabled(true);
}

void WidgetStoreTest::load_missingFile_isEmptyList()
{
    QTemporaryDir dir;
    QVERIFY2(dir.isValid(), "temporary directory should be valid");
    WidgetStore store(dir.path());

    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(store.instances().isEmpty());
    // 读不到文件不算错误，也不该凭空写出一个空文件
    QVERIFY(!QFileInfo::exists(store.filePath()));
}

void WidgetStoreTest::roundTrip_preservesFields()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    WidgetInstance instance = makeInstance(QStringLiteral("w-3f2a"), WidgetType::Spectrum);
    instance.scale = 125;
    instance.locked = true;
    instance.visible = false;
    instance.settings = QJsonObject{{QStringLiteral("bands"), 48}};
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

    WidgetStore reloaded(dir.path());
    reloaded.setScreens(primaryOnlyScreens());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.instances().size(), 1);
    QCOMPARE(reloaded.instances().at(0).toJson(), instance.toJson());

    // 再写一遍、再读一遍：往返两次结果一致（归一化幂等）
    QVERIFY2(reloaded.save(&error), qPrintable(error));
    WidgetStore again(dir.path());
    again.setScreens(primaryOnlyScreens());
    QVERIFY2(again.load(&error), qPrintable(error));
    QCOMPARE(again.instances().at(0).toJson(), instance.toJson());
}

void WidgetStoreTest::missingFields_filledWithDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // 只给 id 与 type，其余字段全部缺失
    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("instances"),
         QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("w-min")},
                                {QStringLiteral("type"), QStringLiteral("weather")}}}}};
    QVERIFY(writeRawFile(store.filePath(), QJsonDocument(root).toJson(QJsonDocument::Compact)));

    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QCOMPARE(store.instances().size(), 1);

    const WidgetInstance instance = store.instances().at(0);
    QCOMPARE(instance.id, QStringLiteral("w-min"));
    QCOMPARE(instance.type, WidgetType::Weather);
    QCOMPARE(instance.scale, 100);
    QVERIFY(!instance.locked);
    QVERIFY(instance.visible);
    QVERIFY(!instance.quarantined);
    QCOMPARE(instance.pos, QPoint(0, 0));
    // 缺设置时补该类型的默认设置（契约 §7 表格）
    QCOMPARE(instance.settings, my_dock::widgets::defaultWidgetSettings(WidgetType::Weather));
    // 没有注入屏幕时不做断屏判断：屏幕名与位置原样保留
    QVERIFY(instance.screen.isEmpty());
}

void WidgetStoreTest::outOfRangeValues_clampedNotReset()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // 六个实例分别覆盖：频谱频段、天气间隔、缩放档位（上 / 下 / 对齐）
    const QJsonArray instances{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-a")},
                    {QStringLiteral("type"), QStringLiteral("spectrum")},
                    {QStringLiteral("settings"), QJsonObject{{QStringLiteral("bands"), 999}}}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-b")},
                    {QStringLiteral("type"), QStringLiteral("spectrum")},
                    {QStringLiteral("settings"), QJsonObject{{QStringLiteral("bands"), 1}}}},
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("w-c")},
            {QStringLiteral("type"), QStringLiteral("weather")},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("refreshMinutes"), 5}}}},
        QJsonObject{
            {QStringLiteral("id"), QStringLiteral("w-d")},
            {QStringLiteral("type"), QStringLiteral("weather")},
            {QStringLiteral("settings"), QJsonObject{{QStringLiteral("refreshMinutes"), 999}}}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-e")},
                    {QStringLiteral("type"), QStringLiteral("clock")},
                    {QStringLiteral("scale"), 260}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-f")},
                    {QStringLiteral("type"), QStringLiteral("clock")},
                    {QStringLiteral("scale"), 10}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-g")},
                    {QStringLiteral("type"), QStringLiteral("clock")},
                    {QStringLiteral("scale"), 130}}};
    const QJsonObject root{{QStringLiteral("version"), 1},
                           {QStringLiteral("instances"), instances}};
    QVERIFY(writeRawFile(store.filePath(), QJsonDocument(root).toJson(QJsonDocument::Compact)));

    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QCOMPARE(store.instances().size(), 7);

    // 越界截断（不是回落默认值 32 / 30）
    QCOMPARE(store.instance(QStringLiteral("w-a")).settings.value(QStringLiteral("bands")).toInt(),
             my_dock::widgets::kMaxSpectrumBands);
    QCOMPARE(store.instance(QStringLiteral("w-b")).settings.value(QStringLiteral("bands")).toInt(),
             my_dock::widgets::kMinSpectrumBands);
    QCOMPARE(store.instance(QStringLiteral("w-c"))
                 .settings.value(QStringLiteral("refreshMinutes"))
                 .toInt(),
             my_dock::widgets::kMinWeatherRefreshMinutes);
    QCOMPARE(store.instance(QStringLiteral("w-d"))
                 .settings.value(QStringLiteral("refreshMinutes"))
                 .toInt(),
             my_dock::widgets::kMaxWeatherRefreshMinutes);

    // 缩放：越界夹到边界档位，合法区间内的非档位值对齐到最近档位
    QCOMPARE(store.instance(QStringLiteral("w-e")).scale, my_dock::widgets::kMaxWidgetScale);
    QCOMPARE(store.instance(QStringLiteral("w-f")).scale, my_dock::widgets::kMinWidgetScale);
    QCOMPARE(store.instance(QStringLiteral("w-g")).scale, 125);
}

void WidgetStoreTest::unknownTypeAndEmptyId_dropped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    const QJsonArray instances{
        // 第三方 type 不属于内置枚举（当前不加载第三方）
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-x")},
                    {QStringLiteral("type"), QStringLiteral("com.example.stocks")}},
        // 缺 id
        QJsonObject{{QStringLiteral("type"), QStringLiteral("clock")}},
        // id 为空串
        QJsonObject{{QStringLiteral("id"), QString()},
                    {QStringLiteral("type"), QStringLiteral("clock")}},
        // 重复 id
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-ok")},
                    {QStringLiteral("type"), QStringLiteral("clock")}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("w-ok")},
                    {QStringLiteral("type"), QStringLiteral("calendar")}},
        // 不是对象
        QJsonValue(42)};
    const QJsonObject root{{QStringLiteral("version"), 1},
                           {QStringLiteral("instances"), instances}};
    QVERIFY(writeRawFile(store.filePath(), QJsonDocument(root).toJson(QJsonDocument::Compact)));

    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QCOMPARE(store.instances().size(), 1);
    QCOMPARE(store.instances().at(0).id, QStringLiteral("w-ok"));
    // 重复 id 保留先出现的那条
    QCOMPARE(store.instances().at(0).type, WidgetType::Clock);
}

void WidgetStoreTest::brokenJson_tolerated()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    QVERIFY(writeRawFile(store.filePath(), QByteArrayLiteral("{ this is not json")));

    QString error;
    QVERIFY(!store.load(&error));
    QVERIFY(!error.isEmpty());
    QVERIFY(store.instances().isEmpty());

    // 坏文件不影响后续写入：save() 覆盖成合法内容后可以正常读回
    WidgetInstance instance = makeInstance(QStringLiteral("w-fix"), WidgetType::Clock);
    QString saveError;
    QVERIFY2(store.addInstance(&instance, &saveError), qPrintable(saveError));

    WidgetStore reloaded(dir.path());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.instances().size(), 1);
    QCOMPARE(reloaded.instances().at(0).id, QStringLiteral("w-fix"));
}

void WidgetStoreTest::load_truncatedFileRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // 写入到一半断电的文件：JSON 不完整
    const QByteArray truncated =
        QByteArrayLiteral("{\"version\":1,\"instances\":[{\"id\":\"w-1\",");
    QVERIFY(writeRawFile(store.filePath(), truncated));

    QString error;
    QVERIFY(!store.load(&error));
    QVERIFY(!error.isEmpty());
    QVERIFY(store.instances().isEmpty());
    // 结构出错时不能覆盖原文件：留给用户或人工修复
    QCOMPARE(readRawFile(store.filePath()), truncated);
}

void WidgetStoreTest::load_unsupportedVersionRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // 版本 999 表示更晚的格式：不认识就不要猜，也不要清空文件
    const QByteArray future = QByteArrayLiteral("{\"version\":999,\"instances\":[]}");
    QVERIFY(writeRawFile(store.filePath(), future));

    QString error;
    QVERIFY(!store.load(&error));
    QVERIFY(error.contains(QStringLiteral("版本")));
    QVERIFY(store.instances().isEmpty());
    QCOMPARE(readRawFile(store.filePath()), future);
}

void WidgetStoreTest::load_instancesMustBeArray()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // instances 写成对象（手改出错）时按结构不合法处理
    const QByteArray objectShape = QByteArrayLiteral("{\"version\":1,\"instances\":{}}");
    QVERIFY(writeRawFile(store.filePath(), objectShape));
    QString error;
    QVERIFY(!store.load(&error));
    QVERIFY(error.contains(QStringLiteral("instances")));
    QCOMPARE(readRawFile(store.filePath()), objectShape);

    // 顶层空对象同样缺版本与 instances
    QVERIFY(writeRawFile(store.filePath(), QByteArrayLiteral("{}")));
    QVERIFY(!store.load(&error));
    QVERIFY(!error.isEmpty());
}

void WidgetStoreTest::load_oversizeFileRejected()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());

    // 超过 kWidgetStoreFileMaxBytes：必须按大小拒绝，而不是先读进内存
    QByteArray payload(static_cast<qsizetype>(my_dock::widgets::kWidgetStoreFileMaxBytes) + 1024,
                       'x');
    QVERIFY(writeRawFile(store.filePath(), payload));

    QString error;
    QVERIFY(!store.load(&error));
    QVERIFY(!error.isEmpty());
    QVERIFY(store.instances().isEmpty());
    QCOMPARE(readRawFile(store.filePath()).size(), payload.size());
}

void WidgetStoreTest::screenDisconnected_pulledBackToPrimary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    // 记录在已断开的副屏上，位置也落在屏幕之外
    WidgetInstance instance = makeInstance(QStringLiteral("w-gone"), WidgetType::Clock);
    instance.screen = removedScreenName();
    instance.pos = QPoint(2500, 1400);
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

    // 落地后再读，确保归一化结果真的写进了文件
    WidgetStore reloaded(dir.path());
    reloaded.setScreens(primaryOnlyScreens());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.instances().size(), 1);

    const WidgetInstance pulled = reloaded.instances().at(0);
    QCOMPARE(pulled.screen, primaryScreenName());
    const QSize size = my_dock::widgets::widgetWindowSize(WidgetType::Clock, pulled.scale);
    QVERIFY2(primaryScreenRect().contains(QRect(pulled.pos, size)),
             "widget window must be fully visible on the primary screen after the screen is gone");
}

void WidgetStoreTest::position_clampedFullyVisible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    // 屏幕还在，但窗口右下角超出了可见区：只夹位置，不换屏
    WidgetInstance instance = makeInstance(QStringLiteral("w-edge"), WidgetType::Spectrum);
    instance.pos = QPoint(1900, 1000);
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

    QCOMPARE(instance.screen, primaryScreenName());
    const QSize size = my_dock::widgets::widgetWindowSize(WidgetType::Spectrum, instance.scale);
    QCOMPARE(instance.pos.x(), primaryScreenRect().right() - size.width() + 1);
    QCOMPARE(instance.pos.y(), primaryScreenRect().bottom() - size.height() + 1);
    QVERIFY(primaryScreenRect().contains(QRect(instance.pos, size)));
}

void WidgetStoreTest::position_hugeValuesClamped()
{
    // 没有屏幕信息：坐标夹到 ±kWidgetPositionLimit，后续居中计算不会溢出
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    const QByteArray payload = QByteArrayLiteral(
        "{\"version\":1,\"instances\":[{\"id\":\"w-huge\",\"type\":\"clock\","
        "\"pos\":{\"x\":2000000,\"y\":-2000000}}]}");
    QVERIFY(writeRawFile(store.filePath(), payload));

    QString error;
    QVERIFY2(store.load(&error), qPrintable(error));
    QCOMPARE(store.instances().size(), 1);
    const qint32 limit = my_dock::widgets::kWidgetPositionLimit;
    QCOMPARE(store.instance(QStringLiteral("w-huge")).pos, QPoint(limit, -limit));

    // 有屏幕信息：极端坐标最终被拉回可见区，不会因为溢出算出错误位置
    QTemporaryDir screenDir;
    QVERIFY(screenDir.isValid());
    WidgetStore screenStore(screenDir.path());
    screenStore.setScreens(primaryOnlyScreens());
    QVERIFY(writeRawFile(screenStore.filePath(), payload));
    QVERIFY2(screenStore.load(&error), qPrintable(error));
    const WidgetInstance pulled = screenStore.instance(QStringLiteral("w-huge"));
    const QSize size = my_dock::widgets::widgetWindowSize(WidgetType::Clock, pulled.scale);
    QVERIFY(primaryScreenRect().contains(QRect(pulled.pos, size)));
}

void WidgetStoreTest::storage_writeDebounced()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-1.json"));

    const QJsonObject payload{{QStringLiteral("items"), QJsonArray{QStringLiteral("买牛奶")}}};
    WidgetDataStorage storage(path);
    QVERIFY(storage.write(payload));
    QVERIFY(storage.hasPendingWrite());
    // 防抖窗口内不落盘
    QVERIFY(!QFileInfo::exists(path));

    // 1 秒防抖到期后自动写盘（超时留足余量，避免慢机器上抖动）
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(path), 5000);
    QVERIFY(!storage.hasPendingWrite());
    QCOMPARE(storage.read(), payload);
}

void WidgetStoreTest::storage_readReturnsPendingValue()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-1.json"));

    WidgetDataStorage storage(path);
    QVERIFY(storage.read().isEmpty());

    const QJsonObject first{{QStringLiteral("text"), QStringLiteral("第一条")}};
    QVERIFY(storage.write(first));
    // 防抖窗口内磁盘还没有文件，但 read() 必须返回刚写入的内容
    QCOMPARE(storage.read(), first);
    QVERIFY(!QFileInfo::exists(path));

    const QJsonObject second{{QStringLiteral("text"), QStringLiteral("第二条")}};
    QVERIFY(storage.write(second));
    QCOMPARE(storage.read(), second);

    // flush 之后磁盘与内存一致，read() 回落到磁盘
    QString error;
    QVERIFY2(storage.flush(&error), qPrintable(error));
    QVERIFY(QFileInfo::exists(path));
    QCOMPARE(storage.read(), second);
}

void WidgetStoreTest::storage_flushWritesImmediately()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-2.json"));

    WidgetDataStorage storage(path);
    // 父目录不存在也要能落盘：flush 负责按需创建
    const QJsonObject payload{{QStringLiteral("text"), QStringLiteral("便签内容")}};
    QVERIFY(storage.write(payload));

    QString error;
    QVERIFY2(storage.flush(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(QFileInfo::exists(path));
    QVERIFY(!storage.hasPendingWrite());
    QCOMPARE(storage.read(), payload);

    // 没有待写内容时 flush 是幂等的
    QVERIFY(storage.flush(&error));
}

void WidgetStoreTest::storage_rejectsOversizeWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-3.json"));

    WidgetDataStorage storage(path);
    // 先写一份合法内容并落盘，作为「旧内容不能被改写」的基线
    const QJsonObject baseline{{QStringLiteral("text"), QStringLiteral("旧内容")}};
    QVERIFY(storage.write(baseline));
    QString error;
    QVERIFY2(storage.flush(&error), qPrintable(error));

    // 600 KiB 的正文超过 512 KiB 上限：write() 必须返回 false 且不改磁盘
    const QString huge(my_dock::widgets::kWidgetStorageMaxBytes * 2, QLatin1Char('a'));
    QVERIFY(!storage.write(QJsonObject{{QStringLiteral("text"), huge}}));
    QVERIFY(storage.flush(&error));
    QCOMPARE(storage.read(), baseline);
}

void WidgetStoreTest::storage_readsGuardOversizeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-big.json"));
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));

    // 磁盘上放一个超过 kWidgetStorageMaxBytes 的文件：read() 必须按大小拒绝，不读进内存
    const QByteArray huge(static_cast<qsizetype>(my_dock::widgets::kWidgetStorageMaxBytes) + 1024,
                          'x');
    QVERIFY(writeRawFile(path, huge));
    WidgetDataStorage storage(path);
    QVERIFY(storage.read().isEmpty());

    // 损坏的 JSON 同样只返回空对象，不抛异常
    QVERIFY(writeRawFile(path, QByteArrayLiteral("{broken")));
    QVERIFY(storage.read().isEmpty());
}

void WidgetStoreTest::removeInstance_deletesDataFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    WidgetInstance instance = makeInstance(QStringLiteral("w-todo"), WidgetType::Todo);
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

    const QString dataPath = store.dataFilePath(instance.id);
    QVERIFY(!dataPath.isEmpty());
    {
        WidgetDataStorage storage(dataPath);
        QVERIFY(storage.write(QJsonObject{{QStringLiteral("items"), QJsonArray{}}}));
        QVERIFY2(storage.flush(&error), qPrintable(error));
    }
    QVERIFY(QFileInfo::exists(dataPath));

    QVERIFY2(store.removeInstance(instance.id, &error), qPrintable(error));
    QVERIFY(!store.contains(instance.id));
    QVERIFY2(!QFileInfo::exists(dataPath), "widget data file must be removed with the instance");

    // 删除不存在的实例是失败而不是崩溃
    QVERIFY(!store.removeInstance(instance.id, &error));
    QVERIFY(!error.isEmpty());
}

void WidgetStoreTest::crashMarker_quarantinesInstance()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QString error;
    {
        WidgetStore store(dir.path());
        store.setScreens(primaryOnlyScreens());
        WidgetInstance instance = makeInstance(QStringLiteral("w-crash"), WidgetType::Notes);
        QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

        // 宿主在创建实例窗口前写标记；这里故意不写 endInstanceLoad，模拟创建即崩溃
        QVERIFY2(store.beginInstanceLoad(instance.id, &error), qPrintable(error));
        QCOMPARE(store.pendingInstanceLoad(), instance.id);
        QVERIFY(QFileInfo::exists(store.hostStateFilePath()));
    }

    // 下一次启动：标记指向的实例被隔离，标记被清除
    WidgetStore restarted(dir.path());
    restarted.setScreens(primaryOnlyScreens());
    QVERIFY2(restarted.load(&error), qPrintable(error));
    QCOMPARE(restarted.instances().size(), 1);
    QVERIFY(restarted.instances().at(0).quarantined);
    QVERIFY(restarted.pendingInstanceLoad().isEmpty());
    QVERIFY(!QFileInfo::exists(restarted.hostStateFilePath()));

    // 隔离状态必须落盘：契约 §4 要求被隔离的实例保留在 widgets.json 里等用户处理
    WidgetStore again(dir.path());
    again.setScreens(primaryOnlyScreens());
    QVERIFY2(again.load(&error), qPrintable(error));
    QVERIFY(again.instances().at(0).quarantined);
}

void WidgetStoreTest::addInstance_assignsIdAndClampsPosition()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    WidgetInstance instance;
    instance.type = WidgetType::Calendar;
    instance.pos = QPoint(-500, -500);
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));

    QVERIFY(!instance.id.isEmpty());
    QCOMPARE(instance.screen, primaryScreenName());
    // 负坐标被夹进可见区左上角，整窗仍在屏幕内
    QCOMPARE(instance.pos, QPoint(0, 0));
    QVERIFY(store.contains(instance.id));

    // 重复 id 被拒绝，列表不变
    WidgetInstance duplicated = instance;
    QVERIFY(!store.addInstance(&duplicated, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(store.instances().size(), 1);
}

void WidgetStoreTest::instanceId_trimmedConsistently()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    // 带首尾空白的 id：addInstance 回填 trim 后的 id，落盘与内存一致
    WidgetInstance instance = makeInstance(QStringLiteral("  w-pad  "), WidgetType::Clock);
    QString error;
    QVERIFY2(store.addInstance(&instance, &error), qPrintable(error));
    QCOMPARE(instance.id, QStringLiteral("w-pad"));
    QVERIFY(store.contains(QStringLiteral("w-pad")));

    WidgetStore reloaded(dir.path());
    reloaded.setScreens(primaryOnlyScreens());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.instances().size(), 1);
    QCOMPARE(reloaded.instances().at(0).id, QStringLiteral("w-pad"));

    // updateInstance 用带空白的 id 也能命中同一条记录
    WidgetInstance updated = instance;
    updated.id = QStringLiteral("  w-pad  ");
    updated.scale = 150;
    QVERIFY2(store.updateInstance(updated, &error), qPrintable(error));
    QCOMPARE(store.instance(QStringLiteral("w-pad")).scale, 150);

    // 全空白的 id 视为「未给 id」：自动生成一个
    WidgetInstance blank = makeInstance(QStringLiteral("   "), WidgetType::Calendar);
    QVERIFY2(store.addInstance(&blank, &error), qPrintable(error));
    QVERIFY(blank.id.startsWith(QLatin1Char('w')));
    QCOMPARE(store.instances().size(), 2);
}

void WidgetStoreTest::setInstances_dropsBlankAndDuplicate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    store.setScreens(primaryOnlyScreens());

    const QList<WidgetInstance> input{makeInstance(QStringLiteral("w-a"), WidgetType::Clock),
                                      makeInstance(QStringLiteral("   "), WidgetType::Calendar),
                                      makeInstance(QStringLiteral(" w-b "), WidgetType::Notes),
                                      makeInstance(QStringLiteral("w-a"), WidgetType::Battery)};
    store.setInstances(input);

    // 与 load() 同一套校验：空 id 丢弃、重复 id 只留第一条、id 去空白
    QCOMPARE(store.instances().size(), 2);
    QCOMPARE(store.instances().at(0).id, QStringLiteral("w-a"));
    QCOMPARE(store.instances().at(0).type, WidgetType::Clock);
    QCOMPARE(store.instances().at(1).id, QStringLiteral("w-b"));

    // 落盘后重新读：数量不缩水（这正是「批量设置后保存 → 下次启动」的场景）
    QString error;
    QVERIFY2(store.save(&error), qPrintable(error));
    WidgetStore reloaded(dir.path());
    reloaded.setScreens(primaryOnlyScreens());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.instances().size(), 2);
    QCOMPARE(reloaded.instances().at(1).id, QStringLiteral("w-b"));
}

void WidgetStoreTest::dataFileName_sanitized()
{
    // 白名单：正常 id 原样保留，首尾空白被 trim
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("w-3f2a")), QStringLiteral("w-3f2a.json"));
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("  w-1  ")), QStringLiteral("w-1.json"));

    // 路径分隔符与点号一律替换，杜绝目录穿越
    const QString traversal = WidgetStore::dataFileName(QStringLiteral("../../evil"));
    QVERIFY(!traversal.contains(QLatin1Char('/')));
    QVERIFY(!traversal.contains(QLatin1Char('\\')));
    QVERIFY(!traversal.contains(QStringLiteral("..")));
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("a/b")), QStringLiteral("a_b.json"));

    // Windows 保留设备名：即使带 .json 后缀也会指向设备，必须前置下划线
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("con")), QStringLiteral("_con.json"));
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("NUL")), QStringLiteral("_NUL.json"));
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("COM1")), QStringLiteral("_COM1.json"));
    QCOMPARE(WidgetStore::dataFileName(QStringLiteral("lpt9")), QStringLiteral("_lpt9.json"));

    // 空 id 不给文件名；过长 id 截断到 64 字符主干
    QVERIFY(WidgetStore::dataFileName(QString()).isEmpty());
    QCOMPARE(WidgetStore::dataFileName(QString(200, QLatin1Char('a'))).size(),
             static_cast<qsizetype>(64 + 5));

    // 经由 dataFilePath 也不会逃出数据目录
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    WidgetStore store(dir.path());
    const QString path = store.dataFilePath(QStringLiteral("../../evil"));
    QVERIFY(!path.isEmpty());
    QVERIFY(path.startsWith(store.dataDirectory()));
    QVERIFY(!path.contains(QStringLiteral("..")));
}

void WidgetStoreTest::generateInstanceId_avoidsCollisions()
{
    QStringList existing{QStringLiteral("w-0000")};
    const QRegularExpression pattern(QStringLiteral("^w-[0-9a-f]{4}$"));
    for (qint32 attempt = 0; attempt < 32; ++attempt)
    {
        const QString id = WidgetStore::generateInstanceId(existing);
        QVERIFY2(pattern.match(id).hasMatch(), qPrintable(id));
        QVERIFY(!existing.contains(id));
        existing.append(id);
    }

    // 已占用的 id 列表里塞满 4 位十六进制时仍能给出不冲突的 id
    QStringList crowded;
    for (qint32 value = 0; value < 0x10000; ++value)
    {
        crowded.append(
            QStringLiteral("w-%1").arg(static_cast<quint32>(value), 4, 16, QLatin1Char('0')));
    }
    const QString fallback = WidgetStore::generateInstanceId(crowded);
    QVERIFY(!fallback.isEmpty());
    QVERIFY(!crowded.contains(fallback));
}

void WidgetStoreTest::scalePercent_andSizeAreConsistent()
{
    using my_dock::widgets::normalizedScalePercent;
    using my_dock::widgets::scaledWidgetSize;

    // 越界夹到边界档位
    QCOMPARE(normalizedScalePercent(-100), my_dock::widgets::kMinWidgetScale);
    QCOMPARE(normalizedScalePercent(0), my_dock::widgets::kMinWidgetScale);
    QCOMPARE(normalizedScalePercent(9999), my_dock::widgets::kMaxWidgetScale);

    // 区间内对齐到最近档位（50/75/100/…/200）
    QCOMPARE(normalizedScalePercent(50), 50);
    QCOMPARE(normalizedScalePercent(62), 50);
    QCOMPARE(normalizedScalePercent(63), 75);
    QCOMPARE(normalizedScalePercent(100), 100);
    QCOMPARE(normalizedScalePercent(130), 125);
    QCOMPARE(normalizedScalePercent(138), 150);
    QCOMPARE(normalizedScalePercent(200), 200);

    // 尺寸折算：四舍五入，且与默认尺寸成比例
    const QSize clockSize = my_dock::widgets::widgetTypeDefaultSize(WidgetType::Clock);
    QCOMPARE(scaledWidgetSize(clockSize, 100), clockSize);
    QCOMPARE(scaledWidgetSize(clockSize, 150), QSize(330, 144));
    QCOMPARE(scaledWidgetSize(clockSize, 125), QSize(275, 120));
    QCOMPARE(scaledWidgetSize(clockSize, 50), QSize(110, 48));
    QVERIFY(scaledWidgetSize(QSize(), 100).isEmpty());
}

void WidgetStoreTest::context_timersAreHostedAndCancellable()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-timer");
    options.type = WidgetType::Clock;
    options.dataFilePath =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-timer.json"));
    WidgetContextImpl context(options);

    // 参数非法时返回 0：0 永远表示无效句柄
    QCOMPARE(context.setInterval(0,
                                 []()
                                 {
                                 }),
             WidgetTimerId(0));
    QCOMPARE(context.setInterval(-5,
                                 []()
                                 {
                                 }),
             WidgetTimerId(0));
    QCOMPARE(context.setInterval(100, std::function<void()>()), WidgetTimerId(0));

    qint32 ticks = 0;
    const WidgetTimerId handle = context.setInterval(20,
                                                     [&ticks]()
                                                     {
                                                         ticks += 1;
                                                     });
    QVERIFY(handle > 0);
    QCOMPARE(context.activeTimerCount(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(ticks >= 2, 5000);

    // 一次性定时器到期后自动从托管表里回收
    qint32 fired = 0;
    const WidgetTimerId onceHandle = context.setTimeout(10,
                                                        [&fired]()
                                                        {
                                                            fired += 1;
                                                        });
    QVERIFY(onceHandle > 0);
    QCOMPARE(context.activeTimerCount(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(fired == 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(context.activeTimerCount(), 1, 5000);

    // clearTimer 之后回调不再触发，重复清理与无效句柄都是无操作
    context.clearTimer(handle);
    QCOMPARE(context.activeTimerCount(), 0);
    const qint32 ticksAfterClear = ticks;
    QTest::qWait(80);
    QCOMPARE(ticks, ticksAfterClear);
    context.clearTimer(handle);
    context.clearTimer(0);

    QString error;
    QVERIFY2(context.teardown(&error), qPrintable(error));
}

void WidgetStoreTest::context_teardownReleasesTimersAndStorage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dataPath =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-life.json"));

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-life");
    options.type = WidgetType::Notes;
    options.dataFilePath = dataPath;
    WidgetContextImpl context(options);

    QVERIFY(context.storage() != nullptr);
    QVERIFY(
        context.storage()->write(QJsonObject{{QStringLiteral("text"), QStringLiteral("正文")}}));
    qint32 ticks = 0;
    QVERIFY(context.setInterval(10,
                                [&ticks]()
                                {
                                    ticks += 1;
                                }) > 0);

    // 卸载：存储先 flush 再释放，定时器全部停止
    QString error;
    QVERIFY2(context.teardown(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(context.isTornDown());
    QCOMPARE(context.activeTimerCount(), 0);
    QVERIFY(context.storage() == nullptr);
    QVERIFY2(QFileInfo::exists(dataPath), "teardown must flush the pending widget data");

    const qint32 ticksAfterTeardown = ticks;
    QTest::qWait(50);
    QCOMPARE(ticks, ticksAfterTeardown);
    // 卸载后不再注册新定时器，重复 teardown 是幂等的
    QCOMPARE(context.setInterval(10,
                                 []()
                                 {
                                 }),
             WidgetTimerId(0));
    QVERIFY(context.teardown(&error));
}

void WidgetStoreTest::context_teardownCanDiscardStorage()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dataPath =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("widget-data/w-removed.json"));

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-removed");
    options.type = WidgetType::Todo;
    options.dataFilePath = dataPath;
    WidgetContextImpl context(options);

    QVERIFY(context.storage() != nullptr);
    QVERIFY(context.storage()->write(QJsonObject{{QStringLiteral("items"), QJsonArray{}}}));

    // 实例被 widget.remove 删除的路径：丢弃待写数据，数据文件交给 store 删
    QString error;
    QVERIFY2(context.teardown(&error, false), qPrintable(error));
    QVERIFY(error.isEmpty());
    QVERIFY(context.isTornDown());
    QVERIFY(context.storage() == nullptr);
    QVERIFY2(!QFileInfo::exists(dataPath), "discarded storage must not create the data file");
}

void WidgetStoreTest::context_networkRequiresDeclaration()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    qint32 providerCalls = 0;
    const auto provider = [&providerCalls]() -> QNetworkAccessManager*
    {
        providerCalls += 1;
        return nullptr;
    };

    // 未声明 requiresNetwork：即使注入了 provider 也不该被调用
    WidgetContextImpl::Options declaredOff;
    declaredOff.instanceId = QStringLiteral("w-net-off");
    declaredOff.type = WidgetType::Clock;
    declaredOff.requiresNetwork = false;
    declaredOff.networkProvider = provider;
    WidgetContextImpl offline(declaredOff);
    QVERIFY(offline.network() == nullptr);
    QCOMPARE(providerCalls, 0);

    // 声明了 requiresNetwork 才会去取网络管理器（这里 provider 故意返回 nullptr）
    WidgetContextImpl::Options declaredOn = declaredOff;
    declaredOn.requiresNetwork = true;
    WidgetContextImpl online(declaredOn);
    QVERIFY(online.network() == nullptr);
    QCOMPARE(providerCalls, 1);

    // 声明了但没有 provider：返回 nullptr，不崩溃
    WidgetContextImpl::Options noProvider = declaredOn;
    noProvider.networkProvider = nullptr;
    WidgetContextImpl withoutProvider(noProvider);
    QVERIFY(withoutProvider.network() == nullptr);

    // teardown 之后不再放行网络：宿主可能已经销毁 provider 指向的管理器
    QString error;
    QVERIFY2(online.teardown(&error), qPrintable(error));
    QVERIFY(online.network() == nullptr);
    QCOMPARE(providerCalls, 1);
}

void WidgetStoreTest::context_notifiesSettingsAndSkin()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-notify");
    options.type = WidgetType::Clock;
    options.settings = my_dock::widgets::defaultWidgetSettings(WidgetType::Clock);
    WidgetContextImpl context(options);

    qint32 settingsCalls = 0;
    QJsonObject lastSettings;
    context.setSettingsChangedHandler(
        [&settingsCalls, &lastSettings](const QJsonObject& settings)
        {
            settingsCalls += 1;
            lastSettings = settings;
        });
    qint32 skinCalls = 0;
    context.setSkinChangedHandler(
        [&skinCalls](const my_dock::render::SkinSpec&)
        {
            skinCalls += 1;
        });

    const QJsonObject updated{{QStringLiteral("showSeconds"), true}};
    context.setSettings(updated);
    QCOMPARE(settingsCalls, 1);
    QCOMPARE(lastSettings, updated);
    QCOMPARE(context.settings(), updated);
    // 内容完全相同时不重复通知，避免把小部件拽进无谓刷新
    context.setSettings(updated);
    QCOMPARE(settingsCalls, 1);

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    context.setSkin(skin);
    QCOMPARE(skinCalls, 1);
    context.notifySkinChanged();
    QCOMPARE(skinCalls, 2);

    // 传空函数对象取消订阅
    context.setSettingsChangedHandler(nullptr);
    context.setSettings(QJsonObject{{QStringLiteral("showDate"), false}});
    QCOMPARE(settingsCalls, 1);
}

void WidgetStoreTest::factory_registrationRules()
{
    WidgetFactory& factory = WidgetFactory::instance();

    // 创建函数返回 nullptr 用来模拟「构造失败」：注册表只负责登记与分派
    const WidgetCreateFn nullCreator = [](my_dock::widgets::WidgetContext*)
    {
        return static_cast<my_dock::widgets::WidgetWindow*>(nullptr);
    };

    WidgetDescriptor descriptor;
    descriptor.type = WidgetType::Spectrum;
    descriptor.requiresNetwork = false;
    // 不给尺寸：注册表应补成契约里的默认尺寸
    QVERIFY(factory.registerBuiltin(descriptor, nullCreator));
    QVERIFY(factory.contains(WidgetType::Spectrum));
    QCOMPARE(factory.descriptor(WidgetType::Spectrum).defaultSize,
             my_dock::widgets::widgetTypeDefaultSize(WidgetType::Spectrum));

    // 重复注册被拒绝，保留先注册者
    WidgetDescriptor duplicate = descriptor;
    duplicate.requiresNetwork = true;
    duplicate.defaultSize = QSize(1, 1);
    QVERIFY(!factory.registerBuiltin(duplicate, nullCreator));
    QVERIFY(!factory.descriptor(WidgetType::Spectrum).requiresNetwork);
    QCOMPARE(factory.descriptor(WidgetType::Spectrum).defaultSize,
             my_dock::widgets::widgetTypeDefaultSize(WidgetType::Spectrum));

    // 没有创建函数的注册被拒绝，不占住类型
    QVERIFY(!factory.registerBuiltin(WidgetDescriptor{WidgetType::Calendar, false, QSize()},
                                     WidgetCreateFn()));
    QVERIFY(!factory.contains(WidgetType::Calendar));

    // 未注册类型：descriptor 只带 type 与默认尺寸，create 返回 nullptr
    QVERIFY(!factory.contains(WidgetType::Battery));
    QCOMPARE(factory.descriptor(WidgetType::Battery).type, WidgetType::Battery);
    QCOMPARE(factory.descriptor(WidgetType::Battery).defaultSize,
             my_dock::widgets::widgetTypeDefaultSize(WidgetType::Battery));
    QVERIFY(factory.create(WidgetType::Battery, nullptr) == nullptr);
    // 已注册但创建函数返回空：create 返回 nullptr 而不是崩溃
    QVERIFY(factory.create(WidgetType::Spectrum, nullptr) == nullptr);

    // 静态注册器构造即注册
    {
        const WidgetRegistrar registrar(WidgetDescriptor{WidgetType::Notes, false, QSize()},
                                        nullCreator);
        QVERIFY(factory.contains(WidgetType::Notes));
    }
    // 注册顺序被保留（types() 里 Spectrum 在 Notes 之前）
    const QList<WidgetType> types = factory.types();
    QVERIFY(types.indexOf(WidgetType::Spectrum) >= 0);
    QVERIFY(types.indexOf(WidgetType::Notes) > types.indexOf(WidgetType::Spectrum));
}

void WidgetStoreTest::factory_typesAreSorted()
{
    WidgetFactory& factory = WidgetFactory::instance();
    // 上一个用例已注册 Spectrum(3) 与 Notes(6)；再注册一个枚举值居中的 Battery(4)
    const WidgetCreateFn nullCreator = [](my_dock::widgets::WidgetContext*)
    {
        return static_cast<my_dock::widgets::WidgetWindow*>(nullptr);
    };
    QVERIFY(factory.registerBuiltin(WidgetDescriptor{WidgetType::Battery, false, QSize()},
                                    nullCreator));

    // types() 按枚举值升序：宿主菜单顺序不受静态注册顺序影响
    const QList<WidgetType> types = factory.types();
    QCOMPARE(types.size(), 3);
    QCOMPARE(types.at(0), WidgetType::Spectrum);
    QCOMPARE(types.at(1), WidgetType::Battery);
    QCOMPARE(types.at(2), WidgetType::Notes);
    for (qsizetype index = 1; index < types.size(); ++index)
    {
        QVERIFY(static_cast<qint32>(types.at(index - 1)) < static_cast<qint32>(types.at(index)));
    }
}

QTEST_GUILESS_MAIN(WidgetStoreTest)
#include "tst_widgetstore.moc"
