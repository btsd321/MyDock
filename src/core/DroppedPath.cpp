/**
 * @file   DroppedPath.cpp
 * @brief  拖入路径到 dock 条目的字段映射与去重键实现。
 *
 * @details
 * 映射规则集中在这里，三个拖放入口共用：
 * - 目录 → `ItemClass::Folder`（点击展开子 dock / 用资源管理器打开）；
 * - `.url` → `ItemClass::Url`（点击交给 shell 打开链接）；
 * - 其余（普通文件与 `.lnk`）→ `ItemClass::App`，`.lnk` 的 target 保持快捷方式本体。
 *
 * @note 本文件不访问文件系统、不解析快捷方式：判定与解析都在 win 层完成，
 *       这里只搬字段，便于无 GUI 单测。
 */
#include "core/DroppedPath.hpp"
#include "core/RunningMatch.hpp"

namespace my_dock::core
{
namespace
{
/**
 * @brief 把拖入类别映射为条目语义类型。
 * @param kind 拖入类别。
 * @return 对应的 ItemClass；普通文件与 .lnk 都是 App。
 */
ItemClass itemClassForDroppedKind(DroppedKind kind)
{
    switch (kind)
    {
        case DroppedKind::Directory:
            return ItemClass::Folder;
        case DroppedKind::InternetShortcut:
            return ItemClass::Url;
        case DroppedKind::File:
        case DroppedKind::Shortcut:
            break;
    }
    // 普通文件与 .lnk 都由 shell 启动，语义上都是 App；显式列全枚举以保留 -Wswitch 检查
    return ItemClass::App;
}
}  // namespace

DockItem makeDockItemFromDropped(const DroppedPath& dropped, const QString& id)
{
    DockItem item;
    item.id = id;
    item.name = dropped.displayName;
    item.target = dropped.target;
    item.itemClass = itemClassForDroppedKind(dropped.kind);
    // iconPath / note / children 保持默认空值：
    // - 图标由 IconLoader 按 target 解析，拖入路径上不做图标 IO；
    // - 拖入产生的新条目没有备注，也没有子项（Folder 的子项由后续拖入或菜单添加）
    return item;
}

DockChildItem makeDockChildItemFromDropped(const DroppedPath& dropped, const QString& id)
{
    DockChildItem child;
    child.id = id;
    child.name = dropped.displayName;
    child.target = dropped.target;
    child.itemClass = itemClassForDroppedKind(dropped.kind);
    // 子项不支持 children（非嵌套结构），iconPath / note 同样留空由图标层与编辑对话框填
    return child;
}

QString droppedTargetKey(const QString& target)
{
    // 与运行指示共用同一套字符串归一（原生分隔符、\\?\ 长路径前缀、. / .. 段、大小写折叠）：
    // 拖入去重要处理的是「同一条目被拖两次」，而资源管理器与桌面给出的路径形态可能不同
    // （长路径前缀、斜杠方向、大小写），逐字比较会漏判重复。
    // 这里只借用归一能力，不继承 processPathKey 的运行匹配语义（例如 %SystemRoot% 下的
    // 文件名兜底）；如果以后给 processPathKey 加了进程专用规则，应把归一逻辑复制过来，
    // 而不是继续直接调用它。
    return processPathKey(target);
}
}  // namespace my_dock::core
