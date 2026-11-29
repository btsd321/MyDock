/**
 * @file   LaunchPadItem.hpp
 * @brief  启动台「用户条目」值类型：用户自己添加的图标及其显示 / 启动参数。
 *
 * @details
 * 启动台从「扫描系统条目」改成「默认空、用户自己添加」之后，条目不再由索引产生，
 * 而是由用户通过界面的「添加」动作逐条建立。本文件只放与存储、界面都无关的值类型：
 * - 存储层（LaunchPadItemsStore）按它读写 launchpad-items.json；
 * - 内存模型（LaunchPadItems）按它维护用户条目列表，并适配成窗口层使用的
 *   `launcher::LaunchEntry`；
 * - 界面层只读不写，用它展示名称与图标。
 *
 * @note
 * - 本头文件只依赖 QtCore，不引入 Widgets / Win32，保持数据层可无 GUI 单测。
 * - `LaunchPadItem` 是聚合类型，字段都有默认值；测试与调用方按字段赋值即可，
 *   不要依赖聚合初始化的成员顺序。
 * - 归一化（空 id 补全、空名称兜底、target 可达性校验、order 重排、条数上限）
 *   不在本类型里做：加载路径由 LaunchPadItemsStore 负责，内存修改路径由
 *   LaunchPadItems 负责，规则集中在一处，避免两边漂移。
 */
#pragma once

#include <QString>
#include <QtGlobal>

namespace my_dock::launcher
{
/// 用户条目条数上限：与存储层的写入上限一致，界面与内存模型都按此截断。
constexpr qsizetype kMaxLaunchPadItems = 500;

/**
 * @brief 启动台中的一个用户条目。
 *
 * @details 一次填好绘制与启动所需的全部字段，绘制路径不再访问文件系统。
 */
struct LaunchPadItem
{
    QString id;            ///< 8 位 UUID 片段；空值由加载 / 插入路径补全
    QString name;          ///< 显示名；为空时加载阶段用目标文件名兜底
    QString target;        ///< 启动目标：绝对路径或 URL（http / https / 自定义 scheme）
    QString iconPath;      ///< 用户自选图标，可为资源路径 ":/launchpad-icons/xxx.svg"；
                           ///< 空表示从 target 取图标
    qint32 iconIndex{-1};  ///< 从 target 取第几个图标（修正图标选中项），-1 表示默认
    qint32 order{0};       ///< 网格单元下标（启动台按它摆放图标）；同一集合内唯一，允许中间留空
};
}  // namespace my_dock::launcher
