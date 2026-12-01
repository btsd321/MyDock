/**
 * @file   DesktopIconsGuard.hpp
 * @brief  「桌面图标由 dock 隐藏」标记的读写，以及按标记恢复桌面图标的决策逻辑。
 *
 * @details
 * 资源管理器会持久保存 `FWF_NOICONS`（重启资源管理器、重新登录后仍是隐藏），
 * 因此 dock 用 Alt+I 隐藏桌面图标后，退出或崩溃都会把空桌面留给用户。本模块用一个
 * 注册表标记记住「是 dock 藏的」，并只恢复这种情况：
 * - 标记位置：`HKCU\<core::kAppRegistrySubKey>` 下的
 *   `core::kDesktopIconsHiddenByDockValueName`（REG_DWORD，固定写 1），语义与
 *   `core/AppRegistryKeys.hpp` 的契约表一致，卸载自定义动作按同一标记恢复；
 * - 隐藏确实改变了桌面状态才写标记，经 dock 显示成功后删标记
 *   （`DesktopIconsGuard::setVisible()`）；图标本来就是隐藏的（用户自己藏的）时
 *   dock 没有改动任何东西，不写标记；
 * - 恢复（`DesktopIconsGuard::restoreIfHiddenByDock()`）：没有标记什么都不做；
 *   有标记且图标已经可见（用户自己从右键菜单显示过）只删标记；有标记且仍隐藏则显示，
 *   成功后删标记，失败保留标记等下一个时机再试。
 *
 * 桌面与注册表操作都经 `DesktopIconsOps` 注入：生产用 `systemDesktopIconsOps()`，
 * 用例换成假实现，决策逻辑可以在不碰真实桌面的情况下测试。
 *
 * @note
 * - 恢复是幂等的：成功一次后标记已删除，后续时机读到「无标记」直接返回，
 *   不会重复切换桌面。
 * - 标记读取区分「不存在」（`false`）与「读失败 / 类型不对」（`std::nullopt`）：
 *   读失败时不恢复，避免把用户自己隐藏的图标当成 dock 藏的翻出来。
 * - 只读写这一个值，不删除 `kAppRegistrySubKey` 子键本身：同一子键下还有安装器写入的值。
 *
 * @warning 生产入口操作的是用户真实桌面与真实注册表值；用例必须通过
 *          `DesktopIconsMarkerTarget` 指定测试子键，并用假的桌面操作替换显隐切换。
 */
#pragma once

#include <QString>
#include <functional>
#include <optional>

namespace my_dock::win
{
/**
 * @brief 标记所在的注册表位置（相对 `HKEY_CURRENT_USER`）。
 * @note 两个字段留空都表示取契约默认值；用例传自己的子键与值名，避免改动真实标记。
 */
struct DesktopIconsMarkerTarget
{
    QString subKey;     ///< 注册表子键；空串取 `core::kAppRegistrySubKey`
    QString valueName;  ///< 值名；空串取 `core::kDesktopIconsHiddenByDockValueName`
};

/**
 * @brief 标记的默认子键（契约值）。
 * @return `Software\btsd321\my_dock`。
 */
QString desktopIconsMarkerSubKey();

/**
 * @brief 标记的默认值名（契约值）。
 * @return `DesktopIconsHiddenByDock`。
 */
QString desktopIconsMarkerValueName();

/**
 * @brief 查询标记是否存在。
 * @param target 注册表位置；留空字段取契约默认值。
 * @param error 可选错误输出，读取失败时写入中文原因。
 * @return 值为非 0 时 `true`（契约写入的是 1）；子键或值不存在、以及值为 0 时为 `false`；
 *         读取失败或值类型不是 REG_DWORD 为 `std::nullopt`。
 */
std::optional<bool> queryDesktopIconsMarker(
    const DesktopIconsMarkerTarget& target = DesktopIconsMarkerTarget{}, QString* error = nullptr);

/**
 * @brief 写入或删除标记（幂等）。
 * @param set true 写入 REG_DWORD 1（子键不存在时创建），false 删除该值。
 * @param target 注册表位置；留空字段取契约默认值。
 * @param error 可选错误输出，失败时写入中文原因。
 * @return 成功返回 true；删除时子键或值本来就不存在也算成功。
 */
bool writeDesktopIconsMarker(bool set,
                             const DesktopIconsMarkerTarget& target = DesktopIconsMarkerTarget{},
                             QString* error = nullptr);

/**
 * @brief 恢复决策用到的四个外部操作，可整体替换为假实现。
 * @note 签名与错误约定分别对齐 `DesktopIcons::isVisible()` / `DesktopIcons::setVisible()`
 *       与本文件的 `queryDesktopIconsMarker()` / `writeDesktopIconsMarker()`。
 */
struct DesktopIconsOps
{
    /// 查询桌面图标是否可见；`nullopt` 表示查询失败
    std::function<std::optional<bool>(QString*)> isVisible;
    /// 显示（true）或隐藏（false）桌面图标；成功返回 true
    std::function<bool(bool, QString*)> setVisible;
    /// 查询标记是否存在；`nullopt` 表示读取失败
    std::function<std::optional<bool>(QString*)> queryMarker;
    /// 写入（true）或删除（false）标记；成功返回 true
    std::function<bool(bool, QString*)> writeMarker;
};

/**
 * @brief 生产用的操作集：真实桌面（`DesktopIcons`）+ 注册表标记。
 * @param target 标记位置；留空字段取契约默认值。
 * @return 四个操作都已填好的 `DesktopIconsOps`。
 */
DesktopIconsOps systemDesktopIconsOps(
    const DesktopIconsMarkerTarget& target = DesktopIconsMarkerTarget{});

/**
 * @brief 经 dock 切换桌面图标的结果。
 */
enum class DesktopIconsSetResult
{
    Applied,              ///< 切换成功；隐藏是空操作时不动标记，其余情况标记已同步
    AppliedMarkerFailed,  ///< 切换成功，但标记没写进 / 没删掉，原因见 error
    Failed,               ///< 切换失败，桌面与标记都没变
};

/**
 * @brief 按标记恢复桌面图标的结果。
 */
enum class DesktopIconsRestore
{
    NotNeeded,       ///< 没有标记：不是 dock 藏的（或已经恢复过），什么都没做
    Restored,        ///< 有标记且图标隐藏：已显示并删除标记
    AlreadyVisible,  ///< 有标记但图标已可见：只删除了标记
    Failed,          ///< 读标记、读桌面、显示或删标记失败，原因见 error
};

/**
 * @brief 记录「dock 隐藏了桌面图标」并在需要时恢复。
 * @note 无内部状态，事实全在标记里：可以在任意时机、任意次数调用恢复。
 *       所有方法只在 GUI 线程调用（桌面操作走 STA COM）。
 */
class DesktopIconsGuard final
{
public:
    /**
     * @brief 构造守卫。
     * @param ops 外部操作集；默认是真实桌面 + 契约位置的注册表标记。
     */
    explicit DesktopIconsGuard(DesktopIconsOps ops = systemDesktopIconsOps());

    /**
     * @brief 查询桌面图标当前是否可见（转发给注入的操作）。
     * @param error 可选错误输出。
     * @return 可见 `true`、隐藏 `false`、查询失败 `std::nullopt`。
     */
    std::optional<bool> isVisible(QString* error = nullptr) const;

    /**
     * @brief 切换桌面图标并同步标记：隐藏真正改变了状态后写标记，显示成功后删标记。
     * @param visible true 显示，false 隐藏。
     * @param error 可选错误输出：`Failed` 时是切换失败原因，
     *              `AppliedMarkerFailed` 时是标记读写失败原因。
     * @return 切换与标记同步的结果。
     * @note 切换失败时不动标记：标记只反映 dock 实际完成的隐藏。隐藏时先读一次当前状态，
     *       图标本来已隐藏就不写标记（切换是空操作，标记会误导退出时的恢复）。
     */
    DesktopIconsSetResult setVisible(bool visible, QString* error = nullptr);

    /**
     * @brief 有标记时恢复桌面图标（退出、注销、启动时调用）。
     * @param error 可选错误输出，`Failed` 时写入原因。
     * @return 恢复结果；失败时标记保留，下一个时机可以重试。
     * @note 幂等：成功后标记已删除，再次调用返回 `NotNeeded`，不会再切换桌面。
     */
    DesktopIconsRestore restoreIfHiddenByDock(QString* error = nullptr);

private:
    /**
     * @brief 检查注入的四个操作是否都已提供。
     * @param error 可选错误输出，缺操作时写入原因。
     * @return 都提供了返回 true。
     */
    bool opsComplete(QString* error) const;

    DesktopIconsOps m_ops;  ///< 桌面显隐与标记读写的外部操作
};
}  // namespace my_dock::win
