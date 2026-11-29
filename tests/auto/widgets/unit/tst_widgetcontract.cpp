/**
 * @file   tst_widgetcontract.cpp
 * @brief  小部件契约头文件的单元测试：协议常量、方法名、错误码与设置默认值。
 *
 * @details
 * 本用例**只包含头文件，不链接任何实现**，因此在小部件子模块尚未落地时就能跑，
 * 用来锁住 [docs/widget-host.md](../../../../docs/widget-host.md) 与
 * `src/widgets/host/WidgetProtocol.hpp`、`src/widgets/host/WidgetTypes.hpp` 之间的一致性：
 * - 协议版本、帧上限与心跳参数；
 * - 方法名与错误码的字符串往返、方向判定；
 * - 8 种类型的名称、显示名、图标与默认尺寸；
 * - 每种小部件设置的默认值（契约 §7 表格）。
 *
 * @note 这里断言的是**契约**而不是实现：实现改坏默认值会在这里失败，说明要么改错了、
 *       要么契约文档与该文件没同步。改默认值时三处一起改（文档表格、WidgetTypes、
 *       本用例）。
 */

#include <QJsonObject>
#include <QSet>
#include <QStringList>
#include <QtTest>
#include <type_traits>

#include "core/DockSettings.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetProtocol.hpp"
#include "widgets/host/WidgetTypes.hpp"

using my_dock::widgets::ErrorCode;
using my_dock::widgets::MessageType;
using my_dock::widgets::WidgetMethod;
using my_dock::widgets::WidgetType;

class WidgetContractTest : public QObject
{
    Q_OBJECT

private slots:
    /// 协议常量必须与契约 §3、§4 的数值一致
    void protocolConstants();
    /// 方法名与错误码字符串往返、方向判定
    void methodAndErrorNames();
    /// 8 种类型的名称、显示名、图标、默认尺寸
    void builtinTypes();
    /// 每种小部件的默认设置与契约 §7 表格一致
    void defaultSettings();
    /// 设置结构体的 JSON 往返：缺失字段取默认值
    void settingsRoundTrip();
    /// 实例结构与缩放档位常量
    void instanceDefaults();
    /// 宿主 API 的接口形态：上下文与存储是纯接口，注册信息默认不联网
    void hostApiShape();
    /// 全局快捷键默认值（契约 §9）与 DockSettings 的集成
    void hotkeyDefaults();
    /// 整数读取不得因越界 JSON 触发未定义行为，配额常量之间保持自洽
    void jsonIntegerSafety();
};

void WidgetContractTest::protocolConstants()
{
    QCOMPARE(my_dock::widgets::kProtocolVersion, 1);
    QCOMPARE(my_dock::widgets::kWidgetApiVersion, 1);
    QCOMPARE(my_dock::widgets::kMaxFrameBytes, static_cast<qsizetype>(1024 * 1024));
    QCOMPARE(my_dock::widgets::kPingIntervalMs, 5000);
    QCOMPARE(my_dock::widgets::kPingTimeoutMs, 3000);
    QCOMPARE(my_dock::widgets::kMaxPingTimeouts, 3);
    QCOMPARE(my_dock::widgets::tokenEnvironmentVariable(), QStringLiteral("MYDOCK_WIDGET_TOKEN"));

    // 帧头：magic 'M' 'D' + ver(1) + flags(1) + 负载长度小端(4) = 8 字节
    QCOMPARE(my_dock::widgets::kFrameHeaderBytes, static_cast<qsizetype>(8));
    QCOMPARE(int(my_dock::widgets::kFrameMagicFirst), int('M'));
    QCOMPARE(int(my_dock::widgets::kFrameMagicSecond), int('D'));
    QCOMPARE(int(my_dock::widgets::kFrameFlagCompressed), 0x01);
    QCOMPARE(int(my_dock::widgets::kFrameFlagKnownMask), 0x01);

    // 负载上限不含帧头：整帧最大 kMaxFrameBytes + kFrameHeaderBytes
    QVERIFY(my_dock::widgets::kMaxFrameBytes > my_dock::widgets::kFrameHeaderBytes);

    // 三种消息类型的枚举值不参与传输，但必须互不相同，便于 switch 分派
    QVERIFY(MessageType::Request != MessageType::Response);
    QVERIFY(MessageType::Response != MessageType::Event);
}

void WidgetContractTest::methodAndErrorNames()
{
    // dock → 宿主的方向必须在 methodName / parseMethod 之间自洽
    const QList<WidgetMethod> dockToHost{
        WidgetMethod::WidgetList,       WidgetMethod::WidgetAdd,       WidgetMethod::WidgetRemove,
        WidgetMethod::WidgetSetVisible, WidgetMethod::WidgetConfigure, WidgetMethod::HostSetSkin,
        WidgetMethod::HostPing,         WidgetMethod::HostShutdown};
    const QList<WidgetMethod> hostToDock{WidgetMethod::HostHello, WidgetMethod::WidgetChanged,
                                         WidgetMethod::WidgetQuarantined, WidgetMethod::HostError};

    for (const WidgetMethod method : dockToHost)
    {
        QVERIFY(my_dock::widgets::isDockToHost(method));
        const QString name = my_dock::widgets::methodName(method);
        QVERIFY(!name.isEmpty());
        WidgetMethod parsed = WidgetMethod::HostError;
        QVERIFY(my_dock::widgets::parseMethod(name, &parsed));
        QCOMPARE(parsed, method);
    }
    for (const WidgetMethod method : hostToDock)
    {
        QVERIFY(!my_dock::widgets::isDockToHost(method));
        const QString name = my_dock::widgets::methodName(method);
        QVERIFY(!name.isEmpty());
        WidgetMethod parsed = WidgetMethod::HostHello;
        QVERIFY(my_dock::widgets::parseMethod(name, &parsed));
        QCOMPARE(parsed, method);
    }

    // 契约里点名的几个方法名不能被改名
    QCOMPARE(my_dock::widgets::methodName(WidgetMethod::HostHello), QStringLiteral("host.hello"));
    QCOMPARE(my_dock::widgets::methodName(WidgetMethod::WidgetAdd), QStringLiteral("widget.add"));
    QCOMPARE(my_dock::widgets::methodName(WidgetMethod::WidgetChanged),
             QStringLiteral("widget.changed"));
    QCOMPARE(my_dock::widgets::methodName(WidgetMethod::WidgetQuarantined),
             QStringLiteral("widget.quarantined"));
    QCOMPARE(my_dock::widgets::methodName(WidgetMethod::HostShutdown),
             QStringLiteral("host.shutdown"));

    // 不认识的方法名返回 false，解析结果不被改写
    WidgetMethod untouched = WidgetMethod::HostPing;
    QVERIFY(!my_dock::widgets::parseMethod(QStringLiteral("widget.nope"), &untouched));
    QCOMPARE(untouched, WidgetMethod::HostPing);
    QVERIFY(!my_dock::widgets::parseMethod(QString(), nullptr));

    // 错误码名称往返
    const QList<ErrorCode> codes{ErrorCode::UnknownMethod,   ErrorCode::UnknownType,
                                 ErrorCode::UnknownInstance, ErrorCode::InvalidParams,
                                 ErrorCode::Internal,        ErrorCode::AlreadyExists};
    QStringList names;
    for (const ErrorCode code : codes)
    {
        const QString name = my_dock::widgets::errorCodeName(code);
        QVERIFY(!name.isEmpty());
        names.append(name);
        ErrorCode parsed = ErrorCode::Internal;
        QVERIFY(my_dock::widgets::parseErrorCode(name, &parsed));
        QCOMPARE(parsed, code);
    }
    QCOMPARE(names.size(), 6);
    QCOMPARE(QSet<QString>(names.cbegin(), names.cend()).size(), 6);
    QVERIFY(!my_dock::widgets::parseErrorCode(QStringLiteral("nope"), nullptr));

    // 方法表是解析的唯一来源：allWidgetMethods() 必须覆盖两个方向的全部方法
    const QList<WidgetMethod> all = my_dock::widgets::allWidgetMethods();
    QCOMPARE(all.size(), 12);
    QSet<qint32> expectedIds;
    for (const WidgetMethod method : dockToHost + hostToDock)
    {
        expectedIds.insert(static_cast<qint32>(method));
    }
    QSet<qint32> actualIds;
    for (const WidgetMethod method : all)
    {
        actualIds.insert(static_cast<qint32>(method));
        WidgetMethod parsed = WidgetMethod::HostError;
        QVERIFY(my_dock::widgets::parseMethod(my_dock::widgets::methodName(method), &parsed));
        QCOMPARE(parsed, method);
    }
    QCOMPARE(actualIds, expectedIds);
}

void WidgetContractTest::builtinTypes()
{
    const QList<WidgetType> types = my_dock::widgets::builtinWidgetTypes();
    QCOMPARE(types.size(), 8);

    // 名称、显示名、图标、默认尺寸：全部非空，且互不重复（防复制粘贴漏改）
    const QStringList expectedNames{QStringLiteral("clock"),   QStringLiteral("calendar"),
                                    QStringLiteral("sysmon"),  QStringLiteral("spectrum"),
                                    QStringLiteral("battery"), QStringLiteral("todo"),
                                    QStringLiteral("notes"),   QStringLiteral("weather")};
    QStringList names;
    QStringList displayNames;
    QStringList icons;
    for (const WidgetType type : types)
    {
        const QString name = my_dock::widgets::widgetTypeName(type);
        QVERIFY(!name.isEmpty());
        names.append(name);

        const QString displayName = my_dock::widgets::widgetTypeDisplayName(type);
        QVERIFY(!displayName.isEmpty());
        displayNames.append(displayName);

        const QString icon = my_dock::widgets::widgetTypeIconPath(type);
        QVERIFY(icon.startsWith(QStringLiteral(":/icons/ui/")));
        QVERIFY(icon.endsWith(QStringLiteral(".svg")));
        icons.append(icon);

        const QSize size = my_dock::widgets::widgetTypeDefaultSize(type);
        QVERIFY(size.isValid());
        QVERIFY(size.width() >= 96);
        QVERIFY(size.height() >= 64);

        WidgetType parsed = WidgetType::Weather;
        QVERIFY(my_dock::widgets::parseWidgetType(name, &parsed));
        QCOMPARE(parsed, type);
    }
    QCOMPARE(names, expectedNames);
    QCOMPARE(QSet<QString>(displayNames.cbegin(), displayNames.cend()).size(), 8);

    // 默认尺寸是契约值（scale = 100 的逻辑像素），逐项锁定，别只断言下界
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Clock), QSize(220, 96));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Calendar), QSize(300, 260));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::SysMon), QSize(260, 150));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Spectrum), QSize(320, 120));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Battery), QSize(220, 100));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Todo), QSize(280, 300));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Notes), QSize(280, 240));
    QCOMPARE(my_dock::widgets::widgetTypeDefaultSize(WidgetType::Weather), QSize(300, 220));
    QCOMPARE(QSet<QString>(icons.cbegin(), icons.cend()).size(), 8);

    // 不认识类型名返回 false（第三方 type 是反向域名，不属于内置枚举）
    WidgetType untouched = WidgetType::Clock;
    QVERIFY(!my_dock::widgets::parseWidgetType(QStringLiteral("com.example.stocks"), &untouched));
    QCOMPARE(untouched, WidgetType::Clock);
}

void WidgetContractTest::defaultSettings()
{
    using namespace my_dock::widgets;

    QCOMPARE(defaultWidgetSettings(WidgetType::Clock),
             (QJsonObject{{QStringLiteral("format24h"), true},
                          {QStringLiteral("showSeconds"), false},
                          {QStringLiteral("showDate"), true}}));

    QCOMPARE(defaultWidgetSettings(WidgetType::Calendar),
             (QJsonObject{{QStringLiteral("weekStartsMonday"), true}}));

    QCOMPARE(defaultWidgetSettings(WidgetType::SysMon),
             (QJsonObject{{QStringLiteral("showCpu"), true},
                          {QStringLiteral("showMemory"), true},
                          {QStringLiteral("showDisk"), true},
                          {QStringLiteral("showNetwork"), true},
                          {QStringLiteral("disk"), QStringLiteral("C:")}}));

    QCOMPARE(defaultWidgetSettings(WidgetType::Spectrum),
             (QJsonObject{{QStringLiteral("bands"), 32}}));

    QCOMPARE(defaultWidgetSettings(WidgetType::Battery),
             (QJsonObject{{QStringLiteral("showTime"), true}}));

    QCOMPARE(defaultWidgetSettings(WidgetType::Weather),
             (QJsonObject{{QStringLiteral("location"), QString()},
                          {QStringLiteral("refreshMinutes"), 30}}));

    // 待办与便签没有设置项，只有正文上限常量
    QVERIFY(defaultWidgetSettings(WidgetType::Todo).isEmpty());
    QVERIFY(defaultWidgetSettings(WidgetType::Notes).isEmpty());

    QCOMPARE(kTodoMaxItems, 200);
    QCOMPARE(kTodoMaxTextLength, 500);
    QCOMPARE(kNotesMaxBytes, 64 * 1024);
    QCOMPARE(kMinSpectrumBands, 16);
    QCOMPARE(kMaxSpectrumBands, 64);
    QCOMPARE(kMinWeatherRefreshMinutes, 15);
    QCOMPARE(kMaxWeatherRefreshMinutes, 180);
    QCOMPARE(kDefaultWeatherRefreshMinutes, 30);
    QCOMPARE(kLocationCacheHours, 24);

    // Open-Meteo 免费层要求显示署名（契约 §8）
    QVERIFY(weatherAttributionText().contains(QStringLiteral("Open-Meteo.com")));
    QCOMPARE(weatherAttributionUrl(), QStringLiteral("https://open-meteo.com/"));
}

void WidgetContractTest::settingsRoundTrip()
{
    using namespace my_dock::widgets;

    // 空对象：全部字段取默认值
    QCOMPARE(ClockSettings::fromJson({}).toJson(), ClockSettings{}.toJson());
    QCOMPARE(SysMonSettings::fromJson({}).toJson(), SysMonSettings{}.toJson());
    QCOMPARE(WeatherSettings::fromJson({}).toJson(), WeatherSettings{}.toJson());

    // 全量写入后读回：类型与值都不变
    ClockSettings clock;
    clock.format24h = false;
    clock.showSeconds = true;
    clock.showDate = false;
    QCOMPARE(ClockSettings::fromJson(clock.toJson()).toJson(), clock.toJson());

    SysMonSettings sysmon;
    sysmon.showCpu = false;
    sysmon.showNetwork = false;
    sysmon.disk = QStringLiteral("D:");
    QCOMPARE(SysMonSettings::fromJson(sysmon.toJson()).toJson(), sysmon.toJson());

    WeatherSettings weather;
    weather.location = QStringLiteral("武汉");
    weather.refreshMinutes = 45;
    QCOMPARE(WeatherSettings::fromJson(weather.toJson()).toJson(), weather.toJson());

    // 类型不符的字段回落默认值，不当成 0 / 空
    const QJsonObject broken{{QStringLiteral("showSeconds"), QStringLiteral("yes")},
                             {QStringLiteral("bands"), QStringLiteral("32")},
                             {QStringLiteral("refreshMinutes"), true}};
    QCOMPARE(ClockSettings::fromJson(broken).showSeconds, ClockSettings{}.showSeconds);
    QCOMPARE(SpectrumSettings::fromJson(broken).bands, SpectrumSettings{}.bands);
    QCOMPARE(WeatherSettings::fromJson(broken).refreshMinutes, WeatherSettings{}.refreshMinutes);
}

void WidgetContractTest::instanceDefaults()
{
    const my_dock::widgets::WidgetInstance instance;
    QCOMPARE(instance.scale, 100);
    QVERIFY(!instance.locked);
    QVERIFY(instance.visible);
    QVERIFY(!instance.quarantined);
    QVERIFY(instance.id.isEmpty());
    QVERIFY(instance.settings.isEmpty());

    // 缩放档位：50 / 75 / 100 / 125 / 150 / 175 / 200
    QCOMPARE(my_dock::widgets::kMinWidgetScale, 50);
    QCOMPARE(my_dock::widgets::kMaxWidgetScale, 200);
    QCOMPARE(my_dock::widgets::kWidgetScaleStep, 25);
    QCOMPARE((my_dock::widgets::kMaxWidgetScale - my_dock::widgets::kMinWidgetScale) %
                 my_dock::widgets::kWidgetScaleStep,
             0);
}

void WidgetContractTest::hostApiShape()
{
    using my_dock::widgets::WidgetContext;
    using my_dock::widgets::WidgetDescriptor;
    using my_dock::widgets::WidgetStorage;

    // 上下文与存储都是纯接口：子模块 B 提供实现，本文件不链接任何实现
    static_assert(std::is_abstract<WidgetContext>::value,
                  "WidgetContext 必须是纯接口，实现留在宿主侧");
    static_assert(std::is_abstract<WidgetStorage>::value,
                  "WidgetStorage 必须是纯接口，实现留在宿主侧");
    static_assert(std::has_virtual_destructor<WidgetContext>::value,
                  "WidgetContext 需要虚析构，否则经基类指针卸载会漏回收");
    static_assert(std::has_virtual_destructor<WidgetStorage>::value, "WidgetStorage 需要虚析构");

    // 注册信息默认不联网：天气是唯一声明 requiresNetwork 的内置小部件
    const WidgetDescriptor descriptor;
    QVERIFY(!descriptor.requiresNetwork);

    // 日志级别由低到高排列，宿主按级别过滤
    QVERIFY(my_dock::widgets::WidgetLogLevel::Debug < my_dock::widgets::WidgetLogLevel::Info);
    QVERIFY(my_dock::widgets::WidgetLogLevel::Info < my_dock::widgets::WidgetLogLevel::Warning);
    QVERIFY(my_dock::widgets::WidgetLogLevel::Warning < my_dock::widgets::WidgetLogLevel::Critical);
}

void WidgetContractTest::hotkeyDefaults()
{
    using my_dock::core::DockSettings;
    using my_dock::core::HotkeySettings;

    // 默认键位是契约值：改错会让每个用户的按键行为都变，必须有测试看守
    const HotkeySettings hotkeys;
    QCOMPARE(hotkeys.toggleDock, QStringLiteral("Alt+D"));
    QCOMPARE(hotkeys.launchPad, QStringLiteral("Alt+Q"));
    QCOMPARE(hotkeys.toggleWidgets, QStringLiteral("Alt+W"));
    QCOMPARE(hotkeys.toggleDesktopIcons, QStringLiteral("Alt+I"));
    QVERIFY(hotkeys.powerMenu.isEmpty());
    QVERIFY(hotkeys.systemSettings.isEmpty());

    // 隐藏 dock 已有 Alt+D，不再绑定重复的 Alt+H
    QVERIFY(hotkeys.toggleDock != QStringLiteral("Alt+H"));

    // DockSettings 必须把快捷键一并带出来，且默认值仍是首次运行的取值
    const DockSettings settings;
    QCOMPARE(settings.hotkeys.toggleWidgets, QStringLiteral("Alt+W"));
    QVERIFY(settings.autoHide);
    QCOMPARE(settings.skin, QStringLiteral("default"));
}

void WidgetContractTest::jsonIntegerSafety()
{
    using namespace my_dock::widgets;

    // 超出 qint32 的 JSON 数字不能让 static_cast 踩未定义行为，一律回落默认值
    const QJsonObject extreme{{QStringLiteral("bands"), 1e20},
                              {QStringLiteral("refreshMinutes"), -1e20}};
    QCOMPARE(SpectrumSettings::fromJson(extreme).bands, SpectrumSettings{}.bands);
    QCOMPARE(WeatherSettings::fromJson(extreme).refreshMinutes, WeatherSettings{}.refreshMinutes);

    // 边界值合法转换：区间截断是 WidgetStore 的职责，这里必须原样读出来
    const QJsonObject boundary{{QStringLiteral("bands"), 16},
                               {QStringLiteral("refreshMinutes"), 180}};
    QCOMPARE(SpectrumSettings::fromJson(boundary).bands, 16);
    QCOMPARE(WeatherSettings::fromJson(boundary).refreshMinutes, 180);

    // 配额常量必须自洽：待办最坏情况（每条 500 字符按 UTF-8 3 字节算）与便签上限
    // 都要装得进单实例存储上限，否则「合法的内容却存不下」
    const qint64 todoWorstCaseBytes = static_cast<qint64>(kTodoMaxItems) * kTodoMaxTextLength * 3;
    QVERIFY2(todoWorstCaseBytes <= kWidgetStorageMaxBytes,
             "待办最坏情况超出存储上限，用户数据会被静默丢弃");
    QVERIFY(kNotesMaxBytes <= kWidgetStorageMaxBytes);
    QVERIFY(kMinSpectrumBands <= kMaxSpectrumBands);
    QVERIFY(kMinWeatherRefreshMinutes <= kDefaultWeatherRefreshMinutes);
    QVERIFY(kDefaultWeatherRefreshMinutes <= kMaxWeatherRefreshMinutes);
}

QTEST_GUILESS_MAIN(WidgetContractTest)
#include "tst_widgetcontract.moc"
