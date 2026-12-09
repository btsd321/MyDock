/**
 * @file   tst_launchpadsettingsdialog.cpp
 * @brief  启动台设置面板：控件回填、放置区域与背景即时生效、恢复默认与关闭出口。
 *
 * @details 覆盖六条容易回归的约定：
 *          - 构造后每个控件的初值都与传入设置一致（用户第一眼看到的就是当前设置）；
 *          - 改「放置区域」「背景不透明度」即时写回设置并发 settingsEdited()；
 *          - 切到「指定图片」路径行可用，切回「跟随系统壁纸」把 `backgroundPath` 清空并禁用；
 *          - 「恢复默认」把所有字段回到默认值，且只发一次信号；
 *          - 右上角 ✕ 与底部「关闭」都让对话框 reject；
 *          - 数字框的上下按钮都点得动（样式表只给 padding 时上调按钮会失效）；
 *          - 按住标题或空白处拖动不会移动窗口：位置由启动台决定，只支持滑入滑出。
 *          文件选择框依赖用户输入，不在用例里触发。默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */
#include <QCheckBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionSpinBox>
#include <QtTest>

#include "launcher/LaunchPadModel.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/launchpad/LaunchPadSettingsDialog.hpp"

namespace
{
using my_dock::launcher::kDefaultAreaPercent;
using my_dock::launcher::kDefaultBackgroundOpacity;
using my_dock::launcher::LaunchPadBackgroundSource;
using my_dock::launcher::LaunchPadSettings;
namespace launcher = my_dock::launcher;

/**
 * @brief 造一份非默认设置。
 * @return 每个字段都与默认值不同的设置；回填用例靠它发现漏填的控件。
 */
LaunchPadSettings makeCustomSettings()
{
    LaunchPadSettings settings;
    settings.areaPercent = 65;
    settings.iconSize = 96;
    // 槽位倍率必须也偏离默认值（默认 200），否则「回填 cellSizeSpin」这条路径测不到
    settings.cellSizePercent = 150;
    settings.showNames = false;
    settings.backgroundSource = LaunchPadBackgroundSource::CustomImage;
    settings.backgroundColor = QStringLiteral("#336699");
    settings.backgroundPath = QStringLiteral("C:/wallpapers/deep-space.png");
    settings.backgroundBlur = 42;
    settings.backgroundOpacity = 35;
    return settings;
}

/**
 * @brief 造一份纯色设置。
 * @return 来源为纯色、颜色与模糊/不透明度都非默认。
 */
LaunchPadSettings makeSolidSettings()
{
    LaunchPadSettings settings;
    settings.backgroundSource = LaunchPadBackgroundSource::SolidColor;
    settings.backgroundColor = QStringLiteral("#abcdef");
    settings.backgroundBlur = 55;
    settings.backgroundOpacity = 70;
    return settings;
}

/**
 * @brief 判断两份设置的全部字段是否相等。
 * @param left 左操作数。
 * @param right 右操作数。
 * @return 所有字段全部相等返回 true。
 * @note `LaunchPadSettings` 是数据层聚合值，没有 operator==，用例自己比一遍，
 *       避免在 launcher 层为测试加运算符。
 */
bool sameSettings(const LaunchPadSettings& left, const LaunchPadSettings& right)
{
    return left.areaPercent == right.areaPercent && left.iconSize == right.iconSize &&
           left.cellSizePercent == right.cellSizePercent && left.showNames == right.showNames &&
           left.backgroundSource == right.backgroundSource &&
           left.backgroundColor == right.backgroundColor &&
           left.backgroundPath == right.backgroundPath &&
           left.backgroundBlur == right.backgroundBlur &&
           left.backgroundOpacity == right.backgroundOpacity;
}

/**
 * @brief 按对象名取对话框里的某个控件。
 * @param root 搜索根（通常是对话框本身）。
 * @param name 对象名。
 * @return 找到返回控件指针，否则 nullptr。
 */
template <typename T>
T* findByName(QWidget* root, const char* name)
{
    return root->findChild<T*>(QString::fromLatin1(name));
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
 * @brief 取默认皮肤（内置 Default 的等价规格，不读任何资源文件）。
 * @return 默认皮肤规格。
 */
my_dock::render::SkinSpec defaultSkin()
{
    return my_dock::render::SkinLoader::defaultSpec();
}

/**
 * @brief 按样式表算出数字框某个子控件的矩形。
 * @param spin 目标数字框。
 * @param control 子控件（上调按钮 / 下调按钮 / 文字区）。
 * @return 样式实现给出的矩形；控件还没有几何时可能为空。
 * @note 必须走 `QStyle::subControlRect()`：用户点击时 `QSpinBox` 的命中测试
 *       （`QStyle::hitTestComplexControl()`）调的就是这一条路径，用例按同一口径取矩形，
 *       断言「点这个位置」才等于「点用户看到的上调按钮」。
 */
QRect spinSubControlRect(QSpinBox* spin, QStyle::SubControl control)
{
    // initFrom() 已经把 rect 填成控件矩形，这里只补子控件相关的几项；
    // frame 用控件实际状态（部分数字框会关掉外框），不要硬编码成 true
    QStyleOptionSpinBox option;
    option.initFrom(spin);
    option.subControls = QStyle::SC_All;
    option.buttonSymbols = spin->buttonSymbols();
    option.frame = spin->hasFrame();
    return spin->style()->subControlRect(QStyle::CC_SpinBox, &option, control, spin);
}

/**
 * @brief 给控件投递一次非自发鼠标事件。
 * @param widget 接收事件的目标控件。
 * @param type 事件类型。
 * @param localPos 控件内坐标。
 * @param globalPos 屏幕坐标。
 * @param button 本次事件对应的按键。
 * @param buttons 事件发生时仍按住的按键集合。
 * @note 用 `sendEvent` 而不是真实光标：无头平台下也能复现拖动路径。
 */
void sendMouse(QWidget* widget, QEvent::Type type, const QPoint& localPos, const QPoint& globalPos,
               Qt::MouseButton button, Qt::MouseButtons buttons)
{
    const QPointF local(localPos);
    QMouseEvent event(type, local, local, QPointF(globalPos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &event);
}

/**
 * @brief 统计落到对话框自身的鼠标按下次数。
 * @note 用来证明「按在标题上的事件确实冒泡到了对话框」——否则「窗口没动」只是因为
 *       按压压根没到对话框，用例就成了空断言。
 */
class MousePressCounter final : public QObject
{
public:
    qint32 presses{0};  ///< 收到的事件数

protected:
    /**
     * @brief 计数后按默认路径继续派发（不吞事件）。
     * @param watched 被观察对象。
     * @param event 事件。
     * @return 固定 false，事件继续按默认路径处理。
     */
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (event->type() == QEvent::MouseButtonPress)
        {
            ++presses;
        }
        return QObject::eventFilter(watched, event);
    }
};
}  // namespace

/**
 * @brief 启动台设置面板用例。
 */
class LaunchPadSettingsDialogTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 构造后各控件初值等于传入的设置。
     */
    void initialControls_matchInput();

    /**
     * @brief 改「放置区域」：设置即时更新并发 settingsEdited()。
     */
    void areaChange_updatesSettingsAndEmits();

    /**
     * @brief 拖「背景不透明度」滑杆：读数跟着变，设置即时更新并发 settingsEdited()。
     */
    void backgroundOpacity_updatesSettingsAndEmits();

    /**
     * @brief 壁纸声音：只在「当前壁纸」来源下可编辑，开关与音量写回设置并发信号。
     */
    void wallpaperAudio_togglesWithSourceAndEmits();

    /**
     * @brief 背景来源切换：页面跟着换，路径保留，模糊只在纯色时禁用。
     */
    void backgroundSource_switchesPageAndKeepsPath();

    /**
     * @brief 纯色页：合法十六进制写回设置，非法输入失焦后恢复上一个合法值。
     */
    void solidSource_acceptsColorAndRejectsInvalid();

    /**
     * @brief 恢复默认：所有字段回到默认值，且只发一次信号。
     */
    void resetToDefaults_restoresDefaults();

    /**
     * @brief 右上角 ✕ 与底部「关闭」都关闭窗口。
     */
    void closeButtons_closeDialog();

    /**
     * @brief 数字框的上下按钮必须真的能点：点上调数值增加，点下调数值减少。
     */
    void spinButtons_stepValueOnClick();

    /**
     * @brief 按住标题 / 空白处拖动不会移动窗口：位置由启动台决定。
     */
    void mouseDrag_doesNotMoveWindow();
};

void LaunchPadSettingsDialogTest::initialControls_matchInput()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    const LaunchPadSettings input = makeCustomSettings();
    my_dock::ui::LaunchPadSettingsDialog dialog(input, defaultSkin(), nullptr);

    QVERIFY2(sameSettings(dialog.editedSettings(), input),
             "editedSettings() must return the input before any edit");
    QCOMPARE(findByName<QSpinBox>(&dialog, "areaSpin")->value(), input.areaPercent);
    QCOMPARE(findByName<QSpinBox>(&dialog, "iconSizeSpin")->value(), input.iconSize);
    QCOMPARE(findByName<QSpinBox>(&dialog, "cellSizeSpin")->value(), input.cellSizePercent);
    QCOMPARE(findByName<QCheckBox>(&dialog, "showNamesCheck")->isChecked(), input.showNames);
    QCOMPARE(findByName<QSlider>(&dialog, "blurSlider")->value(), input.backgroundBlur);
    QCOMPARE(findByName<QSlider>(&dialog, "backgroundOpacitySlider")->value(),
             input.backgroundOpacity);
    // 两个百分比读数都要与滑杆当前值一致（否则用户看到的数字与生效值不同）
    QCOMPARE(findByName<QLabel>(&dialog, "percentValue")->text(),
             QStringLiteral("%1%").arg(input.backgroundBlur));
    QCOMPARE(findByName<QLabel>(&dialog, "opacityValueLabel")->text(),
             QStringLiteral("%1%").arg(input.backgroundOpacity));

    // 指定图片 → 选择器停在第 4 段、页面是图片页；路径行可用且显示回填后的路径
    auto* source = findByName<my_dock::ui::SegmentedControl>(&dialog, "backgroundSourceControl");
    auto* stack = findByName<QStackedWidget>(&dialog, "backgroundSourceStack");
    QVERIFY(source != nullptr && stack != nullptr);
    QCOMPARE(source->currentIndex(), static_cast<qint32>(LaunchPadBackgroundSource::CustomImage));
    QCOMPARE(stack->currentIndex(), 3);
    QVERIFY(findByName<QLineEdit>(&dialog, "backgroundPathEdit")->isEnabled());
    QCOMPARE(findByName<QLineEdit>(&dialog, "backgroundPathEdit")->text(),
             QDir::toNativeSeparators(input.backgroundPath));
    QCOMPARE(findByName<QLineEdit>(&dialog, "backgroundColorEdit")->text(), input.backgroundColor);
    QVERIFY(findByName<QSlider>(&dialog, "blurSlider")->isEnabled());
}

void LaunchPadSettingsDialogTest::areaChange_updatesSettingsAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadSettingsDialog::settingsEdited);
    QVERIFY2(spy.isValid(), "settingsEdited must be a registered signal");
    QSpinBox* area = findByName<QSpinBox>(&dialog, "areaSpin");
    QVERIFY2(area != nullptr, "dialog has no areaSpin");
    // 契约：放置区域 20–100，步长 5，带百分比后缀
    QCOMPARE(area->minimum(), launcher::kMinAreaPercent);
    QCOMPARE(area->maximum(), launcher::kMaxAreaPercent);
    QCOMPARE(area->singleStep(), 5);
    QCOMPARE(area->suffix(), QStringLiteral(" %"));
    QCOMPARE(area->value(), kDefaultAreaPercent);

    area->setValue(65);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(qvariant_cast<LaunchPadSettings>(spy.at(0).at(0)).areaPercent, 65);
    QCOMPARE(dialog.editedSettings().areaPercent, 65);

    // 越界输入由控件自身夹到契约区间（不会把 10 交给调用方）
    area->setValue(10);
    QCOMPARE(area->value(), launcher::kMinAreaPercent);
    QCOMPARE(dialog.editedSettings().areaPercent, launcher::kMinAreaPercent);
}

void LaunchPadSettingsDialogTest::backgroundOpacity_updatesSettingsAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadSettingsDialog::settingsEdited);
    QSlider* opacity = findByName<QSlider>(&dialog, "backgroundOpacitySlider");
    QLabel* readout = findByName<QLabel>(&dialog, "opacityValueLabel");
    QVERIFY2(opacity != nullptr, "dialog has no backgroundOpacitySlider");
    QVERIFY2(readout != nullptr, "dialog has no opacityValueLabel");
    // 契约：0（完全透明）–100（完全不透明），默认 100
    QCOMPARE(opacity->minimum(), launcher::kMinBackgroundOpacity);
    QCOMPARE(opacity->maximum(), launcher::kMaxBackgroundOpacity);
    QCOMPARE(opacity->value(), kDefaultBackgroundOpacity);
    QCOMPARE(readout->text(), QStringLiteral("100%"));

    opacity->setValue(40);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(qvariant_cast<LaunchPadSettings>(spy.at(0).at(0)).backgroundOpacity, 40);
    QCOMPARE(dialog.editedSettings().backgroundOpacity, 40);
    QCOMPARE(readout->text(), QStringLiteral("40%"));
}

void LaunchPadSettingsDialogTest::wallpaperAudio_togglesWithSourceAndEmits()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
    auto* source = findByName<my_dock::ui::SegmentedControl>(&dialog, "backgroundSourceControl");
    QCheckBox* toggle = findByName<QCheckBox>(&dialog, "backgroundAudioToggle");
    QSlider* volume = findByName<QSlider>(&dialog, "backgroundAudioVolumeSlider");
    QLabel* readout = findByName<QLabel>(&dialog, "audioValueLabel");
    QVERIFY(source != nullptr && toggle != nullptr && volume != nullptr && readout != nullptr);

    // 默认系统壁纸：没有音轨，整行置灰；默认关、音量 70
    QVERIFY(!toggle->isEnabled());
    QVERIFY(!volume->isEnabled());
    QVERIFY(!toggle->isChecked());
    QCOMPARE(volume->value(), launcher::kDefaultBackgroundAudioVolume);
    QCOMPARE(readout->text(), QStringLiteral("70%"));

    // 切到「当前壁纸」（视频 / 场景可能带音轨）后可编辑
    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadSettingsDialog::settingsEdited);
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::WallpaperEngine));
    QVERIFY(toggle->isEnabled());

    toggle->setChecked(true);
    QVERIFY(dialog.editedSettings().backgroundAudioEnabled);
    QVERIFY2(spy.count() >= 1, "勾选开关必须发 settingsEdited");
    // 打开开关后音量滑杆才可拖
    QVERIFY(volume->isEnabled());

    const qint32 before = spy.count();
    volume->setValue(35);
    QCOMPARE(volume->value(), 35);
    QCOMPARE(dialog.editedSettings().backgroundAudioVolume, 35);
    QCOMPARE(readout->text(), QStringLiteral("35%"));
    QVERIFY2(spy.count() > before, "拖音量必须发 settingsEdited");

    // 切回纯色：整行重新置灰，但已选的值保留（切回壁纸后还在）
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::SolidColor));
    QVERIFY(!toggle->isEnabled());
    QVERIFY(!volume->isEnabled());
    QVERIFY(toggle->isChecked());
    QCOMPARE(dialog.editedSettings().backgroundAudioVolume, 35);
}

void LaunchPadSettingsDialogTest::backgroundSource_switchesPageAndKeepsPath()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
    auto* source = findByName<my_dock::ui::SegmentedControl>(&dialog, "backgroundSourceControl");
    auto* stack = findByName<QStackedWidget>(&dialog, "backgroundSourceStack");
    QLineEdit* pathEdit = findByName<QLineEdit>(&dialog, "backgroundPathEdit");
    QPushButton* browse = findByName<QPushButton>(&dialog, "backgroundBrowseButton");
    QSlider* blur = findByName<QSlider>(&dialog, "blurSlider");
    QLineEdit* colorEdit = findByName<QLineEdit>(&dialog, "backgroundColorEdit");
    QVERIFY(source != nullptr && stack != nullptr && pathEdit != nullptr && browse != nullptr &&
            blur != nullptr && colorEdit != nullptr);

    // 默认系统壁纸：图片路径与颜色控件都不可用，模糊可用
    QCOMPARE(source->currentIndex(),
             static_cast<qint32>(LaunchPadBackgroundSource::SystemWallpaper));
    QCOMPARE(stack->currentIndex(), 0);
    QVERIFY(!pathEdit->isEnabled());
    QVERIFY(!browse->isEnabled());
    QVERIFY(!colorEdit->isEnabled());
    QVERIFY(blur->isEnabled());

    // 切到图片：路径行可用；写回路径后设置同步
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::CustomImage));
    QCOMPARE(stack->currentIndex(), 3);
    QVERIFY(pathEdit->isEnabled());
    QVERIFY(browse->isEnabled());
    const QString picked = QStringLiteral("D:/wallpapers/dock.png");
    pathEdit->setText(picked);
    QCOMPARE(dialog.editedSettings().backgroundPath, picked);

    // 切到纯色：模糊禁用、颜色控件可用，但路径值保留
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::SolidColor));
    QCOMPARE(stack->currentIndex(), 1);
    QVERIFY(!blur->isEnabled());
    QVERIFY(colorEdit->isEnabled());
    QVERIFY2(dialog.editedSettings().backgroundPath == picked,
             "switching away from image must keep the last path for switching back");

    // 切回图片：路径仍在，输入框重新可用
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::CustomImage));
    QCOMPARE(pathEdit->text(), picked);
    QVERIFY(pathEdit->isEnabled());
    QVERIFY(blur->isEnabled());
}

void LaunchPadSettingsDialogTest::solidSource_acceptsColorAndRejectsInvalid()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(makeSolidSettings(), defaultSkin(), nullptr);
    dialog.show();
    QTRY_VERIFY(dialog.isVisible());
    auto* source = findByName<my_dock::ui::SegmentedControl>(&dialog, "backgroundSourceControl");
    auto* stack = findByName<QStackedWidget>(&dialog, "backgroundSourceStack");
    QLineEdit* colorEdit = findByName<QLineEdit>(&dialog, "backgroundColorEdit");
    QSlider* blur = findByName<QSlider>(&dialog, "blurSlider");
    QVERIFY(source != nullptr && stack != nullptr && colorEdit != nullptr && blur != nullptr);
    QCOMPARE(source->currentIndex(), static_cast<qint32>(LaunchPadBackgroundSource::SolidColor));
    QCOMPARE(stack->currentIndex(), 1);
    QCOMPARE(colorEdit->text(), QStringLiteral("#abcdef"));
    QVERIFY(!blur->isEnabled());
    // 模糊滑杆保留原值，切回其它来源后恢复
    QCOMPARE(blur->value(), 55);

    colorEdit->selectAll();
    QTest::keyClicks(colorEdit, QStringLiteral("#112233"));
    QCOMPARE(dialog.editedSettings().backgroundColor, QStringLiteral("#112233"));

    // 非法输入：失焦后恢复上一个合法值，不改设置
    colorEdit->setText(QStringLiteral("#xyz"));
    QTest::keyClick(colorEdit, Qt::Key_Return);
    QCOMPARE(colorEdit->text(), QStringLiteral("#112233"));
    QCOMPARE(dialog.editedSettings().backgroundColor, QStringLiteral("#112233"));

    // 切到系统壁纸：模糊恢复可用
    source->setCurrentIndex(static_cast<qint32>(LaunchPadBackgroundSource::SystemWallpaper));
    QVERIFY(blur->isEnabled());
    QCOMPARE(blur->value(), 55);
}

void LaunchPadSettingsDialogTest::resetToDefaults_restoresDefaults()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(makeCustomSettings(), defaultSkin(), nullptr);
    QSignalSpy spy(&dialog, &my_dock::ui::LaunchPadSettingsDialog::settingsEdited);
    QPushButton* reset = findByName<QPushButton>(&dialog, "resetButton");
    QVERIFY2(reset != nullptr, "dialog has no resetButton");

    reset->click();

    // 回填控件期间的信号必须被吞掉：一次复位只发一次设置
    QCOMPARE(spy.count(), 1);
    const LaunchPadSettings emitted = qvariant_cast<LaunchPadSettings>(spy.at(0).at(0));
    QCOMPARE(emitted.areaPercent, kDefaultAreaPercent);
    QCOMPARE(emitted.iconSize, 72);
    QCOMPARE(emitted.cellSizePercent, 200);
    QCOMPARE(emitted.showNames, true);
    QCOMPARE(emitted.backgroundSource, LaunchPadBackgroundSource::SystemWallpaper);
    QCOMPARE(emitted.backgroundColor, launcher::defaultBackgroundColor());
    QVERIFY(emitted.backgroundPath.isEmpty());
    QCOMPARE(emitted.backgroundBlur, launcher::kMinBackgroundBlur);
    QCOMPARE(emitted.backgroundOpacity, kDefaultBackgroundOpacity);

    // 控件也回到同一组值（不能让界面与导出值不一致）
    QCOMPARE(findByName<QSpinBox>(&dialog, "areaSpin")->value(), kDefaultAreaPercent);
    QCOMPARE(findByName<QSpinBox>(&dialog, "iconSizeSpin")->value(), 72);
    QCOMPARE(findByName<QSpinBox>(&dialog, "cellSizeSpin")->value(), 200);
    QVERIFY(findByName<QCheckBox>(&dialog, "showNamesCheck")->isChecked());
    QCOMPARE(findByName<QSlider>(&dialog, "blurSlider")->value(), launcher::kMinBackgroundBlur);
    QCOMPARE(findByName<QSlider>(&dialog, "backgroundOpacitySlider")->value(),
             kDefaultBackgroundOpacity);
    QCOMPARE(findByName<my_dock::ui::SegmentedControl>(&dialog, "backgroundSourceControl")
                 ->currentIndex(),
             0);
    QCOMPARE(findByName<QStackedWidget>(&dialog, "backgroundSourceStack")->currentIndex(), 0);
    QVERIFY(findByName<QSlider>(&dialog, "blurSlider")->isEnabled());
    QVERIFY(!findByName<QLineEdit>(&dialog, "backgroundColorEdit")->isEnabled());
    QVERIFY(!findByName<QLineEdit>(&dialog, "backgroundPathEdit")->isEnabled());
    QCOMPARE(findByName<QLineEdit>(&dialog, "backgroundPathEdit")->text(), QString());
    QCOMPARE(findByName<QLineEdit>(&dialog, "backgroundColorEdit")->text(),
             launcher::defaultBackgroundColor());
}

void LaunchPadSettingsDialogTest::closeButtons_closeDialog()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    {
        my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
        QPushButton* close = findByName<QPushButton>(&dialog, "closeButton");
        QVERIFY2(close != nullptr, "dialog has no closeButton");
        // click() 走 reject()；用例不 exec()，因此不会阻塞
        close->click();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
    }
    {
        my_dock::ui::LaunchPadSettingsDialog dialog(LaunchPadSettings(), defaultSkin(), nullptr);
        QPushButton* cross = findButton(&dialog, QStringLiteral("×"));
        QVERIFY2(cross != nullptr, "dialog has no title-bar close button");
        cross->click();
        QCOMPARE(dialog.result(), int(QDialog::Rejected));
    }
}

void LaunchPadSettingsDialogTest::spinButtons_stepValueOnClick()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(makeCustomSettings(), defaultSkin(), nullptr);
    // 必须 show()：布局与平台窗口都要真实建立，QTest 的鼠标事件才会走到命中测试上
    dialog.show();
    QTRY_VERIFY(dialog.isVisible());

    QSpinBox* spin = findByName<QSpinBox>(&dialog, "iconSizeSpin");
    QVERIFY2(spin != nullptr, "dialog has no iconSizeSpin");
    QTRY_VERIFY(spin->width() > 0 && spin->height() > 0);

    const QRect upRect = spinSubControlRect(spin, QStyle::SC_SpinBoxUp);
    const QRect downRect = spinSubControlRect(spin, QStyle::SC_SpinBoxDown);
    const QRect editRect = spinSubControlRect(spin, QStyle::SC_SpinBoxEditField);

    // 回归守卫：只给 QSpinBox 设 padding 时上调按钮没有几何（或落到框外），点击会被忽略
    QVERIFY2(!upRect.isEmpty(), "上调按钮没有几何，检查 QSpinBox::up-button 样式");
    QVERIFY2(!downRect.isEmpty(), "下调按钮没有几何，检查 QSpinBox::down-button 样式");
    QVERIFY2(spin->rect().contains(upRect.center()), "上调按钮落在数字框外，用户点不到");
    QVERIFY2(spin->rect().contains(downRect.center()), "下调按钮落在数字框外，用户点不到");
    // 文字区是数字框里的子控件：它若盖住按钮，真实点击会落到输入区而不是按钮上
    QVERIFY2(!editRect.contains(upRect.center()), "文字区盖住了上调按钮");
    QVERIFY2(!editRect.contains(downRect.center()), "文字区盖住了下调按钮");

    const qint32 step = spin->singleStep();
    const qint32 start = spin->value();

    QTest::mouseClick(spin, Qt::LeftButton, Qt::NoModifier, upRect.center());
    QCOMPARE(spin->value(), start + step);
    // 点击要走到真实的改值路径（控件改值 → settingsEdited → 设置同步）
    QCOMPARE(dialog.editedSettings().iconSize, start + step);

    const qint32 afterUp = spin->value();
    QTest::mouseClick(spin, Qt::LeftButton, Qt::NoModifier, downRect.center());
    QCOMPARE(spin->value(), afterUp - step);
    QCOMPARE(dialog.editedSettings().iconSize, afterUp - step);
}

void LaunchPadSettingsDialogTest::mouseDrag_doesNotMoveWindow()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例需要 MYDOCK_GUI_TESTS=1");
    }

    my_dock::ui::LaunchPadSettingsDialog dialog(makeCustomSettings(), defaultSkin(), nullptr);
    dialog.move(160, 120);
    const QPoint start = dialog.pos();

    // 真实拖动路径：按在标题 QLabel 上，它不接收鼠标事件 → 冒泡到面板 → 冒泡到对话框。
    // 位置由启动台的滑入滑出接管，这条冒泡路径上的按压与移动都不该让窗口移位。
    QLabel* title = findByName<QLabel>(&dialog, "title");
    QVERIFY2(title != nullptr, "面板没有标题 QLabel");
    MousePressCounter counter;
    dialog.installEventFilter(&counter);
    sendMouse(title, QEvent::MouseButtonPress, QPoint(10, 8), start + QPoint(10, 8), Qt::LeftButton,
              Qt::LeftButton);
    // 按压必须真的冒泡到对话框，否则下面的「位置不变」证明不了任何事
    QCOMPARE(counter.presses, 1);
    sendMouse(&dialog, QEvent::MouseMove, QPoint(10, 58), start + QPoint(10, 58), Qt::NoButton,
              Qt::LeftButton);
    QCOMPARE(dialog.pos(), start);

    // 面板本体的空白处（底部弹簧区）同样不提供拖动
    sendMouse(&dialog, QEvent::MouseMove, QPoint(60, 200), start + QPoint(60, 200), Qt::NoButton,
              Qt::LeftButton);
    QCOMPARE(dialog.pos(), start);
    sendMouse(&dialog, QEvent::MouseButtonRelease, QPoint(60, 200), start + QPoint(60, 200),
              Qt::LeftButton, Qt::NoButton);
    QCOMPARE(dialog.pos(), start);
    dialog.removeEventFilter(&counter);
}

QTEST_MAIN(LaunchPadSettingsDialogTest)
#include "tst_launchpadsettingsdialog.moc"
