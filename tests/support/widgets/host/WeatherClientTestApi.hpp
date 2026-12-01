/**
 * @file   WeatherClientTestApi.hpp
 * @brief  `widgets::WeatherClient` 的测试入口。
 *
 * @details
 * 天气客户端把「定位坐标的有效期」按小时配置，用例要把它压到秒级才能在几秒内验证过期
 * 逻辑。这个入口收在这里，`WeatherClient.hpp` 只留前置声明与友元。
 *
 * @note 只在定义 `MYDOCK_TESTING` 的测试目标里编译；实现内联。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "WeatherClientTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "widgets/host/WeatherClient.hpp"

namespace my_dock::widgets
{
/**
 * @brief 天气客户端的测试入口。
 */
struct WeatherClientTestApi
{
    /**
     * @brief 把定位缓存与坐标有效期改成秒级，便于验证过期逻辑。
     * @param client 目标客户端。
     * @param seconds 有效期（秒）；负数恢复用 `locationCacheHours`。
     */
    static void setLocationValiditySeconds(WeatherClient& client, qint32 seconds)
    {
        client.m_locationValidityOverrideSecs = seconds;
    }
};
}  // namespace my_dock::widgets
