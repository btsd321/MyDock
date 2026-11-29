/**
 * @file   tst_windowbackdrop.cpp
 * @brief  WindowBackdrop 的测试：能力查询、非法句柄与真实窗口上的降级行为。
 *
 * @details
 * 亚克力是可选效果，本机可能是 Win10、远程桌面或 DWM 合成关闭，因此用例**不断言一定成功**：
 * - 纯逻辑用例（版本查询、非法句柄）直接在 ctest 里跑；
 * - 需要真实窗口的用例默认跳过，只在设置了 `MYDOCK_GUI_TESTS` 时执行
 *   （scripts/run-gui-tests-sandbox.ps1），并只断言「不崩溃 + 返回值符合契约」。
 */
#include <QApplication>
#include <QWidget>

#include <QtTest/QtTest>

#include "win/system/WindowBackdrop.hpp"

/**
 * @brief WindowBackdrop 测试夹具。
 */
class WindowBackdropTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 能力查询可调用、返回稳定结果，并打印本机的实际能力。
     */
    void isSupported_returnsBool();

    /**
     * @brief 句柄为 0 时启用与关闭都必须返回 false。
     */
    void enableAndDisable_nullHandle_returnsFalse();

    /**
     * @brief 负句柄同样必须被拒绝，不能落到系统调用。
     */
    void enableAcrylic_negativeHandle_returnsFalse();

    /**
     * @brief 真实窗口上启用 / 关闭不崩溃，返回值符合「false 或与 isSupported() 一致」。
     */
    void enableAndDisable_realWindow_doesNotCrash();

    /**
     * @brief 同一窗口连续启用两次不崩溃，且两次结果一致（幂等）。
     */
    void enableAcrylic_twice_isIdempotent();
};

void WindowBackdropTest::isSupported_returnsBool()
{
    const bool supported = my_dock::win::WindowBackdrop::isSupported();
    qInfo() << "WindowBackdrop::isSupported() =" << supported;

    // 纯版本查询，没有副作用：连续两次必须一致
    QCOMPARE(my_dock::win::WindowBackdrop::isSupported(), supported);
}

void WindowBackdropTest::enableAndDisable_nullHandle_returnsFalse()
{
    QVERIFY(!my_dock::win::WindowBackdrop::enableAcrylic(0));
    QVERIFY(!my_dock::win::WindowBackdrop::disable(0));
}

void WindowBackdropTest::enableAcrylic_negativeHandle_returnsFalse()
{
    QVERIFY(!my_dock::win::WindowBackdrop::enableAcrylic(-1));
    QVERIFY(!my_dock::win::WindowBackdrop::disable(-1));
}

void WindowBackdropTest::enableAndDisable_realWindow_doesNotCrash()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    // 与 dock 窗口同类配置：无边框 + 透明背景；不需要 show，winId() 就会创建原生窗口
    QWidget window;
    window.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
    window.setAttribute(Qt::WA_TranslucentBackground);
    window.resize(320, 80);

    const qintptr handle = static_cast<qintptr>(window.winId());
    QVERIFY2(handle > 0, "winId() did not produce a native window handle");

    const bool supported = my_dock::win::WindowBackdrop::isSupported();
    const bool enabled = my_dock::win::WindowBackdrop::enableAcrylic(handle);
    qInfo() << "enableAcrylic on real window =" << enabled << " isSupported =" << supported;

    // 契约：要么返回 false（不支持 / 失败），要么与 isSupported() 一致；
    // 不允许在系统不支持时谎报成功
    QVERIFY2(!enabled || supported, "enableAcrylic returned true while isSupported() is false");

    const bool disabled = my_dock::win::WindowBackdrop::disable(handle);
    qInfo() << "disable on real window =" << disabled;
    QVERIFY2(!disabled || supported, "disable returned true while isSupported() is false");
}

void WindowBackdropTest::enableAcrylic_twice_isIdempotent()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    QWidget window;
    window.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint);
    window.setAttribute(Qt::WA_TranslucentBackground);
    window.resize(320, 80);

    const qintptr handle = static_cast<qintptr>(window.winId());
    QVERIFY2(handle > 0, "winId() did not produce a native window handle");

    const bool first = my_dock::win::WindowBackdrop::enableAcrylic(handle);
    const bool second = my_dock::win::WindowBackdrop::enableAcrylic(handle);
    // 同一个窗口、同一套系统能力，重复启用的结果必须一致
    QCOMPARE(second, first);

    // 收尾：关闭时同样只要求不崩溃、不谎报
    const bool disabled = my_dock::win::WindowBackdrop::disable(handle);
    QVERIFY2(!disabled || my_dock::win::WindowBackdrop::isSupported(),
             "disable returned true while isSupported() is false");
}

QTEST_MAIN(WindowBackdropTest)

#include "tst_windowbackdrop.moc"
