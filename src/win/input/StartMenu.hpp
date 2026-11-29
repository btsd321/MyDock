/**
 * @file   StartMenu.hpp
 * @brief  合成 Win 键打开 Windows 开始菜单。
 *
 * @details 开始菜单没有可直接启动的可执行文件：`shell:AppsFolder` 打开的是应用列表，
 *          `explorer.exe shell:::{…}` 各版本 GUID 不稳定。合成一次 Win 键是唯一与
 *          系统行为一致的方式，且不需要管理员权限。
 */
#ifndef MY_DOCK_WIN_STARTMENU_HPP
#define MY_DOCK_WIN_STARTMENU_HPP

namespace my_dock::win
{
/**
 * @brief 打开 Windows 开始菜单。
 * @return 输入注入成功返回 true；被 UIPI 拒绝时返回 false。
 * @note 不弹任何界面；调用方负责在失败时记日志。
 */
bool activateStartMenu();
}  // namespace my_dock::win

#endif  // MY_DOCK_WIN_STARTMENU_HPP
