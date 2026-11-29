/**
 * @file   WeatherWidget.hpp
 * @brief  天气小部件：当前天气 + 3 天预报、定位优先级链、Open-Meteo 署名与失败显示。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `weather` 一行与 §8「天气与定位」的完整落地：
 * - 显示：当前天气图标（`:/icons/ui/<iconName>.svg`）、温度、天气文案、湿度 / 风速、
 *   3 天预报（最高 / 最低）、地点名；底部**固定**显示 `weatherAttributionText()`，
 *   点击用 `QDesktopServices::openUrl()` 打开 `weatherAttributionUrl()`；
 * - 定位优先级（§8）：`settings.location` 非空时由 `WeatherClient` 自己解析（城市名走地理编码、
 *   `"纬度,经度"` 直接解析）→ 否则 `IpLocator::locate()` → IP 失败时弹窗说明用途并
 *   `SystemLocation::requestLocation()` → 都失败只显示 `cloud-question`；
 * - 失败（断网、超时、接口错误、定位失败）**不显示上次缓存的数据**，只显示未知图标；
 * - 只有存在天气实例时才联网：客户端在构造完成后的第一个事件循环轮次里 `setEnabled(true)`，
 *   `onDispose()` 里 `setEnabled(false)`（契约 §8「移除最后一个天气实例后停止全部请求」）。
 *
 * **每个天气实例各建一个 `WeatherClient`**（本类独占持有）。这与契约的字面要求兼容，代价是
 * 同一台机器上开两个天气小部件就会有两条刷新链、请求数翻倍（免费层限额下仍然可接受：
 * 30 分钟一次 × 2）。之所以不共享：`WeatherClient` 的 `setCoordinates()` / `setSettings()`
 * 是实例级状态，共享就需要引入引用计数与「谁的地点是最终地点」的仲裁，M6 不值得为它
 * 增加一个全局单例；如果后续要做，把 `WeatherClient` 提到宿主层、小部件只订阅快照即可。
 *
 * @note
 * - 构造只做准备（不建网络客户端、不发请求）：`applySettings()` 里记录设置，
 *   真正激活在 `ctx->setTimeout(1, …)` 的回调里。这样「用例先注入端点再激活」可以保证
 *   一次请求都不会发到外网，宿主也不会在构造期做重活。
 * - 网络访问只经 `WeatherClient` / `HttpIpLocator`（内部用 `QNetworkAccessManager`），
 *   本类自己不创建网络管理器（契约 §8 与 `scripts/offline-check.ps1` 的白名单）。
 * - 系统定位被拒绝后不再弹窗（`SystemLocation::isDenied()`），重新申请的入口是
 *   「点击未知天气图标」：点一次会 `forgetConsent()` 并重走一遍定位链（契约 §8 第 3 条
 *   的「用户可在小部件设置里重新开启」在没有小部件设置界面时的等价入口）。
 * - 未打包的桌面程序不会有系统定位权限弹窗（见 W 的报告），所以「说明用途」的对话框
 *   由本类自己弹，文案明确「只用于显示本地天气，不会上传位置」。
 *
 * @warning `paintContent()` 每帧调用：图标位图与字体都在 `updateCachedStyle()` /
 *          `rebuildIconCache()` 里预加载，绘制路径里不做 IO、不解析 SVG。
 */

#pragma once

#include <QColor>
#include <QFont>
#include <QJsonObject>
#include <QList>
#include <QPixmap>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QtGlobal>
#include <memory>

#include "widgets/host/IpLocator.hpp"
#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "win/system/SystemLocation.hpp"

class QEvent;
class QPainter;
class QResizeEvent;

namespace my_dock::widgets
{
/// 天气图标在 scale = 100 时的绘制边长（逻辑像素）。
inline constexpr qint32 kWeatherIconSize = 48;

/// 文本行高在 scale = 100 时的值（逻辑像素）。
inline constexpr qint32 kWeatherLineHeight = 16;

/// 3 天预报的列数（契约 §7）。
inline constexpr qint32 kWeatherForecastColumns = 3;

/// 底部提示的显示时长（毫秒）。
inline constexpr qint32 kWeatherStatusVisibleMs = 4000;

/**
 * @brief 拼一个天气图标的资源路径。
 * @param iconName 图标名（`sun` / `cloud-rain` / `cloud-question` …）。
 * @return `:/icons/ui/<iconName>.svg`；图标名为空时返回未知天气图标的路径。
 * @note 只拼路径，不加载：加载只有 `rebuildIconCache()` 一处，绘制路径里不碰资源。
 */
QString weatherIconResourcePath(QStringView iconName);

/**
 * @brief 把摄氏度格式化成界面文本。
 * @param celsius 摄氏温度。
 * @return 形如 `21°` 的文本；非有限数返回 `--`。
 */
QString formatTemperature(qreal celsius);

/**
 * @brief 把最高 / 最低气温格式化成一天预报里的文本。
 * @param maxCelsius 最高气温。
 * @param minCelsius 最低气温。
 * @return 形如 `23°/13°` 的文本。
 */
QString formatTemperatureRange(qreal maxCelsius, qreal minCelsius);

/**
 * @brief 天气小部件各区域的矩形（窗口内容区坐标）。
 */
struct WeatherLayout
{
    QRect iconRect;         ///< 当前天气图标
    QRect temperatureRect;  ///< 温度（大字）
    QRect conditionRect;    ///< 天气文案
    QRect placeRect;        ///< 地点名
    QRect detailRect;       ///< 湿度 / 风速
    QRect forecastRect;     ///< 3 天预报整块
    QRect attributionRect;  ///< 底部署名（点击打开官网）
};

/**
 * @brief 按内容区与缩放档位算天气布局。
 * @param content 内容区矩形（`contentRect()`，窗口坐标）。
 * @param scalePercent 缩放档位（50–200）。
 * @return 各区域矩形，与 `content` **同一坐标系**；内容区过小时可能互相重叠，但不会越界。
 * @note 纯算术：绘制与点击命中共用同一份结果，署名链接的点击区域不会与实际绘制错位。
 *       `onClicked()` 收到的是内容区相对坐标，命中前要先加上 `contentRect().topLeft()`。
 */
WeatherLayout computeWeatherLayout(const QRect& content, qint32 scalePercent);

/**
 * @brief 第 `index` 天预报在图块内的列矩形。
 * @param forecastRect 预报整块。
 * @param index 列下标（0 开始）。
 * @param count 列数；为 0 时返回空矩形。
 * @return 列矩形。
 */
QRect weatherForecastColumn(const QRect& forecastRect, qsizetype index, qsizetype count);

/**
 * @brief 系统定位来源的抽象（生产实现包装 `win::SystemLocation`）。
 *
 * @details
 * E3 需要「IP 定位失败 → 申请系统定位」，而 `win::SystemLocation` 直接调用 WinRT，
 * 单测里不可能真的去申请 Windows 定位权限。把这四件事抽成接口后：
 * - 生产代码用 `WinSystemLocationSource`（包装 `win::SystemLocation`，见 .cpp）；
 * - 用例注入一个假实现，用 `locationResolved` / `locationFailed` 驱动整条链路，
 *   既不碰 WinRT，也不需要真实桌面。
 *
 * @note 全部方法只在 GUI 线程调用；一次 `requestLocation()` 最多对应一个结果信号。
 */
class SystemLocationSource : public QObject
{
    Q_OBJECT

public:
    /// @brief 构造接口对象。
    explicit SystemLocationSource(QObject* parent = nullptr);

    /// @brief 析构。
    ~SystemLocationSource() override;

    /// @brief 是否已记住拒绝（拒绝后不再弹窗）。
    virtual bool isDenied() const = 0;

    /// @brief 是否有在途请求。
    virtual bool isBusy() const = 0;

    /// @brief 申请权限并取一次坐标；结果经信号回来。
    virtual void requestLocation() = 0;

    /// @brief 取消在途请求（不发信号）。
    virtual void cancel() = 0;

    /// @brief 忘记之前的拒绝，允许下次重新申请。
    virtual void forgetConsent() = 0;

    /**
     * @brief 记住「用户在说明用途的对话框里拒绝了」。
     * @return 落盘成功返回 true。
     */
    virtual bool rememberDenied() = 0;

signals:
    /**
     * @brief 定位成功。
     * @param position 坐标；`valid` 恒为 true。
     */
    void locationResolved(const my_dock::win::SystemPosition& position);

    /**
     * @brief 定位失败。
     * @param access 失败时的许可状态。
     * @param message 面向用户的原因。
     */
    void locationFailed(my_dock::win::LocationAccess access, const QString& message);
};

/**
 * @brief 天气小部件窗口。
 *
 * @note 本类**不是** `final`：用例需要覆写 `confirmLocationConsent()` 与 `openExternalUrl()`
 *       才能在无桌面环境下验证定位授权与署名点击，两者都不弹真实对话框 / 不打开浏览器。
 */
class WeatherWidget : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造并绑定上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口。
     */
    explicit WeatherWidget(WidgetContext* context);

    /// @brief 析构：停掉客户端，保证不再发请求。
    ~WeatherWidget() override;

    /**
     * @brief 工厂创建函数（`WidgetRegistrar` 用）。
     * @param context 宿主上下文。
     * @return 堆上的窗口，所有权交给宿主。
     */
    static WidgetWindow* create(WidgetContext* context);

    /**
     * @brief 替换端点配置（用例指向本地假服务；将来宿主共享端点时也可以用它）。
     * @param endpoints 端点与超时配置。
     * @note 客户端已建好时按新端点重建并保持启用状态，因此必须在激活前调用，
     *       否则会先向默认端点发一次请求。
     */
    void setEndpoints(const WeatherEndpoints& endpoints);

    /**
     * @brief 注入 IP 定位实现。
     * @param locator 定位实现（不接管所有权）；传 nullptr 表示恢复自建 `HttpIpLocator`。
     */
    void setIpLocator(IpLocator* locator);

    /**
     * @brief 注入系统定位实现。
     * @param source 定位来源（不接管所有权）；传 nullptr 表示恢复自建
     *               `WinSystemLocationSource`。
     */
    void setSystemLocationSource(SystemLocationSource* source);

    /// @brief 当前快照（诊断与用例断言用）；没有客户端时是未知天气快照。
    WeatherSnapshot currentSnapshot() const;

    /// @brief 当前快照的图标名（诊断与用例断言用）。
    QString currentIconName() const;

    /// @brief 底部提示文本；空串表示没有提示。
    QString statusText() const;

    /// @brief 天气客户端是否已启用（`onDispose()` 之后必须是 false）。
    bool isClientEnabled() const;

    /**
     * @brief 立即作废内存缓存并重取一次。
     * @note 自动刷新到点由 `WeatherClient` 自己排定；本方法给宿主或用户主动刷新用，
     *       用例也用它驱动「新一轮定位」以验证拒绝之后不再弹窗。
     */
    void refreshNow();

protected:
    void paintContent(QPainter& painter, const QRect& contentRect) override;
    void onClicked(const QPoint& contentPos) override;
    void applySettings(const QJsonObject& settings) override;
    void onSkinChanged(const render::SkinSpec& skin) override;
    void onDispose() override;
    void resizeEvent(QResizeEvent* event) override;

    /**
     * @brief 询问用户是否允许使用定位（契约 §8 第 3 条「弹窗说明用途」）。
     * @return 用户同意返回 true。
     * @note 默认实现弹一个 `QMessageBox`，文案明确「只用于显示本地天气，不会上传位置」；
     *       用例覆写它，避免在无桌面环境里弹真实对话框。
     */
    virtual bool confirmLocationConsent();

    /**
     * @brief 打开外部链接（署名点击）。
     * @param url 目标地址。
     * @note 默认用 `QDesktopServices::openUrl()`；用例覆写它并记录调用，不会真的开浏览器。
     */
    virtual void openExternalUrl(const QUrl& url);

private:
    /**
     * @brief 激活：建客户端、应用设置并启用（构造完成后的第一个事件循环轮次里调用）。
     */
    void activate();

    /**
     * @brief 按需创建 `WeatherClient` 并接好信号。
     */
    void ensureClient();

    /**
     * @brief 按需创建 IP 定位实现并接好信号。
     */
    void ensureIpLocator();

    /**
     * @brief 按需创建系统定位实现并接好信号。
     */
    void ensureSystemLocation();

    /**
     * @brief 客户端报告「还没有地点」时重走定位链：手动地点 → IP → 系统定位。
     */
    void onLocationRequired();

    /**
     * @brief 发起一次 IP 定位。
     */
    void startIpLocate();

    /**
     * @brief 申请系统定位（必要时先弹说明用途的对话框）。
     */
    void requestSystemLocation();

    /**
     * @brief 用户点击未知天气图标时的重新申请入口。
     */
    void retryLocation();

    /**
     * @brief IP 定位成功：把坐标交给客户端。
     * @param location 定位结果。
     */
    void onIpResolved(const my_dock::widgets::IpLocation& location);

    /**
     * @brief IP 定位失败：转去申请系统定位。
     * @param error 失败分类。
     * @param detail 细节文本。
     */
    void onIpFailed(my_dock::widgets::IpLocateError error, const QString& detail);

    /**
     * @brief 系统定位成功：把坐标交给客户端。
     * @param position 坐标。
     */
    void onSystemResolved(const my_dock::win::SystemPosition& position);

    /**
     * @brief 系统定位失败：只显示未知天气，不保留旧数据。
     * @param access 失败时的许可状态。
     * @param message 面向用户的原因。
     */
    void onSystemFailed(my_dock::win::LocationAccess access, const QString& message);

    /**
     * @brief 快照变化：保存快照、重排文字与图标缓存并重绘。
     * @param snapshot 最新快照。
     */
    void onSnapshotChanged(const my_dock::widgets::WeatherSnapshot& snapshot);

    /**
     * @brief 按当前快照重建绘制用的文字与图标缓存（绘制路径之外调用）。
     * @note 文字与图标都在这里准备好，`paintContent()` 只贴缓存。
     */
    void rebuildFromSnapshot();

    /**
     * @brief 按当前皮肤与缩放档位刷新缓存字体与图标尺寸（绘制路径之外调用）。
     */
    void updateCachedStyle();

    /**
     * @brief 显示一行底部提示，`kWeatherStatusVisibleMs` 后自动清除。
     * @param text 提示文本；空串表示立即清除。
     */
    void showStatus(QStringView text);

    /**
     * @brief 取指定图标名的位图（已按当前档位缩放并染色）。
     * @param iconName 图标名。
     * @param extent 目标边长（像素）。
     * @return 位图；资源缺失（例如没部署 Qt SVG 插件）时返回空位图，由绘制层退回自绘图形。
     */
    QPixmap loadIcon(QStringView iconName, qint32 extent) const;

    /**
     * @brief 一天预报的绘制缓存：日期文本、最高/最低文本与图标位图。
     */
    struct WeatherForecastRow
    {
        QString dateText;   ///< 日期，形如 `11/20`
        QString rangeText;  ///< 最高/最低，形如 `23°/13°`
        QString iconName;   ///< 图标名（图标位图缺失时按它自绘）
        QPixmap icon;       ///< 图标位图；资源缺失时为空
    };

    /// 当前设置（`refreshMinutes` 已由客户端夹取）
    WeatherSettings m_settings;
    /// 端点配置（激活前可注入）
    WeatherEndpoints m_endpoints;
    /// 天气客户端（独占；卸载后保留对象只为查询启用状态）
    std::unique_ptr<WeatherClient> m_client;
    /// IP 定位实现（注入时不持有）
    IpLocator* m_ipLocator{nullptr};
    /// 自建的 IP 定位实现
    std::unique_ptr<IpLocator> m_ownedIpLocator;
    /// 系统定位实现（注入时不持有）
    SystemLocationSource* m_systemLocation{nullptr};
    /// 自建的系统定位实现
    std::unique_ptr<SystemLocationSource> m_ownedSystemLocation;
    /// 最近一次发布的快照
    WeatherSnapshot m_snapshot;
    /// 当前天气图标位图
    QPixmap m_currentIcon;
    /// 3 天预报的绘制缓存
    QList<WeatherForecastRow> m_forecastRows;
    /// 温度文本（绘制路径只贴缓存）
    QString m_temperatureText;
    /// 天气文案
    QString m_conditionText;
    /// 地点名
    QString m_placeText;
    /// 湿度 / 风速文本
    QString m_detailText;
    /// 底部提示文本
    QString m_statusText;
    /// 提示定时器句柄；0 表示没有排定的清除
    WidgetTimerId m_statusTimer{0};
    /// 是否已经激活（客户端已建好并启用）
    bool m_active{false};
    /// 是否已经在等激活回调，避免重复排定
    bool m_activationPending{false};
    /// 本次运行内用户是否已在对话框里同意过定位（同意过就不再重复弹窗）
    bool m_consentGranted{false};
    /// 本次运行内用户是否已在对话框里拒绝过（拒绝后不再弹窗）
    bool m_userDeclined{false};
    /// 是否已经因为「图标资源缺失」记过一次 warning
    bool m_iconWarningLogged{false};
    /// 温度字体（大字）
    QFont m_temperatureFont;
    /// 天气预报与详情的正文字体
    QFont m_bodyFont;
    /// 地点、署名与提示的较小字体
    QFont m_hintFont;
};
}  // namespace my_dock::widgets
