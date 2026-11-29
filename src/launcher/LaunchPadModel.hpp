/**
 * @file   LaunchPadModel.hpp
 * @brief  LaunchPad 数据层契约：条目模型、搜索过滤与持久化。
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
 * - LaunchPadModel 的公开接口只能追加，不得删除或修改已有签名；
 *   窗口层按此契约编译，签名变更会破坏两侧并行。
 * - 条目 id 必须是稳定值（由规范化后的 target 派生），用于记录启动次数。
 */
#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

namespace my_dock::launcher
{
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

/**
 * @brief 启动台外观设置，由数据层落盘。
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
    bool showNames{true};      ///< 是否在图标下方显示名称
    QString backgroundPath;    ///< 壁纸路径；为空表示跟随当前系统壁纸
    qint32 backgroundBlur{0};  ///< 壁纸模糊强度，0 表示不模糊，上限 100
    /// 背景不透明度（kMinBackgroundOpacity–kMaxBackgroundOpacity）：0 完全透明、100 完全不透明
    qint32 backgroundOpacity{kDefaultBackgroundOpacity};
};

/**
 * @brief 把设置钳制到合法范围。
 * @param settings 待钳制的设置。
 * @return 各字段都落在合法区间内的设置。
 * @note 这是全工程唯一的口径：LaunchPadModel::setSettings()、settingsFromJson()、
 *       save() 与 LaunchPadItemsStore::parseSettings() 都调用它，保证「内存里的值」
 *       与「落盘后读回的值」一致，不会出现写入 8、重启后读回 16 的偏差。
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
 * @brief 启动台数据层实现：索引、过滤与设置持久化。
 *
 * @details 配置文件为单个 JSON，默认位于 QStandardPaths::AppConfigLocation 下，
 * 结构如下：
 * @code
 * {
 *   "version": 1,
 *   "settings": {"iconSize": 72, "areaPercent": 80, "backgroundOpacity": 100, ...},
 *   "launchCounts": {"<entry-id>": 3}
 * }
 * @endcode
 * 索引结果不落盘：每次启动重新扫描，避免开始菜单变化后显示过期条目。
 *
 * @note 落盘使用 QSaveFile 原子写；文件缺失或损坏时回退默认设置并返回错误描述。
 */
class LaunchPadModel final : public LaunchPadSource
{
public:
    /**
     * @brief 构造模型。
     * @param filePath 设置文件路径；默认使用 defaultFilePath()。
     */
    explicit LaunchPadModel(QString filePath = defaultFilePath());

    /**
     * @brief 从设置文件加载设置与启动计数。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功返回 true；文件缺失时按默认值返回 true。
     */
    bool load(QString* error = nullptr);

    /**
     * @brief 原子写回设置文件。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功返回 true。
     */
    bool save(QString* error = nullptr) const;

    /**
     * @brief 计算默认设置文件路径。
     * @return 形如 <AppConfigLocation>/launchpad.json 的路径。
     */
    static QString defaultFilePath();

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
     * @brief 替换设置（只改内存，落盘需显式调用 save()）。
     * @param settings 新设置。
     */
    void setSettings(const LaunchPadSettings& settings);

    QList<LaunchEntry> entries() const override;
    QList<LaunchEntry> filter(const QString& query) const override;
    const LaunchPadSettings& settings() const override;
    void recordLaunch(const QString& id) override;

#if defined(MYDOCK_TESTING)
    // ---- 测试专用接口：只在定义了 MYDOCK_TESTING 的测试目标里可见 ----

    /**
     * @brief 注入索引扫描根目录，替代系统默认位置。
     * @param programRoots 开始菜单根目录列表（递归扫描）。
     * @param desktopRoots 桌面根目录列表（只扫当前层）。
     * @param pathDirs PATH 目录列表（只扫当前层的 *.exe）。
     * @note 仅供单元测试使用：注入后 rebuildIndex() 不再读取真实开始菜单与 PATH，
     *       用例因此可以在临时目录里构造可预期的扫描结果。
     */
    void setScanRootsForTesting(const QStringList& programRoots, const QStringList& desktopRoots,
                                const QStringList& pathDirs);

    /**
     * @brief 直接替换索引条目，跳过文件系统扫描。
     * @param entries 新条目列表。
     * @note 仅供单元测试使用：过滤、排序用例不依赖真实扫描。
     *       行为与 replaceEntries() 完全一致（就是它的转发）。
     */
    void setEntriesForTesting(const QList<LaunchEntry>& entries);

    /**
     * @brief 查询某个条目累计启动次数。
     * @param id 条目稳定标识。
     * @return 启动次数；从未记录过时返回 0。
     */
    qint32 launchCount(const QString& id) const;
#endif  // MYDOCK_TESTING

    // ---- 后台重建索引后「换条目、留计数」用，生产接口 ----

    /**
     * @brief 用给定条目替换索引内容（不动设置与启动计数）。
     * @param entries 新条目列表。
     * @note 条目按「启动次数降序、名称升序」重新排序，名称匹配键缓存清空，
     *       启动计数原样保留。这样「后台扫描 + 前台换条目」不会丢掉扫描期间累加的
     *       启动次数，模型身份保持不变（窗口持有的指针也不会失效）。
     */
    void replaceEntries(const QList<LaunchEntry>& entries);

    /**
     * @brief 合并另一个模型的启动计数。
     * @param other 另一个模型，通常是后台扫描用的临时模型。
     * @note 同一个 id 取两者较大值：计数只增不减，重复合并不改变结果（幂等）。
     *       合并后按新计数重排现有条目（条目集合不变）。
     */
    void mergeLaunchCountsFrom(const LaunchPadModel& other);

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
     *          setScanRootsForTesting() 注入临时目录，此时 injected 为 true，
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

    QString m_filePath;                                         ///< 设置文件绝对路径
    std::function<QString(const QString&)> m_shortcutResolver;  ///< 快捷方式解析器（可空）
    bool m_indexFilteringEnabled{false};                        ///< 是否过滤系统/卸载类入口
    QList<LaunchEntry> m_entries;                               ///< 索引结果
    LaunchPadSettings m_settings;                               ///< 外观设置
    QHash<QString, qint32> m_launchCounts;                      ///< 条目 id → 启动次数
    ScanRoots m_scanRoots;  ///< 扫描根目录；默认空表示用系统位置
    /// 名称 → 匹配键缓存；rebuildIndex() / setEntriesForTesting() 时清空
    mutable QHash<QString, NameKeys> m_nameKeyCache;
};
}  // namespace my_dock::launcher
