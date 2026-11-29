/**
 * @file   DockItem.hpp
 * @brief  Dock 图标条目模型：dock 上每一个可点击项的数据定义。
 *
 * @details
 * 图标按语义 Class 分发（ICON / BLANK / MENU / RECYCLE / SHUTDOWN / LAUNCHPAD），
 * 但字段收敛为 target + itemClass 两个核心概念，落盘格式改为 JSON。
 *
 * @note
 * - target 既可以是本地路径（exe / lnk / 文件夹），也可以是 URI（如 ms-settings:）。
 * - id 只用于稳定引用与拖拽排序，不承担跨机器迁移语义，迁移器负责重新分配。
 * - Folder 条目的子列表使用独立的 DockChildItem 结构（不嵌套），
 *   避免 DockItem 自引用导致 QList 实例化时类型不完整。
 */
#pragma once

#include <QList>
#include <QMetaType>
#include <QString>

namespace my_dock::core
{
/**
 * @brief 图标语义类型，决定点击行为与图标来源。
 */
enum class ItemClass
{
    App,        ///< 普通应用（exe / lnk）
    Folder,     ///< 文件夹，展开为子 dock（主 dock 层）或文件夹快捷方式（子 dock 层）
    Separator,  ///< 间隔符，不响应点击
    Recycle,    ///< 回收站，后续使用空 / 满双帧图标
    Power,      ///< 电源菜单
    Launchpad,  ///< 启动台入口
    Url,        ///< 网址或自定义 URI
    StartMenu,  ///< 开始菜单（点击合成 Win 键打开系统开始菜单）
    Widget,     ///< 小部件入口（target 是内置小部件类型名，点击显示/隐藏对应实例）
    Count,      ///< 仅用于清单校验的哨兵值，不是真实条目类型（不要写入配置）
};

/**
 * @brief Folder 条目的子列表成员（非嵌套，对应 MENU 条目的子项）。
 *
 * @details
 * 子项不允许再有 children（MENU 只在主 dock 层存在，不递归）。
 * 使用独立结构体而非 DockItem 自引用，避免递归类型导致 QList 实例化问题。
 */
struct DockChildItem
{
    QString id;                           ///< 稳定标识
    QString name;                         ///< 显示名
    QString target;                       ///< 启动目标：本地路径或 URI
    ItemClass itemClass{ItemClass::App};  ///< 语义类型（不支持 Power/Recycle/Launchpad）
    QString iconPath;                     ///< 自定义图标路径；为空时使用系统图标
    QString note;                         ///< 备注
};

/**
 * @brief dock 上的一个图标条目。
 */
struct DockItem
{
    QString id;                           ///< 稳定标识，拖拽排序与配置引用使用
    QString name;                         ///< 显示名，同时作为悬停提示
    QString target;                       ///< 启动目标：本地路径或 URI
    ItemClass itemClass{ItemClass::App};  ///< 语义类型
    QString iconPath;                     ///< 自定义图标路径；为空时使用系统图标
    QString note;                         ///< 备注
    QList<DockChildItem> children;        ///< Folder 条目的子列表（非嵌套，仅主 dock 层使用）
};

/**
 * @brief 把语义类型转成 JSON 中使用的稳定字符串。
 * @param itemClass 待转换的类型。
 * @return 小写标识，例如 "app"、"folder"。
 */
QString itemClassToString(ItemClass itemClass);

/**
 * @brief 把 JSON 中的字符串还原为语义类型。
 * @param text 配置中的标识。
 * @return 对应类型；无法识别时回退为 ItemClass::App。
 */
ItemClass itemClassFromString(const QString& text);
}  // namespace my_dock::core
// 应用中心的 itemChosen 信号按值传 DockItem：QSignalSpy / 队列连接都需要元类型
Q_DECLARE_METATYPE(my_dock::core::DockItem)