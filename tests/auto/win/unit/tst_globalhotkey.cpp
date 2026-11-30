/**
 * @file   tst_globalhotkey.cpp
 * @brief  GlobalHotkey 单元测试：键码换算（纯函数）、注册/注销、冲突上报与 WM_HOTKEY 分发。
 *
 * @details
 * 「QKeySequence ↔ MOD_* / VK_*」是纯计算，用表驱动做确定性断言，不需要键盘也不需要桌面会话。
 * 注册类用例只碰**用例专用组合**（`Ctrl+Alt+Shift+F9` / `F10`），绝不动默认的
 * Alt+D / Alt+Q / Alt+W / Alt+I——那几个键是维护者日常在用的，测试抢走会真的影响使用。
 *
 * 每个用例里的 `GlobalHotkey` 都在作用域结束时析构（析构会注销全部热键），
 * `cleanup()` 再按 id 兜底注销一遍，保证中途失败的用例也不会把全局热键留到进程退出之后。
 */
#include <QSignalSpy>
#include <QString>

#include <QtTest/QtTest>

#include "core/HotkeyKeyNames.hpp"
#include "core/HotkeyText.hpp"
#include "win/input/GlobalHotkey.hpp"

// clang-format off
// windows.h 不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace
{
using my_dock::win::HotkeyAction;
using my_dock::win::HotkeyBinding;

/// 用例专用组合：故意选一个没人用的三修饰键 + F9。
const char kTestSequence[] = "Ctrl+Alt+Shift+F9";
/// 第二个组合，用于验证「不同序列可以共存」。
const char kSecondSequence[] = "Ctrl+Alt+Shift+F10";
/// 动作枚举里第一个动作对应的热键 id（`GlobalHotkey::hotkeyId()` 从 1 开始）。
constexpr WPARAM kToggleDockHotkeyId = 1;

/**
 * @brief 把 PortableText 解析成按键序列。
 * @param text PortableText 文本。
 * @return 解析结果。
 */
QKeySequence portable(const char* text)
{
    return QKeySequence::fromString(QString::fromLatin1(text), QKeySequence::PortableText);
}

/**
 * @brief 注册用例组合并在失败时让当前用例失败。
 * @param hotkey 目标注册器。
 * @param action 目标动作。
 * @param text PortableText 文本。
 * @param error 失败原因输出。
 * @return 注册成功返回 true。
 * @note 宿主占用测试组合的情况由 `initTestCase()` 提前跳过整个夹具，这里失败就说明是本模块的
 *       缺陷，不能再用 QSKIP 掩盖；也不能在辅助函数里 QSKIP——QSKIP 只会从辅助函数返回，
 *       调用方会带着"没注册"继续往下跑。
 */
bool registerForCase(my_dock::win::GlobalHotkey* hotkey, HotkeyAction action, const char* text,
                     QString* error)
{
    return hotkey->registerHotkey(action, portable(text), error);
}
}  // namespace

/**
 * @brief GlobalHotkey 测试夹具。
 */
class GlobalHotkeyTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 宿主已占用用例专用组合时跳过整个夹具。
     */
    void initTestCase();

    /**
     * @brief 兜底注销本模块可能残留的热键 id。
     */
    void cleanup();

    /**
     * @brief PortableText 应换算成预期的修饰键与虚拟键码。
     */
    void toNative_mapsPortableText_data();
    void toNative_mapsPortableText();

    /**
     * @brief 空序列、纯修饰键、非法文本与不支持的键都应被拒绝并给出中文原因。
     */
    void toNative_rejectsInvalidInput_data();
    void toNative_rejectsInvalidInput();

    /**
     * @brief `Key_Backtab` 本身带 Shift 语义，应换算成 VK_TAB + MOD_SHIFT。
     */
    void toNative_mapsBacktabToTabPlusShift();

    /**
     * @brief 原生键码应能换算回原来的按键序列。
     */
    void fromNative_roundTripsSequence();

    /**
     * @brief 注册后能回读到原序列，注销后不再注册。
     */
    void register_thenUnregister_works();

    /**
     * @brief 同一动作重复注册同一序列是幂等的。
     */
    void register_sameSequenceTwice_isIdempotent();

    /**
     * @brief 空序列等于注销：返回成功且动作变为未注册。
     */
    void register_emptySequence_unregisters();

    /**
     * @brief 两个动作抢同一序列时，后来者失败并且错误里点名先占用者。
     */
    void register_conflictsWithinModule_reportsOwner();

    /**
     * @brief 另一个实例已经注册同一序列时，注册失败并提示被占用。
     */
    void register_conflictsWithOtherInstance_reportsOccupied();

    /**
     * @brief 析构必须注销全部热键，否则同一个组合再也注册不上。
     */
    void destructor_unregistersAllHotkeys();

    /**
     * @brief 空序列注销时若 `UnregisterHotKey` 失败，必须返回 false 而不是假装成功。
     */
    void unregister_whenSystemRejects_reportsFalse();

    /**
     * @brief unregisterAll() 应清空全部动作。
     */
    void unregisterAll_clearsEveryAction();

    /**
     * @brief 收到 WM_HOTKEY 时应发出 activated()，并带上正确的动作。
     */
    void nativeEventFilter_emitsActivated();

    /**
     * @brief DockModel 落盘用的规范键名必须都能被 QKeySequence 解析回来。
     */
    void canonicalKeyNames_areParseableByQt();
};

void GlobalHotkeyTest::cleanup()
{
    // 用例中途 QVERIFY 失败会提前 return，局部 GlobalHotkey 虽然仍会析构，
    // 这里再按 id 兜底注销一遍，确保不会把全局热键带到进程退出之后
    for (quint32 id = 1; id <= static_cast<quint32>(my_dock::win::kHotkeyActionCount); ++id)
    {
        ::UnregisterHotKey(nullptr, static_cast<int>(id));
    }
}

void GlobalHotkeyTest::toNative_mapsPortableText_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<quint32>("modifiers");
    QTest::addColumn<quint32>("virtualKey");

    QTest::newRow("Alt+D") << QStringLiteral("Alt+D") << quint32(MOD_ALT) << quint32('D');
    QTest::newRow("Ctrl+Shift+F5")
        << QStringLiteral("Ctrl+Shift+F5") << quint32(MOD_CONTROL | MOD_SHIFT) << quint32(VK_F5);
    QTest::newRow("Meta+Space") << QStringLiteral("Meta+Space") << quint32(MOD_WIN)
                                << quint32(VK_SPACE);
    // Shift+Tab 在 Qt 里可能被规范化成 Key_Backtab，两种表示都应落到 VK_TAB + MOD_SHIFT
    QTest::newRow("Alt+Shift+Tab")
        << QStringLiteral("Alt+Shift+Tab") << quint32(MOD_ALT | MOD_SHIFT) << quint32(VK_TAB);
    QTest::newRow("Ctrl+Alt+Shift+F9")
        << QStringLiteral("Ctrl+Alt+Shift+F9") << quint32(MOD_CONTROL | MOD_ALT | MOD_SHIFT)
        << quint32(VK_F9);
    QTest::newRow("Alt+1") << QStringLiteral("Alt+1") << quint32(MOD_ALT) << quint32('1');
    QTest::newRow("Meta+Left") << QStringLiteral("Meta+Left") << quint32(MOD_WIN)
                               << quint32(VK_LEFT);
}

void GlobalHotkeyTest::toNative_mapsPortableText()
{
    QFETCH(QString, text);
    QFETCH(quint32, modifiers);
    QFETCH(quint32, virtualKey);

    const QKeySequence sequence = QKeySequence::fromString(text, QKeySequence::PortableText);
    QVERIFY(!sequence.isEmpty());

    HotkeyBinding binding;
    QString error;
    QVERIFY2(my_dock::win::GlobalHotkey::toNative(sequence, &binding, &error), qPrintable(error));
    QCOMPARE(binding.modifiers, modifiers);
    QCOMPARE(binding.virtualKey, virtualKey);
}

void GlobalHotkeyTest::toNative_rejectsInvalidInput_data()
{
    QTest::addColumn<QKeySequence>("sequence");

    QTest::newRow("空序列") << QKeySequence();
    QTest::newRow("纯修饰键 Meta") << QKeySequence(QKeyCombination(Qt::NoModifier, Qt::Key_Meta));
    QTest::newRow("纯修饰键 Alt") << QKeySequence(QKeyCombination(Qt::NoModifier, Qt::Key_Alt));
    QTest::newRow("非法文本") << QKeySequence::fromString(QStringLiteral("NotAKey"),
                                                          QKeySequence::PortableText);
    // F35 是 Qt 里有、但 Win32 没有对应虚拟键的键，必须报错而不是注册成别的键
    QTest::newRow("不支持的键 F35") << QKeySequence(QKeyCombination(Qt::NoModifier, Qt::Key_F35));
}

void GlobalHotkeyTest::toNative_rejectsInvalidInput()
{
    QFETCH(QKeySequence, sequence);

    HotkeyBinding binding;
    QString error;
    QVERIFY(!my_dock::win::GlobalHotkey::toNative(sequence, &binding, &error));
    QVERIFY(!error.isEmpty());
    // 失败时不能留下半截键码，否则调用方可能拿它去注册
    QCOMPARE(binding.virtualKey, quint32{0});
    QCOMPARE(binding.modifiers, quint32{0});
}

void GlobalHotkeyTest::toNative_mapsBacktabToTabPlusShift()
{
    // QKeySequence::fromString 里 "Backtab" 是 Shift+Tab 的别名，直接构造 Key_Backtab
    // 覆盖另一条路径
    const QKeySequence backtab(QKeyCombination(Qt::NoModifier, Qt::Key_Backtab));
    QVERIFY(!backtab.isEmpty());

    HotkeyBinding binding;
    QString error;
    QVERIFY2(my_dock::win::GlobalHotkey::toNative(backtab, &binding, &error), qPrintable(error));
    QCOMPARE(binding.virtualKey, quint32(VK_TAB));
    QCOMPARE(binding.modifiers, quint32(MOD_SHIFT));

    // 与「Shift+Tab」是同一个原生绑定，说明两种写法不会注册出两个不同的热键
    HotkeyBinding shiftTab;
    QVERIFY2(my_dock::win::GlobalHotkey::toNative(portable("Shift+Tab"), &shiftTab, &error),
             qPrintable(error));
    QCOMPARE(shiftTab.virtualKey, binding.virtualKey);
    QCOMPARE(shiftTab.modifiers, binding.modifiers);
}

void GlobalHotkeyTest::fromNative_roundTripsSequence()
{
    const QList<QString> texts{QStringLiteral("Alt+D"), QStringLiteral("Ctrl+Shift+F5"),
                               QStringLiteral("Meta+Space"), QStringLiteral("Ctrl+Alt+Shift+F9")};
    for (const QString& text : texts)
    {
        const QKeySequence sequence = QKeySequence::fromString(text, QKeySequence::PortableText);
        QVERIFY(!sequence.isEmpty());

        HotkeyBinding binding;
        QString error;
        QVERIFY2(my_dock::win::GlobalHotkey::toNative(sequence, &binding, &error),
                 qPrintable(error));

        const QKeySequence roundTripped = my_dock::win::GlobalHotkey::fromNative(binding);
        QCOMPARE(roundTripped, sequence);
        QCOMPARE(roundTripped.toString(QKeySequence::PortableText), text);
    }
}

void GlobalHotkeyTest::initTestCase()
{
    // 用例专用组合在宿主机上可能已被别的程序占用。先探一次，占了就跳过整个夹具：
    // 那与本模块的行为无关，不应该让用例变红，也不应该在辅助函数里 QSKIP
    my_dock::win::GlobalHotkey probe;
    QString error;
    if (!probe.registerHotkey(HotkeyAction::ToggleDock, portable(kTestSequence), &error) ||
        !probe.registerHotkey(HotkeyAction::LaunchPad, portable(kSecondSequence), &error))
    {
        QSKIP(qPrintable(QStringLiteral("宿主已占用测试组合：%1").arg(error)));
    }
}

void GlobalHotkeyTest::register_thenUnregister_works()
{
    my_dock::win::GlobalHotkey hotkey;
    const QKeySequence sequence = portable(kTestSequence);
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));

    QVERIFY(hotkey.isRegistered(HotkeyAction::ToggleDock));
    QCOMPARE(hotkey.hotkey(HotkeyAction::ToggleDock), sequence);

    // 空序列 = 注销，返回成功
    QVERIFY2(hotkey.registerHotkey(HotkeyAction::ToggleDock, QKeySequence(), &error),
             qPrintable(error));
    QVERIFY(!hotkey.isRegistered(HotkeyAction::ToggleDock));
    QVERIFY(hotkey.hotkey(HotkeyAction::ToggleDock).isEmpty());
}

void GlobalHotkeyTest::register_sameSequenceTwice_isIdempotent()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::LaunchPad, kTestSequence, &error),
             qPrintable(error));

    // 第二次注册同一组合必须成功：内部知道这是本动作的既有注册，不会被自己判成冲突
    QVERIFY2(hotkey.registerHotkey(HotkeyAction::LaunchPad, portable(kTestSequence), &error),
             qPrintable(error));
    QVERIFY(hotkey.isRegistered(HotkeyAction::LaunchPad));
}

void GlobalHotkeyTest::register_emptySequence_unregisters()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleWidgets, kTestSequence, &error),
             qPrintable(error));

    QVERIFY2(hotkey.registerHotkey(HotkeyAction::ToggleWidgets, QKeySequence(), &error),
             qPrintable(error));
    QVERIFY(!hotkey.isRegistered(HotkeyAction::ToggleWidgets));

    // 未注册的动作再注销也是成功（幂等），不报错
    QVERIFY2(hotkey.registerHotkey(HotkeyAction::ToggleWidgets, QKeySequence(), &error),
             qPrintable(error));
}

void GlobalHotkeyTest::register_conflictsWithinModule_reportsOwner()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));

    QVERIFY(!hotkey.registerHotkey(HotkeyAction::LaunchPad, portable(kTestSequence), &error));
    QVERIFY(!error.isEmpty());
    // 提示里要写清「被谁占了」，否则用户不知道该改哪一行
    QVERIFY2(error.contains(QStringLiteral("占用")), qPrintable(error));
    QVERIFY2(error.contains(my_dock::win::hotkeyActionTitle(HotkeyAction::ToggleDock)),
             qPrintable(error));
    QVERIFY(!hotkey.isRegistered(HotkeyAction::LaunchPad));

    // 占用者注销后，同一组合应该可以给别的动作用
    hotkey.unregisterAll();
    QVERIFY2(hotkey.registerHotkey(HotkeyAction::LaunchPad, portable(kTestSequence), &error),
             qPrintable(error));
    QVERIFY(hotkey.isRegistered(HotkeyAction::LaunchPad));
}

void GlobalHotkeyTest::register_conflictsWithOtherInstance_reportsOccupied()
{
    my_dock::win::GlobalHotkey first;
    QString error;
    QVERIFY2(registerForCase(&first, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));

    // 另一个实例不知道 first 的注册，冲突只能由 RegisterHotKey 自己报出来
    my_dock::win::GlobalHotkey second;
    QVERIFY(!second.registerHotkey(HotkeyAction::PowerMenu, portable(kTestSequence), &error));
    QVERIFY(!error.isEmpty());
    QVERIFY2(error.contains(QStringLiteral("占用")), qPrintable(error));
    QVERIFY(!second.isRegistered(HotkeyAction::PowerMenu));
}

void GlobalHotkeyTest::destructor_unregistersAllHotkeys()
{
    {
        my_dock::win::GlobalHotkey first;
        QString error;
        QVERIFY2(registerForCase(&first, HotkeyAction::ToggleDock, kTestSequence, &error),
                 qPrintable(error));
        QVERIFY(first.isRegistered(HotkeyAction::ToggleDock));
    }

    // 前一个实例析构后，系统里不该再有这个组合的注册
    my_dock::win::GlobalHotkey second;
    QString error;
    QVERIFY2(second.registerHotkey(HotkeyAction::ToggleDock, portable(kTestSequence), &error),
             qPrintable(error));
    QVERIFY(second.isRegistered(HotkeyAction::ToggleDock));
}

void GlobalHotkeyTest::unregister_whenSystemRejects_reportsFalse()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));

    // 绕过对象把系统里的注册注销掉，制造「系统状态与内部记录不一致」：
    // 此后对象再尝试注销同一个 id 会失败，必须如实返回 false，而不是假装成功
    QVERIFY(::UnregisterHotKey(nullptr, static_cast<int>(kToggleDockHotkeyId)) != FALSE);

    error.clear();
    QVERIFY(!hotkey.registerHotkey(HotkeyAction::ToggleDock, QKeySequence(), &error));
    QVERIFY2(!error.isEmpty(), "注销失败必须给出原因");
    // 记录保留：系统里到底还占不占用这个组合，调用方需要如实知道
    QVERIFY(hotkey.isRegistered(HotkeyAction::ToggleDock));
}

void GlobalHotkeyTest::unregisterAll_clearsEveryAction()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::LaunchPad, kSecondSequence, &error),
             qPrintable(error));

    QVERIFY(hotkey.isRegistered(HotkeyAction::ToggleDock));
    QVERIFY(hotkey.isRegistered(HotkeyAction::LaunchPad));

    hotkey.unregisterAll();
    QVERIFY(!hotkey.isRegistered(HotkeyAction::ToggleDock));
    QVERIFY(!hotkey.isRegistered(HotkeyAction::LaunchPad));

    // 再次调用不应崩溃或报错
    hotkey.unregisterAll();
    QVERIFY(!hotkey.isRegistered(HotkeyAction::ToggleDock));
}

void GlobalHotkeyTest::nativeEventFilter_emitsActivated()
{
    my_dock::win::GlobalHotkey hotkey;
    QString error;
    QVERIFY2(registerForCase(&hotkey, HotkeyAction::ToggleDock, kTestSequence, &error),
             qPrintable(error));

    QSignalSpy spy(&hotkey, &my_dock::win::GlobalHotkey::activated);
    QVERIFY(spy.isValid());

    // 直接往本线程消息队列投一条 WM_HOTKEY：不模拟按键、不触碰真实键盘，
    // 只验证「id → 动作」的映射与信号发射
    QVERIFY(::PostMessageW(nullptr, WM_HOTKEY, kToggleDockHotkeyId, 0) != FALSE);
    QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
    QCOMPARE(spy.at(0).at(0).value<my_dock::win::HotkeyAction>(), HotkeyAction::ToggleDock);
}

void GlobalHotkeyTest::canonicalKeyNames_areParseableByQt()
{
    const QList<QString> names = my_dock::core::hotkeyKeyNames();
    QVERIFY(!names.isEmpty());

    // DockModel 用 core::parseHotkeyText() 规范化落盘文本，对话框再用 QKeySequence 读回来；
    // 两边名字对不上时用户会看到"配置里有键、对话框里空白"，这里把口径钉死
    for (const QString& name : names)
    {
        const QKeySequence sequence =
            QKeySequence::fromString(QStringLiteral("Ctrl+") + name, QKeySequence::PortableText);
        QVERIFY2(!sequence.isEmpty(),
                 qPrintable(QStringLiteral("QKeySequence 无法解析规范键名：%1").arg(name)));
    }
}

QTEST_GUILESS_MAIN(GlobalHotkeyTest)

#include "tst_globalhotkey.moc"
