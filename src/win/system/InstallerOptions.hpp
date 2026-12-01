/**
 * @file   InstallerOptions.hpp
 * @brief  MSI 安装选项的一次性交接：读取 / 删除 `InstallerAutoStart`，并采纳进 dock 配置。
 *
 * @details
 * 安装向导的「开机自启动」复选框由 MSI 写成
 * `HKCU\Software\btsd321\my_dock\InstallerAutoStart`（REG_DWORD，勾选 1、不勾 0）。
 * 程序的真实设置在 `dock.json` 的 `settings.autoStart`，启动时 `syncAutoStart()` 按它
 * 对账 Run 值。因此启动时必须先把安装器的选择写进配置，再对账，否则对账会把安装器
 * 刚写的 Run 值删掉。值是一次性的：采纳成功后删除，之后用户在设置里改的值不再被覆盖。
 *
 * @note
 * - 键名来自 `core/AppRegistryKeys.hpp`，与 wxs 片段共用同一组字面量。
 * - 配置读失败（`DockModel::loadFailed()`）时不采纳 `Enabled` / `Disabled` 的取值，也不删除
 *   值：模型里是默认设置，`save()` 会拒绝写盘，删掉值就等于丢掉了用户在安装向导里的选择。
 *   类型无效的值（`Invalid`）不表达任何选择，任何情况下都直接删除（见 docs/packaging.md）。
 *
 * @warning 测试通过 `InstallerOptionsTarget` 指定自己的子键与值名，不碰真实键。
 */
#pragma once

#include <QString>

namespace my_dock::core
{
class DockModel;
}  // namespace my_dock::core

namespace my_dock::win
{
/**
 * @brief 安装器自启动选项的观测结果。
 */
enum class InstallerAutoStartState
{
    Absent,    ///< 没有该值（未经 MSI 安装，或已经采纳过）
    Enabled,   ///< 值为非 0：安装向导里勾选了开机自启动
    Disabled,  ///< 值为 0：安装向导里没有勾选
    Invalid,   ///< 值存在但类型不是 REG_DWORD，按无效值删除
    Error,     ///< 读取失败，原因见出参 `error`
};

/**
 * @brief 安装器选项所在的注册表位置。
 * @note 字段留空表示取默认值（`core::kAppRegistrySubKey` 与
 *       `core::kInstallerAutoStartValueName`）；单测传自己的子键与值名。
 */
struct InstallerOptionsTarget
{
    QString subKey;     ///< 注册表子键（相对 HKEY_CURRENT_USER）
    QString valueName;  ///< 值名
};

/**
 * @brief 采纳安装器自启动选项的结果。
 */
enum class InstallerAdoptResult
{
    NotPresent,         ///< 没有该值，配置不变
    Adopted,            ///< 已写进配置并落盘（一次性值已删除；删不掉时留到下次启动再清）
    DiscardedInvalid,   ///< 值类型无效，已删除，配置不变
    SkippedLoadFailed,  ///< 配置读失败，未采纳也未删除
    Failed,             ///< 读值或落盘失败，原因见出参 `error`
};

/**
 * @brief 读取安装器写入的自启动选项。
 * @param target 注册表位置；留空字段取默认值。
 * @param error 可选输出，读取失败时的中文原因。
 * @return 观测到的状态。
 */
InstallerAutoStartState readInstallerAutoStart(
    const InstallerOptionsTarget& target = InstallerOptionsTarget{}, QString* error = nullptr);

/**
 * @brief 删除安装器写入的自启动选项（幂等）。
 * @param target 注册表位置；留空字段取默认值。
 * @param error 可选输出，失败时的中文原因。
 * @return 删除成功或本来就不存在返回 true。
 */
bool clearInstallerAutoStart(const InstallerOptionsTarget& target = InstallerOptionsTarget{},
                             QString* error = nullptr);

/**
 * @brief 把安装器的自启动选择写进 dock 配置并落盘，成功后删除一次性值。
 * @param model 已经 `load()` 过的 dock 配置模型。
 * @param target 注册表位置；留空字段取默认值。
 * @param error 可选输出，`Failed` 时的中文原因。
 * @return 采纳结果，见 `InstallerAdoptResult`。
 * @note 必须在 `syncAutoStart()` 之前调用。落盘失败时保留注册表值，下次启动重试；
 *       此时模型内存里的设置已经更新，随后的对账仍按安装器的选择写 Run 值。
 *       落盘成功后删除一次性值失败仍返回 `Adopted`（选择已经生效），只记一条 warning，
 *       残留值会在下次启动按同样的选择再采纳一次。
 */
InstallerAdoptResult adoptInstallerAutoStart(
    core::DockModel& model, const InstallerOptionsTarget& target = InstallerOptionsTarget{},
    QString* error = nullptr);
}  // namespace my_dock::win
