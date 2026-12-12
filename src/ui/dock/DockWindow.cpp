/**
 * @file   DockWindow.cpp
 * @brief  Dock 主窗口：配置加载、皮肤与几何编排、显示隐藏状态机、右键菜单外壳与命令转发。
 *
 * @details
 * 窗口在构造时加载配置并按条目数量算出宽度。一帧的绘制（背景、图标、悬停、运行点与拖入
 * 落点）交给协作类 `DockItemPainter`，悬停切换与预览条交给协作类 `DockHoverPreview`，
 * 菜单与快捷键触发后的命令交给协作类 `DockSystemActions`；本文件保留析构、窗口标志、
 * 皮肤应用、帧率与设置应用、绘制入口 `paintEvent()`、显隐状态迁移、右键菜单外壳
 * （`contextMenuEvent()` 与 `buildContextMenu()`），以及把上述入口转给协作者的转发。
 * 事件、几何、拖放与宿主分别在 `DockWindowEvents.cpp`、`DockWindowGeometry.cpp`、
 * `DockWindowDrop.cpp` 与 `DockWindowHost.cpp` 里。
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
#include <QElapsedTimer>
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
#include "ui/dock/DockDesktopIconsController.hpp"
#include "ui/dock/DockItemPainter.hpp"
#include "ui/dock/DockMenuBuilder.hpp"
#include "ui/dock/DockSystemActions.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DockWindow_p.hpp"
#include "ui/dock/ModalScope.hpp"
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

/**
 * @brief `DockWindow` 的实现细节：成员状态与需要依赖注入的协作对象。
 *
 * @details
 * 窗口的成员全部收在这里，头文件只保留窗口语义、公开入口与常量。好处是新增协作对象或调整
 * 成员类型不再需要改公开头文件，包含 `DockWindow.hpp` 的翻译单元也不必重新解析这些依赖的头。
 *
 * @note 成员声明顺序即构造与析构顺序，其中几处是**刻意**的：
 * - `m_iconCache` 在 `m_iconLoader` 之后（构造时用后者初始化）；
 * - `m_hoverPreview` 在 `m_thumbnail` / `m_tipTimer` / `m_previewTimer` 之后；
 * - `m_itemPainter` 在它注入的六个成员之后；
 * - `m_widgetHost` **必须最后**：成员按逆序析构，它的析构会结束宿主进程并可能再发状态变化，
 *   那时上面所有成员（皮肤、模型、探针）必须仍然有效。
 */

DockWindow::Private::Private(DockWindow* owner)
    : q(owner),
      m_iconCache(m_iconLoader),
      m_desktopIcons(sessionScopedDesktopIconsOps()),
      m_hoverPreview(m_thumbnail, m_tipTimer, m_previewTimer),
      m_itemPainter(DockItemPainter::Dependencies{m_model, m_layout, m_skinManager, m_skinPainter,
                                                  m_iconCache, m_iconLoader, m_drop}),
      m_systemActions(DockSystemActions::Context{m_model, *q, m_folderMenu, m_folderMenuId,
                                                 m_visibility, m_skinManager, m_iconLoader,
                                                 m_desktopIcons, m_recycleBin, m_launchPad})
{
}

DockWindow::Private::~Private()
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

DockWindow::DockWindow(QWidget* parent) : QWidget(parent), d(std::make_unique<Private>(this))
{
    // 系统动作处理器要窗口配合的动作：全部以回调注入，命令实现仍留在 DockSystemActions
    DockSystemActions::Callbacks actionCallbacks;
    actionCallbacks.endPress = [this]()
    {
        endPress();
    };
    actionCallbacks.scheduleHide = [this]()
    {
        scheduleHide();
    };
    actionCallbacks.scheduleHideUnlessUnderMouse = [this]()
    {
        if (!underMouse())
        {
            scheduleHide();
        }
    };
    actionCallbacks.saveItems = [this]()
    {
        saveItems();
    };
    actionCallbacks.updateScreenGeometry = [this]()
    {
        updateScreenGeometry();
    };
    actionCallbacks.warmIconCache = [this]()
    {
        warmIconCache();
    };
    actionCallbacks.applySettings = [this]()
    {
        applySettings();
    };
    actionCallbacks.applyFrameRate = [this](qint32 fps)
    {
        applyFrameRate(fps);
    };
    actionCallbacks.refreshWorkAreaReservation = [this]()
    {
        refreshWorkAreaReservation();
    };
    actionCallbacks.updateHover = [this](qsizetype index)
    {
        updateHover(index);
    };
    actionCallbacks.revealIfAutoHideTurnedOff = [this](bool autoHideBefore)
    {
        revealIfAutoHideTurnedOff(autoHideBefore);
    };
    actionCallbacks.scheduleSettingsSave = [this]()
    {
        scheduleSettingsSave();
    };
    actionCallbacks.registerGlobalHotkeys = [this]()
    {
        registerGlobalHotkeys();
    };
    actionCallbacks.releaseGlobalHotkeys = [this]()
    {
        d->m_hotkeys->unregisterAll();
    };
    actionCallbacks.actionIcon = [this](MenuAction action)
    {
        return actionIcon(action);
    };
    actionCallbacks.showOrCreateWidget = [this](widgets::WidgetType type, bool toggleVisibility)
    {
        return showOrCreateWidget(type, toggleVisibility);
    };
    actionCallbacks.showTransientHint = [this](const QString& text)
    {
        showTransientHint(text);
    };
    actionCallbacks.closeFolderMenu = [this]()
    {
        closeFolderMenu();
    };
    actionCallbacks.folderMenuPathsDropped = [this](const QStringList& paths)
    {
        onFolderMenuPathsDropped(paths);
    };
    actionCallbacks.cursorOverDock = [this]()
    {
        return cursorOverDock();
    };
    actionCallbacks.freezeMagnify = [this]()
    {
        freezeMagnify();
    };
    actionCallbacks.resetMagnify = [this]()
    {
        d->m_magnify.setAmount(0.0);
        updateMagnifyFrame();
    };
    actionCallbacks.frameItemRect = [this](qsizetype index)
    {
        return dock::frameItemRect(d->m_layout, d->m_frameLayout, d->m_frameLeadingShift, index,
                                   itemCount());
    };
    actionCallbacks.itemIndexById = [this](const QString& id)
    {
        return itemIndexById(id);
    };
    actionCallbacks.dockEdge = [this]()
    {
        return dockEdge();
    };
    d->m_systemActions.setCallbacks(std::move(actionCallbacks));

    initWindowFlags();
    initControllers();

    // 悬停与预览条：判定与状态都在 DockHoverPreview 里，窗口只按需提供条目数据、布局几何、
    // 光标形状与重绘 / 隐藏动作。预览条与两个定时器由本窗口持有，协作者只驱动显隐与启停
    DockHoverPreview::Callbacks hoverCallbacks;
    hoverCallbacks.context = [this]()
    {
        DockHoverPreview::Context context;
        context.itemCount = itemCount();
        context.hoverIndex = d->m_hoverIndex;
        context.dockEdge = dockEdge();
        context.dragging = d->m_dragging;
        context.externalDragActive = d->m_drop.externalDragActive();
        context.contextMenuOpen = d->m_visibility.isContextMenuOpen();
        context.namesHidden = d->m_model.settings().hideItemNames;
        context.underMouse = underMouse();
        return context;
    };
    hoverCallbacks.setHoverIndex = [this](qsizetype index)
    {
        d->m_hoverIndex = index;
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
        const core::DockItem& item = d->m_model.items().at(index);
        return d->m_model.settings().showHoverPreview && isItemRunning(item);
    };
    hoverCallbacks.previewWindows = [this](qsizetype index)
    {
        QList<QPair<quintptr, QString>> handles;
        const QString key = targetKey(d->m_model.items().at(index).target);
        const win::RunningSnapshot& snap = d->m_runningApps.snapshot();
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
        const QRect anchorRect = d->m_layout.previewAnchorRect(dock::frameItemRect(
            d->m_layout, d->m_frameLayout, d->m_frameLeadingShift, index, itemCount()));
        return QRect(mapToGlobal(anchorRect.topLeft()), anchorRect.size());
    };
    hoverCallbacks.itemName = [this](qsizetype index)
    {
        return d->m_model.items().at(index).name;
    };
    hoverCallbacks.tipAnchor = [this](qsizetype index, qint32 tipWidth)
    {
        const QRect iconRect = dock::frameItemRect(d->m_layout, d->m_frameLayout,
                                                   d->m_frameLeadingShift, index, itemCount());
        return mapToGlobal(d->m_layout.toolTipAnchor(iconRect, dockEdge(), tipWidth));
    };
    hoverCallbacks.clearHoverResidue = [this]()
    {
        d->m_cursorMain = -1;
        d->m_magnify.setAmount(0.0);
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
    d->m_hoverPreview.setCallbacks(std::move(hoverCallbacks));

    QString error;
    if (!d->m_model.load(&error))
    {
        // 配置坏了也要让窗口起来：保留默认条目，只在日志里记录原因
        qCWarning(lcDock) << "load dock config failed:" << error;
    }

    // 皮肤：先用配置里的标识与覆盖值应用一次，之后换肤 / 改透明度都走 skinChanged 信号。
    // 放在 m_model.load() 之后：构造期还没有皮肤时布局用 DockLayout 的默认尺寸。
    // applySkin() 内部已按皮肤内边距重算几何（含图标与背景预热），这里不再重复调用
    const core::DockSettings& loaded = d->m_model.settings();
    d->m_skinManager.apply(loaded.skin, loaded.cornerRadius, loaded.opacity);
    connect(&d->m_skinManager, &render::SkinManager::skinChanged, this, &DockWindow::applySkin);
    applySkin();

    setWindowTitle(QStringLiteral("my_dock"));

    wireControllerSignals();
    initRevealTimer();
    startSystemMonitors();

    qCInfo(lcDock) << "dock window created, version" << core::appVersion() << "items"
                   << d->m_model.items().size() << "config" << d->m_model.filePath();
}

DockWindow::~DockWindow() = default;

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
    return d->m_model.settings().edge;
}

void DockWindow::revealIfAutoHideTurnedOff(bool autoHideBefore)
{
    // 只在「自动隐藏 由开切关」且 dock 是自动收起的才唤出；
    // 免打扰 / 热键隐藏属于用户主动隐藏（m_visibility.isUserHidden()），保持隐藏
    if (autoHideBefore && !d->m_model.settings().autoHide && d->m_visibility.isHidden() &&
        !d->m_visibility.isUserHidden())
    {
        showDock();
    }
    // 贴边轮询只在自动隐藏开启时有意义（隐藏态唤出 + 贴边唤出后的收起判定）。
    // 开关自动隐藏的两条路径（设置对话框与 applySettings）都会走到这里，放在这里才不会漏
    if (d->m_model.settings().autoHide)
    {
        d->m_revealTimer.start();
    }
    else
    {
        d->m_revealTimer.stop();
    }
    d->m_lastAutoHide = d->m_model.settings().autoHide;
}

bool DockWindow::fullscreenAppFocused() const
{
    // 屏幕来源与 updateScreenGeometry() 一致：优先记住的屏幕，没有就用窗口 / 光标 / 主屏
    const QScreen* screen = d->m_screen.data();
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
    const QRect area = screen != nullptr ? screen->geometry() : d->m_revealArea;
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
    d->m_frames.applyUserFrameRate(fps);
}

void DockWindow::notePaintCost(qint32 costMs)
{
    // 只在 dock 可见时统计：自动隐藏 / 免打扰期间不绘制，没有渲染压力可言
    d->m_frames.notePaintCost(costMs, isVisible());
}

void DockWindow::requestFrameRepaint()
{
    d->m_frames.requestRepaint();
}

void DockWindow::applySettings()
{
    const core::DockSettings& settings = d->m_model.settings();
    // 隐藏延迟由定时器直接持有，改完要立刻同步，否则下一次隐藏还用旧值
    d->m_visibility.setHideDelayMs(settings.hideDelayMs);
    d->m_visibility.setAutoHide(settings.autoHide);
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
    revealIfAutoHideTurnedOff(d->m_lastAutoHide);
}

void DockWindow::enterDoNotDisturb()
{
    if (d->m_visibility.isDoNotDisturb())
    {
        return;
    }
    d->m_visibility.enterDoNotDisturb();
    hideDock();
    if (!d->m_visibility.isHidden())
    {
        // 这次没能真的收起（几何未就绪等）：留着免打扰会让 dock 可见却无法用贴边唤出，
        // 直接退回普通状态，用户可以再试一次
        d->m_visibility.leaveDoNotDisturb();
        qCWarning(lcDock) << "do-not-disturb aborted: dock could not hide";
        return;
    }

    // hideDock() 会启动 60ms 的唤出轮询；免打扰期间它每次都被 !m_visibility.isDoNotDisturb() 拦下，
    // 白白唤醒事件循环，这里直接停掉（showDock() 会在恢复时重新启动它）
    d->m_revealTimer.stop();
    qCInfo(lcDock) << "do-not-disturb on";
}

// ---- 外部文件拖入 ----
// 判定与事件拦截都在 UrlDropHandler 里（见 DockWindowDrop.cpp），窗口侧只接三条信号；
// 原来在这里手写的 dragEnterEvent / dragMoveEvent / dropEvent 已删除，避免两套语义重叠。

void DockWindow::updateRunningState()
{
    const win::RunningSnapshot& snap = d->m_runningApps.snapshot();
    QSet<QString> next;
    for (const core::DockItem& item : d->m_model.items())
    {
        if (!core::traitsOf(item.itemClass).runningIndicator)
        {
            continue;
        }
        const QString key = targetKey(item.target);
        if (core::isTargetRunning(key, snap.pathKeys, snap.nameKeys, d->m_systemRootKey))
        {
            next.insert(item.target);
        }
    }
    if (next != d->m_runningTargets)
    {
        d->m_runningTargets = std::move(next);
        update();
    }
}

QString DockWindow::targetKey(const QString& target)
{
    auto it = d->m_targetKeys.constFind(target);
    if (it != d->m_targetKeys.constEnd())
    {
        return it.value();
    }
    // .lnk 解析：只在第一次访问时读快捷方式，结果缓存避免反复 COM 调用
    const QString resolved = win::resolveShortcutTarget(target);
    const QString key = core::processPathKey(resolved);
    d->m_targetKeys.insert(target, key);
    return key;
}

bool DockWindow::isItemRunning(const core::DockItem& item) const
{
    return core::traitsOf(item.itemClass).runningIndicator &&
           d->m_runningTargets.contains(item.target);
}

void DockWindow::endPress()
{
    // 拖动被菜单 / 隐藏等路径打断时，让位偏移必须一起清掉，否则邻居会永久停在让位后的位置
    const bool abortedDrag = d->m_dragging && !d->m_dragCommitting;
    d->m_pressIndex = -1;
    d->m_dragging = false;
    d->m_dragTarget = -1;
    d->m_dragCursorMain = -1;
    if (d->m_mouseGrabbed)
    {
        releaseMouse();
        d->m_mouseGrabbed = false;
    }
    if (abortedDrag)
    {
        cancelDragShift();
    }
}

void DockWindow::moveItem(qsizetype from, qsizetype to)
{
    QList<core::DockItem> items = d->m_model.items();
    if (from < 0 || from >= items.size() || to < 0 || to >= items.size() || from == to)
    {
        return;
    }

    items.move(from, to);
    d->m_model.setItems(items);
    // 拖动会改变「哪些下标是分隔符」：宽度分布跟着变，几何必须重算
    updateScreenGeometry();
}

void DockWindow::saveItems()
{
    QString error;
    if (!d->m_model.save(&error))
    {
        qCWarning(lcDock) << "save dock config failed:" << error;
    }
}

void DockWindow::releaseWorkAreaReservation()
{
    // 释放与几何重算走同一个出口：控制器 detach 后发 released()，窗口统一重算
    d->m_workArea.release();
}

void DockWindow::refreshWorkAreaReservation()
{
    const core::DockSettings& settings = d->m_model.settings();
    // 隐藏态（免打扰 / 热键隐藏）不做预留；「关掉自动隐藏」的唤出由设置回调在
    // 状态切换那一刻处理，不能在这里按 !autoHide && m_visibility.isHidden()
    // 判断，否则会取消用户的主动隐藏
    const bool wantReserve =
        settings.reserveWorkArea && !settings.autoHide && !d->m_visibility.isHidden();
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
    d->m_workArea.apply(static_cast<quintptr>(winId()), d->m_visibleRect, dockEdge());
}

void DockWindow::scheduleSettingsSave()
{
    // 单次定时器合并连续改动：拖动滑杆时每帧都落盘既慢又会刷坏 SSD
    d->m_settingsSaveTimer.start();
}

void DockWindow::scheduleHide()
{
    // 判据全在状态机里：自动隐藏开关、已隐藏、菜单打开 / 条目按下、几何就绪、启动台占屏。
    // 窗口这边只把当前事实同步进去，然后让它排队
    d->m_visibility.setLaunchPadActive(d->m_launchPad.isActive());
    d->m_visibility.setGeometryReady(!d->m_visibleRect.isEmpty());
    d->m_visibility.setPressActive(d->m_pressIndex >= 0);
    d->m_visibility.scheduleHide();
}

void DockWindow::cancelHide()
{
    d->m_visibility.cancelHide();
}

void DockWindow::hideDock()
{
    endPress();

    if (d->m_visibility.isHidden() || d->m_visibleRect.isEmpty())
    {
        return;
    }

    // 先收起列表菜单：dock 滑走后菜单不能独自留在屏幕上，
    // 顺便经 stateChanged(false) 退出「选择状态」（恢复放大与自动隐藏的口径）
    if (d->m_folderMenu != nullptr)
    {
        closeFolderMenu();
    }

    // 收放大：悬停可能正让窗口变长，先把强度归零并缩回静止矩形，
    // 滑出动画才会用正确尺寸与位置起步
    d->m_magnify.snapTo(d->m_magnify.cursor(), 0.0);
    d->m_magnify.setAmount(0.0);
    updateMagnifyFrame();
    // 隐藏期间不必空转弹簧：showDock() 会重新启用
    d->m_magnify.setActive(false);

    // 收起预览并清掉悬停状态。热键 / 菜单「隐藏Dock」时光标往往还停在同一图标上，
    // 若 m_hoverIndex 不清零，再唤出后 updateHover() 会在 `index == m_hoverIndex` 处
    // 直接早退：图标高亮/放大着，预览与提示却再也不弹
    updateHover(-1);
    d->m_cursorMain = -1;
    d->m_hoverPreview.hidePreview();

    // 先记下当前实际位置：释放工作区会放大可用区并重算可见矩形，
    // 直接拿 rects.visible.topLeft() 当动画起点会让 dock 先跳一下再滑出
    const QPoint slideStart = pos();
    // 先标记隐藏：updateScreenGeometry() 在隐藏态只更新矩形、不移动窗口，
    // 否则释放工作区时窗口会先被 setGeometry 挪到新可见矩形
    d->m_visibility.markHidden();
    // 下一次可见若是贴边唤出，由轮询重新置位
    d->m_edgeRevealed = false;
    // 先释放工作区预留：隐藏期间桌面应当立刻拿回那块空间。
    // 滑出目标不依赖释放结果——它按物理屏边界算（见 screenBounds()），
    // 所以这里不必等 WM_SETTINGCHANGE 把可用区域刷新过来
    releaseWorkAreaReservation();

    // 隐藏目标按**物理屏**边界算：按可用区域算会让底边停靠的 dock 停在任务栏上沿，
    // 而 dock 是置顶窗口，于是整条压在任务栏上，表现为「只下沉了一点」
    QRect hidden =
        dock::AutoHide::computeRects(d->m_visibleRect, screenBounds(), dockEdge()).hidden;
    if (intersectsOtherScreen(hidden))
    {
        // 多屏相邻（上下堆叠 / 左右并排）：整块移出本屏会完整落到隔壁屏上，
        // 置顶窗口不会被裁剪，用户会看到「已隐藏」的 dock 贴在隔壁屏并可以点击。
        // 这种情况退回「只探出 kPeekPx」的老策略，宁可有 3px 露头也不落到别人的屏幕上
        hidden = dock::AutoHide::peekHiddenRect(d->m_visibleRect, screenBounds(), dockEdge());
        qCDebug(lcDock) << "hide target would land on another screen, keep peek visible";
    }
    d->m_slide.stop();
    d->m_slide.setStartValue(slideStart);
    d->m_slide.setEndValue(hidden.topLeft());
    d->m_slide.start();

    d->m_revealTimer.start();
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
    d->m_visibility.leaveDoNotDisturb();
    showDock();
    // 唤出后光标不在 dock 上时按正常流程延迟收回，避免一直停在屏幕上
    if (!underMouse())
    {
        scheduleHide();
    }
}

void DockWindow::showDock()
{
    if (!d->m_visibility.isHidden())
    {
        return;
    }

    // 任何显式唤出都清掉「贴边唤出」标记：后续收不收起由调用方（热键 / 菜单）决定，
    // 贴边轮询只对真正由它唤出的那一批负责
    d->m_edgeRevealed = false;
    // markShown() 同时清掉免打扰与「用户主动隐藏」：只要 dock 重新可见就结束免打扰，
    // 否则「可见 + 免打扰」会让贴边唤出永久失效，菜单还会继续显示「显示Dock」
    d->m_visibility.markShown();
    // 唤出后轮询继续跑：它负责「贴边唤出的 dock 在光标离开保持区后收起」。
    // 自动隐藏关掉时轮询没有意义（隐藏态唤出与收起判定都用不到），不启动
    if (d->m_model.settings().autoHide)
    {
        d->m_revealTimer.start();
    }
    // 重新启用放大动画：隐藏时停表避免空转，唤出后按光标位置继续跟随
    d->m_magnify.setActive(true);
    // 滑入期间不放放大（updateMagnifyFrame 会跳过窗口几何，见那里的注释）：把强度与弹簧值
    // 一起归零，滑入结束后由 resumeMagnify() 从 0 平滑弹回，避免「滑完瞬间跳到满倍率」
    d->m_magnify.snapTo(d->m_magnify.cursor(), 0.0);
    // 先恢复工作区预留：预留会改变可用区并让 updateScreenGeometry() 重算 m_visibleRect，
    // 若先算滑动终点再预留，动画会朝预留前的旧位置滑（dock 最后停在过期几何上）
    refreshWorkAreaReservation();
    // 隐藏期间可能换过皮肤（内边距变了），隐藏路径不会 setGeometry：
    // 唤出前先把尺寸同步到最新几何，否则 dock 会停在旧皮肤的厚度上
    if (size() != d->m_visibleRect.size())
    {
        resize(d->m_visibleRect.size());
    }

    // 外壳通知不保证送达：唤出时主动校正一次空 / 满状态（右键菜单的清空可用性）
    d->m_recycleBin.refresh();

    d->m_slide.stop();
    const QPoint target = d->m_visibleRect.topLeft();
    if (pos() != target)
    {
        d->m_slide.setStartValue(pos());
        d->m_slide.setEndValue(target);
        d->m_slide.start();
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
    d->m_hoverPreview.updateHover(index);
}

/**
 * @brief 光标是否还该保留预览（屏幕坐标）。
 * @return 预览可见且光标落在保活带或预览条自身上返回 true。
 */
bool DockWindow::cursorOverPreview() const
{
    return d->m_hoverPreview.cursorOverPreview();
}

/**
 * @brief 预览的存续轮询：光标彻底离开 dock 与预览条后收起预览并补排自动隐藏。
 */
void DockWindow::pollPreviewHover()
{
    d->m_hoverPreview.pollPreviewHover();
}

/**
 * @brief 激活预览条里被点中的窗口，然后收起预览。
 * @param handle 目标窗口句柄（HWND 的 quintptr 形式）。
 */
void DockWindow::activatePreviewWindow(quintptr handle)
{
    d->m_hoverPreview.activatePreviewWindow(handle);
}

/**
 * @brief 悬停停稳后显示图标名提示。
 */
void DockWindow::showHoverTip()
{
    d->m_hoverPreview.showHoverTip();
}

// ---- 小部件宿主与全局快捷键 ----
// ---- 右键菜单：外壳与内容 ----

namespace
{
/**
 * @brief 把快捷键拼进菜单文案。
 * @param text 动作文案。
 * @param key 快捷键文本；空串表示不拼。
 * @return `text` 或 `text (Ctrl+X)`。
 * @note 只拼文案、不 setShortcut：序列已由 win::GlobalHotkey 全局注册。
 */
QString withHotkeySuffix(const QString& text, const QString& key)
{
    const QString trimmed = key.trimmed();
    return trimmed.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, trimmed);
}
}  // namespace

void DockWindow::contextMenuEvent(QContextMenuEvent* event)
{
    // 菜单是独立弹窗，打开期间 mouse leave 会触发自动隐藏，导致菜单锚点错位
    endPress();
    ModalScope modal(d->m_visibility,
                     [this]()
                     {
                         // 文件夹子菜单可能在 exec() 期间打开（点击「打开」创建），此时指针在
                         // 菜单上、不在 dock 上：照常 scheduleHide 会让 dock 滑走而子菜单留在原地
                         if (!underMouse() && d->m_folderMenu == nullptr)
                         {
                             scheduleHide();
                         }
                     });
    cancelHide();

    QMenu menu(this);
    // 圆角与半透明面板要求弹出窗口无边框 + 分层窗口，外壳统一由 MenuTheme 设置：
    // 不加这两个标志时 Windows 会用窗口底色填满圆角、alpha 也不参与合成
    applyMenuChrome(menu);
    // 菜单与 dock 同屏出现：样式表按当前皮肤生成；QMenu 没有 setIconSize()，
    // 图标边长由样式表里的 `QMenu::icon{width/height}` 控制（见 MenuTheme）
    menu.setStyleSheet(menuStyleSheet(d->m_skinManager.skin()));
    menu.setMinimumWidth(menuMinimumWidth());
    buildContextMenu(menu, dock::hitIndexAt(d->m_layout, d->m_frameLayout, d->m_frameLeadingShift,
                                            event->pos(), itemCount(), isDragGeometry()));
    // 子菜单是独立的 popup 顶层窗口，不会继承父菜单的窗口属性：
    // 不逐个设置的话「添加图标 / 小部件」等子菜单会退回不透明窗口
    for (QMenu* submenu : menu.findChildren<QMenu*>())
    {
        applyMenuChrome(*submenu);
        submenu->setStyleSheet(menuStyleSheet(d->m_skinManager.skin()));
        submenu->setMinimumWidth(menuMinimumWidth());
    }
    menu.exec(event->globalPos());
}

void DockWindow::buildContextMenu(QMenu& menu, qsizetype index)
{
    // 菜单结构由动作表决定（哪些动作、什么顺序、何时出现）；这里只提供
    // 「文案 / 图标 / 点了做什么」三件事，以及求值可见性所需的事实快照
    DockActionContext context;
    if (index >= 0 && index < itemCount())
    {
        const core::DockItem& item = d->m_model.items().at(index);
        context.item = &item;
    }
    context.recycleBinKnown = d->m_recycleBin.isKnown();
    context.recycleBinFull = d->m_recycleBin.isFull();

    const core::HotkeySettings& keys = d->m_model.settings().hotkeys;
    DockActionRenderer renderer;
    renderer.text = [&keys](DockActionId id)
    {
        switch (id)
        {
            case DockActionId::Open:
                return tr("打开");
            case DockActionId::AddIcon:
                return tr("添加图标");
            case DockActionId::AddCustomFile:
                return tr("自定义添加");
            case DockActionId::AddFolder:
                return tr("添加文件夹");
            case DockActionId::AppCenter:
                return tr("应用中心");
            case DockActionId::DeleteIcon:
                return tr("删除图标");
            case DockActionId::IconSettings:
                return tr("图标设置");
            case DockActionId::EmptyRecycleBin:
                return tr("清空回收站");
            case DockActionId::AddChildItem:
                return tr("添加子条目…");
            case DockActionId::RemoveChildItem:
                return tr("删除子条目…");
            case DockActionId::DockSettings:
                // 快捷键只拼进文案，**不** setShortcut：同一序列已由 win::GlobalHotkey
                // 全局注册，再挂 QShortcut 会让一次按键走两条路径、状态互相抵消
                return withHotkeySuffix(tr("Dock设置"), keys.openSettings);
            case DockActionId::HideDock:
                return withHotkeySuffix(tr("隐藏Dock"), keys.toggleDock);
            case DockActionId::LaunchPad:
                return tr("打开启动台");
            case DockActionId::Quit:
                return tr("退出Dock");
            case DockActionId::Count:
                break;
        }
        return QString();
    };
    renderer.icon = [this](DockActionId id)
    {
        const MenuAction action = menuActionOf(id);
        // Count 表示这一项没有专属图标（与原菜单一致：清空回收站 / 子条目操作都是纯文字）
        return action == MenuAction::Count ? QIcon() : actionIcon(action);
    };
    renderer.trigger = [this, index](DockActionId id)
    {
        switch (id)
        {
            case DockActionId::Open:
                d->m_systemActions.openItem(index);
                break;
            case DockActionId::AddCustomFile:
                d->m_systemActions.addCustomIcon();
                break;
            case DockActionId::AddFolder:
                d->m_systemActions.addFolderShortcut();
                break;
            case DockActionId::AppCenter:
                d->m_systemActions.openAppCenter();
                break;
            case DockActionId::DeleteIcon:
                d->m_systemActions.deleteItem(index);
                break;
            case DockActionId::IconSettings:
                d->m_systemActions.openIconSettings(index);
                break;
            case DockActionId::EmptyRecycleBin:
                d->m_systemActions.emptyRecycleBin();
                break;
            case DockActionId::AddChildItem:
                d->m_systemActions.addChildItem(index);
                break;
            case DockActionId::RemoveChildItem:
                d->m_systemActions.removeChildItem(index);
                break;
            case DockActionId::DockSettings:
                d->m_systemActions.openDockSettings();
                break;
            case DockActionId::HideDock:
                enterDoNotDisturb();
                break;
            case DockActionId::LaunchPad:
                d->m_systemActions.openLaunchPad();
                break;
            case DockActionId::Quit:
                close();
                break;
            case DockActionId::AddIcon:
            case DockActionId::Count:
                break;
        }
    };
    buildDockMenu(menu, context, renderer);
}

MenuAction DockWindow::menuActionOf(DockActionId id) const
{
    switch (id)
    {
        case DockActionId::Open:
            return MenuAction::Open;
        case DockActionId::AddIcon:
            return MenuAction::AddIcon;
        case DockActionId::AddCustomFile:
            return MenuAction::AddCustomFile;
        case DockActionId::AddFolder:
            return MenuAction::AddFolder;
        case DockActionId::AppCenter:
            return MenuAction::AppCenter;
        case DockActionId::DeleteIcon:
            return MenuAction::DeleteIcon;
        case DockActionId::IconSettings:
            return MenuAction::IconSettings;
        case DockActionId::DockSettings:
            return MenuAction::DockSettings;
        case DockActionId::HideDock:
            return MenuAction::HideDock;
        case DockActionId::LaunchPad:
            return MenuAction::LaunchPad;
        case DockActionId::Quit:
            return MenuAction::QuitDock;
        case DockActionId::EmptyRecycleBin:
        case DockActionId::AddChildItem:
        case DockActionId::RemoveChildItem:
        case DockActionId::Count:
            // 这三项在原菜单里就没有图标，保持原样
            return MenuAction::Count;
    }
    return MenuAction::Count;
}

QIcon DockWindow::actionIcon(MenuAction action) const
{
    return menuIcon(action, menuTextColor(d->m_skinManager.skin()), devicePixelRatioF());
}

// ---- 系统动作的命令入口：实现都在 DockSystemActions ----

bool DockWindow::syncAutoStart(QString* error)
{
    return d->m_systemActions.syncAutoStart(error);
}

bool DockWindow::restoreHiddenDesktopIcons(QStringView trigger)
{
    return d->m_systemActions.restoreHiddenDesktopIcons(trigger);
}

bool DockWindow::applyDesktopIconsPreference(QStringView trigger)
{
    return d->m_systemActions.applyDesktopIconsPreference(trigger);
}

bool DockWindow::adoptInstallerOptions(QString* error)
{
    return d->m_systemActions.adoptInstallerOptions(error);
}

void DockWindow::openLaunchPadForDiagnostics()
{
    d->m_systemActions.openLaunchPadForDiagnostics();
}

void DockWindow::applyItems(QList<core::DockItem> items, bool iconsChanged)
{
    d->m_systemActions.applyItems(std::move(items), iconsChanged);
}

void DockWindow::launchItem(const core::DockItem& item, qsizetype index)
{
    d->m_systemActions.launchItem(item, index);
}

void DockWindow::openLaunchPad()
{
    d->m_systemActions.openLaunchPad();
}

void DockWindow::openAppCenterForLaunchPad()
{
    d->m_systemActions.openAppCenterForLaunchPad();
}

void DockWindow::openDockSettings()
{
    d->m_systemActions.openDockSettings();
}

void DockWindow::showPowerMenu()
{
    d->m_systemActions.showPowerMenu();
}

void DockWindow::openSystemSettings()
{
    d->m_systemActions.openSystemSettings();
}

void DockWindow::toggleDesktopIcons()
{
    d->m_systemActions.toggleDesktopIcons();
}

// ---- 皮肤应用与绘制 ----

void DockWindow::applySkin()
{
    const render::SkinSpec& skin = d->m_skinManager.skin();

    // 换皮肤必然换缓存键：setSkin() 同时清空背景与运行点图片缓存
    d->m_skinPainter.setSkin(skin);

    // 版面参数：用户在 Dock 设置里的选择优先，皮肤只提供交叉轴内边距与默认值
    const core::DockSettings& settings = d->m_model.settings();
    dock::DockLayout::Metrics metrics;
    metrics.iconSize = settings.iconSize;
    // -1 表示跟随皮肤（皮肤里给的是设计值，用户没改过就沿用）
    metrics.spacing = settings.iconSpacing >= 0 ? settings.iconSpacing : skin.metrics.iconSpacing;
    metrics.horizontalPadding =
        settings.mainAxisPadding >= 0 ? settings.mainAxisPadding : skin.metrics.mainAxisPadding;
    metrics.verticalPadding = skin.metrics.crossAxisPadding;
    metrics.magnifyScale = 1.0 + static_cast<qreal>(settings.magnifyPercent) / 100.0;
    d->m_layout = dock::DockLayout(metrics);
    d->m_layout.setOrientation(dock::DockLayout::orientationFor(dockEdge()));
    // 分隔符比图标窄：哪些下标是分隔符要告诉布局，否则它按整格宽度算几何
    d->m_layout.setDividerIndexes(dividerIndexes());

    // 预览条与启动台跟随换色
    d->m_thumbnail.setSkin(skin);
    d->m_launchPad.setSkin(skin);
    d->m_launchPad.setDockEdge(dockEdge());

    // 文件夹子菜单可能正开着：只换配色，不打断用户的菜单操作
    if (d->m_folderMenu != nullptr)
    {
        d->m_folderMenu->setSkin(skin);
    }

    // 亚克力只在窗口可见时设置：winId() 会强制创建原生窗口
    if (isVisible())
    {
        applyBackdrop();
    }

    // 版面参数（图标边长 / 间距 / 两侧内边距 / 放大倍率 / 停靠边）没变时不必重算几何：
    // 透明度档位与纯配色热加载都走这条便宜路径。停靠边必须纳入比较，否则在设置里改
    // 「停靠位置」只会换布局方向、窗口还留在旧的屏幕边上；放大倍率也要比，否则
    // 新的放大档位没有预热，首次悬停会在绘制路径里解析图标
    const bool layoutUnchanged =
        d->m_layoutMetricsValid && d->m_layoutMetrics.iconSize == metrics.iconSize &&
        d->m_layoutMetrics.spacing == metrics.spacing &&
        d->m_layoutMetrics.horizontalPadding == metrics.horizontalPadding &&
        d->m_layoutMetrics.verticalPadding == metrics.verticalPadding &&
        qFuzzyCompare(d->m_layoutMetrics.magnifyScale, metrics.magnifyScale) &&
        d->m_layoutEdge == dockEdge();
    // m_layoutMetrics 只用于「版面是否变化」的比较：m_layout 上面已经换成新参数，
    // 预热读的是 m_layout::contentHeight()，不会再用到上一版内边距
    d->m_layoutMetrics = metrics;
    d->m_layoutMetricsValid = true;
    d->m_layoutEdge = dockEdge();
    if (layoutUnchanged)
    {
        // setSkin() 已清空背景缓存：在绘制路径之外重新合成一次（按量化长度，
        // 与逐帧增长的绘制路径同一口径），再按当前放大强度重算本帧布局
        warmBackgroundForFrame(d->m_visibleRect.isEmpty() ? rect() : d->m_visibleRect);
        updateMagnifyFrame();
    }
    else
    {
        // 内边距变了，窗口尺寸与图标矩形都要重算（内部会预热图标与背景位图）
        updateScreenGeometry();
    }
    // 皮肤转发给宿主：小部件窗口由宿主进程创建，dock 只负责把「哪套皮肤 + 用户覆盖值」告诉它
    pushSkinToHost();
    update();
    // 皮肤加载失败会被 SkinManager 静默退回 Default：这里补一条一次性提示，
    // 否则用户只会看到「换了皮肤没反应」，日志里才有原因
    const QString skinError = d->m_skinManager.lastError();
    if (!skinError.isEmpty() && !d->m_skinErrorShown)
    {
        d->m_skinErrorShown = true;
        showTransientHint(tr("皮肤加载失败：%1，已退回默认皮肤").arg(skinError));
    }
}

QSet<qsizetype> DockWindow::dividerIndexes() const
{
    QSet<qsizetype> indexes;
    const QList<core::DockItem>& items = d->m_model.items();
    for (qsizetype index = 0; index < items.size(); ++index)
    {
        if (core::traitsOf(items.at(index).itemClass).paintsAsDivider)
        {
            indexes.insert(index);
        }
    }
    return indexes;
}

void DockWindow::applyBackdrop()
{
    if (!isVisible())
    {
        return;
    }

    const qintptr handle = static_cast<qintptr>(winId());
    // 亚克力是可选效果：enableAcrylic() 内部按系统能力依次尝试 DWM 系统背景与
    // SetWindowCompositionAttribute 回退，失败返回 false 时静默退回纯色半透明
    if (d->m_skinManager.skin().backdrop == render::BackdropKind::Acrylic)
    {
        if (!win::WindowBackdrop::enableAcrylic(handle))
        {
            qCInfo(lcDock) << "acrylic backdrop unavailable, falling back to skin colors";
        }
        return;
    }
    win::WindowBackdrop::disable(handle);
}

void DockWindow::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)  // 透明窗口每次整块重绘，忽略局部区域

    // 帧节奏的起点：requestFrameRepaint() 按「距上一帧多久」决定下一帧何时画
    d->m_frames.markPainted();

    // 帧成本只喂给帧率自适应：读一次单调时钟即可，不分配、不格式化
    QElapsedTimer frameClock;
    frameClock.start();

    // 下面这套探针只在 mydock.paint 调试日志开启时才记录与输出，平时不做任何格式化
    d->m_frameProbe.beginFrame();

    {
        // 独立作用域：QPainter 析构（end）也计入本帧耗时
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        // 本帧的绘制输入：几何与悬停 / 拖动状态都填进复用同一份缓冲的快照，
        // 绘制器只读它，不反查窗口
        DockItemPainter::FrameState& frame = d->m_frameState;
        const QRect frameRect = rect();
        const bool horizontal = d->m_layout.orientation() == Qt::Horizontal;
        frame.frameRect = frameRect;
        frame.quantizedMainLength =
            quantizedBackgroundLength(horizontal ? frameRect.width() : frameRect.height());
        frame.edge = dockEdge();
        frame.devicePixelRatio = devicePixelRatioF();
        frame.itemCount = itemCount();
        frame.hoverIndex = d->m_hoverIndex;
        frame.dragging = d->m_dragging;
        frame.pressIndex = d->m_pressIndex;
        frame.pressPosition = d->m_pressPosition;
        frame.dragCursorMain = d->m_dragCursorMain;
        frame.frameLeadingShift = d->m_frameLeadingShift;
        frame.slotStride = dropSlotStride();
        // 运行态按条目快照成布尔数组：绘制期间不再回调窗口，也不重复查运行集合；
        // 不画运行点时整体填 false，绘制器按「全部未运行」处理
        const bool showRunDot = d->m_model.settings().showRunDot;
        frame.runningFlags.resize(frame.itemCount);
        for (qsizetype index = 0; index < frame.itemCount; ++index)
        {
            frame.runningFlags[index] = showRunDot && isItemRunning(d->m_model.items().at(index));
        }
        d->m_itemPainter.paint(painter, d->m_frameLayout, frame);
    }

    // 帧率自适应：只在让位动画期间采样，连续超预算时 notePaintCost() 会降一档
    notePaintCost(static_cast<qint32>(frameClock.nsecsElapsed() / 1000000));
    // 采样写入探针的预分配缓冲：这次调用本身不分配、不写 IO，批量输出在定时器里完成
    d->m_frameProbe.endFrame();
}

void DockWindow::warmIconCache()
{
    // 预热只碰图标位图缓存与图标解析器，这两份状态和预热档位都由绘制器持有，
    // 这里只补上窗口当前的像素比
    d->m_itemPainter.warmIconCache(devicePixelRatioF());
}

}  // namespace my_dock::ui
