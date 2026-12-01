/**
 * @file   tst_sessionpipename.cpp
 * @brief  `ipc::sessionScopedPipeName()` 的单元测试：格式与用户名兜底顺序。
 *
 * @note 用例临时改写 `USERNAME` / `USERPROFILE`，每条用例结束都恢复原值。
 */

#include <QByteArray>
#include <QtTest>

#include "ipc/SessionPipeName.hpp"

/**
 * @brief 会话管道名用例集。
 */
class SessionPipeNameTest final : public QObject
{
    Q_OBJECT

private slots:
    /// 保存环境变量原值
    void init();
    /// 恢复环境变量原值
    void cleanup();
    /// 完整名为 `<前缀>-<用户名>-<会话号>`
    void nameFormat();
    /// USERNAME 缺失时退回 USERPROFILE 目录名，再退回 user
    void userNameFallbacks();
    /// 会话号是十进制数字
    void sessionIdIsDecimal();

private:
    QByteArray m_userName;     ///< USERNAME 原值
    QByteArray m_userProfile;  ///< USERPROFILE 原值
};

void SessionPipeNameTest::init()
{
    m_userName = qgetenv("USERNAME");
    m_userProfile = qgetenv("USERPROFILE");
}

void SessionPipeNameTest::cleanup()
{
    qputenv("USERNAME", m_userName);
    qputenv("USERPROFILE", m_userProfile);
}

void SessionPipeNameTest::nameFormat()
{
    qputenv("USERNAME", "alice");
    const QString expected =
        QStringLiteral("my_dock-widgets-alice-") + my_dock::ipc::currentSessionId();
    QCOMPARE(my_dock::ipc::sessionScopedPipeName(u"my_dock-widgets"), expected);
}

void SessionPipeNameTest::userNameFallbacks()
{
    qputenv("USERNAME", "  bob  ");
    QCOMPARE(my_dock::ipc::currentUserName(), QStringLiteral("bob"));

    qunsetenv("USERNAME");
    qputenv("USERPROFILE", "C:\\Users\\carol");
    QCOMPARE(my_dock::ipc::currentUserName(), QStringLiteral("carol"));

    qunsetenv("USERPROFILE");
    QCOMPARE(my_dock::ipc::currentUserName(), QStringLiteral("user"));
}

void SessionPipeNameTest::sessionIdIsDecimal()
{
    bool ok = false;
    my_dock::ipc::currentSessionId().toULongLong(&ok);
    QVERIFY(ok);
}

QTEST_GUILESS_MAIN(SessionPipeNameTest)
#include "tst_sessionpipename.moc"
