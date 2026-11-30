/**
 * @file   WidgetTypes.hpp
 * @brief  小部件数据契约：8 种内置类型、设置结构、实例结构与第三方清单结构。
 *
 * @details
 * 本文件是唯一**数据**契约，`src/widgets/`、`src/widgethost/` 下的所有子模块
 * 都对照它开发，避免各自定义一份字段导致 `widgets.json` 语义漂移：
 * - 类型标识、显示名、默认尺寸与图标；
 * - 8 种小部件的 settings 结构体与默认值（契约 [docs/widget-host.md] §7）；
 * - `widgets.json` 的实例结构与量化范围（§5）；
 * - `widget.json` 清单与 settings 字段结构（§10.2 只定义结构，不解析）。
 *
 * 宿主 API（`WidgetContext` / `WidgetStorage` / `WidgetFactory` / `WidgetRegistrar`）
 * 在 [WidgetContext.hpp](WidgetContext.hpp) 里，两者按「数据 / 生命周期」拆开：
 * 本文件只依赖 QtCore，生命周期接口还要引用 `render::SkinSpec`。
 *
 * @note
 * - 只依赖 QtCore，不依赖 QWidget、Win32 与绘图层，因此可直接无 GUI 单测。
 * - 小部件类型与设置一律以**字符串 + JSON** 为线上与落盘形态；结构体只是内存视图，
 *   读写都要经过本文件里的 `fromJson()`（缺失补默认值），越界值由
 *   `WidgetStore` 的归一化负责截断（见 §5）。
 * - 默认值改动必须同步 [docs/widget-host.md] §7 的表格；`tests/WidgetContract_test.cpp`
 *   锁住了这里的默认值，改了会直接测出来。
 */

#pragma once

#include <QCoreApplication>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QtGlobal>
#include <QtMath>
#include <array>
#include <limits>

namespace my_dock::widgets
{
/// 缩放档位下限（百分比）。
inline constexpr qint32 kMinWidgetScale = 50;

/// 缩放档位上限（百分比）。
inline constexpr qint32 kMaxWidgetScale = 200;

/// 缩放档位步进（百分比）：50、75、100、…、200。
inline constexpr qint32 kWidgetScaleStep = 25;

/**
 * @brief 把缩放百分比对齐到合法档位。
 * @param percent 任意百分比（可能越界）。
 * @return 先夹到 [kMinWidgetScale, kMaxWidgetScale]，再对齐到最近的 kWidgetScaleStep 档位。
 * @note 例：10 → 50，130 → 125，260 → 200。截断而不是回落默认值。
 */
inline qint32 normalizedScalePercent(qint32 percent)
{
    // 先夹到区间再对齐档位：越界值截断到边界档位，不回落默认值
    const qint32 clamped = qBound(kMinWidgetScale, percent, kMaxWidgetScale);
    const qint32 snapped = ((clamped + kWidgetScaleStep / 2) / kWidgetScaleStep) * kWidgetScaleStep;
    return qBound(kMinWidgetScale, snapped, kMaxWidgetScale);
}

/// 待办最多条数。
inline constexpr qint32 kTodoMaxItems = 200;

/// 待办单条正文最大字符数。
inline constexpr qint32 kTodoMaxTextLength = 500;

/// 便签正文最大字节数（UTF-8）。
inline constexpr qint32 kNotesMaxBytes = 64 * 1024;

/// 单实例数据文件上限（字节）：`widget-data/<instanceId>.json` 的硬上限。
/// 512 KiB ≫ 待办最坏情况（kTodoMaxItems × kTodoMaxTextLength × 3 字节 ≈ 293 KiB），
/// 保证按条数与字符数都合法的待办一定写得下（契约 §10.4 里 256 KiB 是第三方插件
/// `storage.set` 的额度，内置小部件用这里的上限）。
inline constexpr qint32 kWidgetStorageMaxBytes = 512 * 1024;

/// 单实例数据写入的防抖时长（毫秒）：连续编辑只在最后一次之后落盘。
inline constexpr qint32 kWidgetStorageDebounceMs = 1000;

/// 频谱频段数下限。
inline constexpr qint32 kMinSpectrumBands = 16;

/// 频谱频段数上限。
inline constexpr qint32 kMaxSpectrumBands = 64;

/// 天气刷新间隔下限（分钟）。
inline constexpr qint32 kMinWeatherRefreshMinutes = 15;

/// 天气刷新间隔上限（分钟）。
inline constexpr qint32 kMaxWeatherRefreshMinutes = 180;

/// 天气默认刷新间隔（分钟）。
inline constexpr qint32 kDefaultWeatherRefreshMinutes = 30;

/// 定位结果缓存有效期（小时）。
inline constexpr qint32 kLocationCacheHours = 24;

/// 天气数据署名文本：Open-Meteo 免费层要求显示在数据旁（CC BY 4.0）。
inline QString weatherAttributionText()
{
    return QStringLiteral("Weather data by Open-Meteo.com");
}

/// 天气数据署名链接：点击后用浏览器打开。
inline QString weatherAttributionUrl()
{
    return QStringLiteral("https://open-meteo.com/");
}

/**
 * @brief 内置小部件类型。
 *
 * @note 落盘与线上传输一律用 `widgetTypeName()` 的字符串，枚举值只在进程内使用。
 *       第三方小部件的 `type` 是清单里的反向域名，不属于这个枚举（当前不加载）。
 */
enum class WidgetType : qint32
{
    Clock = 0,     ///< 数字时钟 + 日期
    Calendar = 1,  ///< 公历月历
    SysMon = 2,    ///< CPU / 内存 / 磁盘 / 网络
    Spectrum = 3,  ///< 系统音频频谱
    Battery = 4,   ///< 电量、充电状态、剩余时间
    Todo = 5,      ///< 待办列表
    Notes = 6,     ///< 多行便签
    Weather = 7,   ///< 当前天气 + 3 天预报（唯一联网的小部件）

    Count = 8  ///< 哨兵：不是真实类型，只用于校验描述表是否漏项
};

/**
 * @brief 从 JSON 读一个整数。
 * @param value JSON 值。
 * @param fallback 不是数字或超出 `qint32` 安全范围时使用的默认值。
 * @return 整数值；超出 `qint32` 范围时返回 `fallback`。
 * @note 直接 `static_cast<qint32>(double)` 在越界时是未定义行为，而 `widgets.json`
 *       与 `widget.configure` 的数值都来自用户可编辑的 JSON，因此必须先判范围。
 *       区间截断（如 16–64）仍由 `WidgetStore` 的归一化负责，这里只保证转换合法。
 */
inline qint32 intFromJson(const QJsonValue& value, qint32 fallback)
{
    if (!value.isDouble())
    {
        return fallback;
    }
    const qreal number = value.toDouble();
    if (!qIsFinite(number) || number < static_cast<qreal>(std::numeric_limits<qint32>::min()) ||
        number > static_cast<qreal>(std::numeric_limits<qint32>::max()))
    {
        return fallback;
    }
    return static_cast<qint32>(number);
}

/**
 * @brief 时钟小部件设置（契约 §7）。
 */
struct ClockSettings
{
    bool format24h{true};     ///< 24 小时制；false 为 12 小时制
    bool showSeconds{false};  ///< 显示秒；不显示时刷新对齐到整分
    bool showDate{true};      ///< 显示日期行

    /**
     * @brief 从 JSON 读设置。
     * @param object 归一化前的设置对象。
     * @return 缺失或类型不符的字段取默认值。
     */
    static ClockSettings fromJson(const QJsonObject& object)
    {
        ClockSettings settings;
        settings.format24h = object.value(QStringLiteral("format24h")).toBool(settings.format24h);
        settings.showSeconds =
            object.value(QStringLiteral("showSeconds")).toBool(settings.showSeconds);
        settings.showDate = object.value(QStringLiteral("showDate")).toBool(settings.showDate);
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 三个字段全量写出。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("format24h"), format24h},
                {QStringLiteral("showSeconds"), showSeconds},
                {QStringLiteral("showDate"), showDate}};
    }
};

/**
 * @brief 日历小部件设置（契约 §7）。
 */
struct CalendarSettings
{
    bool weekStartsMonday{true};  ///< 一周从周一开始；false 为周日

    /**
     * @brief 从 JSON 读设置。
     * @param object 设置对象。
     * @return 缺失字段取默认值。
     */
    static CalendarSettings fromJson(const QJsonObject& object)
    {
        CalendarSettings settings;
        settings.weekStartsMonday =
            object.value(QStringLiteral("weekStartsMonday")).toBool(settings.weekStartsMonday);
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 全量字段。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("weekStartsMonday"), weekStartsMonday}};
    }
};

/**
 * @brief 系统监控小部件设置（契约 §7）。
 *
 * @note `disk` 只允许单个盘符（如 `"C:"`），空串表示不显示磁盘项；
 *       盘符不存在时该项显示为未知，由小部件自己兜底。
 */
struct SysMonSettings
{
    bool showCpu{true};                  ///< 显示 CPU 占用
    bool showMemory{true};               ///< 显示内存占用
    bool showDisk{true};                 ///< 显示磁盘占用
    bool showNetwork{true};              ///< 显示网络上下行
    QString disk{QStringLiteral("C:")};  ///< 磁盘盘符

    /**
     * @brief 从 JSON 读设置。
     * @param object 设置对象。
     * @return 缺失字段取默认值。
     */
    static SysMonSettings fromJson(const QJsonObject& object)
    {
        SysMonSettings settings;
        settings.showCpu = object.value(QStringLiteral("showCpu")).toBool(settings.showCpu);
        settings.showMemory =
            object.value(QStringLiteral("showMemory")).toBool(settings.showMemory);
        settings.showDisk = object.value(QStringLiteral("showDisk")).toBool(settings.showDisk);
        settings.showNetwork =
            object.value(QStringLiteral("showNetwork")).toBool(settings.showNetwork);
        const QJsonValue disk = object.value(QStringLiteral("disk"));
        if (disk.isString())
        {
            settings.disk = disk.toString().trimmed();
        }
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 全量字段。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("showCpu"), showCpu},
                {QStringLiteral("showMemory"), showMemory},
                {QStringLiteral("showDisk"), showDisk},
                {QStringLiteral("showNetwork"), showNetwork},
                {QStringLiteral("disk"), disk}};
    }
};

/**
 * @brief 频谱小部件设置（契约 §7）。
 */
struct SpectrumSettings
{
    qint32 bands{32};  ///< 频段数 16–64

    /**
     * @brief 从 JSON 读设置。
     * @param object 设置对象。
     * @return 缺失或类型不符时取默认值；越界截断由 WidgetStore 的归一化负责。
     */
    static SpectrumSettings fromJson(const QJsonObject& object)
    {
        SpectrumSettings settings;
        settings.bands = intFromJson(object.value(QStringLiteral("bands")), settings.bands);
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 全量字段。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("bands"), bands}};
    }
};

/**
 * @brief 电池小部件设置（契约 §7）。
 */
struct BatterySettings
{
    bool showTime{true};  ///< 显示剩余时间

    /**
     * @brief 从 JSON 读设置。
     * @param object 设置对象。
     * @return 缺失字段取默认值。
     */
    static BatterySettings fromJson(const QJsonObject& object)
    {
        BatterySettings settings;
        settings.showTime = object.value(QStringLiteral("showTime")).toBool(settings.showTime);
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 全量字段。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("showTime"), showTime}};
    }
};

/**
 * @brief 天气小部件设置（契约 §7、§8）。
 *
 * @note `location` 为空表示走自动定位（IP → 系统定位）；非空时优先按手动地点解析，
 *       可以是城市名（经 Open-Meteo 地理编码）或 `"纬度,经度"`。
 */
struct WeatherSettings
{
    QString location;                                      ///< 手动地点，空串表示自动定位
    qint32 refreshMinutes{kDefaultWeatherRefreshMinutes};  ///< 刷新间隔 15–180 分钟

    /**
     * @brief 从 JSON 读设置。
     * @param object 设置对象。
     * @return 缺失字段取默认值；间隔越界截断由 WidgetStore 的归一化负责。
     */
    static WeatherSettings fromJson(const QJsonObject& object)
    {
        WeatherSettings settings;
        const QJsonValue location = object.value(QStringLiteral("location"));
        if (location.isString())
        {
            settings.location = location.toString().trimmed();
        }
        settings.refreshMinutes =
            intFromJson(object.value(QStringLiteral("refreshMinutes")), settings.refreshMinutes);
        return settings;
    }

    /**
     * @brief 序列化为 JSON。
     * @return 全量字段。
     */
    QJsonObject toJson() const
    {
        return {{QStringLiteral("location"), location},
                {QStringLiteral("refreshMinutes"), refreshMinutes}};
    }
};

/**
 * @brief 一种内置类型的静态描述：线上名称、显示名、图标、默认尺寸与默认设置。
 *
 * @note 8 种内置类型只在这张表里描述一次：新增类型时改 `WidgetType` 枚举与本表，
 *       名称解析、添加菜单顺序、显示名、图标、默认尺寸与默认设置都会自动跟上。
 */
struct WidgetTypeTraits
{
    WidgetType type;                   ///< 类型枚举
    const char* name;                  ///< 线上名称（落盘与协议里的字符串）
    const char* displayName;           ///< 中文显示名原文，经 `translate()` 取译文
    const char* iconPath;              ///< 图标资源路径
    qint32 defaultWidth;               ///< 默认内容宽度（逻辑像素，scale = 100）
    qint32 defaultHeight;              ///< 默认内容高度（逻辑像素，scale = 100）
    QJsonObject (*defaultSettings)();  ///< 默认设置工厂；待办、便签返回空对象
};

/// @brief 待办与便签没有设置项。
inline QJsonObject emptyDefaultSettings()
{
    return {};
}

/// @brief 时钟的默认设置。
inline QJsonObject clockDefaultSettings()
{
    return ClockSettings{}.toJson();
}

/// @brief 日历的默认设置。
inline QJsonObject calendarDefaultSettings()
{
    return CalendarSettings{}.toJson();
}

/// @brief 系统监控的默认设置。
inline QJsonObject sysMonDefaultSettings()
{
    return SysMonSettings{}.toJson();
}

/// @brief 频谱的默认设置。
inline QJsonObject spectrumDefaultSettings()
{
    return SpectrumSettings{}.toJson();
}

/// @brief 电池的默认设置。
inline QJsonObject batteryDefaultSettings()
{
    return BatterySettings{}.toJson();
}

/// @brief 天气的默认设置。
inline QJsonObject weatherDefaultSettings()
{
    return WeatherSettings{}.toJson();
}

/**
 * @brief 8 种内置类型的描述表。
 * @note 表格顺序就是右键菜单「添加小部件」的顺序，也是 `builtinWidgetTypes()` 的顺序。
 * @note 显示名用 `QT_TRANSLATE_NOOP` 标注上下文与原文：它只展开成字符串本身，
 *       不参与运行期查找，但能让 lupdate 扫到这些需要翻译的文本。
 */
inline constexpr std::array<WidgetTypeTraits, 8> kWidgetTypeTraits{{
    {WidgetType::Clock, "clock", QT_TRANSLATE_NOOP("my_dock::widgets", "时钟"),
     ":/icons/ui/clock.svg", 220, 96, &clockDefaultSettings},
    {WidgetType::Calendar, "calendar", QT_TRANSLATE_NOOP("my_dock::widgets", "日历"),
     ":/icons/ui/calendar.svg", 300, 260, &calendarDefaultSettings},
    {WidgetType::SysMon, "sysmon", QT_TRANSLATE_NOOP("my_dock::widgets", "系统监控"),
     ":/icons/ui/device-desktop-analytics.svg", 260, 150, &sysMonDefaultSettings},
    {WidgetType::Spectrum, "spectrum", QT_TRANSLATE_NOOP("my_dock::widgets", "频谱"),
     ":/icons/ui/wave-sine.svg", 320, 120, &spectrumDefaultSettings},
    {WidgetType::Battery, "battery", QT_TRANSLATE_NOOP("my_dock::widgets", "电池"),
     ":/icons/ui/gauge.svg", 220, 100, &batteryDefaultSettings},
    {WidgetType::Todo, "todo", QT_TRANSLATE_NOOP("my_dock::widgets", "待办"),
     ":/icons/ui/layout-dashboard.svg", 280, 300, &emptyDefaultSettings},
    {WidgetType::Notes, "notes", QT_TRANSLATE_NOOP("my_dock::widgets", "便签"),
     ":/icons/ui/apps.svg", 280, 240, &emptyDefaultSettings},
    {WidgetType::Weather, "weather", QT_TRANSLATE_NOOP("my_dock::widgets", "天气"),
     ":/icons/ui/cloud.svg", 300, 220, &weatherDefaultSettings},
}};

/**
 * @brief 描述表是否恰好覆盖每个类型各一次。
 * @return 每个枚举值都恰好出现一次返回 true。
 * @note 只在编译期用：表长对了但漏了某个类型、同时把另一个类型写了两次（或塞进哨兵值）时，
 *       只查重复是查不出来的，所以按枚举逐个计数。
 */
constexpr bool widgetTypeTraitsCoverEachTypeOnce()
{
    for (qint32 type = 0; type < static_cast<qint32>(WidgetType::Count); ++type)
    {
        std::size_t hits = 0;
        for (const WidgetTypeTraits& traits : kWidgetTypeTraits)
        {
            if (static_cast<qint32>(traits.type) == type)
            {
                ++hits;
            }
        }
        if (hits != 1)
        {
            return false;
        }
    }
    return true;
}

// 表长必须等于枚举哨兵：新增类型却没加进表时，这里直接编译失败；
// 第二条再挡住「少写一个、另一个写两遍」这种长度仍然相等的情况
static_assert(kWidgetTypeTraits.size() == static_cast<std::size_t>(WidgetType::Count),
              "新增 WidgetType 变体后必须同步追加到 kWidgetTypeTraits");
static_assert(widgetTypeTraitsCoverEachTypeOnce(),
              "kWidgetTypeTraits 里每个 WidgetType 必须恰好出现一次");

/**
 * @brief 按类型查描述表。
 * @param type 内置类型。
 * @return 对应表项；表由上面的 `static_assert` 保证覆盖全部枚举值，这里的兜底只是
 *         让函数总有返回值（传入 `WidgetType::Count` 这类非法值时才走到）。
 */
inline const WidgetTypeTraits& widgetTypeTraits(WidgetType type)
{
    for (const WidgetTypeTraits& traits : kWidgetTypeTraits)
    {
        if (traits.type == type)
        {
            return traits;
        }
    }
    return kWidgetTypeTraits.front();
}

/**
 * @brief 取类型的线上名称。
 * @param type 内置类型。
 * @return 形如 `clock` 的字符串。
 */
inline QString widgetTypeName(WidgetType type)
{
    return QString::fromLatin1(widgetTypeTraits(type).name);
}

/**
 * @brief 解析类型名称。
 * @param text `widgets.json` 或 `widget.add` 里的类型原文。
 * @param type 解析成功时写入类型枚举。
 * @return 认识该类型返回 true；否则返回 false，调用方回 `unknown_type`。
 */
inline bool parseWidgetType(QStringView text, WidgetType* type)
{
    for (const WidgetTypeTraits& traits : kWidgetTypeTraits)
    {
        if (QString::fromLatin1(traits.name) != text)
        {
            continue;
        }
        if (type != nullptr)
        {
            *type = traits.type;
        }
        return true;
    }
    return false;
}

/**
 * @brief 全部内置类型，顺序即右键菜单「添加小部件」的顺序。
 * @return 8 个类型的列表。
 */
inline QList<WidgetType> builtinWidgetTypes()
{
    QList<WidgetType> types;
    types.reserve(static_cast<qsizetype>(kWidgetTypeTraits.size()));
    for (const WidgetTypeTraits& traits : kWidgetTypeTraits)
    {
        types.append(traits.type);
    }
    return types;
}

/**
 * @brief 取类型的界面显示名。
 * @param type 内置类型。
 * @return 中文显示名；随语言翻译。
 * @note 用 QCoreApplication::translate 而不是 tr()：本文件不属于某个 QObject 子类。
 */
inline QString widgetTypeDisplayName(WidgetType type)
{
    return QCoreApplication::translate("my_dock::widgets", widgetTypeTraits(type).displayName);
}

/**
 * @brief 取类型的图标资源路径。
 * @param type 内置类型。
 * @return `:/icons/ui/<name>.svg` 形式的资源路径（见 assets/README.md）。
 */
inline QString widgetTypeIconPath(WidgetType type)
{
    return QString::fromLatin1(widgetTypeTraits(type).iconPath);
}

/**
 * @brief 取类型的默认窗口尺寸（逻辑像素，scale = 100）。
 * @param type 内置类型。
 * @return 默认尺寸；缩放档位在此基础上按百分比换算。
 */
inline QSize widgetTypeDefaultSize(WidgetType type)
{
    const WidgetTypeTraits& traits = widgetTypeTraits(type);
    return QSize(traits.defaultWidth, traits.defaultHeight);
}

/**
 * @brief 取某个类型的默认设置。
 * @param type 内置类型。
 * @return 默认设置对象；待办与便签没有设置，返回空对象。
 * @note `WidgetStore` 用它补缺失字段，`widget.add` 用它初始化新实例。
 */
inline QJsonObject defaultWidgetSettings(WidgetType type)
{
    return widgetTypeTraits(type).defaultSettings();
}

/**
 * @brief `widgets.json` 里的一条实例记录（契约 §5）。
 *
 * @note `screen` 保存 `QScreen::name()`（如 `\\.\DISPLAY1`）；所在屏幕断开时由
 *       `WidgetStore` 把位置拉回主屏可见区。`quarantined` 为真表示该实例创建即崩溃、
 *       已被隔离，仍保留在文件里等用户重试或移除（§4）。
 */
struct WidgetInstance
{
    QString id;                          ///< 实例 id，形如 `w-3f2a`，由宿生成
    WidgetType type{WidgetType::Clock};  ///< 内置类型
    QString screen;                      ///< 所在屏幕名
    QPoint pos;                          ///< 窗口左上角（逻辑像素）
    qint32 scale{100};                   ///< 缩放百分比 50–200，步进 25
    bool locked{false};                  ///< 锁定：不可拖动且鼠标穿透
    bool visible{true};                  ///< 是否显示
    bool quarantined{false};             ///< 是否被崩溃隔离
    QJsonObject settings;                ///< 归一化后的设置

    /**
     * @brief 序列化为 `instances` 数组的一项。
     * @return 字段全量写出的 JSON 对象（实现见 WidgetStore.cpp）。
     */
    QJsonObject toJson() const;

    /**
     * @brief 从 `instances` 数组的一项还原实例。
     * @param object 单项 JSON 对象。
     * @param instance 解析成功时写入实例。
     * @return 类型可识别且 id 非空返回 true；否则返回 false，调用方跳过该项。
     * @note 缺字段用默认值，越界数值截断到合法区间（实现见 WidgetStore.cpp）。
     */
    static bool fromJson(const QJsonObject& object, WidgetInstance* instance);
};

/**
 * @brief `widget.json` 里 settings 字段表的一项（契约 §10.2）。
 *
 * @note 只定义结构，不解析第三方清单；内置小部件的设置归一化走
 *       `defaultWidgetSettings()` 与各结构体的 `fromJson()`。
 */
struct WidgetSettingField
{
    QString key;                             ///< 设置键
    QString type{QStringLiteral("string")};  ///< `bool` / `int` / `string` / `enum`
    QJsonValue minimum;                      ///< `int` 的下界，缺省为 Null 表示不限
    QJsonValue maximum;                      ///< `int` 的上界，缺省为 Null 表示不限
    QStringList options;                     ///< `enum` 的候选值
    QJsonValue defaultValue;                 ///< 默认值
};

/**
 * @brief 第三方小部件清单 `widget.json`（契约 §10.2）。
 *
 * @note 不扫描、不加载第三方目录：`%LOCALAPPDATA%\my_dock\widgets\` 里出现清单时
 *       只忽略并记日志。这里定义结构是为了让将来的接口与今天的 `WidgetTypes` 对齐。
 */
struct WidgetManifest
{
    QString name;                             ///< 反向域名形式的全局唯一 id
    QString version;                          ///< semver
    QString enginesMydock;                    ///< 兼容的宿主 API 版本范围（对应 kWidgetApiVersion）
    QString kind{QStringLiteral("process")};  ///< `process`；`builtin` 保留给内置
    QString main;                             ///< 相对插件目录的入口可执行文件
    QStringList permissions;                  ///< 能力声明，目前只有 `network`
    QList<WidgetSettingField> settings;       ///< 设置字段表
    QJsonObject meta;                         ///< 显示元数据（displayName / description / icon）
};
/// 统一标题栏高度（逻辑像素，按缩放折算）与标题栏到内容的间距
inline constexpr qint32 kWidgetHeaderHeight = 26;
inline constexpr qint32 kWidgetHeaderGap = 6;

/**
 * @brief 小部件窗口尺寸：默认内容尺寸 + 统一标题栏占用的高度。
 * @param type 小部件类型。
 * @param scalePercent 缩放百分比。
 * @return 含标题栏的窗口尺寸。
 * @note 与 WidgetWindow::contentSize()、WidgetStore 的断屏估算共用同一口径。
 */
inline QSize widgetWindowSize(WidgetType type, qint32 scalePercent)
{
    const QSize base = widgetTypeDefaultSize(type);
    const qreal factor = static_cast<qreal>(qBound<qint32>(1, scalePercent, 400)) / 100.0;
    const qint32 header = qRound(static_cast<qreal>(kWidgetHeaderHeight) * factor);
    const qint32 gap = qRound(static_cast<qreal>(kWidgetHeaderGap) * factor);
    return QSize(
        qMax<qint32>(1, qRound(static_cast<qreal>(base.width()) * factor)),
        qMax<qint32>(1, qRound(static_cast<qreal>(base.height()) * factor)) + header + gap);
}
}  // namespace my_dock::widgets
