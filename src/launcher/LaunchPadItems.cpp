/**
 * @file   LaunchPadItems.cpp
 * @brief  启动台用户条目内存模型的实现：增删改排与 LaunchPadSource 接口适配。
 *
 * @details
 * 模型只维护三条不变量，任何修改之后都成立：
 * 1. 每条条目的 id 非空且互不重复；
 * 2. target 非空（空的 target 无法启动，直接拒绝）；
 * 3. `order` 是连续的 0..n-1 且等于下标，窗口层按下标取条目即可。
 *
 * target 可达性（URL 或存在的绝对路径）与空名称兜底属于加载路径，由
 * LaunchPadItemsStore 统一处理；本类不访问文件系统，避免「添加时文件刚好不在」
 * 这种时序问题把用户条目丢掉。
 *
 * @note 本文件只依赖 QtCore，不引入 Widgets / Win32。
 */
#include <QLoggingCategory>
#include <QString>
#include <QUuid>
#include <QtGlobal>
#include <algorithm>
#include <limits>
#include <utility>

#include "launcher/LaunchPadItems.hpp"

Q_LOGGING_CATEGORY(lcLaunchPadItems, "mydock.launcher.items.model")

namespace my_dock::launcher
{
namespace
{
/// 条目 id 的长度（UUID 去掉大括号后的前 8 位十六进制）。
constexpr qsizetype kIdLength = 8;
/// 生成 id 时的重试上限：8 位十六进制的碰撞概率可忽略，重试只是防御性兜底。
constexpr qint32 kMaxIdAttempts = 8;
/// 启动计数上限：达到 int32 上限后不再自增，避免溢出成负数。
constexpr qint32 kMaxLaunchCount = 9999;
}  // namespace

LaunchPadItems::LaunchPadItems(QObject* parent) : QObject(parent)
{
}

LaunchPadItems::~LaunchPadItems() = default;

QList<LaunchPadItem> LaunchPadItems::items() const
{
    return m_items;
}

bool LaunchPadItems::addItem(LaunchPadItem item)
{
    // 新增条目一律排到最后：槽位取「当前最大槽位 + 1」，不让调用方传入的 order 抢位置
    return appendAtSlot(std::move(item), slotAfterLast());
}

bool LaunchPadItems::addItemAtFirstFreeSlot(LaunchPadItem item)
{
    // 从 dock 的启动台图标拖进来的应用：落进最小空白网格，而不是接在最后一个槽位后面。
    // 槽位本身在 appendAtSlot() 里赋值，normalizeSlots() 会保住「唯一 + 按槽位升序」的不变量
    return appendAtSlot(std::move(item), firstFreeSlot());
}

bool LaunchPadItems::appendAtSlot(LaunchPadItem item, qint32 slot)
{
    item.order = slot;
    if (!appendNormalized(std::move(item)))
    {
        return false;
    }
    normalizeSlots();
    emit changed();
    return true;
}

qint32 LaunchPadItems::slotAfterLast() const
{
    qint32 maxSlot = -1;
    for (const LaunchPadItem& existing : m_items)
    {
        maxSlot = qMax(maxSlot, existing.order);
    }
    return maxSlot + 1;
}

qint32 LaunchPadItems::firstFreeSlot() const
{
    QSet<qint32> used;
    for (const LaunchPadItem& existing : std::as_const(m_items))
    {
        used.insert(existing.order);
    }
    qint32 candidate = 0;
    while (used.contains(candidate))
    {
        ++candidate;
    }
    return candidate;
}

bool LaunchPadItems::updateItem(const LaunchPadItem& item)
{
    const QString id = item.id.trimmed();
    if (id.isEmpty())
    {
        qCWarning(lcLaunchPadItems) << "update rejected: empty launchpad item id";
        return false;
    }
    const qsizetype index = indexOfId(id);
    if (index < 0)
    {
        qCWarning(lcLaunchPadItems) << "update rejected: unknown launchpad item" << id;
        return false;
    }

    LaunchPadItem updated = item;
    // id 以定位到的那条为准，name / target / iconPath 做与插入路径一致的收敛
    updated.id = m_items.at(index).id;
    updated.name = updated.name.trimmed();
    updated.target = updated.target.trimmed();
    updated.iconPath = updated.iconPath.trimmed();
    updated.iconIndex = updated.iconIndex < 0 ? -1 : updated.iconIndex;
    if (updated.target.isEmpty())
    {
        qCWarning(lcLaunchPadItems) << "update rejected: empty target for launchpad item" << id;
        return false;
    }
    // order 跟着位置走：改名 / 换图标不应该把条目挪到别处
    updated.order = m_items.at(index).order;
    m_items[index] = updated;
    emit changed();
    return true;
}

bool LaunchPadItems::removeItem(const QString& id)
{
    const qsizetype index = indexOfId(id);
    if (index < 0)
    {
        qCWarning(lcLaunchPadItems) << "remove ignored: unknown launchpad item" << id;
        return false;
    }
    m_items.removeAt(index);
    m_launchCounts.remove(id);
    normalizeSlots();
    emit changed();
    return true;
}

bool LaunchPadItems::moveItem(qsizetype from, qsizetype to)
{
    if (from == to)
    {
        return false;
    }
    if (from < 0 || from >= m_items.size() || to < 0 || to >= m_items.size())
    {
        qCWarning(lcLaunchPadItems)
            << "move ignored: index out of range" << from << "->" << to << "size" << m_items.size();
        return false;
    }
    m_items.move(from, to);
    // 列表顺序即槽位顺序：moveItem 是"重排序"语义，会把槽位紧排（网格放置用 moveItemToSlot）
    compactSlots();
    emit changed();
    return true;
}

void LaunchPadItems::clear()
{
    m_items.clear();
    // 计数按 id 记账，条目清空后这些 id 不会再回来，留着只是内存垃圾
    m_launchCounts.clear();
    emit changed();
}

void LaunchPadItems::setItems(QList<LaunchPadItem> items)
{
    m_items.clear();
    m_launchCounts.clear();
    m_items.reserve(qMin(items.size(), kMaxLaunchPadItems));
    for (const LaunchPadItem& item : items)
    {
        if (m_items.size() >= kMaxLaunchPadItems)
        {
            qCWarning(lcLaunchPadItems)
                << "launchpad items limit reached, dropping trailing items:" << kMaxLaunchPadItems;
            break;
        }
        // 逐条只做结构收敛（id / order / 非空 target），不可用的条目记日志后跳过
        appendNormalized(item);
    }
    // 批量灌入结束后统一压实 order:逐条重排会让加载路径变成 O(n²)
    normalizeSlots();
    emit changed();
}

void LaunchPadItems::setSettings(const LaunchPadSettings& settings)
{
    // 走与模型层/存储层同一个钳制入口：窗口按 areaPercent 与 cellSizePercent 排格，
    // 外部（调用方或测试）传入越界值时不能让几何计算直接吃到
    m_settings = clampLaunchPadSettings(settings);
}

QList<LaunchEntry> LaunchPadItems::entries() const
{
    QList<LaunchEntry> entries;
    entries.reserve(m_items.size());
    for (const LaunchPadItem& item : m_items)
    {
        LaunchEntry entry;
        entry.id = item.id;
        entry.name = item.name;
        entry.target = item.target;
        entry.iconPath = item.iconPath;
        // 用户自选的「第 N 个图标」要带到窗口层：绘制时按它从 target 里取图标
        entry.iconIndex = item.iconIndex;
        // 用户条目不是索引扫描出来的，而 LaunchEntry::source 只有三类扫描来源可选；
        // 取 Programs 作占位，窗口层不读该字段（它只用于排障分组）
        entry.source = EntrySource::Programs;
        // 网格槽位（可能不连续）要带到窗口层：它决定图标画在哪个格子
        entry.slot = item.order;
        entries.append(entry);
    }
    return entries;
}

QList<LaunchEntry> LaunchPadItems::filter(const QString& query) const
{
    const QString needle = query.trimmed();
    if (needle.isEmpty())
    {
        return entries();
    }
    // 只做「名称包含」的大小写无关匹配：条目是用户自己加的（几十条），够用且不需要索引。
    // 拼音首字母 / 全字段搜索留到条目多起来再做（计划里已写明），避免在这里引出对 PinyinTable
    // 的依赖。
    QList<LaunchEntry> matches;
    const QList<LaunchEntry> all = entries();
    for (const LaunchEntry& entry : all)
    {
        if (entry.name.contains(needle, Qt::CaseInsensitive))
        {
            matches.append(entry);
        }
    }
    return matches;
}

const LaunchPadSettings& LaunchPadItems::settings() const
{
    return m_settings;
}

void LaunchPadItems::recordLaunch(const QString& id)
{
    if (id.isEmpty() || indexOfId(id) < 0)
    {
        // 不存在的 id 不记账：否则哈希会被外部传入的任意 id 撑大
        return;
    }
    const qint32 current = m_launchCounts.value(id, 0);
    // 上限钳制：长期使用后不能溢出成负数
    m_launchCounts.insert(id, current >= kMaxLaunchCount ? kMaxLaunchCount : current + 1);
    // 计数不参与排序也不参与绘制，不发出 changed()，避免窗口无谓重绘
}

qint32 LaunchPadItems::launchCount(const QString& id) const
{
    return m_launchCounts.value(id, 0);
}

qsizetype LaunchPadItems::indexOfId(const QString& id) const
{
    if (id.isEmpty())
    {
        return -1;
    }
    for (qsizetype index = 0; index < m_items.size(); ++index)
    {
        if (m_items.at(index).id == id)
        {
            return index;
        }
    }
    return -1;
}

bool LaunchPadItems::appendNormalized(LaunchPadItem item)
{
    if (m_items.size() >= kMaxLaunchPadItems)
    {
        qCWarning(lcLaunchPadItems)
            << "launchpad items limit reached, refusing item:" << kMaxLaunchPadItems;
        return false;
    }
    item.id = item.id.trimmed();
    item.name = item.name.trimmed();
    item.target = item.target.trimmed();
    item.iconPath = item.iconPath.trimmed();
    item.iconIndex = item.iconIndex < 0 ? -1 : item.iconIndex;
    if (item.target.isEmpty())
    {
        qCWarning(lcLaunchPadItems) << "launchpad item without target rejected";
        return false;
    }
    // id 缺失或与已有条目重复时重新生成：同一个快捷方式允许被添加两次，各自有独立 id
    if (item.id.isEmpty() || indexOfId(item.id) >= 0)
    {
        item.id = freshItemId();
    }
    // 这里不重排 order：setItems() 会逐条调用本函数，逐条重排会退化成 O(n²)。
    // 重排统一由 addItem() / setItems() 在操作结束后做一次
    m_items.append(item);
    return true;
}

void LaunchPadItems::compactSlots()
{
    // 列表顺序即槽位顺序（紧排）：仅用于 moveItem / 新增这种「重排序」路径
    for (qsizetype index = 0; index < m_items.size(); ++index)
    {
        m_items[index].order = static_cast<qint32>(index);
    }
}

void LaunchPadItems::normalizeSlots()
{
    // 槽位唯一但不要求连续：允许用户把图标放到任意格子、中间留空。
    // 空 / 负数 / 与别人重复的槽位补最小的空位，保证「每条都有唯一槽位」这个不变量
    QSet<qint32> used;
    QList<qsizetype> needsSlot;
    for (qsizetype index = 0; index < m_items.size(); ++index)
    {
        const qint32 slot = m_items[index].order;
        if (slot < 0 || used.contains(slot))
        {
            needsSlot.append(index);
            continue;
        }
        used.insert(slot);
    }
    qint32 candidate = 0;
    for (const qsizetype index : needsSlot)
    {
        while (used.contains(candidate))
        {
            ++candidate;
        }
        m_items[index].order = candidate;
        used.insert(candidate);
    }
    // 列表顺序保持「按槽位升序」：窗口与命中测试都假设这个不变量
    std::stable_sort(m_items.begin(), m_items.end(),
                     [](const LaunchPadItem& left, const LaunchPadItem& right)
                     {
                         return left.order < right.order;
                     });
}

bool LaunchPadItems::moveItemToSlot(qsizetype index, qint32 slot)
{
    if (slot < 0 || index < 0 || index >= m_items.size())
    {
        return false;
    }
    const qint32 current = m_items[index].order;
    if (current == slot)
    {
        return false;
    }
    // 目标格已有图标才需要让位：被拖条目先"抬起来"，目标格到原格之间的图标整体前移一格，
    // 被拖条目落到目标格。
    //   往后拖（slot > current）：(current, slot] 里的图标各前移一格（槽位 -1）
    //   往前拖（slot < current）：[slot, current) 里的图标各后移一格（槽位 +1）
    // 目标格是空的就直接落位：其它条目的槽位一个都不动，原格留空。这与 README 的
    // 「落到空格子就直接放那里」一致；否则拖最后一个图标到前面空白格时，空白格之后的
    // 图标会整体 +1，用户看到的编号全部错位。
    const bool targetOccupied = std::any_of(m_items.cbegin(), m_items.cend(),
                                            [slot](const LaunchPadItem& item)
                                            {
                                                return item.order == slot;
                                            });
    if (targetOccupied)
    {
        for (LaunchPadItem& other : m_items)
        {
            if (&other == &m_items[index])
            {
                continue;
            }
            if (slot > current && other.order > current && other.order <= slot)
            {
                --other.order;
            }
            else if (slot < current && other.order >= slot && other.order < current)
            {
                ++other.order;
            }
        }
    }
    m_items[index].order = slot;
    std::sort(m_items.begin(), m_items.end(),
              [](const LaunchPadItem& left, const LaunchPadItem& right)
              {
                  return left.order < right.order;
              });
    normalizeSlots();
    emit changed();
    return true;
}

QString LaunchPadItems::freshItemId() const
{
    QString candidate;
    qint32 attempts = 0;
    do
    {
        candidate = QUuid::createUuid().toString(QUuid::WithoutBraces).left(kIdLength);
        ++attempts;
    } while (indexOfId(candidate) >= 0 && attempts < kMaxIdAttempts);
    // 8 位随机撞了 8 次（概率极低，但兜底路径也不能破坏「id 唯一」的不变量）：
    // 退到完整 32 位 UUID，并像上面一样再校验一次唯一性
    qint32 fallbackAttempts = 0;
    while (indexOfId(candidate) >= 0 && fallbackAttempts < kMaxIdAttempts)
    {
        candidate = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ++fallbackAttempts;
    }
    if (fallbackAttempts > 0)
    {
        qCWarning(lcLaunchPadItems) << "short launchpad id collided, fallback to full uuid after"
                                    << fallbackAttempts << "attempt(s)";
    }
    return candidate;
}
}  // namespace my_dock::launcher
