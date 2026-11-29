/**
 * @file   PowerActions.hpp
 * @brief  电源菜单动作：锁定、睡眠、注销、重启、关机。
 *
 * @details
 * 与界面无关的薄封装：锁定/睡眠/注销走 Win32 API，重启/关机复用系统
 * shutdown.exe（不需要自己提升令牌，行为与开始菜单一致）。
 *
 * @note
 * - 重启与关机由调用方负责二次确认，本模块不做任何确认。
 * - 所有动作成功返回 true；失败通过 error 输出中文原因。
 */
#pragma once

#include <QString>

namespace my_dock::win
{
/**
 * @brief 电源动作类型。
 */
enum class PowerAction
{
    Lock,      ///< 锁定工作站
    Sleep,     ///< 进入睡眠
    SignOut,   ///< 注销当前用户
    Restart,   ///< 重启
    Shutdown,  ///< 关机
};

/**
 * @brief 执行电源动作。
 * @param action 目标动作。
 * @param error 可选错误输出。
 * @return 已发起操作返回 true。
 */
bool performPowerAction(PowerAction action, QString* error = nullptr);

/**
 * @brief 电源动作的稳定英文键（写进 dock 条目 target）。
 * @param action 目标动作。
 * @return lock / sleep / signout / restart / shutdown。
 */
QString powerActionKey(PowerAction action);

/**
 * @brief 由稳定英文键解析电源动作。
 * @param key 条目 target，大小写不敏感。
 * @param action 解析结果输出。
 * @return 键可识别返回 true；否则 false（调用方应记日志）。
 */
bool powerActionFromKey(const QString& key, PowerAction* action);
}  // namespace my_dock::win
