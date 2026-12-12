/**
 * @file   DockWindowEvents.cpp
 * @brief   DockWindow 的事件处理：键鼠、进入离开、显示关闭与原生消息。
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
#include "ui/dock/DockWindow_p.hpp"
#include "win/input/StartMenu.hpp"
#include "win/shell/DesktopIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/shell/Taskbar.hpp"
#include "win/system/ForegroundScreen.hpp"
#include "win/system/PowerActions.hpp"
#include "win/system/WindowBackdrop.hpp"

namespace my_dock::ui
{
void DockWindow::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape)
    {
        qCInfo(lcDock) << "escape pressed, closing dock window";
        close();
        return;
    }
    QWidget::keyPressEvent(event);
}

void DockWindow::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        // 命中用**变换后**的矩形：放大后视觉中心与尺寸都变了，静止矩形会把点击判给邻居
        const qsizetype index =
            dock::hitIndexAt(d->m_layout, d->m_frameLayout, d->m_frameLeadingShift,
                             event->position().toPoint(), itemCount(), isDragGeometry());
        // 分隔符也允许按住拖动：它同样参与排序，不能成为拖不动的死块
        if (index >= 0 && index < itemCount())
        {
            d->m_pressIndex = index;
            d->m_pressPosition = event->position().toPoint();
            d->m_dragging = false;
            // 抓取鼠标：拖到窗口外松手时仍能收到 release，避免状态卡死
            grabMouse();
            d->m_mouseGrabbed = true;
        }
    }
    QWidget::mousePressEvent(event);
}

void DockWindow::mouseMoveEvent(QMouseEvent* event)
{
    const qsizetype count = itemCount();
    cancelHide();
    const QPoint localPosition = event->position().toPoint();
    // 放大与拖拽落点都按主轴计算：水平 dock 取 x，竖直 dock 取 y
    d->m_cursorMain = d->m_layout.mainAxis(localPosition);
    // 放大用指针的**屏幕坐标**：窗口悬停变长后局部坐标会整体漂移，用它反推峰值会偏一个
    // leading，并与绘制 / 命中的坐标系不一致（见 magnifyCursorValue）
    d->m_lastPointerGlobal = mapToGlobal(localPosition);
    d->m_magnifyPointerValid = true;
    updateHover(dock::hitIndexAt(d->m_layout, d->m_frameLayout, d->m_frameLeadingShift,
                                 localPosition, itemCount(), isDragGeometry()));
    if (!magnifyBlocked())
    {
        // 逐帧跟随光标：弹簧平滑后的位置喂给放大内核，相邻图标的倍率因此连续变化。
        // 顺便把强度拉满：拖拽 / 滑入结束后的第一次移动就能把放大状态自愈回来
        updateMagnifyCursor();
        d->m_magnify.setAmount(1.0);
    }

    if ((event->buttons() & Qt::LeftButton) && d->m_pressIndex >= 0)
    {
        const QPoint current = event->position().toPoint();
        if (!d->m_dragging && (current - d->m_pressPosition).manhattanLength() >=
                                  QGuiApplication::styleHints()->startDragDistance())
        {
            d->m_dragging = true;
            d->m_dragTarget = d->m_pressIndex;
            d->m_dragCursorMain = d->m_cursorMain;
            // 拖拽期间不放大：让位平移与放大位移叠加会让被拖图标与邻居一起错位
            freezeMagnify();
            beginDragShift();
        }
        if (d->m_dragging)
        {
            // 拖动期间只记落点、不改数据顺序：绘制层按落点把邻居缓动到新格子，
            // 松手时（mouseReleaseEvent）才真正 moveItem + 落盘
            const qsizetype target = d->m_layout.nearestIndex(d->m_cursorMain, count);
            if (target >= 0 && target != d->m_dragTarget)
            {
                d->m_dragTarget = target;
                refreshDragOffsetTargets();
            }
            d->m_dragCursorMain = d->m_cursorMain;
        }
    }

    // 光标在同一图标内移动也会改变放大倍率，必须每帧重绘（按绘制帧率合并）
    requestFrameRepaint();
    QWidget::mouseMoveEvent(event);
}

void DockWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mouseReleaseEvent(event);
        return;
    }

    const bool wasDragging = d->m_dragging;
    const qsizetype dragFrom = d->m_pressIndex;
    const qsizetype dragTarget = d->m_dragTarget;

    if (wasDragging)
    {
        // 拖拽结束才提交顺序：先按当前画面做 FLIP，再收敛到新版面，避免松手瞬移
        commitDragReorder(dragFrom, dragTarget);
        saveItems();
        return;
    }

    endPress();

    const qsizetype count = itemCount();
    const qsizetype index =
        dock::hitIndexAt(d->m_layout, d->m_frameLayout, d->m_frameLeadingShift,
                         event->position().toPoint(), itemCount(), isDragGeometry());
    if (index >= 0 && index < count)
    {
        const core::DockItem& item = d->m_model.items().at(index);
        if (core::traitsOf(item.itemClass).launchable)
        {
            launchItem(item, index);
        }
    }
}

void DockWindow::leaveEvent(QEvent* event)
{
    // 未进入拖拽就离开窗口：取消按下状态，否则会一直阻止自动隐藏
    if (!d->m_dragging)
    {
        endPress();
    }

    d->m_cursorMain = -1;
    d->m_tipTimer.stop();
    // 离开即把放大强度收到 0：弹簧负责过渡，窗口随之缩回静止矩形。
    // 放大用的**指针位置保留**：清掉它会让内核立刻回全 1 / 零增长，
    // 而 amount 弹簧还在衰减，收缩就变成一帧瞬跳
    d->m_magnify.setAmount(0.0);
    updateHover(-1);
    // 不在这里直接 hide：光标可能是移向预览条，交给轮询判断「是否离开 dock 与保活带」
    update();
    // 光标正移向预览条（含图标与预览条之间那 6px 间隙）时不能排隐藏：
    // 预览是独立顶层窗口，没有 enterEvent 能取消，dock 会在 kHideDelayMs 后滑走并带走预览，
    // 用户就走不到预览条、更点不到缩略图了
    if (cursorOverPreview())
    {
        cancelHide();
        return;
    }
    // 贴边唤出的 dock：光标只是离开了窗口矩形、但仍贴在唤出条带里（dock 停在任务栏上方时
    // 很常见）属于「还在要 dock」，此时不排隐藏，由贴边轮询在光标真正离开保持区后安排收起。
    // 热键 / 菜单唤出的 dock 仍按离开即排隐藏处理，否则它会一直钉在桌面上
    if (d->m_edgeRevealed && dock::AutoHide::isInKeepAliveZone(QCursor::pos(), d->m_visibleRect,
                                                               d->m_revealArea, dockEdge()))
    {
        cancelHide();
        return;
    }
    // 文件夹子菜单打开时不调 scheduleHide（指针移入子菜单会触发 leaveEvent）
    if (d->m_folderMenu == nullptr)
    {
        scheduleHide();
    }
    QWidget::leaveEvent(event);
}

void DockWindow::enterEvent(QEnterEvent* event)
{
    cancelHide();
    // 自动唤出由贴边轮询负责：滑动动画会让窗口从光标下方扫过去、产生一次 enterEvent，
    // 在这里唤出会把「贴边不动」变成反复上滑。显式唤出走 showDock()（热键 / 菜单 / 二次启动）
    // 进入即把强度拉满（弹簧负责过渡）：放大半径由高斯曲线决定，远处图标保持原样。
    // 位置用**事件坐标**换算屏幕坐标（合成事件、DPI 变化、窗口在光标下移动时都比
    // QCursor::pos() 准），并直接吸附：否则弹簧会从条起点扫过来，像放大峰一路跑到光标下
    if (!magnifyBlocked())
    {
        const QPoint local = event->position().toPoint();
        d->m_lastPointerGlobal = mapToGlobal(local);
        d->m_magnifyPointerValid = true;
        d->m_cursorMain = d->m_layout.mainAxis(local);
        const qreal cursor = dock::magnifyCursorValue(d->m_layout, itemCount(), d->m_visibleRect,
                                                      d->m_lastPointerGlobal);
        if (cursor >= 0.0)
        {
            d->m_magnify.snapTo(cursor, d->m_magnify.amount());
        }
        d->m_magnify.setAmount(1.0);
    }
    QWidget::enterEvent(event);
}

void DockWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    // 首次显示才拉起宿主并注册全局热键：构造期不占用系统级资源。
    // 放在这里而不是构造末尾，是因为宿主窗口的定位依赖屏幕信息，而窗口附着到屏幕
    // 要等到第一次显示（devicePixelRatioF / screen 才确定）
    startHostAndHotkeys();

    // 预热启动台：建原生窗口、算版面、重建索引与图标缓存、绑定 DComp 背景层。
    // 延后一点做，先保证 dock 自己先画出来；之后每次打开都不必再付这些初始化成本。
    // 是否排过是每个 DockWindow 实例的一次性状态，不能放函数内 static：测试里每个用例
    // 新建实例，进程级标记会让后续实例静默跳过预热
    if (!d->m_launchPadPrewarmScheduled)
    {
        d->m_launchPadPrewarmScheduled = true;
        QTimer::singleShot(1200, this,
                           [this]()
                           {
                               // 用户在延时内已经按 Alt+Q 打开了启动台：预热会直接落到可见窗口上，
                               // 跳过这一次（打开路径已经付过初始化成本）
                               if (d->m_launchPad.isActive())
                               {
                                   return;
                               }
                               d->m_launchPad.prewarm();
                           });
    }

    if (windowHandle() != nullptr)
    {
        connect(windowHandle(), &QWindow::screenChanged, this, &DockWindow::updateScreenGeometry,
                Qt::UniqueConnection);
        // 窗口附着到屏幕后 devicePixelRatioF 返回正确值；构造时预热用的是主屏 DPR，
        // 多屏混合 DPI 下首次显示时在此补齐正确 DPR 对应的档位
        warmIconCache();
    }

    // 首次显示时 devicePixelRatioF() 才确定：按真实 DPR 预热背景位图，
    // 否则第一帧会在 paintEvent 里合成。亚克力同样要等窗口可见后才能设置，
    // 因此放在这里而不是 showEvent 末尾（后面的 AppBar 分支可能提前 return）
    d->m_skinPainter.prewarmBackground(rect(), dockEdge(), devicePixelRatioF());
    applyBackdrop();

    // 自动隐藏模式不占用工作区，否则隐藏后仍会留下一条无法使用的空白
    refreshWorkAreaReservation();
}

void DockWindow::closeEvent(QCloseEvent* event)
{
    d->m_workArea.release();

    // 契约 §10.4 的卸载顺序：先放开全局热键（系统级资源，进程退出前就该还回去），
    // 再让宿主正常退出（发 host.shutdown，异步；2 秒内没退出由监督者 kill），
    // 然后落盘 dock.json，最后结束事件循环。
    // shutdownHost() 立即返回、不阻塞 GUI：它的等待由监督者内部的定时器完成，
    // 宿主若真卡住，析构里的有界 waitForFinished() 会兜底结束进程，不会留下孤儿
    d->m_hotkeys->unregisterAll();
    d->m_widgetHost.supervisor().shutdownHost();
    // 壁纸辅助进程同理（只在启动台用过动态背景时才存在；没启动过为空操作）
    d->m_launchPad.shutdownWallpaperHost();
    saveItems();

    // 正常退出时把 dock 藏起来的桌面图标还回去；资源管理器会持久记住隐藏状态，
    // 不在这里恢复的话桌面会一直是空的。失败时标记保留，下次启动再试
    restoreHiddenDesktopIcons(u"close");

    QWidget::closeEvent(event);
    // dock 是 Qt::Tool 窗口，Qt 的「最后一个窗口关闭即退出」不统计 Tool 窗口：
    // 只 close() 会让窗口隐藏而进程常驻，单实例保护随后会把新启动转给这个隐藏进程。
    // 因此关闭（右键「退出」、Esc 或外部 WM_CLOSE）时显式结束事件循环；
    // QWidget::closeEvent 总是接受事件，这里不存在拒绝关闭的分支。
    QCoreApplication::quit();
}

bool DockWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
    Q_UNUSED(eventType)
    Q_UNUSED(result)
    const auto* msg = static_cast<const MSG*>(message);

    // 注销 / 关机：本程序的 Qt 未启用会话管理（QT_NO_SESSIONMANAGER），commitDataRequest 不可用，
    // 只能在这里接会话结束消息。QUERYENDSESSION 时资源管理器一定还活着，先恢复；
    // 会话若被其他程序否决，桌面图标只是提前显示，代价可以接受。
    // ENDSESSION（wParam 非 0 才是真的结束）再补一次，恢复是幂等的，重复触发不会再切换桌面。
    // 不拦截消息：返回值仍交给 Qt 与系统处理
    if (msg->message == WM_QUERYENDSESSION)
    {
        restoreHiddenDesktopIcons(u"queryEndSession");
    }
    else if (msg->message == WM_ENDSESSION && msg->wParam != 0)
    {
        restoreHiddenDesktopIcons(u"endSession");
    }

    if (d->m_workArea.isAttached() && d->m_workArea.callbackMessage() != 0)
    {
        if (msg->message == d->m_workArea.callbackMessage())
        {
            // ABN_POSCHANGED: 任务栏移动或屏幕工作区变化，重新申请 AppBar 位置
            if (msg->lParam == ABN_POSCHANGED)
            {
                qCInfo(lcDock) << "ABN_POSCHANGED: recomputing geometry";
                // 工作区已变化，重新算可见矩形再预留，而不是复用旧的 m_visibleRect
                updateScreenGeometry();
            }
            return true;
        }
    }
    return QWidget::nativeEvent(eventType, message, result);
}
}  // namespace my_dock::ui
