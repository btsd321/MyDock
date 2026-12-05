/**
 * @file   MenuActionIconsTestApi.hpp
 * @brief  MenuActionIcons 的用例专用入口：解码次数观察。
 *
 * @details
 * 生产代码里只在定义 `MYDOCK_TESTING` 时才编译 `menuIconDecodeCount()`（实现位于
 * `src/ui/common/MenuActionIcons.cpp` 的 `detail` 命名空间），测试目标经 MODULE_SRC
 * 重编该文件后由这里转发，保证「测试接口都放在 tests/support」。
 */
#pragma once

#include <QtGlobal>

namespace my_dock::ui::detail
{
/**
 * @brief 实际执行过解码（未命中缓存）的次数。
 * @return 累计解码次数。
 */
qsizetype menuIconDecodeCount();
}  // namespace my_dock::ui::detail

namespace my_dock::ui
{
/**
 * @brief 菜单动作图标的用例专用入口。
 */
struct MenuActionIconsTestApi
{
    /**
     * @brief 实际执行过解码（未命中缓存）的次数。
     * @return 累计解码次数。
     * @note 用例用它证明「重复取同一个动作命中缓存」，而不是只看 QIcon 内容是否相同
     *       （QIcon::cacheKey 对相同内容也会相同，无法区分是否重建）。
     */
    static qsizetype decodeCount()
    {
        return detail::menuIconDecodeCount();
    }
};
}  // namespace my_dock::ui
