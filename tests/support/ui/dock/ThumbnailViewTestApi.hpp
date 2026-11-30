/**
 * @file   ThumbnailViewTestApi.hpp
 * @brief  `ui::ThumbnailView` 的测试入口。
 *
 * @details
 * 预览条把槽矩形、命中槽、提交节流都放在私有成员里：用例要断言「贴 dock 的边不动、朝屏幕内
 * 长」，还得在没有真实屏幕的无头平台上给一块可预测的可用区。这些入口收在这里，
 * `ThumbnailView.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "ThumbnailViewTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "ui/dock/ThumbnailView.hpp"

namespace my_dock::ui
{
/**
 * @brief 预览条的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct ThumbnailViewTestApi
{
    /// @brief 当前帧每个槽的矩形（本窗口客户区坐标）；未显示时为空。
    static QList<QRect> slotRects(const ThumbnailView& view)
    {
        return view.m_slotRects;
    }

    /// @brief 当前光标命中的槽下标；-1 表示不在任何槽上。
    static qsizetype hoverSlot(const ThumbnailView& view)
    {
        return view.m_hoverSlot;
    }

    /**
     * @brief 覆盖「预览条所在屏幕可用区」。
     * @param view 目标预览条。
     * @param area 可用区（屏幕坐标）；传空矩形恢复按锚点查真实屏幕。
     * @note 无头平台（minimal）的虚拟屏幕只有 240×320，比预览条还窄，位置会被夹成固定值，
     *       无法断言「贴 dock 的边不动、朝屏幕内长」。用例用它在无头环境里给一块
     *       1920×1080 的可预测区域。
     */
    static void setScreenArea(ThumbnailView& view, const QRect& area)
    {
        view.m_screenAreaForTesting = area;
    }

    /**
     * @brief 放大动画器本体。
     * @param view 目标预览条。
     * @return 动画器指针，可读 cursor() / amount()，也可用 setActive(false) +
     *         MagnifyAnimatorTestApi::advance() 做确定性推进。
     */
    static MagnifyAnimator* animator(ThumbnailView& view)
    {
        return &view.m_animator;
    }

    /**
     * @brief 已提交（几何 + DWM 目标矩形）的帧数。
     * @param view 目标预览条。
     * @return 自本次 show() 起的提交次数。
     * @note 弹簧是按 5ms 一拍推进的，提交却按 DWM 合成节拍节流，两者次数不该相等。
     */
    static qsizetype commitCount(const ThumbnailView& view)
    {
        return view.m_commitCount;
    }

    /**
     * @brief 覆盖提交节流间隔。
     * @param view 目标预览条。
     * @param intervalMs 毫秒；0 表示每个变化帧都立即提交（逐像素断言用）。
     */
    static void setCommitInterval(ThumbnailView& view, qint32 intervalMs)
    {
        view.m_commitIntervalMs = intervalMs < 0 ? 0 : intervalMs;
    }
};
}  // namespace my_dock::ui
