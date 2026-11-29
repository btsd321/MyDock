/**
 * @file   AutoStart.hpp
 * @brief  开机自启动：读写当前用户 HKCU 的 Run 注册表项。
 *
 * @details
 * 「随 Windows 登录启动」用注册表实现：
 * - 根键固定 `HKEY_CURRENT_USER`，只影响当前用户，不需要管理员权限；
 * - 子键 `Software\Microsoft\Windows\CurrentVersion\Run`，值名 `my_dock`；
 * - 值类型 `REG_SZ`，数据是**带双引号**的当前 exe 绝对路径（路径可能含空格）。
 *
 * 程序换过目录后值里的旧路径会失效：`queryAutoStart()` 把这种情况报成
 * `AutoStartState::StalePath`，调用方据此重写为当前路径。
 *
 * @note
 * - 本模块只读写这一个值，**不碰** `StartupApproved\Run`：用户在任务管理器的「启动」页
 *   禁用自启动时，Windows 只改那里的二进制标志、保留 Run 值，这里读到的仍是
 *   `Enabled`。任务管理器优先于本设置，界面文案要按这个口径写。
 * - 查询失败（打开键 / 读值报错、值类型不是 `REG_SZ`、两次读取之间被改）返回
 *   `AutoStartState::Error` 并带中文原因，不要用 `Disabled` 抹掉失败语义——
 *   那会让上层以为「本来就没开」。
 * - 写入失败（安全软件拦截、组策略禁用 Run）返回 false，上层必须回滚设置并提示用户。
 *
 * @warning 生产路径只写 `my_dock` 这一个值名；测试通过 `AutoStartTarget` 指定自己的
 *          子键与值名，**绝不能**把测试数据写进真正的 Run 键——Windows 会执行里面的每一条。
 */
#pragma once

#include <QString>

namespace my_dock::win
{
/**
 * @brief 自启动项的观测状态。
 */
enum class AutoStartState
{
    Disabled,   ///< 注册表里没有该值（键或值不存在），等价于「没开」
    Enabled,    ///< 有该值，且命令行指向当前 exe
    StalePath,  ///< 有该值，但指向别的路径（程序换过目录）
    Error,      ///< 读取失败，原因见出参 `error`
};

/**
 * @brief 自启动项的注册表位置与命令行。
 *
 * @note 三个字段留空都表示「取默认值」：生产环境的 Run 子键、值名 `my_dock`、
 *       当前 exe 的带引号路径。单测传入自己的子键与值名，避免污染真实 Run 键。
 */
struct AutoStartTarget
{
    QString subKey;     ///< 注册表子键（相对 HKEY_CURRENT_USER）
    QString valueName;  ///< 值名
    QString command;    ///< 要写入的命令行，含引号；空串表示由当前 exe 生成
};

/**
 * @brief 自启动项所在的注册表子键（当前用户）。
 * @return `Software\Microsoft\Windows\CurrentVersion\Run`。
 */
QString autoStartSubKey();

/**
 * @brief 自启动项的注册表值名。
 * @return 固定为 `my_dock`。
 */
QString autoStartValueName();

/**
 * @brief 当前 exe 的自启动命令行（绝对路径 + 双引号）。
 * @return 例如 `"C:\Program Files\my_dock\my_dock.exe"`。
 * @note 必须在 `QCoreApplication` 构造之后调用，否则 `applicationFilePath()` 为空。
 */
QString autoStartCommand();

/**
 * @brief 查询自启动项的当前状态。
 * @param target 注册表位置与期望命令行；留空字段取默认值。
 * @param registeredCommand 可选输出，注册表里实际存的命令行（键/值不存在时为空串）。
 * @param error 可选输出，读取失败时的中文原因。
 * @return 观测到的状态；读不到时返回 `AutoStartState::Error`。
 */
AutoStartState queryAutoStart(const AutoStartTarget& target = AutoStartTarget{},
                              QString* registeredCommand = nullptr, QString* error = nullptr);

/**
 * @brief 打开或关闭自启动项（幂等）。
 * @param enabled true 写入 / 重写为当前 exe 路径，false 删除该值。
 * @param target 注册表位置与命令行；留空字段取默认值。
 * @param error 可选输出，失败时的中文原因。
 * @return 成功返回 true；键或值本来就不存在也算成功。
 */
bool setAutoStart(bool enabled, const AutoStartTarget& target = AutoStartTarget{},
                  QString* error = nullptr);

/**
 * @brief 按当前 exe 打开或关闭自启动项（生产入口）。
 * @param enabled true 写入 / 重写，false 删除。
 * @param error 可选输出，失败时的中文原因。
 * @return 成功返回 true。
 */
bool applyAutoStart(bool enabled, QString* error = nullptr);
}  // namespace my_dock::win
