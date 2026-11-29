/**
 * @file   DockAction.hpp
 * @brief  Dock 右键菜单的「声明式动作表」：有哪些动作、什么时候出现、什么时候可用。
 *
 * @details
 * 菜单项原先散在 `DockWindowMenu.cpp` 的 if 分支里：加一项要动三处（枚举、图标、
 * 可见性判断），而可见性条件又和窗口状态（命中条目、回收站是否为空）混在一起。
 * 这里把「动作清单 + 可见性 + 可用性」抽成纯数据与纯函数，表现为一张表：
 * - 表项只描述 *何时* 出现（`visible`）与 *何时* 可点（`enabled`）；
 * - 文案、图标与触发行为由 `DockMenuBuilder` 的渲染回调提供（那里才碰 `tr()` 与窗口）；
 * - 因此菜单结构可以无 GUI 单测：给一个 `DockActionContext`，断言动作 id 序列。
 *
 * @note 本文件不依赖 QWidget，只依赖 core 的类型能力表，可放进纯逻辑测试。
 */

#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>
#include <functional>

#include "core/ItemClassTraits.hpp"

namespace my_dock::core
{
struct DockItem;
}

namespace my_dock::ui
{
/**
 * @brief 菜单动作标识。
 * @note 与 `MenuAction`（图标映射）分开：同一个语义动作只有图标需要枚举，
 *       但菜单项的身份要能独立断言，用例因此断言 `DockActionId` 序列。
 */
enum class DockActionId
{
    Open,             ///< 打开图标
    AddIcon,          ///< 添加图标（子菜单父项）
    AddCustomFile,    ///< 添加图标 → 自定义添加
    AddFolder,        ///< 添加图标 → 添加文件夹
    AppCenter,        ///< 添加图标 → 应用中心
    DeleteIcon,       ///< 删除图标
    IconSettings,     ///< 图标设置
    EmptyRecycleBin,  ///< 清空回收站（回收站条目专属）
    AddChildItem,     ///< 添加子条目（文件夹条目专属）
    RemoveChildItem,  ///< 删除子条目（文件夹且有子条目时）
    DockSettings,     ///< Dock 设置
    HideDock,         ///< 隐藏 Dock
    LaunchPad,        ///< 打开启动台
    Quit,             ///< 退出 Dock
    Count,            ///< 哨兵
};

/**
 * @brief 求值一次菜单所需的上下文（只读快照）。
 *
 * @details 全部是「当时的事实」，不做任何查询：用例构造起来不需要窗口。
 */
struct DockActionContext
{
    qsizetype index{-1};                  ///< 命中的条目下标；-1 表示空白处
    const core::DockItem* item{nullptr};  ///< 命中条目；空白处为 nullptr

    /// @brief 是否命中了某个条目。
    bool hasItem() const
    {
        return item != nullptr;
    }

    /// @brief 命中的条目是否是「空文件夹菜单」（target 与 children 都为空）。
    bool isEmptyFolder() const;

    /// @brief 命中条目的类型能力（无条目时返回 App 的能力，调用方应先用 hasItem()）。
    core::ItemClassTraits traits() const;

    /// @brief 命中的文件夹条目是否已有子条目（从 `item` 派生，避免与外置标志打架）。
    bool hasChildren() const;

    /// @brief 命中条目是否是可编辑类型（App / Url / Folder）。
    bool isEditableClass() const;

    /// @brief 回收站状态是否已知（未知时「清空」保持可点，交给系统判断）。
    bool recycleBinKnown{false};
    /// @brief 回收站是否非空。
    bool recycleBinFull{false};
};

/**
 * @brief 一条动作声明：身份、分组（前置分隔线）与可见 / 可用条件。
 */
struct DockActionSpec
{
    DockActionId id{DockActionId::Count};  ///< 动作标识
    bool separatorBefore{false};           ///< 画在本项之前是否加一条分隔线
    /// 何时出现；为空表示恒出现
    std::function<bool(const DockActionContext&)> visible;
    /// 何时可点；为空表示恒可点
    std::function<bool(const DockActionContext&)> enabled;
};

/**
 * @brief 「添加图标」子菜单里的三条子动作（唯一事实来源）。
 * @return 子动作 id 列表，顺序即子菜单顺序。
 * @note 这三条只作为子项渲染，不出现在主菜单的动作序列里；`visibleDockActions()`
 *       会跳过它们，`isDockActionVisible()` 对它们恒返回 false。
 */
const QList<DockActionId>& dockAddIconChildren();

/**
 * @brief 按 id 查表。
 * @param id 动作标识。
 * @return 表项指针；表里没有该动作时返回 nullptr。
 * @note 可见性、可用性与分隔线都通过它查询，避免三处各扫一遍表。
 */
const DockActionSpec* findDockActionSpec(DockActionId id);

/**
 * @brief 取右键菜单的动作表（顺序即菜单顺序）。
 * @return 静态表；各表项的谓词直接用 `DockActionContext` 求值。
 * @note 表是 `const` 的：加菜单项应该改这里（表项 + 枚举），而不是改窗口里的 if。
 */
const QList<DockActionSpec>& dockActionSpecs();

/**
 * @brief 按表求值出「这一次菜单里真正要显示的动作」。
 * @param context 当前上下文。
 * @return 动作 id 序列（已过滤不可见项，保留顺序）。
 */
QList<DockActionId> visibleDockActions(const DockActionContext& context);

/**
 * @brief 求值某个动作是否可点。
 * @param id 动作标识。
 * @param context 当前上下文。
 * @return 可点返回 true；表里没有该动作时返回 false。
 */
bool isDockActionEnabled(DockActionId id, const DockActionContext& context);

/**
 * @brief 求值某个动作在本上下文里是否该出现。
 * @param id 动作标识。
 * @param context 当前上下文。
 * @return 出现返回 true；表里没有该动作时返回 false。
 */
bool isDockActionVisible(DockActionId id, const DockActionContext& context);

/**
 * @brief 动作标识的稳定名称（日志与用例断言用，不进 UI）。
 * @param id 动作标识。
 * @return 形如 `DockSettings` 的名称；未知值返回 `Unknown`。
 */
QString dockActionName(DockActionId id);
}  // namespace my_dock::ui
