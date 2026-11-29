/**
 * @file   MagnifyLayout.hpp
 * @brief  dock 图标与预览条共用的悬停放大内核：高斯曲线 + Parabolic 挤压布局。
 *
 * @details
 * 一套公式同时服务两个宿主，差别只在「基准尺寸」取什么：dock 图标取图标边长，
 * 窗口预览条取槽宽。本文件是纯数学，不依赖 Widgets，可无 GUI 单测。
 *
 * 放大曲线（高斯）：
 * @code
 * z(d) = 1 + (maxScale - 1) * exp(-(d / sigma)^2)
 * sigma = sigmaFactor * referenceSize
 * @endcode
 * d 是光标到**静止布局里该项中心**的距离，referenceSize 缺省取可放大条目里最宽的 extent。
 *
 * 挤压布局（Parabolic：先变换各项，再让整条背景增长）：
 * - 每一项按自己的倍率放大，主轴宽度 = extent * z；
 * - 整条背景的总增长 G = Σ extent * (z - 1)，各项之间的间距不变；
 * - 增长按 erf 分配到两端：
 *   `before = erf(max(0, cursor - rowStart) / sigma)`、
 *   `after = erf(max(0, rowEnd - cursor) / sigma)`、
 *   `leading = G * before / (before + after)`、`trailing = G - leading`。
 *   光标落在整条范围之外时一端系数为 0，全部增长落到另一侧（光标在右端外时向左长）。
 *
 * @note
 * - **不把悬停项钉在光标下**：位置全部由上面的 erf 分配决定，没有额外的平移补偿，
 *   否则光标刚进入条边、放大项只有半截时会出现「整条突然被拽一下」的跳动。
 * - offsets 已经把两端增长算进去了：第一项的左缘位移恒为 `-leadingGrowth`，
 *   最后一项的右缘位移恒为 `+trailingGrowth`，中间各项按前面各项的实际增长累加。
 *   调用方只需要「静止中心 + offset」就能拿到这一帧的中心，不必再自己平移整条。
 * - 屏幕边缘空间不足时**限制倍率**而不是让项目重叠，分配顺序是「先按侧夹取 → 溢出转给
 *   另一侧 → 两侧都顶满才降倍率」：
 *   1. `leading' = min(leading, slackLeading)`、`trailing' = min(trailing, slackTrailing)`；
 *   2. 被夹掉的部分优先填到另一侧尚未用满的余量里；
 *   3. 只有 `leading' + trailing'` 仍小于总增长（两侧都被顶满）时，才按
 *      `可用总量 / 总增长` 的比例压低有效倍率。
 *   于是**单侧 slack 为 0 只表示增长全部导向另一侧，并不禁止放大**——实际接入里必然出现
 *   单侧为 0：预览条朝 dock 那一侧不许长，dock 贴屏幕边缘时外侧也没有余量。
 *   无论走哪个分支，最终都保证 `leadingGrowth <= slackLeading`、`trailingGrowth <= slackTrailing`。
 * - 结果全部是未取整的 qreal：取整交给渲染层，否则逐项累加的舍入误差会攒成可见的缝。
 */
#pragma once

#include <QList>
#include <QtGlobal>

namespace my_dock::dock
{
/**
 * @brief 参与放大布局的单个条目。
 */
struct MagnifyItem
{
    qreal extent{0.0};      ///< 主轴基准长度（dock：图标 / 分隔符宽度；预览条：槽宽）
    bool canMagnify{true};  ///< 是否参与放大；分隔符这类固定宽度条目传 false
};

/**
 * @brief 一帧放大布局的输入。
 */
struct MagnifyInput
{
    QList<MagnifyItem> items;  ///< 条目序列，顺序即主轴排列顺序
    qreal spacing{0.0};        ///< 相邻条目之间的基准间距，不随放大变化
    qreal cursor{-1.0};        ///< 光标在静止坐标系里的主轴位置；<0 表示没有光标
    qreal maxScale{1.0};       ///< 期望的最大倍率（宿主已按 0..1 的强度插值过），>= 1
    qreal sigmaFactor{1.2};    ///< sigma = sigmaFactor * referenceSize
    qreal referenceSize{0.0};  ///< 基准尺寸；<= 0 时取可放大条目里最大的 extent
    qreal slackLeading{0.0};   ///< 主轴起点一侧还能长多少（>= 0；0 表示这一侧不长，不是禁止放大）
    qreal slackTrailing{0.0};  ///< 主轴终点一侧还能长多少（>= 0；0 表示这一侧不长）
};

/**
 * @brief 一帧放大布局的计算结果。
 */
struct MagnifyLayout
{
    QList<qreal> scales;           ///< 每项视觉倍率（>= 1；不可放大的项恒为 1）
    QList<qreal> offsets;          ///< 每项中心相对静止中心的位移（可为负）
    qreal leadingGrowth{0.0};      ///< 起点一侧的增长量，首项左缘位移 = -leadingGrowth
    qreal trailingGrowth{0.0};     ///< 终点一侧的增长量，末项右缘位移 = +trailingGrowth
    qreal effectiveMaxScale{1.0};  ///< 受 slack 限制后的实际最大倍率；这一帧没有任何放大时为 1
};

/**
 * @brief 计算一帧放大布局。
 * @param input 条目、光标与约束参数。
 * @return 逐项倍率与位移、两端增长量、实际生效的最大倍率。
 *
 * @details
 * 计算顺序：静止布局 → 高斯衰减系数 → 先按 maxScale 求解 → 压进 slack → 输出。
 * 衰减系数只依赖光标与静止中心的距离，与倍率无关，因此「增长对 (maxScale - 1) 线性」，
 * 限制倍率时可以直接按比例反解，一次收紧就能落进 slack（循环保留两步兜底）。
 *
 * @note 没有光标（cursor < 0）、maxScale <= 1、条目为空、sigma 退化或出现 NaN / 负值时
 *       一律返回「全 1、零增长」的结果：非法值不能漏进几何，否则渲染层会拿到
 *       负宽度或乱跳的位移。
 * @note `effectiveMaxScale` 只在**真的放大了**的时候回报有效倍率：峰值倍率与 1 的差小于
 *       0.1% 时（光标远离条目、条目全不可放大、被 slack 压到 1）回报 1.0，
 *       不回显请求值——宿主用它决定预热档位与放大预留厚度。
 * @note 纯 QtCore 数学，不依赖 Widgets，可无 GUI 单测。
 */
MagnifyLayout computeMagnifyLayout(const MagnifyInput& input);

/**
 * @brief 计算一帧放大布局，并把结果写进调用方提供的容器。
 * @param input 条目、光标与约束参数。
 * @param out   输出容器；内部只用 `resize()` 与逐项赋值，容量跨帧复用。
 *
 * @details 逐帧动画的宿主（DockWindow 每 5ms 一帧）用这个重载：`out` 是成员，
 *          每帧 `resize()` 到同一长度不重新分配，绘制路径上不产生堆分配。
 *          语义与返回值版本完全一致（返回值版本就是它的一层包装）。
 */
void computeMagnifyLayout(const MagnifyInput& input, MagnifyLayout& out);
}  // namespace my_dock::dock
