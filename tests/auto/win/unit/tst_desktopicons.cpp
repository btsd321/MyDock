/**
 * @file   tst_desktopicons.cpp
 * @brief  DesktopIcons
 * 单元测试：查询能区分「已隐藏」与「查询失败」，切换用「设为当前值」不改变外观。
 *
 * @details
 * 「切换桌面图标」的操作对象是**用户真实桌面**，自动翻转会干扰维护者正在做的事，
 * 因此这里的用例只做两件事：
 * - `isVisible()` 只读：`nullopt` 必须带非空错误，`true` / `false` 必须无错误；
 * - `setVisible(current)` 把状态设成"当前值"，等价于不变，只验证调用链路可用。
 *
 * 写路径失败（例如会话里没有桌面视图）用 `QSKIP` 而不是让用例"绿色通过"：
 * 没验证到就是没验证到，不能伪装成通过。
 *
 * 真正的「隐藏 → 显示」验收必须在 Windows 沙盒里人工做，步骤写在模块交付报告里。
 */
#include <QString>
#include <optional>

#include <QtTest/QtTest>

#include "win/shell/DesktopIcons.hpp"

namespace
{
/**
 * @brief 把查询结果转成便于断言的文本。
 * @param visible 查询结果。
 * @return `visible` / `hidden` / `error`。
 */
const char* describe(const std::optional<bool>& visible)
{
    if (!visible.has_value())
    {
        return "error";
    }
    return visible.value() ? "visible" : "hidden";
}
}  // namespace

/**
 * @brief DesktopIcons 测试夹具。
 */
class DesktopIconsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 查询要么给出可见性，要么给出错误；「已隐藏」不能被当成失败。
     */
    void isVisible_distinguishesHiddenFromError();

    /**
     * @brief 把可见性设成当前值（不改变外观）应成功；写路径不可用时跳过而不是判过。
     */
    void setVisible_currentState_isIdempotent();
};

void DesktopIconsTest::isVisible_distinguishesHiddenFromError()
{
    QString error;
    const std::optional<bool> visible = my_dock::win::DesktopIcons::isVisible(&error);
    if (!visible.has_value())
    {
        // 失败必须有原因：没有桌面视图（资源管理器未运行）时不允许静默返回 nullopt
        QVERIFY2(!error.isEmpty(), "查询失败但没有给出原因");
        // 不传 error 时同样不能崩
        QVERIFY(!my_dock::win::DesktopIcons::isVisible().has_value());
        return;
    }

    // 有值即成功：error 必须为空，false 表示「图标已隐藏」而不是失败
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY2(!error.contains(QStringLiteral("失败")),
             qPrintable(QStringLiteral("查询成功却带着错误文本：%1").arg(error)));
    // 再查一次结果应稳定（只读操作没有副作用）
    QString again;
    const std::optional<bool> second = my_dock::win::DesktopIcons::isVisible(&again);
    QVERIFY2(second.has_value(), qPrintable(again));
    QCOMPARE(second.value(), visible.value());
    QVERIFY2(again.isEmpty(), qPrintable(again));
}

void DesktopIconsTest::setVisible_currentState_isIdempotent()
{
    QString readError;
    const std::optional<bool> visible = my_dock::win::DesktopIcons::isVisible(&readError);
    if (!visible.has_value())
    {
        QSKIP(qPrintable(QStringLiteral("当前环境读不到桌面图标状态：%1").arg(readError)));
    }

    // 关键：传的是当前值，不改变桌面外观
    QString writeError;
    if (!my_dock::win::DesktopIcons::setVisible(visible.value(), &writeError))
    {
        // 写路径不可用（无桌面视图 / COM 受限）不是本模块的缺陷，但也不能假装通过
        QSKIP(qPrintable(QStringLiteral("当前环境无法切换桌面图标：%1").arg(writeError)));
    }

    QString recheckError;
    const std::optional<bool> rechecked = my_dock::win::DesktopIcons::isVisible(&recheckError);
    QVERIFY2(rechecked.has_value(), qPrintable(recheckError));
    QCOMPARE(describe(rechecked), describe(visible));
}

QTEST_GUILESS_MAIN(DesktopIconsTest)

#include "tst_desktopicons.moc"
