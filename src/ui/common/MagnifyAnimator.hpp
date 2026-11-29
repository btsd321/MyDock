/**
 * @file   MagnifyAnimator.hpp
 * @brief  dock 图标与预览条共用的放大动画器：弹簧平滑光标位置与放大强度。
 *
 * @details
 * 两个宿主（DockWindow 的图标条、ThumbnailView 的预览条）都需要同一套动画：
 * 光标位置连续变化、放大强度在进入 / 离开时从 0 平滑到 1。本类只负责「值」，
 * 不做任何布局与绘制：宿主每帧读 cursor() / amount() 喂给自己的布局函数。
 *
 * 用法（约定，两个宿主一致）：
 * - `mouseMove` 时 `setCursor(光标主轴位置, 条起点, 条终点)`；
 * - `enter` 时 `setAmount(1.0)`，`leave` 时 `setAmount(0.0)`；
 * - 显示 / 隐藏的瞬间用 `snapTo()` 对齐，避免首帧从 0 扫过来；
 * - 收到 `updated()` 后 `update()` 重排并重绘；不用时 `setActive(false)` 停表。
 *
 * @note
 * - **只在 GUI 线程使用**：内部 QTimer 与 QElapsedTimer 都有线程亲和性。
 * - 定时器是 `Qt::PreciseTimer`，默认 5ms 一节；宿主可用 setFrameIntervalMs() 跟随
 *   绘制帧率设置，只在有未收敛的弹簧时运行：光标停住、强度到位后自动停表。
 * - 每次 tick 用真实流逝时间做 dt（不是假设 5ms），卡顿或断点后不会突然跳变。
 * - 光标与强度的弹簧容差不同（像素域 vs 0..1 强度域），见实现文件里的常量。
 */
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>

#include "dock/Spring.hpp"

namespace my_dock::ui
{
/**
 * @brief 放大动画器：见文件头说明。
 */
class MagnifyAnimator final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造动画器。
     * @param parent 父对象，可为 nullptr。
     */
    explicit MagnifyAnimator(QObject* parent = nullptr);

    /**
     * @brief 设置光标目标位置（每帧鼠标移动时调用）。
     * @param cursor   光标在主轴上的位置（逻辑像素）。
     * @param minValue 条起点，传 NaN 表示这一侧不夹取。
     * @param maxValue 条终点，传 NaN 表示这一侧不夹取。
     * @note 弹簧已经停在目标附近（差 < 0.01）时直接吸附，避免光标亚像素抖动时反复起表。
     * @note 调用后值不会立刻变：真正的平滑由后续 tick 推进，需要立即生效用 snapTo()。
     */
    void setCursor(qreal cursor, qreal minValue, qreal maxValue);

    /**
     * @brief 设置放大强度的目标（0..1）。
     * @param amount 目标强度；越界夹到 [0, 1]，NaN 按 0 处理。
     * @note 目标没变时直接返回：鼠标每次移动都重设同一个强度会不断重启定时器，
     *       动画停在原地看起来像卡住。
     */
    void setAmount(qreal amount);

    /**
     * @brief 当前（弹簧平滑后的）光标位置。
     * @return 主轴位置，逻辑像素。
     */
    qreal cursor() const;

    /**
     * @brief 当前（弹簧平滑后的）放大强度。
     * @return 0..1 的强度。
     */
    qreal amount() const;

    /**
     * @brief 立即把光标与强度对齐到给定值，并停表。
     * @param cursor 光标位置（逻辑像素），调用方负责保证落在条的范围内。
     * @param amount 放大强度，越界夹到 [0, 1]。
     * @note 用于打开 / 关闭的瞬间对齐；不发出 updated()，宿主调用后自己 update()。
     */
    void snapTo(qreal cursor, qreal amount);

    /**
     * @brief 启用 / 停用动画。
     * @param active false 时停表且不再推进（值冻结在当前位置）；true 时若还未收敛则重启定时器。
     * @note 宿主在 hide() / 窗口不可见时传 false，避免后台空转。
     */
    void setActive(bool active);

    /**
     * @brief 设置推进节拍（毫秒）。
     * @param intervalMs 节拍间隔，夹到 1–40ms；默认 5ms（约 200fps）。
     * @note 弹簧按真实流逝时间推进，改节拍只改变「多久算一次」，动画总时长不变。
     *       宿主用它跟随用户选择的绘制帧率，选低帧率时不再按 5ms 空转重绘。
     */
    void setFrameIntervalMs(qint32 intervalMs);

#ifdef MYDOCK_TESTING
    /**
     * @brief 测试观察：动画定时器当前是否在跑。
     * @return 在跑返回 true。
     */
    bool tickingForTesting() const;

    /**
     * @brief 测试观察：动画定时器当前的节拍间隔。
     * @return 毫秒；默认 5，setFrameIntervalMs() 后为新值（夹到 1–40）。
     */
    qint32 tickIntervalForTesting() const;

    /**
     * @brief 测试驱动：不依赖真实定时器，按固定 dt 推进若干步。
     * @param dtSeconds 每步的秒数。
     * @param steps     步数。
     * @note 只给无头用例做确定性断言用（先 setActive(false) 接管定时器，再手动推进）；
     *       生产构建没有这个接口。
     */
    void advanceForTesting(qreal dtSeconds, qsizetype steps = 1);

    /**
     * @brief 测试观察：光标弹簧实际使用的速度容差（单位 / 秒）。
     * @return 等于「位置容差 / 一帧秒数」，即 kCursorSettleEpsilon * 60。
     * @note 用来锁住判据的方向：写成「位置容差 × 一帧秒数」会让它比位置容差小 3600 倍，
     *       弹簧尾巴要多跑几百毫秒才肯停表。
     */
    qreal cursorSettleVelocityForTesting() const;

    /**
     * @brief 测试观察：两根弹簧是否都已收敛（动画器自己的判据，不是 Spring 的默认容差）。
     * @return 都收敛返回 true。
     */
    bool settledForTesting() const;

    /**
     * @brief 测试注入：替换两根弹簧的配置。
     * @param config 弹簧参数。
     * @note 宿主没有这个入口（配置固定用 SpringConfig 的缺省值）；只用于验证异常参数
     *       （例如 damping = 0）下动画器仍能在有限时间内收表、不再发 updated()。
     */
    void setSpringConfigForTesting(const dock::SpringConfig& config);
#endif

signals:
    /**
     * @brief 弹簧推进后值发生了变化。
     * @note 宿主收到后 update() 重排并重绘；收敛完成的那一帧也会发出一次。
     */
    void updated();

private slots:
    /**
     * @brief 定时器节拍：用真实流逝时间推进两根弹簧，收敛后停表。
     */
    void tick();

private:
    /**
     * @brief 按给定 dt 推进两根弹簧、必要时停表并发出 updated()。
     * @param dtSeconds 距上一帧的秒数。
     */
    void advance(qreal dtSeconds);

    /**
     * @brief 两根弹簧是否都已经停在目标上（按各自的容差）。
     * @return 都收敛返回 true。
     */
    bool settled() const;

    /**
     * @brief 启动定时器（未启用、已在跑或已收敛时不动）。
     */
    void startTicking();

    /**
     * @brief 停止定时器并清掉时钟基准。
     */
    void stopTicking();

    /// 光标弹簧的吸附容差（逻辑像素）：亚像素残差不值得再占一个定时器节拍。
    static constexpr qreal kCursorSettleEpsilon = 0.05;
    /// 放大强度弹簧的吸附容差：强度值域是 0..1，0.002 对应 0.2% 的倍率误差。
    static constexpr qreal kAmountSettleEpsilon = 0.002;
    /// 吸附判定用的换算帧长在实现文件里（见 settleVelocityEpsilon()）：
    /// 速度容差 = 位置容差 / 它（= 位置容差 × 60），即「再跑一帧（1/60 s）也走不出位置容差」。
    /// 方向写反（乘而不是除）会把判据收紧 3600 倍，弹簧本来停住的时刻要多等几百毫秒。
    /// setCursor 的直接吸附阈值（逻辑像素）：光标只挪了这么点就直接对齐。
    static constexpr qreal kCursorSnapEpsilon = 0.01;
    /// 动画帧间隔（毫秒）：5ms，约 200fps，肉眼看不到阶梯。
    static constexpr qint32 kTickMs = 5;
    /// 标称节拍秒数：QElapsedTimer 读不到有效间隔时（首帧 / 时钟精度不足）按它推进。
    static constexpr qreal kTickSeconds = 0.005;

    dock::SpringValue m_cursor;   ///< 光标位置的弹簧状态
    dock::SpringValue m_amount;   ///< 放大强度的弹簧状态
    dock::SpringConfig m_config;  ///< 两根弹簧共用的参数
    QTimer m_timer;               ///< 5ms 精确定时器；只在未收敛时运行
    QElapsedTimer m_clock;        ///< 单调时钟，用于算真实 dt
    bool m_active{true};          ///< 是否允许推进（宿主隐藏时置 false）
};
}  // namespace my_dock::ui
