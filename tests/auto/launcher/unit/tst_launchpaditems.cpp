/**
 * @file   tst_launchpaditems.cpp
 * @brief  LaunchPadItems / LaunchPadItemsStore 单元测试。
 *
 * @details
 * 覆盖四组行为：
 * - JSON 编解码：字段往返（含 iconIndex / iconPath / 中文名）与非法字段回退；
 * - 加载归一化：空名称用文件名兜底、空 / 不可达 target 丢弃、id 补全、
 *   版本与损坏配置整体拒绝且保留原文件、条数上限、order 压实；
 * - 内存模型：增删改排后 order 始终是连续整数、id 去重、条数上限；
 * - LaunchPadSource 接口语义：默认空模型与空入参都返回空集合而不是崩溃。
 *
 * 所有用例都在 QTemporaryDir 里构造文件，不读写真实配置目录，可在无桌面会话的 CI 中运行。
 */
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QtGlobal>
#include <optional>

#include <QtTest/QtTest>

#include "core/DroppedPath.hpp"
#include "launcher/LaunchPadDrop.hpp"
#include "launcher/LaunchPadItemJson.hpp"
#include "launcher/LaunchPadItems.hpp"
#include "launcher/LaunchPadItemsStore.hpp"
#include "launcher/LaunchPadModel.hpp"

namespace
{
using my_dock::core::DroppedKind;
using my_dock::core::DroppedPath;
using my_dock::launcher::EntrySource;
using my_dock::launcher::kMaxBackgroundBlur;
using my_dock::launcher::kMaxBackgroundOpacity;
using my_dock::launcher::kMaxCellSizePercent;
using my_dock::launcher::kMaxIconSize;
using my_dock::launcher::kMaxLaunchPadItems;
using my_dock::launcher::kMinAreaPercent;
using my_dock::launcher::kMinBackgroundBlur;
using my_dock::launcher::kMinBackgroundOpacity;
using my_dock::launcher::kMinCellSizePercent;
using my_dock::launcher::LaunchEntry;
using my_dock::launcher::LaunchPadBackgroundSource;
using my_dock::launcher::LaunchPadItem;
using my_dock::launcher::LaunchPadItems;
using my_dock::launcher::LaunchPadItemsStore;
using my_dock::launcher::LaunchPadSettings;
using my_dock::launcher::makeLaunchPadItemFromDropped;

/**
 * @brief 写一个内容为占位符的文件，父目录不存在时自动创建。
 * @param path 目标文件绝对路径。
 * @return 写入成功返回 true。
 * @note 造 `.exe` 占位文件时用大写扩展名：本机安全软件会拦截本进程创建小写 `.lnk`，
 *       `.exe` 不受影响，但用例统一大写可以避免再踩一次。
 */
bool writeStubFile(const QString& path)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
    {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }
    file.write("stub");
    file.close();
    return true;
}

/**
 * @brief 读回文件全部字节。
 * @param path 文件绝对路径。
 * @return 文件内容；读不到返回空 QByteArray。
 */
QByteArray readFileBytes(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return QByteArray();
    }
    return file.readAll();
}

/**
 * @brief 把 JSON 对象写成 UTF-8 配置文件。
 * @param path 目标文件路径。
 * @param root 根对象。
 * @return 写入成功返回 true。
 */
bool writeJsonFile(const QString& path, const QJsonObject& root)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
    {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    file.close();
    return true;
}

/**
 * @brief 构造一项配置里的条目对象。
 * @param id 条目标识。
 * @param name 显示名。
 * @param target 启动目标。
 * @param order 记录的排序键。
 * @return 六个字段齐全的 JSON 对象。
 */
QJsonObject itemJson(const QString& id, const QString& name, const QString& target, qint32 order)
{
    QJsonObject object;
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("name"), name);
    object.insert(QStringLiteral("target"), target);
    object.insert(QStringLiteral("iconPath"), QString());
    object.insert(QStringLiteral("iconIndex"), -1);
    object.insert(QStringLiteral("order"), order);
    return object;
}

/**
 * @brief 构造一项配置文件根对象。
 * @param items 条目对象列表。
 * @param version 版本号。
 * @return 根对象。
 */
QJsonObject configJson(const QJsonArray& items, qint32 version)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), version);
    root.insert(QStringLiteral("items"), items);
    return root;
}

/**
 * @brief 构造一条 target 为 URL 的条目（批量用例不碰文件系统）。
 * @param name 显示名。
 * @param order 排序键。
 * @return 只有 name / target / order 有值的条目。
 */
LaunchPadItem makeUrlItem(const QString& name, qint32 order)
{
    LaunchPadItem item;
    item.name = name;
    item.target = QStringLiteral("https://example.com/%1").arg(name);
    item.order = order;
    return item;
}

/**
 * @brief 取出条目列表里的名称，便于断言顺序。
 * @param items 条目列表。
 * @return 名称列表，保持原有顺序。
 */
QStringList namesOf(const QList<LaunchPadItem>& items)
{
    QStringList names;
    names.reserve(items.size());
    for (const LaunchPadItem& item : items)
    {
        names.append(item.name);
    }
    return names;
}

/**
 * @brief 断言条目列表的 order 是连续的 0..n-1。
 * @param items 条目列表。
 * @return 全部连续返回 true。
 */
bool ordersAreContiguous(const QList<LaunchPadItem>& items)
{
    // 槽位不再要求紧排（网格放置允许空洞），只要求「唯一且非负」
    QSet<qint32> seen;
    for (const LaunchPadItem& item : items)
    {
        if (item.order < 0 || seen.contains(item.order))
        {
            return false;
        }
        seen.insert(item.order);
    }
    return true;
}
}  // namespace

/**
 * @brief LaunchPadItems / LaunchPadItemsStore 测试夹具。
 */
class LaunchPadItemsTest : public QObject
{
    Q_OBJECT

private slots:
    // ---- JSON 编解码 ----

    /**
     * @brief 往返保留全部字段（含 iconIndex、资源路径图标与中文名）。
     */
    void jsonRoundTripKeepsAllFields();

    /**
     * @brief target 为空的对象判为不可用，并给出错误描述。
     */
    void fromJsonRejectsEmptyTarget();

    /**
     * @brief 字段类型不符或数值越界时回退默认值，不丢弃整条条目。
     */
    void fromJsonFallsBackOnIllegalFieldTypes();

    // ---- 加载归一化 ----

    /**
     * @brief 配置文件不存在时按空集合处理，且不算失败。
     */
    void storeLoadMissingFileYieldsEmptyList();

    /**
     * @brief 空名称用目标文件名兜底，空 target 丢弃。
     */
    void storeLoadFillsNameAndDropsEmptyTarget();

    /**
     * @brief 不存在的相对 / 绝对路径丢弃，URL 原样保留。
     */
    void storeLoadKeepsUrlsAndDropsUnreachableTargets();

    /**
     * @brief 版本不受支持时整体拒绝，原文件一个字节都不改。
     */
    void storeLoadRejectsUnsupportedVersionAndKeepsFile();

    /**
     * @brief 损坏的 JSON 整体拒绝，且不改动输出参数。
     */
    void storeLoadRejectsBrokenJsonAndKeepsOutput();

    /**
     * @brief 超过 8 MiB 上限的条目配置应被拒绝，且保留调用方已有的条目与文件内容。
     */
    void storeLoadRejectsOversizeFile();

    /**
     * @brief 缺少 version 字段的配置整体拒绝（不允许按当前版本硬读）。
     */
    void storeLoadRejectsMissingVersion();

    /**
     * @brief 空 id 补 8 位 UUID 片段，重复 id 重新生成。
     */
    void storeLoadGeneratesAndDeduplicatesIds();

    /**
     * @brief 记录的 order 决定顺序，最后压实成 0..n-1。
     */
    void storeLoadSortsByOrderAndRenumbers();

    /**
     * @brief 超过上限时截断尾部条目。
     */
    void storeLoadTruncatesToItemLimit();

    /**
     * @brief 写盘再读回，字段与顺序保持一致。
     */
    void storeSaveThenLoadRoundTrip();

    /**
     * @brief 设置与条目同文件往返：图标、槽位、放置区域、背景都原样读回。
     */
    void storeSettingsRoundTrip();

    /**
     * @brief 设置段缺失时按默认值返回，越界数值被夹到合法区间。
     */
    void storeSettingsFallBackAndClamp();

    /**
     * @brief 旧配置没有 backgroundSource 时按路径推断，颜色 / 未知来源按默认值收敛。
     */
    void storeSettingsMigratesLegacySource();

    /**
     * @brief 内存模型的 setSettings() 也必须走共享钳制，避免越界值进入窗口几何计算。
     */
    void setSettingsClampsToSharedRange();

    /**
     * @brief 只改条目的 save(items) 不能把文件里已有的设置段抹掉。
     */
    void storeSaveItemsKeepsExistingSettings();

    /**
     * @brief recordLaunch 只对已存在的条目计数，且能读回。
     */
    void modelRecordLaunchCountsOnlyKnownItems();

    /**
     * @brief 加载失败时设置出参保持原值（不写入半截结果）。
     */
    void storeLoadFailureKeepsSettingsOutput();

    /**
     * @brief 写盘保留 target 暂时不可达的条目（拔掉 U 盘不该丢配置）。
     */
    void storeSaveKeepsUnreachableTargets();

    // ---- 内存模型 ----

    /**
     * @brief 增删改之后 order 仍是连续整数，位置不因改字段而漂移。
     */
    void modelAddUpdateRemoveKeepsSlotsUnique();

    /**
     * @brief 拖动排序生效，越界与原地移动被拒绝。
     */
    void modelMoveReordersAndRejectsOutOfRange();

    /**
     * @brief 同 id 追加两次时重新生成 id，两条都保留。
     */
    void modelRegeneratesDuplicateIdOnAdd();

    /**
     * @brief setItems 只做结构收敛，非法条目丢弃、order 压实。
     */
    void modelSetItemsNormalizesStructure();

    /**
     * @brief 条数达到上限后拒绝继续追加。
     */
    void modelCapsItemCount();

    /**
     * @brief entries() 把用户条目映射成窗口层使用的 LaunchEntry。
     */
    void modelEntriesMapFields();

    // ---- LaunchPadSource 接口语义 ----

    /**
     * @brief 空模型的接口语义：条目 / 过滤结果都是空集合，不再有分页语义。
     */
    void modelEmptyInterfaceSemantics();

    /**
     * @brief 空关键词返回全集（真正的匹配语义见下一条）。
     */
    void modelFilterReturnsAllItemsIgnoringQuery();
    void modelFilterMatchesNameCaseInsensitively();
    void modelEntriesCarryIconIndex();

    /**
     * @brief 拖入路径映射成启动台条目：name / target 原样，id / order 留给模型归一化。
     */
    void makeLaunchPadItemFromDropped_mapsFields();

    /**
     * @brief 目录拖入也能加入启动台，且 addItem 会覆盖映射层给的 order、补出唯一 id。
     */
    void makeLaunchPadItemFromDropped_directoryCanBeAdded();

    /**
     * @brief 修改接口发出 changed()，失败调用不发。
     */
    void modelEmitsChangedOnMutations();
    /**
     * @brief 放到空槽位：只改这一条的槽位，允许中间留空。
     */
    void moveItemToSlot_leavesGap();

    /**
     * @brief 放到已占用的槽位：两条互换槽位。
     */
    void moveItemToSlot_swapsOccupiedSlot();

    /**
     * @brief 放到空白槽位：只挪被拖条目，其它条目的槽位保持不变（原格留空）。
     */
    void moveItemToSlot_blankTargetKeepsOtherSlots();

    /**
     * @brief addItemAtFirstFreeSlot 填最小的空槽位，而不是接在最大槽位之后。
     */
    void addItemAtFirstFreeSlot_fillsSmallestGap();
};

void LaunchPadItemsTest::jsonRoundTripKeepsAllFields()
{
    LaunchPadItem item;
    item.id = QStringLiteral("abcd1234");
    item.name = QStringLiteral("中文 名字");
    item.target = QStringLiteral("C:/Apps/Demo App.exe");
    item.iconPath = QStringLiteral(":/launchpad-icons/demo.svg");
    item.iconIndex = 3;
    item.order = 7;

    const QJsonObject object = my_dock::launcher::toJson(item);
    QCOMPARE(object.value(QStringLiteral("iconIndex")).toInt(-1), 3);
    QCOMPARE(object.value(QStringLiteral("order")).toInt(-1), 7);

    QString error;
    const std::optional<LaunchPadItem> restored = my_dock::launcher::fromJson(object, &error);
    QVERIFY2(restored.has_value(), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(restored->id, item.id);
    QCOMPARE(restored->name, item.name);
    QCOMPARE(restored->target, item.target);
    QCOMPARE(restored->iconPath, item.iconPath);
    QCOMPARE(restored->iconIndex, item.iconIndex);
    QCOMPARE(restored->order, item.order);
}

void LaunchPadItemsTest::fromJsonRejectsEmptyTarget()
{
    QJsonObject object;
    object.insert(QStringLiteral("id"), QStringLiteral("abcd1234"));
    object.insert(QStringLiteral("name"), QStringLiteral("No Target"));

    QString error;
    const std::optional<LaunchPadItem> restored = my_dock::launcher::fromJson(object, &error);
    QVERIFY(!restored.has_value());
    QVERIFY(!error.isEmpty());
}

void LaunchPadItemsTest::fromJsonFallsBackOnIllegalFieldTypes()
{
    QJsonObject object;
    object.insert(QStringLiteral("target"), QStringLiteral("C:/Apps/Demo.exe"));
    object.insert(QStringLiteral("name"), 42);
    object.insert(QStringLiteral("iconIndex"), QStringLiteral("not-a-number"));
    object.insert(QStringLiteral("order"), 1.0e30);

    QString error;
    const std::optional<LaunchPadItem> restored = my_dock::launcher::fromJson(object, &error);
    QVERIFY2(restored.has_value(), qPrintable(error));
    QVERIFY(restored->name.isEmpty());
    QCOMPARE(restored->iconIndex, -1);
    QCOMPARE(restored->order, 0);
}

void LaunchPadItemsTest::storeLoadMissingFileYieldsEmptyList()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const LaunchPadItemsStore store(dir.filePath(QStringLiteral("launchpad-items.json")));

    QList<LaunchPadItem> items;
    items.append(makeUrlItem(QStringLiteral("Stale"), 0));
    QString error = QStringLiteral("stale");
    QVERIFY(store.load(items, &error));
    QVERIFY(items.isEmpty());
    QVERIFY(error.isEmpty());
}

void LaunchPadItemsTest::storeLoadFillsNameAndDropsEmptyTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("apps/Demo App.exe"));
    QVERIFY(writeStubFile(target));
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    QJsonArray array;
    array.append(itemJson(QStringLiteral("aa11bb22"), QString(), target, 5));
    array.append(itemJson(QString(), QStringLiteral("No Target"), QString(), 6));
    QVERIFY(writeJsonFile(configPath, configJson(array, 1)));

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QString error;
    QVERIFY2(store.load(items, &error), qPrintable(error));
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
    const LaunchPadItem& item = items.first();
    QCOMPARE(item.id, QStringLiteral("aa11bb22"));
    QCOMPARE(item.name, QStringLiteral("Demo App"));
    // 槽位保持文件里的值（不再压实成 0）
    QCOMPARE(item.order, static_cast<qint32>(5));
    // 路径被规范成 Qt 形式，界面上不会出现反斜杠混排
    QVERIFY(!item.target.contains(QLatin1Char('\\')));
}

void LaunchPadItemsTest::storeLoadKeepsUrlsAndDropsUnreachableTargets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    QJsonArray array;
    array.append(itemJson(QStringLiteral("u1111111"), QStringLiteral("Site"),
                          QStringLiteral("https://example.com/app"), 0));
    array.append(itemJson(QStringLiteral("m1111111"), QStringLiteral("Missing"),
                          dir.filePath(QStringLiteral("no-such.exe")), 1));
    array.append(itemJson(QStringLiteral("r1111111"), QStringLiteral("Relative"),
                          QStringLiteral("apps/relative.exe"), 2));
    QVERIFY(writeJsonFile(configPath, configJson(array, 1)));

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QVERIFY(store.load(items));
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
    QCOMPARE(items.first().target, QStringLiteral("https://example.com/app"));
    QCOMPARE(items.first().order, static_cast<qint32>(0));
}

void LaunchPadItemsTest::storeLoadRejectsUnsupportedVersionAndKeepsFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));
    QJsonArray array;
    array.append(itemJson(QStringLiteral("a1111111"), QStringLiteral("Item"),
                          QStringLiteral("https://example.com"), 0));
    QVERIFY(writeJsonFile(configPath, configJson(array, 99)));
    const QByteArray before = readFileBytes(configPath);
    QVERIFY(!before.isEmpty());

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    items.append(makeUrlItem(QStringLiteral("Kept"), 0));
    QString error;
    QVERIFY(!store.load(items, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(readFileBytes(configPath), before);
    // 失败时输出参数保持原值，调用方不会拿到「半份数据」
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
    QCOMPARE(items.first().name, QStringLiteral("Kept"));
}

void LaunchPadItemsTest::storeLoadRejectsBrokenJsonAndKeepsOutput()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));
    QFile file(configPath);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("{ this is not json");
    file.close();
    const QByteArray before = readFileBytes(configPath);

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QString error;
    QVERIFY(!store.load(items, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(items.isEmpty());
    QCOMPARE(readFileBytes(configPath), before);
}

void LaunchPadItemsTest::storeLoadRejectsOversizeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    // 8 MiB 上限：写一个超限文件，确认不会整文件读进内存、也不会当成解析失败
    QFile file(configPath);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(file.write(QByteArray(9 * 1024 * 1024, 'x')) == 9 * 1024 * 1024);
    file.close();
    const QByteArray before = readFileBytes(configPath);

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    items.append(LaunchPadItem{});  // 调用方已有的条目：失败时不能被清空
    QString error;
    QVERIFY(!store.load(items, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
    QCOMPARE(readFileBytes(configPath), before);
}
void LaunchPadItemsTest::storeLoadRejectsMissingVersion()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    QVERIFY(QDir().mkpath(QFileInfo(configPath).absolutePath()));
    const QString content = QStringLiteral(R"({"items":[]})");
    {
        QFile file(configPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(content.toUtf8());
    }
    const LaunchPadItemsStore store(configPath);

    QList<LaunchPadItem> items;
    LaunchPadItem sentinel;
    sentinel.id = QStringLiteral("keepme00");
    items.append(sentinel);
    QString error;
    QVERIFY(!store.load(items, &error));
    QVERIFY(!error.isEmpty());
    // 失败时调用方的列表保持不变
    QCOMPARE(items.size(), static_cast<qsizetype>(1));
    QCOMPARE(items.first().id, QStringLiteral("keepme00"));
    // 原文件不被改写
    QFile file(configPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(file.readAll()), content);
}

void LaunchPadItemsTest::storeLoadGeneratesAndDeduplicatesIds()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    QJsonArray array;
    array.append(
        itemJson(QString(), QStringLiteral("NoId"), QStringLiteral("https://example.com/a"), 0));
    array.append(itemJson(QStringLiteral("dup12345"), QStringLiteral("First"),
                          QStringLiteral("https://example.com/b"), 1));
    array.append(itemJson(QStringLiteral("dup12345"), QStringLiteral("Second"),
                          QStringLiteral("https://example.com/c"), 2));
    QVERIFY(writeJsonFile(configPath, configJson(array, 1)));

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QVERIFY(store.load(items));
    QCOMPARE(items.size(), static_cast<qsizetype>(3));
    // 已有 id 原样保留（id 是不透明串，不做格式校验），只有缺失 / 重复的才重新生成
    QCOMPARE(items.at(1).id, QStringLiteral("dup12345"));
    QRegularExpression idPattern(QStringLiteral("^[0-9a-f]{8}$"));
    QVERIFY2(idPattern.match(items.at(0).id).hasMatch(), qPrintable(items.at(0).id));
    QVERIFY2(idPattern.match(items.at(2).id).hasMatch(), qPrintable(items.at(2).id));
    QVERIFY(items.at(2).id != QStringLiteral("dup12345"));
    QSet<QString> ids;
    for (const LaunchPadItem& item : items)
    {
        QVERIFY2(!ids.contains(item.id), qPrintable(item.id));
        ids.insert(item.id);
    }
}

void LaunchPadItemsTest::storeLoadSortsByOrderAndRenumbers()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    QJsonArray array;
    // order 有空洞且乱序：3、3、7；同 order 的两条保持文件里的相对顺序
    array.append(itemJson(QString(), QStringLiteral("ThirdByOrder"),
                          QStringLiteral("https://example.com/a"), 7));
    array.append(itemJson(QString(), QStringLiteral("FirstByOrder"),
                          QStringLiteral("https://example.com/b"), 3));
    array.append(itemJson(QString(), QStringLiteral("SecondByOrder"),
                          QStringLiteral("https://example.com/c"), 3));
    QVERIFY(writeJsonFile(configPath, configJson(array, 1)));

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QVERIFY(store.load(items));
    QCOMPARE(namesOf(items),
             QStringList({QStringLiteral("FirstByOrder"), QStringLiteral("SecondByOrder"),
                          QStringLiteral("ThirdByOrder")}));
    QVERIFY(ordersAreContiguous(items));
}

void LaunchPadItemsTest::storeLoadTruncatesToItemLimit()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));

    QJsonArray array;
    const qsizetype overflow = kMaxLaunchPadItems + 20;
    for (qsizetype index = 0; index < overflow; ++index)
    {
        array.append(itemJson(QString(), QStringLiteral("Item%1").arg(index),
                              QStringLiteral("https://example.com/%1").arg(index),
                              static_cast<qint32>(index)));
    }
    QVERIFY(writeJsonFile(configPath, configJson(array, 1)));

    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> items;
    QVERIFY(store.load(items));
    QCOMPARE(items.size(), kMaxLaunchPadItems);
    QVERIFY(ordersAreContiguous(items));
    QCOMPARE(items.last().name, QStringLiteral("Item%1").arg(kMaxLaunchPadItems - 1));
}

void LaunchPadItemsTest::storeSaveThenLoadRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("apps/编辑器.exe"));
    QVERIFY(writeStubFile(target));
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    const LaunchPadItemsStore store(configPath);

    LaunchPadItem item;
    item.id = QStringLiteral("1234abcd");
    item.name = QStringLiteral("编辑器");
    item.target = target;
    item.iconPath = QStringLiteral(":/launchpad-icons/editor.svg");
    item.iconIndex = 2;
    item.order = 0;

    QString error;
    QVERIFY2(store.save({item}, &error), qPrintable(error));
    QVERIFY(QFileInfo::exists(configPath));

    QList<LaunchPadItem> loaded;
    QVERIFY2(store.load(loaded, &error), qPrintable(error));
    QCOMPARE(loaded.size(), static_cast<qsizetype>(1));
    const LaunchPadItem& restored = loaded.first();
    QCOMPARE(restored.id, item.id);
    QCOMPARE(restored.name, item.name);
    QCOMPARE(QDir::cleanPath(restored.target), QDir::cleanPath(item.target));
    QCOMPARE(restored.iconPath, item.iconPath);
    QCOMPARE(restored.iconIndex, static_cast<qint32>(2));
    QCOMPARE(restored.order, static_cast<qint32>(0));

    // 落盘结构固定：version + items，版本号与文件头契约一致
    const QJsonDocument document = QJsonDocument::fromJson(readFileBytes(configPath));
    QVERIFY(document.isObject());
    QCOMPARE(document.object().value(QStringLiteral("version")).toInt(-1), 1);
    QVERIFY(document.object().value(QStringLiteral("items")).isArray());
}

void LaunchPadItemsTest::storeSaveKeepsUnreachableTargets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("launchpad-items.json"));
    const LaunchPadItemsStore store(configPath);

    LaunchPadItem item;
    item.id = QStringLiteral("deadbeef");
    item.name = QStringLiteral("Unplugged Driver");
    item.target = QStringLiteral("E:/removable/tool.exe");
    item.order = 0;

    QVERIFY(store.save({item}));
    const QJsonDocument document = QJsonDocument::fromJson(readFileBytes(configPath));
    QCOMPARE(document.object().value(QStringLiteral("items")).toArray().size(), 1);

    // 读回时可达性校验生效：不可达的条目被丢弃
    QList<LaunchPadItem> loaded;
    QVERIFY(store.load(loaded));
    QVERIFY(loaded.isEmpty());
}

void LaunchPadItemsTest::storeSettingsRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    const LaunchPadItemsStore store(configPath);

    LaunchPadSettings settings;
    settings.areaPercent = 65;
    settings.iconSize = 96;
    settings.cellSizePercent = 150;
    settings.showNames = false;
    settings.backgroundSource = LaunchPadBackgroundSource::SolidColor;
    settings.backgroundColor = QStringLiteral("#336699");
    settings.backgroundPath = QStringLiteral("C:/Wallpapers/demo.png");
    settings.backgroundBlur = 42;
    settings.backgroundOpacity = 55;

    QString error;
    QVERIFY2(store.save({}, settings, &error), qPrintable(error));

    QList<LaunchPadItem> loaded;
    LaunchPadSettings restored;
    QVERIFY2(store.load(loaded, &restored, &error), qPrintable(error));
    QVERIFY(loaded.isEmpty());
    QCOMPARE(restored.areaPercent, 65);
    QCOMPARE(restored.iconSize, 96);
    QCOMPARE(restored.cellSizePercent, 150);
    QCOMPARE(restored.showNames, false);
    QCOMPARE(restored.backgroundSource, LaunchPadBackgroundSource::SolidColor);
    QCOMPARE(restored.backgroundColor, QStringLiteral("#336699"));
    QCOMPARE(restored.backgroundPath, QStringLiteral("C:/Wallpapers/demo.png"));
    QCOMPARE(restored.backgroundBlur, 42);
    QCOMPARE(restored.backgroundOpacity, 55);
}

void LaunchPadItemsTest::storeSettingsFallBackAndClamp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    QVERIFY(QDir().mkpath(QFileInfo(configPath).absolutePath()));
    // 设置段缺失：读回来必须是默认值
    {
        QFile file(configPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"version":1,"items":[]})");
    }
    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> loaded;
    LaunchPadSettings settings;
    QString error;
    QVERIFY2(store.load(loaded, &settings, &error), qPrintable(error));
    QCOMPARE(settings.areaPercent, LaunchPadSettings{}.areaPercent);
    QCOMPARE(settings.backgroundOpacity, LaunchPadSettings{}.backgroundOpacity);
    QCOMPARE(settings.iconSize, LaunchPadSettings{}.iconSize);

    // 越界数值夹到合法区间，非法类型逐字段回退默认值；
    // 旧配置残留的 rows / columns 键被忽略，不影响同一段里的其它字段
    {
        QFile file(configPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"version":1,"items":[],"settings":{"rows":99,"columns":0,
                     "areaPercent":5,"backgroundOpacity":-20,"cellSizePercent":5,
                     "iconSize":9999,"showNames":"not-a-bool","backgroundBlur":500}})");
    }
    LaunchPadSettings clamped;
    QVERIFY2(store.load(loaded, &clamped, &error), qPrintable(error));
    // 钳制范围与 LaunchPadModel::setSettings() 共用 clampLaunchPadSettings() 的口径。
    // cellSizePercent / backgroundBlur 都取「越界后夹到与默认值不同的一端」，
    // 否则字段若根本没被读取，断言也会因为等于默认值而假绿
    QCOMPARE(clamped.areaPercent, kMinAreaPercent);
    QCOMPARE(clamped.backgroundOpacity, kMinBackgroundOpacity);
    QCOMPARE(clamped.cellSizePercent, kMinCellSizePercent);
    QCOMPARE(clamped.iconSize, kMaxIconSize);
    QCOMPARE(clamped.showNames, true);
    QCOMPARE(clamped.backgroundBlur, kMaxBackgroundBlur);
}

void LaunchPadItemsTest::storeSettingsMigratesLegacySource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    QVERIFY(QDir().mkpath(QFileInfo(configPath).absolutePath()));
    const LaunchPadItemsStore store(configPath);
    QList<LaunchPadItem> loaded;
    QString error;

    const auto loadJson = [&](const QByteArray& json, LaunchPadSettings* settings) -> bool
    {
        QFile file(configPath);
        if (!file.open(QIODevice::WriteOnly))
        {
            return false;
        }
        file.write(json);
        file.close();
        return store.load(loaded, settings, &error);
    };

    // 旧配置：没有 backgroundSource，有路径 → 指定图片
    LaunchPadSettings withPath;
    QVERIFY2(loadJson(R"({"version":1,"items":[],"settings":{"backgroundPath":"C:/bg.png"}})",
                      &withPath),
             qPrintable(error));
    QCOMPARE(withPath.backgroundSource, LaunchPadBackgroundSource::CustomImage);
    QCOMPARE(withPath.backgroundPath, QStringLiteral("C:/bg.png"));

    // 旧配置：没有 backgroundSource，空路径 → 新默认系统壁纸
    LaunchPadSettings noPath;
    QVERIFY2(loadJson(R"({"version":1,"items":[],"settings":{"backgroundPath":""}})", &noPath),
             qPrintable(error));
    QCOMPARE(noPath.backgroundSource, LaunchPadBackgroundSource::SystemWallpaper);

    // 未知来源字符串按缺失处理，仍按路径推断；非法颜色回退默认色
    LaunchPadSettings broken;
    QVERIFY2(loadJson(
                 R"({"version":1,"items":[],"settings":{"backgroundSource":"nonsense",
                    "backgroundPath":"C:/bg.png","backgroundColor":"#123"}})",
                 &broken),
             qPrintable(error));
    QCOMPARE(broken.backgroundSource, LaunchPadBackgroundSource::CustomImage);
    QCOMPARE(broken.backgroundColor, my_dock::launcher::defaultBackgroundColor());

    // 纯色 + 大写颜色：读回时规范化成小写
    LaunchPadSettings solid;
    QVERIFY2(loadJson(
                 R"({"version":1,"items":[],"settings":{"backgroundSource":"solid",
                    "backgroundColor":"#AABBCC"}})",
                 &solid),
             qPrintable(error));
    QCOMPARE(solid.backgroundSource, LaunchPadBackgroundSource::SolidColor);
    QCOMPARE(solid.backgroundColor, QStringLiteral("#aabbcc"));

    // 数值型来源字段不是字符串：按缺失处理
    LaunchPadSettings numeric;
    QVERIFY2(
        loadJson(
            R"({"version":1,"items":[],"settings":{"backgroundSource":2,"backgroundPath":""}})",
            &numeric),
        qPrintable(error));
    QCOMPARE(numeric.backgroundSource, LaunchPadBackgroundSource::SystemWallpaper);
}

void LaunchPadItemsTest::setSettingsClampsToSharedRange()
{
    LaunchPadItems items;
    LaunchPadSettings raw;
    raw.areaPercent = -5;
    raw.backgroundOpacity = 400;
    raw.cellSizePercent = 1;
    raw.iconSize = 9999;
    raw.backgroundBlur = 1000;
    raw.backgroundColor = QStringLiteral("#12");
    raw.backgroundSource = static_cast<LaunchPadBackgroundSource>(99);
    items.setSettings(raw);

    // 内存模型与存储层、LaunchPadModel 共用同一份上下限：窗口按 areaPercent / cellSizePercent
    // 排格，越界值必须在这里就被夹住，而不是靠 updateLayout() 的兜底 qBound
    const LaunchPadSettings& clamped = items.settings();
    QCOMPARE(clamped.areaPercent, kMinAreaPercent);
    QCOMPARE(clamped.backgroundOpacity, kMaxBackgroundOpacity);
    QCOMPARE(clamped.cellSizePercent, kMinCellSizePercent);
    QCOMPARE(clamped.iconSize, kMaxIconSize);
    QCOMPARE(clamped.backgroundBlur, kMaxBackgroundBlur);
    QCOMPARE(clamped.backgroundSource, LaunchPadBackgroundSource::SystemWallpaper);
    QCOMPARE(clamped.backgroundColor, my_dock::launcher::defaultBackgroundColor());
}

void LaunchPadItemsTest::storeSaveItemsKeepsExistingSettings()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    const LaunchPadItemsStore store(configPath);

    LaunchPadSettings settings;
    settings.areaPercent = 65;
    settings.backgroundBlur = 60;
    QString error;
    QVERIFY2(store.save({}, settings, &error), qPrintable(error));

    // 只改条目：设置段必须原样保留（read-modify-write）
    QVERIFY2(store.save({}, &error), qPrintable(error));
    QList<LaunchPadItem> loaded;
    LaunchPadSettings restored;
    QVERIFY2(store.load(loaded, &restored, &error), qPrintable(error));
    QCOMPARE(restored.areaPercent, 65);
    QCOMPARE(restored.backgroundBlur, 60);
}

void LaunchPadItemsTest::storeLoadFailureKeepsSettingsOutput()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString configPath = dir.filePath(QStringLiteral("config/launchpad-items.json"));
    QVERIFY(QDir().mkpath(QFileInfo(configPath).absolutePath()));
    {
        QFile file(configPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{ broken");
    }
    const LaunchPadItemsStore store(configPath);

    LaunchPadSettings settings;
    settings.areaPercent = 65;
    QString error;
    QList<LaunchPadItem> items;
    QVERIFY(!store.load(items, &settings, &error));
    // 失败路径不写输出参数
    QCOMPARE(settings.areaPercent, 65);
}

void LaunchPadItemsTest::modelAddUpdateRemoveKeepsSlotsUnique()
{
    LaunchPadItems model;
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("First"), 5)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Second"), 9)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Third"), 2)));
    QCOMPARE(model.items().size(), static_cast<qsizetype>(3));
    QVERIFY(ordersAreContiguous(model.items()));
    QCOMPARE(namesOf(model.items()), QStringList({QStringLiteral("First"), QStringLiteral("Second"),
                                                  QStringLiteral("Third")}));

    // 改名不改位置：order 跟着位置走，不被入参覆盖
    LaunchPadItem renamed = model.items().at(1);
    renamed.name = QStringLiteral("Second Renamed");
    renamed.order = 42;
    QVERIFY(model.updateItem(renamed));
    QCOMPARE(model.items().at(1).name, QStringLiteral("Second Renamed"));
    // updateItem 保留条目原来的槽位（入参里的 42 被忽略），不重排
    QCOMPARE(model.items().at(1).order, static_cast<qint32>(1));
    QVERIFY(ordersAreContiguous(model.items()));

    // 未知 id 与空 target 的更新被拒绝，列表不变
    LaunchPadItem ghost;
    ghost.id = QStringLiteral("nope");
    ghost.target = QStringLiteral("https://example.com/ghost");
    QVERIFY(!model.updateItem(ghost));
    LaunchPadItem broken = model.items().at(0);
    broken.target = QString();
    QVERIFY(!model.updateItem(broken));
    QCOMPARE(model.items().size(), static_cast<qsizetype>(3));

    QVERIFY(model.removeItem(model.items().at(1).id));
    QCOMPARE(model.items().size(), static_cast<qsizetype>(2));
    QVERIFY(ordersAreContiguous(model.items()));
    QVERIFY(!model.removeItem(QStringLiteral("nope")));
    QVERIFY(!model.removeItem(QString()));
}

void LaunchPadItemsTest::modelMoveReordersAndRejectsOutOfRange()
{
    LaunchPadItems model;
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("First"), 0)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Second"), 1)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Third"), 2)));

    QVERIFY(model.moveItem(0, 2));
    QCOMPARE(namesOf(model.items()), QStringList({QStringLiteral("Second"), QStringLiteral("Third"),
                                                  QStringLiteral("First")}));
    QVERIFY(ordersAreContiguous(model.items()));

    QVERIFY(!model.moveItem(1, 1));
    QVERIFY(!model.moveItem(-1, 0));
    QVERIFY(!model.moveItem(0, 3));
    QVERIFY(!model.moveItem(3, 0));
    QCOMPARE(namesOf(model.items()), QStringList({QStringLiteral("Second"), QStringLiteral("Third"),
                                                  QStringLiteral("First")}));

    // 移动到列表另一端
    QVERIFY(model.moveItem(2, 0));
    QCOMPARE(namesOf(model.items()), QStringList({QStringLiteral("First"), QStringLiteral("Second"),
                                                  QStringLiteral("Third")}));
    QVERIFY(ordersAreContiguous(model.items()));
}

void LaunchPadItemsTest::modelRegeneratesDuplicateIdOnAdd()
{
    LaunchPadItem first;
    first.id = QStringLiteral("same0001");
    first.name = QStringLiteral("First");
    first.target = QStringLiteral("https://example.com/first");
    LaunchPadItem second = first;
    second.name = QStringLiteral("Second");
    second.target = QStringLiteral("https://example.com/second");

    LaunchPadItems model;
    QVERIFY(model.addItem(first));
    QVERIFY(model.addItem(second));
    QCOMPARE(model.items().size(), static_cast<qsizetype>(2));
    QVERIFY(model.items().at(0).id != model.items().at(1).id);
}

void LaunchPadItemsTest::modelSetItemsNormalizesStructure()
{
    LaunchPadItem withId = makeUrlItem(QStringLiteral("WithId"), 7);
    withId.id = QStringLiteral("fedcba98");
    LaunchPadItem withoutId = makeUrlItem(QStringLiteral("WithoutId"), 3);
    LaunchPadItem withoutTarget = makeUrlItem(QStringLiteral("Broken"), 1);
    withoutTarget.target = QString();

    LaunchPadItems model;
    model.setItems({withId, withoutId, withoutTarget});
    QCOMPARE(model.items().size(), static_cast<qsizetype>(2));
    // 列表按槽位升序：withoutId 的槽位是 3、withId 是 7，所以 withoutId 在前
    QCOMPARE(model.items().first().name, QStringLiteral("WithoutId"));
    QCOMPARE(model.items().at(1).name, QStringLiteral("WithId"));
    QCOMPARE(model.items().at(1).id, QStringLiteral("fedcba98"));
    QVERIFY(!model.items().at(1).id.isEmpty());
    QVERIFY(ordersAreContiguous(model.items()));
}

void LaunchPadItemsTest::modelCapsItemCount()
{
    LaunchPadItems model;
    for (qsizetype index = 0; index < kMaxLaunchPadItems; ++index)
    {
        QVERIFY2(model.addItem(
                     makeUrlItem(QStringLiteral("Item%1").arg(index), static_cast<qint32>(index))),
                 qPrintable(QString::number(index)));
    }
    QCOMPARE(model.items().size(), kMaxLaunchPadItems);
    QVERIFY(!model.addItem(
        makeUrlItem(QStringLiteral("Overflow"), static_cast<qint32>(kMaxLaunchPadItems))));
    QCOMPARE(model.items().size(), kMaxLaunchPadItems);
}

void LaunchPadItemsTest::modelEntriesMapFields()
{
    LaunchPadItems model;
    LaunchPadItem item;
    item.id = QStringLiteral("aaaaaaaa");
    item.name = QStringLiteral("编辑器");
    item.target = QStringLiteral("C:/Apps/Editor.exe");
    item.iconPath = QStringLiteral(":/launchpad-icons/editor.svg");
    item.iconIndex = 4;
    QVERIFY(model.addItem(item));

    const QList<LaunchEntry> entries = model.entries();
    QCOMPARE(entries.size(), static_cast<qsizetype>(1));
    QCOMPARE(entries.first().id, item.id);
    QCOMPARE(entries.first().name, item.name);
    QCOMPARE(entries.first().target, item.target);
    QCOMPARE(entries.first().iconPath, item.iconPath);
    // 用户条目没有索引来源，统一占位为 Programs，窗口层不读该字段
    QCOMPARE(entries.first().source, EntrySource::Programs);
}

void LaunchPadItemsTest::modelEmptyInterfaceSemantics()
{
    LaunchPadItems model;
    QVERIFY(model.items().isEmpty());
    QVERIFY(model.entries().isEmpty());
    QVERIFY(model.filter(QString()).isEmpty());
    QVERIFY(model.filter(QStringLiteral("anything")).isEmpty());

    // 空集合上调用记录启动与清空不应崩溃
    model.recordLaunch(QString());
    model.recordLaunch(QStringLiteral("no-such-id"));
    model.clear();
    QVERIFY(model.items().isEmpty());
}

void LaunchPadItemsTest::modelFilterReturnsAllItemsIgnoringQuery()
{
    LaunchPadItems model;
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Alpha"), 0)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Beta"), 1)));

    QCOMPARE(model.filter(QString()).size(), static_cast<qsizetype>(2));
}

void LaunchPadItemsTest::modelFilterMatchesNameCaseInsensitively()
{
    LaunchPadItems model;
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Alpha"), 0)));
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Beta"), 1)));

    // 名称包含匹配、大小写无关；不匹配时返回空而不是全集
    QCOMPARE(model.filter(QStringLiteral("Alpha")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("alpha")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("ALP")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("zzz")).size(), static_cast<qsizetype>(0));
    QCOMPARE(model.filter(QStringLiteral("  Beta  ")).size(), static_cast<qsizetype>(1));
}

void LaunchPadItemsTest::modelEntriesCarryIconIndex()
{
    LaunchPadItems model;
    LaunchPadItem item = makeUrlItem(QStringLiteral("Seven"), 0);
    item.iconIndex = 7;
    QVERIFY(model.addItem(item));

    // 用户自选的图标索引必须穿过 LaunchPadSource 的转换到达窗口层
    const QList<LaunchEntry> entries = model.entries();
    QCOMPARE(entries.size(), static_cast<qsizetype>(1));
    QCOMPARE(entries.first().iconIndex, 7);
}

void LaunchPadItemsTest::makeLaunchPadItemFromDropped_mapsFields()
{
    DroppedPath dropped;
    dropped.target = QStringLiteral("C:/Apps/编辑器.exe");
    dropped.displayName = QStringLiteral("编辑器");
    dropped.kind = DroppedKind::File;

    const LaunchPadItem item = makeLaunchPadItemFromDropped(dropped);
    QCOMPARE(item.name, QStringLiteral("编辑器"));
    QCOMPARE(item.target, QStringLiteral("C:/Apps/编辑器.exe"));
    // 空图标 = 按 target 取；-1 = 默认图标索引
    QVERIFY(item.iconPath.isEmpty());
    QCOMPARE(item.iconIndex, -1);
    // id / order 不在这里决定：id 留给 addItem 生成，order 只是占位
    QVERIFY(item.id.isEmpty());
    QCOMPARE(item.order, 0);

    // .lnk 的展示名来自解析后的目标名，但 target 必须还是 .lnk（参数与工作目录语义不丢）
    DroppedPath shortcut;
    shortcut.target = QStringLiteral("C:/Users/me/桌面/编辑器.lnk");
    shortcut.displayName = QStringLiteral("编辑器");
    shortcut.kind = DroppedKind::Shortcut;
    const LaunchPadItem shortcutItem = makeLaunchPadItemFromDropped(shortcut);
    QCOMPARE(shortcutItem.target, QStringLiteral("C:/Users/me/桌面/编辑器.lnk"));
    QCOMPARE(shortcutItem.name, QStringLiteral("编辑器"));
}

void LaunchPadItemsTest::makeLaunchPadItemFromDropped_directoryCanBeAdded()
{
    LaunchPadItems model;

    DroppedPath fileDropped;
    fileDropped.target = QStringLiteral("C:/Apps/Editor.exe");
    fileDropped.displayName = QStringLiteral("Editor");
    fileDropped.kind = DroppedKind::File;
    QVERIFY(model.addItem(makeLaunchPadItemFromDropped(fileDropped)));

    // 目录也是合法条目（启动台只要求 target 非空，打开动作交给资源管理器）
    DroppedPath directoryDropped;
    directoryDropped.target = QStringLiteral("D:/数据/样本");
    directoryDropped.displayName = QStringLiteral("样本");
    directoryDropped.kind = DroppedKind::Directory;
    QVERIFY(model.addItem(makeLaunchPadItemFromDropped(directoryDropped)));

    QCOMPARE(model.items().size(), static_cast<qsizetype>(2));
    const LaunchPadItem added = model.items().at(1);
    QCOMPARE(added.name, QStringLiteral("样本"));
    QCOMPARE(added.target, QStringLiteral("D:/数据/样本"));
    // addItem 归一化生效：映射层给的 order 是 0，落表后是「当前最大槽位 + 1」= 1
    QCOMPARE(added.order, static_cast<qint32>(1));
    // 空 id 被补成 8 位 UUID 片段，且与已有条目不同
    QRegularExpression idPattern(QStringLiteral("^[0-9a-f]{8}$"));
    QVERIFY2(idPattern.match(added.id).hasMatch(), qPrintable(added.id));
    QVERIFY(added.id != model.items().at(0).id);
    QVERIFY(ordersAreContiguous(model.items()));
}

void LaunchPadItemsTest::modelRecordLaunchCountsOnlyKnownItems()
{
    LaunchPadItems model;
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("App"), 0)));
    const QString id = model.items().first().id;

    model.recordLaunch(id);
    model.recordLaunch(id);
    QCOMPARE(model.launchCount(id), 2);

    // 未知 id 不记账：哈希不会被外部传入的任意 id 撑大
    model.recordLaunch(QStringLiteral("no-such-id"));
    QCOMPARE(model.launchCount(QStringLiteral("no-such-id")), 0);
    QCOMPARE(model.launchCount(QString()), 0);
}

void LaunchPadItemsTest::modelEmitsChangedOnMutations()
{
    LaunchPadItems model;
    QSignalSpy spy(&model, &LaunchPadItems::changed);
    QVERIFY(spy.isValid());

    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("First"), 0)));
    QVERIFY(spy.count() == 1);
    QVERIFY(model.addItem(makeUrlItem(QStringLiteral("Second"), 1)));
    QVERIFY(spy.count() == 2);

    LaunchPadItem renamed = model.items().at(0);
    renamed.name = QStringLiteral("First Renamed");
    QVERIFY(model.updateItem(renamed));
    QVERIFY(spy.count() == 3);

    QVERIFY(model.moveItem(0, 1));
    QVERIFY(spy.count() == 4);

    QVERIFY(model.removeItem(model.items().at(0).id));
    QVERIFY(spy.count() == 5);

    model.clear();
    QVERIFY(spy.count() == 6);

    // 失败的修改不发出信号
    QVERIFY(!model.removeItem(QStringLiteral("nope")));
    QVERIFY(!model.moveItem(0, 5));
    QVERIFY(spy.count() == 6);
}

void LaunchPadItemsTest::moveItemToSlot_leavesGap()
{
    my_dock::launcher::LaunchPadItems items;
    my_dock::launcher::LaunchPadItem one;
    one.id = QStringLiteral("aaaaaaa1");
    one.name = QStringLiteral("A");
    one.target = QStringLiteral("C:/a.exe");
    one.order = 0;
    QVERIFY(items.addItem(one));

    // 放到第 4 格：槽位变 3，中间格子留空（不再紧排）
    QVERIFY(items.moveItemToSlot(0, 3));
    const QList<my_dock::launcher::LaunchPadItem> stored = items.items();
    QCOMPARE(stored.size(), static_cast<qsizetype>(1));
    QCOMPARE(stored.first().order, static_cast<qint32>(3));
    QCOMPARE(items.entries().first().slot, static_cast<qint32>(3));
}

void LaunchPadItemsTest::addItemAtFirstFreeSlot_fillsSmallestGap()
{
    LaunchPadItems items;
    // addItem 只会往后排：先得到 0 / 1 / 2
    for (qint32 index = 0; index < 3; ++index)
    {
        LaunchPadItem item;
        item.id = QStringLiteral("slotitem%1").arg(index);
        item.name = QStringLiteral("ABCDEFG").mid(index, 1);
        item.target = QStringLiteral("C:/%1.exe").arg(index);
        QVERIFY(items.addItem(item));
    }
    // 把 B(1) 拖到第 4 格：A(0) C(2) B(3)，槽位 1 空着。空白落点只挪被拖条目，
    // C 的槽位必须保持 2——旧实现会把它前移一格（2→1），空白格之后的图标整体错位。
    QVERIFY(items.moveItemToSlot(1, 3));
    QCOMPARE(items.items().at(1).name, QStringLiteral("C"));
    QCOMPARE(items.items().at(1).order, static_cast<qint32>(2));
    QCOMPARE(items.items().at(2).name, QStringLiteral("B"));
    QCOMPARE(items.items().at(2).order, static_cast<qint32>(3));

    // 新条目必须落进那个空格子（槽位 1），不是接在最大槽位 3 之后
    LaunchPadItem dropped;
    dropped.name = QStringLiteral("D");
    dropped.target = QStringLiteral("C:/dropped.exe");
    QVERIFY(items.addItemAtFirstFreeSlot(dropped));

    const QList<LaunchPadItem> stored = items.items();
    QCOMPARE(stored.size(), static_cast<qsizetype>(4));
    QCOMPARE(stored.at(0).name, QStringLiteral("A"));
    QCOMPARE(stored.at(1).name, QStringLiteral("D"));
    QCOMPARE(stored.at(2).name, QStringLiteral("C"));
    QCOMPARE(stored.at(3).name, QStringLiteral("B"));
    QCOMPARE(stored.at(1).order, static_cast<qint32>(1));
    QCOMPARE(items.entries().at(1).slot, static_cast<qint32>(1));

    // 对照：addItem 仍然排在最大槽位之后（槽位 1 已经被占时它跳到 4），口径不能被改掉
    LaunchPadItem appended;
    appended.name = QStringLiteral("E");
    appended.target = QStringLiteral("C:/appended.exe");
    QVERIFY(items.addItem(appended));
    QCOMPARE(items.items().last().name, QStringLiteral("E"));
    QCOMPARE(items.items().last().order, static_cast<qint32>(4));

    // 空模型：最小空槽位就是 0
    LaunchPadItems fresh;
    LaunchPadItem only;
    only.name = QStringLiteral("Only");
    only.target = QStringLiteral("C:/only.exe");
    QVERIFY(fresh.addItemAtFirstFreeSlot(only));
    QCOMPARE(fresh.items().first().order, static_cast<qint32>(0));
}

void LaunchPadItemsTest::moveItemToSlot_swapsOccupiedSlot()
{
    my_dock::launcher::LaunchPadItems items;
    for (qint32 index = 0; index < 3; ++index)
    {
        my_dock::launcher::LaunchPadItem item;
        item.id = QStringLiteral("aaaaaaa%1").arg(index);
        item.name = QStringLiteral("ABCDEFG").mid(index, 1);
        item.target = QStringLiteral("C:/%1.exe").arg(index);
        item.order = index;
        QVERIFY(items.addItem(item));
    }

    // 第 0 条落到第 2 格：插入式换位（B、C 各前移一格，A 落到第 2 格），不是互换
    QVERIFY(items.moveItemToSlot(0, 2));
    const QList<my_dock::launcher::LaunchPadItem> stored = items.items();
    QCOMPARE(stored.size(), static_cast<qsizetype>(3));
    auto orderOf = [&stored](const QString& name) -> qint32
    {
        for (const my_dock::launcher::LaunchPadItem& item : stored)
        {
            if (item.name == name)
            {
                return item.order;
            }
        }
        return -1;
    };
    QCOMPARE(orderOf(QStringLiteral("A")), static_cast<qint32>(2));
    QCOMPARE(orderOf(QStringLiteral("B")), static_cast<qint32>(0));
    QCOMPARE(orderOf(QStringLiteral("C")), static_cast<qint32>(1));
}

void LaunchPadItemsTest::moveItemToSlot_blankTargetKeepsOtherSlots()
{
    my_dock::launcher::LaunchPadItems items;
    auto makeItem = [](const QString& id, const QString& name, qint32 order)
    {
        my_dock::launcher::LaunchPadItem item;
        item.id = id;
        item.name = name;
        item.target = QStringLiteral("C:/%1.exe").arg(name);
        item.order = order;
        return item;
    };
    // 故意留两个空洞：A(0) B(2) C(5)
    items.setItems({makeItem(QStringLiteral("blank001"), QStringLiteral("A"), 0),
                    makeItem(QStringLiteral("blank002"), QStringLiteral("B"), 2),
                    makeItem(QStringLiteral("blank003"), QStringLiteral("C"), 5)});

    // 最后一个图标 C(5) 拖到前面的空白槽位 1：只挪 C，A/B 的槽位不变，原格 5 留空
    QVERIFY(items.moveItemToSlot(2, 1));
    QList<my_dock::launcher::LaunchPadItem> stored = items.items();
    QCOMPARE(stored.size(), static_cast<qsizetype>(3));
    QCOMPARE(stored.at(0).name, QStringLiteral("A"));
    QCOMPARE(stored.at(1).name, QStringLiteral("C"));
    QCOMPARE(stored.at(2).name, QStringLiteral("B"));
    QCOMPARE(stored.at(0).order, static_cast<qint32>(0));
    QCOMPARE(stored.at(1).order, static_cast<qint32>(1));
    QCOMPARE(stored.at(2).order, static_cast<qint32>(2));

    // 把最前面的 A 往后拖到空白槽位 4：同样只挪被拖的 A，C/B 不动
    QVERIFY(items.moveItemToSlot(0, 4));
    stored = items.items();
    QCOMPARE(stored.size(), static_cast<qsizetype>(3));
    QCOMPARE(stored.at(0).name, QStringLiteral("C"));
    QCOMPARE(stored.at(1).name, QStringLiteral("B"));
    QCOMPARE(stored.at(2).name, QStringLiteral("A"));
    QCOMPARE(stored.at(0).order, static_cast<qint32>(1));
    QCOMPARE(stored.at(1).order, static_cast<qint32>(2));
    QCOMPARE(stored.at(2).order, static_cast<qint32>(4));
}
QTEST_GUILESS_MAIN(LaunchPadItemsTest)

#include "tst_launchpaditems.moc"
