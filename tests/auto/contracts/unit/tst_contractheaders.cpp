/**
 * @file   tst_contractheaders.cpp
 * @brief  契约头自检：每个契约头都能单独编译，头内 inline 函数的行为符合契约。
 *
 * @details
 * 契约头只允许追加、不改已有签名。本用例保证：
 * - 所有契约头 include 在同一个翻译单元里不冲突（宏、命名空间、重复定义）；
 * - 头内的 inline 纯函数（帧尺寸推导、发布字编解码、后端偏好解析、字节读取器）
 *   行为与注释一致；改动若破坏契约会直接在这里失败。
 *
 * @note 只测头文件里已有实现的部分；只有声明、实现在 .cpp 里的函数不在这里调用。
 */
#include <QByteArray>
#include <QTest>

#include "core/AppRegistryKeys.hpp"
#include "ipc/SharedFrameBuffer.hpp"
#include "ipc/SharedFrameLayout.hpp"
#include "wallpaper/common/protocol/WallpaperProtocol.hpp"
#include "wallpaper/common/render/rhi/RenderDevice.hpp"
#include "wallpaper/common/render/rhi/RenderDeviceFactory.hpp"
#include "wallpaper/common/render/rhi/RenderTypes.hpp"
#include "wallpaper/common/source/BackdropResolver.hpp"
#include "wallpaper/common/types/BackdropPlayer.hpp"
#include "wallpaper/common/types/RenderBackend.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"
#include "wallpaper/format/ByteReader.hpp"
#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/Lz4Block.hpp"
#include "wallpaper/format/MaterialDocument.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/format/SceneDocument.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaper/media/VideoDecoder.hpp"
#include "wallpaper/source/WallpaperEngineConfig.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

using my_dock::wallpaper::PlaybackSpec;
using my_dock::wallpaper::RenderBackendPreference;

/**
 * @brief 契约头自检夹具。
 */
class ContractHeadersTest : public QObject
{
    Q_OBJECT

private slots:
    void registryKeys_matchAutoStartContract();
    void frameSize_scalesWithBlurAndRejectsInvalid();
    void published_roundTrips();
    void mappingBytes_coversHeaderAndThreeSlots();
    void backendPreference_parsesCaseInsensitivelyAndDefaultsToAuto();
    void byteReader_failsClosedOnOverrun();
    void byteReader_readsLengthPrefixedAndCString();
    void wallpaperSource_staticImageDetection();
};

void ContractHeadersTest::registryKeys_matchAutoStartContract()
{
    // 卸载自定义动作按这两个常量清 Run 值，必须与 win::autoStartSubKey()/ValueName() 一致
    QCOMPARE(QString::fromWCharArray(my_dock::core::kRunSubKey),
             QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Run"));
    QCOMPARE(QString::fromWCharArray(my_dock::core::kRunValueName), QStringLiteral("my_dock"));
    QCOMPARE(QString::fromWCharArray(my_dock::core::kAppRegistrySubKey),
             QStringLiteral("Software\\btsd321\\my_dock"));
}

void ContractHeadersTest::frameSize_scalesWithBlurAndRejectsInvalid()
{
    PlaybackSpec spec;
    spec.logicalSize = QSize(2560, 1440);
    spec.devicePixelRatio = 1.5;
    spec.blur = 0;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(3840, 2160));

    // 强度 100 降到 1/16
    spec.blur = 100;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(240, 135));

    // 越界强度钳制到 100
    spec.blur = 500;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(240, 135));

    // 窗口呈现方式与像素路径共用同一帧尺寸语义：模糊强度就是靠降采样实现的
    spec.presentMode = my_dock::wallpaper::BackdropPresentMode::Window;
    spec.blur = 100;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(240, 135));
    spec.presentMode = my_dock::wallpaper::BackdropPresentMode::Pixels;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(240, 135));
    spec.blur = 0;
    QCOMPARE(my_dock::wallpaper::backdropFrameSize(spec), QSize(3840, 2160));

    spec.devicePixelRatio = 0.0;
    QVERIFY(my_dock::wallpaper::backdropFrameSize(spec).isEmpty());

    spec.devicePixelRatio = 1.0;
    spec.logicalSize = QSize();
    QVERIFY(my_dock::wallpaper::backdropFrameSize(spec).isEmpty());

    // 超过 8K 像素上限拒绝
    spec.blur = 0;
    spec.logicalSize = QSize(16000, 16000);
    QVERIFY(my_dock::wallpaper::backdropFrameSize(spec).isEmpty());

    QCOMPARE(my_dock::wallpaper::clampBackdropFps(0), 1);
    QCOMPARE(my_dock::wallpaper::clampBackdropFps(1000), my_dock::wallpaper::kMaxBackdropFps);
}

void ContractHeadersTest::published_roundTrips()
{
    using namespace my_dock::ipc;
    const quint64 word = makePublished(12345, 2);
    QCOMPARE(publishedSlot(word), 2U);
    QCOMPARE(publishedSequence(word), quint64{12345});
    // 槽号只占低两位，越界值被截断而不是污染序号
    QCOMPARE(publishedSequence(makePublished(7, 0xFFU)), quint64{7});
    QCOMPARE(publishedSequence(0), quint64{0});
}

void ContractHeadersTest::mappingBytes_coversHeaderAndThreeSlots()
{
    using namespace my_dock::ipc;
    QCOMPARE(sharedFrameMappingBytes(0, 10), quint64{0});
    QCOMPARE(sharedFrameMappingBytes(2, 3),
             quint64{static_cast<quint64>(kSharedFrameHeaderBytes) + 3U * 2U * 3U * 4U});
}

void ContractHeadersTest::backendPreference_parsesCaseInsensitivelyAndDefaultsToAuto()
{
    using namespace my_dock::wallpaper;
    QCOMPARE(renderBackendPreferenceFromKey(u"VULKAN"), RenderBackendPreference::Vulkan);
    QCOMPARE(renderBackendPreferenceFromKey(u"opengl"), RenderBackendPreference::OpenGL);
    // 空串用 QStringView{}：长度 1 的 u"" 字面量会让 Qt 的 lengthHelper 产生 C4702（/WX 下报错）
    QCOMPARE(renderBackendPreferenceFromKey(QStringView{}), RenderBackendPreference::Auto);
    QCOMPARE(renderBackendPreferenceFromKey(u"metal"), RenderBackendPreference::Auto);
    QCOMPARE(renderBackendPreferenceKey(RenderBackendPreference::Auto), QStringLiteral("auto"));
    QCOMPARE(renderBackendKindKey(RenderBackendKind::OpenGL), QStringLiteral("opengl"));
}

void ContractHeadersTest::byteReader_failsClosedOnOverrun()
{
    const QByteArray bytes = QByteArray::fromHex("01020304");
    my_dock::wallpaper::format::ByteReader reader(bytes);
    QCOMPARE(reader.u32(), 0x04030201U);
    QVERIFY(reader.ok());
    // 越界：返回 0、不前移、置失败态，之后的读取全部返回零值
    QCOMPARE(reader.u8(), quint8{0});
    QVERIFY(!reader.ok());
    QCOMPARE(reader.position(), qsizetype{4});
    QVERIFY(reader.bytes(1).isEmpty());
    QVERIFY(!reader.seek(0));
}

void ContractHeadersTest::byteReader_readsLengthPrefixedAndCString()
{
    QByteArray bytes;
    bytes.append(QByteArray::fromHex("08000000"));
    bytes.append("PKGV0022");
    bytes.append("TEXV0005");
    bytes.append('\0');
    my_dock::wallpaper::format::ByteReader reader(bytes);
    QCOMPARE(reader.lengthPrefixed(16), QByteArray("PKGV0022"));
    QCOMPARE(reader.cString(16), QByteArray("TEXV0005"));
    QVERIFY(reader.ok());
    QCOMPARE(reader.remaining(), qsizetype{0});

    // 长度前缀超过上限即失败
    my_dock::wallpaper::format::ByteReader limited(bytes);
    QVERIFY(limited.lengthPrefixed(4).isEmpty());
    QVERIFY(!limited.ok());

    // 找不到 NUL 失败
    const QByteArray noNul("ABCDEFGH");
    my_dock::wallpaper::format::ByteReader unterminated(noNul);
    QVERIFY(unterminated.cString(4).isEmpty());
    QVERIFY(!unterminated.ok());
}

void ContractHeadersTest::wallpaperSource_staticImageDetection()
{
    using namespace my_dock::wallpaper;
    QVERIFY(isStaticImageSource(ImageSource{QStringLiteral("C:/a.jpg")}));
    QVERIFY(!isStaticImageSource(VideoSource{QStringLiteral("C:/a.mp4")}));
    QVERIFY(!isStaticImageSource(SceneSource{}));
    const WallpaperDescriptor descriptor;
    QCOMPARE(descriptor.origin, WallpaperOrigin::System);
}

QTEST_GUILESS_MAIN(ContractHeadersTest)

#include "tst_contractheaders.moc"
