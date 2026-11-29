/**
 * @file   DroppedPath.hpp
 * @brief  外部拖入的本地路径：公共描述类型与「路径 → dock 条目」的字段映射。
 *
 * @details
 * 拖放从三个入口进来：dock 主体空白处（新条目）、dock 的 Folder 列表菜单（子条目）、
 * 启动台（用户条目）。三处对「拖进来的东西是什么」的判定必须一致：目录是 Folder、
 * 快捷方式是 App、`.url` 网络快捷方式是 Url，以及图标该取谁、展示名该叫什么。
 * 因此把描述结构（DroppedPath）和字段映射放在 core，三个入口只负责「往哪个模型里加」。
 *
 * `.lnk` 为什么保留快捷方式本体、不改成它指向的 exe：
 * - 条目启动走 ShellExecute，传 `.lnk` 时由 shell 自己套用快捷方式里记录的**参数、工作目录
 *   与启动方式**；换成 exe 路径这些语义会全部丢掉（很多应用靠工作目录找配置）。
 * - 图标不需要提前解析：`win::iconSourcePath()` / IconLoader 在取图标时才解析到目标，
 *   拖入路径本身不做图标 IO。
 * - 代价是展示名：`win::describeDroppedPath()` 为了给 `.lnk` 取名字要解析一次目标
 *   （每个 `.lnk` 一次 COM 往返）。批量拖入几十个 `.lnk` 会有可见耗时，后续可以改成
 *   先落条目、名字延迟解析。
 *
 * @note
 * - 纯 QtCore，不依赖 Widgets，更不依赖 win 层：`.lnk` 的解析入口在
 *   `win::describeDroppedPath()`（win → core 方向），core 不反向 include。
 * - 本文件只做字段搬运，不访问文件系统；路径是否存在由调用方（win::describeDroppedPath）
 *   先判定。
 */

#pragma once

#include <QString>

#include "core/DockItem.hpp"

namespace my_dock::core
{
/**
 * @brief 拖入路径的语义类别，决定条目类型与展示名的取值方式。
 */
enum class DroppedKind
{
    File,              ///< 普通文件（exe、文档、图片等）
    Directory,         ///< 目录，映射为 Folder
    Shortcut,          ///< Windows 快捷方式（.lnk），target 保留 .lnk 本体
    InternetShortcut,  ///< 网络快捷方式（.url），target 保留 .url 本体，映射为 Url
};

/**
 * @brief 一个拖入的本地路径及其展示信息。
 *
 * @details 由 win 层解析（`win::describeDroppedPath()`）后交给模型层，字段含义固定：
 * - `target` 是**原始本地路径**，调用方要保留它本来的形态（`.lnk` / `.url` 都不解析）；
 * - `displayName` 是界面上显示的名字，快捷方式用解析后的目标文件名；
 * - `kind` 只表达「这是什么类别」，具体映射成哪种 ItemClass 由本文件的转换函数决定。
 */
struct DroppedPath
{
    QString target;                       ///< 原始本地路径；.lnk / .url 保留文件本体
    QString displayName;                  ///< 展示名；.lnk 用解析后的目标文件名
    DroppedKind kind{DroppedKind::File};  ///< 语义类别
};

/**
 * @brief 把拖入路径转成 dock 主 dock 层的图标条目。
 * @param dropped 已解析的拖入路径。
 * @param id 条目标识；空表示交给调用方或模型补全（本函数不生成 id）。
 * @return 填好 name / target / itemClass / id 的条目；iconPath 与 children 留空。
 * @note iconPath 为空表示「用系统图标」：图标由 IconLoader 按 target 解析，
 *       .lnk 会经 iconSourcePath 取目标应用的图标。
 */
DockItem makeDockItemFromDropped(const DroppedPath& dropped, const QString& id);

/**
 * @brief 把拖入路径转成 Folder 条目的子项。
 * @param dropped 已解析的拖入路径。
 * @param id 子项标识；空表示交给调用方补全。
 * @return 填好 name / target / itemClass / id 的子项；iconPath 与 note 留空。
 * @note 子项结构没有 children 字段（MENU 只在主 dock 层存在），
 *       因此目录拖进 Folder 菜单时只表现为一个可点击打开的 Folder 子项。
 */
DockChildItem makeDockChildItemFromDropped(const DroppedPath& dropped, const QString& id);

/**
 * @brief 生成拖入去重用的路径键。
 * @param target 条目的 target（本地路径）。
 * @return 与运行指示同一套归一后的键：原生分隔符转正斜杠、去掉 `\\?\` 长路径前缀、
 *         清理 `.` / `..` 与尾部分隔符、大小写折叠；输入为空时返回空串。
 *
 * @note 只用于「同一次/多次拖入是否重复」的比对，**不要**拿它做启动匹配或进程比对：
 *       - 归一规则与 `core::processPathKey()` 相同（内部直接复用它），但语义不同：
 *         processPathKey 服务运行指示（配合文件名兜底判定进程是否在跑），本函数只服务
 *         拖入去重；以后若 processPathKey 增加进程专用规则，应把归一逻辑复制过来；
 *       - `QDir::cleanPath` 会改写 URL 的 `://`，因此本函数只适用于本地路径；
 *       - 运行指示走 `isTargetRunning()` 的判定，两者不要混用。
 */
QString droppedTargetKey(const QString& target);
}  // namespace my_dock::core
