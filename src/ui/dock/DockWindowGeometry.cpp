/**
 * @file   DockWindowGeometry.cpp
 * @brief   DockWindow 的屏幕几何：可用区、跨屏判定与几何重算。
 *
 * @note 与 `DockWindow.cpp` 同属主窗口实现，按子职责分文件；窗口状态仍由 DockWindow 持有。
 */
#include <QActionGroup>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDesktopServices>
#include <QDir>
#include <QEasingCurve>
#include <QFileDialog>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLoggingCategory>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QShowEvent>
#include <QStandardPaths>
#include <QStyleHints>
#include <QTimer>
#include <QToolTip>
#include <QWindow>
#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "core/AppInfo.hpp"
#include "core/ItemClassTraits.hpp"
#include "core/RunningMatch.hpp"
#include "dock/AutoHide.hpp"
#include "dock/MagnifyCursor.hpp"
#include "dock/MagnifyFrame.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "ui/dock/DockWindow.hpp"
#include "win/input/StartMenu.hpp"
#include "win/shell/DesktopIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/shell/Taskbar.hpp"
#include "win/system/ForegroundScreen.hpp"
#include "win/system/PowerActions.hpp"
#include "win/system/WindowBackdrop.hpp"

namespace my_dock::ui
{
QRect DockWindow::screenBounds() const
{
    const QScreen* screen = m_screen.data();
    if (screen != nullptr)
    {
        return screen->geometry();
    }
    // 记忆屏幕失效（拔屏后尚未重算）时按可见矩形所在屏兜底。
    // 这里不能退回可用区域：那会把「隐藏目标停在任务栏上沿」的问题原样放回来
    const QScreen* fallback = QGuiApplication::screenAt(m_visibleRect.center());
    if (fallback == nullptr)
    {
        fallback = QGuiApplication::primaryScreen();
    }
    return fallback != nullptr ? fallback->geometry() : m_revealArea;
}

bool DockWindow::intersectsOtherScreen(const QRect& rect) const
{
    const QScreen* own = m_screen.data();
    for (const QScreen* screen : QGuiApplication::screens())
    {
        if (screen == own)
        {
            continue;
        }
        if (screen->geometry().intersects(rect))
        {
            return true;
        }
    }
    return false;
}

qsizetype DockWindow::itemCount() const
{
    return m_model.items().size();
}

void DockWindow::updateScreenGeometry()
{
    const Qt::Edge edge = dockEdge();
    m_layout.setOrientation(dock::DockLayout::orientationFor(edge));
    // 条目集合可能刚变过（增、删、拖动排序）：分隔符占的宽度不同，先同步再算几何，
    // 否则窗口长度会按「每个条目都是整格」算多出来一截
    m_layout.setDividerIndexes(dividerIndexes());
    // 放大内核的逐条目宽度 / 分隔符标记与布局同源，必须一起重建
    rebuildMagnifyInput();

    const qsizetype count = itemCount();
    const qint32 thickness = m_layout.contentHeight();
    // 外部拖入期间多留一个槽给插入位：dock 条必须先长出这一格，占位块与让开的邻居
    // 才有地方放，否则最后一个图标会被窗口边缘裁掉
    const qint32 preferredLength = m_layout.contentWidth(count + m_drop.extraSlots());

    // 屏幕来源：优先「dock 所属屏幕」这个记忆值。
    // 不能直接用 windowHandle()->screen()——自动隐藏时窗口被移到屏幕外（可能落在相邻屏），
    // Qt 会把 screen 改判成那块屏，反向把错误屏幕固化进 m_screenArea。
    // 已显示（停在可见位置）时才用窗口屏幕刷新记忆；隐藏态沿用上次的值。
    QScreen* screen = m_screen.data();
    if (!m_visibility.isHidden() && windowHandle() != nullptr &&
        windowHandle()->screen() != nullptr)
    {
        screen = windowHandle()->screen();
    }
    if (screen == nullptr)
    {
        screen = QGuiApplication::screenAt(QCursor::pos());
    }
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr)
    {
        const QSize fallback = m_layout.contentSize(count + m_drop.extraSlots());
        m_visibleRect = QRect(QPoint(0, 0), fallback);
        m_screenArea = m_visibleRect;
        m_revealArea = m_visibleRect;
        resize(fallback);
        // 几何退化也要把放大帧算一遍：m_frameLayout 的条目数与新条目集合对齐
        updateMagnifyFrame();
        return;
    }

    m_screen = screen;
    // 任务栏换边 / 改高度 / 切自动隐藏都会改可用区域：跟着重算摆放，否则留位停在旧数据上。
    // UniqueConnection 让每次重算重复调用也不会堆连接
    connect(screen, &QScreen::availableGeometryChanged, this, &DockWindow::updateScreenGeometry,
            Qt::UniqueConnection);
    connect(screen, &QScreen::geometryChanged, this, &DockWindow::updateScreenGeometry,
            Qt::UniqueConnection);
    // 唤出条带按**物理屏**算：任务栏是否自动隐藏都不改变「贴屏幕边唤出」的语义
    m_revealArea = screen->geometry();
    // 摆放区域按任务栏常态厚度让位：任务栏自动隐藏时可用区域会退回整屏，直接用它
    // 会让 dock 压在任务栏弹出的位置上，一唤出任务栏就被 dock 遮住
    m_screenArea = screen->availableGeometry();
    if (const std::optional<win::TaskbarMetrics> taskbar =
            win::taskbarMetrics(m_revealArea, screen->devicePixelRatio());
        taskbar.has_value())
    {
        m_screenArea = dock::AutoHide::reserveTaskbar(m_screenArea, m_revealArea, edge,
                                                      taskbar->edge, taskbar->thickness);
        qCDebug(lcDock) << "taskbar on edge" << static_cast<qint32>(taskbar->edge) << "thickness"
                        << taskbar->thickness << "placement area" << m_screenArea;
    }
    else
    {
        qCDebug(lcDock) << "no taskbar metrics for screen" << screen->name() << "available"
                        << m_screenArea;
    }
    m_visibleRect = dock::DockLayout::centeredBarRect(m_screenArea, preferredLength, thickness,
                                                      kScreenMargin, edge);
    if (m_drop.extraSlots() > 0)
    {
        // 外部拖入期间按主轴**起点**对齐到「没长格子」的位置：居中会让整条向两侧各挪
        // 半格，光标下的图标在拖入开始时跳一下，插入下标也会与看到的让位错半格
        const QRect baseRect = dock::DockLayout::centeredBarRect(
            m_screenArea, m_layout.contentWidth(count), thickness, kScreenMargin, edge);
        if (dock::DockLayout::orientationFor(edge) == Qt::Horizontal)
        {
            const qint32 maxX =
                qMax(m_screenArea.left(), m_screenArea.right() - preferredLength + 1);
            m_visibleRect.moveLeft(qBound(m_screenArea.left(), baseRect.x(), maxX));
        }
        else
        {
            const qint32 maxY =
                qMax(m_screenArea.top(), m_screenArea.bottom() - preferredLength + 1);
            m_visibleRect.moveTop(qBound(m_screenArea.top(), baseRect.y(), maxY));
        }
    }

    // 隐藏状态下只更新状态，等下一次唤出再移动窗口，避免在屏幕外做无谓的位移动画
    if (!m_visibility.isHidden())
    {
        setGeometry(m_visibleRect);
    }
    if (m_workArea.isAttached())
    {
        m_workArea.apply(static_cast<quintptr>(winId()), m_visibleRect, edge);
    }

    // 条目增删、跨屏（像素比变化）都会走到这里：在绘制路径之外预热图标位图
    warmIconCache();
    // 背景位图按「皮肤 × 停靠边 × 尺寸 × DPR」缓存，逐帧变长的窗口按量化长度复用：
    // 这里先按静止矩形预热，paintEvent 命中后只做一次拉伸贴图
    warmBackgroundForFrame(m_visibleRect);
    // 几何 / 条目变了：按当前放大强度重算本帧布局，顺带把窗口恢复到静止矩形（强度为 0 时）
    updateMagnifyFrame();
}
}  // namespace my_dock::ui
