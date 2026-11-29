/**
 * @file   tst_magnifylayout.cpp
 * @brief  MagnifyLayout 单元测试：高斯曲线、erf 增量分配、不可放大项与 slack 限幅。
 *
 * @details
 * 放大布局是纯数学，不依赖窗口，可在无桌面环境运行。用例固定使用：
 * 延时 48 的 5 个图标、间距 12 → 静止起点 0 / 60 / 120 / 180 / 240，中心 24 / 84 / 144 /
 * 204 / 264，整条范围 [0, 288]；sigma = 1.2 × 48 = 57.6。
 * 断言分四组：曲线形状（峰值 / 单调 / sigmaFactor）、增量与位移的一致性
 * （总增长 = Σ extent·(z-1)、leading + trailing = 总增长、对称与偏置）、
 * 不可放大项、slack 限幅与退化输入（NaN / 无光标 / 空列表）。
 * slack 限幅按「逐侧夹取 → 溢出转给另一侧 → 两侧都顶满才降倍率」分开断言：
 * 单侧为 0 时倍率不打折、增长全部导向另一侧；两侧余量之和不足时才压低倍率且两端顶满。
 * 变宽条目额外验证「新矩形两两不交叠、间隙恰好等于 spacing」。
 */
#include <cmath>

#include <QtTest/QtTest>

#include "dock/MagnifyLayout.hpp"

using my_dock::dock::computeMagnifyLayout;
using my_dock::dock::MagnifyInput;
using my_dock::dock::MagnifyItem;
using my_dock::dock::MagnifyLayout;

namespace
{
/// 浮点比较容差：公式全部是闭式，只剩最后几次乘加的舍入误差。
constexpr qreal kEps = 1e-6;

/// 用例默认的图标边长。
constexpr qreal kIconExtent = 48.0;

/// 用例默认的图标间距。
constexpr qreal kIconSpacing = 12.0;

/**
 * @brief 造一组等宽可放大条目。
 * @param count  条目数量。
 * @param extent 每项的基准长度。
 * @return 条目列表。
 */
QList<MagnifyItem> equalItems(qsizetype count, qreal extent)
{
    QList<MagnifyItem> items;
    for (qsizetype index = 0; index < count; ++index)
    {
        items.append(MagnifyItem{extent, true});
    }
    return items;
}

/**
 * @brief 造一份「5 个 48px 图标、间距 12、slack 充足」的基线输入。
 * @param cursor 光标主轴位置。
 * @return 输入结构。
 * @note slack 给到 1000，保证默认用例里不会触发限幅，只看曲线与增量。
 */
MagnifyInput baseInput(qreal cursor)
{
    MagnifyInput input;
    input.items = equalItems(5, kIconExtent);
    input.spacing = kIconSpacing;
    input.cursor = cursor;
    input.maxScale = 2.0;
    input.slackLeading = 1000.0;
    input.slackTrailing = 1000.0;
    return input;
}

/**
 * @brief 按静止布局公式算出每项中心。
 * @param items   条目列表。
 * @param spacing 间距。
 * @return 与条目等长的中心坐标列表。
 * @note 用例自己算一遍，避免「用被测代码算参照值」把错误一起漏过去。
 */
QList<qreal> restCenters(const QList<MagnifyItem>& items, qreal spacing)
{
    QList<qreal> centers;
    qreal cursor = 0.0;
    for (const MagnifyItem& item : items)
    {
        centers.append(cursor + item.extent / 2.0);
        cursor += item.extent + spacing;
    }
    return centers;
}

/**
 * @brief 整条在静止布局里的终点（最后一项的右缘）。
 * @param items   条目列表。
 * @param spacing 间距。
 * @return 终点坐标。
 */
qreal restEnd(const QList<MagnifyItem>& items, qreal spacing)
{
    qreal cursor = 0.0;
    for (const MagnifyItem& item : items)
    {
        cursor += item.extent + spacing;
    }
    return cursor - spacing;
}

/**
 * @brief 由结果里的倍率反算总增长 Σ extent·(scale-1)。
 * @param items  条目列表。
 * @param layout 布局结果。
 * @return 总增长。
 */
qreal totalGrowth(const QList<MagnifyItem>& items, const MagnifyLayout& layout)
{
    qreal total = 0.0;
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        total += items.at(index).extent * (layout.scales.at(index) - 1.0);
    }
    return total;
}
}  // namespace

/**
 * @brief MagnifyLayout 测试夹具。
 */
class MagnifyLayoutTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 光标正对某项中心时，该项倍率恰好等于 maxScale（高斯峰值）。
     */
    void gaussian_peakEqualsMaxScaleAtCenter();

    /**
     * @brief 距离越远倍率越小，且左右对称；近邻的衰减明显小于远邻。
     */
    void gaussian_decaysWithDistanceSymmetrically();

    /**
     * @brief sigmaFactor 越大扩散越广：同一距离上的邻项被放大得更多。
     */
    void gaussian_sigmaFactorWidensSpread();

    /**
     * @brief referenceSize 显式给定时覆盖「取最宽可放大项」的缺省值。
     */
    void gaussian_referenceSizeOverridesDefault();

    /**
     * @brief 没有光标（cursor < 0）时全部为 1、零增长。
     */
    void withoutCursor_allOnes();

    /**
     * @brief maxScale <= 1 时全部为 1、零增长，且 actualMaxScale 为 1。
     */
    void maxScaleOne_allOnes();

    /**
     * @brief 空条目列表返回空结果，不崩溃。
     */
    void emptyItems_returnsEmpty();

    /**
     * @brief 总增长等于 Σ extent·(scale-1)，且 leading + trailing 与它一致。
     */
    void growth_matchesScaleSum();

    /**
     * @brief 光标在整条正中时两端增长相等（erf 对称）。
     */
    void growth_symmetricAtRowCenter();

    /**
     * @brief 光标靠近一端时增长偏向另一端（该端没有放大空间）。
     */
    void growth_biasedAwayFromNearEnd();

    /**
     * @brief 光标落在整条右端之外时全部增长落到起点一侧。
     */
    void growth_cursorBeyondRow_goesAllLeading();

    /**
     * @brief 首项左缘位移 = -leading、末项右缘位移 = +trailing（位移与增长同一套系）。
     */
    void offsets_matchRowEnds();

    /**
     * @brief 不可放大项倍率恒为 1，但仍随前面各项的增长而平移。
     */
    void nonMagnifiable_keepsScaleButMoves();

    /**
     * @brief slack 很小时压低倍率，且两端增长都不越过 slack。
     */
    void slack_smallLimitsEffectiveMaxScale();

    /**
     * @brief 两端 slack 都为 0 时才不放大：两侧都没有空间，放大必然让条目重叠。
     */
    void slack_zeroDisablesMagnify();

    /**
     * @brief 单侧 slack 为 0、另一侧充足时，增长全部转到另一侧，倍率不打折。
     */
    void slack_zeroOnOneSideShiftsGrowthToOtherSide();

    /**
     * @brief 只夹掉一部分时，剩余增长同样转给另一侧，倍率不打折。
     */
    void slack_partialClamp_shiftsRestToOtherSide();

    /**
     * @brief 两侧都紧（余量之和小于总增长）时才压低倍率，且两端各自顶满 slack。
     */
    void slack_bothSidesTight_capsScaleAndFillsBothEnds();

    /**
     * @brief 变宽条目下位移按实际宽度累加，新矩形两两不交叠且间隙恰为 spacing。
     */
    void variableExtents_offsetsAvoidOverlap();

    /**
     * @brief 这一帧没有任何放大时 effectiveMaxScale 回报 1.0，不回显请求值。
     */
    void noMagnify_reportsUnitEffectiveMaxScale();

    /**
     * @brief NaN / 负数 / sigma 退化等非法输入不产生 NaN，退化为不放大。
     */
    void invalidInputs_degradeWithoutNaN();
};

void MagnifyLayoutTest::gaussian_peakEqualsMaxScaleAtCenter()
{
    const MagnifyInput input = baseInput(144.0);
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QCOMPARE(layout.scales.size(), qsizetype(5));
    // 光标正对第 2 项中心（144）：exp(0) = 1，峰值应精确落在 maxScale 上
    QVERIFY2(qAbs(layout.scales.at(2) - 2.0) <= kEps, "peak scale must equal maxScale");
    QCOMPARE(layout.effectiveMaxScale, 2.0);
    // 峰值只有一项：邻项必然小于它
    QVERIFY(layout.scales.at(1) < layout.scales.at(2));
    QVERIFY(layout.scales.at(3) < layout.scales.at(2));
}

void MagnifyLayoutTest::gaussian_decaysWithDistanceSymmetrically()
{
    const MagnifyInput input = baseInput(144.0);
    const MagnifyLayout layout = computeMagnifyLayout(input);

    // 距光标 0 / 60 / 120 三档，严格递减
    QVERIFY(layout.scales.at(2) > layout.scales.at(1));
    QVERIFY(layout.scales.at(1) > layout.scales.at(0));
    QVERIFY(layout.scales.at(0) > 1.0);
    // 对称：左右同距离的项倍率相等
    QVERIFY2(qAbs(layout.scales.at(0) - layout.scales.at(4)) <= kEps, "left/right must mirror");
    QVERIFY2(qAbs(layout.scales.at(1) - layout.scales.at(3)) <= kEps, "left/right must mirror");
    QVERIFY2(qAbs(layout.offsets.at(0) + layout.offsets.at(4)) <= kEps,
             "symmetric cursor must give mirrored offsets");
}

void MagnifyLayoutTest::gaussian_sigmaFactorWidensSpread()
{
    MagnifyInput narrow = baseInput(144.0);
    narrow.sigmaFactor = 1.2;
    MagnifyInput wide = baseInput(144.0);
    wide.sigmaFactor = 2.4;

    const MagnifyLayout narrowLayout = computeMagnifyLayout(narrow);
    const MagnifyLayout wideLayout = computeMagnifyLayout(wide);

    // 峰值不受 sigmaFactor 影响（光标仍在中心）
    QVERIFY2(qAbs(wideLayout.scales.at(2) - narrowLayout.scales.at(2)) <= kEps,
             "sigma must not change the peak");
    // 同一距离上的邻项：sigma 越大衰减越慢，倍率越大
    QVERIFY(wideLayout.scales.at(1) > narrowLayout.scales.at(1));
    QVERIFY(wideLayout.scales.at(0) > narrowLayout.scales.at(0));
}

void MagnifyLayoutTest::gaussian_referenceSizeOverridesDefault()
{
    MagnifyInput explicitSize = baseInput(144.0);
    explicitSize.referenceSize = 128.0;  // 比缺省的「最宽可放大项 48」更大
    MagnifyInput fallback = baseInput(144.0);

    const MagnifyLayout explicitLayout = computeMagnifyLayout(explicitSize);
    const MagnifyLayout fallbackLayout = computeMagnifyLayout(fallback);

    // referenceSize 变大 = sigma 变大 = 邻项衰减更慢
    QVERIFY(explicitLayout.scales.at(1) > fallbackLayout.scales.at(1));
}

void MagnifyLayoutTest::withoutCursor_allOnes()
{
    const MagnifyInput input = baseInput(-1.0);
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QCOMPARE(layout.scales.size(), qsizetype(5));
    for (qsizetype index = 0; index < layout.scales.size(); ++index)
    {
        QCOMPARE(layout.scales.at(index), 1.0);
        QCOMPARE(layout.offsets.at(index), 0.0);
    }
    QCOMPARE(layout.leadingGrowth, 0.0);
    QCOMPARE(layout.trailingGrowth, 0.0);
    QCOMPARE(layout.effectiveMaxScale, 1.0);
}

void MagnifyLayoutTest::maxScaleOne_allOnes()
{
    MagnifyInput input = baseInput(144.0);
    input.maxScale = 1.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    for (qreal scale : layout.scales)
    {
        QCOMPARE(scale, 1.0);
    }
    QCOMPARE(layout.leadingGrowth + layout.trailingGrowth, 0.0);
    QCOMPARE(layout.effectiveMaxScale, 1.0);
}

void MagnifyLayoutTest::emptyItems_returnsEmpty()
{
    MagnifyInput input = baseInput(0.0);
    input.items.clear();
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QVERIFY(layout.scales.isEmpty());
    QVERIFY(layout.offsets.isEmpty());
    QCOMPARE(layout.leadingGrowth, 0.0);
    QCOMPARE(layout.trailingGrowth, 0.0);
}

void MagnifyLayoutTest::growth_matchesScaleSum()
{
    // 混宽度 + 一个不可放大的分隔符：位移必须按实际宽度累加
    QList<MagnifyItem> items;
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{10.0, false});
    items.append(MagnifyItem{64.0, true});
    items.append(MagnifyItem{32.0, true});

    MagnifyInput input = baseInput(24.0);
    input.items = items;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    const qreal expected = totalGrowth(items, layout);
    QVERIFY(expected > 0.0);
    QVERIFY2(qAbs(layout.leadingGrowth + layout.trailingGrowth - expected) <= kEps,
             "leading + trailing must equal total growth");
}

void MagnifyLayoutTest::growth_symmetricAtRowCenter()
{
    // 整条范围 [0, 288]，正中是 144
    const MagnifyInput input = baseInput(144.0);
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QVERIFY(layout.leadingGrowth > 0.0);
    QVERIFY2(qAbs(layout.leadingGrowth - layout.trailingGrowth) <= kEps,
             "erf share must be symmetric at the row center");
}

void MagnifyLayoutTest::growth_biasedAwayFromNearEnd()
{
    // 光标贴着左端（仍在条内）：增长几乎全部向右
    const MagnifyLayout nearLeft = computeMagnifyLayout(baseInput(6.0));
    QVERIFY(nearLeft.trailingGrowth > nearLeft.leadingGrowth);
    QVERIFY(nearLeft.leadingGrowth >= 0.0);

    // 光标贴着右端：增长几乎全部向左
    const MagnifyLayout nearRight = computeMagnifyLayout(baseInput(282.0));
    QVERIFY(nearRight.leadingGrowth > nearRight.trailingGrowth);
    QVERIFY(nearRight.trailingGrowth >= 0.0);
}

void MagnifyLayoutTest::growth_cursorBeyondRow_goesAllLeading()
{
    // 光标在整条右端之外：erf 的 after 项为 0，全部增长落到起点一侧
    const MagnifyLayout layout = computeMagnifyLayout(baseInput(288.0 + 80.0));

    QVERIFY(layout.leadingGrowth > 0.0);
    QVERIFY2(qAbs(layout.trailingGrowth) <= kEps, "growth must all go to the leading side");
}

void MagnifyLayoutTest::offsets_matchRowEnds()
{
    QList<MagnifyItem> items;
    items.append(MagnifyItem{30.0, true});
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{60.0, true});
    items.append(MagnifyItem{20.0, true});

    MagnifyInput input = baseInput(80.0);
    input.items = items;
    input.spacing = 10.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    const QList<qreal> centers = restCenters(items, 10.0);
    // 首项左缘 = 静止起点 - leading
    const qreal firstLeft =
        centers.at(0) + layout.offsets.at(0) - items.at(0).extent * layout.scales.at(0) / 2.0;
    QVERIFY2(qAbs(firstLeft + layout.leadingGrowth) <= kEps,
             "first item left edge must sit at -leadingGrowth");

    // 末项右缘 = 静止终点 + trailing
    const qsizetype last = items.size() - 1;
    const qreal lastRight = centers.at(last) + layout.offsets.at(last) +
                            items.at(last).extent * layout.scales.at(last) / 2.0;
    QVERIFY2(qAbs(lastRight - (restEnd(items, 10.0) + layout.trailingGrowth)) <= kEps,
             "last item right edge must sit at rowEnd + trailingGrowth");
}

void MagnifyLayoutTest::nonMagnifiable_keepsScaleButMoves()
{
    QList<MagnifyItem> items;
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{10.0, false});  // 分隔符：不放大
    items.append(MagnifyItem{48.0, true});

    MagnifyInput input = baseInput(24.0);
    input.items = items;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    // 倍率恒为 1：分隔符宽度不能跟着放大，否则条里会出现一条变形的粗线
    QCOMPARE(layout.scales.at(2), 1.0);

    // 但它的位置仍被前面两项的增长推开：offset = -leading + 前面各项增长之和
    qreal consumed = 0.0;
    for (qsizetype index = 0; index < 2; ++index)
    {
        consumed += items.at(index).extent * (layout.scales.at(index) - 1.0);
    }
    const qreal expectedOffset = -layout.leadingGrowth + consumed;
    QVERIFY2(qAbs(layout.offsets.at(2) - expectedOffset) <= kEps,
             "divider must follow the growth of the items before it");
    QVERIFY(layout.offsets.at(2) > 0.0);
}

void MagnifyLayoutTest::slack_smallLimitsEffectiveMaxScale()
{
    MagnifyInput input = baseInput(144.0);
    input.slackLeading = 5.0;
    input.slackTrailing = 5.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    // 期望 2.0 倍时的增长远超 slack：有效倍率必须被压低
    QVERIFY2(layout.effectiveMaxScale < 2.0, "slack must shrink the effective max scale");
    QVERIFY(layout.effectiveMaxScale > 1.0);
    QVERIFY2(layout.leadingGrowth <= 5.0 + kEps, "leading growth must fit the slack");
    QVERIFY2(layout.trailingGrowth <= 5.0 + kEps, "trailing growth must fit the slack");
    // 限幅后的增长应顶满 slack（求解不是「多压一点」的保守估计）
    QVERIFY2(qAbs(layout.leadingGrowth - 5.0) <= kEps, "leading growth should fill the slack");
    QVERIFY2(qAbs(layout.trailingGrowth - 5.0) <= kEps, "trailing growth should fill the slack");
    // 光标下的项仍拿到压低后的满倍率
    QVERIFY2(qAbs(layout.scales.at(2) - layout.effectiveMaxScale) <= kEps,
             "hovered item must reach the effective max scale");
    // 两端增长与总增长仍然自洽
    QVERIFY(qAbs(layout.leadingGrowth + layout.trailingGrowth - totalGrowth(input.items, layout)) <=
            kEps);
}

void MagnifyLayoutTest::slack_zeroDisablesMagnify()
{
    MagnifyInput input = baseInput(144.0);
    input.slackLeading = 0.0;
    input.slackTrailing = 0.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QCOMPARE(layout.effectiveMaxScale, 1.0);
    for (qreal scale : layout.scales)
    {
        QCOMPARE(scale, 1.0);
    }
    QCOMPARE(layout.leadingGrowth, 0.0);
    QCOMPARE(layout.trailingGrowth, 0.0);
}

void MagnifyLayoutTest::slack_zeroOnOneSideShiftsGrowthToOtherSide()
{
    // 起点侧不许长（预览条朝 dock 那一侧、dock 贴屏幕边缘那一侧都会这样）、终点侧充足：
    // 增长应全部转到终点侧，倍率不打折——单侧为 0 不等于整帧不放大
    MagnifyInput input = baseInput(144.0);
    input.slackLeading = 0.0;
    input.slackTrailing = 500.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    const qreal total = totalGrowth(input.items, layout);
    QVERIFY(total > 0.0);
    QCOMPARE(layout.effectiveMaxScale, 2.0);
    QVERIFY2(qAbs(layout.leadingGrowth) <= kEps, "the clamped side must not grow");
    QVERIFY2(qAbs(layout.trailingGrowth - total) <= kEps,
             "all growth must shift to the side with slack");
    // 光标下的项照常拿到满倍率
    QVERIFY2(qAbs(layout.scales.at(2) - 2.0) <= kEps, "hovered item keeps the full scale");
    // 所有位移都朝可增长的方向（主轴正方向）
    for (qreal offset : layout.offsets)
    {
        QVERIFY2(offset >= -kEps, "every offset must point towards the side with slack");
    }

    // 反向：终点侧不许长，增长全部导向起点侧，位移全部为负
    MagnifyInput mirrored = baseInput(144.0);
    mirrored.slackLeading = 500.0;
    mirrored.slackTrailing = 0.0;
    const MagnifyLayout mirroredLayout = computeMagnifyLayout(mirrored);

    const qreal mirroredTotal = totalGrowth(input.items, mirroredLayout);
    QVERIFY(mirroredTotal > 0.0);
    QCOMPARE(mirroredLayout.effectiveMaxScale, 2.0);
    QVERIFY2(qAbs(mirroredLayout.trailingGrowth) <= kEps, "the clamped side must not grow");
    QVERIFY2(qAbs(mirroredLayout.leadingGrowth - mirroredTotal) <= kEps,
             "all growth must shift to the side with slack");
    for (qreal offset : mirroredLayout.offsets)
    {
        QVERIFY2(offset <= kEps, "every offset must point towards the side with slack");
    }
}

void MagnifyLayoutTest::slack_partialClamp_shiftsRestToOtherSide()
{
    // 起点侧只留 5px（但另一侧够）：erf 原本要 40.85，被夹到 5，剩下的 76.7 全部转给终点侧，
    // 倍率仍是满值——「夹取」只改变增长落在哪一端，不改变放大总量
    MagnifyInput input = baseInput(144.0);
    input.slackLeading = 5.0;
    input.slackTrailing = 500.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    const qreal total = totalGrowth(input.items, layout);
    QVERIFY(total > 0.0);
    QCOMPARE(layout.effectiveMaxScale, 2.0);
    QVERIFY2(qAbs(layout.leadingGrowth - 5.0) <= kEps, "clamped side must stop at its slack");
    QVERIFY2(qAbs(layout.trailingGrowth - (total - 5.0)) <= kEps,
             "the rest of the growth must move to the other side");
    QVERIFY2(layout.trailingGrowth <= 500.0 + kEps, "the other side must still fit");
}

void MagnifyLayoutTest::slack_bothSidesTight_capsScaleAndFillsBothEnds()
{
    // 两侧余量之和（50）小于满倍率所需的总增长（约 81.7）：只有这种情形才降倍率
    MagnifyInput input = baseInput(144.0);
    input.slackLeading = 30.0;
    input.slackTrailing = 20.0;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    QVERIFY2(layout.effectiveMaxScale < 2.0, "both sides being tight must shrink the max scale");
    QVERIFY(layout.effectiveMaxScale > 1.0);
    // 两端各自顶满 slack，总量恰好等于余量之和
    QVERIFY2(qAbs(layout.leadingGrowth - 30.0) <= kEps, "leading must fill its slack");
    QVERIFY2(qAbs(layout.trailingGrowth - 20.0) <= kEps, "trailing must fill its slack");
    QVERIFY2(qAbs(layout.leadingGrowth + layout.trailingGrowth -
                  totalGrowth(input.items, layout)) <= kEps,
             "leading + trailing must still equal the total growth");
    // 光标下的项拿到压低后的满倍率
    QVERIFY2(qAbs(layout.scales.at(2) - layout.effectiveMaxScale) <= kEps,
             "hovered item must reach the effective max scale");
    // 压低后的总增长必然小于原始 2.0 倍的总增长
    MagnifyInput full = baseInput(144.0);
    QVERIFY(totalGrowth(input.items, layout) < totalGrowth(full.items, computeMagnifyLayout(full)));
}

void MagnifyLayoutTest::variableExtents_offsetsAvoidOverlap()
{
    QList<MagnifyItem> items;
    items.append(MagnifyItem{30.0, true});
    items.append(MagnifyItem{48.0, true});
    items.append(MagnifyItem{60.0, true});
    items.append(MagnifyItem{20.0, true});

    constexpr qreal kSpacing = 10.0;
    MagnifyInput input = baseInput(105.0);
    input.items = items;
    input.spacing = kSpacing;
    const MagnifyLayout layout = computeMagnifyLayout(input);

    const QList<qreal> centers = restCenters(items, kSpacing);
    // 新矩形 = 静止中心 + 位移 ± 放大后宽度的一半
    qreal previousRight = 0.0;
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        const qreal width = items.at(index).extent * layout.scales.at(index);
        const qreal center = centers.at(index) + layout.offsets.at(index);
        const qreal left = center - width / 2.0;
        const qreal right = center + width / 2.0;
        // 每个矩形自身宽度必须等于 extent * scale，不能是「只放大绘制区域」
        QVERIFY2(qAbs((right - left) - width) <= kEps, "rect width must follow the scale");
        if (index > 0)
        {
            // 间隙恰好等于 spacing：既不重叠，也不会莫名其妙拉开
            QVERIFY2(qAbs((left - previousRight) - kSpacing) <= kEps,
                     "gap between neighbours must stay equal to spacing");
        }
        previousRight = right;
    }
}

void MagnifyLayoutTest::noMagnify_reportsUnitEffectiveMaxScale()
{
    // 光标远离整条：高斯衰减到 0，所有倍率都是 1 → effectiveMaxScale 必须回报 1，
    // 宿主据此只预热基准尺寸，不会白热一批永远不会出现的档位
    const MagnifyLayout farLayout = computeMagnifyLayout(baseInput(5000.0));
    QCOMPARE(farLayout.effectiveMaxScale, 1.0);
    QCOMPARE(farLayout.leadingGrowth, 0.0);
    QCOMPARE(farLayout.trailingGrowth, 0.0);
    for (qreal scale : farLayout.scales)
    {
        QCOMPARE(scale, 1.0);
    }

    // 条目全都不可放大（显式给 referenceSize，让 sigma 仍然有效）：同样回报 1
    MagnifyInput inert = baseInput(144.0);
    inert.items = QList<MagnifyItem>{MagnifyItem{10.0, false}, MagnifyItem{10.0, false},
                                     MagnifyItem{10.0, false}};
    inert.referenceSize = 48.0;
    const MagnifyLayout inertLayout = computeMagnifyLayout(inert);
    QCOMPARE(inertLayout.effectiveMaxScale, 1.0);
    for (qreal scale : inertLayout.scales)
    {
        QCOMPARE(scale, 1.0);
    }

    // 对照：真的有放大时必须回报有效倍率（不能一律回 1）
    QCOMPARE(computeMagnifyLayout(baseInput(144.0)).effectiveMaxScale, 2.0);
}

void MagnifyLayoutTest::invalidInputs_degradeWithoutNaN()
{
    // 光标与倍率都是 NaN：应退化为不放大，而不是把 NaN 传下去
    MagnifyInput nanInput = baseInput(std::nan(""));
    nanInput.maxScale = std::nan("");
    MagnifyLayout layout = computeMagnifyLayout(nanInput);
    QCOMPARE(layout.effectiveMaxScale, 1.0);
    for (qreal scale : layout.scales)
    {
        QVERIFY(std::isfinite(scale));
        QCOMPARE(scale, 1.0);
    }
    for (qreal offset : layout.offsets)
    {
        QVERIFY(std::isfinite(offset));
    }

    // sigmaFactor 非法（<= 0）：sigma 退化，同样不放大
    MagnifyInput badSigma = baseInput(144.0);
    badSigma.sigmaFactor = 0.0;
    layout = computeMagnifyLayout(badSigma);
    QCOMPARE(layout.effectiveMaxScale, 1.0);
    for (qreal scale : layout.scales)
    {
        QCOMPARE(scale, 1.0);
    }

    // 单条目宽度是 NaN：按 0 宽度处理，其它项照常放大且结果全部有限
    QList<MagnifyItem> items = equalItems(4, kIconExtent);
    items[1] = MagnifyItem{std::nan(""), true};
    MagnifyInput mixed = baseInput(24.0);
    mixed.items = items;
    layout = computeMagnifyLayout(mixed);
    QCOMPARE(layout.scales.at(1), 1.0);
    QVERIFY(layout.scales.at(0) > 1.0);
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        QVERIFY(std::isfinite(layout.scales.at(index)));
        QVERIFY(std::isfinite(layout.offsets.at(index)));
    }
    QVERIFY(std::isfinite(layout.leadingGrowth));
    QVERIFY(std::isfinite(layout.trailingGrowth));
    QVERIFY(std::isfinite(layout.effectiveMaxScale));
}

QTEST_GUILESS_MAIN(MagnifyLayoutTest)

#include "tst_magnifylayout.moc"
