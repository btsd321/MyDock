/**
 * @file   LaunchPadItems.hpp
 * @brief  启动台「用户条目」内存模型：增删改排，并适配窗口层的 LaunchPadSource 接口。
 *
 * @details
 * 启动台的条目来源从「系统索引」改成「用户自己添加」之后，窗口层仍然只认
 * `launcher::LaunchPadSource`（见 src/launcher/LaunchPadModel.hpp），因此本类直接实现该接口，
 * 内部维护一份 `LaunchPadItem` 列表。接口语义按以下口径适配（窗口层无需改动即可绑定）：
 * - **单页流式布局**：接口不再有分页语义，窗口按自己的滚动偏移翻看全部条目；
 *   列数由「放置区域宽度 ÷ 槽位宽度」自动算，行数随内容增长。
 * - **过滤按名称匹配**：`filter(query)` 做名称的大小写无关子串匹配，空关键词返回全集。
 *   拼音首字母与全字段搜索留到条目多起来再做。
 * - **顺序由 `order` 唯一决定**：列表在任何修改之后都重排成连续的 0..n-1，
 *   且 `order == 下标`。窗口层按下标取条目即可，不需要再排序。
 * - **`recordLaunch()` 只累计计数**，不参与排序（用户条目的顺序由用户拖动决定，
 *   不能被「常用优先」打乱）；计数留在内存里，供后续「最近使用」功能取用。
 *
 * @note
 * - 本类只依赖 QtCore（`QObject`），不引入 Widgets / Win32，可无 GUI 单测。
 * - 加载路径先把磁盘内容交给 LaunchPadItemsStore 归一化，再调用 `setItems()` 灌入；
 *   模型自己只维护「id 唯一且非空、target 非空、order 连续」三条不变量，
 *   target 可达性校验与名称兜底属于存储层职责（见 LaunchPadItemsStore.hpp）。
 * - `changed()` 表示「调用过一次成功的修改接口，数据可能已变化」，不保证字段值真的不同；
 *   观察者收到后按需重读 `items()`。
 */
#pragma once

#include <QHash>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include "launcher/LaunchPadItem.hpp"
#include "launcher/LaunchPadModel.hpp"

/// 用户条目内存模型的日志分类（字符串见 LaunchPadItems.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcLaunchPadItems)

namespace my_dock::launcher
{
/**
 * @brief 启动台用户条目模型：实现 LaunchPadSource，并提供增删改排接口。
 *
 * @details 修改接口都会在成功后发出 changed()，并保持 `order` 为连续的 0..n-1。
 */
class LaunchPadItems final : public QObject, public LaunchPadSource
{
    Q_OBJECT

public:
    /**
     * @brief 构造空模型。
     * @param parent Qt 父对象，用于接管生命周期。
     * @note 启动台默认是空集合：构造后 entries() 返回空列表。
     */
    explicit LaunchPadItems(QObject* parent = nullptr);

    /**
     * @brief 析构模型。
     */
    ~LaunchPadItems() override;

    // ---- 用户条目的增删改排 ----

    /**
     * @brief 获取全部用户条目（按 order 顺序，即下标顺序）。
     * @return 条目副本。
     */
    QList<LaunchPadItem> items() const;

    /**
     * @brief 在末尾追加一条条目。
     * @param item 待追加条目；id 为空或与已有条目重复时自动补一个 8 位 UUID 片段，
     *             `order` 由模型重排，入参里的值会被忽略。
     * @return 追加成功返回 true；target 为空或已达条数上限返回 false。
     * @note 名称不做兜底：界面添加时已经知道要显示什么，兜底只在加载路径做。
     * @note 追加到**最大槽位之后**（不是最小空位）：这条路径服务「添加图标」这类用户主动
     *       往后面排队的动作。要填空白网格请用 addItemAtFirstFreeSlot()。
     */
    bool addItem(LaunchPadItem item);

    /**
     * @brief 追加一条条目，并把它放进**最小的空白网格槽位**。
     * @param item 待追加条目；收敛规则与 addItem() 一致（id / target 归一、order 由模型决定）。
     * @return 追加成功返回 true；target 为空或已达条数上限返回 false。
     *
     * @details
     * 启动台允许图标独占任意格子、中间留空（用户拖动排序可以把图标拖到任意格），因此
     * 「新图标放哪」有两种语义：`addItem()` 排在最大槽位之后，本函数填第一个空格子。
     * 从 dock 的启动台图标拖入应用走的是本函数 —— 用户看到的「最小空白网格编号」就是它。
     * 落到格子后仍由 normalizeSlots() 保住「槽位唯一 + 列表按槽位升序」这条不变量。
     */
    bool addItemAtFirstFreeSlot(LaunchPadItem item);

    /**
     * @brief 按 id 整条替换已有条目。
     * @param item 新字段；按 `id` 定位，`order`（即位置）保持不动，由模型维护。
     * @return 找到并替换返回 true；id 为空或不存在返回 false。
     */
    bool updateItem(const LaunchPadItem& item);

    /**
     * @brief 按 id 删除条目。
     * @param id 条目标识。
     * @return 删除成功返回 true；id 为空或不存在返回 false。
     */
    bool removeItem(const QString& id);

    /**
     * @brief 把 from 位置的条目移动到 to 位置（等价于拖动排序）。
     * @param from 原位置下标。
     * @param to 目标位置下标。
     * @return 位置有效且确实发生移动返回 true；越界或 from == to 返回 false。
     */
    bool moveItem(qsizetype from, qsizetype to);

    /**
     * @brief 把第 index 条放到指定网格槽位（目标格已有图标时插入式换位，不是互换）。
     * @param index 条目在列表中的下标。
     * @param slot 目标槽位（0 起，允许中间留空）。
     * @return 槽位真的变化返回 true。
     * @note 目标格已有图标时，目标格与原格之间的条目各前移一格，被拖条目落到目标格：
     *       A B C 里把 A 放到 C 的格子得到 B C A（不是 C B A）。目标格是空的则只挪
     *       被拖条目，其它条目的槽位不变、原格留空。
     */
    bool moveItemToSlot(qsizetype index, qint32 slot);

    /**
     * @brief 清空全部用户条目。
     * @note 无论原本是否为空都会发出 changed()，与其他修改接口的语义保持一致。
     */
    void clear();

    /**
     * @brief 整体替换条目集合（加载路径专用）。
     * @param items 新条目列表；按入参顺序建立列表，空的 target 会被丢弃并记日志，
     *              空 id 补全、重复 id 重生成，最后把 order 重排成 0..n-1，超出
     *              上限的尾部条目被截断。
     * @note 本函数不做 target 可达性校验与名称兜底：那是 LaunchPadItemsStore 的职责，
     *       遍历一次即可，避免同一个文件被检查两遍。
     */
    void setItems(QList<LaunchPadItem> items);

    /**
     * @brief 替换窗口层使用的外观设置。
     * @param settings 新设置；本模型不持久化设置，只透传给窗口层做布局。
     */
    void setSettings(const LaunchPadSettings& settings);

    // ---- LaunchPadSource ----

    QList<LaunchEntry> entries() const override;
    QList<LaunchEntry> filter(const QString& query) const override;
    const LaunchPadSettings& settings() const override;
    void recordLaunch(const QString& id) override;

    /**
     * @brief 查询某条目被启动的次数。
     * @param id 条目 id；不存在或从未启动返回 0。
     * @return 启动计数（上限 9999）。
     * @note 计数只在内存里，不落盘；目前没有排序消费者，供排障与后续「最近使用」使用。
     */
    qint32 launchCount(const QString& id) const;

signals:
    /**
     * @brief 条目集合或顺序发生变化。
     */
    void changed();

private:
    /**
     * @brief 查找条目下标。
     * @param id 条目标识。
     * @return 下标；找不到返回 -1。
     */
    qsizetype indexOfId(const QString& id) const;

    /**
     * @brief 归一化入参并追加到末尾（addItem / setItems 共用的落表口）。
     * @param item 待追加条目。
     * @return 追加成功返回 true；target 为空或已达上限返回 false。
     */
    bool appendNormalized(LaunchPadItem item);

    /**
     * @brief 把条目放到指定槽位并追加，成功后重排槽位与发出 changed()。
     * @param item 待追加条目。
     * @param slot 目标槽位（addItem / addItemAtFirstFreeSlot 各自的取值规则见调用点）。
     * @return 追加成功返回 true；target 为空或已达上限返回 false。
     */
    bool appendAtSlot(LaunchPadItem item, qint32 slot);

    /**
     * @brief 下一个「排在最后」的槽位。
     * @return 现有最大槽位 + 1；空模型返回 0。
     */
    qint32 slotAfterLast() const;

    /**
     * @brief 最小的未被占用的槽位。
     * @return 从 0 开始第一个没有条目占用的槽位。
     */
    qint32 firstFreeSlot() const;

    /**
     * @brief 把每条条目的 order 重排成连续下标。
     */
    /**
     * @brief 列表顺序即槽位顺序（0..n-1 紧排）。
     * @note 只用于「重排序」路径（moveItem / 新增）：它会把已有空洞压掉。
     *       网格放置用 normalizeSlots()，它保留空洞。
     */
    void compactSlots();

    /**
     * @brief 保证每条都有唯一槽位：空 / 负数 / 重复的补最小空位，已有槽位（含空洞）保持不变。
     */
    void normalizeSlots();

    /**
     * @brief 生成一个不与现有条目冲突的 8 位 UUID 片段。
     * @return 8 位十六进制小写串。
     */
    QString freshItemId() const;

    QList<LaunchPadItem> m_items;           ///< 用户条目，order == 下标
    LaunchPadSettings m_settings;           ///< 透传给窗口层的外观设置
    QHash<QString, qint32> m_launchCounts;  ///< 条目 id → 启动次数（不参与排序）
};
}  // namespace my_dock::launcher
