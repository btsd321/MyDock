/**
 * @file   tst_skinmanager.cpp
 * @brief  SkinManager 单元测试：默认皮肤、覆盖叠加、失败退回、热加载与皮肤列表缓存。
 *
 * @details
 * 所有用例都在用户皮肤目录（QStandardPaths 测试模式下的临时目录）里现造皮肤：
 * skin.json 用 QJsonObject 写，三段背景 PNG 由 QImage::save 现场生成，因此
 * **不依赖**内置资源 `:/skins/` 是否存在，也可以在普通 ctest 里无头运行。
 *
 * @note
 * - initTestCase 打开 QStandardPaths 测试模式：SkinLoader::userSkinDirectory() 只会
 *   落到临时目录，不会读写开发机上的真实皮肤。
 * - cleanup 无条件删掉本测试造的用户皮肤，断言失败时也不留残留。
 * - 热加载用例必须等 300 ms 去抖：QSignalSpy::wait(2000) 既等通知也跑事件循环。
 */

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QSignalSpy>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <QtTest/QtTest>

#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"
#include "render/SkinManager.hpp"

using my_dock::render::SkinInfo;
using my_dock::render::SkinLoader;
using my_dock::render::SkinManager;

namespace
{
/**
 * @brief 取用户皮肤根目录（测试模式下位于临时目录）。
 * @return 绝对路径（正斜杠、无尾部分隔符）。
 */
QString userSkinRoot()
{
    return SkinLoader::userSkinDirectory();
}

/**
 * @brief 把一套皮肤的 skin.json 写进指定目录。
 * @param directory 皮肤目录（不存在时自动创建）。
 * @param cornerRadius 皮肤自带的圆角。
 * @param opacity 皮肤自带的透明度。
 * @param displayName 右键菜单显示名。
 * @return 写盘成功返回 true。
 * @note 只写 `metrics.cornerRadius` 与顶层 `opacity`，其余字段走 SkinLoader 的默认值；
 *       这样用例断言的数值就是「皮肤自身值」，不受其他字段影响。
 */
bool writeSkinJson(const QString& directory, qint32 cornerRadius, qint32 opacity,
                   const QString& displayName)
{
    if (!QDir().mkpath(directory))
    {
        return false;
    }

    QJsonObject metrics;
    metrics.insert(QStringLiteral("cornerRadius"), cornerRadius);

    // 三段背景：让皮肤走「图片绘制」那条分支，同时验证 loader 不会因为缺图报整体失败
    QJsonObject background;
    background.insert(QStringLiteral("left"), QStringLiteral("background/bottom-left.png"));
    background.insert(QStringLiteral("middle"), QStringLiteral("background/bottom-middle.png"));
    background.insert(QStringLiteral("right"), QStringLiteral("background/bottom-right.png"));
    background.insert(QStringLiteral("fill"), QStringLiteral("stretch"));
    QJsonObject backgrounds;
    backgrounds.insert(QStringLiteral("bottom"), background);

    QJsonObject root;
    root.insert(QStringLiteral("schema"), 1);
    root.insert(QStringLiteral("name"), displayName);
    root.insert(QStringLiteral("opacity"), opacity);
    root.insert(QStringLiteral("metrics"), metrics);
    root.insert(QStringLiteral("backgrounds"), backgrounds);

    QFile file(directory + QStringLiteral("/skin.json"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    return file.write(payload) == payload.size();
}

/**
 * @brief 在用户皮肤根目录下造一套完整皮肤：skin.json 加三张 8×8 PNG。
 * @param id 皮肤标识，同时也是目录名。
 * @param cornerRadius 皮肤自带的圆角。
 * @param opacity 皮肤自带的透明度。
 * @param displayName 右键菜单显示名。
 * @return 全部文件写盘成功返回 true。
 */
bool writeUserSkin(const QString& id, qint32 cornerRadius, qint32 opacity,
                   const QString& displayName)
{
    const QString directory = userSkinRoot() + QLatin1Char('/') + id;
    if (!QDir().mkpath(directory + QStringLiteral("/background")))
    {
        return false;
    }

    const QStringList segments{QStringLiteral("bottom-left"), QStringLiteral("bottom-middle"),
                               QStringLiteral("bottom-right")};
    for (const QString& segment : segments)
    {
        QImage image(QSize(8, 8), QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(0x20, 0x40, 0x60));
        const QString path =
            directory + QStringLiteral("/background/") + segment + QStringLiteral(".png");
        if (!image.save(path, "PNG"))
        {
            return false;
        }
    }
    return writeSkinJson(directory, cornerRadius, opacity, displayName);
}

/**
 * @brief 彻底删掉用户皮肤根目录，保证用例之间互不影响。
 * @return 目录本来就不存在或删除成功时返回 true。
 */
bool removeUserSkinRoot()
{
    QDir root(userSkinRoot());
    if (!root.exists())
    {
        return true;
    }
    return root.removeRecursively();
}

/**
 * @brief 判断皮肤列表里是否有指定标识。
 * @param infos 皮肤列表。
 * @param id 皮肤标识。
 * @return 存在返回 true。
 */
bool containsSkin(const QList<SkinInfo>& infos, const QString& id)
{
    for (const SkinInfo& info : infos)
    {
        if (info.id == id)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 取指定皮肤的显示名。
 * @param infos 皮肤列表。
 * @param id 皮肤标识。
 * @return 显示名；列表里没有该标识时返回空串。
 */
QString displayNameOf(const QList<SkinInfo>& infos, const QString& id)
{
    for (const SkinInfo& info : infos)
    {
        if (info.id == id)
        {
            return info.displayName;
        }
    }
    return QString();
}
}  // namespace

/**
 * @brief SkinManager 测试夹具。
 */
class SkinManagerTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 打开 QStandardPaths 测试模式并清空用户皮肤目录。
     */
    void initTestCase();

    /**
     * @brief 每个用例结束后清掉本测试造出来的用户皮肤。
     */
    void cleanup();

    /**
     * @brief apply("default", -1, -1) 应加载该皮肤并恰好发一次 skinChanged。
     */
    void apply_defaultSkin_emitsOnce();

    /**
     * @brief 相同参数连续 apply 两次，第二次结果未变化，不应再发信号。
     */
    void apply_sameParametersTwice_emitsOnce();

    /**
     * @brief 加载不存在的皮肤应退回 default，并把原因写进 lastError；空标识同样按失败处理。
     */
    void apply_missingSkin_fallsBackToDefaultWithError();

    /**
     * @brief 覆盖值应生效，取消覆盖后回到皮肤自带值。
     */
    void apply_override_appliesAndReverts();

    /**
     * @brief 越界覆盖应截断到契约范围，负数表示跟随皮肤。
     */
    void apply_overrideClampedToRange();

    /**
     * @brief 改动用户皮肤目录里的 skin.json 后，应经 300 ms 去抖触发 skinChanged 并生效。
     */
    void apply_hotReload_picksUpEditedSkinJson();

    /**
     * @brief 正在使用的皮肤目录被删掉后，去抖结束应退回 Default 并给出错误原因。
     */
    void apply_skinDirectoryRemoved_fallsBackToDefault();

    /**
     * @brief availableSkins() 应列出用户皮肤（内置资源存在时也包含内置皮肤），并随目录增删失效。
     */
    void availableSkins_listsUserSkinsAndRefreshesCache();
};

void SkinManagerTest::initTestCase()
{
    // 必须在任何 SkinLoader::userSkinDirectory() 调用之前打开测试模式
    QStandardPaths::setTestModeEnabled(true);
    QVERIFY(QStandardPaths::isTestModeEnabled());
    QVERIFY(!userSkinRoot().isEmpty());
    QVERIFY(removeUserSkinRoot());
}

void SkinManagerTest::cleanup()
{
    QVERIFY(removeUserSkinRoot());
}

void SkinManagerTest::apply_defaultSkin_emitsOnce()
{
    // 造一套与代码内置 Default 不同的用户 default：观感差异让「结果变化」可判定
    QVERIFY(writeUserSkin(QStringLiteral("default"), 20, 90, QStringLiteral("默认测试")));

    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);
    QVERIFY(spy.isValid());

    manager.apply(QStringLiteral("default"), -1, -1);

    QCOMPARE(manager.skin().id, QStringLiteral("default"));
    QCOMPARE(manager.currentId(), QStringLiteral("default"));
    QCOMPARE(manager.skin().metrics.cornerRadius, 20);
    QCOMPARE(manager.skin().opacity, 90);
    QCOMPARE(spy.count(), 1);
    QVERIFY2(manager.lastError().isEmpty(), qPrintable(manager.lastError()));
}

void SkinManagerTest::apply_sameParametersTwice_emitsOnce()
{
    QVERIFY(writeUserSkin(QStringLiteral("default"), 20, 90, QStringLiteral("默认测试")));

    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);

    manager.apply(QStringLiteral("default"), -1, -1);
    QCOMPARE(spy.count(), 1);

    // 结果一样：不应再发 skinChanged，窗口层也就不需要重绘
    manager.apply(QStringLiteral("default"), -1, -1);
    QCOMPARE(spy.count(), 1);
}

void SkinManagerTest::apply_missingSkin_fallsBackToDefaultWithError()
{
    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);

    manager.apply(QStringLiteral("不存在的皮肤"), -1, -1);
    QCOMPARE(manager.skin().id, QStringLiteral("default"));
    QCOMPARE(manager.currentId(), QStringLiteral("default"));
    QVERIFY(!manager.lastError().isEmpty());

    // 空标识也按加载失败处理，而不是悄悄当成 Default 成功
    manager.apply(QString(), -1, -1);
    QCOMPARE(manager.skin().id, QStringLiteral("default"));
    QVERIFY(!manager.lastError().isEmpty());

    // 两次都退回同一个 Default，结果没变：管理器的初始状态就是内置 Default，
    // 因此这里必须是一次都不发；用 <= 1 会让「失败路径乱发信号」的回归漏过去
    QCOMPARE(spy.count(), 0);
}

void SkinManagerTest::apply_override_appliesAndReverts()
{
    QVERIFY(writeUserSkin(QStringLiteral("light"), 16, 100, QStringLiteral("浅色测试")));

    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);

    manager.apply(QStringLiteral("light"), 30, 70);
    QCOMPARE(manager.skin().metrics.cornerRadius, 30);
    QCOMPARE(manager.skin().opacity, 70);
    QCOMPARE(spy.count(), 1);

    // 覆盖值回退为 -1：应回到皮肤自带值（16 / 100），而不是保留上一次的 30 / 70
    manager.apply(QStringLiteral("light"), -1, -1);
    QCOMPARE(manager.skin().metrics.cornerRadius, 16);
    QCOMPARE(manager.skin().opacity, 100);
    QCOMPARE(spy.count(), 2);
}

void SkinManagerTest::apply_overrideClampedToRange()
{
    // 皮肤自带 16 圆角、40 透明度，便于区分「钳制后的覆盖」与「皮肤自带值」
    QVERIFY(writeUserSkin(QStringLiteral("clamp"), 16, 40, QStringLiteral("钳制测试")));

    SkinManager manager;

    manager.apply(QStringLiteral("clamp"), 999, -5);
    QCOMPARE(manager.skin().metrics.cornerRadius, 48);  // 上限 48
    QCOMPARE(manager.skin().opacity, 40);               // 负数是「跟随皮肤」，不是 0

    manager.apply(QStringLiteral("clamp"), -5, 999);
    QCOMPARE(manager.skin().metrics.cornerRadius, 16);  // 负数是「跟随皮肤」
    QCOMPARE(manager.skin().opacity, 100);              // 上限 100
}

void SkinManagerTest::apply_hotReload_picksUpEditedSkinJson()
{
    const QString id = QStringLiteral("hot");
    QVERIFY(writeUserSkin(id, 16, 100, QStringLiteral("热加载测试")));

    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);
    manager.apply(id, -1, -1);
    QCOMPARE(manager.skin().opacity, 100);
    QCOMPARE(spy.count(), 1);

    // 用户直接改 skin.json：只有 opacity 变了
    QVERIFY(writeSkinJson(userSkinRoot() + QLatin1Char('/') + id, 16, 60,
                          QStringLiteral("热加载测试")));

    // 收到目录/文件通知 + 300 ms 去抖后才重载，给足 2 秒
    QVERIFY2(spy.wait(2000), "等待热加载的 skinChanged 超时");
    QCOMPARE(manager.skin().opacity, 60);
    QCOMPARE(manager.skin().id, id);
    QCOMPARE(manager.currentId(), id);
    QVERIFY2(manager.lastError().isEmpty(), qPrintable(manager.lastError()));
}

void SkinManagerTest::apply_skinDirectoryRemoved_fallsBackToDefault()
{
    const QString id = QStringLiteral("vanishing");
    QVERIFY(writeUserSkin(id, 16, 100, QStringLiteral("会被删掉的皮肤")));

    SkinManager manager;
    QSignalSpy spy(&manager, &SkinManager::skinChanged);
    manager.apply(id, -1, -1);
    QCOMPARE(manager.skin().id, id);

    // 删掉正在使用的皮肤目录：去抖结束后应退回 Default，并保留失败原因
    QVERIFY(QDir(userSkinRoot() + QLatin1Char('/') + id).removeRecursively());
    QVERIFY2(spy.wait(2000), "等待皮肤目录删除后的 skinChanged 超时");
    QCOMPARE(manager.skin().id, QStringLiteral("default"));
    QCOMPARE(manager.currentId(), QStringLiteral("default"));
    QVERIFY(!manager.lastError().isEmpty());
}

void SkinManagerTest::availableSkins_listsUserSkinsAndRefreshesCache()
{
    QVERIFY(writeUserSkin(QStringLiteral("first"), 16, 100, QStringLiteral("第一套")));

    SkinManager manager;
    const QList<SkinInfo> infos = manager.availableSkins();
    QVERIFY(containsSkin(infos, QStringLiteral("first")));
    QCOMPARE(displayNameOf(infos, QStringLiteral("first")), QStringLiteral("第一套"));

    // 新建一个皮肤目录后缓存应失效（目录变化 → 去抖后重扫），不必重启或手动刷新
    QVERIFY(writeUserSkin(QStringLiteral("second"), 16, 100, QStringLiteral("第二套")));
    QTRY_VERIFY_WITH_TIMEOUT(containsSkin(manager.availableSkins(), QStringLiteral("second")),
                             3000);

    // 内置资源只有随程序提供时才存在，因此这里只做「存在则必须列出」的弱断言
    if (QDir(QStringLiteral(":/skins")).exists())
    {
        QVERIFY(manager.availableSkins().size() > 2);
    }
}

QTEST_MAIN(SkinManagerTest)

#include "tst_skinmanager.moc"
