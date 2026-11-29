/**
 * @file   tst_docklayout.cpp
 * @brief  DockLayout 单元测试：内容尺寸、图标位置、命中测试与几何辅助函数。
 *
 * @details
 * 布局是纯数学，不依赖窗口，可在无桌面环境运行。
 * 测试固定使用默认 Metrics（48 图标 / 12 间距 / 16 水平内边距 / 12 垂直内边距 /
 * 1.6 放大倍率）：条厚 101 = 48 × 1.6 + 2 × 12，图标在条内居中于 y = 26；
 * 主轴**不再**为放大预留，3 个图标总长 2 × 16 + 3 × 48 + 2 × 12 = 200。
 * 悬停放大的逐帧几何由 magnifiedItemRect（缩放 + 平移）与 indexAtMagnified（变换后命中）
 * 覆盖：断言主轴中心随位移移动、两轴按倍率缩放、交叉轴中心不变、分隔符不缩放，
 * 以及「放大后视觉矩形伸进邻居静止矩形时仍判给放大项」。
 * 放大、运行点与 tooltip 锚点按底、顶、左、右四条停靠边分别做表驱动断言。
 * 预览保活带（previewKeepAliveZone）按预览条在上 / 下 / 左 / 右四种相对位置断言
 * 「覆盖图标、间隙与预览条近边」与「不随预览条变宽而铺满整排」；
 * 预览条摆放（previewPanelRect）按四条停靠边断言「放在 dock 外侧、不压图标、居中」
 * 与「越界夹取 / 空输入退化」。
 * 预览条的悬停放大（逐槽倍率、槽矩形、整条窗口增长）改由统一内核
 * computeMagnifyLayout 负责，用例见 tst_magnifylayout 与 tst_thumbnailview。
 */
#include <QtTest/QtTest>

#include "dock/DockLayout.hpp"

/**
 * @brief DockLayout 测试夹具。
 */
class DockLayoutTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 拖动重排的新下标规则：区间内前移/后移一格，区间外不动。
     */
    void dragMovedIndex_shiftsOnlyTheMovedRange();

    /**
     * @brief 让位位移按重排后的版面求差：图标与分隔符宽度不同也不会错位。
     */
    void dragReorderMainOffsets_matchesShiftedLayout();

    /**
     * @brief 三个图标的内容宽度应为 2×16 + 3×48 + 2×12 = 200，高度按 1.6 倍放大预留为 101。
     */
    void contentSize_usesPaddingSpacingAndIconSize();

    /**
     * @brief 条厚随放大倍率增大；倍率 1.0 时与旧公式（图标边长 + 2×内边距）一致。
     */
    void contentHeight_reservesRoomForMagnify();

    /**
     * @brief 主轴长度只含内边距，与放大倍率无关（窗口按增长逐帧变长，不能再双倍预留）。
     */
    void contentWidth_hasNoMainAxisMagnifyPad();

    /**
     * @brief 图标应自左向右等距排列，并在条内居中（上下留白对称，误差不超过 1px）。
     */
    void iconRect_placesIconsLeftToRight();

    /**
     * @brief 图标在交叉轴居中：上下留白对称，且图标中心始终停在条的中心。
     */
    void iconRect_centersOnCrossAxis();

    /**
     * @brief 命中测试应返回光标所在的图标下标。
     */
    void indexAt_returnsIndexForIconArea();
    void insertionIndexAt_countsIconsBeforeCursor();
    void insertionIndexAt_clampsToEndsAndHandlesVertical();

    /**
     * @brief 落在图标之间的间距上不应命中。
     */
    void indexAt_returnsMinusOneInGap();

    /**
     * @brief 落在内边距、为放大预留的留白或窗口外不应命中。
     */
    void indexAt_returnsMinusOneOutsideContent();

    /**
     * @brief 图标放大带（verticalPadding … 条厚 - verticalPadding）内的点要能命中，
     *        否则光标停在放大图标的上/下沿时悬停、点击、右键与拖放全部失效。
     */
    void indexAt_hitsMagnifyBand();

    /**
     * @brief 越界下标应返回空矩形。
     */
    void iconRect_returnsEmptyForOutOfRange();

    /**
     * @brief 分隔符只占 Metrics::dividerWidth 那么宽，整体长度相应变短。
     */
    void dividers_areNarrowerThanIcons();

    /**
     * @brief 命中测试能命中窄分隔符，且相邻图标的偏移跟着前移。
     */
    void dividers_shiftFollowingIconsAndStayHittable();

    /**
     * @brief 竖直方向、边界下标与多个分隔符都要按同一套窄宽度算。
     */
    void dividers_handleVerticalAndBoundaries();

    /**
     * @brief 变换后的条目矩形：主轴中心随位移移动、两轴按倍率缩放、交叉轴中心不变。
     */
    void magnifiedItemRect_scalesAndMovesMainAxis_data();
    void magnifiedItemRect_scalesAndMovesMainAxis();

    /**
     * @brief 倍率 1、位移 0 时与静止矩形逐像素一致；分隔符只平移不缩放。
     */
    void magnifiedItemRect_identityAndDivider();

    /**
     * @brief 空矩形、非正或非有限倍率返回空矩形，NaN 位移按 0 处理。
     */
    void magnifiedItemRect_handlesInvalidInput();

    /**
     * @brief 变换后的命中：视觉中心变了的条目仍能命中，放大矩形伸进邻居静止矩形时判给放大项。
     */
    void indexAtMagnified_usesTransformedRects();

    /**
     * @brief 间距里判给主轴中心最近的条目；两端内边距与交叉轴留白不命中。
     */
    void indexAtMagnified_gapPicksNearestAndPaddingMisses();

    /**
     * @brief 分隔符旁边的间距不兜底给分隔符：压在细线本身仍命中它，间距里给邻居图标。
     */
    void indexAtMagnified_dividerIsNotGapFallback();

    /**
     * @brief 竖直停靠同样按变换后的主轴（y）判定。
     */
    void indexAtMagnified_handlesVerticalDock();

    /**
     * @brief 正常屏幕上 dock 条应水平居中并贴住可用区底边。
     */
    void centeredBarRect_centersAndSticksToBottom();

    /**
     * @brief 窄屏时应压缩宽度并保留左右留白。
     */
    void centeredBarRect_clampsOnNarrowScreen();

    /**
     * @brief 副屏坐标应基于该屏可用区原点计算。
     */
    void centeredBarRect_usesScreenOrigin();

    /**
     * @brief 极窄屏幕下宽度至少保留 1px，不能退化成不可见窗口。
     */
    void centeredBarRect_keepsMinimalWidthOnTinyScreen();

    /**
     * @brief 拖拽落点应吸附到水平距离最近的图标。
     */
    void nearestIndex_snapsToClosestIcon();

    /**
     * @brief 超出两端时夹到首尾，空列表返回 -1。
     */
    void nearestIndex_clampsAndHandlesEmpty();

    /**
     * @brief 主轴分量：水平 dock 取 x，竖直 dock 取 y。
     */
    void mainAxis_picksComponentByOrientation_data();
    void mainAxis_picksComponentByOrientation();

    /**
     * @brief 放大后的图标与未放大的图标同心（未放大时四条边都一样）。
     */
    void scaledIconRect_atOriginalSize_matchesIconRect_data();
    void scaledIconRect_atOriginalSize_matchesIconRect();

    /**
     * @brief 放大后的图标在条内居中，主轴与交叉轴都以未放大的图标为中心。
     */
    void scaledIconRect_centersOnBothAxes_data();
    void scaledIconRect_centersOnBothAxes();

    /**
     * @brief 放大到配置上限时不顶穿 dock 条，四周仍留出 verticalPadding。
     */
    void scaledIconRect_staysInsideBarAtMaxSize();

    /**
     * @brief 下标越界、尺寸非正返回空结果；非法 edge 组合值按底边兜底。
     */
    void scaledIconRect_handlesInvalidInput();

    /**
     * @brief 运行点落在交叉轴的屏幕外侧，主轴居中，中心距图标外缘 offset。
     */
    void runDotRect_sitsOnScreenOuterSide_data();
    void runDotRect_sitsOnScreenOuterSide();

    /**
     * @brief 运行点必须以放大后的图标为基准：任意倍率下都不得与放大图标相交。
     */
    void runDotRect_clearsMagnifiedIcon_data();
    void runDotRect_clearsMagnifiedIcon();

    /**
     * @brief 预热档位：档位少时逐像素，跨度大时等步长抽样且必含首末档。
     */
    void warmIconSizes_coversRangeInBoundedSteps();

    /**
     * @brief tooltip 锚点落在整条 dock 条的屏幕内侧之外，主轴对齐图标中心。
     */
    void toolTipAnchor_sitsOutsideBar_data();
    void toolTipAnchor_sitsOutsideBar();

    /**
     * @brief 右边停靠时锚点要额外左移提示框宽度，其他方向不受影响。
     */
    void toolTipAnchor_rightEdgeShiftsByTipWidth();

    /**
     * @brief 预览锚点：主轴取图标跨度，交叉轴覆盖整条 dock 条厚度。
     */
    void previewAnchorRect_spansBarThickness_data();
    void previewAnchorRect_spansBarThickness();

    /**
     * @brief 保活带要覆盖触发图标、图标与预览条之间的间隙，以及预览条近边那一条。
     */
    void previewKeepAliveZone_coversIconGapAndPreview_data();
    void previewKeepAliveZone_coversIconGapAndPreview();

    /**
     * @brief 预览条远宽于图标时，保活带不能横向铺满整排 dock。
     */
    void previewKeepAliveZone_staysNarrowForWidePreview();

    /**
     * @brief 两轴都相交 / 都分离时退回外接矩形，空矩形不产生异常大区域。
     */
    void previewKeepAliveZone_handlesOverlapDiagonalAndEmpty();

    /**
     * @brief 预览条按停靠边放到 dock 外侧（底边上 / 顶边下 / 左边右 / 右边左），不压图标。
     */
    void previewPanelRect_placesOutsideDockByEdge_data();
    void previewPanelRect_placesOutsideDockByEdge();

    /**
     * @brief 预览条越出屏幕可用区时被夹回来；比可用区还大时贴左上角；空输入返回空矩形。
     */
    void previewPanelRect_clampsIntoScreenArea();
};

void DockLayoutTest::contentSize_usesPaddingSpacingAndIconSize()
{
    const my_dock::dock::DockLayout layout;
    // 主轴两端只有 16 内边距：放大不再占静止布局的留白
    QCOMPARE(layout.contentWidth(3), 2 * 16 + 3 * 48 + 2 * 12);
    QCOMPARE(layout.contentWidth(0), 2 * 16);
    // 48 × 1.6 = 76.8 → 77，再加两倍 12 的交叉轴内边距
    QCOMPARE(layout.contentHeight(), 101);
    QCOMPARE(layout.iconSize(), 48);
}

void DockLayoutTest::contentHeight_reservesRoomForMagnify()
{
    my_dock::dock::DockLayout::Metrics metrics;
    metrics.iconSize = 48;
    metrics.verticalPadding = 12;

    // 1.0 倍：与旧公式（图标边长 + 2×内边距）完全一致，向后兼容
    metrics.magnifyScale = 1.0;
    const my_dock::dock::DockLayout flat(metrics);
    QCOMPARE(flat.contentHeight(), 48 + 2 * 12);

    // 倍率越大条越厚：1.6 → 77 + 24，2.0 → 96 + 24
    metrics.magnifyScale = 1.6;
    const my_dock::dock::DockLayout zoom(metrics);
    QCOMPARE(zoom.contentHeight(), qRound(48.0 * 1.6) + 24);

    metrics.magnifyScale = my_dock::dock::DockLayout::kMaxMagnifyScale;
    const my_dock::dock::DockLayout max(metrics);
    QCOMPARE(max.contentHeight(), 96 + 24);
    QVERIFY2(zoom.contentHeight() < max.contentHeight(),
             "contentHeight must grow with magnifyScale");

    // 设置写错（越界）时夹回硬上限，条不会无限变厚；低于 1.0 视作不放大
    metrics.magnifyScale = 5.0;
    const my_dock::dock::DockLayout tooBig(metrics);
    QCOMPARE(tooBig.contentHeight(), 96 + 24);
    metrics.magnifyScale = 0.5;
    const my_dock::dock::DockLayout tooSmall(metrics);
    QCOMPARE(tooSmall.contentHeight(), 48 + 24);
}

void DockLayoutTest::contentWidth_hasNoMainAxisMagnifyPad()
{
    my_dock::dock::DockLayout::Metrics metrics;
    metrics.iconSize = 48;
    metrics.spacing = 12;
    metrics.horizontalPadding = 16;
    metrics.verticalPadding = 12;

    // 主轴长度只由内边距、条目宽度与间距决定：放大倍率再怎么变都不加留白，
    // 否则「窗口按增长逐帧变长」会与静止预留叠成双倍空白
    for (const qreal scale : {1.0, 1.6, my_dock::dock::DockLayout::kMaxMagnifyScale})
    {
        metrics.magnifyScale = scale;
        const my_dock::dock::DockLayout layout(metrics);
        QCOMPARE(layout.contentWidth(3), 2 * 16 + 3 * 48 + 2 * 12);
        QCOMPARE(layout.contentWidth(0), 2 * 16);
        // 首图标从内边距处开始，不再向后偏移一段「放大预留」
        QCOMPARE(layout.iconRect(0, 3).x(), 16);
    }

    // 竖直停靠同理：主轴长度在高度上，交叉轴厚度仍按倍率预留
    metrics.magnifyScale = 1.6;
    my_dock::dock::DockLayout vertical(metrics);
    vertical.setOrientation(Qt::Vertical);
    QCOMPARE(vertical.contentWidth(3), 200);
    QCOMPARE(vertical.contentSize(3), QSize(vertical.contentHeight(), 200));
}

void DockLayoutTest::iconRect_placesIconsLeftToRight()
{
    const my_dock::dock::DockLayout layout;
    // 主轴起点 = 16 内边距（不再为放大预留）；101 厚的条里 48 的图标居中于 y = 26
    QCOMPARE(layout.iconRect(0, 3), QRect(16, 26, 48, 48));
    QCOMPARE(layout.iconRect(1, 3), QRect(76, 26, 48, 48));
    QCOMPARE(layout.iconRect(2, 3), QRect(136, 26, 48, 48));
}

void DockLayoutTest::iconRect_centersOnCrossAxis()
{
    my_dock::dock::DockLayout::Metrics metrics;
    metrics.iconSize = 48;
    metrics.verticalPadding = 12;

    // 偶数厚度时上下留白严格相等；奇数厚度允许 1px 取整误差
    for (const qreal scale : {1.0, 1.6, 2.0})
    {
        metrics.magnifyScale = scale;
        const my_dock::dock::DockLayout layout(metrics);
        const QRect rect = layout.iconRect(1, 3);
        const qint32 topGap = rect.top();
        const qint32 bottomGap = layout.contentHeight() - (rect.top() + rect.height());
        QVERIFY2(qAbs(topGap - bottomGap) <= 1,
                 qPrintable(QStringLiteral("scale %1: gaps %2/%3 are not symmetric")
                                .arg(scale)
                                .arg(topGap)
                                .arg(bottomGap)));
    }

    // 图标始终停在条的中心：条变厚时图标跟着条心一起移动
    metrics.magnifyScale = 1.0;
    const my_dock::dock::DockLayout flat(metrics);
    metrics.magnifyScale = 2.0;
    const my_dock::dock::DockLayout max(metrics);
    for (const my_dock::dock::DockLayout* layout : {&flat, &max})
    {
        const QRect rect = layout->iconRect(1, 3);
        const qint32 iconCenter = rect.top() + rect.height() / 2;
        const qint32 barCenter = layout->contentHeight() / 2;
        QVERIFY2(qAbs(iconCenter - barCenter) <= 1, "icon must stay centred inside the dock bar");
    }
}

void DockLayoutTest::indexAt_returnsIndexForIconArea()
{
    const my_dock::dock::DockLayout layout;
    // 三个图标的主轴区间：x ∈ [16,64) / [76,124) / [136,184)
    QCOMPARE(layout.indexAt(QPoint(40, 30), 3), qsizetype(0));
    QCOMPARE(layout.indexAt(QPoint(100, 50), 3), qsizetype(1));
    QCOMPARE(layout.indexAt(QPoint(160, 75), 3), qsizetype(2));
    QCOMPARE(layout.indexAt(QPoint(40, 26), 3), qsizetype(0));

    // 竖直停靠：交叉轴换成 x，主轴换成 y
    my_dock::dock::DockLayout vertical;
    vertical.setOrientation(Qt::Vertical);
    QCOMPARE(vertical.indexAt(QPoint(40, 100), 3), qsizetype(1));
    QCOMPARE(vertical.indexAt(QPoint(10, 100), 3), qsizetype(-1));
}

void DockLayoutTest::insertionIndexAt_countsIconsBeforeCursor()
{
    const my_dock::dock::DockLayout layout;
    // 三个图标的主轴区间：x ∈ [16,64) / [76,124) / [136,184)，
    // 中心取 QRect::center()（整数除法）分别是 39 / 99 / 159
    QCOMPARE(layout.insertionIndexAt(QPoint(0, 30), 3), qsizetype(0));
    QCOMPARE(layout.insertionIndexAt(QPoint(40, 30), 3), qsizetype(1));
    QCOMPARE(layout.insertionIndexAt(QPoint(100, 30), 3), qsizetype(2));
    QCOMPARE(layout.insertionIndexAt(QPoint(160, 30), 3), qsizetype(3));
    // 越过全部图标 → 追加到末尾
    QCOMPARE(layout.insertionIndexAt(QPoint(400, 30), 3), qsizetype(3));
}

void DockLayoutTest::insertionIndexAt_clampsToEndsAndHandlesVertical()
{
    my_dock::dock::DockLayout layout;
    // 没有条目时插入位只有 0
    QCOMPARE(layout.insertionIndexAt(QPoint(100, 30), 0), qsizetype(0));

    // 竖直停靠：主轴换成 y，结论与水平一致
    my_dock::dock::DockLayout vertical;
    vertical.setOrientation(Qt::Vertical);
    QCOMPARE(vertical.insertionIndexAt(QPoint(40, 30), 3), qsizetype(0));
    QCOMPARE(vertical.insertionIndexAt(QPoint(40, 400), 3), qsizetype(3));
}

void DockLayoutTest::indexAt_returnsMinusOneInGap()
{
    const my_dock::dock::DockLayout layout;
    // 第一个图标占据 x ∈ [16, 64)，间距为 [64, 76)
    QCOMPARE(layout.indexAt(QPoint(70, 30), 3), qsizetype(-1));
}

void DockLayoutTest::indexAt_returnsMinusOneOutsideContent()
{
    const my_dock::dock::DockLayout layout;
    // 放大带之外（条两端的内边距）不属于任何条目
    QCOMPARE(layout.indexAt(QPoint(40, 4), 3), qsizetype(-1));
    QCOMPARE(layout.indexAt(QPoint(40, 11), 3), qsizetype(-1));
    QCOMPARE(layout.indexAt(QPoint(40, 89), 3), qsizetype(-1));
    QCOMPARE(layout.indexAt(QPoint(40, 96), 3), qsizetype(-1));
    // 主轴落在第一个图标之前或整条之外
    QCOMPARE(layout.indexAt(QPoint(4, 30), 3), qsizetype(-1));
    QCOMPARE(layout.indexAt(QPoint(400, 30), 3), qsizetype(-1));
}

void DockLayoutTest::indexAt_hitsMagnifyBand()
{
    const my_dock::dock::DockLayout layout;
    // 默认条厚 101、内边距 12：放大带为 y ∈ [12, 89)，放大后的图标正好铺满这一段
    QCOMPARE(layout.indexAt(QPoint(40, 12), 3), qsizetype(0));
    QCOMPARE(layout.indexAt(QPoint(40, 88), 3), qsizetype(0));
    // 放大带内的其余位置仍按主轴归属条目
    QCOMPARE(layout.indexAt(QPoint(100, 15), 3), qsizetype(1));
    QCOMPARE(layout.indexAt(QPoint(160, 85), 3), qsizetype(2));

    // 竖直停靠同理：放大带在 x ∈ [12, 89)
    my_dock::dock::DockLayout vertical;
    vertical.setOrientation(Qt::Vertical);
    QCOMPARE(vertical.indexAt(QPoint(12, 100), 3), qsizetype(1));
    QCOMPARE(vertical.indexAt(QPoint(88, 100), 3), qsizetype(1));
    QCOMPARE(vertical.indexAt(QPoint(11, 100), 3), qsizetype(-1));
    QCOMPARE(vertical.indexAt(QPoint(89, 100), 3), qsizetype(-1));
}

void DockLayoutTest::dividers_areNarrowerThanIcons()
{
    // 默认：3 个图标 = 2*16 + 3*48 + 2*12 = 200
    my_dock::dock::DockLayout layout;
    QCOMPARE(layout.contentWidth(3), 200);

    // 中间那个是分隔符：宽度从 48 变成默认的 10
    layout.setDividerIndexes({1});
    QCOMPARE(layout.contentWidth(3), 200 - 48 + 10);
    QCOMPARE(layout.iconRect(1, 3).width(), 10);
    QCOMPARE(layout.iconRect(0, 3).width(), 48);
    QCOMPARE(layout.iconRect(2, 3).width(), 48);

    // 交叉轴中心一致：分隔符只是更窄，不是更矮
    QCOMPARE(layout.iconRect(0, 3).height(), layout.iconRect(1, 3).height());
}

void DockLayoutTest::dividers_shiftFollowingIconsAndStayHittable()
{
    my_dock::dock::DockLayout layout;
    layout.setDividerIndexes({1});

    const QRect first = layout.iconRect(0, 3);
    const QRect divider = layout.iconRect(1, 3);
    const QRect last = layout.iconRect(2, 3);

    // 分隔符紧跟在第一个图标之后（只隔一个间距），第三个图标整体前移
    QCOMPARE(divider.x(), first.x() + first.width() + 12);
    QCOMPARE(last.x(), divider.x() + divider.width() + 12);

    // 命中测试：分隔符中间点返回 1，间距里返回 -1
    const QPoint dividerCenter(divider.x() + divider.width() / 2, divider.y() + 10);
    QCOMPARE(layout.indexAt(dividerCenter, 3), static_cast<qsizetype>(1));
    QCOMPARE(layout.indexAt(QPoint(divider.x() - 2, divider.y() + 10), 3),
             static_cast<qsizetype>(-1));
}

void DockLayoutTest::dividers_handleVerticalAndBoundaries()
{
    my_dock::dock::DockLayout layout;
    layout.setOrientation(Qt::Vertical);

    // 竖直方向：分隔符在交叉轴（宽度）上是图标边长，在主轴（高度）上才变窄
    layout.setDividerIndexes({0});
    const QRect first = layout.iconRect(0, 2);
    QCOMPARE(first.width(), 48);
    QCOMPARE(first.height(), 10);

    // 首尾都是分隔符：总长 = 2*16 + 10 + 10 + 12
    layout.setDividerIndexes({0, 1});
    QCOMPARE(layout.contentWidth(2), 2 * 16 + 10 + 10 + 12);

    // 只有 1 个条目且是分隔符时没有间距项
    layout.setDividerIndexes({0});
    QCOMPARE(layout.contentWidth(1), 2 * 16 + 10);

    // 空集合：一个图标占整格
    layout.setDividerIndexes({});
    QCOMPARE(layout.contentWidth(1), 2 * 16 + 48);
}

void DockLayoutTest::iconRect_returnsEmptyForOutOfRange()
{
    const my_dock::dock::DockLayout layout;
    QVERIFY(layout.iconRect(-1, 3).isEmpty());
    QVERIFY(layout.iconRect(3, 3).isEmpty());
}

void DockLayoutTest::magnifiedItemRect_scalesAndMovesMainAxis_data()
{
    QTest::addColumn<int>("orientation");
    QTest::addColumn<QRect>("expected");

    // 默认布局第 2 个图标是 (76,26,48,48)；倍率 1.5、主轴位移 +10：
    // 主轴中心 76+24+10 = 110，尺寸 72；交叉轴中心保持 50
    QTest::newRow("horizontal") << static_cast<int>(Qt::Horizontal) << QRect(74, 14, 72, 72);
    QTest::newRow("vertical") << static_cast<int>(Qt::Vertical) << QRect(14, 74, 72, 72);
}

void DockLayoutTest::magnifiedItemRect_scalesAndMovesMainAxis()
{
    QFETCH(int, orientation);
    QFETCH(QRect, expected);

    my_dock::dock::DockLayout layout;
    layout.setOrientation(static_cast<Qt::Orientation>(orientation));
    const QRect rest = layout.iconRect(1, 3);
    const QRect scaled = my_dock::dock::magnifiedItemRect(
        rest, 1.5, 10.0, static_cast<Qt::Orientation>(orientation));
    QCOMPARE(scaled, expected);
    QCOMPARE(scaled.size(), QSize(72, 72));

    // 交叉轴中心不变：图标始终在条厚内居中，放大只会让它上下对称生长
    const bool horizontal = orientation == static_cast<int>(Qt::Horizontal);
    const qint32 restCrossCenter =
        horizontal ? rest.top() + rest.height() / 2 : rest.left() + rest.width() / 2;
    const qint32 scaledCrossCenter =
        horizontal ? scaled.top() + scaled.height() / 2 : scaled.left() + scaled.width() / 2;
    QCOMPARE(scaledCrossCenter, restCrossCenter);

    // 主轴中心严格等于「静止中心 + 位移」（允许取整带来的 1px 误差）
    const qreal restMainCenter =
        horizontal ? static_cast<qreal>(rest.x()) + static_cast<qreal>(rest.width()) / 2.0
                   : static_cast<qreal>(rest.y()) + static_cast<qreal>(rest.height()) / 2.0;
    const qreal scaledMainCenter =
        horizontal ? static_cast<qreal>(scaled.x()) + static_cast<qreal>(scaled.width()) / 2.0
                   : static_cast<qreal>(scaled.y()) + static_cast<qreal>(scaled.height()) / 2.0;
    QVERIFY2(qAbs(scaledMainCenter - (restMainCenter + 10.0)) <= 1.0,
             "main-axis centre must move exactly by the offset");
}

void DockLayoutTest::magnifiedItemRect_identityAndDivider()
{
    const my_dock::dock::DockLayout layout;
    // 倍率 1、位移 0 是恒等变换：不放大时绘制与命中必须与静止矩形逐像素一致
    for (const qsizetype index : {qsizetype{0}, qsizetype{2}})
    {
        const QRect rest = layout.iconRect(index, 3);
        QCOMPARE(my_dock::dock::magnifiedItemRect(rest, 1.0, 0.0, Qt::Horizontal), rest);
        QCOMPARE(my_dock::dock::magnifiedItemRect(rest, 1.0, 0.0, Qt::Vertical), rest);
    }

    // 分隔符倍率恒为 1：只跟着邻居平移，宽度不会被拉粗
    my_dock::dock::DockLayout withDivider;
    withDivider.setDividerIndexes({1});
    const QRect divider = withDivider.iconRect(1, 3);
    const QRect moved = my_dock::dock::magnifiedItemRect(divider, 1.0, 5.0, Qt::Horizontal);
    QCOMPARE(moved.width(), divider.width());
    QCOMPARE(moved.height(), divider.height());
    QCOMPARE(moved.x(), divider.x() + 5);
    QCOMPARE(moved.y(), divider.y());
}

void DockLayoutTest::magnifiedItemRect_handlesInvalidInput()
{
    const QRect rest(16, 26, 48, 48);
    // 空矩形没有可缩放的中心
    QVERIFY(my_dock::dock::magnifiedItemRect(QRect(), 1.5, 0.0, Qt::Horizontal).isEmpty());
    // 非正 / 非有限倍率一律返回空矩形：负尺寸漏进绘制会画出空图，漏进命中会瞎判
    QVERIFY(my_dock::dock::magnifiedItemRect(rest, 0.0, 0.0, Qt::Horizontal).isEmpty());
    QVERIFY(my_dock::dock::magnifiedItemRect(rest, -1.0, 0.0, Qt::Horizontal).isEmpty());
    QVERIFY(my_dock::dock::magnifiedItemRect(rest, std::numeric_limits<qreal>::quiet_NaN(), 0.0,
                                             Qt::Horizontal)
                .isEmpty());
    // 契约是「只放大不缩小」：0..1 的权重误传进来时按 1 处理，不能把图标缩小
    QCOMPARE(my_dock::dock::magnifiedItemRect(rest, 0.5, 0.0, Qt::Horizontal), rest);
    QCOMPARE(my_dock::dock::magnifiedItemRect(rest, 0.99, 0.0, Qt::Vertical), rest);
    // NaN 位移按 0 处理：动画中间帧出现 NaN 时宁可这一帧不位移，也不能把图标甩飞
    QCOMPARE(my_dock::dock::magnifiedItemRect(rest, 1.0, std::numeric_limits<qreal>::quiet_NaN(),
                                              Qt::Horizontal),
             rest);
}

void DockLayoutTest::indexAtMagnified_usesTransformedRects()
{
    const my_dock::dock::DockLayout layout;
    // 悬停中间那个：中间 1.6、两侧 1.2，整条向起点侧增长 6px（窗口左移同样的量）
    const QList<qreal> scales{1.2, 1.6, 1.2};
    const QList<qreal> offsets{-6.0, 0.0, 6.0};
    const qint32 shift = 6;

    // 每个条目的视觉中心都能命中自己
    for (qsizetype index = 0; index < 3; ++index)
    {
        const QRect rest = layout.iconRect(index, 3).translated(shift, 0);
        const QRect visual = my_dock::dock::magnifiedItemRect(rest, scales.at(index),
                                                              offsets.at(index), Qt::Horizontal);
        QCOMPARE(layout.indexAtMagnified(visual.center(), 3, scales, offsets, shift), index);
    }

    // 关键回归：放大项视觉矩形的右沿伸进了下一个条目的**静止**矩形。
    // 静止命中会把这里判给邻居，变换后必须仍判给放大项
    const QRect restHovered = layout.iconRect(1, 3).translated(shift, 0);
    const QRect visualHovered =
        my_dock::dock::magnifiedItemRect(restHovered, 1.6, 0.0, Qt::Horizontal);
    const QPoint overlap(visualHovered.right() - 2, visualHovered.center().y());
    QVERIFY2(layout.iconRect(2, 3).contains(overlap),
             "test point must sit inside the neighbour's resting rect");
    QCOMPARE(layout.indexAt(overlap, 3), qsizetype(2));
    QCOMPARE(layout.indexAtMagnified(overlap, 3, scales, offsets, shift), qsizetype(1));

    // 位移为 0、倍率为 1 时视觉矩形就是静止矩形：逐项仍命中自己
    const QList<qreal> unitScales{1.0, 1.0, 1.0};
    const QList<qreal> noOffsets{0.0, 0.0, 0.0};
    for (qsizetype index = 0; index < 3; ++index)
    {
        const QRect rest = layout.iconRect(index, 3);
        QCOMPARE(layout.indexAtMagnified(rest.center(), 3, unitScales, noOffsets), index);
    }
    // 空条目表直接返回 -1
    QCOMPARE(layout.indexAtMagnified(QPoint(40, 50), 0, unitScales, noOffsets), qsizetype(-1));
}

void DockLayoutTest::indexAtMagnified_gapPicksNearestAndPaddingMisses()
{
    const my_dock::dock::DockLayout layout;
    const QList<qreal> scales{1.0, 1.0, 1.0};
    const QList<qreal> offsets{0.0, 0.0, 0.0};

    // 间距 [64, 76)：判给主轴中心最近的条目（左半给第 1 个、右半给第 2 个）。
    // 放大后间距仍然存在，但用户点的是看得见的图标，判成「空」会让悬停与点击一起失效
    QCOMPARE(layout.indexAtMagnified(QPoint(66, 50), 3, scales, offsets), qsizetype(0));
    QCOMPARE(layout.indexAtMagnified(QPoint(74, 50), 3, scales, offsets), qsizetype(1));

    // 整条两端之外（内边距区）不算命中：留白仍然不可点
    QCOMPARE(layout.indexAtMagnified(QPoint(4, 50), 3, scales, offsets), qsizetype(-1));
    QCOMPARE(layout.indexAtMagnified(QPoint(196, 50), 3, scales, offsets), qsizetype(-1));

    // 交叉轴留白（条厚方向的内边距）同样不命中
    QCOMPARE(layout.indexAtMagnified(QPoint(40, 4), 3, scales, offsets), qsizetype(-1));
    QCOMPARE(layout.indexAtMagnified(QPoint(40, 95), 3, scales, offsets), qsizetype(-1));
    QCOMPARE(layout.indexAtMagnified(QPoint(40, 50), 3, scales, offsets), qsizetype(0));
}

void DockLayoutTest::indexAtMagnified_dividerIsNotGapFallback()
{
    my_dock::dock::DockLayout layout;
    layout.setDividerIndexes({1});
    const QList<qreal> scales{1.0, 1.0, 1.0};
    const QList<qreal> offsets{0.0, 0.0, 0.0};

    // 布局（默认 metrics）：图标 [16,64)、分隔符 [76,86)、图标 [98,146)、中心 40 / 81 / 122
    const QRect divider = layout.iconRect(1, 3);
    QCOMPARE(divider.width(), 10);

    // 分隔符右侧的间距 [86, 98)：离分隔符中心只有几像素，离邻居图标中心 122 有三十多像素。
    // 兜底必须跳过分隔符，否则悬停间隙会弹出分隔符的 tooltip、按下直接变成拖分隔符
    const qsizetype rightGap = layout.indexAtMagnified(QPoint(90, 50), 3, scales, offsets);
    QVERIFY2(rightGap != qsizetype(1), "a gap next to the divider must not fall back to it");
    QCOMPARE(rightGap, qsizetype(2));

    // 分隔符左侧的间距 [64, 76)：最近的可放大条目是第 1 个图标
    QCOMPARE(layout.indexAtMagnified(QPoint(70, 50), 3, scales, offsets), qsizetype(0));

    // 直接压在分隔符细线本身仍然返回它（分隔符也要能按住拖动排序）
    const QPoint onDivider(divider.x() + divider.width() / 2, divider.y() + 10);
    QCOMPARE(layout.indexAtMagnified(onDivider, 3, scales, offsets), qsizetype(1));

    // 整条都是分隔符时没有可兜底的目标：间距里返回 -1，细线上仍命中
    my_dock::dock::DockLayout allDividers;
    allDividers.setDividerIndexes({0, 1});
    const QList<qreal> twoScales{1.0, 1.0};
    const QList<qreal> twoOffsets{0.0, 0.0};
    QCOMPARE(allDividers.indexAtMagnified(QPoint(30, 50), 2, twoScales, twoOffsets), qsizetype(-1));
    QCOMPARE(allDividers.indexAtMagnified(QPoint(21, 50), 2, twoScales, twoOffsets), qsizetype(0));
}

void DockLayoutTest::indexAtMagnified_handlesVerticalDock()
{
    my_dock::dock::DockLayout layout;
    layout.setOrientation(Qt::Vertical);
    // 竖直条：主轴是 y，条目区间 y ∈ [16,64) / [76,124)
    const QList<qreal> scales{1.0, 1.6};
    const QList<qreal> offsets{0.0, -8.0};

    // 放大项中心上移 8px：视觉矩形里、静止矩形外的点必须仍判给它
    const QRect rest = layout.iconRect(1, 2).translated(0, 4);
    const QRect visual = my_dock::dock::magnifiedItemRect(rest, 1.6, -8.0, Qt::Vertical);
    QCOMPARE(layout.indexAtMagnified(visual.center(), 2, scales, offsets, 4), qsizetype(1));

    // 交叉轴（x）落在外侧留白里不命中
    QCOMPARE(layout.indexAtMagnified(QPoint(4, visual.center().y()), 2, scales, offsets, 4),
             qsizetype(-1));
}

void DockLayoutTest::centeredBarRect_centersAndSticksToBottom()
{
    const QRect area(0, 0, 2560, 1392);
    const QRect rect =
        my_dock::dock::DockLayout::centeredBarRect(area, 320, 72, 32, Qt::BottomEdge);
    QCOMPARE(rect, QRect(1120, 1288, 320, 72));
}

void DockLayoutTest::centeredBarRect_clampsOnNarrowScreen()
{
    const QRect area(0, 0, 300, 800);
    const QRect rect =
        my_dock::dock::DockLayout::centeredBarRect(area, 320, 72, 32, Qt::BottomEdge);
    QCOMPARE(rect.width(), 236);
    QCOMPARE(rect.x(), 32);
    QCOMPARE(rect.y(), 800 - 72 - 32);
}

void DockLayoutTest::centeredBarRect_usesScreenOrigin()
{
    // 副屏放在主屏右侧，原点 x=2560
    const QRect area(2560, 0, 1920, 1080);
    const QRect rect =
        my_dock::dock::DockLayout::centeredBarRect(area, 320, 72, 32, Qt::BottomEdge);
    QCOMPARE(rect.x(), 2560 + (1920 - 320) / 2);
    QCOMPARE(rect.y(), 1080 - 72 - 32);
}

void DockLayoutTest::centeredBarRect_keepsMinimalWidthOnTinyScreen()
{
    const QRect area(0, 0, 50, 400);
    const QRect rect =
        my_dock::dock::DockLayout::centeredBarRect(area, 320, 72, 32, Qt::BottomEdge);
    QCOMPARE(rect.width(), 1);
    QVERIFY(!rect.isEmpty());
}

void DockLayoutTest::nearestIndex_snapsToClosestIcon()
{
    const my_dock::dock::DockLayout layout;
    // 三个图标中心在 x = 40 / 100 / 160，间距上的点也要吸附到最近图标
    QCOMPARE(layout.nearestIndex(0, 3), qsizetype(0));
    QCOMPARE(layout.nearestIndex(90, 3), qsizetype(1));
    QCOMPARE(layout.nearestIndex(160, 3), qsizetype(2));
}

void DockLayoutTest::nearestIndex_clampsAndHandlesEmpty()
{
    const my_dock::dock::DockLayout layout;
    QCOMPARE(layout.nearestIndex(-100, 3), qsizetype(0));
    QCOMPARE(layout.nearestIndex(999, 3), qsizetype(2));
    QCOMPARE(layout.nearestIndex(10, 0), qsizetype(-1));
}

namespace
{
/// 按停靠边构造布局：方向由 DockLayout::orientationFor 推导，与生产路径一致。
my_dock::dock::DockLayout layoutForEdge(Qt::Edge edge)
{
    my_dock::dock::DockLayout layout;
    layout.setOrientation(my_dock::dock::DockLayout::orientationFor(edge));
    return layout;
}
}  // namespace

void DockLayoutTest::mainAxis_picksComponentByOrientation_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<qint32>("expected");

    // 光标固定在 (37, 91)：水平 dock 取 x，竖直 dock 取 y
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge) << qint32(37);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge) << qint32(37);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge) << qint32(91);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge) << qint32(91);
}

void DockLayoutTest::mainAxis_picksComponentByOrientation()
{
    QFETCH(int, edge);
    QFETCH(qint32, expected);

    const my_dock::dock::DockLayout layout = layoutForEdge(static_cast<Qt::Edge>(edge));
    QCOMPARE(layout.mainAxis(QPoint(37, 91)), expected);
}

void DockLayoutTest::scaledIconRect_atOriginalSize_matchesIconRect_data()
{
    QTest::addColumn<int>("edge");

    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge);
}

void DockLayoutTest::scaledIconRect_atOriginalSize_matchesIconRect()
{
    QFETCH(int, edge);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const my_dock::dock::DockLayout layout = layoutForEdge(dockEdge);
    // 未放大时必须与 iconRect() 完全一致，否则 hover 高亮会在不放大时抖动
    QCOMPARE(layout.scaledIconRect(1, 3, layout.iconSize()), layout.iconRect(1, 3));
}

void DockLayoutTest::scaledIconRect_centersOnBothAxes_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<QRect>("expected");

    // 默认尺寸下第 2 个图标为水平 (76,26,48,48) / 竖直 (26,76,48,48)，
    // 放大到 60px 后两条轴都以图标中心为准：水平 (70,20) / 竖直 (20,70)
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge) << QRect(70, 20, 60, 60);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge) << QRect(70, 20, 60, 60);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge) << QRect(20, 70, 60, 60);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge) << QRect(20, 70, 60, 60);
}

void DockLayoutTest::scaledIconRect_centersOnBothAxes()
{
    QFETCH(int, edge);
    QFETCH(QRect, expected);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const my_dock::dock::DockLayout layout = layoutForEdge(dockEdge);
    const QRect iconRect = layout.iconRect(1, 3);
    const QRect scaled = layout.scaledIconRect(1, 3, 60);

    QCOMPARE(scaled, expected);
    QCOMPARE(scaled.size(), QSize(60, 60));
    // 与未放大的图标同心：两条轴都用「起点 + 半长」比较，
    // 避免 QRect::center() 对偶数边长向下取整带来的偏差
    QCOMPARE(scaled.left() + scaled.width() / 2, iconRect.left() + iconRect.width() / 2);
    QCOMPARE(scaled.top() + scaled.height() / 2, iconRect.top() + iconRect.height() / 2);
}

void DockLayoutTest::scaledIconRect_staysInsideBarAtMaxSize()
{
    my_dock::dock::DockLayout::Metrics metrics;
    metrics.iconSize = 48;
    metrics.verticalPadding = 12;
    metrics.magnifyScale = my_dock::dock::DockLayout::kMaxMagnifyScale;
    const my_dock::dock::DockLayout layout(metrics);
    const qint32 thickness = layout.contentHeight();
    const qint32 scaledSize = qRound(48.0 * metrics.magnifyScale);

    const QRect scaled = layout.scaledIconRect(1, 3, scaledSize);
    // 最大图标正好占满两条内边距之间的区域，四周仍各留一个 verticalPadding
    QCOMPARE(scaled.top(), metrics.verticalPadding);
    QCOMPARE(scaled.bottom(), thickness - metrics.verticalPadding - 1);
    QVERIFY2(scaled.top() >= metrics.verticalPadding,
             "max icon must not stick out of the reserved bar thickness");
    QVERIFY2(scaled.bottom() < thickness, "max icon must stay inside the dock bar");
}

void DockLayoutTest::scaledIconRect_handlesInvalidInput()
{
    const my_dock::dock::DockLayout layout;
    QVERIFY(layout.scaledIconRect(3, 3, 60).isEmpty());
    QVERIFY(layout.scaledIconRect(0, 3, 0).isEmpty());
    QVERIFY(layout.scaledIconRect(0, 3, -10).isEmpty());
    // 空图标矩形没有可参照的中心：运行点与 tooltip 锚点都必须返回空结果，
    // 否则锚点会基于 (-1,-1) 算出一个把提示框甩到窗口外的坐标
    QVERIFY(layout.runDotRect(QRect(), Qt::BottomEdge, 4, 6).isEmpty());
    QVERIFY(layout.toolTipAnchor(QRect(), Qt::BottomEdge).isNull());
    QVERIFY(layout.previewAnchorRect(3, 3).isEmpty());

    // Qt::Edge 是位标志枚举，非法组合值按底边兜底（与 orientationFor / AutoHide 一致）
    const Qt::Edge invalidEdge =
        static_cast<Qt::Edge>(static_cast<int>(Qt::TopEdge) | static_cast<int>(Qt::LeftEdge));
    QCOMPARE(layout.runDotRect(layout.iconRect(1, 3), invalidEdge, 4, 6),
             layout.runDotRect(layout.iconRect(1, 3), Qt::BottomEdge, 4, 6));
    QCOMPARE(layout.toolTipAnchor(layout.iconRect(1, 3), invalidEdge),
             layout.toolTipAnchor(layout.iconRect(1, 3), Qt::BottomEdge));
}

void DockLayoutTest::runDotRect_sitsOnScreenOuterSide_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<QRect>("expected");

    // 圆点直径 4、中心距图标外缘 6；基准是 60px 的放大矩形
    // （水平 (70,20,60,60)，QRect::center() = (99,49)；竖直 (20,70,60,60)，中心 (49,99)）
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge) << QRect(97, 83, 4, 4);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge) << QRect(97, 12, 4, 4);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge) << QRect(12, 97, 4, 4);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge) << QRect(83, 97, 4, 4);
}

void DockLayoutTest::runDotRect_sitsOnScreenOuterSide()
{
    QFETCH(int, edge);
    QFETCH(QRect, expected);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const my_dock::dock::DockLayout layout = layoutForEdge(dockEdge);
    // 生产路径传的是放大后的矩形（见 DockWindowPaint::drawItem）
    const QRect scaled = layout.scaledIconRect(1, 3, 60);
    const QRect dot = layout.runDotRect(scaled, dockEdge, 4, 6);
    QCOMPARE(dot, expected);

    // 圆点不得与图标矩形重叠，否则会盖住图标内容
    QVERIFY(!dot.intersects(scaled));
    // 圆点仍落在条内为放大预留的那段留白里
    const qint32 thickness = layout.contentHeight();
    const bool horizontal = layout.orientation() == Qt::Horizontal;
    const qint32 crossStart = horizontal ? dot.top() : dot.left();
    const qint32 crossEnd = horizontal ? dot.bottom() : dot.right();
    QVERIFY2(crossStart >= 0 && crossEnd < thickness, "run dot must stay inside the dock bar");
}

void DockLayoutTest::runDotRect_clearsMagnifiedIcon_data()
{
    QTest::addColumn<int>("edge");

    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge);
}

void DockLayoutTest::runDotRect_clearsMagnifiedIcon()
{
    QFETCH(int, edge);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    // 条厚按硬上限预留（120），这样 1.0 … 2.0 每一档的放大图标都在条内
    my_dock::dock::DockLayout::Metrics metrics;
    metrics.magnifyScale = my_dock::dock::DockLayout::kMaxMagnifyScale;
    my_dock::dock::DockLayout layout(metrics);
    layout.setOrientation(my_dock::dock::DockLayout::orientationFor(dockEdge));
    const qint32 barThickness = layout.contentHeight();

    // 从 1.0 到硬上限逐档检查：圆点以放大矩形为基准，任意倍率都不得压进图标
    for (const qreal scale : {1.0, 1.2, 1.6, my_dock::dock::DockLayout::kMaxMagnifyScale})
    {
        const qint32 scaledSize = qRound(static_cast<qreal>(layout.iconSize()) * scale);
        const QRect scaled = layout.scaledIconRect(1, 3, scaledSize);
        const QRect dot = layout.runDotRect(scaled, dockEdge, 4, 6);
        QVERIFY2(
            !dot.intersects(scaled),
            qPrintable(QStringLiteral("scale %1: run dot overlaps the magnified icon").arg(scale)));
        const bool horizontal = layout.orientation() == Qt::Horizontal;
        const qint32 crossStart = horizontal ? dot.top() : dot.left();
        const qint32 crossEnd = horizontal ? dot.bottom() : dot.right();
        QVERIFY2(crossStart >= 0 && crossEnd < barThickness,
                 "run dot must stay inside the dock bar");
    }
}

void DockLayoutTest::warmIconSizes_coversRangeInBoundedSteps()
{
    using my_dock::dock::warmIconSizes;

    // 档位够少（32 档以内）时逐像素预热：48..77 共 30 档
    const QList<qint32> dense = warmIconSizes(48, 77, 32);
    QCOMPARE(dense.size(), qsizetype(30));
    QCOMPARE(dense.first(), 48);
    QCOMPARE(dense.last(), 77);
    for (qsizetype index = 1; index < dense.size(); ++index)
    {
        QCOMPARE(dense.at(index) - dense.at(index - 1), 1);
    }

    // 跨度 96（96..192，逐像素要 97 档）：按 ceil(96 / 32) = 3 抽样，档位数不超过上限 + 1
    const QList<qint32> sampled = warmIconSizes(96, 192, 32);
    QVERIFY2(sampled.size() <= 33, "sampled warm sizes must stay bounded");
    QCOMPARE(sampled.first(), 96);
    QCOMPARE(sampled.last(), 192);
    QCOMPARE(sampled.size(), qsizetype(33));

    // 跨度不是步长整数倍时，最大值（悬停峰值）仍要被预热
    const QList<qint32> tail = warmIconSizes(96, 145, 32);
    QVERIFY2(tail.size() <= 33, "sampled warm sizes must stay bounded");
    QCOMPARE(tail.first(), 96);
    QCOMPARE(tail.last(), 145);

    // 所有档位都在区间内且严格递增
    for (const QList<qint32>& sizes : {dense, sampled, tail})
    {
        for (qsizetype index = 0; index < sizes.size(); ++index)
        {
            QVERIFY2(sizes.at(index) >= sizes.first() && sizes.at(index) <= sizes.last(),
                     "warm size out of range");
            if (index > 0)
            {
                QVERIFY2(sizes.at(index) > sizes.at(index - 1), "warm sizes must be increasing");
            }
        }
    }

    // 退化输入：单档只返回自身，非法范围与上限返回空列表
    QCOMPARE(warmIconSizes(48, 48, 32), QList<qint32>{48});
    QVERIFY(warmIconSizes(0, 77, 32).isEmpty());
    QVERIFY(warmIconSizes(77, 48, 32).isEmpty());
    QVERIFY(warmIconSizes(48, 77, 0).isEmpty());
}

void DockLayoutTest::toolTipAnchor_sitsOutsideBar_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<QPoint>("expected");

    // 默认条厚 101、间隙 kToolTipGap = 8：锚点落在条外，主轴对齐第 2 个图标的中心
    // （QRect::center() 用 (left + right) / 2 向下取整，48px 图形从 76 起 → 99）
    const qint32 gap = my_dock::dock::kToolTipGap;
    const qint32 thickness = 101;
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge) << QPoint(99, -gap);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge) << QPoint(99, thickness + gap);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge) << QPoint(thickness + gap, 99);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge) << QPoint(-gap, 99);
}

void DockLayoutTest::toolTipAnchor_sitsOutsideBar()
{
    QFETCH(int, edge);
    QFETCH(QPoint, expected);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const my_dock::dock::DockLayout layout = layoutForEdge(dockEdge);
    QCOMPARE(layout.toolTipAnchor(layout.iconRect(1, 3), dockEdge), expected);

    // 锚点必须落在格子之外：条按最大放大预留了厚度，锚在图标外缘会让提示框压住图标
    const qint32 thickness = layout.contentHeight();
    const QRect bar(0, 0, thickness, thickness);
    const QPoint anchor = layout.toolTipAnchor(layout.iconRect(1, 3), dockEdge);
    QVERIFY2(!bar.contains(anchor), "tooltip anchor must sit outside the dock bar");
}

void DockLayoutTest::toolTipAnchor_rightEdgeShiftsByTipWidth()
{
    const my_dock::dock::DockLayout right = layoutForEdge(Qt::RightEdge);
    const QRect iconRect = right.iconRect(1, 3);
    const QPoint plain = right.toolTipAnchor(iconRect, Qt::RightEdge);
    const QPoint shifted = right.toolTipAnchor(iconRect, Qt::RightEdge, 120);

    // 只水平左移，垂直位置不变
    QCOMPARE(shifted.y(), plain.y());
    QCOMPARE(shifted.x(), plain.x() - 120);
    // 提示框按估算宽度向右展开后，右边缘要停在 dock 条左侧，不能压住图标与光标
    QVERIFY(shifted.x() + 120 <= 0);
    // 负数或 0 的估算宽度按 0 处理，不影响原有行为
    QCOMPARE(right.toolTipAnchor(iconRect, Qt::RightEdge, -40), plain);

    // 其余三个方向忽略 tipWidth
    for (const Qt::Edge edge : {Qt::BottomEdge, Qt::TopEdge, Qt::LeftEdge})
    {
        const my_dock::dock::DockLayout layout = layoutForEdge(edge);
        const QRect rect = layout.iconRect(1, 3);
        QCOMPARE(layout.toolTipAnchor(rect, edge, 120), layout.toolTipAnchor(rect, edge));
    }
}

void DockLayoutTest::previewAnchorRect_spansBarThickness_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<QRect>("expected");

    // 水平条：主轴取第 2 个图标的跨度 x ∈ [76, 124)，交叉轴覆盖整条 101 的厚度；
    // 竖直条：主轴取 y ∈ [76, 124)，交叉轴覆盖整条厚度
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge) << QRect(76, 0, 48, 101);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge) << QRect(76, 0, 48, 101);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge) << QRect(0, 76, 101, 48);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge) << QRect(0, 76, 101, 48);
}

void DockLayoutTest::previewAnchorRect_spansBarThickness()
{
    QFETCH(int, edge);
    QFETCH(QRect, expected);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const my_dock::dock::DockLayout layout = layoutForEdge(dockEdge);
    QCOMPARE(layout.previewAnchorRect(1, 3), expected);

    // 用这个锚点摆预览条，必须落在 dock 外侧：放大后的图标不会被预览条压住
    const QRect anchor = layout.previewAnchorRect(1, 3);
    const QRect preview =
        my_dock::dock::previewPanelRect(anchor, QSize(400, 100), dockEdge, QRect());
    QVERIFY2(!preview.intersects(anchor), "preview must not cover the dock bar");
    const bool horizontal = my_dock::dock::DockLayout::orientationFor(dockEdge) == Qt::Horizontal;
    if (horizontal)
    {
        // previewPanelRect 内部用 QRect::center() 取主轴中心（偶数边长向下取整）
        QCOMPARE(preview.left() + preview.width() / 2, anchor.center().x());
    }
    else
    {
        QCOMPARE(preview.top() + preview.height() / 2, anchor.center().y());
    }
}

void DockLayoutTest::previewKeepAliveZone_coversIconGapAndPreview_data()
{
    QTest::addColumn<QRect>("icon");
    QTest::addColumn<QRect>("preview");
    QTest::addColumn<QRect>("expected");
    QTest::addColumn<QPoint>("gapPoint");

    // 统一用 48×48 图标；预览条按四条相对方向摆放，间隙分别取 6px（上）与 12/20px
    const QRect icon(100, 100, 48, 48);
    const qint32 pad = my_dock::dock::kPreviewKeepAlivePad;

    // 预览条在图标上方（底边停靠的实际布局）：横向 800px 的宽条
    QTest::newRow("preview-above") << icon << QRect(0, 40, 800, 54)
                                   << QRect(icon.left() - pad, 40, icon.width() + 2 * pad, 112)
                                   << QPoint(icon.center().x(), 96);
    // 预览条在图标下方（顶边停靠）
    QTest::newRow("preview-below")
        << icon << QRect(0, 160, 800, 54)
        << QRect(icon.left() - pad, icon.top() - pad, icon.width() + 2 * pad, 118)
        << QPoint(icon.center().x(), 153);
    // 预览条在图标左侧（左右停靠的场景）：间隙沿 x 方向
    QTest::newRow("preview-left") << icon << QRect(20, 100, 60, 48)
                                  << QRect(20, icon.top() - pad, 132, icon.height() + 2 * pad)
                                  << QPoint(90, icon.center().y());
    // 预览条在图标右侧
    QTest::newRow("preview-right")
        << icon << QRect(170, 100, 60, 48)
        << QRect(icon.left() - pad, icon.top() - pad, 134, icon.height() + 2 * pad)
        << QPoint(160, icon.center().y());
}

void DockLayoutTest::previewKeepAliveZone_coversIconGapAndPreview()
{
    QFETCH(QRect, icon);
    QFETCH(QRect, preview);
    QFETCH(QRect, expected);
    QFETCH(QPoint, gapPoint);

    const QRect zone = my_dock::dock::previewKeepAliveZone(icon, preview);

    // 保活带必须包含触发图标本身，否则光标还没离开图标就被判成「已离开」
    QVERIFY2(zone.contains(icon), "keep-alive zone must contain the trigger icon");
    // 间隙里的点必须在带内：这正是「一离开图标预览就没了」的复现点
    QVERIFY2(zone.contains(gapPoint),
             "keep-alive zone must cover the gap between icon and preview");
    QCOMPARE(zone, expected);

    // 从图标近边到预览条近边是一段连续的可通行路径（按 1px 采样）
    const bool previewAbove = preview.bottom() < icon.top();
    const bool previewBelow = preview.top() > icon.bottom();
    const bool previewLeft = preview.right() < icon.left();
    if (previewAbove || previewBelow)
    {
        const qint32 from = previewAbove ? preview.bottom() : icon.bottom();
        const qint32 to = previewAbove ? icon.top() : preview.top();
        for (qint32 y = from; y <= to; ++y)
        {
            QVERIFY2(zone.contains(QPoint(icon.center().x(), y)),
                     "every step between icon and preview must stay inside the zone");
        }
    }
    else
    {
        const qint32 from = previewLeft ? preview.right() : icon.right();
        const qint32 to = previewLeft ? icon.left() : preview.left();
        for (qint32 x = from; x <= to; ++x)
        {
            QVERIFY2(zone.contains(QPoint(x, icon.center().y())),
                     "every step between icon and preview must stay inside the zone");
        }
    }

    // 预览条近边、正对图标的那一小段也在带内（进入预览条这一步不落在空档里）
    const QPoint previewNear =
        (previewAbove || previewBelow)
            ? QPoint(icon.center().x(), previewAbove ? preview.bottom() : preview.top())
            : QPoint(previewLeft ? preview.right() : preview.left(), icon.center().y());
    QVERIFY2(zone.contains(previewNear), "keep-alive zone must reach the preview bar's near edge");

    // 垂直于间隙的方向只覆盖图标跨度 + 外扩：左 / 右停靠时预览条在图标左右两侧，
    // 走廊是横向的，光标沿 dock 竖列上下移动到相邻图标就会离开保活带
    if (previewAbove || previewBelow)
    {
        QCOMPARE(zone.width(), icon.width() + 2 * my_dock::dock::kPreviewKeepAlivePad);
    }
    else
    {
        QCOMPARE(zone.height(), icon.height() + 2 * my_dock::dock::kPreviewKeepAlivePad);
    }
}

void DockLayoutTest::previewKeepAliveZone_staysNarrowForWidePreview()
{
    // 底边停靠的典型几何：48px 图标，上方是 800×54 的宽预览条，间隙 6px
    const QRect icon(100, 100, 48, 48);
    const QRect preview(0, 40, 800, 54);
    const QRect zone = my_dock::dock::previewKeepAliveZone(icon, preview);

    // 关键：不能取两矩形并集的外接矩形，否则保活带会铺满整排 dock。
    // 沿 dock 主轴（水平）只允许比图标多出两侧 padding
    QCOMPARE(zone.width(), icon.width() + 2 * my_dock::dock::kPreviewKeepAlivePad);
    QVERIFY2(zone.width() < preview.width() / 4, "zone must not span the whole dock row");

    // 图标右侧远处（同一排、同高度）的点必须被判成「不在保活区」，
    // 否则光标沿同排横向移动会被误判为仍在保活区，旧预览会一直挂着
    QVERIFY2(!zone.contains(QPoint(icon.right() + 200, icon.center().y())),
             "a point far to the right on the same row must stay outside the zone");
    // 间隙那一行也同样：只有正对图标的一小段算保活，远端不算
    QVERIFY2(zone.contains(QPoint(icon.center().x(), preview.bottom() + 2)),
             "the gap strip right under the icon must be inside");
    QVERIFY2(!zone.contains(QPoint(preview.right() - 10, preview.bottom() + 2)),
             "the gap strip far from the icon must stay outside the zone");

    // 预览条远端本身不在保活带里（它的保活由调用方叠加预览条矩形负责），
    // 这里只断言保活带没有因为预览条很宽而被撑开
    QVERIFY2(!zone.contains(QPoint(preview.right() - 10, icon.center().y())),
             "zone must not be widened to the preview bar's far edge");
}

void DockLayoutTest::previewKeepAliveZone_handlesOverlapDiagonalAndEmpty()
{
    const qint32 pad = my_dock::dock::kPreviewKeepAlivePad;
    const QRect icon(100, 100, 48, 48);

    // 两个矩形都为空：没有保活区可言，不能返回覆盖半个屏幕的巨区
    const QRect none = my_dock::dock::previewKeepAliveZone(QRect(), QRect());
    QVERIFY2(none.isEmpty(), "empty inputs must produce an empty zone");

    // 只有图标（预览条尚未定位）：退化成图标外扩，区域仍然很小
    QCOMPARE(my_dock::dock::previewKeepAliveZone(icon, QRect()),
             icon.adjusted(-pad, -pad, pad, pad));
    // 只有预览条：只保留预览条外扩，不额外放大
    const QRect preview(0, 40, 800, 54);
    QCOMPARE(my_dock::dock::previewKeepAliveZone(QRect(), preview),
             preview.adjusted(-pad, -pad, pad, pad));

    // 两轴都相交（预览条压在图标上）：没有间隙，退回两端外接矩形
    const QRect overlapping(90, 90, 80, 80);
    QCOMPARE(my_dock::dock::previewKeepAliveZone(icon, overlapping),
             icon.united(overlapping).adjusted(-pad, -pad, pad, pad));

    // 两轴都分离（斜对角摆放）：没有单一直线走廊，同样退回外接矩形
    const QRect diagonal(300, 40, 100, 54);
    QCOMPARE(my_dock::dock::previewKeepAliveZone(icon, diagonal),
             icon.united(diagonal).adjusted(-pad, -pad, pad, pad));
}

void DockLayoutTest::previewPanelRect_placesOutsideDockByEdge_data()
{
    QTest::addColumn<int>("edge");
    QTest::addColumn<QRect>("expected");

    // 1920×1080 屏幕、屏幕中央的 48×48 图标、400×100 的预览条；
    // 预览条必须落在 dock 外侧（屏幕内侧），并与图标保持 kPreviewPanelGap 的间隙
    const qint32 gap = my_dock::dock::kPreviewPanelGap;
    const QRect icon(900, 500, 48, 48);
    QTest::newRow("bottom") << static_cast<int>(Qt::BottomEdge)
                            << QRect(icon.center().x() - 200, icon.top() - gap - 100, 400, 100);
    QTest::newRow("top") << static_cast<int>(Qt::TopEdge)
                         << QRect(icon.center().x() - 200, icon.bottom() + 1 + gap, 400, 100);
    QTest::newRow("left") << static_cast<int>(Qt::LeftEdge)
                          << QRect(icon.right() + 1 + gap, icon.center().y() - 50, 400, 100);
    QTest::newRow("right") << static_cast<int>(Qt::RightEdge)
                           << QRect(icon.left() - gap - 400, icon.center().y() - 50, 400, 100);
}

void DockLayoutTest::previewPanelRect_placesOutsideDockByEdge()
{
    QFETCH(int, edge);
    QFETCH(QRect, expected);

    const Qt::Edge dockEdge = static_cast<Qt::Edge>(edge);
    const QRect icon(900, 500, 48, 48);
    const QSize size(400, 100);
    const QRect area(0, 0, 1920, 1080);
    const QRect preview = my_dock::dock::previewPanelRect(icon, size, dockEdge, area);

    QCOMPARE(preview, expected);
    // 预览条会接收鼠标：压住触发图标就等于把点击挡掉
    QVERIFY2(!preview.intersects(icon), "preview must not cover the trigger icon");
    QVERIFY2(area.contains(preview), "preview must stay inside the screen area");
    // 底 / 顶停靠沿主轴（水平）居中，左 / 右停靠沿交叉轴（垂直）居中。
    // 用「起点 + 半长」比较，避免 QRect::center() 对偶数边长向下取整带来半像素偏差
    if (dockEdge == Qt::BottomEdge || dockEdge == Qt::TopEdge)
    {
        QCOMPARE(preview.left() + preview.width() / 2, icon.center().x());
    }
    else
    {
        QCOMPARE(preview.top() + preview.height() / 2, icon.center().y());
    }
}

void DockLayoutTest::previewPanelRect_clampsIntoScreenArea()
{
    const QSize size(400, 100);
    const QRect area(0, 0, 1920, 1080);

    // 图标贴屏幕左边：居中放会算出负的 x，必须夹回可用区左边界
    const QRect leftIcon(5, 1000, 48, 48);
    QCOMPARE(my_dock::dock::previewPanelRect(leftIcon, size, Qt::BottomEdge, area),
             QRect(0, leftIcon.top() - my_dock::dock::kPreviewPanelGap - 100, 400, 100));

    // 图标贴屏幕右边：居中放会越出右边界，夹回后右边缘正好贴住可用区
    const QRect rightIcon(1880, 500, 48, 48);
    const QRect clampedRight =
        my_dock::dock::previewPanelRect(rightIcon, size, Qt::BottomEdge, area);
    QCOMPARE(clampedRight.right(), area.right());
    QCOMPARE(clampedRight.width(), 400);

    // 传空可用区表示不夹取：负坐标原样返回（无头/无屏信息时的退化路径）
    QCOMPARE(my_dock::dock::previewPanelRect(leftIcon, size, Qt::BottomEdge, QRect()).x(),
             leftIcon.center().x() - 200);

    // 预览条比可用区还大：贴住可用区左上角，至少保住左侧槽位可以点
    const QRect oversized(900, 500, 48, 48);
    QCOMPARE(my_dock::dock::previewPanelRect(oversized, QSize(2000, 2000), Qt::TopEdge, area),
             QRect(0, 0, 2000, 2000));

    // 退化输入：空图标或空尺寸都没有可摆放的预览条
    QVERIFY(my_dock::dock::previewPanelRect(QRect(), size, Qt::BottomEdge, area).isEmpty());
    QVERIFY(my_dock::dock::previewPanelRect(oversized, QSize(), Qt::BottomEdge, area).isEmpty());
}

void DockLayoutTest::dragMovedIndex_shiftsOnlyTheMovedRange()
{
    // 向后拖：区间 (from, to] 左移一格，被拖条目落到 to
    QCOMPARE(my_dock::dock::dragMovedIndex(0, 0, 2), qsizetype(2));
    QCOMPARE(my_dock::dock::dragMovedIndex(1, 0, 2), qsizetype(0));
    QCOMPARE(my_dock::dock::dragMovedIndex(2, 0, 2), qsizetype(1));
    QCOMPARE(my_dock::dock::dragMovedIndex(3, 0, 2), qsizetype(3));
    // 向前拖：[to, from) 右移一格
    QCOMPARE(my_dock::dock::dragMovedIndex(2, 2, 0), qsizetype(0));
    QCOMPARE(my_dock::dock::dragMovedIndex(1, 2, 0), qsizetype(2));
    QCOMPARE(my_dock::dock::dragMovedIndex(0, 2, 0), qsizetype(1));
    // 原地不动
    QCOMPARE(my_dock::dock::dragMovedIndex(1, 1, 1), qsizetype(1));
}

void DockLayoutTest::dragReorderMainOffsets_matchesShiftedLayout()
{
    my_dock::dock::DockLayout layout;
    const QList<qreal> icons = layout.dragReorderMainOffsets(3, 0, 2);
    QCOMPARE(icons.size(), qsizetype(3));
    // 全图标：一格 = 图标 48 + 间距 12；被拖条目自身为 0
    QCOMPARE(icons.at(0), qreal(0));
    QCOMPARE(icons.at(1), qreal(-60));
    QCOMPARE(icons.at(2), qreal(-60));

    // {图标, 分隔符, 图标} 拖分隔符：图标让位一格，位移是两种宽度之差
    my_dock::dock::DockLayout mixed;
    mixed.setDividerIndexes({1});
    const QList<qreal> offsets = mixed.dragReorderMainOffsets(3, 1, 2);
    QCOMPARE(offsets.at(1), qreal(0));
    QCOMPARE(offsets.at(2), qreal(-22));

    // 原地拖动不产生位移
    const QList<qreal> same = mixed.dragReorderMainOffsets(3, 1, 1);
    QCOMPARE(same, QList<qreal>({0.0, 0.0, 0.0}));
}

QTEST_GUILESS_MAIN(DockLayoutTest)

#include "tst_docklayout.moc"
