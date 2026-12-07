/**
 * @file   CompositionTicker.hpp
 * @brief  按桌面合成节拍触发回调：每 N 次 DWM 合成发一次 `tick()`（N 由 `start()` 指定）。
 *
 * @details
 * 启动台的动态壁纸要看上去「不卡」，光让画布有内容还不够：**重绘时刻必须落在显示刷新的
 * 边界上**。否则一帧可能赶不上本轮的合成、被推迟到下一轮，屏幕上就出现「这帧多停了一个
 * 刷新周期」的顿挫 —— 30fps 内容在 120Hz 屏幕上必须每 4 个刷新周期正好换一帧。
 *
 * `DwmFlush()` 会阻塞到桌面合成器完成一次合成，正好可以作为「刷新边界」的信标；
 * 本类把它放进独立线程，数够 N 次合成后发一次 `tick()`，GUI 线程据此重绘。
 *
 * @note 只在 Windows 桌面可用：远程会话 / 合成被禁用时 `DwmFlush()` 会失败，此时发
 *       `failed()`，调用方退回「收到新帧就重绘 + 兜底轮询」。
 * @note 线程只做「等一次合成 + 发信号」，没有其它工作。
 *       `stop()` 会尝试 join：正常情况下最多等一次合成（约 16ms）；线程卡在 `DwmFlush()`
 *       里超过 3 秒时摘除线程对象并放弃（先关闭信号发送，线程自行结束并回收自己），
 *       因此 `stop()` 不会无限阻塞调用它的 GUI 线程。
 */
#pragma once

#include <QObject>
#include <atomic>

namespace my_dock::ui
{
/**
 * @brief 桌面合成节拍器。
 */
class CompositionTicker : public QObject
{
    Q_OBJECT

public:
    explicit CompositionTicker(QObject* parent = nullptr);
    ~CompositionTicker() override;

    CompositionTicker(const CompositionTicker&) = delete;
    CompositionTicker& operator=(const CompositionTicker&) = delete;

    /**
     * @brief 启动节拍线程；已在运行时只更新节流参数。
     * @param periodsPerTick 每经过几个合成发一次 `tick()`（至少 1）。
     * @note 用「真实合成次数」而不是「标称刷新率 × 时间」：显示器实际合成周期与
     *       `QScreen::refreshRate()` 报的标称值可能差 1~2%（例如标称 120Hz、实际合成
     *       8.2ms），按标称时间排会让每帧慢慢漂到 3 或 5 个周期上；按合成次数排则恒定。
     */
    void start(qint32 periodsPerTick = 1);

    /// @brief 尝试停止并 join（最多等 3 秒，超时摘除线程对象并放弃）；未运行时为空操作。
    void stop();

    /// @brief 节拍线程是否在运行。
    bool isRunning() const;

signals:
    /// @brief 已数够 N 次桌面合成（N 由 `start()` 指定），可以重绘一帧。
    void tick();

    /// @brief 合成节拍不可用（远程会话、合成被禁用等），调用方应退回定时重绘。
    void failed();

private:
    class Worker;
    /// 节拍线程（首次 start() 时创建）。线程自行结束时由 Worker::run() 在退出前摘掉指针，
    /// 对象随后经 finished→deleteLater 回收，宿主不会持有已结束线程的悬空指针
    std::atomic<Worker*> m_worker{nullptr};

    /**
     * @brief 摘掉已结束线程的指针（由 Worker::run() 在退出前调用）。
     * @param worker 退出的线程对象；与当前指针不符时不做改动。
     */
    void clearWorker(Worker* worker);
};
}  // namespace my_dock::ui
