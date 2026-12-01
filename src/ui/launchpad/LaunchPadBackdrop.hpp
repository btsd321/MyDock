/**
 * @file   LaunchPadBackdrop.hpp
 * @brief  启动台背景位图的缓存与生成：按「影响结果的参数」决定要不要重画。
 *
 * @details
 * 启动台背景是整屏壁纸按模糊强度放大渲染出来的位图，一次解码 + 模糊要几十毫秒，因此只在
 * 参数真的变了时才重做。缓存键只覆盖「影响生成结果的参数」：路径、逻辑尺寸、像素比与
 * 模糊强度。不透明度只在绘制时用 `setOpacity` 叠加，位图字节完全一样，因此不进键——否则
 * 每次拖动不透明度滑杆都会白白重新解码整张壁纸。
 *
 * @note 壁纸的缩放与模糊走 `win::renderWallpaper()`（Windows 侧实现），因此本类依赖 `win` 模块；
 *       壁纸路径的解析与系统模糊兜底仍由窗口负责。
 */
#pragma once

#include <QPixmap>
#include <QSize>
#include <QString>
#include <QtGlobal>

namespace my_dock::ui
{
/**
 * @brief 一次背景生成的输入。
 */
struct LaunchPadBackdropRequest
{
    QString path;                 ///< 壁纸路径（已由调用方解析过默认壁纸）
    QSize logicalSize;            ///< 逻辑尺寸（窗口尺寸）；为空表示当前不该有位图
    qreal devicePixelRatio{1.0};  ///< 设备像素比
    qint32 blur{0};               ///< 模糊强度（调用方先夹到合法区间）
};

/**
 * @brief 背景位图的缓存与生成。
 */
class LaunchPadBackdrop
{
public:
    /**
     * @brief 按请求刷新背景位图（参数没变时什么都不做）。
     * @param request 生成输入。
     * @return 真的走了生成路径返回 true（参数变了或还没有位图，**渲染失败也算**）；命中缓存或
     *         请求本身无效（路径 / 尺寸为空）返回 false。
     * @note 生成失败（壁纸被占用或临时不可读）会清空位图与缓存键，让下一次 resize / show
     *       还能重试；警告只打一次，避免反复重试刷日志。
     */
    bool refresh(const LaunchPadBackdropRequest& request);

    /// @brief 当前背景位图；没有可用壁纸时为空。
    const QPixmap& pixmap() const;

    /// @brief 当前缓存键；没有位图时为空串。
    const QString& key() const;

    /// @brief 是否还没有可用背景（窗口据此决定是否用系统模糊兜底）。
    bool isNull() const;

private:
    QPixmap m_pixmap;             ///< 背景位图
    QString m_key;                ///< 生成键，用于判断缓存是否失效
    bool m_failureLogged{false};  ///< 本轮失败是否已记过警告
};
}  // namespace my_dock::ui
