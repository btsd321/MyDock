/**
 * @file   tst_docksettingsdialog.cpp
 * @brief  Dock 设置窗口的控件 → 设置映射、快捷键内联编辑与窗口拖动用例。
 *
 * @details 覆盖三类容易静默失效的行为：
 *          - 停靠边的四个互斥按钮（`QButtonGroup` 的 id 若缺省为负数，点击会被吞掉）；
 *          - 数字行（图标大小）改动后是否发出带新值的 `settingsEdited()`；
 *          - 「快捷键」页的 7 行编辑器：回填、PortableText 回写、原生绑定冲突标红、
 *            不可注册组合的清空提示、恢复默认与全部清空；
 *          - 无边框窗口自己实现的拖动，以及子控件点击不会被拖动逻辑吃掉；
 *          - 「快捷键」页内容超出视口时的纵向滚动条（粗细取 panelScrollBarExtent()、能真滚动）。
 *
 * @note 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 * @note 断言走 `isHidden()` 而不是 `isVisible()`：对话框没有 show()，父窗口隐藏时
 *       子控件的 `isVisible()` 恒为 false。
 */

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFocusEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QToolButton>
#include <QtTest>

#include "core/DockSettings.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "win/input/GlobalHotkey.hpp"
#include "win/system/AutoStart.hpp"

namespace
{
/**
 * @brief 按文字找工具栏按钮（页签与停靠边按钮都是 QToolButton）。
 * @param dialog 目标窗口。
 * @param text 按钮文字。
 * @return 找到返回按钮指针，否则 nullptr。
 */
QToolButton* findToolButton(QWidget* dialog, const QString& text)
{
    for (QToolButton* button : dialog->findChildren<QToolButton*>())
    {
        if (button->text() == text)
        {
            return button;
        }
    }
    return nullptr;
}

/**
 * @brief 取第 index 行的按键编辑器。
 * @param dialog 目标设置窗口。
 * @param index 0 起的行号，等于对应动作的枚举值。
 * @return 找到返回指针，否则返回 nullptr。
 * @note 靠对象名定位，不依赖 `findChildren` 的遍历顺序。
 */
QKeySequenceEdit* editAt(QDialog& dialog, qsizetype index)
{
    return dialog.findChild<QKeySequenceEdit*>(QStringLiteral("hotkeyEdit%1").arg(index));
}

/**
 * @brief 按对象名取窗口里的按钮。
 * @param dialog 目标设置窗口。
 * @param objectName 对象名。
 * @return 找到返回指针，否则返回 nullptr。
 */
QPushButton* findButton(QDialog& dialog, const QString& objectName)
{
    return dialog.findChild<QPushButton*>(objectName);
}

/**
 * @brief 按对象名取窗口里的标签。
 * @param dialog 目标设置窗口。
 * @param objectName 对象名。
 * @return 找到返回指针，否则返回 nullptr。
 */
QLabel* findLabel(QDialog& dialog, const QString& objectName)
{
    return dialog.findChild<QLabel*>(objectName);
}

/**
 * @brief 取图标大小那一行数字框。
 * @param dialog 目标设置窗口。
 * @param value 期望的当前值。
 * @return 找到返回指针，否则返回 nullptr。
 * @note 对话框里只有「图标大小」的初值是 48 左右，用例按值定位足够稳。
 */
QSpinBox* findSpin(QDialog& dialog, qint32 value)
{
    for (QSpinBox* spin : dialog.findChildren<QSpinBox*>())
    {
        if (spin->value() == value)
        {
            return spin;
        }
    }
    return nullptr;
}

/**
 * @brief 取「图标放大」那一行数字框。
 * @param dialog 目标设置窗口。
 * @return 找到返回指针，否则返回 nullptr。
 * @note 按「后缀 % + 下界 0 + 上界 kMaxMagnifyPercent」三件套定位：透明度那行同样带 %，
 *       但下界是 -1；同时匹配上界可以避免以后新增的 0 起百分比数字框串味。
 */
QSpinBox* findMagnifySpin(QDialog& dialog)
{
    for (QSpinBox* spin : dialog.findChildren<QSpinBox*>())
    {
        if (spin->suffix() == QStringLiteral("%") && spin->minimum() == 0 &&
            spin->maximum() == my_dock::core::kMaxMagnifyPercent)
        {
            return spin;
        }
    }
    return nullptr;
}

/**
 * @brief 把配置文本解析成按键序列，用于与编辑框比较。
 * @param text PortableText 文本。
 * @return 解析结果。
 */
QKeySequence portable(const QString& text)
{
    return QKeySequence::fromString(text, QKeySequence::PortableText);
}

/**
 * @brief 构造一份「每个动作都不一样」的快捷键设置，便于验证回填。
 * @return 测试用设置，`powerMenu` 故意留空表示禁用。
 */
my_dock::core::HotkeySettings makeCustomSettings()
{
    my_dock::core::HotkeySettings settings;
    settings.toggleDock = QStringLiteral("Alt+D");
    settings.launchPad = QStringLiteral("Ctrl+Alt+L");
    settings.toggleWidgets = QStringLiteral("Ctrl+Alt+W");
    settings.toggleDesktopIcons = QStringLiteral("Ctrl+Alt+I");
    settings.powerMenu = QString();
    settings.systemSettings = QStringLiteral("Meta+S");
    settings.openSettings = QStringLiteral("Ctrl+Alt+P");
    return settings;
}

/**
 * @brief 给控件投递一次非自发鼠标事件。
 * @param widget 接收事件的目标控件。
 * @param type 事件类型。
 * @param localPos 控件内坐标。
 * @param globalPos 屏幕坐标。
 * @param button 本次事件对应的按键。
 * @param buttons 事件发生时仍按住的按键集合。
 * @note 用 `sendEvent` 而不是真实光标，无头平台下也能复现拖动逻辑。
 */
void sendMouse(QWidget* widget, QEvent::Type type, const QPoint& localPos, const QPoint& globalPos,
               Qt::MouseButton button, Qt::MouseButtons buttons)
{
    const QPointF local(localPos);
    QMouseEvent event(type, local, local, QPointF(globalPos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &event);
}

/**
 * @brief 取当前页对应的滚动区。
 * @param root 设置窗口。
 * @return 可见的那个 QScrollArea；窗口未显示时返回 nullptr。
 * @note 五个页签各有一个 QScrollArea，QStackedWidget 会把非当前页隐藏，所以「可见」
 *       即「当前页」，不依赖页签下标与页序的对应关系。
 */
QScrollArea* visibleScrollArea(const QWidget& root)
{
    for (QScrollArea* area : root.findChildren<QScrollArea*>())
    {
        if (area->isVisible())
        {
            return area;
        }
    }
    return nullptr;
}
}  // namespace

/**
 * @brief Dock 设置窗口用例。
 */
class DockSettingsDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 点「左」应把 edge 改成 LeftEdge 并发出一次设置改动。
     */
    void edgeButtons_updateSettings();

    /**
     * @brief 改图标大小应发出带新值的设置。
     */
    void iconSizeSpin_updatesSettings();

    /**
     * @brief 「图标放大」范围应为 0–100%，回填当前值，改动后发出带新值的设置。
     */
    void magnifySpin_coversFullRangeAndEmits();

    /**
     * @brief 美化页的帧率下拉只给 30/60/90/120，回填当前值并回发设置。
     */
    void renderFpsCombo_seedsAndEmits();

    /**
     * @brief 皮肤列表里没有当前皮肤（内置 default）时，下拉框要补上这一项。
     */
    void skinCombo_seedsCurrentSkin();

    /**
     * @brief 「行为」页的开机自启动开关应按设置回填，勾选后发出带新值的设置改动。
     */
    void autoStartToggle_seedsAndEmits();

    /**
     * @brief 注册表写入失败时，回填开关要退回旧值、显示原因，且不能自己再发设置改动。
     */
    void setAutoStartState_revertsDisplayAndExplains();

    /**
     * @brief 「关于」页打开数据目录失败时要在页内显示原因，成功后隐藏提示。
     */
    void aboutPage_openDataDirFailureIsReported();

    /**
     * @brief 快捷键页构造后 7 个编辑框应显示当前设置里的序列。
     */
    void hotkeyPage_showsCurrentValues();

    /**
     * @brief 改一行后 `settingsEdited()` 应带回 PortableText 形式的新值，其他行不变。
     */
    void hotkeyEdit_emitsPortableText();

    /**
     * @brief 两个动作占用同一组合时，两行都标红并给出「已被谁占用」的提示。
     */
    void hotkeyConflict_marksBothRowsAndShowsHint();

    /**
     * @brief QKeySequence 能表示、但 RegisterHotKey 注册不了的组合应退回上一次取值并说明。
     */
    void hotkeyUnsupported_revertsRowAndExplains();

    /**
     * @brief 没有修饰键的组合会独占普通按键，应被标红提示。
     */
    void hotkeyBareKey_marksRowRed();

    /**
     * @brief 写法不同但落到同一原生绑定的组合（Enter / Return）也要按冲突标红。
     */
    void hotkeyBindingLevelConflict_marksBothRows();

    /**
     * @brief 真实键盘录入（Alt+D）应正常写回，且不会被「不可注册」清理误清空。
     */
    void hotkeyEdit_realKeyInput_keepsAltD();

    /**
     * @brief 「恢复默认」应写回出厂默认值，并且只发出一次设置改动。
     */
    void restoreDefaults_restoresFactoryKeys();

    /**
     * @brief 「全部清空」应把 7 个动作都置为禁用，并且只发出一次设置改动。
     */
    void clearAll_disablesEveryAction();

    /**
     * @brief 按住标题区拖动应改变窗口位置；松开后不再跟随移动。
     */
    void drag_movesWindow();

    /**
     * @brief 点数字框不应拖动窗口（子控件交互不能被拖动逻辑吃掉）。
     */
    void childWidgetClick_doesNotMoveWindow();

    /**
     * @brief 「快捷键」页内容超出视口时，纵向滚动条要显示、够窄并能真的滚动。
     */
    void hotkeyPage_scrollBarIsStyledAndScrolls();
};

void DockSettingsDialogTest::edgeButtons_updateSettings()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    QCOMPARE(settings.edge, Qt::BottomEdge);

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    QToolButton* leftButton = findToolButton(&dialog, QStringLiteral("左"));
    QVERIFY2(leftButton != nullptr, "dialog has no left-edge button");
    leftButton->click();
    QCOMPARE(spy.count(), 1);
    const auto emitted = spy.at(0).at(0).value<my_dock::core::DockSettings>();
    QCOMPARE(emitted.edge, Qt::LeftEdge);
}

void DockSettingsDialogTest::iconSizeSpin_updatesSettings()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.iconSize = 48;

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    QSpinBox* sizeSpin = findSpin(dialog, 48);
    QVERIFY2(sizeSpin != nullptr, "dialog has no icon-size spin box");
    sizeSpin->setValue(64);
    QVERIFY2(spy.count() >= 1, "changing icon size must emit settings");
    const auto emitted = spy.last().at(0).value<my_dock::core::DockSettings>();
    QCOMPARE(emitted.iconSize, 64);
}

void DockSettingsDialogTest::magnifySpin_coversFullRangeAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    // 默认 60%：上限 100% 之后必须能一路拉满
    QCOMPARE(settings.magnifyPercent, 60);

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSpinBox* spin = findMagnifySpin(dialog);
    QVERIFY2(spin != nullptr, "dialog has no magnify spin box");
    QCOMPARE(spin->value(), 60);
    QCOMPARE(spin->minimum(), 0);
    QCOMPARE(spin->maximum(), 100);
    QCOMPARE(spin->maximum(), my_dock::core::kMaxMagnifyPercent);

    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    spin->setValue(100);
    QVERIFY2(spy.count() >= 1, "changing magnify percent must emit settings");
    QCOMPARE(spy.last().at(0).value<my_dock::core::DockSettings>().magnifyPercent, 100);

    // 0 表示不放大，同样要能写回
    spin->setValue(0);
    QCOMPARE(spy.last().at(0).value<my_dock::core::DockSettings>().magnifyPercent, 0);

    // 回填：设置里已有的倍率（用户改过的 85%）要显示在控件上
    my_dock::core::DockSettings custom;
    custom.magnifyPercent = 85;
    my_dock::ui::DockSettingsDialog customDialog(custom, {}, skin, nullptr);
    QSpinBox* customSpin = findMagnifySpin(customDialog);
    QVERIFY2(customSpin != nullptr, "dialog has no magnify spin box");
    QCOMPARE(customSpin->value(), 85);
}

void DockSettingsDialogTest::renderFpsCombo_seedsAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.renderFps = 90;

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QComboBox* combo = dialog.findChild<QComboBox*>(QStringLiteral("renderFpsBox"));
    QVERIFY2(combo != nullptr, "dialog has no render fps combo");
    // 只给四档 30/60/90/120，回填到设置里的 90
    QCOMPARE(combo->count(), 4);
    QCOMPARE(combo->itemData(0).toInt(), 30);
    QCOMPARE(combo->itemData(3).toInt(), 120);
    QCOMPARE(combo->currentData().toInt(), 90);

    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    combo->setCurrentIndex(combo->findData(120));
    QVERIFY2(spy.count() >= 1, "changing render fps must emit settings");
    QCOMPARE(spy.last().at(0).value<my_dock::core::DockSettings>().renderFps, 120);
}

void DockSettingsDialogTest::skinCombo_seedsCurrentSkin()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.skin = QStringLiteral("default");
    // 空皮肤列表：availableSkins() 不含内置 default，对话框必须自己补一项
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QComboBox* combo = dialog.findChild<QComboBox*>();
    QVERIFY2(combo != nullptr, "dialog has no skin combo");
    QCOMPARE(combo->count(), 1);
    QCOMPARE(combo->itemData(0).toString(), QStringLiteral("default"));
    QCOMPARE(combo->currentData().toString(), QStringLiteral("default"));
}

void DockSettingsDialogTest::autoStartToggle_seedsAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.autoStart = true;

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    auto* box = dialog.findChild<QCheckBox*>(QStringLiteral("autoStartBox"));
    QVERIFY2(box != nullptr, "行为页没有开机自启动开关");
    QVERIFY2(box->isChecked(), "开关应按设置回填为开启");
    QVERIFY2(box->toolTip().contains(my_dock::win::autoStartValueName()),
             "tooltip 应写明注册表值名，用户才知道去哪里检查");

    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    box->setChecked(false);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).value<my_dock::core::DockSettings>().autoStart, false);
}

void DockSettingsDialogTest::setAutoStartState_revertsDisplayAndExplains()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.autoStart = true;

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    auto* box = dialog.findChild<QCheckBox*>(QStringLiteral("autoStartBox"));
    auto* label = dialog.findChild<QLabel*>(QStringLiteral("autoStartErrorLabel"));
    QVERIFY2(box != nullptr, "行为页没有开机自启动开关");
    QVERIFY2(label != nullptr, "行为页没有自启动错误提示标签");

    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    const QString reason = QStringLiteral("写入自启动项失败：拒绝访问");
    dialog.setAutoStartState(false, reason);
    QVERIFY2(!box->isChecked(), "回填失败状态后开关必须显示为关闭");
    // 回填不是用户操作：不能再发一次设置改动，否则和调用方的回滚互相打架
    QCOMPARE(spy.count(), 0);
    QVERIFY2(!label->isHidden(), "写入失败时错误提示必须可见");
    QCOMPARE(label->text(), reason);

    // 后续无关改动带出去的必须是回填后的值，不能又是失败前的 true
    auto* fps = dialog.findChild<QComboBox*>(QStringLiteral("renderFpsBox"));
    QVERIFY2(fps != nullptr, "美化页没有绘制帧率下拉框");
    QVERIFY(fps->count() > 1);
    fps->setCurrentIndex((fps->currentIndex() + 1) % fps->count());
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.last().at(0).value<my_dock::core::DockSettings>().autoStart, false);

    // 恢复正常状态：开关回到开启，错误提示收起
    dialog.setAutoStartState(true, QString());
    QVERIFY(box->isChecked());
    QVERIFY(label->isHidden());
}

void DockSettingsDialogTest::aboutPage_openDataDirFailureIsReported()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    // 点击会真的 mkpath 数据目录：把标准路径重定向到 Qt 测试目录，避免污染本机配置
    QStandardPaths::setTestModeEnabled(true);

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    const my_dock::core::DockSettings settings;

    QString openedPath;
    bool openResult = false;
    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr,
                                           [&openedPath, &openResult](const QString& path)
                                           {
                                               openedPath = path;
                                               return openResult;
                                           });

    auto* label = dialog.findChild<QLabel*>(QStringLiteral("dataDirErrorLabel"));
    QVERIFY2(label != nullptr, "关于页没有数据目录错误提示标签");
    QVERIFY2(label->isHidden(), "初始状态不能显示错误提示");

    QPushButton* openButton = nullptr;
    const QList<QPushButton*> buttons = dialog.findChildren<QPushButton*>();
    for (QPushButton* button : buttons)
    {
        if (button->text() == QStringLiteral("打开数据目录"))
        {
            openButton = button;
            break;
        }
    }
    QVERIFY2(openButton != nullptr, "关于页没有打开数据目录按钮");

    const QString expected = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    openButton->click();
    QCOMPARE(openedPath, expected);
    QVERIFY2(!label->isHidden(), "打开失败时必须显示原因，不能像旧实现一样静默");
    QCOMPARE(label->text(), QStringLiteral("无法打开数据目录：资源管理器启动失败"));

    // 成功路径要收起上次的错误提示
    openResult = true;
    openButton->click();
    QVERIFY2(label->isHidden(), "打开成功后错误提示必须收起");
}

void DockSettingsDialogTest::hotkeyPage_showsCurrentValues()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.hotkeys = makeCustomSettings();

    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    const QList<QKeySequenceEdit*> edits = dialog.findChildren<QKeySequenceEdit*>();
    QCOMPARE(edits.size(), my_dock::win::kHotkeyActionCount);

    const QList<my_dock::win::HotkeyAction> actions = my_dock::win::allHotkeyActions();
    for (qsizetype index = 0; index < actions.size(); ++index)
    {
        QKeySequenceEdit* edit = editAt(dialog, index);
        QVERIFY(edit != nullptr);
        const QString expected = my_dock::win::hotkeyText(settings.hotkeys, actions.at(index));
        QCOMPARE(edit->keySequence(), portable(expected));
    }
}

void DockSettingsDialogTest::hotkeyEdit_emitsPortableText()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);

    QKeySequenceEdit* first = editAt(dialog, 0);
    QVERIFY(first != nullptr);
    first->setKeySequence(portable(QStringLiteral("Ctrl+Shift+F5")));
    QVERIFY2(spy.count() >= 1, "changing a hotkey must emit settings");

    const auto emitted = spy.last().at(0).value<my_dock::core::DockSettings>();
    QCOMPARE(emitted.hotkeys.toggleDock, QStringLiteral("Ctrl+Shift+F5"));
    // 没动过的行保持原值
    QCOMPARE(emitted.hotkeys.launchPad, QStringLiteral("Alt+Q"));
}

void DockSettingsDialogTest::hotkeyConflict_marksBothRowsAndShowsHint()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);

    QKeySequenceEdit* first = editAt(dialog, 0);   // 显示/隐藏 dock，默认 Alt+D
    QKeySequenceEdit* second = editAt(dialog, 1);  // 打开启动台
    QVERIFY(first != nullptr);
    QVERIFY(second != nullptr);
    QVERIFY(!first->styleSheet().contains(QStringLiteral("#d00")));

    second->setKeySequence(portable(QStringLiteral("Alt+D")));
    QVERIFY2(first->styleSheet().contains(QStringLiteral("#d00")), "冲突行没有标红");
    QVERIFY2(second->styleSheet().contains(QStringLiteral("#d00")), "冲突行没有标红");

    QLabel* conflict = findLabel(dialog, QStringLiteral("conflictLabel"));
    QVERIFY(conflict != nullptr);
    QVERIFY(!conflict->isHidden());
    QVERIFY2(conflict->text().contains(QStringLiteral("Alt+D")), qPrintable(conflict->text()));
    QVERIFY2(conflict->text().contains(
                 my_dock::win::hotkeyActionTitle(my_dock::win::HotkeyAction::ToggleDock)),
             qPrintable(conflict->text()));

    // 冲突消失后红色标记与提示都要撤掉
    second->setKeySequence(portable(QStringLiteral("Ctrl+Alt+Q")));
    QVERIFY(first->styleSheet().isEmpty());
    QVERIFY(second->styleSheet().isEmpty());
    QVERIFY(conflict->isHidden());
}

void DockSettingsDialogTest::hotkeyUnsupported_revertsRowAndExplains()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);

    // 逗号键在 QKeySequence 里合法，但没有对应的 VK_*，注册一定失败
    QKeySequenceEdit* editor = editAt(dialog, 2);
    QVERIFY(editor != nullptr);
    const QKeySequence previous = editor->keySequence();
    QVERIFY(!previous.isEmpty());
    const QKeySequence commaKey = portable(QStringLiteral("Ctrl+,"));
    QVERIFY2(!commaKey.isEmpty(), "Qt 没有把 Ctrl+, 解析成按键序列，换一个测试键");
    editor->setKeySequence(commaKey);

    // 即时生效且没有「取消」：不可注册的组合必须退回上一次的取值（不能清空、不能落盘）
    QCOMPARE(editor->keySequence(), previous);
    QLabel* hint = findLabel(dialog, QStringLiteral("hintLabel"));
    QVERIFY(hint != nullptr);
    QVERIFY2(hint->text().contains(QStringLiteral("无法全局注册")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("Ctrl+,")), qPrintable(hint->text()));
    QVERIFY2(hint->text().contains(QStringLiteral("已恢复")), qPrintable(hint->text()));

    // 旧值仍有效：不应该发出任何设置改动，更不要把空值写回配置
    QCOMPARE(spy.count(), 0);
}

void DockSettingsDialogTest::hotkeyBareKey_marksRowRed()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);

    QKeySequenceEdit* editor = editAt(dialog, 3);
    QVERIFY(editor != nullptr);
    editor->setKeySequence(portable(QStringLiteral("F9")));

    QVERIFY2(editor->styleSheet().contains(QStringLiteral("#d00")), "裸按键的组合没有标红");
    QLabel* conflict = findLabel(dialog, QStringLiteral("conflictLabel"));
    QVERIFY(conflict != nullptr);
    QVERIFY(!conflict->isHidden());
    QVERIFY2(conflict->text().contains(QStringLiteral("修饰键")), qPrintable(conflict->text()));
}

void DockSettingsDialogTest::hotkeyBindingLevelConflict_marksBothRows()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);

    QKeySequenceEdit* first = editAt(dialog, 0);
    QKeySequenceEdit* second = editAt(dialog, 1);
    QVERIFY(first != nullptr);
    QVERIFY(second != nullptr);

    // Alt+Enter 与 Alt+Return 是两个不同的 QKeySequence，但都换成 VK_RETURN，
    // 运行期一定冲突——所以快捷键页必须按原生绑定判重
    first->setKeySequence(portable(QStringLiteral("Alt+Enter")));
    second->setKeySequence(portable(QStringLiteral("Alt+Return")));
    QVERIFY2(first->styleSheet().contains(QStringLiteral("#d00")), "Alt+Enter 没有标红");
    QVERIFY2(second->styleSheet().contains(QStringLiteral("#d00")), "Alt+Return 没有标红");
    QLabel* conflict = findLabel(dialog, QStringLiteral("conflictLabel"));
    QVERIFY(conflict != nullptr);
    QVERIFY(!conflict->isHidden());
}

void DockSettingsDialogTest::hotkeyEdit_realKeyInput_keepsAltD()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    // 空出第一行，用真实按键录一个 Alt+D；其余行保持默认，不会与它冲突
    settings.hotkeys.toggleDock.clear();

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);

    QKeySequenceEdit* edit = editAt(dialog, 0);
    QVERIFY(edit != nullptr);
    QVERIFY(edit->keySequence().isEmpty());

    edit->setFocus();
    QTest::keyClick(edit, Qt::Key_D, Qt::AltModifier);
    // 真实输入下「松键 1 秒」才会 finishEditing()；这里直接投递一次失焦事件触发同一个
    // 结束路径，用例不必 sleep（Tab 会被 QWidget 当成焦点切换、到不了 keyPressEvent）
    QFocusEvent focusOut(QEvent::FocusOut, Qt::OtherFocusReason);
    QCoreApplication::sendEvent(edit, &focusOut);

    // 回归守卫：录入 Alt+D 不能被「不可注册」清理误清空
    QCOMPARE(edit->keySequence().toString(QKeySequence::PortableText), QStringLiteral("Alt+D"));
    QVERIFY2(spy.count() >= 1, "真实按键录入没有发出设置改动");
    const auto emitted = spy.last().at(0).value<my_dock::core::DockSettings>();
    QCOMPARE(emitted.hotkeys.toggleDock, QStringLiteral("Alt+D"));
}

void DockSettingsDialogTest::restoreDefaults_restoresFactoryKeys()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.hotkeys = my_dock::core::HotkeySettings{};
    settings.hotkeys.toggleDock.clear();
    settings.hotkeys.launchPad.clear();
    settings.hotkeys.toggleWidgets.clear();
    settings.hotkeys.toggleDesktopIcons.clear();
    settings.hotkeys.powerMenu.clear();
    settings.hotkeys.systemSettings.clear();
    settings.hotkeys.openSettings.clear();

    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    QPushButton* restore = findButton(dialog, QStringLiteral("restoreDefaultsButton"));
    QVERIFY(restore != nullptr);
    restore->click();

    // 批量写回只发一次设置改动
    QCOMPARE(spy.count(), 1);
    const auto emitted = spy.at(0).at(0).value<my_dock::core::DockSettings>();
    const my_dock::core::HotkeySettings defaults;
    QCOMPARE(emitted.hotkeys.toggleDock, defaults.toggleDock);
    QCOMPARE(emitted.hotkeys.launchPad, defaults.launchPad);
    QCOMPARE(emitted.hotkeys.toggleWidgets, defaults.toggleWidgets);
    QCOMPARE(emitted.hotkeys.toggleDesktopIcons, defaults.toggleDesktopIcons);
    // 电源菜单与系统设置的默认值就是空串
    QVERIFY(emitted.hotkeys.powerMenu.isEmpty());
    QVERIFY(emitted.hotkeys.systemSettings.isEmpty());
    QCOMPARE(emitted.hotkeys.openSettings, defaults.openSettings);
}

void DockSettingsDialogTest::clearAll_disablesEveryAction()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    qRegisterMetaType<my_dock::core::DockSettings>();
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::DockSettingsDialog::settingsEdited);
    QPushButton* clear = findButton(dialog, QStringLiteral("clearAllButton"));
    QVERIFY(clear != nullptr);
    clear->click();

    QCOMPARE(spy.count(), 1);
    const auto emitted = spy.at(0).at(0).value<my_dock::core::DockSettings>();
    QVERIFY(emitted.hotkeys.toggleDock.isEmpty());
    QVERIFY(emitted.hotkeys.launchPad.isEmpty());
    QVERIFY(emitted.hotkeys.toggleWidgets.isEmpty());
    QVERIFY(emitted.hotkeys.toggleDesktopIcons.isEmpty());
    QVERIFY(emitted.hotkeys.powerMenu.isEmpty());
    QVERIFY(emitted.hotkeys.systemSettings.isEmpty());
    QVERIFY(emitted.hotkeys.openSettings.isEmpty());
}

void DockSettingsDialogTest::drag_movesWindow()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::DockSettingsDialog dialog(my_dock::core::DockSettings{}, {}, skin, nullptr);
    dialog.move(160, 120);
    const QPoint start = dialog.pos();

    // 按压发给标题 QLabel 而不是 dialog 本身：标题不覆写鼠标事件，事件会被忽略并冒泡到
    // 父窗口（dialog），这条「子控件不接受事件 → 冒泡」才是真实桌面上的拖动路径
    QLabel* title = dialog.findChild<QLabel*>(QStringLiteral("title"));
    QVERIFY2(title != nullptr, "dialog has no title label");
    sendMouse(title, QEvent::MouseButtonPress, QPoint(10, 10), QPoint(400, 300), Qt::LeftButton,
              Qt::LeftButton);
    // 冒泡后 dialog 成为按下方，后续移动与释放直接发给 dialog
    sendMouse(&dialog, QEvent::MouseMove, QPoint(10, 10), QPoint(400, 350), Qt::NoButton,
              Qt::LeftButton);
    QVERIFY2(dialog.pos() != start, "从标题区按下并移动后窗口没有跟着走");
    QCOMPARE(dialog.pos(), start + QPoint(0, 50));

    sendMouse(&dialog, QEvent::MouseButtonRelease, QPoint(10, 60), QPoint(400, 350), Qt::LeftButton,
              Qt::NoButton);
    // 松开后即使再收到「按住左键的移动」也不该继续拖动（m_dragging 已复位）
    sendMouse(&dialog, QEvent::MouseMove, QPoint(10, 60), QPoint(500, 400), Qt::NoButton,
              Qt::LeftButton);
    QCOMPARE(dialog.pos(), start + QPoint(0, 50));
}

void DockSettingsDialogTest::childWidgetClick_doesNotMoveWindow()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::core::DockSettings settings;
    settings.iconSize = 48;
    my_dock::ui::DockSettingsDialog dialog(settings, {}, skin, nullptr);
    dialog.move(160, 120);
    const QPoint start = dialog.pos();

    QSpinBox* spin = findSpin(dialog, 48);
    QVERIFY2(spin != nullptr, "dialog has no icon-size spin box");
    const QPoint center = spin->rect().center();
    const QPoint global = spin->mapToGlobal(center);
    sendMouse(spin, QEvent::MouseButtonPress, center, global, Qt::LeftButton, Qt::LeftButton);
    sendMouse(spin, QEvent::MouseMove, center + QPoint(0, 50), global + QPoint(0, 50), Qt::NoButton,
              Qt::LeftButton);
    sendMouse(spin, QEvent::MouseButtonRelease, center + QPoint(0, 50), global + QPoint(0, 50),
              Qt::LeftButton, Qt::NoButton);

    // 子控件自己接受鼠标事件，拖动逻辑不能把窗口带走
    QCOMPARE(dialog.pos(), start);
}

void DockSettingsDialogTest::hotkeyPage_scrollBarIsStyledAndScrolls()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const my_dock::render::SkinSpec skin = my_dock::render::SkinLoader::defaultSpec();
    my_dock::ui::DockSettingsDialog dialog(my_dock::core::DockSettings{}, {}, skin, nullptr);
    dialog.show();
    QTRY_VERIFY(dialog.isVisible());

    // 切页走用户路径（点分段页签），不直接调 QStackedWidget::setCurrentIndex
    auto* tabs = dialog.findChild<my_dock::ui::SegmentedControl*>(QStringLiteral("tabs"));
    QVERIFY2(tabs != nullptr, "dialog has no page tabs");
    const qint32 hotkeyIndex = static_cast<qint32>(tabs->items().indexOf(QStringLiteral("快捷键")));
    QVERIFY2(hotkeyIndex >= 0, "page tabs have no hotkey segment");
    tabs->setCurrentIndex(hotkeyIndex);
    QTRY_COMPARE(tabs->currentIndex(), hotkeyIndex);

    QScrollArea* page = visibleScrollArea(dialog);
    QVERIFY2(page != nullptr, "快捷键页没有可见的滚动区");
    QScrollBar* bar = page->verticalScrollBar();
    QVERIFY(bar != nullptr);

    // 把窗口压矮，让 7 行快捷键加提示必然超出视口：这时滚动条必须出现
    dialog.resize(dialog.width(), 200);
    QTRY_VERIFY(page->widget()->height() > page->viewport()->height());
    QTRY_VERIFY(bar->isVisible());

    // 宽度只认样式表口径：退回系统默认样式时这里会是十几像素
    QVERIFY2(bar->width() == my_dock::ui::panelScrollBarExtent(),
             qPrintable(QStringLiteral("滚动条宽度 %1，样式表口径 %2")
                            .arg(bar->width())
                            .arg(my_dock::ui::panelScrollBarExtent())));
    QTRY_VERIFY(bar->maximum() > 0);

    // 内容真的能滚：断言**视口里的内容位移**，而不是 bar->value()。
    // value 是恒真的（QAbstractSlider::setValue() 自己就会夹到 [min,max]），
    // 早期写成 value==maximum 的断言在滚动条完全不生效时也照样通过。
    // 这里用页首提示标签相对对话框的位置：内容滚下去它必然上移。
    QLabel* hint = findLabel(dialog, QStringLiteral("hintLabel"));
    QVERIFY2(hint != nullptr, "快捷键页没有页首提示标签，无法判断内容是否真的滚动");
    bar->setValue(bar->minimum());
    const qint32 topAtMinimum = hint->mapTo(&dialog, QPoint(0, 0)).y();
    bar->setValue(bar->maximum());
    QTRY_VERIFY(hint->mapTo(&dialog, QPoint(0, 0)).y() < topAtMinimum);

    // 回滚到顶，内容也要跟着回去（单向断言会被「内容只往一个方向动」蒙过去）
    bar->setValue(bar->minimum());
    QTRY_COMPARE(hint->mapTo(&dialog, QPoint(0, 0)).y(), topAtMinimum);
}

QTEST_MAIN(DockSettingsDialogTest)
#include "tst_docksettingsdialog.moc"
