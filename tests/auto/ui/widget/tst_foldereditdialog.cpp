/**
 * @file   tst_foldereditdialog.cpp
 * @brief  「添加 / 编辑子条目」对话框的导出契约用例。
 *
 * @details 覆盖四条容易回归的约定：
 *          - 编辑既有子条目时 `result()` 必须沿用原 id（右键动作按 id 回查模型）；
 *          - 名称与目标为空时不算有效输入（保存按钮禁用、`result().id` 为空）；
 *          - 选「分隔线」只看类型，名称与目标不参与校验；
 *          - 面板套了皮肤样式表与 `QFrame#panel` 外壳（不再是白底裸表单）。
 *          文件选择框依赖用户输入，不在用例里触发。
 * @note 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QComboBox>
#include <QFrame>
#include <QLineEdit>
#include <QPushButton>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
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

/**
 * @brief 找对话框里的「名称」与「目标」两个输入框。
 * @param dialog 目标对话框。
 * @param name 输出：名称输入框。
 * @param target 输出：目标输入框。
 * @note 两者在 buildPanel() 里按「名称 → 目标」顺序创建，`findChildren` 保持创建顺序。
 */
void findEdits(QWidget* dialog, QLineEdit** name, QLineEdit** target)
{
    const QList<QLineEdit*> edits = dialog->findChildren<QLineEdit*>();
    *name = edits.size() > 0 ? edits.at(0) : nullptr;
    *target = edits.size() > 1 ? edits.at(1) : nullptr;
}
}  // namespace

/**
 * @brief 子条目编辑对话框用例。
 */
class FolderEditDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /// 编辑既有子条目：字段回填、id 沿用、名称可改。
    void edit_keepsIdAndPrefillsFields();

    /// 新建：名称为空时无效；填好名称与目标后导出填充好的子条目。
    void add_validatesNameAndTarget();

    /// 选中「分隔线」只看类型：名称与目标不参与校验。
    void separator_needsNoNameOrTarget();

    /// 既有类型不在下拉里（历史配置）：保存按钮禁用，导出 id 为空。
    void unsupportedClass_disablesSave();

    /// 面板套了皮肤样式表，并带 `QFrame#panel` 外壳。
    void panel_usesSkinStyleSheet();
};

void FolderEditDialogTest::edit_keepsIdAndPrefillsFields()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockChildItem existing;
    existing.id = QStringLiteral("child-42");
    existing.name = QStringLiteral("旧名称");
    existing.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    existing.itemClass = my_dock::core::ItemClass::App;

    my_dock::ui::FolderEditDialog dialog(loader, skin, nullptr, &existing);
    QLineEdit* nameEdit = nullptr;
    QLineEdit* targetEdit = nullptr;
    findEdits(&dialog, &nameEdit, &targetEdit);
    QVERIFY(nameEdit != nullptr);
    QVERIFY(targetEdit != nullptr);
    QCOMPARE(nameEdit->text(), existing.name);
    QCOMPARE(targetEdit->text(), existing.target);
    QVERIFY(dialog.isInputValid());

    // 改名后导出：id 不变、名称是新的
    nameEdit->setText(QStringLiteral("新名称"));
    const my_dock::core::DockChildItem result = dialog.result();
    QCOMPARE(result.id, existing.id);
    QCOMPARE(result.name, QStringLiteral("新名称"));
    QCOMPARE(result.target, existing.target);
    QCOMPARE(result.itemClass, my_dock::core::ItemClass::App);
}

void FolderEditDialogTest::add_validatesNameAndTarget()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::FolderEditDialog dialog(loader, skin, nullptr, nullptr);

    // 新建时名称与目标都是空的：不算有效输入，保存按钮禁用
    QVERIFY(!dialog.isInputValid());
    QVERIFY(dialog.result().id.isEmpty());
    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY(save != nullptr);
    QVERIFY2(!save->isEnabled(), "输入不完整时保存按钮必须禁用");

    QLineEdit* nameEdit = nullptr;
    QLineEdit* targetEdit = nullptr;
    findEdits(&dialog, &nameEdit, &targetEdit);
    QVERIFY(nameEdit != nullptr);
    QVERIFY(targetEdit != nullptr);
    nameEdit->setText(QStringLiteral("记事本"));
    targetEdit->setText(QStringLiteral("C:/Windows/System32/notepad.exe"));

    QVERIFY(dialog.isInputValid());
    QVERIFY(save->isEnabled());
    const my_dock::core::DockChildItem result = dialog.result();
    QVERIFY2(!result.id.isEmpty(), "有效输入必须带一个新建的 id");
    QCOMPARE(result.name, QStringLiteral("记事本"));
    QCOMPARE(result.target, QStringLiteral("C:/Windows/System32/notepad.exe"));
}

void FolderEditDialogTest::separator_needsNoNameOrTarget()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::FolderEditDialog dialog(loader, skin, nullptr, nullptr);

    auto* combo = dialog.findChild<QComboBox*>();
    QVERIFY(combo != nullptr);
    const int separatorIndex =
        combo->findData(QVariant::fromValue(my_dock::core::ItemClass::Separator));
    QVERIFY(separatorIndex >= 0);
    combo->setCurrentIndex(separatorIndex);

    // 分隔线不需要名称与目标
    QVERIFY(dialog.isInputValid());
    const my_dock::core::DockChildItem result = dialog.result();
    QCOMPARE(result.itemClass, my_dock::core::ItemClass::Separator);
    QVERIFY(!result.id.isEmpty());

    // 切回应用类型又变成无效（两个输入框都是空的）
    const int appIndex = combo->findData(QVariant::fromValue(my_dock::core::ItemClass::App));
    QVERIFY(appIndex >= 0);
    combo->setCurrentIndex(appIndex);
    QVERIFY(!dialog.isInputValid());
}

void FolderEditDialogTest::unsupportedClass_disablesSave()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockChildItem existing;
    existing.id = QStringLiteral("legacy");
    existing.name = QStringLiteral("小组件入口");
    existing.target = QStringLiteral("weather");
    // 小部件入口不能作为子条目：不在类型下拉里
    existing.itemClass = my_dock::core::ItemClass::Widget;

    my_dock::ui::FolderEditDialog dialog(loader, skin, nullptr, &existing);
    QVERIFY2(!dialog.isInputValid(), "不支持的类型必须判无效");
    QVERIFY(dialog.result().id.isEmpty());
    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY(save != nullptr);
    QVERIFY(!save->isEnabled());
}

void FolderEditDialogTest::panel_usesSkinStyleSheet()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::win::IconLoader loader;
    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::FolderEditDialog dialog(loader, skin, nullptr, nullptr);

    // 与图标设置同款外壳：皮肤样式表 + QFrame#panel + 强调色保存按钮
    QVERIFY2(!dialog.styleSheet().isEmpty(), "面板必须套用皮肤样式表");
    QFrame* panel = dialog.findChild<QFrame*>(QStringLiteral("panel"));
    QVERIFY2(panel != nullptr, "面板内容必须放在 QFrame#panel 里");
    QPushButton* save = findButton(&dialog, QStringLiteral("保存"));
    QVERIFY(save != nullptr);
    QCOMPARE(save->objectName(), QStringLiteral("primary"));
}

QTEST_MAIN(FolderEditDialogTest)
#include "tst_foldereditdialog.moc"
