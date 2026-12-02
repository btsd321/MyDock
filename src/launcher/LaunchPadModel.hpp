/**
 * @file   LaunchPadModel.hpp
 * @brief  LaunchPad 数据层契约：条目模型、搜索过滤与排名。
 *
 * @details
 * 本文件是 `LaunchPadSource` 接口的数据层实现，明确两侧边界：
 * - 数据层（LaunchPadModel）负责扫描开始菜单 / 桌面 / PATH、建立条目索引，
 *   完成关键词过滤（拼音、子串、首字母缩写）。
 * - 窗口层（LaunchPadWindow）只持有 LaunchPadSource 接口指针，
 *   通过 filter / settings 取数据，不感知索引细节。
 *
 * 窗口层因此可以脱离具体实现单独编译与测试（用假数据源）。
 *
 * @note
 * - 本头文件只依赖 QtCore，不引入 Widgets / Win32，保持数据层可无 GUI 单测。
 * - 窗口层只依赖 `LaunchPadSource`：它的签名只能追加，不得删除或修改已有成员；
 *   窗口层按此契约编译，签名变更会破坏两侧并行。
 * - 条目 id 必须是稳定值（由规范化后的 target 派生），用于记录启动次数。
 */
#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

namespace my_dock::launcher
{
struct LaunchPadModelTestApi;  ///< 用例专用入口（tests/support/launcher/）
/**
 * @brief 条目来源：索引扫描的三类根目录。
 *
 * @details 用枚举而不是自由文本，避免 "programs" / "Programs" / "program" 这类拼写漂移；
 *          来源目前不落盘，只用于排障与用例分组。
 */
enum class EntrySource
{
    Programs,  ///< 开始菜单（用户 + 公共，递归）
    Desktop,   ///< 桌面（用户 + 公共，只扫当前层）
    Path,      ///< PATH 目录里的可执行文件（只扫当前层）
};

/**
 * @brief 启动台中的一个可启动条目。
 *
 * @details 索引阶段一次性填好显示所需字段，绘制路径不再访问文件系统。
 */
struct LaunchEntry
{
    QString id;            ///< 稳定标识，由规范化后的 target 派生
    QString name;          ///< 显示名，用于搜索匹配与图标下方文字
    QString target;        ///< 启动目标：本地绝对路径（exe / lnk / url 文件）或 URI
    QString iconPath;      ///< 自定义图标路径；为空时使用系统 shell 图标
    qint32 iconIndex{-1};  ///< 从 target 里取第几个图标（用户自选），-1 表示默认
    EntrySource source{EntrySource::Programs};  ///< 索引来源
    /// 网格单元下标（启动台按它摆放图标，允许中间留空）；-1 表示没有指定，按顺序紧排
    qint32 slot{-1};
};

/**
 * @brief 启动台外观设置各字段的合法区间与默认值：只在这里定义一处。
 *
 * @note 数据层（LaunchPadModel）与存储层（LaunchPadItemsStore）都通过
 *       clampLaunchPadSettings() 钳制，避免出现「内存放行 10、落盘读回 20」这类漂移。
 */
constexpr qint32 kMinIconSize = 16;
constexpr qint32 kMaxIconSize = 512;
constexpr qint32 kMinCellSizePercent = 100;
constexpr qint32 kMaxCellSizePercent = 200;
constexpr qint32 kMinBackgroundBlur = 0;
constexpr qint32 kMaxBackgroundBlur = 100;
/// 放置区域占窗口宽高的百分比下限 / 上限：下限保证区域再窄也至少能放下一列，
/// 上限即贴满窗口。
constexpr qint32 kMinAreaPercent = 20;
constexpr qint32 kMaxAreaPercent = 100;
/// 放置区域的默认百分比：四周各留 10%，与早先写死的 80% 一致。
constexpr qint32 kDefaultAreaPercent = 80;
constexpr qint32 kMinBackgroundOpacity = 0;
constexpr qint32 kMaxBackgroundOpacity = 100;
/// 背景不透明度的默认值：与历史行为一致，背景完全不透明。
constexpr qint32 kDefaultBackgroundOpacity = 100;
/// 壁纸音轨音量区间与默认值：默认 70%，避免开启声音时一上来就太响。
constexpr qint32 kMinBackgroundAudioVolume = 0;
constexpr qint32 kMaxBackgroundAudioVolume = 100;
constexpr qint32 kDefaultBackgroundAudioVolume = 70;

/**
 * @brief 启动台背景来源。
 *
 * @details 用枚举而不是「路径是否为空」表达来源，避免「系统壁纸」与
 *          「Wallpaper Engine 当前壁纸」共用同一个空路径语义。
 */
enum class LaunchPadBackgroundSource : qint32
{
    SystemWallpaper = 0,  ///< Windows 当前桌面壁纸（默认）
    SolidColor = 1,       ///< 纯色背景
    WallpaperEngine = 2,  ///< Wallpaper Engine 当前显示器壁纸
    CustomImage = 3,      ///< 用户指定图片
};

/**
 * @brief 纯色背景的默认颜色。
 * @return 形如 `#12141a` 的小写十六进制颜色。
 * @note 不用命名空间级 QString 常量：返回 QStringLiteral 的函数才是项目约定。
 */
QString defaultBackgroundColor();

/**
 * @brief 把颜色文本规范化为 `#rrggbb`。
 * @param color 用户输入或配置里的颜色文本，允许带一个前导 `#`。
 * @return 合法时返回小写 `#rrggbb`；长度或字符不合法时返回空串。
 */
QString normalizeBackgroundColor(const QString& color);

/**
 * @brief 背景来源转 JSON 字符串。
 * @param source 背景来源。
 * @return `system` / `solid` / `wallpaperEngine` / `image`。
 */
QString backgroundSourceToString(LaunchPadBackgroundSource source);

/**
 * @brief 把 JSON 字符串转成背景来源。
 * @param text JSON 里的字符串值。
 * @return 合法时返回来源；未知值返回 `std::nullopt`。
 */
std::optional<LaunchPadBackgroundSource> parseBackgroundSource(const QString& text);

/**
 * @brief 启动台外观设置；落盘由 `LaunchPadItemsStore` 负责。
 *
 * @details 启动台是「流式自动换行 + 竖向滚动」的单页布局：列数由
 *          `放置区域宽度 ÷ 槽位宽度` 自动算出，行数随条目内容增长，因此没有行列数配置。
 */
struct LaunchPadSettings
{
    qint32 iconSize{72};  ///< 图标边长（逻辑像素）
    /// 网格槽位相对图标大小的百分比（100–200）：槽位比图标大一些，图标居中放进去
    qint32 cellSizePercent{200};
    /// 放置区域占窗口宽与高的百分比（kMinAreaPercent–kMaxAreaPercent），整体居中
    qint32 areaPercent{kDefaultAreaPercent};
    bool showNames{true};  ///< 是否在图标下方显示名称
    /// 背景来源；默认系统壁纸。纯色时 `backgroundColor` 生效，指定图片时 `backgroundPath` 生效
    LaunchPadBackgroundSource backgroundSource{LaunchPadBackgroundSource::SystemWallpaper};
    QString backgroundColor{defaultBackgroundColor()};  ///< 纯色背景颜色（#rrggbb）
    /// 指定图片路径；仅 CustomImage 使用，切到其它来源时保留以便切回
    QString backgroundPath;
    qint32 backgroundBlur{0};  ///< 壁纸模糊强度，0 表示不模糊，上限 100
    /// 背景不透明度（kMinBackgroundOpacity–kMaxBackgroundOpacity）：0 完全透明、100 完全不透明
    qint32 backgroundOpacity{kDefaultBackgroundOpacity};
    /// 是否播放壁纸自带的音轨：只对动态来源（Wallpaper Engine 的视频 / 场景）有意义，默认关
    bool backgroundAudioEnabled{false};
    /// 壁纸音轨音量（kMinBackgroundAudioVolume–kMaxBackgroundAudioVolume）
    qint32 backgroundAudioVolume{kDefaultBackgroundAudioVolume};
};

/**
 * @brief 把设置钳制到合法范围。
 * @param settings 待钳制的设置。
 * @return 各字段都落在合法区间内的设置。
 * @note 这是全工程唯一的口径：LaunchPadModel::setSettings() 与
 *       LaunchPadItemsStore::parseSettings() 都调用它，保证内存里的值同样落在合法区间，
 *       不会出现写入 8、读回 16 的偏差。
 */
LaunchPadSettings clampLaunchPadSettings(const LaunchPadSettings& settings);

/**
 * @brief 窗口层需要的数据源接口。
 *
 * @details 由数据层实现，窗口层只依赖本接口。测试可以传入假实现，
 *          因此窗口层不需要链接数据层的实现文件。
 *
 * @note 启动台只有一页：窗口用自己的滚动偏移翻看全部条目，接口不再有分页语义。
 */
class LaunchPadSource
{
public:
    /**
     * @brief 析构接口。
     */
    virtual ~LaunchPadSource() = default;

    /**
     * @brief 获取全量索引条目（按默认顺序排序）。
     * @return 条目副本。
     */
    virtual QList<LaunchEntry> entries() const = 0;

    /**
     * @brief 按关键词过滤。
     * @param query 关键词；空串或只含空白时返回全部条目。
     * @return 过滤并按相关度排序后的条目副本。
     */
    virtual QList<LaunchEntry> filter(const QString& query) const = 0;

    /**
     * @brief 获取当前设置。
     * @return 设置的只读引用，生命周期与数据源一致。
     */
    virtual const LaunchPadSettings& settings() const = 0;

    /**
     * @brief 记录一次启动，用于「常用优先」排序。
     * @param id 条目稳定标识。
     */
    virtual void recordLaunch(const QString& id) = 0;
};

/**
 * @brief 系统应用索引：扫描开始菜单 / 桌面 / PATH，提供过滤、排序与启动计数。
 *
 * @details 只做内存索引：不读写任何配置文件。启动台的用户条目与外观设置由
 * `LaunchPadItemsStore` 负责（`launchpad-items.json`），本类只服务「应用中心 →
 * 图标应用 / 系统应用」的检索。
 *
 * @note 索引结果不落盘：每次 rebuildIndex() 重新扫描，避免开始菜单变化后显示过期条目；
 *       启动计数只在本进程内累计（供「常用优先」排序），不持久化。
 */
class LaunchPadModel final : public LaunchPadSource
{
public:
    /// @brief 构造一个空模型：索引由 rebuildIndex() 建立，设置由调用方注入。
    LaunchPadModel() = default;

    /**
     * @brief 重新扫描开始菜单、桌面与 PATH，建立条目索引。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 扫描完成返回 true；单个目录不可读不视为失败。
     * @note 重复 target 只保留首个；扫描结果按名称排序后存入索引。
     */
    bool rebuildIndex(QString* error = nullptr);

    /**
     * @brief 设置快捷方式解析器（把 .lnk/.url 解析成最终目标）。
     * @param resolver 解析函数；传空表示不解析（数据层保持纯 QtCore）。
     * @note UI 层注入 win::resolveShortcutTarget，索引才能按最终 exe 去重与过滤。
     *       设置只影响下一次 rebuildIndex()；解析后 id 会变，旧的启动计数按新 id 重新累计。
     */
    void setShortcutResolver(std::function<QString(const QString&)> resolver);

    /**
     * @brief 是否启用「只留用户应用」的索引过滤（卸载类 / 系统工具 / Windows 组件）。
     * @param enabled true 时按最终 exe 过滤；默认关闭，只是默认值不影响已注入的扫描根。
     * @note 与 setShortcutResolver() 配合使用：没有解析器时 .lnk/.url 仍是快捷方式路径，
     *       过滤不会把整个开始菜单清空（未解析的快捷方式条目会保留）。
     */
    void setIndexFilteringEnabled(bool enabled);

    /**
     * @brief 替换设置（只改内存；启动台设置由 LaunchPadItemsStore 落盘）。
     * @param settings 新设置。
     */
    void setSettings(const LaunchPadSettings& settings);

    QList<LaunchEntry> entries() const override;
    QList<LaunchEntry> filter(const QString& query) const override;
    const LaunchPadSettings& settings() const override;
    void recordLaunch(const QString& id) override;

#ifdef MYDOCK_TESTING
    // 用例专用接口收在 LaunchPadModelTestApi（tests/support/launcher/）。
    friend struct LaunchPadModelTestApi;
#endif  // MYDOCK_TESTING

private:
    /**
     * @brief 过滤结果的匹配等级，数值越小越相关（排序时按升序）。
     */
    enum class MatchRank : qint32
    {
        None = -1,         ///< 不匹配
        Substring = 3,     ///< 子串命中
        Abbreviation = 2,  ///< 拉丁首字母缩写 / 词首字母 / 拼音首字母命中
        Prefix = 1,        ///< 名称前缀命中
        Exact = 0,         ///< 名称完全相等
    };

    /**
     * @brief 索引扫描根目录集合。
     *
     * @details 正常运行时由 defaultProgramRoots() 等函数填充；测试通过
     *          `LaunchPadModelTestApi::setScanRoots()` 注入临时目录，此时 injected 为 true，
     *          rebuildIndex() 不再读取系统默认位置。
     */
    struct ScanRoots
    {
        QStringList programs;  ///< 开始菜单根目录（递归）
        QStringList desktops;  ///< 桌面根目录（只扫当前层）
        QStringList pathDirs;  ///< PATH 目录（只扫当前层的 *.exe）
        bool injected{false};  ///< 是否由测试注入；true 时忽略系统默认位置
    };

    /**
     * @brief 一次过滤请求的预计算键。
     *
     * @details 关键词在整轮过滤里不变，先算好三种形态再逐条比较，避免每条目重复拆分。
     */
    struct QueryKeys
    {
        QString keyword;    ///< 去掉首尾空白后的关键词
        QString compact;    ///< 去掉空白与标点并小写的关键词
        QStringList words;  ///< 关键词按空白切分后的词（小写）
    };

    /**
     * @brief 与名称相关的匹配键，供 filter() 复用。
     *
     * @details 每次按键都要对全部条目做匹配，逐条重算首字母（含拼音二分查表）与分词
     *          会明显拖慢过滤；这些键只与显示名一一对应，按名称缓存后一次过滤只需
     *          一次哈希查找。以名称为键（而不是条目 id）是为了不依赖 id 唯一性。
     */
    struct NameKeys
    {
        QString latinInitials;    ///< 名称中各拉丁词的首字母（小写）
        QString pinyinInitials;   ///< 名称中汉字的拼音首字母（主读音，小写）
        QString pinyinAlternate;  ///< 多音字按第二读音替换后的首字母（小写）
        QStringList words;        ///< 名称按非字母数字切分后的词（小写）
    };

    /**
     * @brief 取名称的匹配键，未缓存时先计算再缓存。
     * @param name 条目显示名，同时作为缓存键（同名条目共用同一份键）。
     * @return 匹配键副本；内部字段都是隐式共享容器，复制代价很低。
     */
    NameKeys nameKeysFor(const QString& name) const;

    /**
     * @brief 计算单条条目对关键词的匹配等级。
     * @param name 条目显示名。
     * @param query 关键词的预计算键。
     * @param keys 名称的预计算键。
     * @return 匹配等级；不匹配返回 MatchRank::None。
     */
    MatchRank rankOf(const QString& name, const QueryKeys& query, const NameKeys& keys) const;

    std::function<QString(const QString&)> m_shortcutResolver;  ///< 快捷方式解析器（可空）
    bool m_indexFilteringEnabled{false};                        ///< 是否过滤系统/卸载类入口
    /// @brief 按启动次数重排 m_entries（常用优先）；条目或计数变化后调用。
    void sortEntriesByPopularity();

    QList<LaunchEntry> m_entries;           ///< 索引结果
    LaunchPadSettings m_settings;           ///< 外观设置
    QHash<QString, qint32> m_launchCounts;  ///< 条目 id → 启动次数
    ScanRoots m_scanRoots;                  ///< 扫描根目录；默认空表示用系统位置
    /// 名称 → 匹配键缓存；rebuildIndex() / 测试注入条目时清空
    mutable QHash<QString, NameKeys> m_nameKeyCache;
};
}  // namespace my_dock::launcher
