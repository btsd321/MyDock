/**
 * @file   tst_menutheme.cpp
 * @brief  右键菜单样式表用例：颜色折算、尺寸常量与图标引用。
 *
 * @details
 * 用例不加载皮肤文件、不创建窗口：直接构造 `render::SkinSpec`，断言生成的样式表里
 * 出现期望的颜色串与关键尺寸。这样即使换肤资源损坏，菜单配色逻辑本身仍可回归。
 */

#include <QColor>
#include <QString>
#include <QStringList>
#include <QtTest>

#include "render/Skin.hpp"
#include "ui/common/MenuTheme.hpp"

namespace
{
/**
 * @brief 造一份颜色齐全的皮肤，颜色值刻意取好识别的数字。
 * @return 皮肤副本。
 */
my_dock::render::SkinSpec makeSkin()
{
    my_dock::render::SkinSpec skin;
    skin.id = QStringLiteral("unit-test");
    skin.opacity = 100;
    skin.colors.panelBackground = QColor(0x10, 0x20, 0x30);  // #ff102030
    skin.colors.panelBorder = QColor(0x11, 0x21, 0x31);
    skin.colors.text = QColor(0x12, 0x22, 0x32);
    skin.colors.textDim = QColor(0x13, 0x23, 0x33);
    skin.colors.hover = QColor(0x14, 0x24, 0x34);
    skin.colors.separator = QColor(0x15, 0x25, 0x35);
    return skin;
}

/**
 * @brief 取样式表里某个选择器的 background-color。
 * @param style 整份样式表。
 * @param selector 选择器原文，例如 `QFrame#panel QScrollBar::handle:vertical`。
 * @return `#AARRGGBB` 形式的颜色串；没匹配到选择器或其块里没有 background-color 时返回空串。
 * @note 按 `}` 切规则、再按 `,` 切选择器逐条比对：多条选择器共用一条规则时
 *       （`…:up-button:hover,…:down-button:hover{…}`）用「选择器紧跟 `{`」的正则会漏配。
 */
QString backgroundColorOf(const QString& style, const QString& selector)
{
    const QStringList rules = style.split(QLatin1Char('}'));
    for (const QString& rule : rules)
    {
        const qsizetype brace = rule.indexOf(QLatin1Char('{'));
        if (brace < 0)
        {
            continue;
        }
        bool selectorMatches = false;
        const QStringList selectors = rule.left(brace).split(QLatin1Char(','));
        for (const QString& candidate : selectors)
        {
            if (candidate.trimmed() == selector)
            {
                selectorMatches = true;
                break;
            }
        }
        if (!selectorMatches)
        {
            continue;
        }
        // 「background-color:」正好 17 个字符，后面紧接 #AARRGGBB
        const QString body = rule.mid(brace + 1);
        const qsizetype marker = body.indexOf(QStringLiteral("background-color:"));
        if (marker < 0)
        {
            return QString();
        }
        const QString color = body.mid(marker + 17, 9);
        return QColor(color).isValid() ? color : QString();
    }
    return QString();
}

/**
 * @brief 取 `#AARRGGBB` 里的 Alpha 分量。
 * @param argb 颜色串。
 * @return 0–255；串不合法时返回 -1。
 */
qint32 alphaOf(const QString& argb)
{
    bool ok = false;
    const qint32 alpha = argb.mid(1, 2).toInt(&ok, 16);
    return ok ? alpha : -1;
}
}  // namespace

/**
 * @brief 菜单主题用例。
 */
class MenuThemeTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 尺寸常量应固定为 16px 图标与 208px 最小宽度。
     */
    void sizes_areStable();

    /**
     * @brief 样式表应包含皮肤颜色、圆角、行高与子菜单 / 勾选标记的图标引用。
     */
    void styleSheet_containsSkinColours();

    /**
     * @brief 皮肤透明度应折算到面板与悬停色上。
     */
    void styleSheet_appliesOpacity();

    /**
     * @brief 皮肤色无效时应退回中性深色，而不是给出 #000000 的透明黑。
     */
    void styleSheet_fallsBackWhenColoursMissing();

    /**
     * @brief 对话框面板样式表同样按皮肤取色，并包含紧凑按钮的 padding 规则。
     */
    void panelStyleSheet_usesSkinColours();

    /**
     * @brief 皮肤色无效时对话框面板也必须可读。
     */
    void panelStyleSheet_fallsBackWhenColoursMissing();

    /**
     * @brief 数字框与滚动条的子控件规则必须写全（缺了会退回系统样式 / 按钮点不到）。
     */
    void panelStyleSheet_stylesSpinBoxAndScrollBar();

    /**
     * @brief 菜单文字色也要乘皮肤透明度（图标染色与文字同口径）。
     */
    void menuTextColor_foldsOpacity();
};

void MenuThemeTest::sizes_areStable()
{
    QCOMPARE(my_dock::ui::menuIconSize(), qint32(16));
    QCOMPARE(my_dock::ui::menuMinimumWidth(), qint32(208));
}

void MenuThemeTest::styleSheet_containsSkinColours()
{
    const QString style = my_dock::ui::menuStyleSheet(makeSkin());

    // 面板背景 / 边框 / 文字 / 次要文字 / 悬停 / 分隔线
    QVERIFY2(style.contains(QStringLiteral("#ff102030")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff112131")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff122232")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff132333")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff142434")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff152535")), qPrintable(style));

    // 尺寸与图标：改这些值要同步 MenuTheme.hpp 里的常量
    QVERIFY2(style.contains(QStringLiteral("border-radius:10px")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("font-size:13px")), qPrintable(style));
    // 子菜单箭头 / 勾选标记交给 Qt 原生绘制（图片是黑色不染色，深色皮肤下看不见），
    // 样式表里不应再出现图片引用
    QVERIFY2(!style.contains(QStringLiteral(".svg")), qPrintable(style));
}

void MenuThemeTest::styleSheet_appliesOpacity()
{
    my_dock::render::SkinSpec skin = makeSkin();
    skin.opacity = 50;
    const QString style = my_dock::ui::menuStyleSheet(skin);

    // Alpha 255 × 50% ≈ 128（0x80）：面板与悬停色都要按同一口径折算
    QVERIFY2(style.contains(QStringLiteral("#80102030")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#80142434")), qPrintable(style));
}

void MenuThemeTest::styleSheet_fallsBackWhenColoursMissing()
{
    my_dock::render::SkinSpec skin;  // 颜色全部无效
    const QString style = my_dock::ui::menuStyleSheet(skin);

    // 仍然要给出可读的深色面板与浅色文字，而不是透明黑 / 纯黑文字
    QVERIFY2(style.contains(QStringLiteral("#ec202024")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ffececec")), qPrintable(style));
    QVERIFY2(!style.isEmpty(), "stylesheet must never be empty");
}

void MenuThemeTest::panelStyleSheet_usesSkinColours()
{
    const QString style = my_dock::ui::panelStyleSheet(makeSkin());
    // 面板 / 边框 / 文字都要来自皮肤；紧凑按钮规则决定 22px 方按钮不被内边距吃掉
    QVERIFY2(style.contains(QStringLiteral("#ff102030")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff112131")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ff122232")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QFrame#panel")), qPrintable(style));
    // 占位符必须全部被 arg() 吃掉：漏绑定会在界面上原样显示 %10 之类的字符串
    QVERIFY2(!style.contains(QLatin1Char('%')), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QPushButton#compact")), qPrintable(style));
}

void MenuThemeTest::panelStyleSheet_fallsBackWhenColoursMissing()
{
    my_dock::render::SkinSpec skin;  // 颜色全部无效
    const QString style = my_dock::ui::panelStyleSheet(skin);
    QVERIFY2(!style.isEmpty(), "panel stylesheet must never be empty");
    QVERIFY2(style.contains(QStringLiteral("#ec202024")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("#ffececec")), qPrintable(style));
}

void MenuThemeTest::menuTextColor_foldsOpacity()
{
    my_dock::render::SkinSpec skin = makeSkin();
    QCOMPARE(my_dock::ui::menuTextColor(skin), skin.colors.text);

    skin.opacity = 50;
    const QColor faded = my_dock::ui::menuTextColor(skin);
    QCOMPARE(faded.alpha(), 128);
    QCOMPARE(faded.rgb(), skin.colors.text.rgb());

    // 未配文字色时回退到中性浅色，而不是无效色
    my_dock::render::SkinSpec empty;
    QVERIFY(my_dock::ui::menuTextColor(empty).isValid());
}

void MenuThemeTest::panelStyleSheet_stylesSpinBoxAndScrollBar()
{
    const QString style = my_dock::ui::panelStyleSheet(makeSkin());

    // 数字框上下按钮：必须自带 subcontrol-origin / subcontrol-position 与尺寸，
    // 只给 QSpinBox 设 padding 时 Qt 会按原生样式推算矩形，上调按钮点不到
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::up-button")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::down-button")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("subcontrol-position:top right")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("subcontrol-position:bottom right")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::up-arrow")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::down-arrow")), qPrintable(style));
    // 箭头三角的「透明边」写成 rgba(...,0)：关键字 transparent 会被 Qt 判定为
    // 「相邻边不上色」，上/下边框退化成铺满宽度的矩形横条，画不出三角
    QVERIFY2(style.contains(QStringLiteral("rgba(255,255,255,0)")), qPrintable(style));

    // 滚动条：粗细与 panelScrollBarExtent() 同一口径，滑块 / 去箭头 / 透明轨道都要在
    const QString extent = QStringLiteral("%1px").arg(my_dock::ui::panelScrollBarExtent());
    QVERIFY2(style.contains(QStringLiteral("QScrollBar:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar:horizontal")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("width:%1").arg(extent)), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("height:%1").arg(extent)), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::handle:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::handle:horizontal")), qPrintable(style));
    // 上下箭头去掉（add-line / sub-line 宽高 0），空白区透明，整条轨道都能拖
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::add-line:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::sub-line:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::add-page:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QScrollBar::sub-page:vertical")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("width:0px;height:0px")), qPrintable(style));

    // 禁用态：按钮带退回控件底色、箭头退成次要文字色，否则禁用时看起来仍可点
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::up-button:disabled")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::down-button:disabled")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::up-arrow:disabled")), qPrintable(style));
    QVERIFY2(style.contains(QStringLiteral("QSpinBox::down-arrow:disabled")), qPrintable(style));

    // 按下态必须是「surface 角色递进」（默认 < hover < 按住），不能拿 textDim 当填充：
    // 箭头与滚动条滑块本体也是文字色，填充跟着文字色走会掉到约 2:1 的对比度。
    // 用一份 hover 只有 10% 白的玻璃类皮肤，三档底色才会真的不同（makeSkin() 的
    // hover 是不透明色，三档会全部落到同一个 #ff142434，测不出递进）。
    my_dock::render::SkinSpec glass = makeSkin();
    glass.colors.hover = QColor(255, 255, 255, 26);
    const QString glassStyle = my_dock::ui::panelStyleSheet(glass);
    const QString textDim = QStringLiteral("#ff132333");  // makeSkin() 里 textDim 的颜色串

    const QString spinUp =
        backgroundColorOf(glassStyle, QStringLiteral("QFrame#panel QSpinBox::up-button"));
    const QString spinUpHover =
        backgroundColorOf(glassStyle, QStringLiteral("QFrame#panel QSpinBox::up-button:hover"));
    const QString spinUpPressed =
        backgroundColorOf(glassStyle, QStringLiteral("QFrame#panel QSpinBox::up-button:pressed"));
    QVERIFY2(!spinUp.isEmpty() && !spinUpHover.isEmpty() && !spinUpPressed.isEmpty(),
             qPrintable(glassStyle));
    QVERIFY2(spinUpPressed != textDim, "数字框按下态用了 textDim，箭头会看不清");
    QVERIFY2(alphaOf(spinUpHover) >= alphaOf(spinUp), "hover 底色要比默认更强");
    QVERIFY2(alphaOf(spinUpPressed) > alphaOf(spinUpHover), "按下底色要比 hover 更强");

    const QString handle =
        backgroundColorOf(glassStyle, QStringLiteral("QFrame#panel QScrollBar::handle:vertical"));
    const QString handleHover = backgroundColorOf(
        glassStyle, QStringLiteral("QFrame#panel QScrollBar::handle:vertical:hover"));
    const QString handlePressed = backgroundColorOf(
        glassStyle, QStringLiteral("QFrame#panel QScrollBar::handle:vertical:pressed"));
    QVERIFY2(!handle.isEmpty() && !handleHover.isEmpty() && !handlePressed.isEmpty(),
             qPrintable(glassStyle));
    QVERIFY2(handlePressed != textDim, "滚动条按下态用了 textDim，滑块会几乎变白");
    QVERIFY2(alphaOf(handleHover) >= alphaOf(handle), "hover 滑块要比默认更强");
    QVERIFY2(alphaOf(handlePressed) > alphaOf(handleHover), "按下滑块要比 hover 更强");
}

QTEST_GUILESS_MAIN(MenuThemeTest)
#include "tst_menutheme.moc"
