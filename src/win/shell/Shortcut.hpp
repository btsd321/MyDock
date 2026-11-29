/**
 * @file   Shortcut.hpp
 * @brief  .lnk 快捷方式解析，以及拖入路径的类别判定（.lnk / .url / 目录 / 普通文件）。
 *
 * @details
 * 运行指示需要把条目目标与进程映像路径比较，而条目大多是 .lnk，
 * 因此先用 IShellLinkW 读出目标路径。只读取，不调用 IShellLink::Resolve
 * （Resolve 可能搜索磁盘甚至弹窗，不适合在 dock 启动时执行）。
 *
 * 拖放入口（dock 空白处 / Folder 菜单 / 启动台）共用 `describeDroppedPath()`：
 * 它把「一个本地路径是什么、展示名该叫什么」定在一处，core 侧的
 * `makeDockItemFromDropped()` 只负责映射成条目类型。
 *
 * @note 只能在已初始化 COM 的线程或允许初始化 STA 的线程调用；函数内部自行成对初始化。
 */
#pragma once

#include <QString>

namespace my_dock::core
{
struct DroppedPath;
}  // namespace my_dock::core

namespace my_dock::win
{
/**
 * @brief 判断路径是否是 `.lnk` 快捷方式（后缀大小写不敏感）。
 * @param path 文件路径。
 * @return 后缀是 lnk 返回 true；空路径返回 false。
 * @note 只按后缀判断，不访问磁盘：调用方若需要「已存在的快捷方式」，要自己再检查
 *       `QFileInfo::isFile()`。图标解析与预览等多处都靠这个判定选择取图路径，
 *       不要在调用点重复写 `suffix().compare("lnk", ...)`。
 */
bool isShortcutPath(const QString& path);

/**
 * @brief 解析快捷方式的目标路径。
 * @param path 条目目标路径。
 * @return 不是 .lnk 时原样返回；是 .lnk 时返回其指向的文件路径；
 *         指向非文件系统对象（UWP、广告快捷方式）或读取失败时返回空串。
 */
QString resolveShortcutTarget(const QString& path);

/**
 * @brief 取「图标来源路径」：快捷方式解析到它指向的应用，其余原样返回。
 * @param target 条目目标（路径 / URL）。
 * @return 图标表应该从哪个文件读；解析失败或不是快捷方式时返回入参。
 * @note 图标索引（iconIndex）必须与来源路径配对解释：在 .lnk 上按索引取图标
 *       会落到快捷方式自己的资源，而不是目标应用的图标。
 */
QString iconSourcePath(const QString& target);

/**
 * @brief 描述一个被拖入的本地路径：类别、target 与展示名。
 * @param localPath 拖入的本地路径（绝对或相对都行，内部按当前工作目录解析）。
 * @param out 输出参数；成功时写入字段，失败时保持原值不动。
 * @return 路径可用返回 true；out 为空指针、路径为空或 `QFileInfo` 判定不存在返回 false。
 *
 * @details 判定顺序（先目录、再扩展名，大小写不敏感）：
 * - 目录 → `DroppedKind::Directory`，target 是绝对路径，展示名取目录名（根目录退回清理后的路径）；
 * - `.lnk` → `DroppedKind::Shortcut`，target **保留 .lnk 本体**，展示名取解析后的目标文件名
 *   （`completeBaseName` 为空退回 `fileName`）；解析失败退回 .lnk 自己的主名，仍返回 true；
 * - `.url` → `DroppedKind::InternetShortcut`，target 保留 .url 本体，展示名取文件主名；
 * - 其余 → `DroppedKind::File`，展示名取文件主名（为空退回带扩展名的文件名）。
 *
 * @note `IShellLinkW` 只读 `GetPath`，不调用 `IShellLink::Resolve`（后者会搜索磁盘甚至弹窗）；
 *       `.url` 的内容不解析：打开时交给 shell，与资源管理器双击的行为一致。
 */
bool describeDroppedPath(const QString& localPath, core::DroppedPath* out);
}  // namespace my_dock::win
