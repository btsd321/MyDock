/**
 * @file   tst_uikit.cpp
 * @brief  窗口美化组件用例：令牌派生、分段选择器交互、卡片与空状态的骨架。
 *
 * @details
 * 只构造控件与皮肤数据，不依赖真实桌面：`LABELS widget` 由 helper 注入
 * `QT_QPA_PLATFORM=minimal`。断言覆盖「深色皮肤卡片提亮、浅色皮肤卡片压暗」、
 * 「选中下标越界钳制并入信号」、「空状态按钮显隐」这几条会回归的逻辑。
 */

#include <QColor>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringList>
#include <QtTest>

#include "render/Skin.hpp"
#include "ui/common/EmptyState.hpp"
#include "ui/common/PageHeader.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/common/SettingCard.hpp"
#include "ui/common/UiStyle.hpp"

namespace
{
/**
 * @brief 造一份颜色齐全的皮肤。
 * @param light 是否浅色皮肤。
 * @return 皮肤副本。
 */
my_dock::render::SkinSpec makeSkin(bool light)
{
    my_dock::render::SkinSpec skin;
    skin.id = QStringLiteral("unit-test");
    skin.opacity = 100;
    skin.colors.panelBackground = light ? QColor(0xF2, 0xF4, 0xF7) : QColor(0x0B, 0x10, 0x18);
    skin.colors.panelBorder = light ? QColor(0x10, 0x10, 0x10, 80) : QColor(0xFF, 0xFF, 0xFF, 26);
    skin.colors.text = light ? QColor(0x18, 0x1C, 0x22) : QColor(0xE8, 0xED, 0xF5);
    skin.colors.textDim = light ? QColor(0x55, 0x5F, 0x6D) : QColor(0x9A, 0xA7, 0xB8);
    skin.colors.selection = QColor(0x58, 0xC8, 0xE8);
    return skin;
}

/// 颜色相对亮度，用于断言「卡片比窗口亮 / 暗」。
qreal luminance(const QColor& color)
{
    return 0.299 * color.redF() + 0.587 * color.greenF() + 0.114 * color.blueF();
}

my_dock::ui::UiStyle darkStyle()
{
    return my_dock::ui::uiStyleFromSkin(makeSkin(false));
}

my_dock::ui::UiStyle lightStyle()
{
    return my_dock::ui::uiStyleFromSkin(makeSkin(true));
}
}  // namespace

class UiKitTest : public QObject
{
    Q_OBJECT

private slots:
    void tokens_darkCardIsLighter();
    void tokens_lightCardIsDarker();
    void tokens_accentFollowsSkin();
    void segmented_clampsAndEmits();
    void segmented_itemsRoundTrip();
    void settingCard_exposesContentLayout();
    void pageHeader_sizeHintFitsTitle();
    void emptyState_actionVisibility();
};

void UiKitTest::tokens_darkCardIsLighter()
{
    const auto style = darkStyle();
    QVERIFY(luminance(style.card) > luminance(style.window));
    QVERIFY(luminance(style.cardHover) > luminance(style.card));
}

void UiKitTest::tokens_lightCardIsDarker()
{
    const auto style = lightStyle();
    QVERIFY(luminance(style.card) < luminance(style.window));
}

void UiKitTest::tokens_accentFollowsSkin()
{
    const auto style = darkStyle();
    QCOMPARE(style.accent.red(), 0x58);
    QCOMPARE(style.accent.green(), 0xC8);
    QCOMPARE(style.accent.blue(), 0xE8);
}

void UiKitTest::segmented_clampsAndEmits()
{
    my_dock::ui::SegmentedControl control;
    control.setStyle(darkStyle());
    control.setItems({QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")});
    QCOMPARE(control.currentIndex(), 0);

    QSignalSpy spy(&control, &my_dock::ui::SegmentedControl::currentChanged);
    control.setCurrentIndex(2);
    QCOMPARE(control.currentIndex(), 2);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 2);

    control.setCurrentIndex(99);
    QCOMPARE(control.currentIndex(), 2);
    QCOMPARE(spy.count(), 1);

    control.setCurrentIndex(-3);
    QCOMPARE(control.currentIndex(), 0);
    QCOMPARE(spy.count(), 2);
}

void UiKitTest::segmented_itemsRoundTrip()
{
    my_dock::ui::SegmentedControl control;
    control.setStyle(darkStyle());
    control.setItems({QStringLiteral("皮肤"), QStringLiteral("透明度")});
    QCOMPARE(control.items().size(), 2);
    QVERIFY(control.sizeHint().height() >= 32);
}

void UiKitTest::settingCard_exposesContentLayout()
{
    my_dock::ui::SettingCard card;
    card.setStyle(darkStyle());
    card.setTitle(QStringLiteral("外观"));
    card.setDescription(QStringLiteral("选择皮肤与透明度"));
    QVERIFY(card.contentLayout() != nullptr);
    QVERIFY(card.sizeHint().height() > 0);
}

void UiKitTest::pageHeader_sizeHintFitsTitle()
{
    my_dock::ui::PageHeader header;
    header.setStyle(darkStyle());
    header.setTitle(QStringLiteral("Dock 设置"));
    header.setSubtitle(QStringLiteral("外观、行为与快捷键"));
    QVERIFY(header.sizeHint().height() >= 40);
}

void UiKitTest::emptyState_actionVisibility()
{
    my_dock::ui::EmptyState state;
    state.setStyle(darkStyle());
    state.setTitle(QStringLiteral("还没有图标"));
    state.setDescription(QStringLiteral("右键空白处添加"));
    QVERIFY(state.actionButton() != nullptr);
    QVERIFY(!state.actionButton()->isVisible());

    QSignalSpy spy(&state, &my_dock::ui::EmptyState::actionTriggered);
    state.setActionText(QStringLiteral("添加图标"));
    QVERIFY(state.actionButton()->text() == QStringLiteral("添加图标"));
    QCOMPARE(spy.count(), 0);
}

QTEST_MAIN(UiKitTest)
#include "tst_uikit.moc"
