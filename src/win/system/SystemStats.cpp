/**
 * @file   SystemStats.cpp
 * @brief  SystemStatsSampler 的 Win32 实现：四次只读系统查询加本地差值换算。
 *
 * @details
 * - CPU：`GetSystemTimes` 返回 idle / kernel / user 的累计时间，kernel 里包含 idle，
 *   因此忙时占比 = (kernelDelta + userDelta - idleDelta) / (kernelDelta + userDelta)。
 * - 内存：`GlobalMemoryStatusEx` 的 `ullTotalPhys` 与 `ullAvailPhys`。
 * - 磁盘：`GetDiskFreeSpaceExW` 的容量与剩余量。
 * - 网络：`GetIfTable2` 遍历接口表，按 `InterfaceLuid` 记下每个接口的累计字节，
 *   逐接口求差再求和，最后除以计时器测到的真实毫秒数。
 *
 * 两处「同一区间」的约束：
 * - 网络计时器**只在网络读成功时**重启，读失败时保留上一次的基线，
 *   避免用「一个区间的时间」去除「两个区间的字节」；
 * - 某个接口消失时它的基线随之丢弃，新出现的接口首次只贡献 0，
 *   因此网卡集合变化不会产生速率尖峰。
 *
 * 日志策略：内存 / 磁盘 / 网络三条路径的错误文本会缓存下来，**只在文本变化时**记一条
 * `qCWarning`，恢复时记一条 `qCInfo`。这样 1 Hz 采样下盘符长期不存在也不会刷出几万条警告。
 *
 * 所有计数器都是 64 位：32 位累加在网络流量上几十秒就会回绕，不能用 `DWORD`。
 *
 * @note `GetIfTable2` 每次都会分配接口表，必须用 `FreeMibTable` 释放，不能 `delete`；
 *       这里用带 deleter 的 `std::unique_ptr` 管住它，任何提前返回都不会漏。
 *
 * @warning 差值基准保存在实例里：两个线程共用一个采样器会互相踩基准，速率会忽大忽小。
 */
#include <QElapsedTimer>
#include <QHash>
#include <QLoggingCategory>
#include <QString>
#include <memory>
#include <string>
#include <utility>

#include "win/system/SystemStats.hpp"

// clang-format off
// windows.h 必须先于 ws2def.h / ws2ipdef.h / iphlpapi.h，且不能被 clang-format 重排。
// netioapi.h 把 MIB_IF_TABLE2 与 GetIfTable2 放在 `#ifdef _WS2IPDEF_` 里，
// 因此必须显式包含 ws2ipdef.h（iphlpapi.h 自己不会为用户包含它），否则这些声明不可见。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ws2def.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netioapi.h>
// clang-format on

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcSystemStats, "mydock.win.systemstats")

namespace
{
/// 可信任的采样间隔上限（毫秒）：超过它说明中间停刷过（小部件隐藏、系统睡眠）。
constexpr qint32 kMaxTrustedIntervalMs = 2 * kExpectedSampleIntervalMs;

/**
 * @brief 把 FILETIME 的 100ns 计数合并成 64 位整数。
 * @param time Win32 文件时间。
 * @return 高 32 位与低 32 位拼成的无符号 64 位计数。
 */
quint64 fileTimeToUInt64(const FILETIME& time)
{
    return (static_cast<quint64>(time.dwHighDateTime) << 32) |
           static_cast<quint64>(time.dwLowDateTime);
}

/**
 * @brief 把盘符或路径归一化成可传给 GetDiskFreeSpaceExW 的根路径。
 * @param disk 用户配置的盘符或路径，例如 `"C"`、`"C:"`、`"D:\\data"`。
 * @return 以分隔符结尾的根路径；输入为空串时返回空串表示不统计磁盘。
 * @note 单字符的盘符补上冒号，否则 `GetDiskFreeSpaceExW(L"C")` 会去查当前目录下的 C。
 */
QString normalizeDiskRoot(const QString& disk)
{
    QString root = disk.trimmed();
    if (root.isEmpty())
    {
        return {};
    }
    if (root.size() == 1)
    {
        root.append(QLatin1Char(':'));
    }
    if (!root.endsWith(QLatin1Char('\\')) && !root.endsWith(QLatin1Char('/')))
    {
        root.append(QLatin1Char('\\'));
    }
    return root;
}

/**
 * @brief 记一条错误日志，但同一错误只记一次。
 * @param lastError 该路径上次记过的错误文本；本函数会就地更新它。
 * @param message 本次错误文本。
 * @note 采样是 1 Hz 的常驻路径，没有这层抑制时「盘符不存在」会一秒一条刷满日志。
 */
void reportErrorOnce(QString& lastError, const QString& message)
{
    if (lastError == message)
    {
        return;
    }
    lastError = message;
    qCWarning(lcSystemStats).noquote() << message;
}

/**
 * @brief 某条读取路径恢复时记一条 info 并清空错误文本。
 * @param lastError 该路径上次记过的错误文本；本函数会清空它。
 * @param what 读取项的中文名，用于日志。
 */
void reportRecovered(QString& lastError, const QString& what)
{
    if (lastError.isEmpty())
    {
        return;
    }
    lastError.clear();
    qCInfo(lcSystemStats).noquote() << (what + QStringLiteral("读取已恢复"));
}

/**
 * @brief 读取 CPU 累计时间。
 * @param idle 输出空闲累计时间（100ns）；失败时保持不变。
 * @param kernel 输出内核态累计时间（100ns，已含空闲）；失败时保持不变。
 * @param user 输出用户态累计时间（100ns）；失败时保持不变。
 * @param error 失败时写入错误文本。
 * @return 读取成功返回 true。
 */
bool readCpuTimes(quint64& idle, quint64& kernel, quint64& user, QString& error)
{
    FILETIME idleTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};
    if (GetSystemTimes(&idleTime, &kernelTime, &userTime) == 0)
    {
        error = QStringLiteral("GetSystemTimes 调用失败，本次 CPU 占用记为无效");
        return false;
    }

    idle = fileTimeToUInt64(idleTime);
    kernel = fileTimeToUInt64(kernelTime);
    user = fileTimeToUInt64(userTime);
    return true;
}

/**
 * @brief 读取物理内存总量与已用量。
 * @param total 输出物理内存总量（字节）。
 * @param used 输出已用物理内存（字节）。
 * @param error 失败时写入错误文本。
 * @return 读取成功返回 true；失败时两个输出置 0。
 */
bool readMemory(quint64& total, quint64& used, QString& error)
{
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status) == 0)
    {
        error = QStringLiteral("GlobalMemoryStatusEx 调用失败，内存占用记为未知");
        total = 0;
        used = 0;
        return false;
    }

    total = static_cast<quint64>(status.ullTotalPhys);
    // 可用内存理论上不会超过总量；真出现就按已用 0 处理，避免无符号回绕成大数
    used = status.ullAvailPhys < status.ullTotalPhys
               ? static_cast<quint64>(status.ullTotalPhys - status.ullAvailPhys)
               : 0;
    return true;
}

/**
 * @brief 读取一个盘的容量与已用空间。
 * @param root 归一化后的根路径。
 * @param total 输出容量（字节）；查询失败时为 0。
 * @param used 输出已用空间（字节）；查询失败时为 0。
 * @param error 失败时写入错误文本。
 * @return 路径有效返回 true；盘符不存在时返回 false。
 */
bool readDisk(const QString& root, quint64& total, quint64& used, QString& error)
{
    total = 0;
    used = 0;

    ULARGE_INTEGER totalBytes{};
    ULARGE_INTEGER totalFreeBytes{};
    // Win32 边界：GetDiskFreeSpaceExW 只接受以 NUL 结尾的宽字符串，
    // std::wstring::c_str() 满足要求，且生命周期覆盖本次调用。
    // 第一个出参是「调用方可用空间」（受磁盘配额影响），这里不需要，传 nullptr。
    const std::wstring nativeRoot = root.toStdWString();
    if (GetDiskFreeSpaceExW(nativeRoot.c_str(), nullptr, &totalBytes, &totalFreeBytes) == 0)
    {
        error = QStringLiteral("GetDiskFreeSpaceExW 调用失败，磁盘项按未知处理：%1").arg(root);
        return false;
    }

    total = static_cast<quint64>(totalBytes.QuadPart);
    used = totalFreeBytes.QuadPart < totalBytes.QuadPart
               ? static_cast<quint64>(totalBytes.QuadPart - totalFreeBytes.QuadPart)
               : 0;
    return true;
}

/**
 * @brief 读取所有活动接口的累计收发字节数。
 * @param octets 输出逐接口累计值，键为 `InterfaceLuid`；函数内部先清空。
 * @param error 失败时写入错误文本。
 * @return 查询成功返回 true；失败时输出为空。
 * @note 只统计非回环且 operational up 的接口：回环流量是进程内的，
 *       未 up 的接口（网线拔掉、VPN 断开）字节数没有意义。
 */
bool readNetworkOctets(QHash<quint64, InterfaceOctets>& octets, QString& error)
{
    octets.clear();

    MIB_IF_TABLE2* rawTable = nullptr;
    if (GetIfTable2(&rawTable) != NO_ERROR || rawTable == nullptr)
    {
        error = QStringLiteral("GetIfTable2 调用失败，网络速率记为无效");
        return false;
    }
    // 接口表由系统分配，必须用 FreeMibTable 归还；交给 unique_ptr 保证提前返回也不漏。
    // FreeMibTable 的形参是 PVOID，所以 deleter 签名按 PVOID 写，不能写 MIB_IF_TABLE2*
    const std::unique_ptr<MIB_IF_TABLE2, void (*)(PVOID)> table(rawTable, &FreeMibTable);

    const quint32 entryCount = static_cast<quint32>(table->NumEntries);
    for (quint32 index = 0; index < entryCount; ++index)
    {
        const MIB_IF_ROW2& row = table->Table[index];
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.OperStatus != IfOperStatusUp)
        {
            continue;
        }
        // NET_LUID 是联合体，Value 就是 64 位接口标识，用它当基线表的键
        InterfaceOctets& entry = octets[static_cast<quint64>(row.InterfaceLuid.Value)];
        entry.rx += static_cast<quint64>(row.InOctets);
        entry.tx += static_cast<quint64>(row.OutOctets);
    }
    return true;
}
}  // namespace

void interfaceOctetDeltas(const QHash<quint64, InterfaceOctets>& previous,
                          const QHash<quint64, InterfaceOctets>& current, quint64& rxDelta,
                          quint64& txDelta)
{
    rxDelta = 0;
    txDelta = 0;

    for (auto it = current.cbegin(); it != current.cend(); ++it)
    {
        const auto baseline = previous.constFind(it.key());
        if (baseline == previous.constEnd())
        {
            // 本次新出现的接口没有基线：首次不计入，避免把历史累计字节当成一帧流量
            continue;
        }
        // 单接口计数器回退（回绕 / 网卡重置）时该接口按 0 计，不影响其它接口
        if (it.value().rx >= baseline.value().rx)
        {
            rxDelta += it.value().rx - baseline.value().rx;
        }
        if (it.value().tx >= baseline.value().tx)
        {
            txDelta += it.value().tx - baseline.value().tx;
        }
    }
}

SystemStatsSampler::SystemStatsSampler(QString disk) : m_disk(std::move(disk))
{
    // 计时基准从构造开始：第一次采样只建立基线，第二次才是有效差值区间
    m_networkClock.start();
    m_cpuClock.start();
}

SystemStatsSample SystemStatsSampler::sample()
{
    SystemStatsSample result;

    // 内存：绝对量，查询成功即有效
    QString memoryError;
    if (readMemory(result.memoryTotalBytes, result.memoryUsedBytes, memoryError))
    {
        result.memoryValid = true;
        reportRecovered(m_lastMemoryError, QStringLiteral("内存"));
    }
    else
    {
        reportErrorOnce(m_lastMemoryError, memoryError);
    }

    // 磁盘：盘符为空表示「未配置」，不算错误，但也不算有值
    const QString diskRoot = normalizeDiskRoot(m_disk);
    if (!diskRoot.isEmpty())
    {
        QString diskError;
        if (readDisk(diskRoot, result.diskTotalBytes, result.diskUsedBytes, diskError))
        {
            result.diskValid = true;
            reportRecovered(m_lastDiskError, QStringLiteral("磁盘"));
        }
        else
        {
            reportErrorOnce(m_lastDiskError, diskError);
        }
    }
    else
    {
        // 未配置磁盘时清掉错误记忆：否则「不存在 → 清空配置 → 再配回同一盘符」
        // 这一串操作后再出同样的错误会被去重吞掉，恢复也不会记 info
        m_lastDiskError.clear();
    }

    // CPU：需要上一次的累计时间才能作差
    quint64 idle = 0;
    quint64 kernel = 0;
    quint64 user = 0;
    QString cpuError;
    if (readCpuTimes(idle, kernel, user, cpuError))
    {
        reportRecovered(m_lastCpuError, QStringLiteral("CPU"));
        // 与网络同样的「长暂停」保护：间隔超过两个采样周期时只更新基线，
        // 免得把小部件停刷、系统睡眠期间的平均占用当成第一帧的瞬时占用
        const qint64 elapsedMs = m_cpuClock.restart();
        const bool intervalTrusty =
            m_hasCpuBaseline && elapsedMs > 0 && elapsedMs <= kMaxTrustedIntervalMs;
        const bool countersAdvanced = intervalTrusty && idle >= m_previousIdle &&
                                      kernel >= m_previousKernel && user >= m_previousUser;
        if (countersAdvanced)
        {
            const quint64 kernelDelta = kernel - m_previousKernel;
            const quint64 userDelta = user - m_previousUser;
            const quint64 idleDelta = idle - m_previousIdle;
            const quint64 totalDelta = kernelDelta + userDelta;
            if (totalDelta > 0)
            {
                // kernel 累计时间包含 idle，忙时 = kernel + user - idle
                const quint64 busyDelta = totalDelta > idleDelta ? totalDelta - idleDelta : 0;
                result.cpuPercent = qBound(
                    0.0, 100.0 * static_cast<qreal>(busyDelta) / static_cast<qreal>(totalDelta),
                    100.0);
                result.cpuPercentValid = true;
            }
        }
        m_previousIdle = idle;
        m_previousKernel = kernel;
        m_previousUser = user;
        m_hasCpuBaseline = true;
    }
    else
    {
        reportErrorOnce(m_lastCpuError, cpuError);
    }

    // 网络：读成功才重启计时器并更新基线，保证字节差与时间差始终对应同一区间
    QHash<quint64, InterfaceOctets> currentInterfaces;
    QString networkError;
    if (readNetworkOctets(currentInterfaces, networkError))
    {
        reportRecovered(m_lastNetworkError, QStringLiteral("网络"));
        const qint64 elapsedMs = m_networkClock.restart();
        // 间隔超过两个采样周期说明中间停刷过（小部件隐藏、系统睡眠）：
        // 这一帧只当新基线，速率位为 false，避免把停刷期间的平均值显示成瞬时速率
        const bool intervalTrusty =
            m_hasNetworkBaseline && elapsedMs > 0 && elapsedMs <= kMaxTrustedIntervalMs;
        if (intervalTrusty)
        {
            quint64 rxDelta = 0;
            quint64 txDelta = 0;
            interfaceOctetDeltas(m_previousInterfaces, currentInterfaces, rxDelta, txDelta);
            const quint64 elapsed = static_cast<quint64>(elapsedMs);
            result.rxBytesPerSecond = rxDelta * 1000 / elapsed;
            result.txBytesPerSecond = txDelta * 1000 / elapsed;
            result.ratesValid = true;
        }
        m_previousInterfaces = std::move(currentInterfaces);
        m_hasNetworkBaseline = true;
    }
    else
    {
        reportErrorOnce(m_lastNetworkError, networkError);
    }

    return result;
}

QString SystemStatsSampler::disk() const
{
    return m_disk;
}

void SystemStatsSampler::setDisk(const QString& disk)
{
    m_disk = disk;
}
}  // namespace my_dock::win
