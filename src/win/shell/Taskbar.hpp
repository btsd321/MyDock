/**
 * @file   Taskbar.hpp
 * @brief  Windows 任务栏的几何：停在屏幕哪条边、常态厚度是多少。
 *
 * @details
 * 自动隐藏的任务栏被收回屏幕外时，`QScreen::availableGeometry()` 会退回整屏，
 * 依赖可用区域摆放的置顶窗口（dock）就会压到任务栏弹出的位置上。
 * 这里直接读任务栏窗口的矩形：尺寸（厚度）在自动隐藏时保持不变，位置会移到屏幕外，
 * 因此「厚度」可以当作任务栏的常态高度使用，与它当前是否隐藏无关。
 *
 * 显示器按原生矩形与 `QScreen::geometry()` 匹配：Qt 在 Windows 上的屏幕坐标原点
 * 就是原生坐标（不做缩放），只有宽高需要乘像素比，所以换算没有歧义。
 *
 * @note 支持主任务栏与 Win11 的副屏任务栏（`Shell_SecondaryTrayWnd`）；
 *       只接受 `explorer.exe` 创建的这两个窗口类，避免第三方同名窗口篡改摆放。
 * @note 查询失败（资源管理器未运行等）返回 `std::nullopt`，调用方按「没有任务栏」处理。
 */
#pragma once

#include <QRect>
#include <QString>
#include <Qt>
#include <QtGlobal>
#include <optional>

namespace my_dock::win
{
/**
 * @brief 任务栏的停靠边与常态厚度。
 */
struct TaskbarMetrics
{
    Qt::Edge edge{Qt::BottomEdge};  ///< 任务栏贴在屏幕的哪条边
    qint32 thickness{0};            ///< 常态厚度（逻辑像素），与当前是否自动隐藏无关
};

/**
 * @brief 由任务栏窗口矩形判定它停在哪条边、常态厚度多少。
 * @param barRect     任务栏窗口矩形（原生像素，右/下为排他边界）。
 * @param monitorRect 目标显示器的原生边界（`MONITORINFOEXW.rcMonitor`，右/下排他）。
 * @param devicePixelRatio 该显示器的像素比，用于把厚度换算成逻辑像素。
 * @return 判定成功的边与厚度；矩形明显不属于这块显示器（或厚度非法）时返回 `std::nullopt`。
 * @note 自动隐藏时任务栏整体在屏幕外、可见时压在屏幕边内，两种情况都以「中心线在边外侧」
 *       分类，并要求沿边至少覆盖显示器的一半，避免把相邻屏的任务栏算进来。
 */
std::optional<TaskbarMetrics> classifyTaskbarRect(const QRect& barRect, const QRect& monitorRect,
                                                  qreal devicePixelRatio);

/**
 * @brief 查询指定屏幕上的任务栏几何。
 * @param screenGeometry 该屏幕的边界（`QScreen::geometry()`，逻辑像素；原点即原生坐标）。
 * @param devicePixelRatio 该屏幕的像素比，用于把窗口像素换算成逻辑像素。
 * @return 找到该屏幕的任务栏时返回它的边与厚度；没有或查询失败返回 `std::nullopt`。
 * @note 只在 GUI 线程调用；内部用 `EnumWindows`，不创建窗口、不改系统状态。
 */
std::optional<TaskbarMetrics> taskbarMetrics(const QRect& screenGeometry, qreal devicePixelRatio);
}  // namespace my_dock::win
