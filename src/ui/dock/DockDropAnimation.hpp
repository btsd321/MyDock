/**
 * @file   DockDropAnimation.hpp
 * @brief  拖入让位动画的数值状态：占位块展开进度与逐条目主轴偏移。
 *
 * @details
 * 让位动画有两组状态：占位块展开进度（0..1）与每个条目沿主轴的偏移像素。两者都用
 * 与帧率无关的指数衰减收敛到目标值，时间常数固定，因此实际到位时间与所选帧率无关。
 * 本类只持有这些数值并提供步进，窗口负责决定「谁该让位」和「收敛后做什么」。
 *
 * @note 只依赖 QtCore：步进由 `timer()` 的 timeout 驱动，重绘与收敛后的收尾都由窗口决定。
 */
#pragma once

#include <QList>
#include <QTimer>

namespace my_dock::ui
{
/**
 * @brief 让位动画状态与步进。
 */
class DockDropAnimation
{
public:
    /// @brief 构造空的动画状态：默认按 60fps 步进，窗口可再按帧率设置间隔。
    DockDropAnimation();

    /**
     * @brief 设置占位块的目标展开状态。
     * @param open 目标是否展开（插入位可见时为 true）。
     * @note 展开目标是 `refreshTargets()` 判定让位的前提之一：插入位可见时必须先
     *       把它置 true，否则目标偏移全为 0，占位块会盖在图标上而不是把图标推开。
     */
    void setOpenTarget(bool open);

    /**
     * @brief 重算逐条目偏移目标。
     * @param count 条目总数。
     * @param stride 一格沿主轴的步进（图标边长 + 间距）。
     * @param insertIndex 插入位；为负表示当前不是插入模式，所有条目保持原位。
     * @note 插入位及其之后的条目让开一格，其余保持 0。
     * @note 只有「展开目标为真」且 `insertIndex >= 0` 时才会让位：两处条件都保留，
     *       展开动画与让位目标是同一份状态，避免占位块展开而图标不让开。
     */
    void refreshTargets(qsizetype count, qreal stride, qsizetype insertIndex);

    /**
     * @brief 直接指定逐条目偏移目标（内部换位排序用）。
     * @param targets 目标偏移；长度应等于条目数。
     */
    void setTargets(const QList<qreal>& targets);

    /// @brief 当前展开进度（0..1）。
    qreal open() const;

    /// @brief 逐条目当前偏移。
    const QList<qreal>& offsets() const;

    /// @brief 可写的当前偏移（内部换位提交时按新下标写反位移）。
    QList<qreal>& offsets();

    /// @brief 可写的目标偏移（内部换位 FLIP 与收敛判定直接读写它）。
    QList<qreal>& targets();

    /**
     * @brief 进入一次拖拽：清空让位目标并收起占位块。
     * @param count 条目总数。
     * @param keepOffsets true 保留当前偏移（外部拖入：上一次可能还在收回途中，接着动画才不会跳），
     *                    false 立即清零（内部换位：起拖瞬间不该带着上一轮的反位移）。
     */
    void beginShift(qsizetype count, bool keepOffsets);

    /// @brief 立即清零（松手 / 取消后）。
    void clear();

    /**
     * @brief 步进一帧。
     * @param count 条目总数（偏移表长度不足时补齐）。
     * @return 仍在移动返回 true；全部收敛返回 false。
     * @note 步长取定时器的真实间隔（33/16/11/8ms 才是实际节拍），不用标称值。
     */
    bool advance(qsizetype count);

    /// @brief 启动步进定时器。
    void start();

    /// @brief 停止步进定时器（收敛后由调用方停表，避免空转重绘）。
    void stop();

    /// @brief 步进定时器（窗口按帧率设置它的间隔）。
    QTimer& timer();

    /// @brief 步进定时器（只读，供测试断言当前节拍）。
    const QTimer& timer() const;

private:
    /// 指数衰减的时间常数（毫秒）：3 倍 ≈ 135ms 到位。
    static constexpr qreal kTauMs = 45.0;

    /// 偏移收敛阈值（像素）：小于半像素就吸附到目标并视为静止。
    static constexpr qreal kOffsetEpsilon = 0.5;

    /// 展开进度收敛阈值：误差小于 1% 就吸附到目标。
    static constexpr qreal kOpenEpsilon = 0.01;

    QTimer m_timer;            ///< 步进定时器
    qreal m_open{0.0};         ///< 占位块展开进度 0..1
    bool m_openTarget{false};  ///< 占位块目标状态
    QList<qreal> m_offsets;    ///< 逐条目当前偏移
    QList<qreal> m_targets;    ///< 逐条目目标偏移
};
}  // namespace my_dock::ui
