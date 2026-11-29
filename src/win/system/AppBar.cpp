/**
 * @file   AppBar.cpp
 * @brief  Windows AppBar 的 SHAppBarMessage 调用实现；支持四边停靠。
 *
 * @details
 * 注册流程：ABM_NEW → ABM_QUERYPOS → ABM_SETPOS；注销只用 ABM_REMOVE。
 * reserve() 按 Qt::Edge 推导 uEdge，并按停靠边修正矩形的贴边方式。
 *
 * @note 所有结构体在使用前都必须填 cbSize，否则 SHAppBarMessage 直接失败。
 *
 * @warning detach() 必须与 attach() 成对出现，窗口销毁前调用，否则工作区会一直被占用。
 */
#include <QPoint>

#include "win/system/AppBar.hpp"

namespace my_dock::win
{
namespace
{
/// AppBar 回调消息号；调用方在 nativeEvent 里收到时按 lParam 中的 ABN_* 分发。
constexpr UINT kCallbackMessage = WM_APP + 1;

/// Qt::Edge → Windows ABE_* 常量
UINT edgeToAbe(Qt::Edge edge)
{
    switch (edge)
    {
        case Qt::TopEdge:
            return ABE_TOP;
        case Qt::LeftEdge:
            return ABE_LEFT;
        case Qt::RightEdge:
            return ABE_RIGHT;
        case Qt::BottomEdge:
        default:
            return ABE_BOTTOM;
    }
}
}  // namespace

AppBar::~AppBar()
{
    detach();
}

bool AppBar::attach(HWND hwnd)
{
    if (m_attached || hwnd == nullptr)
    {
        return false;
    }

    APPBARDATA data{};
    data.cbSize = sizeof(APPBARDATA);
    data.hWnd = hwnd;
    data.uCallbackMessage = kCallbackMessage;

    if (SHAppBarMessage(ABM_NEW, &data) == 0)
    {
        return false;
    }

    m_hwnd = hwnd;
    m_callbackMessage = kCallbackMessage;
    m_attached = true;
    return true;
}

void AppBar::detach()
{
    if (!m_attached)
    {
        return;
    }

    APPBARDATA data{};
    data.cbSize = sizeof(APPBARDATA);
    data.hWnd = m_hwnd;
    SHAppBarMessage(ABM_REMOVE, &data);

    m_hwnd = nullptr;
    m_callbackMessage = 0;
    m_attached = false;
}

bool AppBar::isAttached() const
{
    return m_attached;
}

UINT AppBar::callbackMessage() const
{
    return m_callbackMessage;
}

bool AppBar::reserve(const QRect& rect, Qt::Edge edge, QRect* applied)
{
    if (!m_attached || rect.isEmpty())
    {
        return false;
    }

    APPBARDATA data{};
    data.cbSize = sizeof(APPBARDATA);
    data.hWnd = m_hwnd;
    data.uEdge = edgeToAbe(edge);
    // RECT 的 right/bottom 在 AppBar 语义里是开区间，QRect 是闭区间，这里做一次显式换算
    data.rc.left = rect.left();
    data.rc.top = rect.top();
    data.rc.right = rect.right() + 1;
    data.rc.bottom = rect.bottom() + 1;

    SHAppBarMessage(ABM_QUERYPOS, &data);

    // ABM_QUERYPOS 把矩形收缩到可用区域，之后按停靠边重新贴边，保持尺寸不变
    switch (edge)
    {
        case Qt::BottomEdge:
            data.rc.top = data.rc.bottom - rect.height();
            break;
        case Qt::TopEdge:
            data.rc.bottom = data.rc.top + rect.height();
            break;
        case Qt::LeftEdge:
            data.rc.right = data.rc.left + rect.width();
            break;
        case Qt::RightEdge:
            data.rc.left = data.rc.right - rect.width();
            break;
    }

    if (SHAppBarMessage(ABM_SETPOS, &data) == 0)
    {
        return false;
    }

    if (applied != nullptr)
    {
        *applied =
            QRect(QPoint(data.rc.left, data.rc.top), QPoint(data.rc.right - 1, data.rc.bottom - 1));
    }
    return true;
}
}  // namespace my_dock::win
