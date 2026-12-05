/**
 * @file   tst_menuactionicons.cpp
 * @brief  菜单动作图标用例：每个动作都必须能取到可解码的 16px 图标。
 *
 * @details 用例带 qrc（与 my_dock 共用素材清单），所以同时覆盖三件事：
 *          - 枚举新增了动作但 `iconResource()` 忘了补 case；
 *          - qrc 漏登记某个 svg；
 *          - 运行环境缺 SVG 插件（此时 `menuIcon()` 返回空图标，用例失败并指明是哪个动作）。
 */

#include <QIcon>
#include <QImage>
#include <QSize>
#include <QString>
#include <QtTest>

#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuActionIconsTestApi.hpp"
#include "ui/common/MenuTheme.hpp"

namespace
{
/**
 * @brief 把动作转成用例可读的名字。
 * @param action 菜单动作。
 * @return 枚举值的十进制文本（枚举没有字符串化，够定位即可）。
 */
QString actionName(my_dock::ui::MenuAction action)
{
    return QString::number(static_cast<qint32>(action));
}
}  // namespace

/**
 * @brief 菜单动作图标用例。
 */
class MenuActionIconsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief GUI 用例门控：QTEST_MAIN 会构造 QApplication，需要可用的平台插件。
     */
    void initTestCase();

    /**
     * @brief 动作清单非空，且每个动作都能解码出图标。
     */
    void everyActionHasDecodableIcon();

    /**
     * @brief 同一动作重复取图标应返回等价对象（走缓存，不重复解码）。
     */
    void repeatedLookupIsStable();

    /**
     * @brief 染色必须生效且落到像素上（否则深色面板上图标是一团黑）。
     */
    void tintProducesDistinctIcon();
};

void MenuActionIconsTest::initTestCase()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
}

void MenuActionIconsTest::everyActionHasDecodableIcon()
{
    const QList<my_dock::ui::MenuAction> actions = my_dock::ui::allMenuActions();
    QVERIFY2(!actions.isEmpty(), "allMenuActions() must not be empty");

    for (const my_dock::ui::MenuAction action : actions)
    {
        const QIcon icon = my_dock::ui::menuIcon(action);
        QVERIFY2(!icon.isNull(),
                 qPrintable(QStringLiteral("menu icon missing for action ") + actionName(action)));
        QVERIFY2(
            !icon.pixmap(QSize(my_dock::ui::menuIconSize(), my_dock::ui::menuIconSize())).isNull(),
            qPrintable(QStringLiteral("menu icon not decodable for action ") + actionName(action)));
    }
}

void MenuActionIconsTest::repeatedLookupIsStable()
{
    const QList<my_dock::ui::MenuAction> actions = my_dock::ui::allMenuActions();
    for (const my_dock::ui::MenuAction action : actions)
    {
        const QIcon first = my_dock::ui::menuIcon(action);
        // 基线取在「第一次查完之后」：单独跑本用例时首查是 miss，取全局基线会误判
        const qsizetype afterFirst = my_dock::ui::MenuActionIconsTestApi::decodeCount();
        const QIcon second = my_dock::ui::menuIcon(action);
        QCOMPARE(my_dock::ui::MenuActionIconsTestApi::decodeCount(), afterFirst);
        // QIcon 是隐式共享的：缓存命中时两次取到的是同一份数据
        QVERIFY2(first.cacheKey() == second.cacheKey(),
                 qPrintable(QStringLiteral("menu icon lookup not cached for action ") +
                            actionName(action)));
    }
}

void MenuActionIconsTest::tintProducesDistinctIcon()
{
    const QIcon plain = my_dock::ui::menuIcon(my_dock::ui::MenuAction::Open);
    const QIcon tinted =
        my_dock::ui::menuIcon(my_dock::ui::MenuAction::Open, QColor(255, 255, 255));
    QVERIFY2(!plain.isNull(), "untinted icon must decode");
    QVERIFY2(!tinted.isNull(), "tinted icon must decode");
    QVERIFY2(plain.cacheKey() != tinted.cacheKey(), "tint must rebuild the icon");

    // 同一染色值重复取要命中缓存
    const QIcon again = my_dock::ui::menuIcon(my_dock::ui::MenuAction::Open, QColor(255, 255, 255));
    QVERIFY2(again.cacheKey() == tinted.cacheKey(), "tinted lookup must be cached");

    // 染色要真的落到像素上：取一张红色染色的位图，必须存在不透明且接近红色的像素
    const QImage image = my_dock::ui::menuIcon(my_dock::ui::MenuAction::Open, QColor(255, 0, 0))
                             .pixmap(16, 16)
                             .toImage();
    QVERIFY2(!image.isNull(), "tinted pixmap must decode");
    bool hasTintedPixel = false;
    for (qint32 y = 0; y < image.height() && !hasTintedPixel; ++y)
    {
        for (qint32 x = 0; x < image.width(); ++x)
        {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.alpha() > 0 && pixel.red() > 200 && pixel.green() < 60 && pixel.blue() < 60)
            {
                hasTintedPixel = true;
                break;
            }
        }
    }
    QVERIFY2(hasTintedPixel, "tinted icon must contain pixels of the tint colour");
}

QTEST_MAIN(MenuActionIconsTest)
#include "tst_menuactionicons.moc"
