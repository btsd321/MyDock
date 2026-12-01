/**
 * @file   LaunchPadControllerTestApi.hpp
 * @brief  `LaunchPadController` 的测试入口（与窗口的 TestApi 同一套约定）。
 *
 * @details
 * 控制器把条目配置路径与窗口生命周期都藏在私有成员里，用例需要换一个临时配置文件、
 * 也需要观察窗口实际拿到的动画步进。这些入口收在这里：`LaunchPadController.hpp` 只留
 * 前置声明与友元，本文件只在定义 `MYDOCK_TESTING` 的测试目标里编译。
 */
#pragma once

#ifndef MYDOCK_TESTING
#error "LaunchPadControllerTestApi 只在测试目标里用：请通过 mydock_add_test(...) 编译"
#endif

#include "ui/launchpad/LaunchPadController.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindowTestApi.hpp"

namespace my_dock::ui
{
/**
 * @brief 控制器的测试入口（全部为静态方法，接收者作第一个参数）。
 */
struct LaunchPadControllerTestApi
{
    /**
     * @brief 换一个条目配置路径（例如 QTemporaryDir 下的文件）。
     * @param controller 目标控制器。
     * @param path 配置文件绝对路径；传空串恢复默认路径。
     * @note 只换读写器，不重新加载：用例接着调 open() 才读文件，避免读到一半的状态。
     * @note 路径变了等于「还没读过配置」：让 save() 重新走一次读盘后的判定。窗口持有条目
     *       模型的裸指针，模型一销毁就必须先丢掉窗口，否则下次 open() 会拿悬垂指针。
     */
    static void setItemsFilePath(LaunchPadController& controller, const QString& path)
    {
        controller.m_store = launcher::LaunchPadItemsStore(
            path.isEmpty() ? launcher::LaunchPadItemsStore::defaultFilePath() : path);
        if (controller.m_window != nullptr)
        {
            controller.m_window->hide();
            controller.m_window.reset();
        }
        controller.m_items.reset();
        controller.m_loaded = false;
    }

    /**
     * @brief 启动台窗口当前的动画定时器步进。
     * @param controller 目标控制器。
     * @return 窗口已建时返回它的步进（毫秒）；还没打开过启动台（窗口未建）时返回 -1。
     * @note 用来验证 setRenderFps() 的两条路径：建窗前暂存、建窗时下发。
     */
    static qint32 animationFrameInterval(const LaunchPadController& controller)
    {
        return controller.m_window != nullptr
                   ? LaunchPadWindowTestApi::animationFrameInterval(*controller.m_window)
                   : -1;
    }
};
}  // namespace my_dock::ui
