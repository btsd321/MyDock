/**
 * @file   DesktopWallpaper.hpp
 * @brief  桌面壁纸读取与窗口模糊的 Win32 封装。
 *
 * @details
 * 启动台（LaunchPad）以系统壁纸作为全屏背景：
 * - 壁纸路径来自 `SystemParametersInfoW(SPI_GETDESKWALLPAPER)`，不读注册表、不联网；
 * - 位图按「等比缩放铺满 + 居中裁切」生成；模糊用「降采样 + 平滑放大」近似，
 *   不引入任何第三方图像库；
 * - Win10/11 的窗口模糊（`SetWindowCompositionAttribute` 的 `ACCENT_ENABLE_BLURBEHIND`）
 *   只作为可选增强，系统不支持或调用失败时返回 false，由调用方静默降级到自绘壁纸。
 *
 * @note
 * - 头文件不暴露 `windows.h`：窗口句柄以 `quintptr` 传入，Win32 类型只出现在 .cpp 里。
 * - `QPixmap` 有线程亲和性，所有函数只能在 GUI 线程调用。
 * - 读取壁纸与解码图片是磁盘 + CPU 操作，调用方必须缓存结果（按「路径 × 尺寸 × 像素比 ×
 *   模糊强度」失效），不要放进绘制路径。
 */
#pragma once

#include <QPixmap>
#include <QSize>
#include <QString>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 读取当前用户的系统桌面壁纸路径。
 * @return 壁纸文件绝对路径；没有壁纸、文件不存在或 API 失败时返回空串。
 */
QString systemWallpaperPath();

/**
 * @brief 把壁纸文件渲染成窗口背景位图。
 * @param path 壁纸文件路径；为空时直接返回空位图。
 * @param logicalSize 目标逻辑尺寸，通常取窗口客户区尺寸。
 * @param devicePixelRatio 目标设备的像素比；小于等于 0 时返回空位图。
 * @param blurStrength 模糊强度 0..100，越界值会被钳制；0 表示不模糊。
 * @return 已设置 devicePixelRatio 的位图；文件不可读或解码失败时返回空位图。
 * @note 位图按物理像素生成并设置像素比，绘制时用 `drawPixmap(QPointF, pixmap)` 直接贴图，
 *       不需要调用方再缩放。
 */
QPixmap renderWallpaper(const QString& path, const QSize& logicalSize, qreal devicePixelRatio,
                        qint32 blurStrength);

/**
 * @brief 开关窗口模糊（Win10 的 `ACCENT_ENABLE_BLURBEHIND` / Win11 的亚克力策略）。
 * @param windowHandle 窗口句柄（`QWidget::winId()`）。
 * @param enabled true 开启模糊，false 关闭。
 * @return 系统接受设置返回 true；无头平台、句柄无效或系统不提供该 API 时返回 false。
 * @note 返回 false 是正常情况（Win7/8、DWM 合成关闭、精简版系统），调用方不得据此报错，
 *       也不要弹窗提示；降级路径就是自绘壁纸。
 * @note 返回 true 只代表系统接受了该策略，不保证肉眼可见：Win10 用 `ACCENT_ENABLE_BLURBEHIND`，
 *       Win11（build >= 22000）改用 `ACCENT_ENABLE_ACRYLICBLURBEHIND`，因为前者在 Win11 上是
 *       no-op。窗口若整块被不透明壁纸挡住，模糊本来也看不到，本体无法在无桌面环境验证。
 */
bool setWindowBlurBehind(quintptr windowHandle, bool enabled);
}  // namespace my_dock::win
