/**
 * @file   tst_dockmodel.cpp
 * @brief  DockModel 单元测试：默认条目、JSON 往返与损坏配置的容错。
 *
 * @details
 * 所有用例都写入临时目录，不触碰用户真实配置；使用 QTEST_GUILESS_MAIN，
 * 可在无桌面会话的 CI 中运行。
 */
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <limits>

#include <QtTest/QtTest>

#include "core/DockModel.hpp"

namespace
{
/**
 * @brief 读取配置文件里的 version 字段。
 * @param path dock.json 路径。
 * @return 版本号；文件读不到或不是 JSON 对象时返回 -1。
 * @note 迁移用例要验证「写回新版本号」，直接读原始 JSON 比通过 DockModel 探查更可靠。
 */
qint32 readConfigVersion(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return -1;
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.object().value(QStringLiteral("version")).toInt(-1);
}
}  // namespace

/**
 * @brief DockModel 测试夹具。
 */
class DockModelTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 配置文件不存在时应写入默认条目并返回成功。
     */
    void load_missingFile_seedsDefaults();

    /**
     * @brief 保存后重新加载，条目字段应完整保留。
     */
    void saveAndLoad_roundTripsItems();

    /**
     * @brief 列表菜单「一次最多显示图标数」应落盘、重载，并把越界值夹到 1–20。
     */
    void saveAndLoad_roundTripsFolderMenuVisibleItems();

    /**
     * @brief 损坏的 JSON 应返回失败并给出错误描述，同时保留内存中的旧数据。
     */
    void load_brokenJson_reportsError();

    /**
     * @brief 缺少 name 的条目应回退为目标的文件名。
     */
    void fromJson_missingName_fallsBackToTarget();

    /**
     * @brief 首次运行时行为开关应使用默认值。
     */
    void settings_defaultsOnFirstRun();

    /**
     * @brief v1 配置应走完 v1→v2→v3：默认边回到底部、默认条目移除、放大默认值 25→60。
     */
    void load_migratesVersion1MagnifyDefault();

    /**
     * @brief v2 配置里的旧默认放大 25% 应迁到 60，并把版本号写回 3。
     */
    void load_migratesVersion2MagnifyDefault();

    /**
     * @brief v2 配置里不是旧默认值的放大（30%）是用户选择，必须保持不变。
     */
    void load_keepsVersion2CustomMagnify();

    /**
     * @brief v3 配置里的 25% 是用户显式设置，不再被迁移。
     */
    void load_keepsVersion3ExplicitMagnify();

    /**
     * @brief 没有 magnifyPercent 字段的旧配置直接用新默认 60。
     */
    void load_legacyWithoutMagnifyKeyUsesNewDefault();

    /**
     * @brief 保存后重新加载，行为开关应完整保留。
     */
    void settings_roundTrip();

    /**
     * @brief 旧配置没有 settings 字段时，应回退到默认值而不是失败。
     */
    void settings_legacyFileUsesDefaults();

    /**
     * @brief 自启动开关应完整序列化并还原；缺键或类型不符时按关闭处理。
     */
    void settings_autoStart_roundTripAndFallback();

    /**
     * @brief 「列表菜单」的旧文件夹图标应迁成专属图标，真实文件夹快捷方式的图标不动。
     */
    void load_migratesListMenuIcon();

    /**
     * @brief v4 之后用户显式改回文件夹图标的列表菜单不再被迁移覆盖。
     */
    void load_keepsVersion4ExplicitListMenuIcon();

    /**
     * @brief 布局与行为偏好应完整序列化并还原。
     */
    void settings_layoutPreferencesRoundTrip();

    /**
     * @brief 越界字段应夹到合法区间（而不是回落到默认值）。
     */
    void settings_layoutPreferencesClamped();

    /**
     * @brief setSettings() 收到越界值时也要夹到区间（落盘路径与读取路径同一套规则）。
     */
    void settings_layoutPreferencesNormalizedOnWrite();

    /**
     * @brief 绘制帧率只允许 30/60/90/120：默认 60，读写时越界值吸附到最近档位。
     */
    void settings_renderFpsSnappedToAllowedLevels();

    /**
     * @brief core::snapRenderFps 的取整规则：四档枚举顺序、等距取低档、极值不溢出。
     */
    void renderFpsLevels_snapHandlesTiesAndExtremes();

    /**
     * @brief v1 配置升级：停靠边迁回底部，计算器 / 截图条目移除。
     */
    void load_migratesVersion1Config();

    /**
     * @brief edge 字段应完整序列化并还原（非默认值 TopEdge 往返）。
     */
    void settings_edge_roundTrip();

    /**
     * @brief 首次运行时 edge 应为默认值 Qt::BottomEdge。
     */
    void settings_edge_defaultIsBottom();

    /**
     * @brief 旧配置文件中缺少 edge 键时应回退到 Qt::BottomEdge。
     */
    void settings_edge_legacyFileFallsBackToBottom();

    /**
     * @brief skin / cornerRadius / opacity 应完整序列化并还原为非默认值。
     */
    void settings_skin_roundTrip();

    /**
     * @brief 首次运行时皮肤相关字段应使用默认值（default / -1 / -1）。
     */
    void settings_skin_defaultsOnFirstRun();

    /**
     * @brief 旧配置缺少皮肤字段时应回退默认值，空 skin 也按默认值处理。
     */
    void settings_skin_legacyFileUsesDefaults();

    /**
     * @brief 越界或类型不符的皮肤覆盖值应被截断到 [-1, 48] / [-1, 100]。
     */
    void settings_skin_clampsOutOfRangeValues();

    /**
     * @brief 超出 int 范围的数值也应截断到边界（而不是静默回到「跟随皮肤」）。
     */
    void settings_skin_clampsHugeValues();

    /**
     * @brief setSettings() 传入越界值或空皮肤标识时，内存与落盘都应被归一化。
     */
    void settings_skin_normalizesOnWrite();

    /**
     * @brief 默认条目应包含计算机、启动台、开始菜单与回收站、电源。
     * @note 画图 / 记事本 / 资源管理器不再出现在默认列表里。
     */
    void defaultItems_matchDefaultLayout();

    /**
     * @brief 删除到空时恢复默认图标集；非空时原样返回。
     */
    void withDefaultsIfEmpty_restoresOnlyWhenEmpty();

    /**
     * @brief Folder 条目的 children 数组应完整序列化并还原。
     */
    void folder_children_roundTrip();

    /**
     * @brief 空 id、不支持的类型（Power/Recycle/Launchpad）及缺 target 的子项应被丢弃。
     */
    void folder_children_dropsInvalidEntries();

    /**
     * @brief 非 Folder 条目在 JSON 中带有 children 键时，加载后 children 应为空。
     */
    void folder_nonFolderIgnoresChildrenKey();

    /**
     * @brief 有 children 但无 target 的 Folder 条目应通过 parseItems 验证。
     */
    void folder_withoutTargetButWithChildren_accepted();

    /**
     * @brief 无 children 且无 target 的 Folder 条目（空菜单占位）应通过 parseItems 并往返保留。
     */
    void folder_emptyChildrenWithoutTarget_accepted();

    /**
     * @brief 首次运行时 7 个快捷键应使用 HotkeySettings 的默认值。
     */
    void hotkeys_defaultsOnFirstRun();

    /**
     * @brief 7 个快捷键应完整序列化并还原，空串表示禁用也要保留。
     */
    void hotkeys_roundTrip();

    /**
     * @brief 旧配置没有 hotkeys 字段时，7 个动作都应回退到默认值。
     */
    void hotkeys_legacyFileUsesDefaults();

    /**
     * @brief 空串是合法值（禁用），不能被默认值覆盖。
     */
    void hotkeys_emptyTextStaysDisabled();

    /**
     * @brief 非空但无法解析的文本应回落到**禁用**（空串），而不是该动作的默认值。
     */
    void hotkeys_invalidTextIsDisabled();

    /**
     * @brief hotkeys 里的未知键、类型不符的值应被忽略，字符串值应去掉首尾空白。
     */
    void hotkeys_unknownAndWrongTypedKeysIgnored();

    /**
     * @brief setSettings() 收到非法文本或带空白的文本时，内存与落盘都应当场归一化。
     */
    void hotkeys_normalizesOnWrite();

    /**
     * @brief 修饰键顺序与大小写应被规范成 Ctrl+Alt+Shift+Meta+键 的写法。
     */
    void hotkeys_normalizesModifierOrderAndCase();

    /// 读失败后拒绝写盘：不能用内存里的空列表覆盖用户仍可修复的配置
    void save_refusesAfterFailedLoad();

    /// 根节点是合法 JSON 但不是对象时给出专门文案
    void load_rejectsNonObjectRoot();

    /// 超过 8 MiB 的配置文件直接拒绝读入
    void load_rejectsOversizeFile();
};

void DockModelTest::load_missingFile_seedsDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(!model.items().isEmpty());
    QVERIFY(QFile::exists(path));
}

void DockModelTest::saveAndLoad_roundTripsItems()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("notepad");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    item.note = QStringLiteral("单元测试");
    model.setItems({item});

    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 1);
    QCOMPARE(reloaded.items().at(0).id, item.id);
    QCOMPARE(reloaded.items().at(0).name, item.name);
    QCOMPARE(reloaded.items().at(0).target, item.target);
    QCOMPARE(reloaded.items().at(0).note, item.note);
}

void DockModelTest::saveAndLoad_roundTripsFolderMenuVisibleItems()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("notepad");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    model.setItems({item});
    my_dock::core::DockSettings settings = model.settings();
    settings.folderMenuVisibleItems = 9;
    model.setSettings(settings);
    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));
    QCOMPARE(model.settings().folderMenuVisibleItems, 9);

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().folderMenuVisibleItems, 9);

    // 越界值由 setSettings 的归一化夹到 1–20（与 DockModel 读盘同一口径）
    settings.folderMenuVisibleItems = 0;
    reloaded.setSettings(settings);
    QCOMPARE(reloaded.settings().folderMenuVisibleItems, 1);
    settings.folderMenuVisibleItems = 99;
    reloaded.setSettings(settings);
    QCOMPARE(reloaded.settings().folderMenuVisibleItems, 20);
}

void DockModelTest::load_brokenJson_reportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{ this is not json");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    QVERIFY(!error.isEmpty());
    // 读失败的模型里是默认设置，并非用户真实配置：调用方（自启动对账）据此避免误删
    QVERIFY(model.loadFailed());
}

void DockModelTest::fromJson_missingName_fallsBackToTarget()
{
    QJsonObject object;
    object.insert(QStringLiteral("id"), QStringLiteral("calc"));
    object.insert(QStringLiteral("target"), QStringLiteral("C:/Windows/System32/calc.exe"));
    object.insert(QStringLiteral("class"), QStringLiteral("app"));

    const my_dock::core::DockItem item = my_dock::core::DockModel::fromJson(object);
    QCOMPARE(item.name, QStringLiteral("calc"));
    QCOMPARE(item.itemClass, my_dock::core::ItemClass::App);
}

void DockModelTest::settings_defaultsOnFirstRun()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(model.settings().autoHide);
    QVERIFY(!model.settings().reserveWorkArea);
    // 首次运行不能默认写自启动项：注册表里什么都不该有
    QVERIFY(!model.settings().autoStart);
    // 首次运行不能默认隐藏桌面图标
    QVERIFY(!model.settings().desktopIconsHidden);
}

void DockModelTest::settings_roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings;
    settings.autoHide = false;
    settings.reserveWorkArea = true;
    settings.autoStart = true;
    settings.desktopIconsHidden = true;
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QVERIFY(!reloaded.settings().autoHide);
    QVERIFY(reloaded.settings().reserveWorkArea);
    QVERIFY(reloaded.settings().autoStart);
    QVERIFY(reloaded.settings().desktopIconsHidden);
}

void DockModelTest::settings_legacyFileUsesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.items().size(), 1);
    QVERIFY(model.settings().autoHide);
    QVERIFY(!model.settings().reserveWorkArea);
    // 老配置没有 desktopIconsHidden：必须按默认「不隐藏」处理，不能擅自藏图标
    QVERIFY(!model.settings().desktopIconsHidden);
}

void DockModelTest::settings_autoStart_roundTripAndFallback()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 打开开关 → 落盘 → 重载：值必须完整保留，否则重启后开关会「自己关掉」
    {
        my_dock::core::DockModel model(path);
        QString error;
        QVERIFY2(model.load(&error), qPrintable(error));
        my_dock::core::DockSettings settings = model.settings();
        settings.autoStart = true;
        model.setSettings(settings);
        QVERIFY2(model.save(&error), qPrintable(error));
    }
    {
        my_dock::core::DockModel reloaded(path);
        QString error;
        QVERIFY2(reloaded.load(&error), qPrintable(error));
        QVERIFY(reloaded.settings().autoStart);
    }

    // 手改配置写成字符串时按默认关闭处理：不能把非布尔值当成「开」去写注册表
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":3,"settings":{"autoStart":"yes","desktopIconsHidden":"yes"},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(!model.settings().autoStart);
    QVERIFY(!model.settings().desktopIconsHidden);
}

void DockModelTest::load_migratesListMenuIcon()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 三条：列表菜单（Folder + 空 target + 旧文件夹图标）、真实文件夹快捷方式（有 target，
    // 但也写着文件夹图标）、以及一个正常应用。只有第一条该被迁走。
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":3,"items":[{"id":"menu","name":"列表菜单","class":"folder","icon":":/icons/app/folder.png"},{"id":"work","name":"工作","class":"folder","target":"D:/Work","icon":":/icons/app/folder.png"},{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.items().size(), qsizetype{3});
    QCOMPARE(model.items().at(0).iconPath, QStringLiteral(":/icons/app/list-menu.png"));
    // 真实文件夹快捷方式保留原图标：用户可能就想要文件夹样式
    QCOMPARE(model.items().at(1).iconPath, QStringLiteral(":/icons/app/folder.png"));

    // 迁移结果要落盘，否则每次启动都要重跑一遍
    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().at(0).iconPath, QStringLiteral(":/icons/app/list-menu.png"));
}

void DockModelTest::load_keepsVersion4ExplicitListMenuIcon()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // v4 之后用户把列表菜单图标主动改回文件夹样式：那是他的选择，加载时不能再改回去
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":4,"items":[{"id":"menu","name":"列表菜单","class":"folder","icon":":/icons/app/folder.png"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.items().at(0).iconPath, QStringLiteral(":/icons/app/folder.png"));
}

void DockModelTest::settings_edge_roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    settings.edge = Qt::TopEdge;
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().edge, Qt::TopEdge);
}

void DockModelTest::settings_edge_defaultIsBottom()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().edge, Qt::BottomEdge);
}

void DockModelTest::settings_edge_legacyFileFallsBackToBottom()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 旧格式：settings 有 autoHide 但没有 edge 键
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"autoHide":false,"reserveWorkArea":false},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().edge, Qt::BottomEdge);
}

void DockModelTest::settings_skin_roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    settings.skin = QStringLiteral("light");
    settings.cornerRadius = 30;
    settings.opacity = 70;
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().skin, QStringLiteral("light"));
    QCOMPARE(reloaded.settings().cornerRadius, 30);
    QCOMPARE(reloaded.settings().opacity, 70);
}

void DockModelTest::settings_skin_defaultsOnFirstRun()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // -1 表示「跟随皮肤」，与 docs/skin-format.md §2 的叠加约定一致
    QCOMPARE(model.settings().skin, QStringLiteral("default"));
    QCOMPARE(model.settings().cornerRadius, -1);
    QCOMPARE(model.settings().opacity, -1);
}

void DockModelTest::settings_skin_legacyFileUsesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 旧格式：settings 只有 autoHide，且 skin 是空串（两项都应回退到默认值）
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"autoHide":false,"skin":""},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().skin, QStringLiteral("default"));
    QCOMPARE(model.settings().cornerRadius, -1);
    QCOMPARE(model.settings().opacity, -1);
}

void DockModelTest::settings_skin_clampsOutOfRangeValues()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 越界数值：圆角截断到 48、透明度截断到 100
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"skin":"glass","cornerRadius":999,"opacity":150},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().skin, QStringLiteral("glass"));
    QCOMPARE(model.settings().cornerRadius, 48);
    QCOMPARE(model.settings().opacity, 100);

    // 低于下限：负数截断到 -1（跟随皮肤），不是钳成 0
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(
        R"({"version":1,"settings":{"skin":"glass","cornerRadius":-99,"opacity":-5},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel clampedLow(path);
    QVERIFY2(clampedLow.load(&error), qPrintable(error));
    QCOMPARE(clampedLow.settings().cornerRadius, -1);
    QCOMPARE(clampedLow.settings().opacity, -1);

    // 类型不符：非法类型的覆盖值回退默认 -1，皮肤标识退回 default
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(
        R"({"version":1,"settings":{"skin":42,"cornerRadius":"宽","opacity":true},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel wrongTypes(path);
    QVERIFY2(wrongTypes.load(&error), qPrintable(error));
    QCOMPARE(wrongTypes.settings().skin, QStringLiteral("default"));
    QCOMPARE(wrongTypes.settings().cornerRadius, -1);
    QCOMPARE(wrongTypes.settings().opacity, -1);
}

void DockModelTest::defaultItems_matchDefaultLayout()
{
    const QList<my_dock::core::DockItem> items = my_dock::core::DockModel::defaultItems();

    // 只有 App 条目依赖「本机找得到 exe」，其余类型必须每次都出现：
    // 因此这里只断言不依赖文件系统的类型，避免在不同机器上得到不同结论
    qsizetype computerIndex = -1;
    qsizetype launchpadIndex = -1;
    qsizetype startMenuIndex = -1;
    qsizetype recycleIndex = -1;
    qsizetype powerIndex = -1;
    QSet<QString> ids;
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        const my_dock::core::DockItem& item = items.at(index);
        ids.insert(item.id);
        switch (item.itemClass)
        {
            case my_dock::core::ItemClass::Launchpad:
                launchpadIndex = index;
                QVERIFY(item.target.isEmpty());
                break;
            case my_dock::core::ItemClass::StartMenu:
                startMenuIndex = index;
                QVERIFY(item.target.isEmpty());
                break;
            case my_dock::core::ItemClass::Recycle:
                recycleIndex = index;
                QVERIFY(!item.target.isEmpty());
                break;
            case my_dock::core::ItemClass::Power:
                powerIndex = index;
                break;
            case my_dock::core::ItemClass::Url:
                // 「计算机」是 shell 命名空间：没有可执行文件，靠 shell: URI 打开
                if (item.id == QStringLiteral("computer"))
                {
                    computerIndex = index;
                    QCOMPARE(item.target, QStringLiteral("shell:MyComputerFolder"));
                }
                break;
            default:
                break;
        }
    }

    // 存在性只由一个表达判定：下标不为 -1（-1 即缺失）；按类断言，改类型会被抓到
    QVERIFY(computerIndex >= 0);
    QVERIFY(launchpadIndex >= 0);
    QVERIFY(startMenuIndex >= 0);
    QVERIFY(recycleIndex >= 0);
    QVERIFY(powerIndex >= 0);

    // 三个新入口排在默认列表最前，顺序也是可见行为
    QVERIFY(computerIndex == 0);
    QVERIFY(launchpadIndex == 1);
    QVERIFY(startMenuIndex == 2);

    // 画图 / 记事本 / 资源管理器不再进默认 dock：它们已收进「应用中心」或本就重复
    QVERIFY(!ids.contains(QStringLiteral("mspaint")));
    QVERIFY(!ids.contains(QStringLiteral("notepad")));
    QVERIFY(!ids.contains(QStringLiteral("explorer")));
}

void DockModelTest::folder_children_roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 构造一个无 target 的 Folder 条目，仅靠 children 通过校验
    my_dock::core::DockChildItem child1;
    child1.id = QStringLiteral("ch_url");
    child1.name = QStringLiteral("设置");
    child1.target = QStringLiteral("ms-settings:");
    child1.itemClass = my_dock::core::ItemClass::Url;
    child1.note = QStringLiteral("测试子项");

    my_dock::core::DockChildItem child2;
    child2.id = QStringLiteral("ch_folder");
    child2.name = QStringLiteral("文档");
    child2.target = QStringLiteral("C:/Users/Public/Documents");
    child2.itemClass = my_dock::core::ItemClass::Folder;

    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("menu1");
    folder.name = QStringLiteral("工具箱");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    // target 故意留空：有 children 时 parseItems 应接受
    folder.children.append(child1);
    folder.children.append(child2);

    my_dock::core::DockModel model(path);
    model.setItems({folder});
    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 1);

    const my_dock::core::DockItem& loaded = reloaded.items().at(0);
    QCOMPARE(loaded.id, folder.id);
    QCOMPARE(loaded.name, folder.name);
    QCOMPARE(loaded.itemClass, my_dock::core::ItemClass::Folder);
    QCOMPARE(loaded.children.size(), 2);

    // 子项字段完整保留
    QCOMPARE(loaded.children.at(0).id, child1.id);
    QCOMPARE(loaded.children.at(0).name, child1.name);
    QCOMPARE(loaded.children.at(0).target, child1.target);
    QCOMPARE(loaded.children.at(0).itemClass, child1.itemClass);
    QCOMPARE(loaded.children.at(0).note, child1.note);

    QCOMPARE(loaded.children.at(1).id, child2.id);
    QCOMPARE(loaded.children.at(1).target, child2.target);
    QCOMPARE(loaded.children.at(1).itemClass, my_dock::core::ItemClass::Folder);
}

void DockModelTest::folder_children_dropsInvalidEntries()
{
    // 验证 fromJson 丢弃：(a) 空 id，(b) Power/Recycle/Launchpad，(c) App 缺 target
    QJsonObject folderObj;
    folderObj.insert(QStringLiteral("id"), QStringLiteral("menu2"));
    folderObj.insert(QStringLiteral("class"), QStringLiteral("folder"));
    folderObj.insert(QStringLiteral("name"), QStringLiteral("菜单"));

    QJsonArray children;

    // (a) 空 id → 丢弃
    QJsonObject c1;
    c1.insert(QStringLiteral("id"), QStringLiteral(""));
    c1.insert(QStringLiteral("class"), QStringLiteral("app"));
    c1.insert(QStringLiteral("target"), QStringLiteral("C:/Windows/notepad.exe"));
    c1.insert(QStringLiteral("name"), QStringLiteral("空id"));
    children.append(c1);

    // (b) Power → 丢弃
    QJsonObject c2;
    c2.insert(QStringLiteral("id"), QStringLiteral("power_child"));
    c2.insert(QStringLiteral("class"), QStringLiteral("power"));
    c2.insert(QStringLiteral("name"), QStringLiteral("电源"));
    children.append(c2);

    // (c) Launchpad → 丢弃
    QJsonObject c3;
    c3.insert(QStringLiteral("id"), QStringLiteral("lpad_child"));
    c3.insert(QStringLiteral("class"), QStringLiteral("launchpad"));
    c3.insert(QStringLiteral("name"), QStringLiteral("启动台"));
    children.append(c3);

    // (d) App 缺 target → 丢弃
    QJsonObject c4;
    c4.insert(QStringLiteral("id"), QStringLiteral("app_notarget"));
    c4.insert(QStringLiteral("class"), QStringLiteral("app"));
    c4.insert(QStringLiteral("name"), QStringLiteral("无target"));
    children.append(c4);

    // (e) 合法子项 → 保留
    QJsonObject c5;
    c5.insert(QStringLiteral("id"), QStringLiteral("valid_child"));
    c5.insert(QStringLiteral("class"), QStringLiteral("url"));
    c5.insert(QStringLiteral("target"), QStringLiteral("ms-settings:"));
    c5.insert(QStringLiteral("name"), QStringLiteral("设置"));
    children.append(c5);

    folderObj.insert(QStringLiteral("children"), children);

    const my_dock::core::DockItem item = my_dock::core::DockModel::fromJson(folderObj);
    QCOMPARE(item.itemClass, my_dock::core::ItemClass::Folder);
    // 只有合法子项保留
    QCOMPARE(item.children.size(), 1);
    QCOMPARE(item.children.at(0).id, QStringLiteral("valid_child"));
}

void DockModelTest::folder_nonFolderIgnoresChildrenKey()
{
    // 非 Folder 条目在 JSON 中带有 children 键时，加载后 children 应为空
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), QStringLiteral("notepad2"));
    obj.insert(QStringLiteral("class"), QStringLiteral("app"));
    obj.insert(QStringLiteral("target"), QStringLiteral("C:/Windows/notepad.exe"));
    obj.insert(QStringLiteral("name"), QStringLiteral("记事本"));

    QJsonArray fakeChildren;
    QJsonObject fc;
    fc.insert(QStringLiteral("id"), QStringLiteral("ignored"));
    fc.insert(QStringLiteral("class"), QStringLiteral("url"));
    fc.insert(QStringLiteral("target"), QStringLiteral("ms-settings:"));
    fakeChildren.append(fc);
    obj.insert(QStringLiteral("children"), fakeChildren);

    const my_dock::core::DockItem item = my_dock::core::DockModel::fromJson(obj);
    QCOMPARE(item.itemClass, my_dock::core::ItemClass::App);
    QVERIFY(item.children.isEmpty());
}

void DockModelTest::folder_withoutTargetButWithChildren_accepted()
{
    // Folder 有 children 但无 target：parseItems 应接受（不要求 target）
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QJsonObject childObj;
    childObj.insert(QStringLiteral("id"), QStringLiteral("ch1"));
    childObj.insert(QStringLiteral("class"), QStringLiteral("url"));
    childObj.insert(QStringLiteral("target"), QStringLiteral("ms-settings:"));
    childObj.insert(QStringLiteral("name"), QStringLiteral("设置"));

    QJsonObject folderObj;
    folderObj.insert(QStringLiteral("id"), QStringLiteral("menu_no_target"));
    folderObj.insert(QStringLiteral("class"), QStringLiteral("folder"));
    folderObj.insert(QStringLiteral("name"), QStringLiteral("工具"));
    // 故意不写 target
    folderObj.insert(QStringLiteral("children"), QJsonArray{childObj});

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("items"), QJsonArray{folderObj});

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QJsonDocument(root).toJson());
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // Folder 条目应被接受
    const bool hasFolderMenu = std::any_of(model.items().cbegin(), model.items().cend(),
                                           [](const my_dock::core::DockItem& i)
                                           {
                                               return i.id == QStringLiteral("menu_no_target");
                                           });
    QVERIFY(hasFolderMenu);
}

void DockModelTest::folder_emptyChildrenWithoutTarget_accepted()
{
    // 空 children + 空 target 的 Folder（addFolderMenu 创建的占位形态）应通过 parseItems 并往返保留
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("menu_empty");
    folder.name = QStringLiteral("空菜单");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    // 故意不设 target 和 children

    my_dock::core::DockModel model(path);
    model.setItems({folder});
    QString error;
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 1);
    QCOMPARE(reloaded.items().at(0).id, folder.id);
    QCOMPARE(reloaded.items().at(0).itemClass, my_dock::core::ItemClass::Folder);
    QVERIFY(reloaded.items().at(0).children.isEmpty());
    QVERIFY(reloaded.items().at(0).target.isEmpty());
}

void DockModelTest::settings_skin_clampsHugeValues()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // QJsonValue::toInt() 对 1e12 这类超出 int 范围的数字直接返回默认值，
    // 因此必须用 double 读再截断，否则「越界截断」会变成「跟随皮肤」
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"skin":"light","cornerRadius":1e12,"opacity":1e12},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().cornerRadius, 48);
    QCOMPARE(model.settings().opacity, 100);
}

void DockModelTest::settings_skin_normalizesOnWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    // 调用方传越界值与空标识：setSettings() 必须当场归一化，不能等下次 load()
    my_dock::core::DockSettings settings = model.settings();
    settings.skin = QString();
    settings.cornerRadius = 999;
    settings.opacity = -42;
    model.setSettings(settings);
    QCOMPARE(model.settings().skin, QStringLiteral("default"));
    QCOMPARE(model.settings().cornerRadius, 48);
    QCOMPARE(model.settings().opacity, -1);

    // 落盘内容同样必须是归一化后的值
    QVERIFY2(model.save(&error), qPrintable(error));
    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().skin, QStringLiteral("default"));
    QCOMPARE(reloaded.settings().cornerRadius, 48);
    QCOMPARE(reloaded.settings().opacity, -1);
}

namespace
{
/**
 * @brief 读回落盘文件里的 settings 对象。
 * @param path 配置文件路径。
 * @return settings 子对象；文件打不开或结构不对时返回空对象。
 */
QJsonObject readSettingsObject(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.object().value(QStringLiteral("settings")).toObject();
}

/**
 * @brief 读回落盘文件里的 settings.hotkeys 对象。
 * @param path 配置文件路径。
 * @return hotkeys 子对象；缺失时返回空对象。
 */
QJsonObject readHotkeysObject(const QString& path)
{
    return readSettingsObject(path).value(QStringLiteral("hotkeys")).toObject();
}
}  // namespace

void DockModelTest::hotkeys_defaultsOnFirstRun()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings defaults;
    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    QCOMPARE(hotkeys.toggleDock, defaults.toggleDock);
    QCOMPARE(hotkeys.launchPad, defaults.launchPad);
    QCOMPARE(hotkeys.toggleWidgets, defaults.toggleWidgets);
    QCOMPARE(hotkeys.toggleDesktopIcons, defaults.toggleDesktopIcons);
    // 电源菜单与系统设置默认不设快捷键
    QVERIFY(hotkeys.powerMenu.isEmpty());
    QVERIFY(hotkeys.systemSettings.isEmpty());
}

void DockModelTest::hotkeys_roundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    settings.hotkeys.toggleDock = QStringLiteral("Ctrl+Alt+D");
    settings.hotkeys.launchPad = QStringLiteral("Ctrl+Shift+F5");
    settings.hotkeys.toggleWidgets.clear();
    settings.hotkeys.toggleDesktopIcons = QStringLiteral("Meta+I");
    settings.hotkeys.powerMenu = QStringLiteral("Ctrl+Alt+P");
    settings.hotkeys.systemSettings = QStringLiteral("Ctrl+Alt+S");
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));

    // 写出的 7 个键必须齐全：缺键会让「禁用」与「没配过」混在一起
    const QJsonObject saved = readHotkeysObject(path);
    QCOMPARE(saved.size(), qsizetype{7});
    // 第 7 个动作必须真的参与读写：只断言「有 7 个键」时，插一个空串也能通过
    QCOMPARE(saved.value(QStringLiteral("openSettings")).toString(), QStringLiteral("Alt+T"));
    QCOMPARE(saved.value(QStringLiteral("toggleDock")).toString(), QStringLiteral("Ctrl+Alt+D"));
    QVERIFY(saved.contains(QStringLiteral("powerMenu")));
    QVERIFY(saved.contains(QStringLiteral("systemSettings")));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    const my_dock::core::HotkeySettings hotkeys = reloaded.settings().hotkeys;
    QCOMPARE(hotkeys.toggleDock, QStringLiteral("Ctrl+Alt+D"));
    QCOMPARE(hotkeys.launchPad, QStringLiteral("Ctrl+Shift+F5"));
    QVERIFY(hotkeys.toggleWidgets.isEmpty());
    QCOMPARE(hotkeys.toggleDesktopIcons, QStringLiteral("Meta+I"));
    QCOMPARE(hotkeys.powerMenu, QStringLiteral("Ctrl+Alt+P"));
    QCOMPARE(hotkeys.systemSettings, QStringLiteral("Ctrl+Alt+S"));
}

void DockModelTest::hotkeys_legacyFileUsesDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"autoHide":false},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings defaults;
    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    QCOMPARE(hotkeys.toggleDock, defaults.toggleDock);
    QCOMPARE(hotkeys.launchPad, defaults.launchPad);
    QCOMPARE(hotkeys.toggleWidgets, defaults.toggleWidgets);
    QCOMPARE(hotkeys.toggleDesktopIcons, defaults.toggleDesktopIcons);
    QVERIFY(hotkeys.powerMenu.isEmpty());
    QVERIFY(hotkeys.systemSettings.isEmpty());
}

void DockModelTest::hotkeys_emptyTextStaysDisabled()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 空串是「用户主动清空」，不能当成缺键再补默认值
    file.write(
        R"({"version":1,"settings":{"hotkeys":{"toggleDock":"","launchPad":"","toggleWidgets":"","toggleDesktopIcons":"","powerMenu":"","systemSettings":""}},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    QVERIFY(hotkeys.toggleDock.isEmpty());
    QVERIFY(hotkeys.launchPad.isEmpty());
    QVERIFY(hotkeys.toggleWidgets.isEmpty());
    QVERIFY(hotkeys.toggleDesktopIcons.isEmpty());
    QVERIFY(hotkeys.powerMenu.isEmpty());
    QVERIFY(hotkeys.systemSettings.isEmpty());
}

void DockModelTest::hotkeys_invalidTextIsDisabled()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // launchPad 故意用非默认组合（Ctrl+Alt+K）：只有这样才能区分「合法值保留」与「回落默认」
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"hotkeys":{"toggleDock":"NotAKey","launchPad":"Ctrl+Alt+K","powerMenu":"AlsoNotAKey"}},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    // 解析不出来 → 禁用（空串），绝不能变成默认值：那会静默注册用户没选的系统级热键
    QVERIFY2(hotkeys.toggleDock.isEmpty(), qPrintable(hotkeys.toggleDock));
    QVERIFY(hotkeys.powerMenu.isEmpty());
    // 合法值原样保留
    QCOMPARE(hotkeys.launchPad, QStringLiteral("Ctrl+Alt+K"));

    // 落盘后读回也必须是空串（禁用），而不是默认值
    QVERIFY2(model.save(&error), qPrintable(error));
    const QJsonObject saved = readHotkeysObject(path);
    QVERIFY2(saved.value(QStringLiteral("toggleDock")).toString().isEmpty(),
             qPrintable(saved.value(QStringLiteral("toggleDock")).toString()));
    QCOMPARE(saved.value(QStringLiteral("launchPad")).toString(), QStringLiteral("Ctrl+Alt+K"));
}

void DockModelTest::hotkeys_unknownAndWrongTypedKeysIgnored()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"hotkeys":{"unknownAction":"Alt+X","toggleDock":"Ctrl+F9","toggleWidgets":123,"launchPad":"  Alt+Shift+Q  "}},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings defaults;
    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    QCOMPARE(hotkeys.toggleDock, QStringLiteral("Ctrl+F9"));
    // 类型不符按缺键处理 → 默认值
    QCOMPARE(hotkeys.toggleWidgets, defaults.toggleWidgets);
    // 首尾空白被去掉
    QCOMPARE(hotkeys.launchPad, QStringLiteral("Alt+Shift+Q"));
}

void DockModelTest::hotkeys_normalizesOnWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    settings.hotkeys.toggleDock = QStringLiteral("  Ctrl+Shift+F5  ");
    settings.hotkeys.launchPad = QStringLiteral("NotAKey");
    model.setSettings(settings);

    // setSettings() 当场归一化：带空白 → 去掉；解析不了 → 禁用（空串，不是默认值）
    QCOMPARE(model.settings().hotkeys.toggleDock, QStringLiteral("Ctrl+Shift+F5"));
    QVERIFY2(model.settings().hotkeys.launchPad.isEmpty(),
             qPrintable(model.settings().hotkeys.launchPad));

    QVERIFY2(model.save(&error), qPrintable(error));
    const QJsonObject saved = readHotkeysObject(path);
    QCOMPARE(saved.value(QStringLiteral("toggleDock")).toString(), QStringLiteral("Ctrl+Shift+F5"));
    QVERIFY2(saved.value(QStringLiteral("launchPad")).toString().isEmpty(),
             qPrintable(saved.value(QStringLiteral("launchPad")).toString()));
}

void DockModelTest::hotkeys_normalizesModifierOrderAndCase()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    // 用户手改配置时常见的小写、乱序写法
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(
        R"({"version":1,"settings":{"hotkeys":{"toggleDock":"shift+ctrl+f5","launchPad":"win+shift+space","toggleWidgets":"delete","powerMenu":"ctrl+enter","systemSettings":"alt+backtab"}},"items":[{"id":"notepad","name":"记事本","class":"app","target":"C:/Windows/notepad.exe"}]})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    const my_dock::core::HotkeySettings hotkeys = model.settings().hotkeys;
    QCOMPARE(hotkeys.toggleDock, QStringLiteral("Ctrl+Shift+F5"));
    // Windows 键（Super）在 PortableText 里写成 Meta
    QCOMPARE(hotkeys.launchPad, QStringLiteral("Shift+Meta+Space"));
    // 前导 token 必须是修饰键，所以 "delete" 只能作为键；单独一个键也是合法快捷键
    QCOMPARE(hotkeys.toggleWidgets, QStringLiteral("Del"));
    // Enter 与 Return 是同一个 VK_RETURN，统一折成 Return（否则同一热键有两种落盘写法）
    QCOMPARE(hotkeys.powerMenu, QStringLiteral("Ctrl+Return"));
    // Backtab 等价于 Shift+Tab（VK_TAB + MOD_SHIFT），统一折成 Shift+Tab
    QCOMPARE(hotkeys.systemSettings, QStringLiteral("Alt+Shift+Tab"));
}

void DockModelTest::settings_layoutPreferencesRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    // 悬停放大默认 60%，上限 100%
    QCOMPARE(settings.magnifyPercent, 60);
    settings.iconSize = 64;
    settings.iconSpacing = 5;
    settings.mainAxisPadding = 24;
    settings.magnifyPercent = 85;
    settings.hideDelayMs = 900;
    settings.showRunDot = false;
    settings.showHoverPreview = false;
    settings.hideItemNames = true;
    model.setSettings(settings);
    QVERIFY2(model.save(&error), qPrintable(error));

    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().iconSize, 64);
    QCOMPARE(reloaded.settings().iconSpacing, 5);
    QCOMPARE(reloaded.settings().mainAxisPadding, 24);
    QCOMPARE(reloaded.settings().magnifyPercent, 85);
    QCOMPARE(reloaded.settings().hideDelayMs, 900);
    QVERIFY(!reloaded.settings().showRunDot);
    QVERIFY(!reloaded.settings().showHoverPreview);
    QVERIFY(reloaded.settings().hideItemNames);
}

void DockModelTest::settings_layoutPreferencesClamped()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"items":[{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"iconSize":999,"iconSpacing":-4,
        "mainAxisPadding":999,"magnifyPercent":999,"hideDelayMs":-1}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().iconSize, 96);
    QCOMPARE(model.settings().iconSpacing, -1);  // -4 夹到「跟随皮肤」哨兵
    QCOMPARE(model.settings().mainAxisPadding, 96);
    QCOMPARE(model.settings().magnifyPercent, 100);  // 999 夹到上限 100（2.0 倍）
    QCOMPARE(model.settings().hideDelayMs, 0);
}
void DockModelTest::settings_layoutPreferencesNormalizedOnWrite()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));

    my_dock::core::DockSettings settings = model.settings();
    settings.iconSize = 4;          // 低于下界 16
    settings.iconSpacing = 500;     // 高于上界 32
    settings.mainAxisPadding = -9;  // 低于下界 -1（跟随皮肤）
    settings.magnifyPercent = 999;  // 高于上界 100
    settings.hideDelayMs = -1;      // 低于下界 0
    model.setSettings(settings);
    QCOMPARE(model.settings().iconSize, 16);
    QCOMPARE(model.settings().iconSpacing, 32);
    QCOMPARE(model.settings().mainAxisPadding, -1);
    QCOMPARE(model.settings().magnifyPercent, 100);
    QCOMPARE(model.settings().hideDelayMs, 0);

    QVERIFY2(model.save(&error), qPrintable(error));
    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().iconSize, 16);
    QCOMPARE(reloaded.settings().iconSpacing, 32);
}

void DockModelTest::settings_renderFpsSnappedToAllowedLevels()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // 新装默认 60 帧/秒
    QCOMPARE(model.settings().renderFps, 60);

    // 手改配置到非四档的值：读取时吸附到最近档位（100 → 90，离 90 比 120 近）
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"items":[],"settings":{"renderFps":100}})");
    file.close();
    my_dock::core::DockModel loaded(path);
    QVERIFY2(loaded.load(&error), qPrintable(error));
    QCOMPARE(loaded.settings().renderFps, 90);

    // setSettings() 同样吸附：低于下界的 5 收到 30，高于上界的 500 收到 120
    my_dock::core::DockSettings settings = loaded.settings();
    settings.renderFps = 5;
    loaded.setSettings(settings);
    QCOMPARE(loaded.settings().renderFps, 30);
    settings = loaded.settings();
    settings.renderFps = 500;
    loaded.setSettings(settings);
    QCOMPARE(loaded.settings().renderFps, 120);

    // 落盘后重新读回仍然是四档之一，不会把 500 写进配置文件
    QVERIFY2(loaded.save(&error), qPrintable(error));
    my_dock::core::DockModel reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.settings().renderFps, 120);
}
void DockModelTest::renderFpsLevels_snapHandlesTiesAndExtremes()
{
    // 档位表顺序即设置窗口下拉顺序
    const std::array<qint32, 4>& levels = my_dock::core::renderFpsLevels();
    QCOMPARE(levels.size(), qsizetype{4});
    QCOMPARE(levels.at(0), 30);
    QCOMPARE(levels.at(1), 60);
    QCOMPARE(levels.at(2), 90);
    QCOMPARE(levels.at(3), 120);

    // 四档原样返回
    QCOMPARE(my_dock::core::snapRenderFps(30), 30);
    QCOMPARE(my_dock::core::snapRenderFps(60), 60);
    QCOMPARE(my_dock::core::snapRenderFps(90), 90);
    QCOMPARE(my_dock::core::snapRenderFps(120), 120);

    // 等距取较低档：45 / 75 / 105 分别落回 30 / 60 / 90
    QCOMPARE(my_dock::core::snapRenderFps(45), 30);
    QCOMPARE(my_dock::core::snapRenderFps(75), 60);
    QCOMPARE(my_dock::core::snapRenderFps(105), 90);

    // 手改配置的极值：不能因为 qint32 减法溢出而返回错误档位
    QCOMPARE(my_dock::core::snapRenderFps(std::numeric_limits<qint32>::min()), 30);
    QCOMPARE(my_dock::core::snapRenderFps(std::numeric_limits<qint32>::max()), 120);
    QCOMPARE(my_dock::core::snapRenderFps(0), 30);
}

void DockModelTest::load_migratesVersion1Config()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"items":[{"id":"calc","name":"计算器","class":"app",
        "target":"C:/Windows/System32/calc.exe"},{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"edge":"right"}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // v1 的默认边是右侧，升级后必须回到底部
    QCOMPARE(model.settings().edge, Qt::BottomEdge);
    // 计算器已收进应用中心：升级时从 dock 移除，记事本保留
    QCOMPARE(model.items().size(), qsizetype{1});
    QCOMPARE(model.items().at(0).id, QStringLiteral("notepad"));
}
void DockModelTest::load_migratesVersion1MagnifyDefault()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"items":[{"id":"calc","name":"计算器","class":"app",
        "target":"C:/Windows/System32/calc.exe"},{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"edge":"right","magnifyPercent":25}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // v1→v2：默认边回到底部，计算器条目被移除
    QCOMPARE(model.settings().edge, Qt::BottomEdge);
    QCOMPARE(model.items().size(), qsizetype{1});
    QCOMPARE(model.items().at(0).id, QStringLiteral("notepad"));
    // v2→v3：旧默认放大 25% 抬到新默认 60%
    QCOMPARE(model.settings().magnifyPercent, 60);
    // 两段迁移都跑完后立刻写回当前版本号，下次启动不再重跑
    QCOMPARE(readConfigVersion(path), 4);
}

void DockModelTest::load_migratesVersion2MagnifyDefault()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":2,"items":[{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"magnifyPercent":25}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(model.settings().magnifyPercent, 60);
    QCOMPARE(readConfigVersion(path), 4);
}

void DockModelTest::load_keepsVersion2CustomMagnify()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":2,"items":[{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"magnifyPercent":30}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // 只有「旧默认值 25」是迁移信号：30 是用户自己调的，保持不动
    QCOMPARE(model.settings().magnifyPercent, 30);
}

void DockModelTest::load_keepsVersion3ExplicitMagnify()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":3,"items":[{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"magnifyPercent":25}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    // v3 之后 25% 已经可能是用户的显式选择，不能再被当成旧默认值改写
    QCOMPARE(model.settings().magnifyPercent, 25);
    // 这份配置没有任何需要迁移的内容（没有旧默认边、没有列表菜单旧图标），
    // 所以不会触发「迁移后立刻写回」：文件里的版本号维持 3，等下次保存才升到当前版本
    QCOMPARE(readConfigVersion(path), 3);
}

void DockModelTest::load_legacyWithoutMagnifyKeyUsesNewDefault()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).absoluteFilePath(QStringLiteral("dock.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // 旧配置根本没有 magnifyPercent 字段：读出来就是新默认值，不需要迁移
    file.write(R"({"version":2,"items":[{"id":"notepad","name":"记事本","class":"app",
        "target":"C:/Windows/notepad.exe"}],"settings":{"autoHide":false}})");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QVERIFY(!model.settings().autoHide);
    QCOMPARE(model.settings().magnifyPercent, 60);
}

void DockModelTest::withDefaultsIfEmpty_restoresOnlyWhenEmpty()
{
    // 非空：原样返回，不偷偷补默认条目
    my_dock::core::DockItem item;
    item.id = QStringLiteral("user-app");
    item.name = QStringLiteral("用户程序");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    const QList<my_dock::core::DockItem> kept =
        my_dock::core::DockModel::withDefaultsIfEmpty({item});
    QCOMPARE(kept.size(), static_cast<qsizetype>(1));
    QCOMPARE(kept.first().id, QStringLiteral("user-app"));

    // 空：恢复默认图标集（数量与 defaultItems 一致）
    const QList<my_dock::core::DockItem> restored =
        my_dock::core::DockModel::withDefaultsIfEmpty({});
    const QList<my_dock::core::DockItem> expected = my_dock::core::DockModel::defaultItems();
    QVERIFY(!restored.isEmpty());
    QCOMPARE(restored.size(), expected.size());
    // 逐条比 id：只比长度的话，返回了"另一套同长度条目"也不会被发现
    for (qsizetype index = 0; index < expected.size(); ++index)
    {
        QCOMPARE(restored.at(index).id, expected.at(index).id);
    }
}
void DockModelTest::save_refusesAfterFailedLoad()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("dock.json"));

    // 写一个损坏的配置：load() 会失败
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{ this is not json");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    QVERIFY(!error.isEmpty());

    // 读失败后 save() 必须拒绝，且不覆盖原文件
    error.clear();
    QVERIFY(!model.save(&error));
    QVERIFY(!error.isEmpty());

    QFile reread(path);
    QVERIFY(reread.open(QIODevice::ReadOnly));
    QCOMPARE(reread.readAll(), QByteArray("{ this is not json"));
}

void DockModelTest::load_rejectsNonObjectRoot()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("dock.json"));

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("[]");
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    // 合法 JSON 但不是对象：报「根节点必须是对象」，而不是「解析失败 no error」
    QVERIFY2(error.contains(QStringLiteral("根节点必须是对象")), qPrintable(error));
}

void DockModelTest::load_rejectsOversizeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("dock.json"));

    // 9 MiB > 8 MiB 上限：只写足够大的内容，不构造合法 JSON
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    const QByteArray chunk(1024 * 1024, 'x');
    for (qint32 i = 0; i < 9; ++i)
    {
        file.write(chunk);
    }
    file.close();

    my_dock::core::DockModel model(path);
    QString error;
    QVERIFY(!model.load(&error));
    QVERIFY2(error.contains(QStringLiteral("配置文件过大")), qPrintable(error));
}
QTEST_GUILESS_MAIN(DockModelTest)

#include "tst_dockmodel.moc"
