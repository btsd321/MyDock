/**
 * @file   SysMonWidget.hpp
 * @brief  系统监控小部件：CPU、内存、磁盘、网络四行，1 Hz 刷新。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `sysmon`：
 * - 数据来自 `win::SystemStatsSampler`（子模块 C），1 Hz 采一次；
 * - 四行内容按 `SysMonSettings` 的四个开关取舍，磁盘盘符可配；
 * - 每行前面画一个 内置图标，内存与磁盘再画一条细进度条。
 *
 * 文件前半部分是**纯函数**（字面量格式化、占位符规则、行的显示条件与位掩码），
 * 只依赖 QtCore 与 `SystemStatsSample`，因此可以脱离 GUI 直接单测；
 * 后半部分才是窗口类，它只负责把纯函数的结果画出来。
 *
 * @note
 * - `SystemStatsSampler` 保存上一次的计数器，**必须长期持有**：每次采样都新建实例会
 *   丢掉差值基准，CPU 与网络速率永远无效。本类在构造时创建一次，设置变化时只换盘符。
 * - 图标与文字颜色在 `applySkin()` / `applySettings()` / `resizeEvent()` 里换算成位图
 *   与字符串缓存，`paintContent()` 只做 `drawPixmap` / `drawText` / `fillRect`。
 * - 首次采样的 `cpuPercentValid` / `ratesValid` 为 false（契约 §7 与 SystemStats.hpp）：
 *   此时显示占位符，**不能**把 0 当成真实测量。
 *
 * @warning `paintContent()` 在绘制路径里每帧调用：禁止 IO、禁止格式化字符串、
 *          禁止创建 `QFontMetrics` / `QPixmap`。所有文本都在采样时（1 Hz）算好。
 */

#pragma once

#include <QColor>
#include <QCoreApplication>
#include <QFont>
#include <QJsonObject>
#include <QList>
#include <QPixmap>
#include <QRect>
#include <QString>
#include <QtGlobal>
#include <QtMath>
#include <array>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "win/system/SystemStats.hpp"

class QPainter;
class QResizeEvent;
class QShowEvent;

namespace my_dock::widgets
{
/// 采样与重绘周期（毫秒）：契约 §7 规定 1 Hz。
inline constexpr qint32 kSysMonRefreshIntervalMs = 1000;

/// 行的数量（CPU / 内存 / 磁盘 / 网络），也用于按行下标索引缓存数组。
inline constexpr qint32 kSysMonRowCount = 4;

/// 1 GiB（1024³）字节：内存与磁盘按它换算成 GB 文本。
inline constexpr quint64 kSysMonGigabyte = 1024ULL * 1024ULL * 1024ULL;

/// 1 MiB（1024²）字节：网络速率按它换算成 MB/s 文本。
inline constexpr quint64 kSysMonMegabyte = 1024ULL * 1024ULL;

/// 可见行掩码的「还没建过布局」哨兵：真实掩码最多用到 4 个低位，不会等于它。
inline constexpr quint32 kSysMonRowMaskUnset = 0xFFFFFFFFU;

/**
 * @brief 系统监控的四行。
 *
 * @note 数值是落盘顺序之外的**绘制顺序**，缓存数组与显示位掩码按它索引，不要重排。
 */
enum class SysMonRow : qint32
{
    Cpu = 0,     ///< CPU 占用百分比
    Memory = 1,  ///< 内存已用 / 总量
    Disk = 2,    ///< 磁盘已用 / 总量
    Network = 3  ///< 网络收发速率
};

/**
 * @brief 一行要画的内容：已算好的文本与进度。
 *
 * @note 只在采样（1 Hz）时重建，`paintContent()` 直接消费它，不再做任何格式化。
 */
struct SysMonLine
{
    SysMonRow row{SysMonRow::Cpu};  ///< 行标识，决定图标
    QString text;                   ///< 已格式化好的文本（含占位符）
    qreal progress{-1.0};           ///< 0–1 表示画进度条；负数表示该行没有进度条
};

/**
 * @brief 无效测量时显示的占位符。
 * @return em dash（契约 §7 与 SystemStats.hpp 约定的「—」）。
 */
inline QString sysMonPlaceholderText()
{
    return QStringLiteral("—");
}

/**
 * @brief 取一行的图标资源路径。
 * @param row 行标识。
 * @return `:/icons/ui/...svg` 资源路径。
 */
inline QString sysMonRowIconPath(SysMonRow row)
{
    switch (row)
    {
        case SysMonRow::Cpu:
            return QStringLiteral(":/icons/ui/cpu.svg");
        case SysMonRow::Memory:
            return QStringLiteral(":/icons/ui/device-desktop-analytics.svg");
        case SysMonRow::Disk:
            return QStringLiteral(":/icons/ui/server.svg");
        case SysMonRow::Network:
            return QStringLiteral(":/icons/ui/network.svg");
    }
    return QString();
}

/**
 * @brief 字节数 → GB 数值文本（一位小数，不含单位）。
 * @param bytes 字节数。
 * @return 形如 `"9.9"` 的文本；换算基数是 1024³（GiB），按 Windows 与任务管理器的习惯
 *         显示为 GB。
 * @note 用 `QString::number(..., 'f', 1)`：一位小数在 260 px 宽的小部件里刚好放得下
 *       两位数 GB（如 `476.9`）。
 */
inline QString sysMonGigabytesText(quint64 bytes)
{
    const qreal gigabytes = static_cast<qreal>(bytes) / static_cast<qreal>(kSysMonGigabyte);
    return QString::number(gigabytes, 'f', 1);
}

/**
 * @brief 组装「已用/总量」行文本。
 * @param usedBytes 已用字节数。
 * @param totalBytes 总量字节数。
 * @return `"9.9/31.9 GB"`；总量为 0（查询失败或盘符不存在）时返回「未知」。
 * @note 总量为 0 时不能显示成 0%，否则用户分不清「空盘」与「读不到」。
 */
inline QString sysMonUsageText(quint64 usedBytes, quint64 totalBytes)
{
    if (totalBytes == 0)
    {
        return QCoreApplication::translate("my_dock::widgets", "未知");
    }
    return QCoreApplication::translate("my_dock::widgets", "%1/%2 GB")
        .arg(sysMonGigabytesText(usedBytes), sysMonGigabytesText(totalBytes));
}

/**
 * @brief 组装网络速率文本。
 * @param rxBytesPerSecond 接收速率（字节/秒）。
 * @param txBytesPerSecond 发送速率（字节/秒）。
 * @return 形如 `"↓1.2 MB/s ↑0.3 MB/s"`。
 */
inline QString sysMonNetworkText(quint64 rxBytesPerSecond, quint64 txBytesPerSecond)
{
    const qreal receive =
        static_cast<qreal>(rxBytesPerSecond) / static_cast<qreal>(kSysMonMegabyte);
    const qreal transmit =
        static_cast<qreal>(txBytesPerSecond) / static_cast<qreal>(kSysMonMegabyte);
    return QCoreApplication::translate("my_dock::widgets", "↓%1 MB/s ↑%2 MB/s")
        .arg(QString::number(receive, 'f', 1), QString::number(transmit, 'f', 1));
}

/**
 * @brief 组装 CPU 占用文本。
 * @param percent 占用百分比，越界时夹到 0–100。
 * @return 形如 `"12%"`。
 */
inline QString sysMonCpuText(qreal percent)
{
    // 采样偶尔会给出 100.0001% 这类浮点误差值，先夹再取整
    const qreal clamped = qBound(0.0, percent, 100.0);
    return QCoreApplication::translate("my_dock::widgets", "%1%").arg(qRound(clamped));
}

/**
 * @brief 判断某一行是否被设置打开。
 * @param row 行标识。
 * @param settings 小部件设置。
 * @return 该行应当显示时返回 true。
 */
inline bool sysMonRowEnabled(SysMonRow row, const SysMonSettings& settings)
{
    switch (row)
    {
        case SysMonRow::Cpu:
            return settings.showCpu;
        case SysMonRow::Memory:
            return settings.showMemory;
        case SysMonRow::Disk:
            return settings.showDisk;
        case SysMonRow::Network:
            return settings.showNetwork;
    }
    return false;
}

/**
 * @brief 把可见行压成一个位掩码。
 * @param settings 小部件设置。
 * @return 第 i 位对应 `SysMonRow` 的第 i 个枚举值，1 表示该行可见。
 * @note 只比较「行数」会漏掉「行数相同但组合不同」（隐藏 CPU 又显示磁盘这类切换），
 *       因此窗口用它判断布局缓存是否过期。
 */
inline quint32 sysMonRowMask(const SysMonSettings& settings)
{
    quint32 mask = 0;
    for (qint32 index = 0; index < kSysMonRowCount; ++index)
    {
        const auto row = static_cast<SysMonRow>(index);
        if (sysMonRowEnabled(row, settings))
        {
            mask |= (1U << static_cast<quint32>(index));
        }
    }
    return mask;
}

/**
 * @brief 按设置与采样结果生成要画的全部行（绘制顺序固定）。
 * @param settings 小部件设置。
 * @param sample 一次采样结果。
 * @return 已启用行的列表；文本与进度都已算好。
 * @note 有效位规则：`cpuPercentValid == false` → CPU 行显示占位符；
 *       `ratesValid == false` → 网络行显示占位符；`diskTotalBytes == 0` → 磁盘行显示「未知」。
 *       内存总量为 0（查询失败）同样显示「未知」，与磁盘保持一致。
 */
inline QList<SysMonLine> buildSysMonLines(const SysMonSettings& settings,
                                          const win::SystemStatsSample& sample)
{
    QList<SysMonLine> lines;

    if (settings.showCpu)
    {
        SysMonLine line;
        line.row = SysMonRow::Cpu;
        // 首次采样与读失败时 cpuPercentValid 为 false：显示占位符，不把 0 当真实值
        line.text =
            sample.cpuPercentValid ? sysMonCpuText(sample.cpuPercent) : sysMonPlaceholderText();
        lines.append(line);
    }

    if (settings.showMemory)
    {
        SysMonLine line;
        line.row = SysMonRow::Memory;
        line.text = sysMonUsageText(sample.memoryUsedBytes, sample.memoryTotalBytes);
        if (sample.memoryTotalBytes > 0)
        {
            const qreal used = static_cast<qreal>(sample.memoryUsedBytes);
            const qreal total = static_cast<qreal>(sample.memoryTotalBytes);
            line.progress = qBound(0.0, used / total, 1.0);
        }
        lines.append(line);
    }

    if (settings.showDisk)
    {
        SysMonLine line;
        line.row = SysMonRow::Disk;
        line.text = sysMonUsageText(sample.diskUsedBytes, sample.diskTotalBytes);
        if (sample.diskTotalBytes > 0)
        {
            const qreal used = static_cast<qreal>(sample.diskUsedBytes);
            const qreal total = static_cast<qreal>(sample.diskTotalBytes);
            line.progress = qBound(0.0, used / total, 1.0);
        }
        lines.append(line);
    }

    if (settings.showNetwork)
    {
        SysMonLine line;
        line.row = SysMonRow::Network;
        // 网络速率同样有独立有效位：首次采样与读失败时显示占位符
        line.text = sample.ratesValid
                        ? sysMonNetworkText(sample.rxBytesPerSecond, sample.txBytesPerSecond)
                        : sysMonPlaceholderText();
        lines.append(line);
    }

    return lines;
}

/**
 * @brief 载入一个图标并按目标颜色着色（按设备像素比取位图）。
 * @param path 图标资源路径（SVG / PNG 均可）。
 * @param logicalSize 逻辑边长（像素）。
 * @param devicePixelRatio 目标设备的像素比。
 * @param tint 着色；无效色时不着色（保留原图颜色）。
 * @return 设备像素为 `logicalSize × devicePixelRatio`、且 DPR 已设置为
 *         `devicePixelRatio` 的位图；资源缺失或解码失败时返回空位图。
 * @note 只在缓存重建时调用（设置变化 / 换肤 / 尺寸变化 / 首次显示），**不要**放进绘制路径。
 * @warning 必须用 `QIcon::pixmap(QSize, qreal)` 这个重载：三参数版
 *          `pixmap(QSize, Mode, State)` 会自己乘一次应用 DPR，再传放大后的尺寸就会乘两次。
 */
QPixmap loadTintedIcon(const QString& path, qint32 logicalSize, qreal devicePixelRatio,
                       const QColor& tint);

/**
 * @brief 系统监控小部件窗口。
 *
 * @details
 * 继承 `WidgetWindow` 拿窗口约定（置底、拖动、锁定穿透、缩放档位、皮肤配色），
 * 只覆写 `paintContent()` / `applySettings()` / `onSkinChanged()` / `onDispose()`
 * 与两个几何相关的窗口事件钩子。
 */
class SysMonWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造窗口并绑定宿主上下文。
     * @param context 宿主上下文；生命周期必须长于本窗口（见 WidgetWindow.hpp）。
     * @note 构造函数只做成员初始化与上下文绑定；采样器是成员，随窗口创建一次并长期持有，
     *       首次采样与定时器在 `applySettings()` 里启动。
     */
    explicit SysMonWidget(WidgetContext* context);

    ~SysMonWidget() override;

    /**
     * @brief 创建函数，供 `WidgetRegistrar` 注册（见 WidgetContext.hpp）。
     * @param context 宿主上下文。
     * @return 堆上的窗口，所有权交给宿主。
     */
    static WidgetWindow* create(WidgetContext* context);

#ifdef MYDOCK_TESTING
    /**
     * @brief 取当前缓存的行（测试用）。
     * @return 已启用行的副本。
     */
    QList<SysMonLine> linesForTesting() const;

    /// @brief 1 Hz 定时器是否在跑（测试用）。
    bool timerActiveForTesting() const;

    /// @brief 已缓存且非空的图标位图数量（测试用：验证图标缓存真的建起来了）。
    qsizetype iconCountForTesting() const;

    /**
     * @brief 某一行的绘制几何是否已经按当前可见行重建过（测试用）。
     * @param row 行标识。
     * @return 该行的文本矩形非空时返回 true。
     * @note 用来抓「行数没变但组合变了、布局没重建」这类回归。
     */
    bool layoutReadyForTesting(SysMonRow row) const;

    /// @brief 强制走一次采样 + 重建（测试用，等价于定时器到期）。
    void refreshForTesting();
#endif

protected:
    /// @brief 解析设置、重建布局，并在第一次调用时启动 1 Hz 定时器。
    void applySettings(const QJsonObject& settings) override;

    /// @brief 换肤后重建与皮肤相关的颜色缓存（图标位图同时重着色）。
    void onSkinChanged(const render::SkinSpec& skin) override;

    /// @brief 卸载：停掉定时器（客户端不再持有任何外部资源）。
    void onDispose() override;

    /**
     * @brief 绘制四行内容（每帧在绘制路径里调用）。
     * @param painter 画笔，坐标系是窗口坐标。
     * @param contentRect 内容区矩形。
     * @warning 只做 `drawPixmap` / `drawText` / `fillRect`：文本与几何都是缓存。
     */
    void paintContent(QPainter& painter, const QRect& contentRect) override;

    /// @brief 尺寸变化后重算行几何与图标位图。
    void resizeEvent(QResizeEvent* event) override;

    /// @brief 显示后补齐一次图标位图（首次显示时 DPR 才稳定）。
    void showEvent(QShowEvent* event) override;

private:
    /**
     * @brief 单行的绘制几何（窗口坐标）。
     *
     * @note 在 `rebuildGeometry()` 里按内容区与行数算好，绘制路径只读它。
     */
    struct RowLayout
    {
        QPoint iconTopLeft;  ///< 图标左上角
        QRect textRect;      ///< 文本矩形
        QRect barRect;       ///< 进度条矩形（整条，不是已填充部分）
    };

    /**
     * @brief 采一次样并重建文本缓存。
     * @note 采样是同步的只读 Win32 查询（百微秒量级，见 SystemStats.hpp），
     *       因此在 GUI 线程按 1 Hz 调用没有问题；可见行组合变化时顺带重建几何。
     */
    void refreshSample();

    /// @brief 1 Hz 定时器的回调：采样后请求重绘。
    void onTick();

    /// @brief 按当前内容区与可见行重算行几何（含字号）。
    void rebuildGeometry();

    /// @brief 按当前文字色与行高重建图标位图缓存。
    void rebuildIcons();

    win::SystemStatsSampler m_sampler;              ///< 系统统计采样器：构造一次，长期持有差值基准
    SysMonSettings m_settings;                      ///< 当前设置
    QList<SysMonLine> m_lines;                      ///< 当前要画的行（采样时重建）
    quint32 m_visibleRowMask{kSysMonRowMaskUnset};  ///< 上次重建几何时可见行的位掩码
    WidgetTimerId m_timerId{0};                     ///< 1 Hz 定时器句柄；0 表示未注册
    bool m_disposed{false};                         ///< 是否已卸载（定时器与采样都停掉）

    QFont m_font;                                        ///< 文本字体（按预算预折算）
    QColor m_textColor;                                  ///< 文本色（已按皮肤透明度折算）
    QColor m_trackColor;                                 ///< 进度条底色（降低 Alpha 的文字色）
    QColor m_barColor;                                   ///< 进度条填充色
    std::array<RowLayout, kSysMonRowCount> m_layouts{};  ///< 按行下标索引的绘制几何
    std::array<QPixmap, kSysMonRowCount> m_icons{};      ///< 按行下标索引的图标位图
    qint32 m_iconSize{0};                                ///< 图标边长（逻辑像素），0 表示还没算过
};
}  // namespace my_dock::widgets
