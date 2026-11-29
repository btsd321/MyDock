/**
 * @file   WidgetFactory.cpp
 * @brief  内置小部件注册表与静态注册器的实现。
 *
 * @details
 * 注册表是进程内单例（`instance()` 用函数内静态对象，避免静态初始化顺序问题）；
 * 每个内置小部件在自己的 .cpp 里用一个匿名命名空间的静态 `WidgetRegistrar` 完成注册，
 * 因此宿主不需要维护「有哪些小部件」的清单（契约 §10.5）。
 *
 * @note
 * - 注册发生在静态初始化期：`Impl` 只存描述与 `std::function`，**不碰 QWidget、
 *   不碰文件系统**，也不创建任何 QObject。
 * - 注册顺序在**跨编译单元**之间不确定（C++ 静态初始化顺序无保证）。因此 `types()`
 *   按 `WidgetType` 枚举值排序返回，宿主菜单顺序不依赖链接顺序；重复注册保留先注册者
 *   只是「同一类型被两个单元注册」时的兜底，不能用来表达优先级。
 * - 重复注册保留先注册者并记 warning（契约要求返回 false）。
 * - 未注册类型调用 `create()` 返回 nullptr，`descriptor()` 返回只带 `type` 的默认值。
 *
 * @warning `WidgetRegistrar` 的析构函数不得访问注册表：注册表是函数内静态对象，
 *          退出时可能已经先于注册器析构。当前的注册器析构函数是空的，不要加逻辑。
 */
#include <QList>
#include <QLoggingCategory>
#include <algorithm>
#include <memory>
#include <utility>

#include "widgets/host/WidgetContext.hpp"

Q_LOGGING_CATEGORY(lcWidgetFactory, "mydock.widgets.factory")

namespace my_dock::widgets
{
/**
 * @brief 注册表实现：按注册顺序保存条目。
 *
 * @note 内置小部件只有 8 个，线性查找比维护「哈希 + 顺序表」更简单，也不会出错。
 */
struct WidgetFactory::Impl
{
    /**
     * @brief 一条注册记录。
     */
    struct Entry
    {
        WidgetDescriptor descriptor;  ///< 注册信息（尺寸已归一化）
        WidgetCreateFn creator;       ///< 创建函数
    };

    QList<Entry> entries;  ///< 按注册顺序排列的条目

    /**
     * @brief 按类型查找条目。
     * @param type 内置类型。
     * @return 指向条目的指针；未注册返回 nullptr。
     */
    const Entry* find(WidgetType type) const
    {
        for (const Entry& entry : entries)
        {
            if (entry.descriptor.type == type)
            {
                return &entry;
            }
        }
        return nullptr;
    }
};

WidgetFactory::WidgetFactory() : m_impl(std::make_unique<Impl>())
{
}

WidgetFactory::~WidgetFactory() = default;

WidgetFactory& WidgetFactory::instance()
{
    // 函数内静态对象：首次使用时初始化，避免与静态注册器的构造顺序打架
    static WidgetFactory factory;
    return factory;
}

bool WidgetFactory::registerBuiltin(const WidgetDescriptor& descriptor, WidgetCreateFn creator)
{
    if (!creator)
    {
        // 没有创建函数就无法 create()，按失败处理，不占住类型
        qCWarning(lcWidgetFactory)
            << "rejecting widget registration without creator:" << widgetTypeName(descriptor.type);
        return false;
    }
    if (m_impl->find(descriptor.type) != nullptr)
    {
        qCWarning(lcWidgetFactory)
            << "duplicate widget registration ignored:" << widgetTypeName(descriptor.type);
        return false;
    }

    Impl::Entry entry;
    entry.descriptor = descriptor;
    // 尺寸归一化：注册方没给可用尺寸时退回契约里的默认尺寸，create() 之后的几何才不会为 0
    if (!entry.descriptor.defaultSize.isValid() || entry.descriptor.defaultSize.isEmpty())
    {
        entry.descriptor.defaultSize = widgetTypeDefaultSize(descriptor.type);
    }
    entry.creator = std::move(creator);
    m_impl->entries.append(entry);
    qCDebug(lcWidgetFactory) << "registered builtin widget:" << widgetTypeName(descriptor.type);
    return true;
}

bool WidgetFactory::contains(WidgetType type) const
{
    return m_impl->find(type) != nullptr;
}

WidgetDescriptor WidgetFactory::descriptor(WidgetType type) const
{
    const Impl::Entry* entry = m_impl->find(type);
    if (entry == nullptr)
    {
        WidgetDescriptor fallback;
        fallback.type = type;
        fallback.defaultSize = widgetTypeDefaultSize(type);
        return fallback;
    }
    return entry->descriptor;
}

QList<WidgetType> WidgetFactory::types() const
{
    QList<WidgetType> result;
    result.reserve(m_impl->entries.size());
    for (const Impl::Entry& entry : m_impl->entries)
    {
        result.append(entry.descriptor.type);
    }
    // 按枚举值排序：静态初始化顺序在 C++ 里跨编译单元不确定，而宿主菜单要稳定顺序
    // （契约 §7 的 8 种小部件顺序由 WidgetType 的声明顺序决定，见 builtinWidgetTypes()）
    std::sort(result.begin(), result.end(),
              [](WidgetType left, WidgetType right)
              {
                  return static_cast<qint32>(left) < static_cast<qint32>(right);
              });
    return result;
}

WidgetWindow* WidgetFactory::create(WidgetType type, WidgetContext* context) const
{
    const Impl::Entry* entry = m_impl->find(type);
    if (entry == nullptr)
    {
        qCWarning(lcWidgetFactory) << "cannot create unregistered widget:" << widgetTypeName(type);
        return nullptr;
    }

    WidgetWindow* window = entry->creator(context);
    if (window == nullptr)
    {
        // 创建函数自己失败（例如缺少依赖的数据源）：不在这里重试，交给宿主按崩溃处理
        qCWarning(lcWidgetFactory) << "widget creator returned null:" << widgetTypeName(type);
    }
    return window;
}

WidgetRegistrar::WidgetRegistrar(const WidgetDescriptor& descriptor, WidgetCreateFn creator)
{
    // 构造即注册：宿主不需要在启动时手工登记内置小部件。
    // 「构造顺序无关」只对「注册表能在静态初始化期安全构造」成立——跨编译单元的构造
    // 顺序本身不确定，先后关系不承载语义，菜单顺序以 types() 的枚举排序为准。
    WidgetFactory::instance().registerBuiltin(descriptor, std::move(creator));
}
}  // namespace my_dock::widgets
