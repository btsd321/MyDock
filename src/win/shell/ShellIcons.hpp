/**
 * @file   ShellIcons.hpp
 * @brief  外壳取图标：枚举可执行文件 / 库里的全部图标，以及取不带叠加图标的外壳图标。
 *
 * @details
 * Windows 的 exe / dll / ico 往往带多个图标资源（资源管理器「更改图标」、任务管理器都能列出全部）。
 * 本项目此前只有 `QFileIconProvider` 一条取图路径，它只给默认图标（索引 0），于是「修正图标」
 * 只能退回系统默认图标，没法在多个图标里挑一个。本模块用 `ExtractIconExW` 补齐这一步：
 * - `shellIconCount()`：该文件里有几个图标，供选择器决定要不要铺开、铺多少；
 * - `shellIconAt()`：按索引取一个；
 * - `shellIcons()`：按顺序取前 limit 个，选择器一次铺开用。
 *
 * 另一条路径 `shellIconWithoutOverlays()` 解决「快捷方式箭头」问题：
 * Qt 的 Windows 平台主题实现（`qwindowstheme.cpp` 的 `QFileIconProvider`）取到的 `.lnk` 图标
 * 带快捷方式箭头。更关键的是，`SHGetFileInfo` 对快捷方式有特殊处理：**无论是否传
 * `SHGFI_ADDOVERLAYS`**，返回的 HICON 都会被叠加快捷方式箭头（Raymond Chen 的说明：
 * https://devblogs.microsoft.com/oldnewthing/20110127-00/?p=11653/）。
 * 所以本函数不直接请求 HICON，而是用 `SHGFI_SYSICONINDEX` 取系统图像列表与图标索引，
 * 再用 `ImageList_GetIcon(..., ILD_NORMAL)` 取出基础图标——覆盖图标在单独的 overlay
 * 图像列表里，这样拿到的才是快捷方式的目标图标（或快捷方式自定义图标），没有箭头。
 *
 * `ExtractIconExW` 的实测语义（Windows 11 24H2，覆盖 notepad.exe / shell32.dll / imageres.dll，
 * 用例见 tests/win/shell-icons/）：
 * - **数量**：`nIconIndex = -1`、两个 HICON 出参都给 `nullptr`、`nIcons = 0` 时返回图标个数
 *   （notepad.exe 4、shell32.dll 335、imageres.dll 369）。文本文件、目录、不存在的路径返回 0。
 *   这不是「失败码」，函数没有 `GetLastError` 契约，也不会抛异常。
 * - **单项**：索引落在 `[0, count)` 时返回 2——返回值是「取出的 HICON 个数」，large + small 各一个，
 *   两个句柄都被填上；索引越界返回 0 且两个句柄都是 `nullptr`；文件打不开时返回 `0xFFFFFFFF`
 *   且句柄是 `nullptr`。因此**成功只能以句柄非空判定**，不能拿返回值与 1 比较。
 * - **负索引不是倒数**：传负数且句柄非空时按资源 ID 解释（-1 表示从 1 号资源开始提取），
 *   与「查数量」共用 -1 但语义完全不同，所以本模块先把负索引挡掉，不交给 shell。
 *
 * @note
 * - 只对**已存在的本地文件**调用 shell：目录、空路径、不存在的路径直接返回 0 / 空图标，
 *   并记日志（跳过原因），不拿 shell 的通用文件图标冒充结果。
 * - 取的是 large 图标，尺寸是系统度量值（本机 `SM_CXICON` = 32×32），不是高分辨率资源；
 *   调用方按需要缩放，128px 预览会有插值放大。large 缺失（个别只带小图标的资源）时退回 small。
 * - 每次调用都重新访问 shell 并解码，不做缓存：一次取 64 个图标约几十毫秒。
 *   选择器应在打开时取一次并自己留住结果，**不要**放进绘制路径或每帧调用。
 * - `QImage` / `QPixmap` 有 GUI 线程亲和性，只能在 GUI 线程调用。
 * - `shellIconWithoutOverlays()` 与多图标枚举是两条独立路径：前者给「默认图标」，后者给
 *   「第 index 个资源」，不要混用；快捷方式的图标索引必须按解析后的目标路径解释。
 *
 * @warning `shellIcons()` 会跳过提取失败的索引，列表长度可能小于请求数量；顺序是索引顺序，
 *          但「第 k 个元素」不一定对应「索引 k」，调用方不要用列表下标反查图标索引。
 */
#pragma once

#include <QIcon>
#include <QList>
#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief `shellIcons()` 单次请求的硬上限。
 *
 * @details 再大也只是把同一个文件里几十上百个大图标解码成位图：选择器一屏展示不了，
 *          还白占内存。超过该值的 limit 会被夹到该值。
 */
constexpr qsizetype kShellIconBatchLimit = 64;

/**
 * @brief 「修正图标」选择器建议一次取的数量（8 列 × 4 行）。
 *
 * @details 只是给调用方的推荐值，本模块不强制；需要更多时由调用方按页取，
 *          但单次不要超过 `kShellIconBatchLimit`。
 */
constexpr qsizetype kShellIconPickerLimit = 32;

/**
 * @brief 查询文件里可提取的图标数量。
 * @param path 本地文件路径（exe / dll / ico 等）。
 * @return 图标个数，`>= 0`；路径为空、不是已存在的文件、不是图标源或查询失败时返回 0。
 * @note 返回 0 有两种含义：文件里确实没有图标资源（qCDebug），或无法判断（qCWarning，
 *       例如不是文件、`ExtractIconExW` 返回 `0xFFFFFFFF`）。本函数不抛异常。
 */
qint32 shellIconCount(const QString& path);

/**
 * @brief 取文件里第 index 个图标（large 尺寸）。
 * @param path 本地文件路径。
 * @param index 从 0 开始的图标索引；负数直接返回空图标（负索引在 `ExtractIconExW` 里是资源 ID
 * 语义）。
 * @return 图标；索引越界、路径无效、shell 提取或 HICON 解码失败时返回空 QIcon，并记 qCWarning。
 * @note 每次调用都会重新提取，不缓存。
 */
QIcon shellIconAt(const QString& path, qint32 index);

/**
 * @brief 按顺序取前 limit 个图标。
 * @param path 本地文件路径。
 * @param limit 最多取多少个；`<= 0` 返回空列表，大于 `kShellIconBatchLimit` 时夹到该值。
 * @return 非空图标列表：提取失败的索引被跳过，因此长度 `<= min(count, limit)`。
 *         调用方不要用列表下标反查图标索引。
 */
QList<QIcon> shellIcons(const QString& path, qsizetype limit);

/**
 * @brief 取文件的 shell 图标，且**不叠加快捷方式箭头等外壳覆盖图标**。
 * @param path 本地文件路径（必须真实存在，`.lnk` 也支持）。
 * @return 图标；路径无效、`SHGetFileInfoW` 失败或 HICON 解码失败时返回空 QIcon。
 *
 * @details
 * 不直接请求 `SHGFI_ICON`：`SHGetFileInfo` 对快捷方式有特殊处理，**无论是否传
 * `SHGFI_ADDOVERLAYS` / `SHGFI_OVERLAYINDEX`**，返回的 HICON 都会叠加快捷方式箭头
 * （Raymond Chen：https://devblogs.microsoft.com/oldnewthing/20110127-00/?p=11653/）。
 * 这里只请求 `SHGFI_SYSICONINDEX | SHGFI_LARGEICON` 拿到系统图像列表与图标索引，
 * 再用 `ImageList_GetIcon(..., ILD_NORMAL)` 取基础图像：覆盖图标在单独的 overlay 图像列表里，
 * 因此结果不带箭头。对快捷方式，这个基础图像是目标应用图标；快捷方式自身设置过自定义图标时
 * 返回自定义图标。
 *
 * 也不能传 `SHGFI_USEFILEATTRIBUTES`：它按扩展名返回通用图标，不会去解析快捷方式目标，
 * 路径必须真实存在才能拿到上述结果。
 *
 * @note 取的是 `SHGFI_LARGEICON` 尺寸（通常是 32×32），不做多尺寸提取；需要高分辨率时由调用方
 *       自行缩放。每次调用都重新访问 shell 并解码，调用方应把结果放进自己的缓存。
 * @warning 与多图标枚举一样只能在 GUI 线程调用（内部构造 QPixmap）。
 */
QIcon shellIconWithoutOverlays(const QString& path);
}  // namespace my_dock::win
