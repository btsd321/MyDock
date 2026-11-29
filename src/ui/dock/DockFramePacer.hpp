/**
 * @file   DockFramePacer.hpp
 * @brief  dock 的绘制节拍：合并重绘请求、下发帧间隔、按慢帧自动降档。
 *
 * @details
 * 动画期间的重绘请求（鼠标移动、弹簧推进、让位动画）如果直接 `update()`，绘制频率
 * 会跟着事件率走——120Hz 鼠标就是 120fps，用户选的帧率形同虚设。这里把请求合并到
 * 一个单次定时器上，并在每帧之后对齐节拍起点，让实际帧率等于所选档位。
 * 另外按 `paintEvent` 的耗时做运行期降档：连续慢帧才降一档（120→90→60→30），
 * 中间夹一帧快帧即清零；用户改档位时复位。
 *
 * @note 本类不碰窗口：重绘与节拍下发都由构造时注入的回调完成，因此可以在无 GUI
 *       的用例里用假回调驱动（验证合并与降档逻辑）。
 * @note 只依赖 QtCore（QTimer / QElapsedTimer）与 core 的帧率档位表。
 */
#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <functional>

namespace my_dock::ui
{
/**
 * @brief 帧节奏控制器：合并重绘请求、下发帧间隔、慢帧降档。
 */
class DockFramePacer
{
public:
    /// @brief 立即重绘一帧。
    using RepaintFn = std::function<void()>;

    /**
     * @brief 节拍变化后的下发回调。
     * @param fps 生效帧率（已按档位吸附）。
     * @param intervalMs 帧间隔（毫秒）。
     */
    using IntervalFn = std::function<void(qint32 fps, qint32 intervalMs)>;

    /// @brief 构造未注入回调的节拍器：调用 configure() 之后才会驱动重绘。
    DockFramePacer() = default;

    /**
     * @brief 注入回调并配置内部定时器（只调用一次；定时器在首次 requestRepaint() 时启动）。
     * @param repaint 立即重绘一帧。
     * @param onIntervalChanged 帧率 / 间隔变化时下发（让位动画、悬停放大、启动台共用）。
     */
    void configure(RepaintFn repaint, IntervalFn onIntervalChanged);

    /**
     * @brief 应用用户选择的帧率，并复位运行期的降档状态。
     * @param fps 用户档位；越界值按 `core::snapRenderFps()` 吸附到最近档位。
     */
    void applyUserFrameRate(qint32 fps);

    /**
     * @brief 记录一帧绘制耗时；持续超预算时自动降一档。
     * @param costMs 本帧耗时（毫秒）。
     * @param painted 该帧是否真的画了（dock 不可见时不统计）。
     */
    void notePaintCost(qint32 costMs, bool painted);

    /// @brief 申请重绘一帧：已排定则合并，未到期则等到节拍点。
    void requestRepaint();

    /// @brief 标记一帧开始：把节拍起点对齐到当前帧，供 requestRepaint() 算下一帧。
    void markPainted();

    /**
     * @brief 运行期生效帧率（可能已被自动降档）。
     * @return 当前生效帧率（30 / 60 / 90 / 120）。
     */
    qint32 effectiveFps() const;

private:
    /// @brief 帧率变化后重算间隔并下发。
    void publishInterval();

    /// @brief 立即重绘并把节拍起点对齐到这一帧。
    void repaintNow();

    RepaintFn m_repaint;             ///< 重绘回调
    IntervalFn m_onIntervalChanged;  ///< 节拍下发回调
    QTimer m_pacer;                  ///< 帧节奏单次定时器
    QElapsedTimer m_lastPaintClock;  ///< 上一次绘制时刻（算离下一帧还差多少）
    /// 默认帧间隔（毫秒）：60 帧/秒，与 DockSettings 的 renderFps 默认值一致
    static constexpr qint32 kDefaultFrameIntervalMs = 16;

    qint32 m_effectiveFps{60};                     ///< 运行期帧率（可能已被自动降档）
    qint32 m_intervalMs{kDefaultFrameIntervalMs};  ///< 当前帧间隔（毫秒）
    qint32 m_slowPaintFrames{0};                   ///< 连续超预算帧数
};
}  // namespace my_dock::ui
