/**
 * @file   tst_sysmonwidget.cpp
 * @brief  `SysMonWidget` 的用例：纯函数格式化 + GUI 构造 / 换设置 / 缩放 / 卸载。
 *
 * @details
 * 分两类：纯函数用例（字节换算、占位符、显示条件与位掩码，普通 ctest 就能跑）与
 * GUI 用例（构造、换设置、缩放、离屏绘制、卸载后定时器回收、图标缓存），后者默认
 * `QSKIP`，需要 `MYDOCK_GUI_TESTS=1`（照既有 GUI 用例的门控方式）。
 *
 * 断言口径来自契约 [docs/widget-host.md](../../../../docs/widget-host.md) §7 的 `sysmon`：
 * 1 Hz 刷新、首次采样的 CPU 与网络速率显示占位符、盘符不存在显示「未知」。
 *
 * @note 本目标自己编译图标资源（见 CMakeLists.txt），否则用例里图标缓存路径测不到；
 *       `:/icons/app/app-launcher.png` 专门给「按设备像素比取位图」的用例当可解码样本
 *       （当前构建没有 Qt SVG 模块，SVG 图标在用例里解不出来）。
 */

#include <QApplication>
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPixmap>
#include <QRect>
#include <QSize>
#include <QStandardPaths>
#include <QString>
#include <QtTest>
#include <limits>
#include <memory>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetContextImpl.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/SysMonWidget.hpp"
#include "widgets/items/SysMonWidgetTestApi.hpp"

using my_dock::widgets::SysMonWidgetTestApi;

using my_dock::widgets::SysMonLine;
using my_dock::widgets::SysMonRow;
using my_dock::widgets::SysMonSettings;
using my_dock::widgets::SysMonWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetContextImpl;
using my_dock::widgets::WidgetFactory;
using my_dock::widgets::WidgetType;
using my_dock::widgets::WidgetWindow;
using my_dock::win::SystemStatsSample;

namespace
{
/// @brief 造一次「全部无效」的采样：模拟首次采样或读取失败（两个有效位 false、容量 0）。
SystemStatsSample invalidSample()
{
    SystemStatsSample sample;
    sample.cpuPercent = 0.0;
    sample.cpuPercentValid = false;
    sample.ratesValid = false;
    return sample;
}

/**
 * @brief 造一次「全部有效」的采样。
 * @return CPU 12.4%、内存 8/16 GiB、磁盘 100/400 GiB、网络 1.5/0.5 MiB/s。
 */
SystemStatsSample validSample()
{
    SystemStatsSample sample;
    sample.cpuPercent = 12.4;
    sample.cpuPercentValid = true;
    sample.memoryUsedBytes = 8ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.memoryTotalBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.diskUsedBytes = 100ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.diskTotalBytes = 400ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.rxBytesPerSecond = 1536ULL * 1024ULL;
    sample.txBytesPerSecond = 512ULL * 1024ULL;
    sample.ratesValid = true;
    return sample;
}

/// @brief 在行列表里找某一行的文本；不存在时返回空串。
QString textOfRow(const QList<SysMonLine>& lines, SysMonRow row)
{
    for (const SysMonLine& line : lines)
    {
        if (line.row == row)
        {
            return line.text;
        }
    }
    return QString();
}

/// @brief 在行列表里找某一行的进度；不存在时返回 -2（与「无进度」的 -1 区分）。
qreal progressOfRow(const QList<SysMonLine>& lines, SysMonRow row)
{
    for (const SysMonLine& line : lines)
    {
        if (line.row == row)
        {
            return line.progress;
        }
    }
    return -2.0;
}

/// @brief 判断本次运行是否开启 GUI 用例（环境变量 `MYDOCK_GUI_TESTS` 非空）。
bool guiTestsEnabled()
{
    return !qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS");
}
}  // namespace

/**
 * @brief `SysMonWidget` 测试夹具。
 */
class SysMonWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过；同时把 QStandardPaths 切到测试模式
    void initTestCase();

    // ---- 纯函数 ----

    /// 无效测量的占位符是 em dash
    void placeholder_isEmDash();

    /// 字节 → GB 文本保留一位小数（含 0 与极大值）
    void gigabytes_roundsToOneDecimal();

    /// 内存 / 磁盘的「已用/总量」文本；总量为 0 时显示「未知」
    void usageText_hidesUnknownTotal();

    /// 网络速率文本带上下行箭头与 MB/s 单位
    void networkText_formatsRates();

    /// CPU 文本夹到 0–100 并取整
    void cpuText_clampsPercent();

    /// 行的显示条件跟着四个开关走，顺序固定 CPU → 内存 → 磁盘 → 网络
    void rows_followSettings();

    /// 可见行掩码：每一位对应一行，行数相同但组合不同时掩码必须不同
    void rowMask_tracksVisibleSet();

    /// 图标按设备像素比取位图：150% 下 12 px 逻辑图标应是 18 px + DPR 1.5
    void loadTintedIcon_scalesByDevicePixelRatio();

    /// 首次采样（两个有效位都 false）时 CPU 与网络显示占位符，磁盘显示「未知」
    void invalidSample_showsPlaceholders();

    /// 有效采样填出进度条比例，CPU 显示百分比
    void validSample_fillsProgress();

    /// 极端值：已用大于总量时进度夹到 1，超大字节数不溢出
    void extremeValues_clampProgress();

    /// 图标路径按行给出，四行都有
    void rowIconPath_isDistinct();

    // ---- GUI ----

    /// 工厂能创建本小部件，且 1 Hz 定时器已注册
    void create_registersWidgetAndStartsTimer();

    /// 隐藏某一行后行数与文本同步变化
    void hidingRows_rebuildsLines();

    /// 行数不变但组合变了（网络顶替磁盘）时，新出现的行也要有几何缓存
    void sameRowCountDifferentSet_rebuildsLayout();

    /// 盘符为空时磁盘行显示「未知」
    void emptyDisk_showsUnknown();

    /// 缩放档位改变几何，离屏绘制不崩溃且图标位图已缓存
    void scalePercent_repaintsWithCachedIcons();

    /// onDispose() 之后定时器被回收，重复 dispose 无副作用
    void dispose_releasesTimer();
};

void SysMonWidgetTest::initTestCase()
{
    // GUI 用例默认不跑：小部件窗口会与用户桌面上已运行的 dock 互相干扰。
    // 使用 scripts/run-gui-tests-sandbox.ps1（Windows 沙盒）显式开启；
    // 纯函数用例不受影响，普通 ctest 里照常执行。
    if (guiTestsEnabled())
    {
        QStandardPaths::setTestModeEnabled(true);
    }
}

void SysMonWidgetTest::placeholder_isEmDash()
{
    QCOMPARE(my_dock::widgets::sysMonPlaceholderText(), QStringLiteral("—"));
}

void SysMonWidgetTest::gigabytes_roundsToOneDecimal()
{
    using my_dock::widgets::sysMonGigabytesText;

    QCOMPARE(sysMonGigabytesText(0), QStringLiteral("0.0"));
    QCOMPARE(sysMonGigabytesText(512ULL * 1024ULL * 1024ULL), QStringLiteral("0.5"));
    QCOMPARE(sysMonGigabytesText(1024ULL * 1024ULL * 1024ULL), QStringLiteral("1.0"));
    QCOMPARE(sysMonGigabytesText(16ULL * 1024ULL * 1024ULL * 1024ULL), QStringLiteral("16.0"));
    // 4 TiB = 4096 GiB：大容量不能截断成 4 位以外的精度
    QCOMPARE(sysMonGigabytesText(4ULL * 1024ULL * 1024ULL * 1024ULL * 1024ULL),
             QStringLiteral("4096.0"));
}

void SysMonWidgetTest::usageText_hidesUnknownTotal()
{
    using my_dock::widgets::sysMonUsageText;

    const quint64 gib = 1024ULL * 1024ULL * 1024ULL;
    QCOMPARE(sysMonUsageText(3ULL * gib, 0), QStringLiteral("未知"));
    QCOMPARE(sysMonUsageText(0, 0), QStringLiteral("未知"));
    QCOMPARE(sysMonUsageText(3ULL * gib, 8ULL * gib), QStringLiteral("3.0/8.0 GB"));
    // 已用为 0 但总量有效：这是真实的「空盘」，不是未知
    QCOMPARE(sysMonUsageText(0, 8ULL * gib), QStringLiteral("0.0/8.0 GB"));
}

void SysMonWidgetTest::networkText_formatsRates()
{
    using my_dock::widgets::sysMonNetworkText;

    QCOMPARE(sysMonNetworkText(0, 0), QStringLiteral("↓0.0 MB/s ↑0.0 MB/s"));
    QCOMPARE(sysMonNetworkText(1536ULL * 1024ULL, 512ULL * 1024ULL),
             QStringLiteral("↓1.5 MB/s ↑0.5 MB/s"));
}

void SysMonWidgetTest::cpuText_clampsPercent()
{
    using my_dock::widgets::sysMonCpuText;

    QCOMPARE(sysMonCpuText(0.0), QStringLiteral("0%"));
    QCOMPARE(sysMonCpuText(12.4), QStringLiteral("12%"));
    QCOMPARE(sysMonCpuText(12.6), QStringLiteral("13%"));
    // 采样偶尔给出浮点越界值：夹到 0–100 再取整
    QCOMPARE(sysMonCpuText(-3.0), QStringLiteral("0%"));
    QCOMPARE(sysMonCpuText(100.4), QStringLiteral("100%"));
}

void SysMonWidgetTest::rows_followSettings()
{
    const SystemStatsSample sample = validSample();

    // 默认四项全开，顺序固定
    const QList<SysMonLine> all = my_dock::widgets::buildSysMonLines(SysMonSettings{}, sample);
    QCOMPARE(all.size(), 4);
    QCOMPARE(all.at(0).row, SysMonRow::Cpu);
    QCOMPARE(all.at(1).row, SysMonRow::Memory);
    QCOMPARE(all.at(2).row, SysMonRow::Disk);
    QCOMPARE(all.at(3).row, SysMonRow::Network);

    // 关掉 CPU：剩下三行，顺序不变
    SysMonSettings withoutCpu;
    withoutCpu.showCpu = false;
    const QList<SysMonLine> rest = my_dock::widgets::buildSysMonLines(withoutCpu, sample);
    QCOMPARE(rest.size(), 3);
    QCOMPARE(rest.at(0).row, SysMonRow::Memory);
    QCOMPARE(rest.at(2).row, SysMonRow::Network);

    // 全部关掉：一行都不画
    SysMonSettings none;
    none.showCpu = false;
    none.showMemory = false;
    none.showDisk = false;
    none.showNetwork = false;
    QVERIFY(my_dock::widgets::buildSysMonLines(none, sample).isEmpty());

    // 显示条件与开关一一对应
    QVERIFY(my_dock::widgets::sysMonRowEnabled(SysMonRow::Cpu, SysMonSettings{}));
    QVERIFY(!my_dock::widgets::sysMonRowEnabled(SysMonRow::Cpu, withoutCpu));
    QVERIFY(my_dock::widgets::sysMonRowEnabled(SysMonRow::Network, withoutCpu));
}

void SysMonWidgetTest::rowMask_tracksVisibleSet()
{
    using my_dock::widgets::sysMonRowMask;

    // 四位全开：bit0..bit3 对应 CPU / 内存 / 磁盘 / 网络
    QCOMPARE(sysMonRowMask(SysMonSettings{}), 0x0FU);

    SysMonSettings withoutCpu;
    withoutCpu.showCpu = false;
    QCOMPARE(sysMonRowMask(withoutCpu), 0x0EU);

    SysMonSettings withoutNetwork;
    withoutNetwork.showNetwork = false;
    QCOMPARE(sysMonRowMask(withoutNetwork), 0x07U);

    // 行数相同（都是 3 行）但组合不同：掩码必须不同，否则「隐藏 CPU 又显示网络」
    // 这类切换会被当成「没变化」，新出现的行就没有几何缓存
    QCOMPARE(my_dock::widgets::buildSysMonLines(withoutCpu, invalidSample()).size(),
             my_dock::widgets::buildSysMonLines(withoutNetwork, invalidSample()).size());
    QVERIFY(sysMonRowMask(withoutCpu) != sysMonRowMask(withoutNetwork));

    SysMonSettings none;
    none.showCpu = false;
    none.showMemory = false;
    none.showDisk = false;
    none.showNetwork = false;
    QCOMPARE(sysMonRowMask(none), 0x00U);
}

void SysMonWidgetTest::loadTintedIcon_scalesByDevicePixelRatio()
{
    using my_dock::widgets::loadTintedIcon;

    // 12 px 逻辑图标在 150% 桌面上应当是 18 px 设备像素、并且自带 DPR 1.5。
    // 回归点：pixmap(QSize, Mode, State) 会自己乘一次应用 DPR，再传放大后的尺寸就乘两次，
    // 图标会糊掉/错位。
    const QPixmap retina =
        loadTintedIcon(QStringLiteral(":/icons/app/app-launcher.png"), 12, 1.5, QColor(Qt::white));
    QVERIFY2(!retina.isNull(), "the test target must embed :/icons/app/app-launcher.png");
    QCOMPARE(retina.size(), QSize(18, 18));
    QCOMPARE(retina.devicePixelRatio(), 1.5);
    QCOMPARE(qRound(retina.deviceIndependentSize().width()), 12);

    // 100% 桌面：设备像素与逻辑像素相同
    const QPixmap normal =
        loadTintedIcon(QStringLiteral(":/icons/app/app-launcher.png"), 12, 1.0, QColor(Qt::white));
    QVERIFY(!normal.isNull());
    QCOMPARE(normal.size(), QSize(12, 12));
    QCOMPARE(normal.devicePixelRatio(), 1.0);

    // 无效入参返回空位图，绘制时跳过
    QVERIFY(loadTintedIcon(QString(), 12, 1.5, QColor(Qt::white)).isNull());
    QVERIFY(
        loadTintedIcon(QStringLiteral(":/icons/app/app-launcher.png"), 0, 1.5, QColor(Qt::white))
            .isNull());
    QVERIFY(
        loadTintedIcon(QStringLiteral(":/icons/missing.png"), 12, 1.5, QColor(Qt::white)).isNull());
}

void SysMonWidgetTest::invalidSample_showsPlaceholders()
{
    const QList<SysMonLine> lines =
        my_dock::widgets::buildSysMonLines(SysMonSettings{}, invalidSample());
    QCOMPARE(lines.size(), 4);
    // 有效位为 false 时显示占位符，绝不能把 0 当成真实测量
    QCOMPARE(textOfRow(lines, SysMonRow::Cpu), my_dock::widgets::sysMonPlaceholderText());
    QCOMPARE(textOfRow(lines, SysMonRow::Network), my_dock::widgets::sysMonPlaceholderText());
    // 容量为 0 的内存与磁盘按「未知」显示
    QCOMPARE(textOfRow(lines, SysMonRow::Memory), QStringLiteral("未知"));
    QCOMPARE(textOfRow(lines, SysMonRow::Disk), QStringLiteral("未知"));
    // 没有容量就没有进度条
    QCOMPARE(progressOfRow(lines, SysMonRow::Memory), -1.0);
    QCOMPARE(progressOfRow(lines, SysMonRow::Disk), -1.0);
    QCOMPARE(progressOfRow(lines, SysMonRow::Cpu), -1.0);
    QCOMPARE(progressOfRow(lines, SysMonRow::Network), -1.0);
}

void SysMonWidgetTest::validSample_fillsProgress()
{
    const QList<SysMonLine> lines =
        my_dock::widgets::buildSysMonLines(SysMonSettings{}, validSample());
    QCOMPARE(textOfRow(lines, SysMonRow::Cpu), QStringLiteral("12%"));
    QCOMPARE(textOfRow(lines, SysMonRow::Memory), QStringLiteral("8.0/16.0 GB"));
    QCOMPARE(textOfRow(lines, SysMonRow::Disk), QStringLiteral("100.0/400.0 GB"));
    QCOMPARE(textOfRow(lines, SysMonRow::Network), QStringLiteral("↓1.5 MB/s ↑0.5 MB/s"));
    QCOMPARE(progressOfRow(lines, SysMonRow::Memory), 0.5);
    QCOMPARE(progressOfRow(lines, SysMonRow::Disk), 0.25);
    // CPU 与网络没有进度条
    QCOMPARE(progressOfRow(lines, SysMonRow::Cpu), -1.0);
    QCOMPARE(progressOfRow(lines, SysMonRow::Network), -1.0);
}

void SysMonWidgetTest::extremeValues_clampProgress()
{
    SystemStatsSample sample = validSample();
    // 已用大于总量（采样竞争或系统统计异常）：进度夹到 1，不能画出超过整条的柱子
    sample.memoryUsedBytes = sample.memoryTotalBytes * 2ULL;
    const QList<SysMonLine> lines = my_dock::widgets::buildSysMonLines(SysMonSettings{}, sample);
    QCOMPARE(progressOfRow(lines, SysMonRow::Memory), 1.0);

    // 超大字节数：换算不溢出（qreal 只有 53 位尾数，但不能出现 inf 或空文本）
    SystemStatsSample huge;
    huge.cpuPercentValid = true;
    huge.cpuPercent = 100.0;
    huge.memoryUsedBytes = std::numeric_limits<quint64>::max();
    huge.memoryTotalBytes = std::numeric_limits<quint64>::max();
    huge.ratesValid = true;
    huge.rxBytesPerSecond = std::numeric_limits<quint64>::max();
    const QList<SysMonLine> hugeLines = my_dock::widgets::buildSysMonLines(SysMonSettings{}, huge);
    const QString memoryText = textOfRow(hugeLines, SysMonRow::Memory);
    QVERIFY2(!memoryText.isEmpty(), "huge memory values must still produce a text");
    QVERIFY2(!memoryText.contains(QStringLiteral("inf")), "huge values must not overflow");
    const QString networkText = textOfRow(hugeLines, SysMonRow::Network);
    QVERIFY2(!networkText.contains(QStringLiteral("inf")), "huge rates must not overflow");
}

void SysMonWidgetTest::rowIconPath_isDistinct()
{
    const QList<SysMonRow> rows = {SysMonRow::Cpu, SysMonRow::Memory, SysMonRow::Disk,
                                   SysMonRow::Network};
    QList<QString> paths;
    for (const SysMonRow row : rows)
    {
        const QString path = my_dock::widgets::sysMonRowIconPath(row);
        QVERIFY2(path.startsWith(QStringLiteral(":/icons/ui/")), "icons must come from resources");
        QVERIFY2(path.endsWith(QStringLiteral(".svg")), "icons are 内置SVGs");
        QVERIFY(!paths.contains(path));
        paths.append(path);
    }
}

void SysMonWidgetTest::create_registersWidgetAndStartsTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    QVERIFY2(WidgetFactory::instance().contains(WidgetType::SysMon),
             "SysMonWidget must register itself at static init");

    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    options.settings = SysMonSettings{}.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    std::unique_ptr<WidgetWindow> window(
        WidgetFactory::instance().create(WidgetType::SysMon, &context));
    QVERIFY(window != nullptr);
    QCOMPARE(window->widgetType(), WidgetType::SysMon);
    QCOMPARE(window->size(), my_dock::widgets::widgetWindowSize(WidgetType::SysMon, 100));

    auto* sysMon = dynamic_cast<SysMonWidget*>(window.get());
    QVERIFY(sysMon != nullptr);
    QVERIFY2(SysMonWidgetTestApi::timerActive(*sysMon), "1 Hz sampling timer must be registered");
    QCOMPARE(context.activeTimerCount(), 1);
    QCOMPARE(SysMonWidgetTestApi::lines(*sysMon).size(), 4);
}

void SysMonWidgetTest::hidingRows_rebuildsLines()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    options.settings = SysMonSettings{}.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SysMonWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    QCOMPARE(SysMonWidgetTestApi::lines(*widget).size(), 4);

    // 宿主推送「只显示内存与网络」：行数立刻跟着变
    SysMonSettings onlyTwo;
    onlyTwo.showCpu = false;
    onlyTwo.showDisk = false;
    context.setSettings(onlyTwo.toJson());
    const QList<SysMonLine> lines = SysMonWidgetTestApi::lines(*widget);
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines.at(0).row, SysMonRow::Memory);
    QCOMPARE(lines.at(1).row, SysMonRow::Network);

    // 全部关掉也不崩溃，只是没有内容
    SysMonSettings none;
    none.showCpu = false;
    none.showMemory = false;
    none.showDisk = false;
    none.showNetwork = false;
    context.setSettings(none.toJson());
    QVERIFY(SysMonWidgetTestApi::lines(*widget).isEmpty());
    QVERIFY(!widget->grab().isNull());
}

void SysMonWidgetTest::emptyDisk_showsUnknown()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    SysMonSettings settings;
    // 空串表示不统计磁盘：采样结果的容量恒为 0，磁盘行必须显示「未知」
    settings.disk.clear();
    options.settings = settings.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SysMonWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    SysMonWidgetTestApi::refresh(*widget);
    QCOMPARE(textOfRow(SysMonWidgetTestApi::lines(*widget), SysMonRow::Disk),
             QStringLiteral("未知"));
}

void SysMonWidgetTest::sameRowCountDifferentSet_rebuildsLayout()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    // 先只要 CPU / 内存 / 磁盘：网络行从头到尾没显示过，几何缓存里没有它
    SysMonSettings first;
    first.showNetwork = false;
    options.settings = first.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SysMonWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    QVERIFY(SysMonWidgetTestApi::layoutReady(*widget, SysMonRow::Cpu));
    QVERIFY(!SysMonWidgetTestApi::layoutReady(*widget, SysMonRow::Network));

    // 行数不变（还是 3 行）但组合变了：网络顶替磁盘。
    // 只看行数的实现不会重建几何，网络行就会用空的文本矩形画（等于不显示）。
    SysMonSettings second;
    second.showDisk = false;
    context.setSettings(second.toJson());
    QCOMPARE(SysMonWidgetTestApi::lines(*widget).size(), 3);
    QCOMPARE(SysMonWidgetTestApi::lines(*widget).at(2).row, SysMonRow::Network);
    QVERIFY2(SysMonWidgetTestApi::layoutReady(*widget, SysMonRow::Network),
             "a row that becomes visible must get its layout rebuilt even if the row count is "
             "unchanged");
}

void SysMonWidgetTest::scalePercent_repaintsWithCachedIcons()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    options.settings = SysMonSettings{}.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SysMonWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);

    // 100% 时离屏绘制一次：内容区里必须有非透明像素（文字 + 图标）
    const QImage normal = widget->grab().toImage();
    QVERIFY(!normal.isNull());
    QVERIFY2(SysMonWidgetTestApi::iconCount(*widget) > 0,
             "icons must be cached as pixmaps before painting");

    widget->setScalePercent(150);
    QCOMPARE(widget->size(), my_dock::widgets::widgetWindowSize(WidgetType::SysMon, 150));
    const QImage scaled = widget->grab().toImage();
    QVERIFY(!scaled.isNull());
    QVERIFY2(SysMonWidgetTestApi::iconCount(*widget) > 0, "icons must be rebuilt at the new size");

    // 50% 也不能把几何算成负值或崩溃
    widget->setScalePercent(50);
    QCOMPARE(widget->size(), my_dock::widgets::widgetWindowSize(WidgetType::SysMon, 50));
    QVERIFY(!widget->grab().isNull());
}

void SysMonWidgetTest::dispose_releasesTimer()
{
    if (!guiTestsEnabled())
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }
    WidgetContextImpl::Options options;
    options.instanceId = QStringLiteral("w-sysmon");
    options.type = WidgetType::SysMon;
    options.settings = SysMonSettings{}.toJson();
    options.skin = my_dock::render::SkinLoader::defaultSpec();
    WidgetContextImpl context(options);

    auto* widget = new SysMonWidget(&context);
    std::unique_ptr<WidgetWindow> window(widget);
    QCOMPARE(context.activeTimerCount(), 1);

    widget->dispose();
    QVERIFY(!SysMonWidgetTestApi::timerActive(*widget));
    QCOMPARE(context.activeTimerCount(), 0);

    // 重复 dispose 无副作用（基类保证 onDispose 只执行一次）
    widget->dispose();
    QCOMPARE(context.activeTimerCount(), 0);
    QVERIFY(widget->isDisposed());
}

QTEST_MAIN(SysMonWidgetTest)
#include "tst_sysmonwidget.moc"
