/**
 * @file   tst_skinloader.cpp
 * @brief  SkinLoader 的单元测试：默认值、JSON 校验降级、路径逃逸与皮肤目录扫描。
 *
 * @details
 * 每个用例用 QTemporaryDir 造一个皮肤目录，PNG 由 QImage 现场生成，
 * 全程不读真实资源与用户目录，因此可以在普通 ctest 里跑（不需要 MYDOCK_GUI_TESTS）。
 * 内置皮肤 `:/skins/` 由素材模块提供，本测试**不依赖**它是否存在。
 *
 * @note
 * - initTestCase 打开 QStandardPaths 测试模式：availableSkins() 与 load() 只会扫到
 *   临时测试目录，不会读到开发机上的真实用户皮肤。
 * - 颜色断言统一走 colorHex()（`#aarrggbb`）：QCOMPARE 打印出的失败信息比 QColor 可读。
 * - cleanup 无条件删掉本测试在用户目录创建的皮肤，断言失败时也不留残留。
 */

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QtGlobal>

#include <QtTest/QtTest>

#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"

using my_dock::render::BackdropKind;
using my_dock::render::RunDotKind;
using my_dock::render::SegmentFill;
using my_dock::render::SkinInfo;
using my_dock::render::SkinLoader;
using my_dock::render::SkinSpec;

namespace
{
/// 测试皮肤目录名：SkinLoader 把它当作 SkinSpec::id。
QString testSkinName()
{
    return QStringLiteral("testsample");
}

/// 用户目录测试皮肤的 id（zzz- 前缀避免与真实皮肤撞名）。
QString userTestSkinId()
{
    return QStringLiteral("zzz-skinloader-test");
}

/// 第二个用户目录测试皮肤的 id：目录里故意不放 skin.json。
QString userTestSkinWithoutJsonId()
{
    return QStringLiteral("zzz-skinloader-nojson");
}

/// 64 字符 id 的用户测试皮肤：覆盖「标识长度上限」的合法一侧。
QString userTestSkinMaxLengthId()
{
    return QString(64, QLatin1Char('a'));
}

/// 皮肤目录内的嵌套子目录名：用来验证 availableSkins() 只扫一层。
QString userTestSkinNestedId()
{
    return QStringLiteral("zzz-skinloader-nested");
}

/// 目录名含 ".." 的非法皮肤 id：load() 会拒绝，availableSkins() 也必须跳过。
QString userTestSkinInvalidIdName()
{
    return QStringLiteral("zzz..skinloader-invalid");
}

/**
 * @brief 在指定路径生成一张纯色 PNG，自动创建父目录。
 * @param filePath PNG 的绝对路径。
 * @return 写盘成功返回 true。
 */
bool writePng(const QString& filePath)
{
    const QFileInfo info(filePath);
    if (!QDir().mkpath(info.absolutePath()))
    {
        return false;
    }
    QImage image(QSize(8, 8), QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(0x30, 0x60, 0x90));
    return image.save(filePath, "PNG");
}

/**
 * @brief 把原始字节写进皮肤目录的 skin.json（用于构造坏 JSON）。
 * @param directory 皮肤目录。
 * @param payload 文件内容。
 * @return 写盘成功返回 true。
 */
bool writeSkinJson(const QString& directory, const QByteArray& payload)
{
    if (!QDir().mkpath(directory))
    {
        return false;
    }
    QFile file(directory + QStringLiteral("/skin.json"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    return file.write(payload) == payload.size();
}

/**
 * @brief 把 JSON 对象写进皮肤目录的 skin.json。
 * @param directory 皮肤目录。
 * @param root skin.json 的顶层对象。
 * @return 写盘成功返回 true。
 */
bool writeSkinJson(const QString& directory, const QJsonObject& root)
{
    return writeSkinJson(directory, QJsonDocument(root).toJson(QJsonDocument::Compact));
}

/**
 * @brief 创建一个 0 字节文件，用于模拟「存在但解码不出图」的坏图片。
 * @param filePath 目标文件路径，自动创建父目录。
 * @return 写盘成功返回 true。
 */
bool writeEmptyFile(const QString& filePath)
{
    if (!QDir().mkpath(QFileInfo(filePath).absolutePath()))
    {
        return false;
    }
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    file.close();
    return QFileInfo(filePath).size() == 0;
}

/**
 * @brief 生成一个方向的三段背景 JSON。
 * @param left 起始段相对路径。
 * @param middle 中段相对路径。
 * @param right 结束段相对路径。
 * @param fill 中段填充方式；空串表示不写该字段（使用默认值 stretch）。
 * @return 该方向的 JSON 对象。
 */
QJsonObject makeBackground(const QString& left, const QString& middle, const QString& right,
                           const QString& fill = QString())
{
    QJsonObject background;
    background.insert(QStringLiteral("left"), left);
    background.insert(QStringLiteral("middle"), middle);
    background.insert(QStringLiteral("right"), right);
    if (!fill.isEmpty())
    {
        background.insert(QStringLiteral("fill"), fill);
    }
    return background;
}

/**
 * @brief 把颜色转成 `#aarrggbb`，让 QCOMPARE 的失败信息可读。
 * @param color 待转换的颜色。
 * @return 小写十六进制字符串。
 */
QString colorHex(const QColor& color)
{
    return color.name(QColor::HexArgb);
}
}  // namespace

/**
 * @brief SkinLoader 测试夹具。
 */
class SkinLoaderTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 打开 QStandardPaths 测试模式，隔离真实用户目录。
     */
    void initTestCase();

    /**
     * @brief 关闭测试模式。
     */
    void cleanupTestCase();

    /**
     * @brief 每个用例结束后清掉本测试在用户目录创建的皮肤。
     */
    void cleanup();

    /**
     * @brief defaultSpec() 的字段值与 docs/skin-format.md §9 一致。
     */
    void defaultSpec_matchesDocumentedDefaults();

    /**
     * @brief 正常解析一份最小 skin.json：标量、颜色、分段背景与运行点。
     */
    void loadFromDirectory_minimalSkinParses();

    /**
     * @brief 数值越界时钳制到边界（opacity / cornerRadius / borderWidth / runDot）。
     */
    void loadFromDirectory_clampsOutOfRangeNumbers();

    /**
     * @brief 类型不符时回退默认值，且坏字段不影响同段其它字段。
     */
    void loadFromDirectory_wrongTypesUseDefaults();

    /**
     * @brief 颜色写法非法时回退默认颜色。
     */
    void loadFromDirectory_invalidColorsUseDefaults();

    /**
     * @brief 图片路径逃逸皮肤目录时该方向整组为空，其它方向不受影响。
     */
    void loadFromDirectory_rejectsPathEscape();

    /**
     * @brief 图片写成绝对路径时该方向整组为空。
     */
    void loadFromDirectory_rejectsAbsoluteImagePath();

    /**
     * @brief `..left.png` 这类以 `..` 开头的合法文件名不能被误杀。
     */
    void loadFromDirectory_acceptsDottedFileName();

    /**
     * @brief 某方向只配两段时该方向整组为空。
     */
    void loadFromDirectory_partialSegmentsClearsDirection();

    /**
     * @brief 某张图片不存在时该方向整组为空。
     */
    void loadFromDirectory_missingImageClearsDirection();

    /**
     * @brief 0 字节的 PNG 视为不可用，该方向整组为空。
     */
    void loadFromDirectory_emptyImageClearsDirection();

    /**
     * @brief skin.json 超过 1 MiB 上限时整体失败（枚举路径退回目录名）。
     */
    void loadFromDirectory_oversizedJsonFails();

    /**
     * @brief loadFromDirectory() 信任调用方，不校验目录名能否当 id。
     */
    void loadFromDirectory_trustsCallerId();

    /**
     * @brief skin.json 缺失、坏 JSON、顶层不是对象都退回 Default 并写 error。
     */
    void loadFromDirectory_missingOrBrokenJsonFails();

    /**
     * @brief availableSkins() 扫到用户目录的一层子目录，显示名缺省时等于 id。
     */
    void availableSkins_scansUserDirectory();

    /**
     * @brief load() 拒绝含路径分隔符、冒号、".." 或过长的标识。
     */
    void load_rejectsInvalidId();

    /**
     * @brief load() 接受恰好 64 字符的标识（长度上限的另一侧）。
     */
    void load_acceptsMaxLengthId();

    /**
     * @brief load() 找不到皮肤时退回 Default 并写 error。
     */
    void load_missingSkinFallsBackToDefault();

    /**
     * @brief load() 能从用户目录读到皮肤。
     */
    void load_findsUserSkin();
};

void SkinLoaderTest::initTestCase()
{
    // 测试模式下 GenericDataLocation 指向临时目录，避免读写开发机上的真实皮肤
    QStandardPaths::setTestModeEnabled(true);
}

void SkinLoaderTest::cleanupTestCase()
{
    QStandardPaths::setTestModeEnabled(false);
}

void SkinLoaderTest::cleanup()
{
    // 断言失败会跳过用例剩余语句，因此清理放在 cleanup() 而不是用例末尾
    const QString root = SkinLoader::userSkinDirectory();
    QDir(root + QLatin1Char('/') + userTestSkinId()).removeRecursively();
    QDir(root + QLatin1Char('/') + userTestSkinWithoutJsonId()).removeRecursively();
    QDir(root + QLatin1Char('/') + userTestSkinMaxLengthId()).removeRecursively();
    QDir(root + QLatin1Char('/') + userTestSkinInvalidIdName()).removeRecursively();
}

void SkinLoaderTest::defaultSpec_matchesDocumentedDefaults()
{
    const SkinSpec spec = SkinLoader::defaultSpec();
    QCOMPARE(spec.id, QStringLiteral("default"));
    QCOMPARE(spec.displayName, QStringLiteral("默认"));
    QCOMPARE(spec.opacity, 100);
    QCOMPARE(spec.backdrop, BackdropKind::None);

    // metrics：docs/skin-format.md §3
    QCOMPARE(spec.metrics.mainAxisPadding, 16);
    QCOMPARE(spec.metrics.crossAxisPadding, 12);
    QCOMPARE(spec.metrics.iconSpacing, 12);
    QCOMPARE(spec.metrics.cornerRadius, 18);
    QCOMPARE(spec.metrics.borderWidth, 1);
    QCOMPARE(spec.metrics.hoverInset, 4);
    QCOMPARE(spec.metrics.hoverRadius, 10);
    QCOMPARE(spec.metrics.separatorInset, 8);

    // colors：抽查 dock、面板与启动台三段各自的代表色（docs/skin-format.md §5）
    QCOMPARE(colorHex(spec.colors.background),
             colorHex(QColor::fromString(QStringLiteral("#CD121216"))));
    QCOMPARE(colorHex(spec.colors.border),
             colorHex(QColor::fromString(QStringLiteral("#26FFFFFF"))));
    QCOMPARE(colorHex(spec.colors.hover),
             colorHex(QColor::fromString(QStringLiteral("#1AFFFFFF"))));
    QCOMPARE(colorHex(spec.colors.text), colorHex(QColor::fromString(QStringLiteral("#FFE6E6EB"))));
    QCOMPARE(colorHex(spec.colors.panelBackground),
             colorHex(QColor::fromString(QStringLiteral("#D7121216"))));
    QCOMPARE(colorHex(spec.colors.placeholder),
             colorHex(QColor::fromString(QStringLiteral("#1EFFFFFF"))));
    QCOMPARE(colorHex(spec.colors.pageDotActive),
             colorHex(QColor::fromString(QStringLiteral("#EBFFFFFF"))));
    QCOMPARE(colorHex(spec.colors.wallpaperFallbackBottom),
             colorHex(QColor::fromString(QStringLiteral("#F80A0B0E"))));

    // runDot：docs/skin-format.md §6
    QCOMPARE(spec.runDot.kind, RunDotKind::Dot);
    QCOMPARE(colorHex(spec.runDot.color),
             colorHex(QColor::fromString(QStringLiteral("#DCFFFFFF"))));
    QVERIFY(spec.runDot.image.isEmpty());
    QCOMPARE(spec.runDot.size, 4);
    QCOMPARE(spec.runDot.offset, 6);

    // 默认皮肤不带任何背景图片，四个方向都交给颜色绘制
    QVERIFY(spec.backgrounds.bottom.isEmpty());
    QVERIFY(spec.backgrounds.top.isEmpty());
    QVERIFY(spec.backgrounds.left.isEmpty());
    QVERIFY(spec.backgrounds.right.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_minimalSkinParses()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/right.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/dot.png")));

    QJsonObject metrics;
    metrics.insert(QStringLiteral("cornerRadius"), 24);
    metrics.insert(QStringLiteral("iconSpacing"), 20);
    QJsonObject backgrounds;
    backgrounds.insert(
        QStringLiteral("bottom"),
        makeBackground(QStringLiteral("bg/left.png"), QStringLiteral("bg/middle.png"),
                       QStringLiteral("bg/right.png"), QStringLiteral("tile")));
    QJsonObject colors;
    colors.insert(QStringLiteral("hover"), QStringLiteral("#11223344"));
    QJsonObject runDot;
    runDot.insert(QStringLiteral("kind"), QStringLiteral("image"));
    runDot.insert(QStringLiteral("image"), QStringLiteral("bg/dot.png"));
    runDot.insert(QStringLiteral("size"), 6);

    QJsonObject root;
    root.insert(QStringLiteral("schema"), 1);
    root.insert(QStringLiteral("id"), testSkinName());
    root.insert(QStringLiteral("name"), QStringLiteral("测试皮肤"));
    root.insert(QStringLiteral("opacity"), 80);
    root.insert(QStringLiteral("backdrop"), QStringLiteral("acrylic"));
    root.insert(QStringLiteral("metrics"), metrics);
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    root.insert(QStringLiteral("colors"), colors);
    root.insert(QStringLiteral("runDot"), runDot);
    // 未知键必须被忽略，不能让解析失败
    root.insert(QStringLiteral("futureField"), QStringLiteral("忽略我"));
    QVERIFY(writeSkinJson(skinDir, root));

    QString error = QStringLiteral("sentinel");
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(spec.id, testSkinName());
    QCOMPARE(spec.displayName, QStringLiteral("测试皮肤"));
    QCOMPARE(spec.opacity, 80);
    QCOMPARE(spec.backdrop, BackdropKind::Acrylic);

    // 只配了 cornerRadius 与 iconSpacing，其余字段保持默认值
    QCOMPARE(spec.metrics.cornerRadius, 24);
    QCOMPARE(spec.metrics.iconSpacing, 20);
    QCOMPARE(spec.metrics.mainAxisPadding, 16);
    QCOMPARE(spec.metrics.hoverRadius, 10);

    QCOMPARE(colorHex(spec.colors.hover),
             colorHex(QColor::fromString(QStringLiteral("#11223344"))));
    QCOMPARE(colorHex(spec.colors.border), colorHex(SkinLoader::defaultSpec().colors.border));

    // 图片路径必须解析成皮肤目录下的绝对路径
    const QString expectedLeft = QDir::cleanPath(skinDir) + QStringLiteral("/bg/left.png");
    QVERIFY(spec.backgrounds.bottom.isComplete());
    QCOMPARE(spec.backgrounds.bottom.left, expectedLeft);
    QCOMPARE(spec.backgrounds.bottom.fill, SegmentFill::Tile);
    QVERIFY(spec.backgrounds.top.isEmpty());

    QCOMPARE(spec.runDot.kind, RunDotKind::Image);
    QCOMPARE(spec.runDot.size, 6);
    QVERIFY(spec.runDot.image.endsWith(QStringLiteral("/bg/dot.png")));
}

void SkinLoaderTest::loadFromDirectory_clampsOutOfRangeNumbers()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());

    QJsonObject metrics;
    metrics.insert(QStringLiteral("cornerRadius"), -5);
    metrics.insert(QStringLiteral("borderWidth"), 8);
    metrics.insert(QStringLiteral("hoverRadius"), 999);
    QJsonObject runDot;
    runDot.insert(QStringLiteral("size"), 0);
    runDot.insert(QStringLiteral("offset"), 99);
    QJsonObject root;
    root.insert(QStringLiteral("opacity"), 500);
    root.insert(QStringLiteral("metrics"), metrics);
    root.insert(QStringLiteral("runDot"), runDot);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(spec.opacity, 100);
    QCOMPARE(spec.metrics.cornerRadius, 0);
    QCOMPARE(spec.metrics.borderWidth, 4);
    QCOMPARE(spec.metrics.hoverRadius, 48);
    QCOMPARE(spec.runDot.size, 1);
    QCOMPARE(spec.runDot.offset, 32);
}

void SkinLoaderTest::loadFromDirectory_wrongTypesUseDefaults()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());

    QJsonObject metrics;
    metrics.insert(QStringLiteral("cornerRadius"), true);
    QJsonObject runDot;
    runDot.insert(QStringLiteral("size"), QStringLiteral("big"));
    QJsonObject root;
    root.insert(QStringLiteral("opacity"), QStringLiteral("abc"));
    root.insert(QStringLiteral("backdrop"), 42);
    root.insert(QStringLiteral("metrics"), metrics);
    root.insert(QStringLiteral("runDot"), runDot);
    // 整段类型不对时按「整组用默认值」处理，不能崩溃
    root.insert(QStringLiteral("backgrounds"), QJsonArray());
    root.insert(QStringLiteral("colors"), QStringLiteral("not-an-object"));
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    const SkinSpec defaults = SkinLoader::defaultSpec();
    QCOMPARE(spec.opacity, defaults.opacity);
    QCOMPARE(spec.backdrop, BackdropKind::None);
    QCOMPARE(spec.metrics.cornerRadius, defaults.metrics.cornerRadius);
    QCOMPARE(spec.runDot.size, defaults.runDot.size);
    QCOMPARE(colorHex(spec.colors.text), colorHex(defaults.colors.text));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
    QVERIFY(spec.backgrounds.top.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_invalidColorsUseDefaults()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());

    QJsonObject colors;
    colors.insert(QStringLiteral("text"), QStringLiteral("red"));             // 颜色名不在契约内
    colors.insert(QStringLiteral("border"), QStringLiteral("#12345"));        // 位数不对
    colors.insert(QStringLiteral("hover"), 123456);                           // 类型不对
    colors.insert(QStringLiteral("selection"), QStringLiteral("#FF00FF00"));  // 合法：AARRGGBB
    QJsonObject root;
    root.insert(QStringLiteral("colors"), colors);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));

    const SkinSpec defaults = SkinLoader::defaultSpec();
    QCOMPARE(colorHex(spec.colors.text), colorHex(defaults.colors.text));
    QCOMPARE(colorHex(spec.colors.border), colorHex(defaults.colors.border));
    QCOMPARE(colorHex(spec.colors.hover), colorHex(defaults.colors.hover));
    QCOMPARE(colorHex(spec.colors.selection),
             colorHex(QColor::fromString(QStringLiteral("#FF00FF00"))));
}

void SkinLoaderTest::loadFromDirectory_rejectsPathEscape()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/right.png")));
    // 关键：皮肤目录外**真实存在**一张可解码的 PNG，否则「图片不存在」也会让用例通过，
    // 就算删掉 `..` 校验这里仍然是绿的，测不出逃逸。
    const QString escapePng = QDir(temp.path()).absoluteFilePath(QStringLiteral("escape.png"));
    QVERIFY(writePng(escapePng));
    QVERIFY(QFileInfo(escapePng).isFile());
    QVERIFY(QFileInfo(escapePng).size() > 0);

    QJsonObject backgrounds;
    // 左段尝试跳出皮肤目录：该方向必须整组作废
    backgrounds.insert(QStringLiteral("bottom"), makeBackground(QStringLiteral("../escape.png"),
                                                                QStringLiteral("bg/middle.png"),
                                                                QStringLiteral("bg/right.png")));
    // 顶边不受影响，仍然是齐全的三段
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/top-left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/top-middle.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/top-right.png")));
    backgrounds.insert(QStringLiteral("top"), makeBackground(QStringLiteral("bg/top-left.png"),
                                                             QStringLiteral("bg/top-middle.png"),
                                                             QStringLiteral("bg/top-right.png")));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    // 越界只降级单个方向，不算整体失败
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
    QVERIFY(spec.backgrounds.top.isComplete());
}

void SkinLoaderTest::loadFromDirectory_rejectsAbsoluteImagePath()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/right.png")));
    // 绝对路径同样指向一张真实存在的 PNG：只允许相对路径，必须整组作废
    const QString absolutePng = QDir(temp.path()).absoluteFilePath(QStringLiteral("outside.png"));
    QVERIFY(writePng(absolutePng));
    QVERIFY(QFileInfo(absolutePng).isFile());

    QJsonObject backgrounds;
    backgrounds.insert(QStringLiteral("bottom"),
                       makeBackground(absolutePng, QStringLiteral("bg/middle.png"),
                                      QStringLiteral("bg/right.png")));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_acceptsDottedFileName()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    // `..left.png` 是一个普通文件名，只拒绝真正的 ".." 路径分量
    QVERIFY(writePng(skinDir + QStringLiteral("/..left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/..middle.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/..right.png")));

    QJsonObject backgrounds;
    backgrounds.insert(QStringLiteral("bottom"),
                       makeBackground(QStringLiteral("..left.png"), QStringLiteral("..middle.png"),
                                      QStringLiteral("..right.png")));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isComplete());
    QVERIFY(spec.backgrounds.bottom.left.endsWith(QStringLiteral("/..left.png")));
}

void SkinLoaderTest::loadFromDirectory_partialSegmentsClearsDirection()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));

    QJsonObject backgrounds;
    backgrounds.insert(
        QStringLiteral("bottom"),
        makeBackground(QStringLiteral("bg/left.png"), QStringLiteral("bg/middle.png"), QString()));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
    QVERIFY(spec.backgrounds.bottom.middle.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_missingImageClearsDirection()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));
    // right.png 故意不创建

    QJsonObject backgrounds;
    backgrounds.insert(QStringLiteral("bottom"), makeBackground(QStringLiteral("bg/left.png"),
                                                                QStringLiteral("bg/middle.png"),
                                                                QStringLiteral("bg/right.png")));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_emptyImageClearsDirection()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/left.png")));
    QVERIFY(writePng(skinDir + QStringLiteral("/bg/middle.png")));
    // 0 字节 PNG：文件存在但永远解码失败，必须整组作废，否则绘制层会按「有图片」走
    QVERIFY(writeEmptyFile(skinDir + QStringLiteral("/bg/right.png")));

    QJsonObject backgrounds;
    backgrounds.insert(QStringLiteral("bottom"), makeBackground(QStringLiteral("bg/left.png"),
                                                                QStringLiteral("bg/middle.png"),
                                                                QStringLiteral("bg/right.png")));
    QJsonObject root;
    root.insert(QStringLiteral("backgrounds"), backgrounds);
    QVERIFY(writeSkinJson(skinDir, root));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
}

void SkinLoaderTest::loadFromDirectory_oversizedJsonFails()
{
    const SkinSpec defaults = SkinLoader::defaultSpec();
    // 超过 1 MiB 上限的 skin.json：皮肤目录用户可写且被热加载监听，不能整块读进内存
    const QByteArray payload =
        QByteArray("{\"name\": \"") + QByteArray(2 * 1024 * 1024, 'x') + QByteArray("\"}");

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
    QVERIFY(writeSkinJson(skinDir, payload));
    QVERIFY(QFileInfo(skinDir + QStringLiteral("/skin.json")).size() > 1024 * 1024);

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY(!error.isEmpty());
    QCOMPARE(spec.id, defaults.id);
    QCOMPARE(spec.opacity, defaults.opacity);

    // 枚举路径不写 error，只告警并把显示名退回目录名
    const QString userSkinDir =
        SkinLoader::userSkinDirectory() + QLatin1Char('/') + userTestSkinId();
    QVERIFY(writeSkinJson(userSkinDir, payload));
    const QList<SkinInfo> skins = SkinLoader::availableSkins();
    QString displayName;
    for (const SkinInfo& info : skins)
    {
        if (info.id == userTestSkinId())
        {
            displayName = info.displayName;
        }
    }
    QCOMPARE(displayName, userTestSkinId());
}

void SkinLoaderTest::loadFromDirectory_trustsCallerId()
{
    // 80 字符的目录名：loadFromDirectory() 不校验 id（分工是 load() 校验），仍然正常加载
    const QString longName(80, QLatin1Char('b'));
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString skinDir = QDir(temp.path()).absoluteFilePath(longName);

    QJsonObject skin;
    skin.insert(QStringLiteral("opacity"), 42);
    QVERIFY(writeSkinJson(skinDir, skin));

    QString error;
    const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(spec.id, longName);
    QCOMPARE(spec.opacity, 42);
    // 显示名与 availableSkins() 共用同一套截断规则：缺省取目录名后截到 64 字符
    QCOMPARE(spec.displayName, longName.left(64));

    // 同一个 id 走 load() 会被拒绝：两者分工在此固定下来
    QString loadError;
    const SkinSpec rejected = SkinLoader::load(longName, &loadError);
    QVERIFY(!loadError.isEmpty());
    QCOMPARE(rejected.id, QStringLiteral("default"));
}

void SkinLoaderTest::loadFromDirectory_missingOrBrokenJsonFails()
{
    const SkinSpec defaults = SkinLoader::defaultSpec();

    // 1. 目录存在但没有 skin.json
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
        QVERIFY(writePng(skinDir + QStringLiteral("/bg/left.png")));

        QString error;
        const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(spec.id, defaults.id);
        QCOMPARE(colorHex(spec.colors.background), colorHex(defaults.colors.background));
        QVERIFY(spec.backgrounds.bottom.isEmpty());
    }

    // 2. JSON 语法错误
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
        QVERIFY(writeSkinJson(skinDir, QByteArray("{ \"opacity\": 50, ")));

        QString error;
        const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(spec.id, defaults.id);
        QCOMPARE(spec.opacity, defaults.opacity);
    }

    // 3. 顶层不是对象
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString skinDir = QDir(temp.path()).absoluteFilePath(testSkinName());
        QVERIFY(writeSkinJson(skinDir, QByteArray("[1, 2, 3]")));

        QString error;
        const SkinSpec spec = SkinLoader::loadFromDirectory(skinDir, &error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(spec.id, defaults.id);
    }

    // 4. 目录本身不存在
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QString error;
        const SkinSpec spec = SkinLoader::loadFromDirectory(
            QDir(temp.path()).absoluteFilePath(QStringLiteral("no-such-skin")), &error);
        QVERIFY(!error.isEmpty());
        QCOMPARE(spec.id, defaults.id);
    }
}

void SkinLoaderTest::availableSkins_scansUserDirectory()
{
    const QString root = SkinLoader::userSkinDirectory();
    const QString withJson = root + QLatin1Char('/') + userTestSkinId();
    const QString withoutJson = root + QLatin1Char('/') + userTestSkinWithoutJsonId();
    QVERIFY(QDir().mkpath(withoutJson));
    // 皮肤目录内的嵌套子目录：只扫一层，不能把 bg/ 之类的子目录也当成皮肤
    QVERIFY(QDir().mkpath(withJson + QLatin1Char('/') + userTestSkinNestedId()));
    // 目录名含 ".."：load() 会拒绝这种 id，枚举时必须同样跳过，否则菜单项点了就退回 Default
    const QString invalidName = userTestSkinInvalidIdName();
    QVERIFY(QDir().mkpath(root + QLatin1Char('/') + invalidName));

    QJsonObject skin;
    skin.insert(QStringLiteral("name"), QStringLiteral("自测皮肤"));
    QVERIFY(writeSkinJson(withJson, skin));
    QVERIFY(writeSkinJson(root + QLatin1Char('/') + invalidName, skin));

    const QList<SkinInfo> skins = SkinLoader::availableSkins();
    qsizetype withJsonCount = 0;
    qsizetype withoutJsonCount = 0;
    qsizetype nestedCount = 0;
    qsizetype invalidCount = 0;
    QString parsedName;
    QString fallbackName;
    for (const SkinInfo& info : skins)
    {
        if (info.id == userTestSkinId())
        {
            ++withJsonCount;
            parsedName = info.displayName;
        }
        else if (info.id == userTestSkinWithoutJsonId())
        {
            ++withoutJsonCount;
            fallbackName = info.displayName;
        }
        else if (info.id == userTestSkinNestedId())
        {
            ++nestedCount;
        }
        else if (info.id == invalidName)
        {
            ++invalidCount;
        }
        // 结果里的 id 只能是单层目录名，绝不会带路径分隔符
        QVERIFY(!info.id.contains(QLatin1Char('/')));
        QVERIFY(!info.id.contains(QLatin1Char('\\')));
    }
    // 同名只出现一次，且只扫一层（嵌套子目录不会成为皮肤）
    QCOMPARE(withJsonCount, 1);
    QCOMPARE(withoutJsonCount, 1);
    QCOMPARE(nestedCount, 0);
    // 不合法的目录名被过滤掉，不会出现在菜单里
    QCOMPARE(invalidCount, 0);
    QCOMPARE(parsedName, QStringLiteral("自测皮肤"));
    // 没有 skin.json 时显示名退回 id
    QCOMPARE(fallbackName, userTestSkinWithoutJsonId());

    for (qsizetype i = 1; i < skins.size(); ++i)
    {
        QVERIFY2(skins.at(i - 1).id < skins.at(i).id,
                 qPrintable(skins.at(i - 1).id + QStringLiteral(" / ") + skins.at(i).id));
    }
}

void SkinLoaderTest::load_rejectsInvalidId()
{
    const SkinSpec defaults = SkinLoader::defaultSpec();
    const QStringList invalidIds = {
        QString(),
        QStringLiteral("a/b"),
        QStringLiteral("a\\b"),
        QStringLiteral(".."),
        QStringLiteral("a..b"),
        QStringLiteral("C:skin"),
        QString(65, QLatin1Char('a')),
    };
    for (const QString& id : invalidIds)
    {
        QString error;
        const SkinSpec spec = SkinLoader::load(id, &error);
        QVERIFY2(!error.isEmpty(), qPrintable(QStringLiteral("id 应被拒绝：%1").arg(id)));
        QCOMPARE(spec.id, defaults.id);
    }
}

void SkinLoaderTest::load_acceptsMaxLengthId()
{
    // 边界另一侧：恰好 64 字符必须能加载
    const QString id = userTestSkinMaxLengthId();
    QCOMPARE(id.size(), 64);
    QJsonObject skin;
    skin.insert(QStringLiteral("name"), QStringLiteral("边界皮肤"));
    QVERIFY(writeSkinJson(SkinLoader::userSkinDirectory() + QLatin1Char('/') + id, skin));

    QString error = QStringLiteral("sentinel");
    const SkinSpec spec = SkinLoader::load(id, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(spec.id, id);
    QCOMPARE(spec.displayName, QStringLiteral("边界皮肤"));
}

void SkinLoaderTest::load_missingSkinFallsBackToDefault()
{
    const SkinSpec defaults = SkinLoader::defaultSpec();
    QString error;
    const SkinSpec spec = SkinLoader::load(QStringLiteral("zzz-definitely-missing"), &error);
    QVERIFY(!error.isEmpty());
    QCOMPARE(spec.id, defaults.id);
    QCOMPARE(colorHex(spec.colors.background), colorHex(defaults.colors.background));
    QVERIFY(spec.backgrounds.bottom.isEmpty());
}

void SkinLoaderTest::load_findsUserSkin()
{
    const QString skinDir = SkinLoader::userSkinDirectory() + QLatin1Char('/') + userTestSkinId();
    QJsonObject skin;
    skin.insert(QStringLiteral("name"), QStringLiteral("用户皮肤"));
    skin.insert(QStringLiteral("opacity"), 65);
    QVERIFY(writeSkinJson(skinDir, skin));

    QString error = QStringLiteral("sentinel");
    const SkinSpec spec = SkinLoader::load(userTestSkinId(), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(spec.id, userTestSkinId());
    QCOMPARE(spec.displayName, QStringLiteral("用户皮肤"));
    QCOMPARE(spec.opacity, 65);
}

QTEST_GUILESS_MAIN(SkinLoaderTest)

#include "tst_skinloader.moc"
