/**
 * @file   DesktopIcons.hpp
 * @brief  显示/隐藏桌面图标：等价于资源管理器右键「查看 → 显示桌面图标」。
 *
 * @details
 * 契约见 [docs/widget-host.md] §9：状态由资源管理器自己保存，本模块只负责读写这个状态，
 * 不记录是谁改的。「由 dock 隐藏」的标记与退出 / 启动时的恢复在 `DesktopIconsGuard.hpp`，
 * dock 的切换入口应经过它，而不是直接调用本类的 `setVisible()`。
 *
 * 实现走桌面视图的 `IFolderView2`：`FWF_NOICONS` 就是资源管理器那个菜单项对应的标志位。
 * 读状态用 `GetCurrentFolderFlags()`（只读），写状态用 `SetCurrentFolderFlags()`，
 * 因此「当前是不是可见」与「切换成可见」用的是同一份事实来源，不会出现
 * 「改完图标还在但菜单勾选变了」这种不一致。
 *
 * @note
 * - 纯静态工具类，无状态；所有方法都可以在 GUI 线程直接调用，单次耗时在毫秒级。
 * - 「隐藏」与「查询失败」必须能区分开：调用方（Alt+I 槽）拿到 `std::nullopt` 时只能提示
 *   用户「读不到桌面状态」，不能当成「图标现在是显示的」再去盲目翻转。
 * - 找不到桌面视图（资源管理器未运行、COM 不可用）时返回 `std::nullopt` / false，
 *   并通过 error 给出**逐步**中文原因（哪一步失败 + HRESULT），不崩溃也不重试。
 *
 * @warning 这里操作的是**用户真实桌面**：调用会立刻改变桌面外观。除手工验证外，
 *          自动化用例只做「设为当前值」这类无副作用调用。
 */
#pragma once

#include <QString>
#include <optional>

namespace my_dock::win
{
/**
 * @brief 桌面图标显隐开关。
 */
class DesktopIcons final
{
public:
    /**
     * @brief 查询桌面图标当前是否可见。
     * @param error 可选错误输出，查询失败时写入中文原因（含失败步骤与 HRESULT）。
     * @return 可见为 `true`、已隐藏为 `false`、**查询失败为 `std::nullopt`**。
     * @note 只读：不改变桌面外观，可以在任意时刻调用。
     * @warning 不要用 `value_or(true)` 之类的默认值抹掉失败语义，调用方必须显式处理 `nullopt`。
     */
    static std::optional<bool> isVisible(QString* error = nullptr);

    /**
     * @brief 显示或隐藏桌面图标。
     * @param visible true 显示，false 隐藏。
     * @param error 可选错误输出，失败时写入中文原因（含失败步骤与 HRESULT）。
     * @return 切换成功返回 true。
     * @note 已经是目标状态时直接返回 true，不重复调用 `SetCurrentFolderFlags()`（不刷新桌面）。
     */
    static bool setVisible(bool visible, QString* error = nullptr);

private:
    /// 纯静态工具类，禁止实例化。
    DesktopIcons() = delete;
};
}  // namespace my_dock::win
