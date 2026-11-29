/**
 * @file   BatteryWidget.hpp
 * @brief  电池小部件：电量、充电状态、剩余时间与电量条，以及可无 GUI 单测的文案映射。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `battery`：电量百分比、充电状态、剩余时间，
 * 数据来自 `src/win/system/PowerStatus.hpp`，刷新节奏为「30 秒 + 收到 `WM_POWERBROADCAST`
 * 立即刷新」。
 * - **纯逻辑**：`buildBatteryDisplay()` 把一次 `PowerStatusSample` 换算成界面文案，
 *   哨兵值语义（`percent == -1`、`secondsRemaining == -1`、充电中恒为 -1、无电池）全部在这里
 *   落地，用例用 `mapSystemPowerStatus()` 构造输入即可，不依赖宿主有没有电池。
 * - **窗口**：继承 `WidgetWindow`，只覆写 `paintContent()` / `applySettings()` /
 *   `onDispose()` 与 `resizeEvent()`。文案、字体、基线与电量条矩形都在
 *   `refreshDisplay()` / `rebuildLayout()` 里算好缓存。
 *
 * @note
 * - 定时器是 `ctx->setInterval(30s)`（宿主托管），电源广播由 `PowerStatusWatcher` 提供，
 *   两者同时存在：广播负责「插拔电源/电量跳变立即反映」，定时器负责没有广播时的兜底。
 * - **两条刷新路径共用同一份最新采样**（`m_lastSample`）：定时器与广播都写它，改设置时
 *   也从它重绘。否则用户切一下 `showTime`，界面会被监听器里那份旧缓存（`start()` 那一刻
 *   或上一条广播）覆盖回去。
 * - 无电池机器上只显示「已接通电源」：不画百分比、不画电量条，也不会出现 0%。
 *
 * @warning `paintContent()` 在绘制路径里每帧调用：不要在里面拼文案或构造 `QFont`；
 *          缓存过期时只画占位文案，并把重建排到事件循环里。
 */

#pragma once

#include <QJsonObject>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/WidgetItemStyle.hpp"
#include "win/system/PowerStatus.hpp"

class QPainter;
class QResizeEvent;

namespace my_dock::widgets
{
/// 低电量阈值（百分比）：低于它把电量条换成警示色。
inline constexpr qint32 kBatteryLowPercent = 20;

/**
 * @brief 电池小部件的界面文案缓存。
 */
struct BatteryDisplay
{
    QString percentText;     ///< 电量文本（`83%`）；未知为 `--`，无电池为空串
    QString stateText;       ///< 充电状态文案（充电中 / 使用电池 / 已接通电源）
    QString timeText;        ///< 剩余时间（`h:mm`）；未知为 `--`，未启用或无电池为空串
    bool showBar{false};     ///< 是否有可用电量可以画电量条
    qint32 barPercent{0};    ///< 电量条填充百分比 0–100（已截断）
    bool lowBattery{false};  ///< 是否低电量（`< kBatteryLowPercent`）
};

/**
 * @brief 把一次电源采样换算成界面文案。
 * @param sample 电源状态采样（`hasBattery == false` 表示台式机，`-1` 表示未知）。
 * @param showTime 是否显示剩余时间（设置项 `showTime`）。
 * @return 文案缓存；无电池时只有 `stateText`，电量与时间字段留空。
 * @note 纯函数：不调用任何 API、不依赖宿主硬件，可确定性单测。
 */
BatteryDisplay buildBatteryDisplay(const win::PowerStatusSample& sample, bool showTime);

/**
 * @brief 取充电状态文案。
 * @param sample 电源状态采样。
 * @return 充电中 / 使用电池 / 已接通电源。
 * @note 优先级：无电池 → 充电中 → 已接通电源 → 使用电池。
 */
QString batteryStateText(const win::PowerStatusSample& sample);

/**
 * @brief 把剩余秒数格式化成 `h:mm`。
 * @param secondsRemaining 剩余秒数；`-1` 表示未知。
 * @return `h:mm` 文本；未知返回 `--`。
 * @note 纯函数。小时不补零（`1:05`），分钟恒补两位。
 */
QString formatBatteryRemaining(qint32 secondsRemaining);

/**
 * @brief 电池小部件窗口。
 */
class BatteryWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造电池小部件并绑定宿主上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口（契约 §10.4）。
     * @note 构造函数不安装事件过滤器也不开定时器：那是 `applySettings()` 里的事。
     */
    explicit BatteryWidget(WidgetContext* context);

    /**
     * @brief 注册用工厂：返回堆上的实例窗口，所有权交给宿主。
     * @param context 宿主上下文。
     * @return 新窗口；`context` 为空时也能构造，只是不注册定时器与监听器。
     */
    static WidgetWindow* create(WidgetContext* context);

#ifdef MYDOCK_TESTING
    /**
     * @brief 是否正在监听 `WM_POWERBROADCAST`（用例断言卸载后已停止）。
     * @return 已安装原生事件过滤器返回 true。
     * @note 仅测试目标可见；生产代码没有这个宏，误用会直接编译失败。
     */
    bool isWatchingPower() const;

    /**
     * @brief 注入一次电源采样，走与真实采样完全相同的刷新链路。
     * @param sample 采样；有电池的排版（百分比、状态、剩余时间、电量条）因此能在
     *               没有电池的机器上被用例与截图验证。
     * @note 仅测试目标可见；不影响真实采样，下一次定时器或广播会覆盖它。
     */
    void applySampleForTesting(const win::PowerStatusSample& sample);

    /**
     * @brief 当前文案缓存。
     * @return 最近一次刷新算出的文案；用例用来断言「改设置后仍是最新采样」。
     * @note 仅测试目标可见。
     */
    BatteryDisplay displayForTesting() const;
#endif

protected:
    /**
     * @brief 解析设置、安装电源监听、重设定时器并用最新采样刷新文案。
     * @param settings 已归一化的设置对象。
     * @note 卸载之后到达的设置直接丢弃（`dispose()` 与 `teardown()` 之间宿主仍可能推送）。
     */
    void applySettings(const QJsonObject& settings) override;

    /// @brief 卸载：停掉电源监听、30 秒定时器与待执行的重建（宿主也会统一回收定时器）。
    void onDispose() override;

    /**
     * @brief 绘制百分比、状态、剩余时间与电量条。
     * @param painter 已设置抗锯齿的画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形。
     * @warning 缓存与内容区不一致时只画占位文案，不在这里重建缓存。
     */
    void paintContent(QPainter& painter, const QRect& contentRect) override;

    /**
     * @brief 尺寸变化（缩放档位切换）：重建字体、基线与电量条矩形。
     * @param event 尺寸变化事件，交给基类先处理。
     */
    void resizeEvent(QResizeEvent* event) override;

private:
    /// @brief 按当前内容区与文案重建字体、基线与电量条矩形。
    void rebuildLayout();

    /**
     * @brief 用新的电源采样刷新文案缓存并请求重绘。
     * @param sample 最新电源采样。
     * @note 这是**唯一**的采样入口：定时器、电源广播、`applySettings()` 都走它，
     *       并在这里把采样记进 `m_lastSample`，保证两条刷新路径同源。
     *       卸载之后到达的采样直接丢弃（广播与定时器可能比 `dispose()` 晚一拍）。
     */
    void refreshDisplay(const win::PowerStatusSample& sample);

    /// @brief 安装电源广播监听（幂等；没有 QCoreApplication 时静默跳过，靠 30 秒轮询兜底）。
    void startWatcher();

    /**
     * @brief 把缓存重建推迟到事件循环里（不阻塞当前这一帧）。
     * @note 绘制路径发现缓存与内容区不一致时调用；已排队时重复调用无副作用。
     */
    void scheduleLayoutRebuild();

    /// @brief 取消已排队的重建（卸载时调用）。
    void cancelLayoutRebuild();

    /// @brief 停掉旧句柄并重新登记 30 秒周期定时器。
    void restartTimer();

    /// @brief 停止并释放当前定时器句柄。
    void stopTimer();

    /**
     * @brief 收到 `WM_POWERBROADCAST` 后的采样回调。
     * @param status 监听器重新采样得到的状态。
     */
    void onPowerChanged(const win::PowerStatusSample& status);

    BatterySettings m_settings;           ///< 当前设置（是否显示剩余时间）
    win::PowerStatusWatcher m_watcher;    ///< 电源广播监听器（值成员，析构自动停止）
    win::PowerStatusSample m_lastSample;  ///< 最近一次生效的采样（两条刷新路径共用）
    WidgetTimerId m_timerId{0};           ///< 30 秒兜底定时器句柄，0 表示没有
    WidgetTimerId m_rebuildHandle{0};     ///< 已排队的布局重建句柄，0 表示没有
    BatteryDisplay m_display;             ///< 文案缓存
    FittedText m_percentFit;              ///< 百分比字体与度量
    FittedText m_stateFit;                ///< 状态文案字体与度量
    FittedText m_timeFit;                 ///< 剩余时间字体与度量
    QRectF m_barRect;                     ///< 电量条矩形（窗口坐标）；无电量时为空
    QRect m_layoutContent;                ///< 上次重建缓存时的内容区，用于发现缓存过期
    qreal m_percentBaseline{0.0};         ///< 百分比基线 y（窗口坐标）
    qreal m_stateBaseline{0.0};           ///< 状态文案基线 y（窗口坐标）
    qreal m_timeBaseline{0.0};            ///< 剩余时间基线 y（窗口坐标）
};
}  // namespace my_dock::widgets
