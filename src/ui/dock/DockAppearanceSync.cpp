/**
 * @file   DockAppearanceSync.cpp
 * @brief  外观转发记账的实现。
 */

#include "ui/dock/DockAppearanceSync.hpp"

namespace my_dock::ui
{
void DockAppearanceSync::recordPush(const DockAppearanceState& state)
{
    m_last = state;
    m_hasPush = true;
    ++m_pushCount;
}

// 预留接口：生产路径目前每次都转发（宿主可能刚重启），去重留到「用 shouldPush 做门控」那一步再接
bool DockAppearanceSync::shouldPush(const DockAppearanceState& state) const
{
    return !m_hasPush || !(m_last == state);
}

qint32 DockAppearanceSync::pushCount() const
{
    return m_pushCount;
}

const QString& DockAppearanceSync::lastSkinId() const
{
    return m_last.skinId;
}

qint32 DockAppearanceSync::lastSkinCornerRadius() const
{
    return m_last.cornerRadius;
}

qint32 DockAppearanceSync::lastSkinOpacity() const
{
    return m_last.opacity;
}
}  // namespace my_dock::ui
