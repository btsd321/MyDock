/**
 * @file   DockItem.cpp
 * @brief  Dock 图标条目模型的类型字符串转换实现。
 *
 * @details
 * 配置里的类型标识必须稳定：新增类型只能追加，不允许改变已有字符串，
 * 否则旧配置文件会在升级后语义漂移。
 *
 * @note 未知标识回退为 App，保证配置文件损坏时 dock 仍能启动。
 */
#include "core/DockItem.hpp"

namespace my_dock::core
{
QString itemClassToString(ItemClass itemClass)
{
    switch (itemClass)
    {
        case ItemClass::App:
            return QStringLiteral("app");
        case ItemClass::Folder:
            return QStringLiteral("folder");
        case ItemClass::Separator:
            return QStringLiteral("separator");
        case ItemClass::Recycle:
            return QStringLiteral("recycle");
        case ItemClass::Power:
            return QStringLiteral("power");
        case ItemClass::Launchpad:
            return QStringLiteral("launchpad");
        case ItemClass::Url:
            return QStringLiteral("url");
        case ItemClass::StartMenu:
            return QStringLiteral("startmenu");
        case ItemClass::Widget:
            return QStringLiteral("widget");
        case ItemClass::Count:
            break;
    }
    // 哨兵与非法值回退为 app，保证 dock 仍能启动；显式列 Count 以保留 -Wswitch 检查
    return QStringLiteral("app");
}

ItemClass itemClassFromString(const QString& text)
{
    if (text == QStringLiteral("folder"))
    {
        return ItemClass::Folder;
    }
    if (text == QStringLiteral("separator"))
    {
        return ItemClass::Separator;
    }
    if (text == QStringLiteral("recycle"))
    {
        return ItemClass::Recycle;
    }
    if (text == QStringLiteral("power"))
    {
        return ItemClass::Power;
    }
    if (text == QStringLiteral("startmenu"))
    {
        return ItemClass::StartMenu;
    }
    if (text == QStringLiteral("widget"))
    {
        return ItemClass::Widget;
    }
    if (text == QStringLiteral("launchpad"))
    {
        return ItemClass::Launchpad;
    }
    if (text == QStringLiteral("url"))
    {
        return ItemClass::Url;
    }
    return ItemClass::App;
}
}  // namespace my_dock::core
