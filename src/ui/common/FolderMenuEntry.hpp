/**
 * @file   FolderMenuEntry.hpp
 * @brief  文件夹菜单的一条条目：子条目 id、名称、目标、图标与分隔线标记。
 *
 * @details
 * 从 `FolderMenu` 的私有嵌套类型提出来，供几何（`FolderMenuLayout`）与绘制
 * （`FolderMenuPainter`）两个协作者共用；菜单本身只负责构建条目列表与交互。
 */
#pragma once

#include <QIcon>
#include <QString>

namespace my_dock::ui
{
/**
 * @brief 一条可显示的菜单条目。
 */
struct FolderMenuEntry
{
    QString id;               ///< 子条目 id（右键动作按它回查模型）
    QString name;             ///< 显示名称（常驻在药丸里）
    QString target;           ///< 启动目标（判断「打开文件位置」是否可用）
    QIcon icon;               ///< 预取图标（加载阶段填充）
    bool isSeparator{false};  ///< true 时只绘制分隔线，不响应点击
};
}  // namespace my_dock::ui
