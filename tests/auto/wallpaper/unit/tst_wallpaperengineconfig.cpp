/**
 * @file   tst_wallpaperengineconfig.cpp
 * @brief  Wallpaper Engine `config.json` 选中壁纸解析的单元测试。
 *
 * @details 覆盖多用户挑选、多显示器排序、缺字段与类型错误的安全降级、超大输入拒绝，
 *          以及按显示器序号取选中项时回退 Monitor0 的规则。
 */
#include <QByteArray>
#include <QList>
#include <QString>
#include <QTest>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/source/WallpaperEngineConfig.hpp"

using my_dock::wallpaper::source::parseSelectedWallpapers;
using my_dock::wallpaper::source::SelectedWallpaper;
using my_dock::wallpaper::source::selectionForMonitor;

/**
 * @brief config.json 解析测试夹具。
 */
class WallpaperEngineConfigTest : public QObject
{
    Q_OBJECT

private slots:
    void parse_preferredUser_wins();
    void parse_preferredUserCaseInsensitive_matches();
    void parse_unknownUser_fallsBackToFirstWithSelection();
    void parse_preferredUserWithoutSelection_fallsBack();
    void parse_multipleMonitors_sortedNumerically();
    void parse_playlist_readsName();
    void parse_missingOrWrongTypedFields_skipped();
    void parse_invalidMonitorKeys_ignored();
    void parse_invalidJson_returnsEmptyWithError();
    void parse_rootNotObject_returnsEmptyWithError();
    void parse_oversizedInput_rejected();
    void parse_noSelection_returnsEmptyWithError();
    void selection_exactMonitor_returned();
    void selection_missingMonitor_fallsBackToMonitor0();
    void selection_negativeIndex_fallsBackToMonitor0();
    void selection_noMonitor0_returnsNullopt();
};

void WallpaperEngineConfigTest::parse_preferredUser_wins()
{
    // 与本机实测结构一致：旧用户段与当前用户段并存，路径含中文与正斜杠
    const QByteArray json = R"({
        "11233": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "E:/ws/431960/3394688278/scene.pkg"}}}}},
        "installdirectory": "E:/Game/Steam/steamapps/common/wallpaper_engine",
        "lixinlong": {"general": {"playlists": [], "wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "E:/ws/431960/2887441654/草神白4k桌面版.mp4"}}}}}
    })";
    QString error;
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("lixinlong"), &error);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().monitorKey, QStringLiteral("Monitor0"));
    QCOMPARE(result.first().file, QStringLiteral("E:/ws/431960/2887441654/草神白4k桌面版.mp4"));
    QVERIFY(result.first().playlistName.isEmpty());
}

void WallpaperEngineConfigTest::parse_preferredUserCaseInsensitive_matches()
{
    const QByteArray json = R"({
        "Alpha": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "C:/a/scene.pkg"}}}}},
        "LiXinLong": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "C:/b/video.mp4"}}}}}
    })";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("lixinlong"), nullptr);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().file, QStringLiteral("C:/b/video.mp4"));
}

void WallpaperEngineConfigTest::parse_unknownUser_fallsBackToFirstWithSelection()
{
    // "aaa" 没有选中项，应跳过；"bbb" 是第一份有选中项的用户段
    const QByteArray json = R"({
        "aaa": {"general": {"playlists": []}},
        "bbb": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "C:/bbb/scene.pkg"}}}}},
        "ccc": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "C:/ccc/scene.pkg"}}}}}
    })";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("nobody"), nullptr);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().file, QStringLiteral("C:/bbb/scene.pkg"));

    // 用户名为空同样走回退
    QCOMPARE(parseSelectedWallpapers(json, QString(), nullptr).first().file,
             QStringLiteral("C:/bbb/scene.pkg"));
}

void WallpaperEngineConfigTest::parse_preferredUserWithoutSelection_fallsBack()
{
    const QByteArray json = R"({
        "me": {"general": {"wallpaperconfig": {"selectedwallpapers": {}}}},
        "old": {"general": {"wallpaperconfig": {"selectedwallpapers":
            {"Monitor0": {"file": "C:/old/scene.pkg"}}}}}
    })";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("me"), nullptr);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().file, QStringLiteral("C:/old/scene.pkg"));
}

void WallpaperEngineConfigTest::parse_multipleMonitors_sortedNumerically()
{
    // QJsonObject 的字典序会把 Monitor10 排在 Monitor2 前，结果必须按数字序
    const QByteArray json = R"({"u": {"general": {"wallpaperconfig": {"selectedwallpapers": {
        "Monitor10": {"file": "C:/10.mp4"},
        "Monitor2": {"file": "C:/2.mp4"},
        "Monitor0": {"file": "C:/0.mp4"},
        "Monitor1": {"file": "C:/1.mp4"}
    }}}}})";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("u"), nullptr);
    QCOMPARE(result.size(), 4);
    QCOMPARE(result.at(0).monitorKey, QStringLiteral("Monitor0"));
    QCOMPARE(result.at(1).monitorKey, QStringLiteral("Monitor1"));
    QCOMPARE(result.at(2).monitorKey, QStringLiteral("Monitor2"));
    QCOMPARE(result.at(3).monitorKey, QStringLiteral("Monitor10"));
}

void WallpaperEngineConfigTest::parse_playlist_readsName()
{
    const QByteArray json = R"({"u": {"general": {"wallpaperconfig": {"selectedwallpapers": {
        "Monitor0": {"file": "C:/0.mp4", "playlist": {"name": "日常", "items": []}},
        "Monitor1": {"file": "C:/1.mp4", "playlist": "直接字符串"},
        "Monitor2": {"file": "C:/2.mp4", "playlist": 42}
    }}}}})";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("u"), nullptr);
    QCOMPARE(result.size(), 3);
    QCOMPARE(result.at(0).playlistName, QStringLiteral("日常"));
    QCOMPARE(result.at(1).playlistName, QStringLiteral("直接字符串"));
    // 类型不符的 playlist 按没有处理，不影响选中项本身
    QVERIFY(result.at(2).playlistName.isEmpty());
    QCOMPARE(result.at(2).file, QStringLiteral("C:/2.mp4"));
}

void WallpaperEngineConfigTest::parse_missingOrWrongTypedFields_skipped()
{
    const QByteArray json = R"({
        "a": "not an object",
        "b": {"general": []},
        "c": {"general": {"wallpaperconfig": {"selectedwallpapers": [1, 2]}}},
        "d": {"general": {"wallpaperconfig": {"selectedwallpapers": {
            "Monitor0": "C:/str.mp4",
            "Monitor1": {"file": 123},
            "Monitor2": {"file": ""},
            "Monitor3": {"nofile": "C:/x.mp4"},
            "Monitor4": {"file": "C:/ok.mp4"}
        }}}}
    })";
    QString error;
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("a"), &error);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().monitorKey, QStringLiteral("Monitor4"));
    QCOMPARE(result.first().file, QStringLiteral("C:/ok.mp4"));
}

void WallpaperEngineConfigTest::parse_invalidMonitorKeys_ignored()
{
    const QByteArray json = R"({"u": {"general": {"wallpaperconfig": {"selectedwallpapers": {
        "Monitor": {"file": "C:/empty.mp4"},
        "Monitor01": {"file": "C:/leadingzero.mp4"},
        "Monitor-1": {"file": "C:/negative.mp4"},
        "Monitor１": {"file": "C:/fullwidth.mp4"},
        "Monitor99999999999": {"file": "C:/huge.mp4"},
        "monitor0": {"file": "C:/lower.mp4"},
        "Screen0": {"file": "C:/screen.mp4"},
        "Monitor3": {"file": "C:/three.mp4"}
    }}}}})";
    const QList<SelectedWallpaper> result =
        parseSelectedWallpapers(json, QStringLiteral("u"), nullptr);
    QCOMPARE(result.size(), 1);
    QCOMPARE(result.first().monitorKey, QStringLiteral("Monitor3"));
}

void WallpaperEngineConfigTest::parse_invalidJson_returnsEmptyWithError()
{
    QString error;
    QVERIFY(parseSelectedWallpapers("{\"u\": {", QStringLiteral("u"), &error).isEmpty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(parseSelectedWallpapers(QByteArray(), QStringLiteral("u"), &error).isEmpty());
    QVERIFY(!error.isEmpty());

    // error 为空指针时不崩
    QVERIFY(parseSelectedWallpapers("garbage", QString(), nullptr).isEmpty());
}

void WallpaperEngineConfigTest::parse_rootNotObject_returnsEmptyWithError()
{
    QString error;
    QVERIFY(parseSelectedWallpapers("[1, 2, 3]", QString(), &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void WallpaperEngineConfigTest::parse_oversizedInput_rejected()
{
    // 内容本身合法，但超过上限一个字节：必须在解析前拒绝
    const QByteArray valid =
        R"({"u": {"general": {"wallpaperconfig": {"selectedwallpapers": {"Monitor0": {"file": "C:/a.mp4"}}}}}})";
    QByteArray oversized = valid;
    oversized.append(
        QByteArray(static_cast<qsizetype>(my_dock::wallpaper::format::kMaxJsonDocumentBytes) -
                       valid.size() + 1,
                   ' '));
    QString error;
    QVERIFY(parseSelectedWallpapers(oversized, QStringLiteral("u"), &error).isEmpty());
    QVERIFY(!error.isEmpty());

    // 正好等于上限时仍然解析
    oversized.chop(1);
    QCOMPARE(parseSelectedWallpapers(oversized, QStringLiteral("u"), nullptr).size(), 1);
}

void WallpaperEngineConfigTest::parse_noSelection_returnsEmptyWithError()
{
    QString error;
    QVERIFY(parseSelectedWallpapers(R"({"u": {"general": {}}})", QStringLiteral("u"), &error)
                .isEmpty());
    QVERIFY(!error.isEmpty());

    error.clear();
    QVERIFY(parseSelectedWallpapers("{}", QString(), &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

namespace
{
/**
 * @brief 构造一个选中项。
 * @param key 显示器键。
 * @param file 主文件路径。
 * @return 选中项。
 */
SelectedWallpaper makeSelection(const QString& key, const QString& file)
{
    SelectedWallpaper selection;
    selection.monitorKey = key;
    selection.file = file;
    return selection;
}
}  // namespace

void WallpaperEngineConfigTest::selection_exactMonitor_returned()
{
    const QList<SelectedWallpaper> selections = {
        makeSelection(QStringLiteral("Monitor0"), QStringLiteral("C:/0.mp4")),
        makeSelection(QStringLiteral("Monitor1"), QStringLiteral("C:/1.mp4"))};
    const std::optional<SelectedWallpaper> result = selectionForMonitor(selections, 1);
    QVERIFY(result.has_value());
    QCOMPARE(result->file, QStringLiteral("C:/1.mp4"));
}

void WallpaperEngineConfigTest::selection_missingMonitor_fallsBackToMonitor0()
{
    const QList<SelectedWallpaper> selections = {
        makeSelection(QStringLiteral("Monitor0"), QStringLiteral("C:/0.mp4")),
        makeSelection(QStringLiteral("Monitor1"), QStringLiteral("C:/1.mp4"))};
    const std::optional<SelectedWallpaper> result = selectionForMonitor(selections, 5);
    QVERIFY(result.has_value());
    QCOMPARE(result->monitorKey, QStringLiteral("Monitor0"));
}

void WallpaperEngineConfigTest::selection_negativeIndex_fallsBackToMonitor0()
{
    const QList<SelectedWallpaper> selections = {
        makeSelection(QStringLiteral("Monitor0"), QStringLiteral("C:/0.mp4"))};
    const std::optional<SelectedWallpaper> result = selectionForMonitor(selections, -1);
    QVERIFY(result.has_value());
    QCOMPARE(result->monitorKey, QStringLiteral("Monitor0"));
}

void WallpaperEngineConfigTest::selection_noMonitor0_returnsNullopt()
{
    const QList<SelectedWallpaper> selections = {
        makeSelection(QStringLiteral("Monitor1"), QStringLiteral("C:/1.mp4"))};
    QVERIFY(!selectionForMonitor(selections, 3).has_value());
    QVERIFY(!selectionForMonitor({}, 0).has_value());
    // 精确命中不依赖 Monitor0 存在
    QVERIFY(selectionForMonitor(selections, 1).has_value());
}

QTEST_GUILESS_MAIN(WallpaperEngineConfigTest)

#include "tst_wallpaperengineconfig.moc"
