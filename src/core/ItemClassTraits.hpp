/**
 * @file   ItemClassTraits.hpp
 * @brief  ItemClass 的静态能力表：让「某个类型能做什么」只有一处事实来源。
 *
 * @details
 * 新增 `ItemClass` 变体时需要同时改四处分支（图标来源、点击动作、
 * 配置校验、子条目校验），漏掉任一处就会出现「能画不能点」「能点不能存」的半接状态。
 * 这里把可启动性、子条目合法性、运行指示、target 要求、图标来源收敛成一张
 * `constexpr` 表，各处改成查表；真正有行为差异的只有点击动作，保留一个集中在
 * `DockWindow::launchItem()` 的 dispatcher。
 *
 * @note
 * - 本头文件只依赖 `core/DockItem.hpp`，`constexpr` 表在编译期求值，无动态初始化。
 * - 新增 `ItemClass` 变体时必须把它追加到 kAllItemClasses 并在 traitsOf() 里给出条目；
 *   `tests/auto/core/unit/tst_itemclasstraits.cpp` 会校验清单完整、字符串映射可往返。
 * - 这张表描述「能力」，不描述「交互文案」：菜单项与对话框标签仍由 UI 层决定。
 */
#pragma once

#include <array>

#include "core/DockItem.hpp"

namespace my_dock::core
{
/**
 * @brief 图标来源种类，决定 IconLoader 走哪条解析分支。
 */
enum class ItemIconKind
{
    Shell,          ///< 交给 shell 解析（exe / lnk / 文件夹 / URI 兜底）
    LaunchPadGrid,  ///< 启动台自绘网格图标
    RecycleBin,     ///< 回收站系统空 / 满双帧
    PowerFallback,  ///< 电源条目直接使用内置电源图标
    Divider,        ///< 不绘制图标，只画分隔线
};

/**
 * @brief 一个 ItemClass 的全部静态能力。
 *
 * @details 字段刻意用 bool 而不是位掩码：调用点读起来是 `traits.launchable`，
 *          不需要在脑内解位运算。表很小且编译期求值，没有运行时成本。
 */
struct ItemClassTraits
{
    bool launchable;           ///< 点击 / 回车是否触发动作（分隔线为 false）
    bool editableChild;        ///< 能否作为文件夹菜单的子条目（回收站 / 电源 / 启动台不行）
    bool userAddable;          ///< 是否出现在「添加子条目」的类型下拉里
    bool runningIndicator;     ///< 是否参与运行指示点与窗口预览（目前只有 App）
    bool requiresTarget;       ///< 主 dock 层是否必须有 target（App / Url）
    bool holdsChildren;        ///< 是否容纳子条目（目前只有 Folder）
    bool paintsAsDivider;      ///< 绘制成一条竖线而不是图标（目前只有 Separator）
    bool needsRecycleMonitor;  ///< 需要注册回收站空 / 满监听（目前只有 Recycle）
    ItemIconKind icon;         ///< 图标来源
};

/**
 * @brief 全部 ItemClass 变体清单，供完整性校验与 UI 枚举使用。
 *
 * @note 顺序即「添加子条目」下拉中的展示顺序（App → Url → Folder → Separator）；
 *       其余类型不会出现在下拉里，放在后面只为清单完整。
 */
inline constexpr std::array<ItemClass, 9> kAllItemClasses = {
    ItemClass::App,       ItemClass::Url,       ItemClass::Folder,
    ItemClass::Separator, ItemClass::Recycle,   ItemClass::Power,
    ItemClass::Launchpad, ItemClass::StartMenu, ItemClass::Widget,
};

// 清单长度必须等于枚举哨兵：新增变体却没加进清单时，这里直接编译失败
static_assert(kAllItemClasses.size() == static_cast<std::size_t>(ItemClass::Count),
              "新增 ItemClass 变体后必须同步追加到 kAllItemClasses");

/**
 * @brief 查询某个类型的能力。
 * @param itemClass 待查询的类型。
 * @return 对应的能力表条目；未知值回退为 App 的能力，保证损坏配置不崩溃。
 * @note 完整性靠两层保证：上面的 static_assert 校验清单长度，switch 里显式列出 Count
 *       （不用 default），因此新增变体漏加能力分支时 -Wswitch 仍会告警。
 */
constexpr ItemClassTraits traitsOf(ItemClass itemClass)
{
    // 字段逐一具名赋值而不是聚合初始化：新增能力字段时这里会保持默认值（false），
    // 读代码时能直接看出「哪个类型没打开这个能力」，也不会因字段顺序写错而静默错位
    ItemClassTraits traits{};
    switch (itemClass)
    {
        case ItemClass::App:
            traits.launchable = true;
            traits.editableChild = true;
            traits.userAddable = true;
            traits.runningIndicator = true;
            traits.requiresTarget = true;
            traits.icon = ItemIconKind::Shell;
            return traits;
        case ItemClass::Url:
            traits.launchable = true;
            traits.editableChild = true;
            traits.userAddable = true;
            traits.requiresTarget = true;
            traits.icon = ItemIconKind::Shell;
            return traits;
        case ItemClass::Folder:
            // 容器：主 dock 层允许空菜单（children 为空时点击退回打开 target）
            traits.launchable = true;
            traits.editableChild = true;
            traits.userAddable = true;
            traits.holdsChildren = true;
            traits.icon = ItemIconKind::Shell;
            return traits;
        case ItemClass::Separator:
            // 分隔线只画一条竖线：不参与命中、不参与运行指示，但允许作为子条目
            traits.editableChild = true;
            traits.userAddable = true;
            traits.paintsAsDivider = true;
            traits.icon = ItemIconKind::Divider;
            return traits;
        case ItemClass::Recycle:
            traits.launchable = true;
            traits.needsRecycleMonitor = true;
            traits.icon = ItemIconKind::RecycleBin;
            return traits;
        case ItemClass::Power:
            traits.launchable = true;
            traits.icon = ItemIconKind::PowerFallback;
            return traits;
        case ItemClass::Launchpad:
            traits.launchable = true;
            traits.icon = ItemIconKind::LaunchPadGrid;
            return traits;
        case ItemClass::Widget:
            // target 是内置小部件类型名：点击切换该类型实例的显示状态
            traits.launchable = true;
            traits.icon = ItemIconKind::Shell;
            return traits;
        case ItemClass::StartMenu:
            // 点击合成 Win 键打开系统开始菜单：图标固定用 线性图标的窗口标志，
            // 由 IconLoader 按皮肤文字色染色（见 resolve()）
            traits.launchable = true;
            traits.icon = ItemIconKind::Shell;
            return traits;
        case ItemClass::Count:
            // 哨兵与非法值：按 App 的能力处理，保证 dock 仍可用。
            // 这里显式列 Count 而不是 default，保留 -Wswitch 对「真正漏掉的新变体」的告警
            break;
    }
    return traitsOf(ItemClass::App);
}
}  // namespace my_dock::core
