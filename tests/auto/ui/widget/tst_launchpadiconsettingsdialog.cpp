/**
 * @file   tst_launchpadiconsettingsdialog.cpp
 * @brief  启动台「图标设置」：字段回填、目标校验、两个图标出口与保存信号。
 *
 * @details
 * 覆盖五条容易回归的约定：
 * - 构造后预览 / 路径 / 名称与入参一致（用户第一眼看到的就是条目现状）；
 * - 手输不存在的路径 → 禁用「保存」并显示红色提示，禁用态点击不发信号；
 * - 「修正图标」在只有单个图标的 exe 上直接回填 `iconIndex = 0`（多图标会弹选择器，
 *   无头环境点不动，因此按候选清单挑一个单图标目标，挑不到就 QSKIP）；
 * - 「选择图标」把 `iconPath` 换成内置资源路径并把 `iconIndex` 复位为 -1；
 * - 「保存」发出 `itemAccepted` 且字段正确；
 * - 目标是 `.lnk` 时，`iconIndex` 按解析后的目标路径取图标，预览与直接编辑目标 exe 一致；
 * - `iconPath` 指向 `.lnk` 时，预览与直接把 `.lnk` 当目标一致（都走无叠加取图）。
 * 文件选择框依赖用户输入，不在用例里触发。默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

#include "TestShortcut.hpp"
#include "launcher/LaunchPadItem.hpp"
#include "render/SkinLoader.hpp"
#include "ui/dialogs/IconPickerDialog.hpp"
#include "ui/launchpad/LaunchPadIconSettingsDialog.hpp"
#include "win/shell/ShellIcons.hpp"

namespace
{
/**
 * @brief 按文字找对话框里的按钮。
 * @param dialog 目标对话框。
 * @param text 按钮文字。
 * @return 找到返回按钮指针，否则 nullptr。
 */
QPushButton* findButton(QWidget* dialog, const QString& text)
{
    for (QPushButton* button : dialog->findChildren<QPushButton*>())
    {
        if (button->text() == text)
        {
            return button;
        }
    }
    return nullptr;
}

/**
 * @brief 按对象名取对话框里的标签。
 * @param dialog 目标对话框。
 * @param objectName 对象名（`preview` / `itemName` / `hint`）。
 * @return 找到返回标签指针，否则 nullptr。
 */
QLabel* findLabel(QWidget* dialog, const QString& objectName)
{
    return dialog->findChild<QLabel*>(objectName);
}

/**
 * @brief 造一个指向给定目标的条目。
 * @param target 启动目标。
 * @return 只填了 id / name / target 的条目，iconIndex 为默认的 -1。
 */
my_dock::launcher::LaunchPadItem makeItem(const QString& target)
{
    my_dock::launcher::LaunchPadItem item;
    item.id = QStringLiteral("lp-icon01");
    item.name = QStringLiteral("记事本");
    item.target = target;
    return item;
}

/**
 * @brief 在临时目录里造一个空文件（只为「目标存在」这一条校验服务）。
 * @param dir 临时目录。
 * @param name 文件名。
 * @return 绝对路径；创建失败返回空串。
 */
QString touchFile(const QTemporaryDir& dir, const QString& name)
{
    const QString path = QDir(dir.path()).absoluteFilePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return {};
    }
    file.close();
    return QDir::toNativeSeparators(path);
}

/**
 * @brief 找一个「只有一个图标」的系统可执行文件。
 * @return 绝对路径；找不到返回空串。
 * @note 本机 notepad.exe（Windows 11 24H2）带 4 个图标，点「修正图标」会弹选择器；
 *       「只有一个就直接回填」这条路径需要一个单图标目标，因此按候选清单逐个探测，
 *       一个都没有时用例 QSKIP 而不是判过。
 */
QString singleIconExecutable()
{
    const QString root = qEnvironmentVariable("SystemRoot");
    if (root.isEmpty())
    {
        return {};
    }
    const QStringList names = {QStringLiteral("notepad.exe"), QStringLiteral("cmd.exe"),
                               QStringLiteral("charmap.exe"), QStringLiteral("msinfo32.exe"),
                               QStringLiteral("perfmon.exe"), QStringLiteral("resmon.exe")};
    for (const QString& name : names)
    {
        const QString path = QDir::toNativeSeparators(root + QStringLiteral("/System32/") + name);
        if (!QFileInfo::exists(path))
        {
            continue;
        }
        if (my_dock::win::shellIconCount(path) == 1)
        {
            return path;
        }
    }
    return {};
}
}  // namespace

/**
 * @brief 启动台图标设置对话框用例。
 */
class LaunchPadIconSettingsDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 构造后预览有内容，路径与名称等于入参。
     */
    void construct_showsItemFields();

    /**
     * @brief 目标非法时禁用「保存」并显示提示；改回合法后恢复。
     */
    void invalidTarget_disablesSave();

    /**
     * @brief 单图标目标：点「修正图标」直接回填索引 0，且不弹选择器。
     */
    void fixIcon_singleIconTarget_setsIndexZero();

    /**
     * @brief 「选择图标」写入内置资源路径并把索引复位为 -1。
     */
    void chooseBuiltinIcon_setsResourcePathAndResetsIndex();

    /**
     * @brief 「保存」发出 itemAccepted、字段正确并 accept。
     */
    void save_emitsAcceptedItem();

    /**
     * @brief 名称输入框可编辑：改名字后保存，交回的条目带着新名字。
     */
    void nameIsEditable_andSaved();

    /**
     * @brief 目标是 .lnk 且带 iconIndex：预览与直接对目标 exe 取同一索引一致。
     */
    void shortcutTargetWithIconIndex_previewMatchesResolvedTarget();

    /**
     * @brief iconPath 指向 .lnk：预览与把该 .lnk 当目标一致（都走无叠加取图）。
     */
    void shortcutIconPath_previewMatchesShortcutTarget();
};

void LaunchPadIconSettingsDialogTest::construct_showsItemFields()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = touchFile(dir, QStringLiteral("demo.exe"));
    QVERIFY(!target.isEmpty());

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog dialog(makeItem(target), skin, nullptr);

    QLineEdit* path = dialog.findChild<QLineEdit*>(QStringLiteral("targetPath"));
    QVERIFY2(path != nullptr, "dialog has no path editor");
    QCOMPARE(path->text(), target);
    QVERIFY2(!path->isReadOnly(), "path must be editable");

    QLineEdit* name = dialog.findChild<QLineEdit*>(QStringLiteral("itemName"));
    QVERIFY2(name != nullptr, "dialog has no name editor");
    QCOMPARE(name->text(), QStringLiteral("记事本"));

    QLabel* preview = findLabel(&dialog, QStringLiteral("preview"));
    QVERIFY2(preview != nullptr, "dialog has no preview label");
    QVERIFY2(!preview->pixmap().isNull(), "preview must show something even without an icon");
    QVERIFY2(preview->width() >= 128 && preview->width() <= 160,
             "preview side must stay inside 128..160");
}

void LaunchPadIconSettingsDialogTest::invalidTarget_disablesSave()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = touchFile(dir, QStringLiteral("demo.exe"));
    QVERIFY(!target.isEmpty());

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog dialog(makeItem(target), skin, nullptr);

    QLineEdit* path = dialog.findChild<QLineEdit*>(QStringLiteral("targetPath"));
    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QLabel* hint = findLabel(&dialog, QStringLiteral("hint"));
    QVERIFY(path != nullptr && save != nullptr && hint != nullptr);
    QVERIFY2(save->isEnabled(), "existing file target must be saveable");
    QVERIFY2(hint->isHidden(), "valid target must not show the hint");

    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadIconSettingsDialog::itemAccepted);
    path->setText(QStringLiteral("Z:/definitely-not-here/app.exe"));
    QVERIFY2(!save->isEnabled(), "missing path must disable save");
    QVERIFY2(!hint->isHidden(), "missing path must show the red hint");
    QVERIFY2(!hint->text().isEmpty(), "hint must explain what is wrong");
    // 禁用态点击不发信号，也不会关掉对话框
    save->click();
    QCOMPARE(spy.count(), 0);
    QCOMPARE(dialog.result(), int(QDialog::Rejected));

    path->setText(target);
    QVERIFY2(save->isEnabled(), "restoring a valid target must re-enable save");
    QVERIFY2(hint->isHidden(), "valid target must hide the hint again");

    // 网址同样算合法目标（启动台条目可以直接是链接）
    path->setText(QStringLiteral("https://example.com/"));
    QVERIFY2(save->isEnabled(), "http url must be saveable");

    // 目录目标同样可保存：落盘层的判据是「存在的绝对路径」而不是「存在的文件」，
    // 这里必须与它一致，否则给「打开某个文件夹」的条目换图标时会被判非法
    path->setText(QDir::toNativeSeparators(dir.path()));
    QVERIFY2(save->isEnabled(), "existing directory target must be saveable");
}

void LaunchPadIconSettingsDialogTest::fixIcon_singleIconTarget_setsIndexZero()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const QString exe = singleIconExecutable();
    if (exe.isEmpty())
    {
        QSKIP("找不到只有一个图标的系统可执行文件");
    }

    my_dock::launcher::LaunchPadItem item = makeItem(exe);
    item.iconIndex = 7;  // 用一个越界值，确认回填真的发生了
    item.iconPath = QStringLiteral("C:/stale/icon.png");
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog dialog(item, skin, nullptr);

    QPushButton* fix = findButton(&dialog, QStringLiteral("修正图标"));
    QVERIFY2(fix != nullptr, "dialog has no fix-icon button");
    fix->click();

    // 只有一个图标时不该再弹选择器
    QVERIFY2(dialog.findChild<my_dock::ui::IconPickerDialog*>() == nullptr,
             "single icon target must not open the picker");
    QCOMPARE(dialog.editedItem().iconIndex, qint32(0));
    QVERIFY2(dialog.editedItem().iconPath.isEmpty(),
             "fixing the icon must drop the custom icon path");
}

void LaunchPadIconSettingsDialogTest::chooseBuiltinIcon_setsResourcePathAndResetsIndex()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = touchFile(dir, QStringLiteral("demo.exe"));
    QVERIFY(!target.isEmpty());

    my_dock::launcher::LaunchPadItem item = makeItem(target);
    item.iconIndex = 3;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog dialog(item, skin, nullptr);

    QPushButton* pick = findButton(&dialog, QStringLiteral("选择图标"));
    QVERIFY2(pick != nullptr, "dialog has no pick-icon button");
    pick->click();

    auto* picker = dialog.findChild<my_dock::ui::IconPickerDialog*>();
    QVERIFY2(picker != nullptr, "pick-icon must open the builtin icon picker");
    const QList<QToolButton*> cells =
        picker->findChildren<QToolButton*>(QStringLiteral("iconCell"));
    QVERIFY2(!cells.isEmpty(), "builtin icon library must not be empty");
    cells.first()->click();
    QPushButton* confirm = findButton(picker, QStringLiteral("确定"));
    QVERIFY2(confirm != nullptr, "picker has no confirm button");
    confirm->click();

    const my_dock::launcher::LaunchPadItem edited = dialog.editedItem();
    QVERIFY2(edited.iconPath.startsWith(QStringLiteral(":/icons/ui/")),
             "builtin icon must be stored as a resource path");
    QVERIFY2(edited.iconPath.endsWith(QStringLiteral(".svg")), "builtin icons are svg resources");
    QCOMPARE(edited.iconIndex, qint32(-1));
}

void LaunchPadIconSettingsDialogTest::save_emitsAcceptedItem()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = touchFile(dir, QStringLiteral("first.exe"));
    const QString second = touchFile(dir, QStringLiteral("second.exe"));
    QVERIFY(!first.isEmpty() && !second.isEmpty());

    my_dock::launcher::LaunchPadItem item = makeItem(first);
    item.iconPath = QStringLiteral(":/icons/ui/apps.svg");
    item.iconIndex = -1;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog dialog(item, skin, nullptr);

    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadIconSettingsDialog::itemAccepted);
    QVERIFY2(spy.isValid(), "itemAccepted parameter type must be a registered metatype");

    QLineEdit* path = dialog.findChild<QLineEdit*>(QStringLiteral("targetPath"));
    QVERIFY(path != nullptr);
    path->setText(second);

    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY2(save != nullptr, "dialog has no save button");
    save->click();

    QCOMPARE(spy.count(), 1);
    const my_dock::launcher::LaunchPadItem emitted =
        spy.at(0).at(0).value<my_dock::launcher::LaunchPadItem>();
    QCOMPARE(emitted.target, second);
    QCOMPARE(emitted.iconPath, item.iconPath);
    QCOMPARE(emitted.iconIndex, item.iconIndex);
    QCOMPARE(emitted.id, item.id);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void LaunchPadIconSettingsDialogTest::nameIsEditable_andSaved()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString target = touchFile(dir, QStringLiteral("demo.exe"));
    my_dock::ui::LaunchPadIconSettingsDialog dialog(makeItem(target), my_dock::render::SkinSpec{});
    dialog.show();
    QTest::qWait(20);

    QLineEdit* name = dialog.findChild<QLineEdit*>(QStringLiteral("itemName"));
    QVERIFY2(name != nullptr, "name editor missing");
    QVERIFY2(!name->isReadOnly(), "name editor must accept input");

    name->setText(QStringLiteral("我的记事本"));
    QCOMPARE(dialog.editedItem().name, QStringLiteral("我的记事本"));

    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadIconSettingsDialog::itemAccepted);
    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY(save != nullptr);
    save->click();
    QCOMPARE(spy.count(), 1);
    const auto emitted = spy.takeFirst().at(0).value<my_dock::launcher::LaunchPadItem>();
    QCOMPARE(emitted.name, QStringLiteral("我的记事本"));
    QCOMPARE(emitted.target, target);
}

void LaunchPadIconSettingsDialogTest::shortcutTargetWithIconIndex_previewMatchesResolvedTarget()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const QString root = qEnvironmentVariable("SystemRoot");
    const QString exe = QDir(root).filePath(QStringLiteral("System32/notepad.exe"));
    if (root.isEmpty() || !QFileInfo(exe).isFile())
    {
        QSKIP("本机没有 System32\\notepad.exe");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString shortcut =
        my_dock::test::createShortcut(exe, dir.filePath(QStringLiteral("resolved.LNK")));
    if (shortcut.isEmpty())
    {
        QSKIP("无法创建 .lnk（COM 或安全软件限制）");
    }

    // 同一份 exe：一个条目直接指向它，另一个指向 .lnk 但写了目标里的图标索引。
    // .lnk 自己不带图标资源，预览必须按 iconSourcePath() 解析后的路径取图标，
    // 否则会掉到「默认图标」分支，与直接编辑 exe 的预览不一致。
    my_dock::launcher::LaunchPadItem viaShortcut = makeItem(shortcut);
    viaShortcut.iconIndex = 0;
    my_dock::launcher::LaunchPadItem viaTarget = makeItem(exe);
    viaTarget.iconIndex = 0;

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog shortcutDialog(viaShortcut, skin, nullptr);
    my_dock::ui::LaunchPadIconSettingsDialog targetDialog(viaTarget, skin, nullptr);
    shortcutDialog.show();
    targetDialog.show();
    QTest::qWait(20);

    QLabel* shortcutPreview = findLabel(&shortcutDialog, QStringLiteral("preview"));
    QLabel* targetPreview = findLabel(&targetDialog, QStringLiteral("preview"));
    QVERIFY2(shortcutPreview != nullptr && targetPreview != nullptr, "preview label missing");
    QVERIFY2(!shortcutPreview->pixmap().isNull(), "shortcut preview must not be empty");
    QVERIFY2(!targetPreview->pixmap().isNull(), "target preview must not be empty");
    QCOMPARE(shortcutPreview->pixmap().toImage(), targetPreview->pixmap().toImage());
}

void LaunchPadIconSettingsDialogTest::shortcutIconPath_previewMatchesShortcutTarget()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const QString root = qEnvironmentVariable("SystemRoot");
    const QString exe = QDir(root).filePath(QStringLiteral("System32/notepad.exe"));
    if (root.isEmpty() || !QFileInfo(exe).isFile())
    {
        QSKIP("本机没有 System32\\notepad.exe");
    }

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString shortcut =
        my_dock::test::createShortcut(exe, dir.filePath(QStringLiteral("custom.LNK")));
    if (shortcut.isEmpty())
    {
        QSKIP("无法创建 .lnk（COM 或安全软件限制）");
    }

    // 把 .lnk 当自定义图标路径：QIcon 解不出 .lnk，必须与「目标就是该 .lnk」走同一条
    // 无叠加取图路径，否则会掉到内置兜底图标，预览与实际图标不一致。
    my_dock::launcher::LaunchPadItem customIcon = makeItem(QString());
    customIcon.iconPath = shortcut;
    my_dock::launcher::LaunchPadItem asTarget = makeItem(shortcut);

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::LaunchPadIconSettingsDialog customDialog(customIcon, skin, nullptr);
    my_dock::ui::LaunchPadIconSettingsDialog targetDialog(asTarget, skin, nullptr);
    customDialog.show();
    targetDialog.show();
    QTest::qWait(20);

    QLabel* customPreview = findLabel(&customDialog, QStringLiteral("preview"));
    QLabel* targetPreview = findLabel(&targetDialog, QStringLiteral("preview"));
    QVERIFY2(customPreview != nullptr && targetPreview != nullptr, "preview label missing");
    QVERIFY2(!customPreview->pixmap().isNull(), "custom icon preview must not be empty");
    QVERIFY2(!targetPreview->pixmap().isNull(), "shortcut target preview must not be empty");
    QCOMPARE(customPreview->pixmap().toImage(), targetPreview->pixmap().toImage());
}

QTEST_MAIN(LaunchPadIconSettingsDialogTest)
#include "tst_launchpadiconsettingsdialog.moc"
