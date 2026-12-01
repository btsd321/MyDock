/**
 * @file   SkinPainterTestApi.hpp
 * @brief  `render::SkinPainter` 的测试入口。
 *
 * @details
 * 皮肤绘制把合成后的背景位图与合成次数放在私有缓存里：用例要靠它们证明「同一尺寸只合成
 * 一次」而不是只看像素是否相同。这些入口收在这里，`SkinPainter.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "SkinPainterTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "render/SkinPainter.hpp"

namespace my_dock::render
{
/**
 * @brief 皮肤绘制的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct SkinPainterTestApi
{
    /**
     * @brief 背景缓存中当前的位图列表。
     * @param painter 目标绘制器。
     * @return 缓存的位图副本；空位图表示该键的合成失败（缺图）。
     */
    static QList<QPixmap> cachedBackgrounds(const SkinPainter& painter)
    {
        return painter.m_backgroundCache.values();
    }

    /**
     * @brief 累计的合成次数（每次进入合成就 +1）。
     * @param painter 目标绘制器。
     * @return 合成次数，用于证明缓存命中时不再合成。
     */
    static qint32 composeCount(const SkinPainter& painter)
    {
        return painter.m_composeCount;
    }
};
}  // namespace my_dock::render
