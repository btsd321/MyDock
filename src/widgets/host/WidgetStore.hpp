/**
 * @file   WidgetStore.hpp
 * @brief  小部件持久化：`widgets.json`、`widget-data/` 与 `widget-host-state.json` 的读写。
 *
 * @details
 * 本文件是契约 [docs/widget-host.md] §4、§5 的落地实现，包含三件事：
 * - `WidgetStore`：`widgets.json` 的唯一读写者（宿主进程），负责归一化、断屏拉回与崩溃隔离；
 * - `WidgetDataStorage`：单实例数据文件 `widget-data/<instanceId>.json` 的 `WidgetStorage`
 *   实现（1 秒防抖 + 大小上限）；
 * - 一组纯函数：缩放档位对齐、设置归一化、按档位折算尺寸——`WidgetWindow` 与
 *   `WidgetStore` 共用同一份刻度规则，避免「窗口尺寸」与「断屏拉回估算」算出两个值。
 *
 * @note
 * - 只依赖 QtCore + `WidgetTypes.hpp` / `WidgetContext.hpp`（后者只为 `WidgetStorage`
 *   接口与 `SkinSpec`），不依赖 QWidget 与 Win32，因此可以在无 GUI 的用例里跑。
 * - **所有路径都由构造参数注入**：生产代码用 `defaultFilePath()` / `defaultDataDirectory()`，
 *   测试用 `QTemporaryDir`。屏幕信息同理走 `setScreens()` 注入，不直接读
 *   `QGuiApplication::screens()`；生产代码用 `screensFromGui()` 采集。
 * - 越界值一律**截断**（夹到区间边界），不回落默认值——与 `DockModel::normalizedSettings`
 *   的口径一致；只有「字段缺失 / 类型不符」才取默认值。
 * - 文件写入一律 `QSaveFile` 原子替换，断电或崩溃不会留下半个 JSON。
 *
 * @warning `widgets.json` 只由宿主读写：dock 侧不要打开它，状态一律经 `widget.list` /
 *          `widget.changed` 获取（契约 §5）。
 */

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QTimer>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace my_dock::widgets
{
/// `widgets.json` 的结构版本，字段结构变化时递增。
inline constexpr qint32 kWidgetStoreVersion = 1;

/// `widgets.json` 与 `widget-host-state.json` 的读取上限（字节）。
/// 实际体积很小（空文件约 40 字节、8 个实例约 4 KiB），这个上限只用来挡住手改或坏文件
/// 把上百 MB 内容读进内存；与单实例数据文件的 `kWidgetStorageMaxBytes` 是两回事。
inline constexpr qint32 kWidgetStoreFileMaxBytes = 1024 * 1024;

/// 实例位置的合法区间（像素）：手改 JSON 时把坐标夹进 `±kWidgetPositionLimit`，
/// 保证后续居中与夹取计算不会溢出。
inline constexpr qint32 kWidgetPositionLimit = 100000;

/// `widget-data/<instanceId>.json` 的写入防抖时长（毫秒），契约 §5。
inline constexpr qint32 kWidgetStorageDebounceMs = 1000;

/**
 * @brief 一块可用的屏幕区域（注入用的最小信息）。
 *
 * @note 只用 `name` 与 `geometry` 两个字段：前者对应 `WidgetInstance::screen`
 *       （`QScreen::name()`），后者是可用区（`QScreen::availableGeometry()`）。
 *       注入列表的**第一项视为主屏**，断屏拉回时落到它上面。
 */
struct WidgetScreen
{
    QString name;    ///< 屏幕名，如 `\\.\DISPLAY1`
    QRect geometry;  ///< 可用区（逻辑像素）
};

/**
 * @brief 把缩放百分比对齐到合法档位。
 * @param percent 任意百分比（可能越界）。
 * @return 先夹到 [kMinWidgetScale, kMaxWidgetScale]，再对齐到最近的 kWidgetScaleStep 档位。
 * @note 例：10 → 50，130 → 125，260 → 200。截断而不是回落默认值。
 */
qint32 normalizedScalePercent(qint32 percent);

/**
 * @brief 归一化一个类型的设置：缺失补默认值、类型不符取默认值、越界截断。
 * @param type 内置类型。
 * @param settings 归一化前的设置对象（来自文件或 `widget.configure`）。
 * @return 规范化后的设置；待办与便签没有设置项，返回空对象。
 * @note 设置经对应结构体的 `fromJson()` / `toJson()` 往返一次，因此结果**只含已知键**，
 *       未知键被丢弃，离线文件里残留的旧字段不会一路带下去。
 */
QJsonObject normalizedWidgetSettings(WidgetType type, const QJsonObject& settings);

/**
 * @brief 按缩放档位折算尺寸。
 * @param defaultSize `scale = 100` 时的尺寸（逻辑像素）。
 * @param scalePercent 缩放百分比，内部先经 normalizedScalePercent() 对齐。
 * @return 折算后的尺寸；`defaultSize` 非法时返回空尺寸。
 * @note 取整规则是四舍五入，且宽高都不小于 1 像素——`WidgetWindow` 的几何与
 *       `WidgetStore` 的断屏拉回都用它，保证两处算出的窗口尺寸一致。
 */
QSize scaledWidgetSize(const QSize& defaultSize, qint32 scalePercent);

/**
 * @brief 单实例数据文件（`widget-data/<instanceId>.json`）的读写实现。
 *
 * @details
 * `write()` 只把内容留在内存并启动 1 秒防抖定时器，到期才 `QSaveFile` 原子落盘；
 * `flush()` 立即落盘并取消定时器（宿主卸载、`host.shutdown` 与 `widget.remove` 前调用）。
 *
 * @note
 * - 只能在 GUI 线程使用：内部 `QTimer` 有线程亲和性。
 * - 单次写入上限 `kWidgetStorageMaxBytes`（512 KiB）。超限时 `write()` 返回 false 并写
 *   warning，**不截断内容、不改写旧文件**——调用方必须据此提示用户，不能假设写入成功。
 * - `read()` 读不到、超过上限或 JSON 损坏时返回空对象并记录原因，绝不抛异常。
 * - 析构时若仍有未落盘的改动会尝试 flush 一次，失败只记日志（正常卸载应显式调 flush）。
 */
class WidgetDataStorage final : public WidgetStorage
{
public:
    /**
     * @brief 构造单实例存储。
     * @param filePath 数据文件绝对路径；父目录不存在时在首次落盘前创建。
     * @param debounceMs 防抖时长（毫秒），0 表示每次 write() 都立即启动一次到期写入。
     * @note 构造不做 IO：`read()` 才读盘，`write()` 才记录改动。
     */
    explicit WidgetDataStorage(QString filePath, qint32 debounceMs = kWidgetStorageDebounceMs);

    ~WidgetDataStorage() override;

    /**
     * @brief 读取当前内容。
     * @return 当前内容：有待落盘的改动时返回内存里的最新副本，否则读磁盘；
     *         文件不存在、超限或损坏时返回空对象。
     * @note 与「读取当前内容」的约定一致：1 秒防抖窗口内 `read()` 也能拿到刚 `write()`
     *       的值，调用方不会读到一份过时的磁盘内容。
     */
    QJsonObject read() override;

    /**
     * @brief 请求写回内容（1 秒防抖）。
     * @param data 待写入内容。
     * @return 接受写入返回 true；序列化后超过 `kWidgetStorageMaxBytes` 时返回 false。
     * @note 拒绝时既不更新内存副本也不改动磁盘上的旧文件，定时器状态保持不变。
     */
    bool write(const QJsonObject& data) override;

    /**
     * @brief 立即落盘并取消防抖定时器。
     * @param error 可选错误输出，失败时写入中文原因。
     * @return 成功或没有待写内容返回 true。
     */
    bool flush(QString* error = nullptr) override;

    /// @brief 数据文件路径（绝对路径）。
    QString filePath() const;

    /// @brief 是否还有未落盘的改动。
    bool hasPendingWrite() const;

    /// @brief 丢弃未落盘的改动并停止定时器（实例被移除、或宿主决定不回写时用）。
    void discardPendingWrite();

private:
    QString m_filePath;     ///< 数据文件绝对路径
    QTimer m_timer;         ///< 防抖定时器；值成员，随存储对象一起析构
    QJsonObject m_pending;  ///< 待写入内容的内存副本，供防抖窗口内的 read() 使用
    QByteArray m_payload;   ///< 待写入的紧凑 JSON 字节，避免 flush 时重复序列化
    bool m_dirty{false};    ///< 是否有待落盘的改动
};

/**
 * @brief `widgets.json` 的读写与归一化（宿主侧唯一入口）。
 *
 * @details
 * 一次典型流程：`load()` → 增删改（`addInstance` / `updateInstance` / `removeInstance`，
 * 每个都会立即落盘）→ 宿主卸载时 `save()`。崩溃隔离标记走 `beginInstanceLoad()` /
 * `endInstanceLoad()` 这一对方法，`load()` 会自动处理上次残留的标记。
 *
 * @note 所有成员函数都只在 GUI 线程调用；不持有 QObject，可以按值放进宿主对象。
 */
class WidgetStore
{
public:
    /**
     * @brief 用显式配置目录与数据目录构造。
     * @param configDirectory `widgets.json` 与 `widget-host-state.json` 所在目录。
     * @param dataDirectory `widget-data/` 目录。
     * @note 目录不必预先存在：首次落盘时按需创建。
     */
    WidgetStore(QString configDirectory, QString dataDirectory);

    /**
     * @brief 用配置目录构造，数据目录取 `<configDirectory>/widget-data`。
     * @param configDirectory `widgets.json` 所在目录。
     */
    explicit WidgetStore(QString configDirectory);

    // ---- 默认路径（生产代码用；测试一律注入 QTemporaryDir） ----

    /// @brief 配置目录：`QStandardPaths::AppConfigLocation`（与 `dock.json` 同目录）。
    static QString defaultConfigDirectory();

    /// @brief `widgets.json` 的默认路径。
    static QString defaultFilePath();

    /// @brief `widget-data/` 的默认路径（`<配置目录>/widget-data`）。
    static QString defaultDataDirectory();

    /**
     * @brief 从 `QGuiApplication::screens()` 采集屏幕信息。
     * @return 屏幕列表，主屏排在第一位；没有 GUI 会话时返回空列表。
     * @note 生产代码用它填 `setScreens()`；无 GUI 单测不调用，改注入假屏幕。
     */
    static QList<WidgetScreen> screensFromGui();

    /**
     * @brief 归一化一条实例记录。
     * @param instance 归一化前的实例。
     * @param screens 可用屏幕；为空时无法判断断屏，位置与屏幕名保持原样。
     * @return 缩放对齐到档位、设置补默认并截断、id 去掉首尾空白、位置夹回屏幕可见区的副本。
     * @note 幂等：对结果再次调用不会改变任何字段。**所有入口共用这一份归一化**，
     *       包括 `load()` / `setInstances()` / `addInstance()` / `updateInstance()`，
     *       避免「存的时候是原始 id、读的时候被 trim」导致下次启动对不上号。
     */
    static WidgetInstance normalizedInstance(const WidgetInstance& instance,
                                             const QList<WidgetScreen>& screens);

    /**
     * @brief 生成一个新的实例 id。
     * @param existing 已占用的 id 列表，用于避免冲突。
     * @return 形如 `w-3f2a` 的 id；连续冲突时退回 8 位十六进制形式。
     */
    static QString generateInstanceId(const QStringList& existing);

    // ---- 路径 ----

    /// @brief `widgets.json` 的绝对路径。
    QString filePath() const;

    /// @brief `widget-data/` 的绝对路径。
    QString dataDirectory() const;

    /// @brief `widget-host-state.json` 的绝对路径。
    QString hostStateFilePath() const;

    /**
     * @brief 取某个实例的数据文件路径。
     * @param instanceId 实例 id。
     * @return `widget-data/<白名单化后的 id>.json`；id 为空时返回空串。
     * @note id 来自 `widgets.json`，可能被手工改成带分隔符或 Windows 保留名（`CON` 等），
     *       因此文件名走白名单清洗，见 `dataFileName()`。
     */
    QString dataFilePath(QStringView instanceId) const;

    /**
     * @brief 把实例 id 清洗成安全的文件名主干。
     * @param instanceId 实例 id。
     * @return `<清洗后的 id>.json`；id 为空时返回空串。
     * @note 只保留 `[A-Za-z0-9_-]`，其余字符逐个替换成 `_`；命中 Windows 保留设备名
     *       （`CON` / `NUL` / `PRN` / `AUX` / `COM1-9` / `LPT1-9`）时前置 `_`，
     *       过长的 id 截断到 64 字符。清洗发生时记 debug 日志。
     */
    static QString dataFileName(QStringView instanceId);

    // ---- 屏幕 ----

    /**
     * @brief 注入可用屏幕信息。
     * @param screens 屏幕列表，第一项视为主屏。
     * @note 生产代码用 `screensFromGui()`；用例里注入假屏幕以覆盖断屏场景。
     */
    void setScreens(const QList<WidgetScreen>& screens);

    /// @brief 当前注入的屏幕列表。
    QList<WidgetScreen> screens() const;

    // ---- 读写 ----

    /**
     * @brief 读 `widgets.json` 并归一化。
     * @param error 可选错误输出；读取失败时写入原因。
     * @return 成功返回 true；文件不存在按「没有实例」处理并返回 true。
     * @note 会校验文件结构：`version` 必须是认识的版本、`instances` 必须是数组，
     *       否则返回 false **且不覆盖磁盘文件**（宁可让用户看到旧文件，也不要把它清成空列表）。
     *       无法识别的 `type`、空 `id` 与重复 `id` 会被丢弃并记 warning；
     *       上次运行残留的「正在加载」标记会让对应实例 `quarantined = true` 并清除标记
     *       （契约 §4）。
     */
    bool load(QString* error = nullptr);

    /**
     * @brief 原子写 `widgets.json`。
     * @param error 可选错误输出。
     * @return 成功返回 true；目录创建、打开或提交失败返回 false。
     */
    bool save(QString* error = nullptr) const;

    // ---- 实例增删改 ----

    /// @brief 当前实例列表（归一化后的内存副本）。
    QList<WidgetInstance> instances() const;

    /**
     * @brief 整体替换实例列表（逐条归一化，不落盘）。
     * @param instances 新列表。
     * @note 与 `load()` 用同一套校验：id 去掉首尾空白、空 id 丢弃、重复 id 只保留第一条。
     *       否则「批量设置 → 保存 → 下次启动」会莫名缩水。
     */
    void setInstances(const QList<WidgetInstance>& instances);

    /**
     * @brief 判断实例是否存在。
     * @param instanceId 实例 id。
     * @return 存在返回 true。
     */
    bool contains(QStringView instanceId) const;

    /**
     * @brief 取一个实例的内存副本。
     * @param instanceId 实例 id。
     * @return 实例；不存在时返回 `id` 为空的默认值（调用方须用 `contains()` 判断）。
     */
    WidgetInstance instance(QStringView instanceId) const;

    /**
     * @brief 新增实例并立即落盘。
     * @param instance 待新增实例；`id` 为空时自动生成，`screen` 为空时取主屏。
     * @param error 可选错误输出。
     * @return 成功返回 true，并回填归一化后的实例（含生成的 id 与拉回后的位置）。
     * @note id 冲突或落盘失败时列表回滚到调用前状态。
     */
    bool addInstance(WidgetInstance* instance, QString* error = nullptr);

    /**
     * @brief 按 id 替换实例并立即落盘。
     * @param instance 新内容，`id` 必填。
     * @param error 可选错误输出。
     * @return 成功返回 true；id 不存在或落盘失败返回 false。
     */
    bool updateInstance(const WidgetInstance& instance, QString* error = nullptr);

    /**
     * @brief 删除实例、落盘并删除它的数据文件（契约 §5）。
     * @param instanceId 实例 id。
     * @param error 可选错误输出。
     * @return 成功返回 true；id 不存在或落盘失败返回 false。
     * @note 数据文件不存在不算失败；删除失败只记 warning，不影响返回值。
     */
    bool removeInstance(QStringView instanceId, QString* error = nullptr);

    // ---- 崩溃隔离标记（`widget-host-state.json`） ----

    /**
     * @brief 读上次残留的「正在加载的实例」标记。
     * @return 实例 id；没有标记、文件损坏或内容为空时返回空串。
     */
    QString pendingInstanceLoad() const;

    /**
     * @brief 写下「正在加载的 instanceId」标记（创建实例窗口**之前**调用）。
     * @param instanceId 即将创建的实例 id。
     * @param error 可选错误输出。
     * @return 成功返回 true。
     * @note 写文件很便宜（几十字节），只有实例创建时才发生，不在绘制路径上。
     */
    bool beginInstanceLoad(QStringView instanceId, QString* error = nullptr);

    /**
     * @brief 清除「正在加载」标记（实例创建**完成**后调用）。
     * @param error 可选错误输出。
     * @return 成功或本来就没有标记返回 true。
     */
    bool endInstanceLoad(QString* error = nullptr);

    /**
     * @brief 处理残留标记：把对应实例标记为隔离，并清除标记文件。
     * @param error 可选错误输出。
     * @return 确实隔离了实例返回 true（调用方应发 `widget.quarantined`）。
     * @note `load()` 内部会调用；标记指向的实例已不存在时也清除标记，避免下次再报。
     */
    bool quarantinePendingInstance(QString* error = nullptr);

private:
    QString m_filePath;                 ///< `widgets.json` 绝对路径
    QString m_dataDirectory;            ///< `widget-data/` 绝对路径
    QString m_hostStateFilePath;        ///< `widget-host-state.json` 绝对路径
    QList<WidgetScreen> m_screens;      ///< 注入的可用屏幕，第一项为主屏
    QList<WidgetInstance> m_instances;  ///< 内存中的实例列表（已归一化）
};
}  // namespace my_dock::widgets
