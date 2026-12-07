/**
 * @file   tst_backdropgeometry.cpp
 * @brief  BackdropGeometry 单元测试：铺满窗口时的源帧裁切计算。
 *
 * @details
 * 背景窗口与视频帧的宽高比通常不同，铺满且不变形只能等比覆盖后居中裁切。
 * GPU 呈现时这个结果直接作为视频处理器 Blt 的源矩形，算错会拉伸或偏移。
 */
#include <QTest>

#include "wallpaper/BackdropGeometry.hpp"

using my_dock::wallpaper::coverSourceRect;

/**
 * @brief 几何计算用例。
 */
class TestBackdropGeometry : public QObject
{
    Q_OBJECT

private slots:
    void sameAspect_usesWholeFrame();
    void widerFrame_cropsLeftRight();
    void tallerFrame_cropsTopBottom();
    void invalidSizes_returnEmpty();
};

void TestBackdropGeometry::sameAspect_usesWholeFrame()
{
    const QRectF rect = coverSourceRect(QSizeF(3840, 2160), QSizeF(2560, 1440));
    QCOMPARE(rect, QRectF(0.0, 0.0, 3840.0, 2160.0));
}

void TestBackdropGeometry::widerFrame_cropsLeftRight()
{
    // 21:9 素材铺 16:9 窗口：按高度取满，左右各裁
    const QRectF rect = coverSourceRect(QSizeF(2560, 1080), QSizeF(1920, 1080));
    QCOMPARE(rect.height(), 1080.0);
    QCOMPARE(rect.width(), 1920.0);
    QCOMPARE(rect.left(), 320.0);
    QCOMPARE(rect.top(), 0.0);
}

void TestBackdropGeometry::tallerFrame_cropsTopBottom()
{
    // 4:3 素材铺 16:9 窗口：按宽度取满，上下各裁
    const QRectF rect = coverSourceRect(QSizeF(1440, 1080), QSizeF(1920, 1080));
    QCOMPARE(rect.width(), 1440.0);
    QCOMPARE(rect.height(), 810.0);
    QCOMPARE(rect.left(), 0.0);
    QCOMPARE(rect.top(), 135.0);
}

void TestBackdropGeometry::invalidSizes_returnEmpty()
{
    QVERIFY(coverSourceRect(QSizeF(0, 1080), QSizeF(1920, 1080)).isNull());
    QVERIFY(coverSourceRect(QSizeF(1920, 1080), QSizeF(0, 0)).isNull());
}

QTEST_GUILESS_MAIN(TestBackdropGeometry)

#include "tst_backdropgeometry.moc"
