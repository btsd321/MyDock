/**
 * @file   DockWindow.cpp
 * @brief  Dock 主窗口：配置加载、皮肤与几何编排、显示隐藏状态机、自动隐藏与唤出。
 *
 * @details
 * 窗口在构造时加载配置并按条目数量算出宽度；绘制、事件、几何、拖放与系统动作分别在
 * `DockWindowPaint.cpp`、`DockWindowEvents.cpp`、`DockWindowGeometry.cpp`、
 * `DockWindowDrop.cpp` 与 `DockWindowSystem*.cpp` 里，悬停状态与预览条在
 * `DockHoverPreview` 里，本文件只保留析构、窗口标志、帧率与设置应用、显隐状态迁移，
 * 以及悬停 / 预览几个入口到协作者的转发。
 *
 * @note
 * - 透明窗口依赖分层窗口（Qt 在 WA_TranslucentBackground 下自动处理），不要再用 Win32 直接改
 *   窗口样式，否则与 Qt 的窗口管理冲突。
 * - 隐藏态的贴边唤出由 `initRevealTimer()` 里的轮询驱动；`showDock()` / `hideDock()` 是唯一
 *   改变位置的入口，别处不要直接 setGeometry。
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

Q_LOGGING_CATEGORY(lcDock, "mydock.dock")

namespace my_dock::ui
{

DockWindow::DockWindow(QWidget* parent)
    : QWidget(parent),
      m_iconCache(m_iconLoader),
      m_desktopIcons(sessionScopedDesktopIconsOps()),
      m_hoverPreview(m_thumbnail, m_tipTimer, m_previewTimer)
{
    initWindowFlags();
    initControllers();

    // 悬停与预览条：判定与状态都在 DockHoverPreview 里，窗口只按需提供条目数据、布局几何、
    // 光标形状与重绘 / 隐藏动作。预览条与两个定时器由本窗口持有，协作者只驱动显隐与启停
    DockHoverPreview::Callbacks hoverCallbacks;
    hoverCallbacks.context = [this]()
    {
        DockHoverPreview::Context context;
        context.itemCount = itemCount();
        context.hoverIndex = m_hoverIndex;
        context.dockEdge = dockEdge();
        context.dragging = m_dragging;
        context.externalDragActive = m_drop.externalDragActive();
        context.contextMenuOpen = m_visibility.isContextMenuOpen();
        context.namesHidden = m_model.settings().hideItemNames;
        context.underMouse = underMouse();
        return context;
    };
    hoverCallbacks.setHoverIndex = [this](qsizetype index)
    {
        m_hoverIndex = index;
    };
    hoverCallbacks.setPointingCursor = [this](bool pointing)
    {
        // 悬停在图标上给手型，离开所有条目时恢复系统默认指针
        if (pointing)
        {
            setCursor(Qt::PointingHandCursor);
        }
        else
        {
            unsetCursor();
        }
    };
    hoverCallbacks.wantsPreview = [this](qsizetype index)
    {
        // 设置里可关窗口预览；只有运行中的 App 条目才有窗口可展示
        const core::DockItem& item = m_model.items().at(index);
        return m_model.settings().showHoverPreview && isItemRunning(item);
    };
    hoverCallbacks.previewWindows = [this](qsizetype index)
    {
        QList<QPair<quintptr, QString>> handles;
        const QString key = targetKey(m_model.items().at(index).target);
        const win::RunningSnapshot& snap = m_runningApps.snapshot();
        for (const win::RunningWindow& w : snap.windows)
        {
            if (w.pathKey == key)
            {
                handles.append({w.handle, w.title});
            }
        }
        return handles;
    };
    hoverCallbacks.previewAnchorGlobal = [this](qsizetype index)
    {
        // 锚点交叉轴取整条 dock 条（含为放大预留的厚度），否则预览条会压住放大后的图标；
        // 主轴取**变换后**的图标矩形：预览条要跟着放大后的图标走，否则会偏到邻居那一侧
        const QRect anchorRect = m_layout.previewAnchorRect(
            dock::frameItemRect(m_layout, m_frameLayout, m_frameLeadingShift, index, itemCount()));
        return QRect(mapToGlobal(anchorRect.topLeft()), anchorRect.size());
    };
    hoverCallbacks.itemName = [this](qsizetype index)
    {
        return m_model.items().at(index).name;
    };
    hoverCallbacks.tipAnchor = [this](qsizetype index, qint32 tipWidth)
    {
        const QRect iconRect =
            dock::frameItemRect(m_layout, m_frameLayout, m_frameLeadingShift, index, itemCount());
        return mapToGlobal(m_layout.toolTipAnchor(iconRect, dockEdge(), tipWidth));
    };
    hoverCallbacks.clearHoverResidue = [this]()
    {
        m_cursorMain = -1;
        m_magnify.setAmount(0.0);
    };
    hoverCallbacks.repaint = [this]()
    {
        update();
    };
    hoverCallbacks.scheduleHide = [this]()
    {
        scheduleHide();
    };
    hoverCallbacks.hostWindow = [this]()
    {
        return this;
    };
    m_hoverPreview.setCallbacks(std::move(hoverCallbacks));

    QString error;
    if (!m_model.load(&error))
    {
        // 配置坏了也要让窗口起来：保留默认条目，只在日志里记录原因
        qCWarning(lcDock) << "load dock config failed:" << error;
    }

    // 皮肤：先用配置里的标识与覆盖值应用一次，之后换肤 / 改透明度都走 skinChanged 信号。
    // 放在 m_model.load() 之后：构造期还没有皮肤时布局用 DockLayout 的默认尺寸。
    // applySkin() 内部已按皮肤内边距重算几何（含图标与背景预热），这里不再重复调用
    const core::DockSettings& loaded = m_model.settings();
    m_skinManager.apply(loaded.skin, loaded.cornerRadius, loaded.opacity);
    connect(&m_skinManager, &render::SkinManager::skinChanged, this, &DockWindow::applySkin);
    applySkin();

    setWindowTitle(QStringLiteral("my_dock"));

    wireControllerSignals();
    initRevealTimer();
    startSystemMonitors();

    qCInfo(lcDock) << "dock window created, version" << core::appVersion() << "items"
                   << m_model.items().size() << "config" << m_model.filePath();
}

DockWindow::~DockWindow()
{
    // 必须在其他成员析构前摘掉 WinEvent 钩子：成员按声明逆序析构，
    // m_targetKeys / m_runningTargets 在 m_runningApps 之前销毁，
    // 若回调在此间隙触发 rescan → updateRunningState 会访问已释放的成员
    m_runningApps.stop();
    m_thumbnail.hide();
    if (m_folderMenu != nullptr)
    {
        // 析构期间不再走 stateChanged 的恢复逻辑：那时自动隐藏与放大都不再需要，
        // 而槽里会碰已经在析构的成员
        m_folderMenu->blockSignals(true);
        m_folderMenu->dismiss();
        delete m_folderMenu;
        m_folderMenu = nullptr;
    }
}

void DockWindow::initWindowFlags()
{
    // Tool 窗口不进任务栏与 Alt+Tab；置顶但不主动抢焦点
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_NoSystemBackground);
    // 不按键也要收到 mouseMoveEvent，否则悬停高亮与放大永远不会触发
    setMouseTracking(true);
    // 接受拖放：UrlDropHandler 构造时也会打开它，这里显式写清意图
    setAcceptDrops(true);
}

Qt::Edge DockWindow::dockEdge() const
{
    return m_model.settings().edge;
}

void DockWindow::revealIfAutoHideTurnedOff(bool autoHideBefore)
{
    // 只在「自动隐藏 由开切关」且 dock 是自动收起的才唤出；
    // 免打扰 / 热键隐藏属于用户主动隐藏（m_visibility.isUserHidden()），保持隐藏
    if (autoHideBefore && !m_model.settings().autoHide && m_visibility.isHidden() &&
        !m_visibility.isUserHidden())
    {
        showDock();
    }
    // 贴边轮询只在自动隐藏开启时有意义（隐藏态唤出 + 贴边唤出后的收起判定）。
    // 开关自动隐藏的两条路径（设置对话框与 applySettings）都会走到这里，放在这里才不会漏
    if (m_model.settings().autoHide)
    {
        m_revealTimer.start();
    }
    else
    {
        m_revealTimer.stop();
    }
    m_lastAutoHide = m_model.settings().autoHide;
}

bool DockWindow::fullscreenAppFocused() const
{
    // 屏幕来源与 updateScreenGeometry() 一致：优先记住的屏幕，没有就用窗口 / 光标 / 主屏
    const QScreen* screen = m_screen.data();
    if (screen == nullptr && windowHandle() != nullptr)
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
    const QRect area = screen != nullptr ? screen->geometry() : m_revealArea;
    if (area.isEmpty())
    {
        return false;
    }
    const qreal ratio = screen != nullptr ? screen->devicePixelRatio() : 1.0;
    return win::foregroundIsFullscreenApp(area, ratio,
                                          static_cast<quintptr>(QGuiApplication::applicationPid()));
}

void DockWindow::applyFrameRate(qint32 fps)
{
    m_frames.applyUserFrameRate(fps);
}

void DockWindow::notePaintCost(qint32 costMs)
{
    // 只在 dock 可见时统计：自动隐藏 / 免打扰期间不绘制，没有渲染压力可言
    m_frames.notePaintCost(costMs, isVisible());
}

void DockWindow::requestFrameRepaint()
{
    m_frames.requestRepaint();
}

void DockWindow::applySettings()
{
    const core::DockSettings& settings = m_model.settings();
    // 隐藏延迟由定时器直接持有，改完要立刻同步，否则下一次隐藏还用旧值
    m_visibility.setHideDelayMs(settings.hideDelayMs);
    m_visibility.setAutoHide(settings.autoHide);
    // 绘制帧率：用户改档位后立即生效，并把运行期自动降档复位到用户选择
    applyFrameRate(settings.renderFps);
    // 图标大小 / 间距 / 边距 / 放大倍率都在 applySkin() 里重建布局与几何
    applySkin();
    // 工作区预留（AppBar）只在非自动隐藏时生效：两个开关都可能刚被改过，立即重算
    refreshWorkAreaReservation();
    // 预览条与提示可能正开着：先收起，避免尺寸变化后停在旧位置
    updateHover(-1);
    update();
    // 几何已按新设置重建，最后再决定要不要因为「关掉自动隐藏」而唤出：
    // 放在前面的话 showDock() 会朝旧几何滑，动画结束后停在错误位置
    revealIfAutoHideTurnedOff(m_lastAutoHide);
}

void DockWindow::enterDoNotDisturb()
{
    if (m_visibility.isDoNotDisturb())
    {
        return;
    }
    m_visibility.enterDoNotDisturb();
    hideDock();
    if (!m_visibility.isHidden())
    {
        // 这次没能真的收起（几何未就绪等）：留着免打扰会让 dock 可见却无法用贴边唤出，
        // 直接退回普通状态，用户可以再试一次
        m_visibility.leaveDoNotDisturb();
        qCWarning(lcDock) << "do-not-disturb aborted: dock could not hide";
        return;
    }

    // hideDock() 会启动 60ms 的唤出轮询；免打扰期间它每次都被 !m_visibility.isDoNotDisturb() 拦下，
    // 白白唤醒事件循环，这里直接停掉（showDock() 会在恢复时重新启动它）
    m_revealTimer.stop();
    qCInfo(lcDock) << "do-not-disturb on";
}

// ---- 外部文件拖入 ----
// 判定与事件拦截都在 UrlDropHandler 里（见 DockWindowDrop.cpp），窗口侧只接三条信号；
// 原来在这里手写的 dragEnterEvent / dragMoveEvent / dropEvent 已删除，避免两套语义重叠。

void DockWindow::updateRunningState()
{
    const win::RunningSnapshot& snap = m_runningApps.snapshot();
    QSet<QString> next;
    for (const core::DockItem& item : m_model.items())
    {
        if (!core::traitsOf(item.itemClass).runningIndicator)
        {
            continue;
        }
        const QString key = targetKey(item.target);
        if (core::isTargetRunning(key, snap.pathKeys, snap.nameKeys, m_systemRootKey))
        {
            next.insert(item.target);
        }
    }
    if (next != m_runningTargets)
    {
        m_runningTargets = std::move(next);
        update();
    }
}

QString DockWindow::targetKey(const QString& target)
{
    auto it = m_targetKeys.constFind(target);
    if (it != m_targetKeys.constEnd())
    {
        return it.value();
    }
    // .lnk 解析：只在第一次访问时读快捷方式，结果缓存避免反复 COM 调用
    const QString resolved = win::resolveShortcutTarget(target);
    const QString key = core::processPathKey(resolved);
    m_targetKeys.insert(target, key);
    return key;
}

bool DockWindow::isItemRunning(const core::DockItem& item) const
{
    return core::traitsOf(item.itemClass).runningIndicator &&
           m_runningTargets.contains(item.target);
}

void DockWindow::endPress()
{
    // 拖动被菜单 / 隐藏等路径打断时，让位偏移必须一起清掉，否则邻居会永久停在让位后的位置
    const bool abortedDrag = m_dragging && !m_dragCommitting;
    m_pressIndex = -1;
    m_dragging = false;
    m_dragTarget = -1;
    m_dragCursorMain = -1;
    if (m_mouseGrabbed)
    {
        releaseMouse();
        m_mouseGrabbed = false;
    }
    if (abortedDrag)
    {
        cancelDragShift();
    }
}

void DockWindow::moveItem(qsizetype from, qsizetype to)
{
    QList<core::DockItem> items = m_model.items();
    if (from < 0 || from >= items.size() || to < 0 || to >= items.size() || from == to)
    {
        return;
    }

    items.move(from, to);
    m_model.setItems(items);
    // 拖动会改变「哪些下标是分隔符」：宽度分布跟着变，几何必须重算
    updateScreenGeometry();
}

void DockWindow::saveItems()
{
    QString error;
    if (!m_model.save(&error))
    {
        qCWarning(lcDock) << "save dock config failed:" << error;
    }
}

void DockWindow::releaseWorkAreaReservation()
{
    // 释放与几何重算走同一个出口：控制器 detach 后发 released()，窗口统一重算
    m_workArea.release();
}

void DockWindow::refreshWorkAreaReservation()
{
    const core::DockSettings& settings = m_model.settings();
    // 隐藏态（免打扰 / 热键隐藏）不做预留；「关掉自动隐藏」的唤出由设置回调在
    // 状态切换那一刻处理，不能在这里按 !autoHide && m_visibility.isHidden()
    // 判断，否则会取消用户的主动隐藏
    const bool wantReserve =
        settings.reserveWorkArea && !settings.autoHide && !m_visibility.isHidden();
    if (!wantReserve)
    {
        releaseWorkAreaReservation();
        return;
    }
    // 窗口还没显示时 winId() 会强制创建原生窗口并绑到错误的屏幕：交给 showEvent
    if (!isVisible())
    {
        return;
    }
    m_workArea.apply(static_cast<quintptr>(winId()), m_visibleRect, dockEdge());
}

void DockWindow::scheduleSettingsSave()
{
    // 单次定时器合并连续改动：拖动滑杆时每帧都落盘既慢又会刷坏 SSD
    m_settingsSaveTimer.start();
}

void DockWindow::scheduleHide()
{
    // 判据全在状态机里：自动隐藏开关、已隐藏、菜单打开 / 条目按下、几何就绪、启动台占屏。
    // 窗口这边只把当前事实同步进去，然后让它排队
    m_visibility.setLaunchPadActive(m_launchPad.isActive());
    m_visibility.setGeometryReady(!m_visibleRect.isEmpty());
    m_visibility.setPressActive(m_pressIndex >= 0);
    m_visibility.scheduleHide();
}

void DockWindow::cancelHide()
{
    m_visibility.cancelHide();
}

void DockWindow::hideDock()
{
    endPress();

    if (m_visibility.isHidden() || m_visibleRect.isEmpty())
    {
        return;
    }

    // 先收起列表菜单：dock 滑走后菜单不能独自留在屏幕上，
    // 顺便经 stateChanged(false) 退出「选择状态」（恢复放大与自动隐藏的口径）
    if (m_folderMenu != nullptr)
    {
        closeFolderMenu();
    }

    // 收放大：悬停可能正让窗口变长，先把强度归零并缩回静止矩形，
    // 滑出动画才会用正确尺寸与位置起步
    m_magnify.snapTo(m_magnify.cursor(), 0.0);
    m_magnify.setAmount(0.0);
    updateMagnifyFrame();
    // 隐藏期间不必空转弹簧：showDock() 会重新启用
    m_magnify.setActive(false);

    // 收起预览并清掉悬停状态。热键 / 菜单「隐藏Dock」时光标往往还停在同一图标上，
    // 若 m_hoverIndex 不清零，再唤出后 updateHover() 会在 `index == m_hoverIndex` 处
    // 直接早退：图标高亮/放大着，预览与提示却再也不弹
    updateHover(-1);
    m_cursorMain = -1;
    m_hoverPreview.hidePreview();

    // 先记下当前实际位置：释放工作区会放大可用区并重算可见矩形，
    // 直接拿 rects.visible.topLeft() 当动画起点会让 dock 先跳一下再滑出
    const QPoint slideStart = pos();
    // 先标记隐藏：updateScreenGeometry() 在隐藏态只更新矩形、不移动窗口，
    // 否则释放工作区时窗口会先被 setGeometry 挪到新可见矩形
    m_visibility.markHidden();
    // 下一次可见若是贴边唤出，由轮询重新置位
    m_edgeRevealed = false;
    // 先释放工作区预留：隐藏期间桌面应当立刻拿回那块空间。
    // 滑出目标不依赖释放结果——它按物理屏边界算（见 screenBounds()），
    // 所以这里不必等 WM_SETTINGCHANGE 把可用区域刷新过来
    releaseWorkAreaReservation();

    // 隐藏目标按**物理屏**边界算：按可用区域算会让底边停靠的 dock 停在任务栏上沿，
    // 而 dock 是置顶窗口，于是整条压在任务栏上，表现为「只下沉了一点」
    QRect hidden = dock::AutoHide::computeRects(m_visibleRect, screenBounds(), dockEdge()).hidden;
    if (intersectsOtherScreen(hidden))
    {
        // 多屏相邻（上下堆叠 / 左右并排）：整块移出本屏会完整落到隔壁屏上，
        // 置顶窗口不会被裁剪，用户会看到「已隐藏」的 dock 贴在隔壁屏并可以点击。
        // 这种情况退回「只探出 kPeekPx」的老策略，宁可有 3px 露头也不落到别人的屏幕上
        hidden = dock::AutoHide::peekHiddenRect(m_visibleRect, screenBounds(), dockEdge());
        qCDebug(lcDock) << "hide target would land on another screen, keep peek visible";
    }
    m_slide.stop();
    m_slide.setStartValue(slideStart);
    m_slide.setEndValue(hidden.topLeft());
    m_slide.start();

    m_revealTimer.start();
    qCDebug(lcDock) << "dock hidden";
}

void DockWindow::reveal()
{
    qCInfo(lcDock) << "second instance requested reveal";
    if (!isVisible())
    {
        show();
    }
    cancelHide();
    // 二次启动是明确的用户动作：顺便解除免打扰，否则用户会以为「唤不出来」
    m_visibility.leaveDoNotDisturb();
    showDock();
    // 唤出后光标不在 dock 上时按正常流程延迟收回，避免一直停在屏幕上
    if (!underMouse())
    {
        scheduleHide();
    }
}

void DockWindow::showDock()
{
    if (!m_visibility.isHidden())
    {
        return;
    }

    // 任何显式唤出都清掉「贴边唤出」标记：后续收不收起由调用方（热键 / 菜单）决定，
    // 贴边轮询只对真正由它唤出的那一批负责
    m_edgeRevealed = false;
    // markShown() 同时清掉免打扰与「用户主动隐藏」：只要 dock 重新可见就结束免打扰，
    // 否则「可见 + 免打扰」会让贴边唤出永久失效，菜单还会继续显示「显示Dock」
    m_visibility.markShown();
    // 唤出后轮询继续跑：它负责「贴边唤出的 dock 在光标离开保持区后收起」。
    // 自动隐藏关掉时轮询没有意义（隐藏态唤出与收起判定都用不到），不启动
    if (m_model.settings().autoHide)
    {
        m_revealTimer.start();
    }
    // 重新启用放大动画：隐藏时停表避免空转，唤出后按光标位置继续跟随
    m_magnify.setActive(true);
    // 滑入期间不放放大（updateMagnifyFrame 会跳过窗口几何，见那里的注释）：把强度与弹簧值
    // 一起归零，滑入结束后由 resumeMagnify() 从 0 平滑弹回，避免「滑完瞬间跳到满倍率」
    m_magnify.snapTo(m_magnify.cursor(), 0.0);
    // 先恢复工作区预留：预留会改变可用区并让 updateScreenGeometry() 重算 m_visibleRect，
    // 若先算滑动终点再预留，动画会朝预留前的旧位置滑（dock 最后停在过期几何上）
    refreshWorkAreaReservation();
    // 隐藏期间可能换过皮肤（内边距变了），隐藏路径不会 setGeometry：
    // 唤出前先把尺寸同步到最新几何，否则 dock 会停在旧皮肤的厚度上
    if (size() != m_visibleRect.size())
    {
        resize(m_visibleRect.size());
    }

    // 外壳通知不保证送达：唤出时主动校正一次空 / 满状态（右键菜单的清空可用性）
    m_recycleBin.refresh();

    m_slide.stop();
    const QPoint target = m_visibleRect.topLeft();
    if (pos() != target)
    {
        m_slide.setStartValue(pos());
        m_slide.setEndValue(target);
        m_slide.start();
    }
    else
    {
        // 不需要滑动（已经在目标位置）：位置动画的 finished 不会来，直接放行放大
        resumeMagnify();
    }
    qCDebug(lcDock) << "dock revealed";
}

// ---- 悬停与预览条 ----
// 判定与状态在 DockHoverPreview（见 DockHoverPreview.hpp）；本窗口只保留鼠标事件、拖入与信号槽
// 需要用到的入口，并把这些入口转发给协作者。

/**
 * @brief 切换悬停下标。
 * @param index 新的悬停下标，-1 表示无。
 * @note 鼠标移动、离开窗口、外部拖入与设置变更都经这里；下标未变化时协作者直接返回。
 */
void DockWindow::updateHover(qsizetype index)
{
    m_hoverPreview.updateHover(index);
}

/**
 * @brief 光标是否还该保留预览（屏幕坐标）。
 * @return 预览可见且光标落在保活带或预览条自身上返回 true。
 */
bool DockWindow::cursorOverPreview() const
{
    return m_hoverPreview.cursorOverPreview();
}

/**
 * @brief 预览的存续轮询：光标彻底离开 dock 与预览条后收起预览并补排自动隐藏。
 */
void DockWindow::pollPreviewHover()
{
    m_hoverPreview.pollPreviewHover();
}

/**
 * @brief 激活预览条里被点中的窗口，然后收起预览。
 * @param handle 目标窗口句柄（HWND 的 quintptr 形式）。
 */
void DockWindow::activatePreviewWindow(quintptr handle)
{
    m_hoverPreview.activatePreviewWindow(handle);
}

/**
 * @brief 悬停停稳后显示图标名提示。
 */
void DockWindow::showHoverTip()
{
    m_hoverPreview.showHoverTip();
}

// ---- 小部件宿主与全局快捷键 ----

}  // namespace my_dock::ui
