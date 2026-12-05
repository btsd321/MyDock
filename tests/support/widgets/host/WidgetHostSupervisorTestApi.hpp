/**
 * @file   WidgetHostSupervisorTestApi.hpp
 * @brief  WidgetHostSupervisor 的用例专用入口：用注入参数构造监督者。
 *
 * @details
 * 生产构造函数不接受任何参数；用例需要把握手 / 请求 / 退避等超时压到毫秒级，因此
 * 生产类里保留一个只在 `MYDOCK_TESTING` 下编译的私有构造函数，由本入口转发。
 * 测试目标经 MODULE_SRC 重编 `WidgetHostSupervisor.cpp` 后即可使用。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "WidgetHostSupervisorTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include <memory>

#include "widgets/host/WidgetHostSupervisor.hpp"

namespace my_dock::widgets
{
/**
 * @brief 宿主监督者的用例专用入口。
 */
struct WidgetHostSupervisorTestApi
{
    /**
     * @brief 用注入参数构造监督者。
     * @param options 运行参数，按值保存。
     * @return 构造好的监督者；调用方拥有所有权。
     * @note 不转发 parent：返回值是独占指针，再挂父对象会变成双重所有权。
     *       构造函数是私有的，不能用 std::make_unique，这里用 new 包装。
     */
    static std::unique_ptr<WidgetHostSupervisor> create(
        const WidgetHostSupervisor::Options& options)
    {
        return std::unique_ptr<WidgetHostSupervisor>(new WidgetHostSupervisor(options, nullptr));
    }
};
}  // namespace my_dock::widgets
