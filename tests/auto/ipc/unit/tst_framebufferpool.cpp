/**
 * @file   tst_framebufferpool.cpp
 * @brief  FrameBufferPool 单元测试：块复用、空闲上限、QImage 与池的生命周期、格式与尺寸校验。
 *
 * @details
 * 池的价值是「同一尺寸的帧反复复用同一块内存」，因此除了功能正确，还要验证：
 * - 释放后立刻再取会拿到同一块地址（`reuseCount` 增加、`createCount` 不变）；
 * - 空闲块数不超过上限（超过时整档归还系统）；
 * - 图像比池活得久时不悬垂（回调把块还给共享状态，不是还给已析构的池对象）；
 * - 非 32 位格式、空尺寸返回空图，调用方可以安全地走自己的分配路径。
 */
#include <QImage>
#include <QSize>
#include <QTest>
#include <QtGlobal>
#include <memory>
#include <vector>

#include "ipc/FrameBufferPool.hpp"

using my_dock::ipc::FrameBufferPool;
using my_dock::ipc::kFramePoolMaxIdlePerSize;

namespace
{
/// 用例用的小尺寸：不必真去申请 33MB，行为与 4K 一致。
constexpr QSize kTestSize(64, 48);

/// 用例用的像素格式（32 位，与生产一致）。
constexpr QImage::Format kTestFormat = QImage::Format_ARGB32_Premultiplied;
}  // namespace

/**
 * @brief 帧缓冲池用例。
 */
class TestFrameBufferPool : public QObject
{
    Q_OBJECT

private slots:
    void acquire_returnsUsableImage();
    void releaseThenAcquire_reusesSameBlock();
    void idleBlocks_areCapped();
    void imageOutlivesPool_isSafe();
    void unsupportedFormat_returnsNullImage();
    void emptySize_returnsNullImage();
    void independentSizes_haveIndependentSlots();
};

void TestFrameBufferPool::acquire_returnsUsableImage()
{
    FrameBufferPool pool;
    QImage image = pool.acquire(kTestSize, kTestFormat);

    QVERIFY(!image.isNull());
    QCOMPARE(image.size(), kTestSize);
    QCOMPARE(image.format(), kTestFormat);
    QCOMPARE(image.bytesPerLine(), kTestSize.width() * 4);
    // 每块独占一个池 chunk：刚取走一块时没有空闲块，计数与实际占用一致
    QCOMPARE(pool.idleCount(kTestSize, kTestFormat), qsizetype{0});

    // 像素可写可读：外部缓冲没有初始化，这里写入后立刻读回
    image.scanLine(0)[0] = static_cast<uchar>(0x12);
    QCOMPARE(image.scanLine(0)[0], static_cast<uchar>(0x12));
}

void TestFrameBufferPool::releaseThenAcquire_reusesSameBlock()
{
    FrameBufferPool pool;
    const uchar* firstBlock = nullptr;
    {
        const QImage image = pool.acquire(kTestSize, kTestFormat);
        QVERIFY(!image.isNull());
        firstBlock = image.constScanLine(0);
        QCOMPARE(pool.reuseCount(), quint64{0});
        QCOMPARE(pool.createCount(), quint64{1});
    }
    // 图像销毁 → 块归还 → 再取应当复用同一块
    QCOMPARE(pool.idleCount(kTestSize, kTestFormat), qsizetype{1});
    const QImage again = pool.acquire(kTestSize, kTestFormat);
    QVERIFY(!again.isNull());
    QCOMPARE(again.constScanLine(0), firstBlock);
    QCOMPARE(pool.reuseCount(), quint64{1});
    QCOMPARE(pool.createCount(), quint64{1});
}

void TestFrameBufferPool::idleBlocks_areCapped()
{
    FrameBufferPool pool(1);
    // 同时取三块：超过上限也不会失败，只是没有空闲块可复用
    std::vector<QImage> images;
    for (qint32 index = 0; index < 3; ++index)
    {
        images.push_back(pool.acquire(kTestSize, kTestFormat));
        QVERIFY(!images.back().isNull());
    }
    QCOMPARE(pool.idleCount(kTestSize, kTestFormat), qsizetype{0});

    // 全部归还：空闲块数不得超过上限 1（超出的被 purge 掉）
    images.clear();
    QVERIFY2(pool.idleCount(kTestSize, kTestFormat) <= qsizetype{1},
             qPrintable(QStringLiteral("idle=%1").arg(pool.idleCount(kTestSize, kTestFormat))));
    // 归还后仍能正常取块
    const QImage next = pool.acquire(kTestSize, kTestFormat);
    QVERIFY(!next.isNull());
}

void TestFrameBufferPool::imageOutlivesPool_isSafe()
{
    QImage image;
    {
        FrameBufferPool pool;
        image = pool.acquire(kTestSize, kTestFormat);
        QVERIFY(!image.isNull());
    }
    // 池已析构：图像仍然可读，析构时归还到共享状态而不是野指针
    QCOMPARE(image.size(), kTestSize);
    QCOMPARE(image.constScanLine(0)[0], image.constScanLine(0)[0]);
}

void TestFrameBufferPool::unsupportedFormat_returnsNullImage()
{
    FrameBufferPool pool;
    QVERIFY(pool.acquire(kTestSize, QImage::Format_Grayscale8).isNull());
    QVERIFY(pool.acquire(kTestSize, QImage::Format_Indexed8).isNull());
}

void TestFrameBufferPool::emptySize_returnsNullImage()
{
    FrameBufferPool pool;
    QVERIFY(pool.acquire(QSize(), kTestFormat).isNull());
    QVERIFY(pool.acquire(QSize(0, 10), kTestFormat).isNull());
}

void TestFrameBufferPool::independentSizes_haveIndependentSlots()
{
    FrameBufferPool pool;
    const QImage small = pool.acquire(QSize(8, 8), kTestFormat);
    QVERIFY(!small.isNull());
    // 帧尺寸变化（分辨率 / DPI 切换）后旧档被摘掉：不让每个历史尺寸都常驻两块
    const QImage large = pool.acquire(QSize(16, 16), kTestFormat);
    QVERIFY(!large.isNull());
    QCOMPARE(pool.idleCount(QSize(8, 8), kTestFormat), qsizetype{0});
    QCOMPARE(pool.idleCount(QSize(16, 16), kTestFormat), qsizetype{0});
    // 切回旧尺寸会重新建档，仍能正常取块
    const QImage smallAgain = pool.acquire(QSize(8, 8), kTestFormat);
    QVERIFY(!smallAgain.isNull());
    QVERIFY(kFramePoolMaxIdlePerSize >= 1);
}

QTEST_GUILESS_MAIN(TestFrameBufferPool)
#include "tst_framebufferpool.moc"
