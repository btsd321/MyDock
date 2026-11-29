/**
 * @file   SystemStats.hpp
 * @brief  系统监控数据源：CPU、内存、磁盘与网络速率的差值采样。
 *
 * @details
 * `sysmon` 小部件的数据来源（契约 [docs/widget-host.md] §7）：
 * - CPU 用 `GetSystemTimes` 的 idle / kernel / user 累计时间两次采样差值；
 * - 内存用 `GlobalMemoryStatusEx`；
 * - 磁盘用 `GetDiskFreeSpaceExW`，盘符可配；
 * - 网络用 `GetIfTable2` 汇总「非回环、operational up」接口的收发字节，
 *   **按接口（`InterfaceLuid`）各自保存基线**、逐接口求差再求和，最后除以真实经过的秒数。
 *
 * 逐接口求差而不是「每次把总量相减」的原因：网卡集合会变（插拔网卡、开 VPN），
 * 总量相减会把「新接口自插入以来的累计字节」算成这一秒的流量，出现几十 MB/s 的假尖峰；
 * 逐接口求差时新接口首次只贡献 0，消失的接口直接丢弃基线。
 *
 * 采样只做同步的只读查询，单次在百微秒量级，可以直接在 GUI 线程按 1 Hz 调用。
 *
 * @note
 * **四个有效位各管一件事**，调用方按位显示占位符，不能把 0 当成真实测量：
 * - `cpuPercentValid` → `cpuPercent`：首次采样、`GetSystemTimes` 失败、计数器回退，
 *   或两次成功读取的间隔超过 `2 × kExpectedSampleIntervalMs` 时为 false；
 * - `ratesValid` → `rxBytesPerSecond` / `txBytesPerSecond`：首次采样、`GetIfTable2` 失败、
 *   或两次成功读取的间隔超过 `2 × kExpectedSampleIntervalMs` 时为 false；
 * - `memoryValid` → 两个内存字段：`GlobalMemoryStatusEx` 失败时为 false；
 * - `diskValid` → 两个磁盘字段：盘符为空（未配置）或盘符不存在时为 false。
 *
 * 两个差值量都有「长暂停」保护：小部件停刷（隐藏、系统睡眠）后恢复的第一帧只更新基线，
 * 对应有效位为 false，不会把停刷期间的平均值当成当前一帧；紧接着的第二帧就恢复正常。
 *
 * 单接口计数器回退（回绕 / 网卡重置）**不**会让 `ratesValid` 变 false：该接口本次按 0 计，
 * 其余接口照常累加。
 *
 * - 同一个采样器**不能被多个线程同时使用**，内部保存上一次的计数器与计时器。
 * - 任何 Win32 调用失败都只记一次日志（错误文本变化时才再记，避免 1 Hz 刷屏），
 *   返回结构保持有效（其余字段照常填），不抛异常、不返回空指针。
 * - 过滤规则严格照契约：只排除回环与非 up 接口。**虚拟网卡（VPN、Hyper-V、蓝牙共享）
 *   会被计入**，因为它们同样是真实流量；若小部件想只显示物理网卡，需要调用方另做过滤，
 *   这属于对契约的偏离，本模块不自作主张。
 *
 * @warning 盘符不存在（例如可移动盘已被拔出）时 `diskValid` 为 false，
 *          调用方要按「未知」显示，不要显示成 0% 占用。
 */
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/// 采样节奏的预期间隔（毫秒）：小部件按 1 Hz 调用，也是「长暂停」判定的基准。
inline constexpr qint32 kExpectedSampleIntervalMs = 1000;

/**
 * @brief 一个网络接口的累计收发字节数。
 */
struct InterfaceOctets
{
    quint64 rx{0};  ///< 累计接收字节数
    quint64 tx{0};  ///< 累计发送字节数
};

/**
 * @brief 逐接口求差再求和。
 * @param previous 上次采样时各接口的累计值，键为 `InterfaceLuid`。
 * @param current 本次采样时各接口的累计值。
 * @param rxDelta 输出接收字节差；函数内部先清零再累加。
 * @param txDelta 输出发送字节差；函数内部先清零再累加。
 * @note 本次新出现的接口没有基线，本次按 0 计（否则会把「自插入以来的累计字节」当成一帧流量）；
 *       上次有、本次消失的接口直接丢弃，不参与求和；单接口计数器回退时该接口按 0 计。
 *       导出成独立函数是为了让这条规则可以脱离 Win32 与真实网卡直接单测。
 */
void interfaceOctetDeltas(const QHash<quint64, InterfaceOctets>& previous,
                          const QHash<quint64, InterfaceOctets>& current, quint64& rxDelta,
                          quint64& txDelta);

/**
 * @brief 一次系统统计采样的结果。
 *
 * @note 字节数一律用 `quint64`：64 位系统上物理内存与磁盘容量都会超过 4 GiB。
 */
struct SystemStatsSample
{
    qreal cpuPercent{0.0};        ///< CPU 占用百分比 0–100；无效时为 0，见 cpuPercentValid
    quint64 memoryUsedBytes{0};   ///< 已用物理内存（字节）；无效时为 0
    quint64 memoryTotalBytes{0};  ///< 物理内存总量（字节）；无效时为 0
    quint64 diskUsedBytes{0};     ///< 配置磁盘的已用空间（字节）；无效时为 0
    quint64 diskTotalBytes{0};    ///< 配置磁盘的容量（字节）；无效时为 0
    quint64 rxBytesPerSecond{0};  ///< 网络接收速率（字节/秒），所有活动接口合计
    quint64 txBytesPerSecond{0};  ///< 网络发送速率（字节/秒），所有活动接口合计
    bool cpuPercentValid{false};  ///< cpuPercent 是否为真实测量
    bool ratesValid{false};       ///< 两个网络速率是否为真实测量
    bool memoryValid{false};      ///< 两个内存字段是否可信（查询失败时为 false）
    bool diskValid{false};        ///< 两个磁盘字段是否可信（未配置磁盘或盘符不存在时为 false）
};

/**
 * @brief 系统统计采样器：保存上一次的计数器，按需产出差值。
 *
 * @note 典型用法是每秒调用一次 `sample()`，用它返回的同一份结果刷新整个小部件；
 *       不要在绘制路径里创建新实例，否则每次都会丢掉差值基准。小部件停刷（隐藏、睡眠）
 *       之后重新开始时，第一次采样只更新基线，速率位为 false，不会把停刷期间的平均值
 *       当成瞬时速率。
 */
class SystemStatsSampler
{
public:
    /**
     * @brief 构造采样器并启动网络速率的计时基准。
     * @param disk 要统计占用的盘符或路径，例如 `"C:"`；空串表示不统计磁盘
     *             （此时 `diskUsedBytes` 与 `diskTotalBytes` 恒为 0、`diskValid` 为 false）。
     */
    explicit SystemStatsSampler(QString disk = QStringLiteral("C:"));

    Q_DISABLE_COPY(SystemStatsSampler)

    /**
     * @brief 采一次样。
     * @return 本次结果；Win32 调用失败的字段按上文语义退化为 0 且对应有效位为 false。
     * @note 首次调用固定返回 `cpuPercent == 0`、速率为 0、`cpuPercentValid` 与 `ratesValid`
     *       都是 false；内存与磁盘是绝对量，首次调用就有有效值。
     */
    SystemStatsSample sample();

    /**
     * @brief 取当前配置的盘符。
     * @return 盘符原文（构造或 setDisk 时传入的值）。
     */
    QString disk() const;

    /**
     * @brief 更换统计的盘符或路径，下一次采样生效。
     * @param disk 盘符或路径；空串表示不统计磁盘。
     */
    void setDisk(const QString& disk);

private:
    QString m_disk;                ///< 要统计的盘符或路径，空串表示跳过磁盘项
    QElapsedTimer m_networkClock;  ///< 网络速率的计时基准，仅在网络读成功时重启
    QElapsedTimer m_cpuClock;      ///< CPU 差值的计时基准，仅在 CPU 读成功时重启
    QHash<quint64, InterfaceOctets> m_previousInterfaces;  ///< 上次采样的逐接口累计值
    QString m_lastMemoryError;                             ///< 上次记过的内存错误，用于抑制重复日志
    QString m_lastDiskError;                               ///< 上次记过的磁盘错误，用于抑制重复日志
    QString m_lastCpuError;            ///< 上次记过的 CPU 错误，用于抑制重复日志
    QString m_lastNetworkError;        ///< 上次记过的网络错误，用于抑制重复日志
    quint64 m_previousIdle{0};         ///< 上次采样的 CPU 空闲累计时间（100ns）
    quint64 m_previousKernel{0};       ///< 上次采样的内核态累计时间（100ns，含空闲）
    quint64 m_previousUser{0};         ///< 上次采样的用户态累计时间（100ns）
    bool m_hasCpuBaseline{false};      ///< CPU 是否已有可作差值的上一次采样
    bool m_hasNetworkBaseline{false};  ///< 网络是否已有可作差值的上一次采样
};
}  // namespace my_dock::win
