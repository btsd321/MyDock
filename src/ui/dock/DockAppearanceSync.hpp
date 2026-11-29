/**
 * @file   DockAppearanceSync.hpp
 * @brief  「dock 外观 → 小部件宿主」的转发记账：最近一次推送了什么、推了几次。
 *
 * @details
 * 皮肤转发原先在 `DockWidgetHost` 里和实例缓存混在一起（`m_lastSkinId` /
 * `m_lastSkinCornerRadius` / `m_lastSkinOpacity` / `m_skinPushCount`）：一个是「外观」，
 * 一个是「宿主实例」，改外观时要在宿主的类里翻字段，测试也得先构造一个宿主缓存。
 *
 * 抽成独立记账之后：
 * - 只记录「上一轮转发了什么」，`shouldPush()` 表达「与上次不同才值得再发」；
 * - 不碰窗口、不碰协议，可在纯逻辑用例里覆盖；
 * - `DockWindow::pushSkinToHost()` 只负责取当前设置 → 记账 → 交给宿主。
 *
 * @note 转发的是**用户覆盖值**（-1 = 跟随皮肤），不是折算后的最终值：宿主手里有同一份
 *       `SkinSpec`，两边按同一口径折算才不会差半档。
 */

#pragma once

#include <QString>
#include <QtGlobal>

namespace my_dock::ui
{
/**
 * @brief 一次外观转发的内容。
 */
struct DockAppearanceState
{
    /// 「跟随皮肤」哨兵：与 `core::DockSettings` 的约定一致，改哨兵只需改这里
    static constexpr qint32 kFollowSkin = -1;

    QString skinId;                    ///< 皮肤 id
    qint32 cornerRadius{kFollowSkin};  ///< 圆角覆盖值
    qint32 opacity{kFollowSkin};       ///< 透明度覆盖值

    /// @brief 两份外观是否等价。
    bool operator==(const DockAppearanceState& other) const
    {
        return skinId == other.skinId && cornerRadius == other.cornerRadius &&
               opacity == other.opacity;
    }
};

/**
 * @brief 外观转发的记账器。
 */
class DockAppearanceSync
{
public:
    /**
     * @brief 记录一次转发。
     * @param state 这次转发的皮肤与覆盖值。
     */
    void recordPush(const DockAppearanceState& state);

    /**
     * @brief 与上一次相比是否需要再发。
     * @param state 待转发的取值。
     * @return 还没发过或与上次不同返回 true。
     */
    bool shouldPush(const DockAppearanceState& state) const;

    /// @brief 累计转发次数（含宿主未就绪时的记录）。
    qint32 pushCount() const;

    /// @brief 最近一次转发的皮肤 id（兼容旧访问器）。
    const QString& lastSkinId() const;
    /// @brief 最近一次转发的圆角覆盖值。
    qint32 lastSkinCornerRadius() const;
    /// @brief 最近一次转发的透明度覆盖值。
    qint32 lastSkinOpacity() const;

private:
    DockAppearanceState m_last;  ///< 最近一次转发
    bool m_hasPush{false};       ///< 是否已经发过至少一次
    qint32 m_pushCount{0};       ///< 累计次数
};
}  // namespace my_dock::ui
