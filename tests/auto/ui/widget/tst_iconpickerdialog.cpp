/**
 * @file   tst_iconpickerdialog.cpp
 * @brief  通用图标选择器：选中下标、确认 / 取消与条目上限。
 *
 * @details
 * 用例只构造对话框并直接 `click()` 按钮，不 show()、不 exec()，因此不会弹窗抢焦点；
 * 可见性断言用 `isHidden()`（对话框没有 show() 时子控件的 `isVisible()` 恒为 false）。
 * 默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */
#include <QColor>
#include <QIcon>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QToolButton>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "ui/dialogs/IconPickerDialog.hpp"

namespace
{
/**
 * @brief 造一个纯色方块图标。
 * @param color 填充色。
 * @return 16×16 的图标。
 */
QIcon solidIcon(const QColor& color)
{
    QPixmap pixmap(16, 16);
    pixmap.fill(color);
    return QIcon(pixmap);
}

/**
 * @brief 造 count 个互不相同的图标（用色相区分，便于肉眼排查）。
 * @param count 图标数量。
 * @return 图标列表。
 */
QList<QIcon> makeIcons(qint32 count)
{
    QList<QIcon> icons;
    icons.reserve(count);
    for (qint32 index = 0; index < count; ++index)
    {
        icons.append(solidIcon(QColor::fromHsv((index * 37) % 360, 200, 200)));
    }
    return icons;
}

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
 * @brief 取对话框里的图标按钮。
 * @param dialog 目标对话框。
 * @return 按钮列表，创建顺序与条目下标一致（`findChildren` 保持子对象顺序）。
 */
QList<QToolButton*> iconCells(QWidget* dialog)
{
    return dialog->findChildren<QToolButton*>(QStringLiteral("iconCell"));
}
}  // namespace

/**
 * @brief 图标选择器用例。
 */
class IconPickerDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 点第二个图标再确定：返回下标 1，结果 Accepted。
     */
    void selectSecond_acceptsIndexOne();

    /**
     * @brief 没有选中任何图标时「确定」是禁用的。
     */
    void accept_disabledWithoutSelection();

    /**
     * @brief 点「取消」返回 -1 且结果是 Rejected。
     */
    void cancel_returnsMinusOne();

    /**
     * @brief Esc 与「取消」等价：结果 Rejected、下标 -1。
     */
    void escape_rejectsDialog();

    /**
     * @brief 条目超过上限时只铺前 64 个并显示提示。
     */
    void entries_aboveLimit_showFirstSixtyFour();
};

void IconPickerDialogTest::selectSecond_acceptsIndexOne()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::IconPickerDialog dialog(QStringLiteral("选择图标"), makeIcons(3), 3, skin,
                                         nullptr);

    const QList<QToolButton*> cells = iconCells(&dialog);
    QCOMPARE(cells.size(), qsizetype(3));
    cells.at(1)->click();
    QCOMPARE(dialog.selectedIndex(), qint32(1));

    QPushButton* accept = findButton(&dialog, QStringLiteral("确定"));
    QVERIFY2(accept != nullptr, "picker has no confirm button");
    accept->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QCOMPARE(dialog.selectedIndex(), qint32(1));
}

void IconPickerDialogTest::accept_disabledWithoutSelection()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::IconPickerDialog dialog(QStringLiteral("选择图标"), makeIcons(3), 3, skin,
                                         nullptr);

    QPushButton* accept = findButton(&dialog, QStringLiteral("确定"));
    QVERIFY2(accept != nullptr, "picker has no confirm button");
    QVERIFY2(!accept->isEnabled(), "confirm must stay disabled until an icon is selected");
    // 禁用态点击不应关闭对话框
    accept->click();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    QCOMPARE(dialog.selectedIndex(), qint32(-1));

    iconCells(&dialog).at(2)->click();
    QVERIFY2(accept->isEnabled(), "confirm must be enabled after selecting an icon");
}

void IconPickerDialogTest::cancel_returnsMinusOne()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::IconPickerDialog dialog(QStringLiteral("选择图标"), makeIcons(3), 3, skin,
                                         nullptr);

    // 先选一个再取消：取消后不能再把选中项当结果
    iconCells(&dialog).at(1)->click();
    QPushButton* cancel = findButton(&dialog, QStringLiteral("取消"));
    QVERIFY2(cancel != nullptr, "picker has no cancel button");
    cancel->click();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    QCOMPARE(dialog.selectedIndex(), qint32(-1));
    QVERIFY2(dialog.selectedPath().isEmpty(), "cancel must not expose a path");
}

void IconPickerDialogTest::escape_rejectsDialog()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::IconPickerDialog dialog(QStringLiteral("选择图标"), makeIcons(3), 3, skin,
                                         nullptr);
    // 按键事件要送到已创建的窗口上，必须先 show()；不 exec()，不会阻塞
    dialog.show();
    QTest::keyClick(&dialog, Qt::Key_Escape);
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    QCOMPARE(dialog.selectedIndex(), qint32(-1));
}

void IconPickerDialogTest::entries_aboveLimit_showFirstSixtyFour()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::IconPickerDialog dialog(QStringLiteral("选择图标"), makeIcons(70), 8, skin,
                                         nullptr);

    QCOMPARE(iconCells(&dialog).size(), my_dock::ui::kIconPickerMaxItems);

    QLabel* note = dialog.findChild<QLabel*>(QStringLiteral("hint"));
    QVERIFY2(note != nullptr, "picker has no truncation note");
    QVERIFY2(!note->isHidden(), "truncation note must be visible when entries exceed the limit");
    QCOMPARE(note->text(), QStringLiteral("仅显示前 64 个"));
}

QTEST_MAIN(IconPickerDialogTest)
#include "tst_iconpickerdialog.moc"
