/**
 * @file   DockHoverPreview.cpp
 * @brief  悬停状态机的实现：悬停放大入口、保活区判定、预览条显隐与提示文本。
 *
 * @details
 * 预览条是独立顶层窗口，锚点与保活带都用屏幕坐标；保活带几何来自纯函数
 * `dock::previewKeepAliveZone`，本文件只负责在正确的时机启停存续轮询与提示定时器。
 *
 * @note 定时器的间隔、单次标志与超时槽都由窗口侧配置：本类只 start() / stop()，
 *       不修改它们的属性，避免两处各配一份而出现半档差异。
 */
#include <QCursor>
#include <QFontMetrics>
#include <QLoggingCategory>
#include <QTimer>
#include <QToolTip>
#include <QWidget>
#include <utility>

#include "dock/DockLayout.hpp"
#include "ui/dock/DockHoverPreview.hpp"
#include "ui/dock/ThumbnailView.hpp"
#include "win/input/RunningApps.hpp"

Q_DECLARE_LOGGING_CATEGORY(lcDock)

namespace my_dock::ui
{
DockHoverPreview::DockHoverPreview(ThumbnailView& thumbnail, QTimer& tipTimer, QTimer& previewTimer)
    : m_thumbnail(thumbnail), m_tipTimer(tipTimer), m_previewTimer(previewTimer)
{
}

void DockHoverPreview::setCallbacks(Callbacks callbacks)
{
    m_callbacks = std::move(callbacks);
}

/**
 * @brief 切换悬停下标并同步指针形状、预览条与提示定时器。
 *
 * 三条路径与窗口的鼠标事件一一对应：进到条目上、离开所有图标（但可能停在保活带里）、
 * 以及从条目换到另一个条目。提示框与预览条都只在「停下」之后才真正显示。
 */
void DockHoverPreview::updateHover(qsizetype index)
{
    const Context context = m_callbacks.context();
    if (index == context.hoverIndex)
    {
        return;
    }

    m_callbacks.setHoverIndex(index);
    if (index >= 0 && index < context.itemCount)
    {
        m_callbacks.setPointingCursor(true);
        // 提示框延迟到「停稳」再显示：扫过图标期间不建窗口
        m_tipTimer.stop();
        QToolTip::hideText();
        m_tipTimer.start();

        // 窗口预览：悬停在运行中的 App 条目上时弹出 DWM 缩略图（设置里可关）
        if (m_callbacks.wantsPreview(index))
        {
            const QList<QPair<quintptr, QString>> handles = m_callbacks.previewWindows(index);
            // 预览条是独立顶层窗口，锚点必须是屏幕坐标；它同时也是保活带的起点，
            // 用户穿过图标与预览条之间的间隙时靠它算出「还该不该保留预览」。
            // 锚点取**变换后**的图标矩形：预览条要跟着放大后的图标走，否则悬停放大时
            // 预览条会明显偏到邻居那一侧
            const QRect anchor = m_callbacks.previewAnchorGlobal(index);
            m_thumbnail.show(handles, anchor, context.dockEdge);
            if (m_thumbnail.isVisible())
            {
                m_previewAnchor = anchor;
                // 预览显示期间持续轮询：鼠标移到预览条上时 dock 会收到 leaveEvent，
                // 只有「既不在 dock 也不在保活带 / 预览条上」才收起
                m_previewTimer.start();
            }
            else
            {
                // 没有 DWM 组合 / 没有可用窗口时 show() 会自行隐藏：不记锚点，
                // 也不要空转存续轮询（否则每 120ms 醒一次、永远等不到可见的预览）
                m_previewAnchor = QRect();
            }
        }
        else
        {
            // 光标已经停在某个条目上：完全按该条目处理，**不看**保活带。
            // 保活带只用于「光标已离开所有条目、正穿间隙」的情形；在这里看它，
            // 图标间距调小时保活带会伸进相邻图标格，让旧预览粘在相邻图标上不放
            hidePreview();
        }
    }
    else
    {
        m_tipTimer.stop();
        QToolTip::hideText();
        m_callbacks.setPointingCursor(false);
        // 光标已离开图标，但可能正穿在图标与预览条之间的间隙里：保活带内保留预览与
        // 存续轮询，否则一离开图标预览就消失，用户根本走不到预览条、点不到缩略图
        if (cursorOverPreview())
        {
            return;
        }
        hidePreview();
    }
    m_callbacks.repaint();
}

QRect DockHoverPreview::previewKeepAliveZone() const
{
    if (!m_thumbnail.isVisible() || m_previewAnchor.isEmpty())
    {
        return {};
    }
    // 预览条是独立顶层窗口：两侧矩形都必须是屏幕坐标，不能用 dock 的客户区坐标
    return dock::previewKeepAliveZone(m_previewAnchor, m_thumbnail.frameGeometry());
}

bool DockHoverPreview::cursorOverPreview() const
{
    if (!m_thumbnail.isVisible())
    {
        return false;
    }
    const QPoint cursor = QCursor::pos();
    // 光标直接落在预览条上：整条预览条（含远端槽位）都算保活，否则用户点到远端缩略图之前
    // 预览就被轮询收掉了
    if (m_thumbnail.frameGeometry().contains(cursor))
    {
        return true;
    }
    // 光标在图标与预览条之间的间隙里：由保活带覆盖（只覆盖间隙方向的通道，不铺满整排）
    return previewKeepAliveZone().contains(cursor);
}

void DockHoverPreview::hidePreview()
{
    m_previewTimer.stop();
    m_thumbnail.hide();
    // 锚点跟着预览一起失效：保活带不能指向上一次弹过预览的图标
    m_previewAnchor = QRect();
}

void DockHoverPreview::activatePreviewWindow(quintptr handle)
{
    QString error;
    if (!win::activateWindow(handle, &error))
    {
        // 激活失败不是致命错误：窗口可能已经关掉，或系统前台锁定拒绝了置前
        qCWarning(lcDock) << "activate preview window failed:" << error;
    }
    // 无论成败都收起预览：点过了就不该继续挡在桌面上
    hidePreview();
    // 清掉悬停残留：预览是鼠标交互层，点完指针形状、放大与提示都要回到「无悬停」
    updateHover(-1);
    m_callbacks.clearHoverResidue();
    m_callbacks.repaint();
    // 光标此刻在预览条上而不在 dock 上，离开时排的隐藏已被取消，这里补排一次，
    // 否则自动隐藏开着时 dock 会一直挂在桌面上
    if (!m_callbacks.context().underMouse)
    {
        m_callbacks.scheduleHide();
    }
}

void DockHoverPreview::pollPreviewHover()
{
    if (!m_thumbnail.isVisible())
    {
        m_previewTimer.stop();
        return;
    }
    // 停在 dock 上、保活带里或预览条上都不收起：这样用户可以从图标穿过间隙、
    // 移到预览条里挑一个窗口点开
    if (m_callbacks.context().underMouse || cursorOverPreview())
    {
        return;
    }
    hidePreview();
    // 光标从图标进入保活带时 leaveEvent() 走了 cancelHide()，用户最后没点缩略图、
    // 直接离开到桌面的话没人再排隐藏，自动隐藏的 dock 会一直钉在桌面上直到光标
    // 再进出一次。走到这里光标必不在 dock 上（underMouse 已为 false），补排一次
    m_callbacks.scheduleHide();
}

void DockHoverPreview::showHoverTip()
{
    const Context context = m_callbacks.context();
    if (context.hoverIndex < 0 || context.hoverIndex >= context.itemCount || context.dragging ||
        context.externalDragActive || context.contextMenuOpen || context.namesHidden)
    {
        return;
    }

    // 锚点取**变换后**的矩形：放大后图标中心外移，用静止矩形会让提示框挂在邻居头上。
    // 交叉轴仍按整条厚度计算（预览 / 提示都摆在条外，不能压住放大后的图标顶部）
    const QString name = m_callbacks.itemName(context.hoverIndex);
    // 右边停靠时按文字宽度估算提示框大小，由 DockLayout 把锚点整体左移：
    // 提示框只能从锚点向右下展开，贴着屏幕右边缘会被夹回并盖住图标与光标
    const qint32 tipWidth =
        (context.dockEdge == Qt::RightEdge)
            ? QFontMetrics(QToolTip::font()).horizontalAdvance(name) + kTipPaddingEstimate
            : 0;
    QToolTip::showText(m_callbacks.tipAnchor(context.hoverIndex, tipWidth), name,
                       m_callbacks.hostWindow());
}
}  // namespace my_dock::ui
