/**
 * @file   tst_launchpadgrid.cpp
 * @brief  启动台网格纯几何的用例：列数下限、槽位到矩形、槽位可留空。
 */

#include <QtTest>

#include "launcher/LaunchPadGrid.hpp"

using my_dock::launcher::cellRectForSlot;
using my_dock::launcher::columnsFor;
using my_dock::launcher::dropSlotFor;
using my_dock::launcher::insertionIndexFor;
using my_dock::launcher::LaunchPadGrid;

/**
 * @brief 网格几何用例。
 */
class LaunchPadGridTest : public QObject
{
    Q_OBJECT

private slots:
    /// 列数：不足一格也至少 1 列，宽度非法时回退 1
    void columnsFor_neverBelowOne();

    /// 槽位 → 矩形：按行优先排列，起点是 origin
    void cellRectForSlot_rowMajorFromOrigin();

    /// 槽位可以留空：第 5 格仍在第 1 行（列数 4 时为第 2 行第 1 列）
    void cellRectForSlot_supportsGaps();

    /// 非法几何或负槽位返回空矩形
    void cellRectForSlot_invalidInputs();

    /// 落点：块内按行优先、左留白排最前、右留白排本行末尾之后
    void dropSlotFor_resolvesPaddingRules();

    /// 落点：放置区域外或可见行之外取消
    void dropSlotFor_cancelsOutside();

    /// 插入下标：光标落在第几格就插到第几个条目之前（行优先）
    void insertionIndexFor_followsCursorCell();

    /// 插入下标：行内左右留白、网格上下越界都夹到最近端
    void insertionIndexFor_clampsPaddingAndOutside();

    /// 插入下标：空网格、空洞槽位与非法几何
    void insertionIndexFor_handlesGapsAndEmpty();

    /// 插入下标：紧排时与条目下标 1:1，首格之前/首行之上（保留列号）/最后一行之下的边界
    void insertionIndexFor_keepsItemIndexAligned();
};

void LaunchPadGridTest::columnsFor_neverBelowOne()
{
    QCOMPARE(columnsFor(1024, 192), static_cast<qsizetype>(5));
    QCOMPARE(columnsFor(100, 192), static_cast<qsizetype>(1));
    QCOMPARE(columnsFor(0, 192), static_cast<qsizetype>(1));
    QCOMPARE(columnsFor(1024, 0), static_cast<qsizetype>(1));
}

void LaunchPadGridTest::cellRectForSlot_rowMajorFromOrigin()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(10, 20), 4};
    QCOMPARE(cellRectForSlot(grid, 0), QRect(10, 20, 100, 140));
    QCOMPARE(cellRectForSlot(grid, 3), QRect(310, 20, 100, 140));
    QCOMPARE(cellRectForSlot(grid, 4), QRect(10, 160, 100, 140));
}

void LaunchPadGridTest::cellRectForSlot_supportsGaps()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(0, 0), 4};
    // 槽位 5 = 第 1 行第 1 列（槽位 4 可能空着，换算不关心占用）
    QCOMPARE(cellRectForSlot(grid, 5), QRect(100, 140, 100, 140));
}

void LaunchPadGridTest::cellRectForSlot_invalidInputs()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(0, 0), 4};
    QVERIFY(cellRectForSlot(grid, -1).isNull());
    QVERIFY(cellRectForSlot(LaunchPadGrid{QSize(0, 140), QPoint(), 4}, 0).isNull());
    QVERIFY(cellRectForSlot(LaunchPadGrid{QSize(100, 140), QPoint(), 0}, 0).isNull());
}

void LaunchPadGridTest::dropSlotFor_resolvesPaddingRules()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(10, 20), 3};
    const QRect area(0, 0, 400, 600);
    const QList<qint32> taken = {0, 1, 3};

    // 块内：第 1 行（y=180）第 2 列（x=220）→ 槽位 3 + 2 = 5
    QCOMPARE(dropSlotFor(grid, area, QPoint(220, 180), taken), 5);
    // 块左侧留白：排到最前
    QCOMPARE(dropSlotFor(grid, area, QPoint(5, 100), taken), 0);
    // 块右侧留白（第 0 行）：该行已占 0、1 → 落点 2
    QCOMPARE(dropSlotFor(grid, area, QPoint(320, 100), taken), 2);
}
void LaunchPadGridTest::dropSlotFor_cancelsOutside()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(10, 20), 3};
    const QRect area(0, 0, 400, 300);
    const QList<qint32> taken = {0};

    // 放置区域之外
    QCOMPARE(dropSlotFor(grid, area, QPoint(-5, 100), taken), -1);
    // 放置区域下边界之外（区域高 300 → bottom 为 299）
    QCOMPARE(dropSlotFor(grid, area, QPoint(120, 300), taken), -1);
    // 网格起始行之上（origin.y 之上）
    QCOMPARE(dropSlotFor(grid, area, QPoint(120, 5), taken), -1);
    // 几何非法
    QCOMPARE(dropSlotFor(LaunchPadGrid{QSize(0, 0), QPoint(), 3}, area, QPoint(120, 100), taken),
             -1);
}
void LaunchPadGridTest::insertionIndexFor_followsCursorCell()
{
    // 3 列、5 个条目紧排：光标在哪一格，就插到该格之前（占格条目连同其后条目整体后移）
    const LaunchPadGrid grid{QSize(100, 140), QPoint(10, 20), 3};
    const QList<qint32> taken = {0, 1, 2, 3, 4};

    QCOMPARE(insertionIndexFor(grid, QPoint(60, 90), taken), 0);    // 槽位 0
    QCOMPARE(insertionIndexFor(grid, QPoint(160, 90), taken), 1);   // 槽位 1
    QCOMPARE(insertionIndexFor(grid, QPoint(260, 90), taken), 2);   // 槽位 2
    QCOMPARE(insertionIndexFor(grid, QPoint(60, 230), taken), 3);   // 槽位 3（第 2 行首格）
    QCOMPARE(insertionIndexFor(grid, QPoint(160, 230), taken), 4);  // 槽位 4
    // 光标在最后一格（槽位 4）之后的空行：追加到末尾
    QCOMPARE(insertionIndexFor(grid, QPoint(160, 600), taken), 5);
}

void LaunchPadGridTest::insertionIndexFor_clampsPaddingAndOutside()
{
    const LaunchPadGrid grid{QSize(100, 140), QPoint(10, 20), 3};
    const QList<qint32> taken = {0, 1, 2, 3, 4};

    // 第 0 行右侧留白：本行最后一格之后（= 第 2 个条目之后）
    QCOMPARE(insertionIndexFor(grid, QPoint(320, 90), taken), 3);
    // 第 1 行右侧留白：不跳回上面的行，直接排到末尾
    QCOMPARE(insertionIndexFor(grid, QPoint(320, 230), taken), 5);
    // 第 1 行左侧留白：本行第一个条目之前
    QCOMPARE(insertionIndexFor(grid, QPoint(5, 230), taken), 3);
    // 网格起始行之上：归到第 0 行同一列
    QCOMPARE(insertionIndexFor(grid, QPoint(160, 5), taken), 1);
    // 最后一行之下：追加到末尾
    QCOMPARE(insertionIndexFor(grid, QPoint(160, 700), taken), 5);
}

void LaunchPadGridTest::insertionIndexFor_handlesGapsAndEmpty()
{
    // 空洞：槽位 0、1、4（第 2 行第 2 列）→ 光标落在空洞上时插到「它之后第一个条目」之前
    const LaunchPadGrid grid{QSize(100, 100), QPoint(0, 0), 3};
    const QList<qint32> taken = {0, 1, 4};
    QCOMPARE(insertionIndexFor(grid, QPoint(250, 50), taken), 2);   // 空洞（槽位 2）
    QCOMPARE(insertionIndexFor(grid, QPoint(50, 150), taken), 2);   // 第 2 行首格（槽位 3）
    QCOMPARE(insertionIndexFor(grid, QPoint(150, 150), taken), 2);  // 槽位 4 的格子：插到它之前

    // 空网格：唯一插入位是第 0 个
    QCOMPARE(insertionIndexFor(grid, QPoint(50, 50), QList<qint32>()), 0);
    // 几何非法：不崩，退到最前
    QCOMPARE(insertionIndexFor(LaunchPadGrid{QSize(0, 0), QPoint(), 3}, QPoint(10, 10), taken), 0);
}

void LaunchPadGridTest::insertionIndexFor_keepsItemIndexAligned()
{
    // 紧排 6 个条目（2 行 × 3 列）：光标落在第 k 个条目的格子上，插入下标必须是 k
    // （窗口侧按槽位升序构造 takenSlots，这里同时覆盖「升序、非负」这条前置条件）
    const LaunchPadGrid grid{QSize(120, 100), QPoint(40, 30), 3};
    QList<qint32> takenSlots;
    for (qint32 slot = 0; slot < 6; ++slot)
    {
        takenSlots.append(slot);
    }
    for (qint32 slot = 0; slot < 6; ++slot)
    {
        QCOMPARE(insertionIndexFor(grid, cellRectForSlot(grid, slot).center(), takenSlots), slot);
    }

    // 首格之前的左侧留白：插到最前
    QCOMPARE(insertionIndexFor(grid, QPoint(grid.origin.x() - 5, grid.origin.y() + 20), takenSlots),
             0);
    // 首行之上仍保留列号：第 0 行第 2 列上方 → 第 2 个条目之前（不是一律 0）
    QCOMPARE(
        insertionIndexFor(
            grid, QPoint(grid.origin.x() + 2 * grid.cellSize.width() + 10, grid.origin.y() - 20),
            takenSlots),
        2);
    // 最后一行之下：追加到末尾
    QCOMPARE(
        insertionIndexFor(
            grid, QPoint(grid.origin.x() + 10, grid.origin.y() + 2 * grid.cellSize.height() + 5),
            takenSlots),
        static_cast<qint32>(takenSlots.size()));
}

QTEST_MAIN(LaunchPadGridTest)

#include "tst_launchpadgrid.moc"
