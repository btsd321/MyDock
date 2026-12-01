/**
 * @file   IconLoader.hpp
 * @brief  图标获取与缓存：把 dock 条目解析成可绘制的 QIcon。
 *
 * @details
 * `resolve()` 依次尝试三段，前一段给出结论就不再往下走：
 * 1. `resolveCustomIcon()`：条目自带的 `iconPath`（用户自定义图标；资源里的 SVG 按皮肤
 *    描边色染色）。路径失效时这一段不接管，交给后面两段兜底；
 * 2. `resolveBuiltinIcon()`：小部件条目的自带资源、开始菜单 / 计算机 / 回收站 / 终端、
 *    `ms-settings:` 齿轮，以及按 `core::ItemClassTraits` 的 `icon` 能力表取的玻璃砖；
 *    分隔线在这一段「命中但图标为空」；
 * 3. `resolveFileIcon()`：目标存在的本地文件 / 文件夹交给 shell（`QFileIconProvider`，
 *    .lnk 走 win::shellIconWithoutOverlays() 避免叠加箭头）。
 *
 * 三段都没有结论时用系统「计算机」图标兜底。
 *
 * @note
 * - 缓存键包含 target 与 iconPath，避免不同条目复用同一张错误图标。
 * - 本类不做线程安全保证，只在 GUI 线程使用；如需后台解码要在本类内部加锁。
 * - **.lnk 必须绕开 QFileIconProvider**：Qt 的 Windows 平台主题实现取到的快捷方式图标带箭头，
 *   而且 `SHGetFileInfo` 对快捷方式无论是否请求 overlay 都会叠加快捷方式箭头（Raymond Chen 的
 *   说明）；win::shellIconWithoutOverlays() 用 `SHGFI_SYSICONINDEX` + `ImageList_GetIcon`
 *   取基础图像，返回的是目标应用图标（或快捷方式自定义图标）。
 */
#pragma once

#include <QFileIconProvider>
#include <QHash>
#include <QIcon>
#include <QPixmap>

#include "core/DockItem.hpp"

namespace my_dock::win
{
/**
 * @brief 图标解析器，内部带一层内存缓存。
 */
class IconLoader
{
public:
    /**
     * @brief 构造图标解析器。
     */
    IconLoader() = default;

    /**
     * @brief 获取条目对应的图标。
     * @param item 目标条目。
     * @return 可用于绘制或菜单展示的图标；解析失败时返回空 QIcon。
     */
    QIcon icon(const core::DockItem& item, QRgb tint = 0);

    /**
     * @brief 获取「目标 + 自定义图标 + 语义类型」描述的图标，不需要构造 DockItem。
     * @param target 启动目标：本地路径或 URI，可为空。
     * @param iconPath 自定义图标路径，可为空。
     * @param itemClass 语义类型，决定是否取专属图标。
     * @return 图标；无法解析时返回空 QIcon。
     * @note 子条目与启动台条目都用这个重载，避免为复用缓存在调用方伪造 DockItem。
     */
    QIcon icon(const QString& target, const QString& iconPath, core::ItemClass itemClass,
               QRgb tint = 0);

    /**
     * @brief 获取条目在指定逻辑尺寸下已缩放好的位图，供 paintEvent 直接贴图。
     * @param item 目标条目。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 目标绘制设备的像素比。
     * @return 已设置 devicePixelRatio 的位图；图标为空时返回空位图。
     * @note 按「图标 × 尺寸 × 像素比（取整到 0.01）」缓存，未命中时同步解析并缩放，
     *       因此只能在绘制路径之外调用（DockWindow::warmIconCache 预热），
     *       paintEvent 使用调用方自己持有的预热结果。
     */
    QPixmap pixmap(const core::DockItem& item, qint32 logicalSize, qreal devicePixelRatio,
                   QRgb tint = 0);

    /**
     * @brief 获取「目标 + 自定义图标 + 语义类型」描述的位图，不需要构造 DockItem。
     * @param target 启动目标：本地路径或 URI，可为空。
     * @param iconPath 自定义图标路径，可为空。
     * @param itemClass 语义类型，决定是否取专属图标（启动台 / 电源等）。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 目标绘制设备的像素比。
     * @return 已设置 devicePixelRatio 的位图；无法解析时返回空位图。
     * @note 启动台条目不是 dock 条目，这个重载让调用方不必为了让缓存生效而伪造
     *       一个只填了几个字段的 DockItem；缓存与 DockItem 重载共用同一套键。
     */
    QPixmap pixmap(const QString& target, const QString& iconPath, qint32 logicalSize,
                   qreal devicePixelRatio, core::ItemClass itemClass = core::ItemClass::App,
                   QRgb tint = 0);

    /**
     * @brief 清空缓存。
     * @note 修改系统图标关联或自定义图标文件后可调用，强制重新解析。
     */
    void clear();

    /**
     * @brief 只清空按尺寸缩放好的位图缓存，保留已解析的 QIcon。
     * @note 图标尺寸范围变化（设置里改图标大小 / 放大倍率）时用它：位图按尺寸失效，
     *       QIcon 解析与尺寸无关，全部丢掉会让每个档位重走一遍 shell 解析。
     */
    void clearPixmapCache();

private:
    /**
     * @brief 图标解析所需的最小描述。
     *
     * @details 内部解析与缓存只用这三个字段；DockItem 与启动台条目都先转换成本结构，
     *          避免把「dock 条目」概念带进缓存实现。
     */
    struct IconRequest
    {
        QString target;                                   ///< 启动目标（路径或 URI）
        QString iconPath;                                 ///< 自定义图标路径
        core::ItemClass itemClass{core::ItemClass::App};  ///< 语义类型
        QRgb tint{0};                                     ///< 内置矢量图标的描边色（0 表示不染色）
    };

    /**
     * @brief 把 dock 条目转换为内部请求结构。
     * @param item 目标条目。
     * @return 只含目标、自定义图标与类型的请求。
     */
    static IconRequest requestOf(const core::DockItem& item, QRgb tint = 0);

    /**
     * @brief 解析并缓存图标（内部实现，入参是请求结构）。
     * @param request 图标请求。
     * @return 解析得到的图标；失败时为空 QIcon。
     */
    QIcon iconFor(const IconRequest& request);

    /**
     * @brief 实际解析图标（不走缓存）：按「自定义 → 语义类型 → 文件」三段依次尝试。
     * @param request 图标请求。
     * @return 解析得到的图标；三段都没有结论时退回系统计算机图标。
     */
    QIcon resolve(const IconRequest& request) const;

    /**
     * @brief 第一段：用户自定义图标。
     * @param request 图标请求。
     * @param icon 命中时写入图标。
     * @return 这一段给出结论返回 true（`icon` 可能为空表示「确实没有图标」）。
     * @note 路径失效时返回 false，让后面两段继续兜底。
     */
    bool resolveCustomIcon(const IconRequest& request, QIcon* icon) const;

    /**
     * @brief 第二段：按内置资源与语义类型给图标。
     * @param request 图标请求。
     * @param icon 命中时写入图标（分隔线是「命中但没有图标」）。
     * @return 这一段给出结论返回 true。
     * @note 判据不止 `itemClass`：小部件看它自带的 `iconPath`，开始菜单看 `itemClass`，
     *       计算机 / 回收站 / 终端按 `target` 前缀与基名判断（旧配置里 `itemClass` 可能是空的），
     *       最后才落到 `core::ItemClassTraits::icon` 能力表。
     */
    bool resolveBuiltinIcon(const IconRequest& request, QIcon* icon) const;

    /**
     * @brief 第三段：按目标文件走 shell 解析。
     * @param request 图标请求。
     * @param icon 命中时写入图标；shell 没有可用图标时可能是空图标。
     * @return 目标存在、这一段就此接管返回 true（即使拿到的图标为空，也不再退回兜底）。
     */
    bool resolveFileIcon(const IconRequest& request, QIcon* icon) const;

    /**
     * @brief 生成缓存键。
     * @param request 图标请求。
     * @return 由类型、目标、自定义图标与染色拼成的键。
     */
    QString cacheKey(const IconRequest& request) const;

    /**
     * @brief 生成位图缓存键。
     * @param request 图标请求。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 设备像素比。
     * @return 由图标键、尺寸与像素比拼成的键（单次替换，不受路径中 % 字符影响）。
     */
    QString pixmapKey(const IconRequest& request, qint32 logicalSize, qreal devicePixelRatio) const;

    /**
     * @brief 位图缓存的公共实现。
     * @param request 图标请求。
     * @param logicalSize 图标边长（逻辑像素）。
     * @param devicePixelRatio 目标绘制设备的像素比。
     * @return 已设置 devicePixelRatio 的位图；无法解析时返回空位图。
     */
    QPixmap pixmapFor(const IconRequest& request, qint32 logicalSize, qreal devicePixelRatio);

    QFileIconProvider m_provider;           ///< shell 图标提供者
    QHash<QString, QIcon> m_cache;          ///< 已解析图标缓存
    QHash<QString, QPixmap> m_pixmapCache;  ///< 按尺寸缩放好的位图缓存
};
}  // namespace my_dock::win
