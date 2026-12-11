/**
 * @file   MagnifyLayout.cpp
 * @brief  悬停放大内核的实现：高斯曲线 + erf 增量分配 + 逐侧 slack 夹取。
 *
 * @details
 * 计算分四步：
 * 1. 由 items / spacing 建静止布局（第 i 项起点 = 前面各项宽 + 间距，中心 = 起点 + extent / 2）；
 * 2. 算每项的高斯衰减系数 f_i = exp(-(d_i / sigma)^2)，按期望倍率求出逐项增长量；
 * 3. 总量超过**两侧余量之和**时才压低倍率（增长对 (maxScale - 1) 精确线性，投影一次即可）；
 * 4. 把总增长分配到两端：先按侧夹取，被夹掉的部分转给另一侧，最后摆出各项位移。
 *
 * @note 全部是闭式数学，没有迭代求解器：衰减系数与 erf 占比都与倍率无关，
 *       所以第 3 步的比例投影一次就能把总量压进可用空间，循环只是兜底浮点残差。
 * @note 单侧余量为 0 只意味着「增长全部导向另一侧」，**不**代表禁止放大：
 *       预览条朝 dock 那一侧、dock 贴屏幕边缘那一侧都会传 0。
 */
#include <algorithm>
#include <cmath>

#include "dock/MagnifyLayout.hpp"

namespace my_dock::dock
{
namespace
{
/// 判断两端增长是否压进 slack 时允许的浮点残差（逻辑像素）。
constexpr qreal kGrowthTolerance = 1e-6;

/// 压低倍率的迭代次数上限：线性关系下一次即可收敛，多留两步兜底浮点残差。
constexpr qsizetype kMaxSlackIterations = 3;

/// erf 两端系数都为 0 时用的中性占比（此时也必然没有增长）。
constexpr qreal kNeutralShare = 0.5;

/// 判定「这一帧其实没有放大」的倍率阈值：峰值倍率与 1 的差小于它时，
/// effectiveMaxScale 回报 1.0（宿主拿它决定预热档位与放大预留厚度，
/// 回显请求值会让光标远离条目、条目全不可放大这类帧也白热一批尺寸）。
constexpr qreal kNoMagnifyScaleTolerance = 1e-3;

/**
 * @brief 整条在静止布局里的几何。
 */
struct RowGeometry
{
    QList<qreal> extents;  ///< 每项的主轴基准长度（已归一为非负有限值）
    QList<qreal> centers;  ///< 每项的静止中心（起点 + extent / 2）
    qreal start{0.0};      ///< 整条起点，恒为 0；保留名字表达语义
    qreal end{0.0};        ///< 整条终点，即最后一项的右 / 下缘
};

/**
 * @brief 曲线阶段的结果：逐项倍率与增长量，还没有决定两端各长多少。
 */
struct Frame
{
    QList<qreal> scales;   ///< 每项视觉倍率
    QList<qreal> growths;  ///< 每项增长量 extent * (scale - 1)
    QList<qreal> offsets;  ///< 每项中心相对静止中心的位移（placeFrame 写入）
    qreal total{0.0};      ///< 总增长 = 各项增长量之和
};

/**
 * @brief 按条目与间距建立静止布局。
 * @param items   条目序列。
 * @param spacing 相邻条目之间的间距（已归一为非负有限值）。
 * @return 逐项宽度、中心与整条起止点。
 * @note 中心一律用「起点 + extent / 2」算，不用 QRect::center()：后者对偶数宽度会向下取整，
 *       峰值会整体偏移半个像素。
 */
RowGeometry buildRow(const QList<MagnifyItem>& items, qreal spacing)
{
    RowGeometry row;
    const qsizetype count = items.size();
    row.extents.resize(count);
    row.centers.resize(count);

    qreal cursor = row.start;
    for (qsizetype index = 0; index < count; ++index)
    {
        const qreal raw = items.at(index).extent;
        // 非法宽度按 0 处理：负值会让后面的项整体倒退，渲染层会画出负宽度矩形
        const qreal extent = std::isfinite(raw) ? std::max<qreal>(0.0, raw) : 0.0;
        row.extents[index] = extent;
        row.centers[index] = cursor + extent / 2.0;
        cursor += extent + spacing;
    }
    // 末项右缘不再多算一段间距
    row.end = (count > 0) ? row.centers.last() + row.extents.last() / 2.0 : row.start;
    return row;
}

/**
 * @brief 按给定最大倍率求解逐项倍率与增长量。
 * @param row      静止布局几何。
 * @param falloffs 每项的高斯衰减系数；不可放大的项为 0。
 * @param maxScale 本帧使用的最大倍率（>= 1）。
 * @return 倍率、逐项增长量与总增长；offsets 留空待 placeFrame 填。
 */
Frame solveCurve(const RowGeometry& row, const QList<qreal>& falloffs, qreal maxScale)
{
    const qsizetype count = row.extents.size();
    Frame frame;
    frame.scales.resize(count);
    frame.growths.resize(count);

    qreal total = 0.0;
    for (qsizetype index = 0; index < count; ++index)
    {
        const qreal falloff = falloffs.at(index);
        qreal scale = 1.0;
        if (falloff > 0.0)
        {
            // 高斯曲线：光标正对处取满倍率，远处平滑归零；
            // 再夹到 [1, maxScale]，避免浮点残差让峰值冒出上限
            scale = std::clamp(1.0 + (maxScale - 1.0) * falloff, 1.0, maxScale);
        }
        frame.scales[index] = scale;
        const qreal growth = row.extents.at(index) * (scale - 1.0);
        frame.growths[index] = growth;
        total += growth;
    }
    frame.total = total;
    return frame;
}

/**
 * @brief 把总增长分配到两端：先按侧夹取，被夹掉的部分转给另一侧。
 * @param total          该帧的总增长。
 * @param desiredLeading 曲线原本希望的起点侧增长量。
 * @param slackLeading   起点侧可用余量。
 * @param slackTrailing  终点侧可用余量。
 * @return 起点侧最终增长量；终点侧 = total - 返回值，两端之和恒等于 total。
 *
 * @details
 * 把「希望的 leading」夹进可行区间 `[total - slackTrailing, slackLeading] ∩ [0, total]`：
 * - 起点侧超限：leading 被压到 slackLeading，多出来的增长自然落到终点侧；
 * - 终点侧超限：区间下界抬高，leading 被抬到 total - slackTrailing，多出来的落到起点侧；
 * - 两侧都装得下：原值不变（区间包含它）。
 * 因此单侧余量为 0 只会把增长全部导向另一侧，**不会禁止放大**。
 * 只有总量超过两侧余量之和时（调用方已提前压低倍率）才会被上界截断，
 * 此时两端恰好各自顶满 slack。
 */
qreal distributeLeading(qreal total, qreal desiredLeading, qreal slackLeading, qreal slackTrailing)
{
    const qreal upper = std::min(slackLeading, total);
    // 下界再与上界取小：两侧都装不下时可行区间退化成单点（两端各顶满 slack），
    // 保证 std::clamp 的前后置条件成立
    const qreal lower = std::min(std::max<qreal>(0.0, total - slackTrailing), upper);
    return std::clamp(desiredLeading, lower, upper);
}

/**
 * @brief 按最终确定的起点侧增长量摆出各项中心位移。
 * @param row     静止布局几何。
 * @param frame   曲线结果；offsets 会被写入。
 * @param leading 起点一侧的增长量（0..total）。
 * @note 放大后的整条从「静止起点 - leading」开始逐项累加实际宽度：首项左缘位移 = -leading，
 *       末项右缘位移 = total - leading（即终点侧增长量），中间各项按前面各项的增长累加。
 */
void placeFrame(const RowGeometry& row, Frame& frame, qreal leading)
{
    const qsizetype count = row.extents.size();
    frame.offsets.resize(count);

    qreal consumed = 0.0;
    for (qsizetype index = 0; index < count; ++index)
    {
        frame.offsets[index] = -leading + consumed + frame.growths.at(index) / 2.0;
        consumed += frame.growths.at(index);
    }
}
/**
 * @brief 每个条目相对光标的高斯衰减系数。
 * @param items 条目序列。
 * @param row 行几何（取每项中心）。
 * @param sigma 高斯 sigma（> 0）。
 * @param cursor 光标中心（主轴坐标）。
 * @param falloffs 输出；长度与 items 一致。
 */
void computeFalloffs(const QList<MagnifyItem>& items, const RowGeometry& row, qreal sigma,
                     qreal cursor, QList<qreal>* falloffs)
{
    const qsizetype count = items.size();
    falloffs->resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        qreal falloff = 0.0;
        if (items.at(index).canMagnify && row.extents.at(index) > 0.0)
        {
            const qreal distance = std::abs(cursor - row.centers.at(index)) / sigma;
            // 距离远到 d / sigma 溢出时 exp(-inf) 自然为 0，不需要额外判断
            falloff = std::exp(-distance * distance);
        }
        (*falloffs)[index] = falloff;
    }
}

/**
 * @brief 把请求倍率压到两侧余量能容纳的范围。
 * @param row 行几何。
 * @param falloffs 每项衰减系数。
 * @param requestedScale 请求倍率（>= 1）。
 * @param available 两侧余量之和。
 * @param frame 输出：按返回倍率求出的曲线。
 * @return 实际可用倍率；可用空间太小（含两侧都为 0）时返回 1.0。
 */
qreal clampScaleToSlack(const RowGeometry& row, const QList<qreal>& falloffs, qreal requestedScale,
                        qreal available, Frame* frame)
{
    qreal effectiveScale = requestedScale;
    *frame = solveCurve(row, falloffs, effectiveScale);
    for (qsizetype iteration = 0; iteration < kMaxSlackIterations; ++iteration)
    {
        if (!(frame->total > available + kGrowthTolerance))
        {
            break;
        }
        const qreal ratio = std::clamp(available / frame->total, 0.0, 1.0);
        const qreal nextScale = 1.0 + (effectiveScale - 1.0) * ratio;
        if (nextScale <= 1.0 + kGrowthTolerance)
        {
            // 可用空间太小（含两侧都为 0）：整帧不放大，也不留 1.0000001 这种倍率
            effectiveScale = 1.0;
            *frame = solveCurve(row, falloffs, effectiveScale);
            break;
        }
        effectiveScale = nextScale;
        *frame = solveCurve(row, falloffs, effectiveScale);
    }
    return effectiveScale;
}

/**
 * @brief 把曲线写回布局结果。
 * @param frame 求出的曲线。
 * @param leading 起始侧增长。
 * @param trailing 末尾侧增长。
 * @param effectiveScale 实际倍率。
 * @param layout 输出布局。
 */
void writeMagnifyLayout(const Frame& frame, qreal leading, qreal trailing, qreal effectiveScale,
                        MagnifyLayout* layout)
{
    const qsizetype count = frame.scales.size();
    // 逐项写回成员容器：resize 已把长度对齐，赋值不再分配，跨帧复用同一份缓冲
    layout->scales.resize(count);
    layout->offsets.resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        layout->scales[index] = frame.scales.at(index);
        layout->offsets[index] = frame.offsets.at(index);
    }
    layout->leadingGrowth = leading;
    layout->trailingGrowth = trailing;
    // 峰值倍率与 1 的差小于阈值时这一帧其实没有任何放大（光标远离条目、条目全不可放大）：
    // effectiveMaxScale 回报 1.0，而不是回显请求值
    qreal peakScale = 1.0;
    for (qsizetype index = 0; index < layout->scales.size(); ++index)
    {
        peakScale = std::max(peakScale, layout->scales.at(index));
    }
    layout->effectiveMaxScale = (peakScale > 1.0 + kNoMagnifyScaleTolerance) ? effectiveScale : 1.0;
}

}  // namespace

MagnifyLayout computeMagnifyLayout(const MagnifyInput& input)
{
    MagnifyLayout layout;
    computeMagnifyLayout(input, layout);
    return layout;
}

void computeMagnifyLayout(const MagnifyInput& input, MagnifyLayout& layout)
{
    const qsizetype count = input.items.size();

    // 基线：全 1、零位移、零增长。后面任何退化分支都直接返回它。
    // 用 resize + fill 而不是新建容器：宿主每帧复用同一份，容量不重新分配
    layout.scales.resize(count);
    layout.scales.fill(1.0);
    layout.offsets.resize(count);
    layout.offsets.fill(0.0);
    layout.leadingGrowth = 0.0;
    layout.trailingGrowth = 0.0;
    layout.effectiveMaxScale = 1.0;

    const bool hasCursor = std::isfinite(input.cursor) && input.cursor >= 0.0;
    const qreal requestedScale =
        std::isfinite(input.maxScale) ? std::max<qreal>(1.0, input.maxScale) : 1.0;
    if (count <= 0 || !hasCursor || requestedScale <= 1.0)
    {
        return;
    }

    const qreal spacing = std::isfinite(input.spacing) ? std::max<qreal>(0.0, input.spacing) : 0.0;
    const RowGeometry row = buildRow(input.items, spacing);

    // 基准尺寸：显式给的优先；没给就取可放大条目里最宽的。
    // 分隔符这类窄条目不能参与取最大值，否则 dock 里插一个分隔符就会把放大半径压小
    qreal widestMagnified = 0.0;
    for (qsizetype index = 0; index < count; ++index)
    {
        if (input.items.at(index).canMagnify)
        {
            widestMagnified = std::max(widestMagnified, row.extents.at(index));
        }
    }
    const qreal reference = (std::isfinite(input.referenceSize) && input.referenceSize > 0.0)
                                ? input.referenceSize
                                : widestMagnified;
    const qreal sigmaFactor =
        (std::isfinite(input.sigmaFactor) && input.sigmaFactor > 0.0) ? input.sigmaFactor : 0.0;
    const qreal sigma = sigmaFactor * reference;
    if (!std::isfinite(sigma) || sigma <= 0.0)
    {
        // sigma 退化（没有可放大的条目，或参数非法）：保持原样，不做任何放大
        return;
    }

    // 高斯衰减系数只依赖光标与静止中心的距离，与倍率无关：
    // 这正是「增长对 (maxScale - 1) 线性」的来源，也是压低倍率能一次投影到位的前提
    QList<qreal> falloffs;
    computeFalloffs(input.items, row, sigma, input.cursor, &falloffs);

    // erf 分配：光标越靠近某一端，该端应得的增长越小——增长实际跟着放大项走，
    // 光标在左端时几乎全部向右长，在中间时两端对称
    const qreal before = std::erf(std::max<qreal>(0.0, input.cursor - row.start) / sigma);
    const qreal after = std::erf(std::max<qreal>(0.0, row.end - input.cursor) / sigma);
    const qreal denominator = before + after;
    const qreal leadingShare = (denominator > 0.0) ? before / denominator : kNeutralShare;

    const qreal slackLeading =
        std::isfinite(input.slackLeading) ? std::max<qreal>(0.0, input.slackLeading) : 0.0;
    const qreal slackTrailing =
        std::isfinite(input.slackTrailing) ? std::max<qreal>(0.0, input.slackTrailing) : 0.0;

    // 阶段 1 + 2：先按期望倍率求曲线；只有**两侧余量之和**都装不下总增长时才压低倍率
    Frame frame;
    qreal effectiveScale =
        clampScaleToSlack(row, falloffs, requestedScale, slackLeading + slackTrailing, &frame);

    // 阶段 3：分配两端。先按侧夹取，被夹掉的部分转给另一侧；
    // 单侧余量为 0 时增长全部导向另一侧，倍率不打折
    qreal leading =
        distributeLeading(frame.total, frame.total * leadingShare, slackLeading, slackTrailing);
    qreal trailing = frame.total - leading;

    // 出口校验：阶段 2 已把总量压进两侧余量，走到这里说明浮点残差之外还有极端组合，
    // 退回不放大——宁可这一帧不放大，也不能让条目重叠或顶出可用区
    if (leading > slackLeading + kGrowthTolerance || trailing > slackTrailing + kGrowthTolerance)
    {
        effectiveScale = 1.0;
        frame = solveCurve(row, falloffs, effectiveScale);
        leading = 0.0;
        trailing = 0.0;
    }

    placeFrame(row, frame, leading);

    writeMagnifyLayout(frame, leading, trailing, effectiveScale, &layout);
}
}  // namespace my_dock::dock
