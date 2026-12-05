/**
 * @file   tst_iconsettingsdialog.cpp
 * @brief  「图标设置」对话框的导出契约用例。
 *
 * @details 覆盖三条容易回归的约定：
 *          - 未修改时 `edited*()` 必须原样返回入参（调用方据此判断「无需落盘」）；
 *          - 「修正图标」清空 `iconPath`，回到系统图标；
 *          - 「保存」走 accept，取消走 reject。
 *          文件选择框依赖用户输入，不在用例里触发。
 * @note 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QFile>
#include <QImage>
#include <QPushButton>
#include <QTemporaryDir>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "ui/common/IconFile.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "win/shell/IconLoader.hpp"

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
}  // namespace

/**
 * @brief 图标设置对话框用例。
 */
class IconSettingsDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 未修改时导出的三个字段必须与入参一致。
     */
    void accessors_returnInput();

    /**
     * @brief 「修正图标」应清空自定义图标路径。
     */
    void resetIcon_clearsIconPath();

    /**
     * @brief 「保存」返回 Accepted。
     */
    void save_acceptsDialog();

    /**
     * @brief 右上角「×」走 reject，且导出字段仍是入参（取消不落盘）。
     */
    void close_rejectsDialog();

    /**
     * @brief Url 条目与带子条目的 Folder 不允许改目标（否则会丢 URI / 丢 children）。
     */
    void editTarget_disabledForProtectedItems();

    /**
     * @brief 候选图标文件的三分类：图片 / shell 图标源 / 拒绝。
     */
    void classifyIconFile_coversThreeKinds();
};

void IconSettingsDialogTest::accessors_returnInput()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockItem item;
    item.id = QStringLiteral("unit-icon");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.iconPath = QStringLiteral("C:/icons/custom.png");
    item.itemClass = my_dock::core::ItemClass::App;

    my_dock::ui::IconSettingsDialog dialog(item, loader, skin, nullptr);
    QCOMPARE(dialog.editedTarget(), item.target);
    QCOMPARE(dialog.editedIconPath(), item.iconPath);
    QCOMPARE(dialog.editedItemClass(), item.itemClass);
}

void IconSettingsDialogTest::resetIcon_clearsIconPath()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockItem item;
    item.id = QStringLiteral("unit-icon");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.iconPath = QStringLiteral("C:/icons/custom.png");
    item.itemClass = my_dock::core::ItemClass::App;

    my_dock::ui::IconSettingsDialog dialog(item, loader, skin, nullptr);
    QPushButton* resetButton = findButton(&dialog, QStringLiteral("修正图标"));
    QVERIFY2(resetButton != nullptr, "dialog has no reset button");
    resetButton->click();
    QVERIFY2(dialog.editedIconPath().isEmpty(), "reset must clear the custom icon path");
}

void IconSettingsDialogTest::save_acceptsDialog()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockItem item;
    item.id = QStringLiteral("unit-icon");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;

    my_dock::ui::IconSettingsDialog dialog(item, loader, skin, nullptr);
    QPushButton* saveButton = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY2(saveButton != nullptr, "dialog has no save button");
    // click() 走 accept()；用例不 exec()，因此不会阻塞
    saveButton->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void IconSettingsDialogTest::close_rejectsDialog()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockItem item;
    item.id = QStringLiteral("unit-icon");
    item.name = QStringLiteral("记事本");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.iconPath = QStringLiteral("C:/icons/custom.png");
    item.itemClass = my_dock::core::ItemClass::App;

    my_dock::ui::IconSettingsDialog dialog(item, loader, skin, nullptr);
    QPushButton* closeButton = findButton(&dialog, QStringLiteral("×"));
    QVERIFY2(closeButton != nullptr, "dialog has no close button");
    closeButton->click();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    // 取消不落盘：导出字段仍是入参
    QCOMPARE(dialog.editedTarget(), item.target);
    QCOMPARE(dialog.editedIconPath(), item.iconPath);
}

void IconSettingsDialogTest::editTarget_disabledForProtectedItems()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();

    my_dock::core::DockItem urlItem;
    urlItem.id = QStringLiteral("unit-url");
    urlItem.name = QStringLiteral("设置");
    urlItem.target = QStringLiteral("ms-settings:");
    urlItem.itemClass = my_dock::core::ItemClass::Url;
    {
        my_dock::ui::IconSettingsDialog dialog(urlItem, loader, skin, nullptr);
        QPushButton* editButton = findButton(&dialog, QStringLiteral("修改"));
        QVERIFY2(editButton != nullptr, "dialog has no edit button");
        QVERIFY2(!editButton->isEnabled(), "URL item must not allow changing its target");
    }

    my_dock::core::DockItem folderItem;
    folderItem.id = QStringLiteral("unit-folder");
    folderItem.name = QStringLiteral("工具箱");
    folderItem.itemClass = my_dock::core::ItemClass::Folder;
    my_dock::core::DockChildItem child;
    child.id = QStringLiteral("unit-child");
    child.name = QStringLiteral("记事本");
    child.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    folderItem.children.append(child);
    {
        my_dock::ui::IconSettingsDialog dialog(folderItem, loader, skin, nullptr);
        QPushButton* editButton = findButton(&dialog, QStringLiteral("修改"));
        QVERIFY2(editButton != nullptr, "dialog has no edit button");
        QVERIFY2(!editButton->isEnabled(),
                 "folder menu with children must not allow changing its target");
    }
}

void IconSettingsDialogTest::classifyIconFile_coversThreeKinds()
{
    // 真实可解码的图片
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString pngPath = QDir(dir.path()).absoluteFilePath(QStringLiteral("icon.png"));
    QImage image(4, 4, QImage::Format_ARGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(pngPath));
    QCOMPARE(my_dock::ui::classifyIconFile(pngPath), my_dock::ui::IconFileKind::Image);

    // shell 能提取图标的可执行文件（用临时文件，不依赖测试机上有哪个 exe）
    const QString exePath = QDir(dir.path()).absoluteFilePath(QStringLiteral("fake.exe"));
    QFile exe(exePath);
    QVERIFY(exe.open(QIODevice::WriteOnly));
    exe.write("MZ");
    exe.close();
    QCOMPARE(my_dock::ui::classifyIconFile(exePath), my_dock::ui::IconFileKind::ShellIcon);

    // 普通文本文件：既不是图片也提不出图标
    const QString txtPath = QDir(dir.path()).absoluteFilePath(QStringLiteral("note.txt"));
    QFile txt(txtPath);
    QVERIFY(txt.open(QIODevice::WriteOnly));
    txt.write("not an icon");
    txt.close();
    QCOMPARE(my_dock::ui::classifyIconFile(txtPath), my_dock::ui::IconFileKind::Rejected);

    // .url 是 shell 图标源（Internet 快捷方式）
    const QString urlPath = QDir(dir.path()).absoluteFilePath(QStringLiteral("link.url"));
    QFile url(urlPath);
    QVERIFY(url.open(QIODevice::WriteOnly));
    url.write("[InternetShortcut]\n");
    url.close();
    QCOMPARE(my_dock::ui::classifyIconFile(urlPath), my_dock::ui::IconFileKind::ShellIcon);

    // 细长图：KeepAspectRatio 会把缩放尺寸算成 0x64，必须夹到至少 1x1 才算合法图片
    const QString thinPath = QDir(dir.path()).absoluteFilePath(QStringLiteral("thin.png"));
    QImage thin(1, 2000, QImage::Format_ARGB32);
    thin.fill(Qt::blue);
    QVERIFY(thin.save(thinPath));
    QCOMPARE(my_dock::ui::classifyIconFile(thinPath), my_dock::ui::IconFileKind::Image);

    // 头部合法但正文被截断的 png：canRead() 会通过，必须靠真解码拦住
    const QByteArray pngBytes = [&pngPath]()
    {
        QFile file(pngPath);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }();
    QVERIFY(!pngBytes.isEmpty());
    const QString truncatedPath =
        QDir(dir.path()).absoluteFilePath(QStringLiteral("truncated.png"));
    QFile truncated(truncatedPath);
    QVERIFY(truncated.open(QIODevice::WriteOnly));
    truncated.write(pngBytes.left(pngBytes.size() / 2));
    truncated.close();
    QCOMPARE(my_dock::ui::classifyIconFile(truncatedPath), my_dock::ui::IconFileKind::Rejected);

    // 不存在的路径
    QCOMPARE(my_dock::ui::classifyIconFile(QString()), my_dock::ui::IconFileKind::Rejected);
}

QTEST_MAIN(IconSettingsDialogTest)
#include "tst_iconsettingsdialog.moc"
