/**
 * @file   tst_launchpadmodel.cpp
 * @brief  LaunchPadModel 单元测试：索引扫描、关键词过滤与设置持久化。
 *
 * @details
 * 所有用例都在 QTemporaryDir 里构造数据，既不读真实开始菜单 / PATH，
 * 也不写用户真实配置目录，因此可以在无桌面会话的 CI 中运行。
 * 索引扫描通过 setScanRootsForTesting() 注入临时目录，过滤用例通过
 * setEntriesForTesting() 直接注入条目，两者都不依赖宿主环境。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>
#include <array>

#include <QtTest/QtTest>

#include "launcher/LaunchPadModel.hpp"
#include "launcher/PinyinTable.hpp"

namespace
{
using my_dock::launcher::EntrySource;
using my_dock::launcher::LaunchEntry;
using my_dock::launcher::LaunchPadModel;
namespace launcher = my_dock::launcher;

/**
 * @brief 写一个内容为占位符的文件，父目录不存在时自动创建。
 * @param path 目标文件绝对路径。
 * @return 写入成功返回 true。
 * @note 造快捷方式占位文件时用大写扩展名 `.LNK` / `.URL`：本机安全软件会拦截
 *       本进程创建小写 `.lnk` 文件（CreateFile 成功但文件不存在，改名同样被吞），
 *       大写可以正常创建。索引侧的后缀判断不区分大小写，大小写两种写法走同一分支，
 *       因此这里同时验证了扩展名大小写不敏感。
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
 * @brief 构造一条只用于过滤 / 排序的条目（不涉及文件系统）。
 * @param id 条目稳定标识。
 * @param name 显示名。
 * @param target 启动目标。
 * @return 填好字段的条目。
 */
LaunchEntry makeTestEntry(const QString& id, const QString& name, const QString& target)
{
    LaunchEntry entry;
    entry.id = id;
    entry.name = name;
    entry.target = target;
    entry.source = EntrySource::Programs;
    return entry;
}

/**
 * @brief 构造 count 条名称递增的条目，用于过滤 / 排序用例。
 * @param count 条目数量。
 * @return 条目列表，名称为 Entry00、Entry01……
 */
QList<LaunchEntry> makeNumberedEntries(qsizetype count)
{
    QList<LaunchEntry> entries;
    entries.reserve(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        const QString name = QStringLiteral("Entry%1").arg(index, 2, 10, QLatin1Char('0'));
        entries.append(makeTestEntry(QStringLiteral("id-%1").arg(index), name,
                                     QStringLiteral("C:/apps/%1.exe").arg(name)));
    }
    return entries;
}

/**
 * @brief 把条目里某个来源标记的条目名挑出来，便于断言扫描结果。
 * @param entries 扫描结果。
 * @param source 条目来源。
 * @return 该来源下的条目名列表，保持原有顺序。
 */
QStringList namesOfSource(const QList<LaunchEntry>& entries, EntrySource source)
{
    QStringList names;
    for (const LaunchEntry& entry : entries)
    {
        if (entry.source == source)
        {
            names.append(entry.name);
        }
    }
    return names;
}
}  // namespace

/**
 * @brief LaunchPadModel 测试夹具。
 */
class LaunchPadModelTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 快捷方式解析后按最终 exe 去重，并过滤卸载类与 Windows 目录下的系统工具。
     */
    void rebuildIndex_filtersSystemEntriesAndDedupesResolvedTargets();
    // ---- 设置持久化 ----

    /**
     * @brief 设置文件不存在时应按契约默认值返回成功。
     */
    void load_missingFile_usesDefaults();

    /**
     * @brief 保存后重新加载，设置与启动计数应完整保留。
     */
    void saveAndLoad_roundTripsSettingsAndCounts();

    /**
     * @brief 损坏的 JSON 应返回失败并给出中文错误描述。
     */
    void load_brokenJson_reportsError();

    /**
     * @brief 根节点不是对象时应返回失败。
     */
    void load_rootNotObject_reportsError();

    /**
     * @brief 缺少 settings / launchCounts 的旧文件应回退默认值而不是失败。
     */
    void load_missingFields_usesDefaults();

    /**
     * @brief 字段类型错误或超界时应回退默认值或按边界截断。
     */
    void load_typeErrors_fallBackAndClamp();

    /**
     * @brief 更高版本的文件应忽略未知字段，已知字段照常读取。
     */
    void load_higherVersion_keepsKnownFields();

    /**
     * @brief 非正的启动计数应被丢弃（负数会让常用条目排到最后）。
     */
    void load_nonPositiveCounts_dropped();

    /**
     * @brief areaPercent / backgroundOpacity 缺省时应是契约默认值。
     */
    void load_missingAreaAndOpacity_usesDefaults();

    /**
     * @brief 越界的 areaPercent / backgroundOpacity 应夹到契约区间。
     */
    void setSettings_clampsAreaAndOpacity();

    /**
     * @brief 旧配置里残留的 rows / columns 应被忽略，不影响其它字段。
     */
    void load_legacyRowsColumns_ignored();

    /**
     * @brief areaPercent / backgroundOpacity 写盘后应原样读回。
     */
    void saveAndLoad_roundTripsAreaAndOpacity();

    // ---- 过滤 ----

    /**
     * @brief 空串与纯空白关键词返回全部条目。
     */
    void filter_emptyQuery_returnsAll();

    /**
     * @brief 子串匹配不区分大小写。
     */
    void filter_substring_isCaseInsensitive();

    /**
     * @brief 拉丁首字母缩写与词首字母应命中（vsc、vs code）。
     */
    void filter_latinInitials_match();

    /**
     * @brief 完全匹配应排在前缀匹配之前，前缀匹配排在子串之前。
     */
    void filter_ranksExactBeforePrefixBeforeSubstring();

    /**
     * @brief 记录启动次数后，同档条目应把常用项排到前面。
     */
    void filter_recordLaunchReordersSameRank();

    /**
     * @brief 拼音首字母应命中中文名称（wx / wyyy / jsb）。
     */
    void filter_pinyinInitials_match();

    /**
     * @brief 混排名称的拼音匹配（中文 + 拉丁）。
     */
    void filter_pinyinInitials_mixedName();

    /**
     * @brief 无匹配时返回空列表。
     */
    void filter_noMatch_returnsEmpty();

    // ---- 索引 ----

    /**
     * @brief 开始菜单应递归扫描，且只收录 lnk / url / exe。
     */
    void rebuildIndex_programsRecursiveAndFiltered();

    /**
     * @brief 桌面只扫当前层，不递归。
     */
    void rebuildIndex_desktopIsNotRecursive();

    /**
     * @brief 同一 target 只保留首个（programs 优先于 desktop）。
     */
    void rebuildIndex_dedupesSameTarget();

    /**
     * @brief 条目来源标记应为 programs / desktop / path。
     */
    void rebuildIndex_marksSource();

    /**
     * @brief PATH 里同名 exe 只收录 PATH 靠前的那个。
     */
    void rebuildIndex_pathDedupesByName();

    /**
     * @brief PATH 收录总数应被上限截断。
     */
    void rebuildIndex_pathCapsEntryCount();

    /**
     * @brief 目录不存在不应导致整体失败。
     */
    void rebuildIndex_missingRootStillSucceeds();

    /**
     * @brief id 应由 target 稳定派生：长度固定、重复扫描一致。
     */
    void rebuildIndex_entryIdIsStable();

    // ---- 启动计数 ----

    /**
     * @brief 计数到 int32 上限后不再自增。
     */
    void recordLaunch_clampsAtInt32Max();

    /**
     * @brief 空 id 不应写入计数。
     */
    void recordLaunch_ignoresEmptyId();

    /**
     * @brief setSettings 应把越界值钳制到合法范围，且 save→load 后保持一致。
     */
    void setSettings_clampsOutOfRange();

    /**
     * @brief 名称只含「音乐」时，第二读音 yy 与主读音 yl 都能命中。
     */
    void filter_pinyinAlternate_readsSecondPronunciation();

    /**
     * @brief 拼音备用读音表必须与主表逐字对齐：25 个多音字的主读音与第二读音首字母都不同。
     * @note 只断言「不同」还不够——若 Unihan 主读音恰好是注释里写的第二读音，
     *       那条备用映射就是空操作（用户按另一个读音反而搜不到），因此两者都要对表。
     */
    void pinyinTable_polyphonesHaveBothReadings();

    /**
     * @brief replaceEntries() 按「计数降序、名称升序」重排，且 filter("") 顺序与 entries() 一致。
     */
    void replaceEntries_sortsLikeIndex();

    /**
     * @brief mergeLaunchCountsFrom() 同一 id 取较大值，重复合并（幂等）不改变结果。
     */
    void mergeLaunchCounts_takesLargerValue();
};

void LaunchPadModelTest::load_missingFile_usesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(model.settings().areaPercent, launcher::kDefaultAreaPercent);
    QCOMPARE(model.settings().iconSize, 72);
    QVERIFY(model.settings().showNames);
    QVERIFY(model.settings().backgroundPath.isEmpty());
    QCOMPARE(model.settings().backgroundBlur, 0);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kDefaultBackgroundOpacity);

    QVERIFY(!QFile::exists(path));
}

void LaunchPadModelTest::saveAndLoad_roundTripsSettingsAndCounts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    LaunchPadModel model(path);
    if (!model.load(nullptr))
    {
        QFAIL("load 默认设置失败");
    }

    my_dock::launcher::LaunchPadSettings settings;
    settings.areaPercent = 65;
    settings.iconSize = 96;
    settings.cellSizePercent = 150;
    settings.showNames = false;
    settings.backgroundPath = QStringLiteral("C:/wallpapers/paper.jpg");
    settings.backgroundBlur = 42;
    settings.backgroundOpacity = 55;

    model.setSettings(settings);
    model.recordLaunch(QStringLiteral("entry-a"));
    model.recordLaunch(QStringLiteral("entry-a"));
    model.recordLaunch(QStringLiteral("entry-b"));

    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));
    QVERIFY(QFile::exists(path));

    LaunchPadModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().areaPercent, 65);
    QCOMPARE(reloaded.settings().iconSize, 96);
    QCOMPARE(reloaded.settings().cellSizePercent, 150);
    QVERIFY(!reloaded.settings().showNames);
    QCOMPARE(reloaded.settings().backgroundPath, QStringLiteral("C:/wallpapers/paper.jpg"));
    QCOMPARE(reloaded.settings().backgroundBlur, 42);
    QCOMPARE(reloaded.settings().backgroundOpacity, 55);

    QCOMPARE(reloaded.launchCount(QStringLiteral("entry-a")), 2);
    QCOMPARE(reloaded.launchCount(QStringLiteral("entry-b")), 1);
    QCOMPARE(reloaded.launchCount(QStringLiteral("entry-missing")), 0);
}

void LaunchPadModelTest::load_brokenJson_reportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{ this is not json");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    QVERIFY(!error.isEmpty());
}

void LaunchPadModelTest::load_rootNotObject_reportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("[]");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    QVERIFY(!error.isEmpty());
}

void LaunchPadModelTest::load_missingFields_usesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1})");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().areaPercent, launcher::kDefaultAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kDefaultBackgroundOpacity);

    QCOMPARE(model.launchCount(QStringLiteral("anything")), 0);
}

void LaunchPadModelTest::load_typeErrors_fallBackAndClamp()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({
        "version": 1,
        "settings": {
            "iconSize": 0,
            "cellSizePercent": 5,
            "showNames": "yes",
            "backgroundPath": 42,
            "backgroundBlur": 1000,
            "areaPercent": 5,
            "backgroundOpacity": 400
        },
        "launchCounts": {"entry-a": "many", "entry-b": 2.0}
    })");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // 类型错误回退默认值，数值超界按边界截断（范围与 LaunchPadModel.hpp 的共享常量一致）。
    // cellSizePercent 用 5 而不是 999：999 会夹到 200，而 200 正好是默认值，
    // 字段若根本没被读取，断言也会假绿
    QCOMPARE(model.settings().areaPercent, launcher::kMinAreaPercent);
    QCOMPARE(model.settings().iconSize, launcher::kMinIconSize);
    QCOMPARE(model.settings().cellSizePercent, launcher::kMinCellSizePercent);
    QVERIFY(model.settings().showNames);
    QVERIFY(model.settings().backgroundPath.isEmpty());
    QCOMPARE(model.settings().backgroundBlur, launcher::kMaxBackgroundBlur);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kMaxBackgroundOpacity);
    QCOMPARE(model.launchCount(QStringLiteral("entry-a")), 0);
    QCOMPARE(model.launchCount(QStringLiteral("entry-b")), 2);
}

void LaunchPadModelTest::load_higherVersion_keepsKnownFields()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 更高版本：多出的 unknownField 应被忽略，已知字段照常读取
    file.write(R"({"version":99,"unknownField":{"a":1},"settings":{"areaPercent":60}})");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().areaPercent, 60);
}

void LaunchPadModelTest::load_nonPositiveCounts_dropped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"launchCounts":{"neg":-5,"zero":0,"pos":3}})");
    file.close();

    LaunchPadModel model(path);
    QVERIFY(model.load(nullptr));
    QCOMPARE(model.launchCount(QStringLiteral("neg")), 0);
    QCOMPARE(model.launchCount(QStringLiteral("zero")), 0);
    QCOMPARE(model.launchCount(QStringLiteral("pos")), 3);
}

void LaunchPadModelTest::load_missingAreaAndOpacity_usesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 早期配置里没有这两个字段：读回来必须是契约默认值（放置区域 80%、背景不透明）
    file.write(R"({"version":1,"settings":{"iconSize":96}})");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().areaPercent, launcher::kDefaultAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kDefaultBackgroundOpacity);
    // 同一段里的已知字段照常生效，说明默认值是逐字段回退而不是整段丢弃
    QCOMPARE(model.settings().iconSize, 96);
}

void LaunchPadModelTest::setSettings_clampsAreaAndOpacity()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));

    // 下限与上限两侧都越界：钳到契约区间（20–100 / 0–100）
    launcher::LaunchPadSettings settings;
    settings.areaPercent = 5;
    settings.backgroundOpacity = 400;
    model.setSettings(settings);
    QCOMPARE(model.settings().areaPercent, launcher::kMinAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kMaxBackgroundOpacity);

    settings.areaPercent = 999;
    settings.backgroundOpacity = -30;
    model.setSettings(settings);
    QCOMPARE(model.settings().areaPercent, launcher::kMaxAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kMinBackgroundOpacity);

    // 合法值原样保留（含边界）：钳制不能顺手把边界值改掉
    settings.areaPercent = launcher::kMinAreaPercent;
    settings.backgroundOpacity = launcher::kMaxBackgroundOpacity;
    model.setSettings(settings);
    QCOMPARE(model.settings().areaPercent, launcher::kMinAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kMaxBackgroundOpacity);
}

void LaunchPadModelTest::load_legacyRowsColumns_ignored()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 旧配置残留的 rows / columns 必须被忽略：不报错、不影响其它字段
    file.write(R"({"version":1,"settings":{"rows":3,"columns":5,"areaPercent":70,
                 "backgroundOpacity":40,"iconSize":96,"cellSizePercent":150}})");
    file.close();

    LaunchPadModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(model.settings().areaPercent, 70);
    QCOMPARE(model.settings().backgroundOpacity, 40);
    QCOMPARE(model.settings().iconSize, 96);
    QCOMPARE(model.settings().cellSizePercent, 150);

    // 写回时不再输出废弃键：下次读盘也就没有可忽略的残留
    QVERIFY2(model.save(&error), qPrintable(error));
    QFile written(path);
    QVERIFY(written.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(written.readAll()).object();
    const QJsonObject settingsObject = root.value(QStringLiteral("settings")).toObject();
    QVERIFY2(!settingsObject.contains(QStringLiteral("rows")),
             "written settings must not contain the removed rows key");
    QVERIFY2(!settingsObject.contains(QStringLiteral("columns")),
             "written settings must not contain the removed columns key");
    QVERIFY(settingsObject.contains(QStringLiteral("areaPercent")));
    QVERIFY(settingsObject.contains(QStringLiteral("backgroundOpacity")));
}

void LaunchPadModelTest::saveAndLoad_roundTripsAreaAndOpacity()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    LaunchPadModel model(path);
    QVERIFY(model.load(nullptr));

    launcher::LaunchPadSettings settings;
    settings.areaPercent = 65;
    settings.backgroundOpacity = 55;
    model.setSettings(settings);

    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));

    // 落盘值按键名核对一次，避免「读回相等但其实两边都是默认值」的假绿
    QFile written(path);
    QVERIFY(written.open(QIODevice::ReadOnly));
    const QJsonObject settingsObject = QJsonDocument::fromJson(written.readAll())
                                           .object()
                                           .value(QStringLiteral("settings"))
                                           .toObject();
    QCOMPARE(settingsObject.value(QStringLiteral("areaPercent")).toInt(), 65);
    QCOMPARE(settingsObject.value(QStringLiteral("backgroundOpacity")).toInt(), 55);
    written.close();

    LaunchPadModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().areaPercent, 65);
    QCOMPARE(reloaded.settings().backgroundOpacity, 55);
}

void LaunchPadModelTest::filter_emptyQuery_returnsAll()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(makeNumberedEntries(5));

    QCOMPARE(model.filter(QString()).size(), static_cast<qsizetype>(5));
    QCOMPARE(model.filter(QStringLiteral("   ")).size(), static_cast<qsizetype>(5));
    QCOMPARE(model.filter(QStringLiteral("\t\n")).size(), static_cast<qsizetype>(5));
    // 顺序与 entries() 一致
    QCOMPARE(model.filter(QString()).first().name, model.entries().first().name);
}

void LaunchPadModelTest::filter_substring_isCaseInsensitive()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("npp"), QStringLiteral("Notepad++"),
                       QStringLiteral("C:/apps/notepad++.exe")),
         makeTestEntry(QStringLiteral("wt"), QStringLiteral("Windows Terminal"),
                       QStringLiteral("C:/apps/wt.exe"))});

    const QList<LaunchEntry> lower = model.filter(QStringLiteral("pad"));
    QCOMPARE(lower.size(), static_cast<qsizetype>(1));
    QCOMPARE(lower.first().name, QStringLiteral("Notepad++"));

    const QList<LaunchEntry> upper = model.filter(QStringLiteral("PAD"));
    QCOMPARE(upper.size(), static_cast<qsizetype>(1));
    QCOMPARE(upper.first().name, QStringLiteral("Notepad++"));

    const QList<LaunchEntry> terminal = model.filter(QStringLiteral("TERMINAL"));
    QCOMPARE(terminal.size(), static_cast<qsizetype>(1));
    QCOMPARE(terminal.first().name, QStringLiteral("Windows Terminal"));
}

void LaunchPadModelTest::filter_latinInitials_match()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("vsc"), QStringLiteral("Visual Studio Code"),
                       QStringLiteral("C:/apps/code.exe")),
         makeTestEntry(QStringLiteral("calc"), QStringLiteral("Calculator"),
                       QStringLiteral("C:/apps/calc.exe"))});

    // 首字母缩写
    const QList<LaunchEntry> abbrev = model.filter(QStringLiteral("vsc"));
    QCOMPARE(abbrev.size(), static_cast<qsizetype>(1));
    QCOMPARE(abbrev.first().name, QStringLiteral("Visual Studio Code"));

    // 带空格的词首写法：忽略空格后同样是 vsc
    const QList<LaunchEntry> spaced = model.filter(QStringLiteral("vs code"));
    QCOMPARE(spaced.size(), static_cast<qsizetype>(1));
    QCOMPARE(spaced.first().name, QStringLiteral("Visual Studio Code"));

    // 首字母缩写：vs 是 vsc 的前缀，同样命中
    QCOMPARE(model.filter(QStringLiteral("vs")).size(), static_cast<qsizetype>(1));

    // 子串命中：stu 命中的是中间那个词（studio）
    QCOMPARE(model.filter(QStringLiteral("stu")).size(), static_cast<qsizetype>(1));
}

void LaunchPadModelTest::filter_ranksExactBeforePrefixBeforeSubstring()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("insiders"), QStringLiteral("Code Insiders"),
                       QStringLiteral("C:/apps/insiders.exe")),
         makeTestEntry(QStringLiteral("code"), QStringLiteral("Code"),
                       QStringLiteral("C:/apps/code.exe")),
         makeTestEntry(QStringLiteral("vsc"), QStringLiteral("Visual Studio Code"),
                       QStringLiteral("C:/apps/vsc.exe")),
         makeTestEntry(QStringLiteral("encode"), QStringLiteral("Encode"),
                       QStringLiteral("C:/apps/encode.exe"))});

    const QList<LaunchEntry> result = model.filter(QStringLiteral("code"));
    QVERIFY(result.size() >= 3);
    // 完全匹配在最前
    QCOMPARE(result.at(0).name, QStringLiteral("Code"));
    // 「Encode」只被包含，排在最后
    QCOMPARE(result.last().name, QStringLiteral("Encode"));
}

void LaunchPadModelTest::filter_recordLaunchReordersSameRank()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("game-a"), QStringLiteral("Game Alpha"),
                       QStringLiteral("C:/apps/a.exe")),
         makeTestEntry(QStringLiteral("game-b"), QStringLiteral("Game Bravo"),
                       QStringLiteral("C:/apps/b.exe"))});

    // 同档（都是前缀匹配）时按名称升序
    QList<LaunchEntry> result = model.filter(QStringLiteral("game"));
    QCOMPARE(result.size(), static_cast<qsizetype>(2));
    QCOMPARE(result.at(0).name, QStringLiteral("Game Alpha"));

    model.recordLaunch(QStringLiteral("game-b"));
    result = model.filter(QStringLiteral("game"));
    QCOMPARE(result.at(0).name, QStringLiteral("Game Bravo"));

    // 索引本身也按启动次数排序，entries() 立刻反映新顺序
    QCOMPARE(model.entries().at(0).name, QStringLiteral("Game Bravo"));
}

void LaunchPadModelTest::filter_pinyinInitials_match()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("wechat"), QStringLiteral("微信"),
                       QStringLiteral("C:/apps/wechat.exe")),
         makeTestEntry(QStringLiteral("netease"), QStringLiteral("网易云音乐"),
                       QStringLiteral("C:/apps/cloudmusic.exe")),
         makeTestEntry(QStringLiteral("notepad"), QStringLiteral("记事本"),
                       QStringLiteral("C:/apps/notepad.exe"))});

    QStringList names;
    for (const LaunchEntry& entry : model.filter(QStringLiteral("wx")))
    {
        names.append(entry.name);
    }
    QCOMPARE(names, QStringList{QStringLiteral("微信")});

    names.clear();
    for (const LaunchEntry& entry : model.filter(QStringLiteral("wyyy")))
    {
        names.append(entry.name);
    }
    QCOMPARE(names, QStringList{QStringLiteral("网易云音乐")});

    names.clear();
    for (const LaunchEntry& entry : model.filter(QStringLiteral("jsb")))
    {
        names.append(entry.name);
    }
    QCOMPARE(names, QStringList{QStringLiteral("记事本")});

    // 拼音首字母是缩写匹配，中文全名仍是前缀匹配：两者都能命中「微信电脑版」
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("wxpc"), QStringLiteral("微信电脑版"),
                                              QStringLiteral("C:/apps/wechatpc.exe"))});
    QCOMPARE(model.filter(QStringLiteral("wxd")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("微信")).size(), static_cast<qsizetype>(1));
}

void LaunchPadModelTest::filter_pinyinInitials_mixedName()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting(
        {makeTestEntry(QStringLiteral("wechat"), QStringLiteral("微信 WeChat"),
                       QStringLiteral("C:/apps/wechat.exe"))});

    // 汉字部分贡献 wx，拉丁部分不参与拼音串
    QCOMPARE(model.filter(QStringLiteral("wx")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("wechat")).size(), static_cast<qsizetype>(1));
    // 「chat」只是子串，也能命中
    QCOMPARE(model.filter(QStringLiteral("chat")).size(), static_cast<qsizetype>(1));
}

void LaunchPadModelTest::filter_noMatch_returnsEmpty()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("calc"), QStringLiteral("Calculator"),
                                              QStringLiteral("C:/apps/calc.exe"))});
    QVERIFY(model.filter(QStringLiteral("zzzz")).isEmpty());
    QVERIFY(model.filter(QStringLiteral("计算")).isEmpty());
}

void LaunchPadModelTest::rebuildIndex_programsRecursiveAndFiltered()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString programsRoot = QDir(root).absoluteFilePath(QStringLiteral("prog"));

    // 一层目录 + 两层子目录，混入不该收录的扩展名
    QVERIFY(writeStubFile(QDir(programsRoot).absoluteFilePath(QStringLiteral("Root.LNK"))));
    QVERIFY(writeStubFile(QDir(programsRoot).absoluteFilePath(QStringLiteral("sub/Sub.url"))));
    QVERIFY(writeStubFile(
        QDir(programsRoot).absoluteFilePath(QStringLiteral("sub/deeper/Deeper.exe"))));
    QVERIFY(writeStubFile(QDir(programsRoot).absoluteFilePath(QStringLiteral("sub/readme.txt"))));
    QVERIFY(writeStubFile(QDir(programsRoot).absoluteFilePath(QStringLiteral("sub/picture.png"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting({programsRoot}, QStringList(), QStringList());

    QString error;
    QVERIFY2(model.rebuildIndex(&error), qPrintable(error));
    const QStringList names = namesOfSource(model.entries(), EntrySource::Programs);
    QCOMPARE(names, QStringList(
                        {QStringLiteral("Deeper"), QStringLiteral("Root"), QStringLiteral("Sub")}));
    for (const LaunchEntry& entry : model.entries())
    {
        QVERIFY(entry.target.startsWith(programsRoot));
        QVERIFY(entry.id.size() == 16);
    }
}

void LaunchPadModelTest::rebuildIndex_desktopIsNotRecursive()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("desk/Top.LNK"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("desk/nested/Deep.LNK"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting(
        QStringList(), {QDir(root).absoluteFilePath(QStringLiteral("desk"))}, QStringList());
    QVERIFY(model.rebuildIndex(nullptr));

    const QList<LaunchEntry> entries = model.entries();
    QCOMPARE(entries.size(), static_cast<qsizetype>(1));
    QCOMPARE(entries.first().name, QStringLiteral("Top"));
    QCOMPARE(entries.first().source, EntrySource::Desktop);
}

void LaunchPadModelTest::rebuildIndex_dedupesSameTarget()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("shared/Only.LNK"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    // 同一目录既是开始菜单根目录又是桌面根目录：同一 target 只保留首个（programs）
    model.setScanRootsForTesting({QDir(root).absoluteFilePath(QStringLiteral("shared"))},
                                 {QDir(root).absoluteFilePath(QStringLiteral("shared"))},
                                 QStringList());
    QVERIFY(model.rebuildIndex(nullptr));

    QCOMPARE(model.entries().size(), static_cast<qsizetype>(1));
    QCOMPARE(model.entries().first().source, EntrySource::Programs);
}

void LaunchPadModelTest::rebuildIndex_marksSource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("prog/Menu.LNK"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("desk/Shortcut.URL"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("bin/tool.exe"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting({QDir(root).absoluteFilePath(QStringLiteral("prog"))},
                                 {QDir(root).absoluteFilePath(QStringLiteral("desk"))},
                                 {QDir(root).absoluteFilePath(QStringLiteral("bin"))});
    QVERIFY(model.rebuildIndex(nullptr));

    QCOMPARE(model.entries().size(), static_cast<qsizetype>(3));
    QCOMPARE(namesOfSource(model.entries(), EntrySource::Programs),
             QStringList({QStringLiteral("Menu")}));
    QCOMPARE(namesOfSource(model.entries(), EntrySource::Desktop),
             QStringList({QStringLiteral("Shortcut")}));
    QCOMPARE(namesOfSource(model.entries(), EntrySource::Path),
             QStringList({QStringLiteral("tool")}));
}

void LaunchPadModelTest::rebuildIndex_pathDedupesByName()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("first/tool.exe"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("second/tool.exe"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("second/other.exe"))));
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("second/notes.txt"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting(QStringList(), QStringList(),
                                 {QDir(root).absoluteFilePath(QStringLiteral("first")),
                                  QDir(root).absoluteFilePath(QStringLiteral("second"))});
    QVERIFY(model.rebuildIndex(nullptr));

    const QStringList names = namesOfSource(model.entries(), EntrySource::Path);
    QCOMPARE(names.size(), static_cast<qsizetype>(2));
    // 同名 exe 保留 PATH 靠前的那个
    bool foundFirstTool = false;
    for (const LaunchEntry& entry : model.entries())
    {
        if (entry.name == QStringLiteral("tool"))
        {
            QVERIFY(entry.target.contains(QStringLiteral("/first/")));
            foundFirstTool = true;
        }
    }
    QVERIFY(foundFirstTool);
}

void LaunchPadModelTest::rebuildIndex_pathCapsEntryCount()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString binDir = QDir(dir.path()).absoluteFilePath(QStringLiteral("bin"));
    QVERIFY(QDir().mkpath(binDir));
    // 上限是 500：多造 5 个验证截断
    constexpr qsizetype kFileCount = 505;
    for (qsizetype index = 0; index < kFileCount; ++index)
    {
        const QString name = QStringLiteral("app%1.exe").arg(index, 3, 10, QLatin1Char('0'));
        QVERIFY(writeStubFile(QDir(binDir).absoluteFilePath(name)));
    }

    LaunchPadModel model(QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting(QStringList(), QStringList(), {binDir});
    QVERIFY(model.rebuildIndex(nullptr));
    QCOMPARE(model.entries().size(), static_cast<qsizetype>(500));
    for (const LaunchEntry& entry : model.entries())
    {
        QCOMPARE(entry.source, EntrySource::Path);
    }
}

void LaunchPadModelTest::rebuildIndex_missingRootStillSucceeds()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("desk/Kept.LNK"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    // 开始菜单与 PATH 目录都不存在，只剩桌面可用：不算失败
    model.setScanRootsForTesting({QDir(root).absoluteFilePath(QStringLiteral("nope"))},
                                 {QDir(root).absoluteFilePath(QStringLiteral("desk"))},
                                 {QDir(root).absoluteFilePath(QStringLiteral("ghost"))});
    QString error;
    QVERIFY2(model.rebuildIndex(&error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(model.entries().size(), static_cast<qsizetype>(1));
    QCOMPARE(model.entries().first().name, QStringLiteral("Kept"));
}

void LaunchPadModelTest::rebuildIndex_entryIdIsStable()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    QVERIFY(writeStubFile(QDir(root).absoluteFilePath(QStringLiteral("prog/Stable.exe"))));

    const QStringList programRoots{QDir(root).absoluteFilePath(QStringLiteral("prog"))};
    LaunchPadModel first(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    first.setScanRootsForTesting(programRoots, QStringList(), QStringList());
    QVERIFY(first.rebuildIndex(nullptr));
    QCOMPARE(first.entries().size(), static_cast<qsizetype>(1));

    LaunchPadModel second(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    second.setScanRootsForTesting(programRoots, QStringList(), QStringList());
    QVERIFY(second.rebuildIndex(nullptr));

    // id 由规范化 target 派生：16 位十六进制，重复扫描结果一致
    QCOMPARE(first.entries().first().id.size(), static_cast<qsizetype>(16));
    QCOMPARE(first.entries().first().id, second.entries().first().id);
    QCOMPARE(first.entries().first().target, second.entries().first().target);
}

void LaunchPadModelTest::recordLaunch_clampsAtInt32Max()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"launchCounts":{"hot":2147483647}})");
    file.close();

    LaunchPadModel model(path);
    QVERIFY(model.load(nullptr));
    QCOMPARE(model.launchCount(QStringLiteral("hot")), 2147483647);
    model.recordLaunch(QStringLiteral("hot"));
    // 到上限后保持不动，不会溢出成负数
    QCOMPARE(model.launchCount(QStringLiteral("hot")), 2147483647);
}

void LaunchPadModelTest::recordLaunch_ignoresEmptyId()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    model.recordLaunch(QString());
    QCOMPARE(model.launchCount(QString()), 0);
}

void LaunchPadModelTest::setSettings_clampsOutOfRange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("launchpad.json"));

    LaunchPadModel model(path);
    QVERIFY(model.load(nullptr));

    my_dock::launcher::LaunchPadSettings settings;
    settings.iconSize = 8;            // 低于下限 16
    settings.cellSizePercent = 50;    // 低于下限 100
    settings.areaPercent = 999;       // 高于上限 100
    settings.backgroundOpacity = -5;  // 低于下限 0
    settings.backgroundBlur = -5;     // 低于下限 0

    model.setSettings(settings);

    // 内存里的值已经是钳制后的结果，不会出现「写入 8、重启后读回 16」
    QCOMPARE(model.settings().iconSize, launcher::kMinIconSize);
    QCOMPARE(model.settings().cellSizePercent, launcher::kMinCellSizePercent);
    QCOMPARE(model.settings().areaPercent, launcher::kMaxAreaPercent);
    QCOMPARE(model.settings().backgroundOpacity, launcher::kMinBackgroundOpacity);
    QCOMPARE(model.settings().backgroundBlur, launcher::kMinBackgroundBlur);

    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));
    LaunchPadModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().iconSize, launcher::kMinIconSize);
    QCOMPARE(reloaded.settings().cellSizePercent, launcher::kMinCellSizePercent);
    QCOMPARE(reloaded.settings().areaPercent, launcher::kMaxAreaPercent);
    QCOMPARE(reloaded.settings().backgroundOpacity, launcher::kMinBackgroundOpacity);
    QCOMPARE(reloaded.settings().backgroundBlur, launcher::kMinBackgroundBlur);
}

void LaunchPadModelTest::filter_pinyinAlternate_readsSecondPronunciation()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    // 「乐」的 Unihan 主读音是 lè(l)，第二读音 yuè(y)；这里只用「音乐」两个字断言
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("music"), QStringLiteral("音乐"),
                                              QStringLiteral("C:/apps/music.exe"))});

    // 主读音 yl 与第二读音 yy 都能命中
    const QList<LaunchEntry> primary = model.filter(QStringLiteral("yl"));
    QCOMPARE(primary.size(), static_cast<qsizetype>(1));
    QCOMPARE(primary.first().name, QStringLiteral("音乐"));

    const QList<LaunchEntry> alternate = model.filter(QStringLiteral("yy"));
    QCOMPARE(alternate.size(), static_cast<qsizetype>(1));
    QCOMPARE(alternate.first().name, QStringLiteral("音乐"));

    // 多音字与普通字混排：银行（行 xíng 主读音 x / háng 第二读音 h）
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("bank"), QStringLiteral("银行"),
                                              QStringLiteral("C:/apps/bank.exe"))});
    QCOMPARE(model.filter(QStringLiteral("yx")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("yh")).size(), static_cast<qsizetype>(1));

    // 校准：校 xiào 主读音 x / jiào 第二读音 j
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("calib"), QStringLiteral("校准"),
                                              QStringLiteral("C:/apps/calib.exe"))});
    QCOMPARE(model.filter(QStringLiteral("xz")).size(), static_cast<qsizetype>(1));
    QCOMPARE(model.filter(QStringLiteral("jz")).size(), static_cast<qsizetype>(1));
}

void LaunchPadModelTest::pinyinTable_polyphonesHaveBothReadings()
{
    // 期望值取自 src/launcher/PinyinTable.cpp 里人工维护的多音字表注释（主读音 / 第二读音）。
    // 用表驱动 + 聚合失败信息：一次跑完就能看到所有错位的字，而不是逐条修
    struct Expectation
    {
        char16_t codePoint;    ///< 汉字码位
        char primary;          ///< 期望的主读音首字母
        char alternate;        ///< 期望的第二读音首字母
        const char* readings;  ///< 便于定位的读音说明
    };

    const std::array<Expectation, 25> expectations = {{
        {0x4E50, 'l', 'y', "le/yue"},      {0x4F1A, 'h', 'k', "hui/kuai"},
        {0x4F20, 'c', 'z', "chuan/zhuan"}, {0x4FBF, 'b', 'p', "bian/pian"},
        {0x5355, 'd', 's', "dan/shan"},    {0x5361, 'k', 'q', "ka/qia"},
        {0x53C2, 'c', 's', "can/shen"},    {0x5947, 'q', 'j', "qi/ji"},
        {0x5C5E, 's', 'z', "shu/zhu"},     {0x5F39, 'd', 't', "dan/tan"},
        {0x6076, 'e', 'w', "e/wu"},        {0x6298, 'z', 's', "zhe/she"},
        {0x66DD, 'p', 'b', "pu/bao"},      {0x66FE, 'c', 'z', "ceng/zeng"},
        {0x671D, 'c', 'z', "chao/zhao"},   {0x6821, 'x', 'j', "xiao/jiao"},
        {0x7387, 'l', 's', "lv/shuai"},    {0x79D8, 'm', 'b', "mi/bi"},
        {0x7CFB, 'x', 'j', "xi/ji"},       {0x85CF, 'c', 'z', "cang/zang"},
        {0x884C, 'x', 'h', "xing/hang"},   {0x8C03, 'd', 't', "diao/tiao"},
        {0x91CD, 'z', 'c', "zhong/chong"}, {0x957F, 'z', 'c', "zhang/chang"},
        {0x964D, 'j', 'x', "jiang/xiang"},
    }};

    QStringList failures;
    for (const Expectation& item : expectations)
    {
        const QString text(QChar(item.codePoint));
        const QString primary = my_dock::launcher::pinyinInitialsOf(text);
        const QString alternate = my_dock::launcher::pinyinAlternateInitialsOf(text);
        const QString expectedPrimary(QChar::fromLatin1(item.primary));
        const QString expectedAlternate(QChar::fromLatin1(item.alternate));
        // 两个读音必须不同：相同意味着这条备用映射是空操作，另一个读音反而搜不到
        const bool isNoOp = primary == alternate;
        if (primary != expectedPrimary || alternate != expectedAlternate || isNoOp)
        {
            failures << QStringLiteral("%1(%2): primary=%3 alternate=%4 expected=%5/%6")
                            .arg(text)
                            .arg(item.readings)
                            .arg(primary.isEmpty() ? QStringLiteral("<empty>") : primary)
                            .arg(alternate.isEmpty() ? QStringLiteral("<empty>") : alternate)
                            .arg(expectedPrimary, expectedAlternate);
        }
    }
    QVERIFY2(failures.isEmpty(), qPrintable(failures.join(QStringLiteral("; "))));
}

void LaunchPadModelTest::replaceEntries_sortsLikeIndex()
{
    LaunchPadModel model(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    QVERIFY(model.load(nullptr));

    // 先给 b 记一次启动，再用「顺序相反」的新条目替换：排序应把 b 排到最前
    model.setEntriesForTesting({makeTestEntry(QStringLiteral("a"), QStringLiteral("Alpha"),
                                              QStringLiteral("C:/apps/a.exe")),
                                makeTestEntry(QStringLiteral("b"), QStringLiteral("Beta"),
                                              QStringLiteral("C:/apps/b.exe"))});
    model.recordLaunch(QStringLiteral("b"));

    model.replaceEntries({makeTestEntry(QStringLiteral("a"), QStringLiteral("Alpha"),
                                        QStringLiteral("C:/apps/a.exe")),
                          makeTestEntry(QStringLiteral("b"), QStringLiteral("Beta"),
                                        QStringLiteral("C:/apps/b.exe")),
                          makeTestEntry(QStringLiteral("c"), QStringLiteral("Charlie"),
                                        QStringLiteral("C:/apps/c.exe"))});

    // 替换的是条目、保留的是计数：b（1 次）在 a / c（0 次）之前，同计数按名称升序
    QCOMPARE(model.entries().size(), static_cast<qsizetype>(3));
    QCOMPARE(model.entries().at(0).id, QStringLiteral("b"));
    QCOMPARE(model.entries().at(1).id, QStringLiteral("a"));
    QCOMPARE(model.entries().at(2).id, QStringLiteral("c"));

    // filter("") 返回全部条目，顺序必须与 entries() 完全一致（窗口按它渲染）
    const QList<LaunchEntry> filtered = model.filter(QString());
    QCOMPARE(filtered.size(), model.entries().size());
    for (qsizetype index = 0; index < filtered.size(); ++index)
    {
        QCOMPARE(filtered.at(index).id, model.entries().at(index).id);
    }
}

void LaunchPadModelTest::mergeLaunchCounts_takesLargerValue()
{
    LaunchPadModel current(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    current.setEntriesForTesting({makeTestEntry(QStringLiteral("a"), QStringLiteral("Alpha"),
                                                QStringLiteral("C:/apps/a.exe")),
                                  makeTestEntry(QStringLiteral("b"), QStringLiteral("Beta"),
                                                QStringLiteral("C:/apps/b.exe"))});
    current.recordLaunch(QStringLiteral("a"));
    current.recordLaunch(QStringLiteral("a"));  // 前台 a 两次（扫描期间产生的那部分计数）

    LaunchPadModel scanned(QDir(QDir::tempPath()).absoluteFilePath(QStringLiteral("unused.json")));
    scanned.recordLaunch(QStringLiteral("a"));  // 后台模型里 a 只有 1 次（更小，不能被采纳）
    scanned.recordLaunch(QStringLiteral("b"));
    scanned.recordLaunch(QStringLiteral("b"));
    scanned.recordLaunch(QStringLiteral("b"));  // b 三次（新出现的 id）

    current.mergeLaunchCountsFrom(scanned);
    QCOMPARE(current.launchCount(QStringLiteral("a")), static_cast<qint32>(2));
    QCOMPARE(current.launchCount(QStringLiteral("b")), static_cast<qint32>(3));

    // 幂等：再合并一次结果不变（重复触发刷新不会把计数翻倍）
    current.mergeLaunchCountsFrom(scanned);
    QCOMPARE(current.launchCount(QStringLiteral("a")), static_cast<qint32>(2));
    QCOMPARE(current.launchCount(QStringLiteral("b")), static_cast<qint32>(3));
}

void LaunchPadModelTest::rebuildIndex_filtersSystemEntriesAndDedupesResolvedTargets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString programs = QDir(root).absoluteFilePath(QStringLiteral("prog"));
    const QString desktop = QDir(root).absoluteFilePath(QStringLiteral("desk"));
    QVERIFY(writeStubFile(QDir(programs).absoluteFilePath(QStringLiteral("Real.LNK"))));
    QVERIFY(writeStubFile(QDir(programs).absoluteFilePath(QStringLiteral("Dup.LNK"))));
    QVERIFY(writeStubFile(QDir(programs).absoluteFilePath(QStringLiteral("卸载 Foo.LNK"))));
    QVERIFY(writeStubFile(QDir(programs).absoluteFilePath(QStringLiteral("Tool.LNK"))));
    QVERIFY(writeStubFile(QDir(desktop).absoluteFilePath(QStringLiteral("Dup.LNK"))));

    LaunchPadModel model(QDir(root).absoluteFilePath(QStringLiteral("launchpad.json")));
    model.setScanRootsForTesting({programs}, {desktop}, QStringList());
    model.setShortcutResolver(
        [](const QString& path)
        {
            if (path.contains(QStringLiteral("Dup")))
            {
                return QStringLiteral("C:/Apps/Dup.exe");
            }
            if (path.contains(QStringLiteral("卸载")))
            {
                return QStringLiteral("C:/Apps/unins000.exe");
            }
            if (path.contains(QStringLiteral("Tool")))
            {
                return QStringLiteral("C:/Windows/System32/tool.exe");
            }
            return QStringLiteral("C:/Apps/Real.exe");
        });
    model.setIndexFilteringEnabled(true);

    QString error;
    QVERIFY2(model.rebuildIndex(&error), qPrintable(error));
    const QList<LaunchEntry> entries = model.entries();
    // 只剩 Real 与 Dup：卸载类按名字过滤、Windows 目录下的工具按路径过滤、桌面 Dup
    // 被开始菜单同名目标去重
    QCOMPARE(entries.size(), qsizetype(2));
    QStringList names;
    for (const LaunchEntry& entry : entries)
    {
        names.append(entry.name);
        QVERIFY(entry.target.endsWith(QStringLiteral(".exe")));
    }
    names.sort();
    QCOMPARE(names, QStringList({QStringLiteral("Dup"), QStringLiteral("Real")}));
}
QTEST_GUILESS_MAIN(LaunchPadModelTest)

#include "tst_launchpadmodel.moc"
