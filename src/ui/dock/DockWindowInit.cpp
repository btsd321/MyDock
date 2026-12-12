/**
 * @file   DockWindowInit.cpp
 * @brief  DockWindow 的构造期初始化：协作对象、信号接线、唤出轮询与系统监听。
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
/**
 * @brief 建协作对象并接上它们的基础信号（工作区、拖放、帧节奏、宿主与热键）。
 */
void DockWindow::initControllers()
{
    // 工作区预留释放后统一重算屏幕几何：隐藏路径与设置路径共用这一个出口
    connect(&d->m_workArea, &DockWorkAreaController::released, this,
            &DockWindow::updateScreenGeometry);

    // 拖放控制器：布局几何、重绘与自动隐藏状态机都通过回调交给窗口，控制器本身不依赖窗口
    d->m_drop.configure({[this]()
                         {
                             return itemCount();
                         },
                         [this]()
                         {
                             return dropSlotStride();
                         },
                         [this]()
                         {
                             update();
                         },
                         [this]()
                         {
                             updateScreenGeometry();
                         },
                         [this](bool active)
                         {
                             d->m_visibility.setExternalDragActive(active);
                         }});

    // 帧节奏：动画期间的重绘请求合并到单次定时器上，绘制频率才等于所选帧率；
    // 节拍变化时要同时下发给让位动画、悬停放大与启动台，否则它们还按旧节拍推进。
    // 必须装在 applySkin() 之前：它内部的几何重算会走 updateMagnifyFrame() → 请求重绘
    d->m_frames.configure(
        [this]()
        {
            update();
        },
        [this](qint32 fps, qint32 intervalMs)
        {
            d->m_drop.animation().timer().setInterval(intervalMs);
            // 悬停放大同样是软件绘制：节拍一起跟随，否则选 30 帧时仍按 5ms 重画
            d->m_magnify.setFrameIntervalMs(intervalMs);
            // 启动台窗口可能还没建：控制器先存下，建窗时补下发
            d->m_launchPad.setRenderFps(fps);
        });
    // 小部件宿主与全局热键：构造只建对象（WidgetHostSupervisor 由 m_widgetHost 持有，
    // 它不读文件、不起进程），真正的 start() / RegisterHotKey 推迟到首次 showEvent，
    // 避免构造期占用系统级资源
    connectHostSignals();
    d->m_hotkeys.reset(new win::GlobalHotkey(this));
    connect(d->m_hotkeys.data(), &win::GlobalHotkey::activated, this,
            &DockWindow::onHotkeyActivated);
}

/**
 * @brief 接上各控制器与定时器的信号：滑动、可见性、设置保存、提示、预览与启动台。
 */
void DockWindow::wireControllerSignals()
{
    // 自动隐藏：离开后延迟隐藏，隐藏态轮询光标以唤出
    d->m_slide.setTargetObject(this);
    d->m_slide.setPropertyName("pos");
    d->m_slide.setDuration(kSlideDurationMs);
    d->m_slide.setEasingCurve(QEasingCurve::OutCubic);

    // 延迟来自设置（默认 450ms）；applySettings() 在用户改设置后会同步更新
    d->m_visibility.setHideDelayMs(d->m_model.settings().hideDelayMs);

    // 设置改动的落盘防抖：300ms 内的连续改动只写一次
    d->m_settingsSaveTimer.setSingleShot(true);
    d->m_settingsSaveTimer.setInterval(300);
    connect(&d->m_settingsSaveTimer, &QTimer::timeout, this,
            [this]()
            {
                QString error;
                if (!d->m_model.save(&error))
                {
                    qCWarning(lcDock) << "save dock settings failed:" << error;
                }
            });
    connect(&d->m_visibility, &DockVisibilityController::hideTimerFired, this,
            &DockWindow::hideDock);

    // 图标名提示延迟显示：扫过图标时不弹提示（省掉每次悬停切换建/移 tooltip 的开销），
    // 停在同一图标上超过 kTipDelayMs 才显示
    d->m_tipTimer.setSingleShot(true);
    d->m_tipTimer.setInterval(kTipDelayMs);
    connect(&d->m_tipTimer, &QTimer::timeout, this, &DockWindow::showHoverTip);

    // 预览条存续轮询：只在预览可见期间跑，判断光标是否已经离开 dock 与预览条
    d->m_previewTimer.setInterval(kPreviewPollMs);
    connect(&d->m_previewTimer, &QTimer::timeout, this, &DockWindow::pollPreviewHover);
    // 点中预览条里的缩略图：把对应窗口提到前台再收起预览（预览自己不做激活）
    connect(&d->m_thumbnail, &ThumbnailView::slotActivated, this,
            &DockWindow::activatePreviewWindow);

    // 启动台关闭后恢复自动隐藏：closed() 在 closeEvent 里发出，此时窗口还没真正隐藏，
    // 推迟一轮事件循环再判断 isActive()，否则新排的隐藏会被占用判断吞掉
    connect(&d->m_launchPad, &LaunchPadController::entriesChanged, this,
            [this]()
            {
                // 条目增删改期间启动台是占用态，会把隐藏请求吞掉；改完补排一次
                if (!underMouse())
                {
                    scheduleHide();
                }
            });
    // 启动台的「添加图标」复用应用中心的添加窗口：选中的条目写进启动台而不是 dock
    connect(&d->m_launchPad, &LaunchPadController::addIconRequested, this,
            &DockWindow::openAppCenterForLaunchPad);

    connect(&d->m_launchPad, &LaunchPadController::closed, this,
            [this]()
            {
                QTimer::singleShot(0, this,
                                   [this]()
                                   {
                                       if (!underMouse())
                                       {
                                           scheduleHide();
                                       }
                                   });
            });

    // 外部文件拖入：统一交给 UrlDropHandler（它装在本窗口上做事件过滤器）。
    // 进入 / 离开、拖动位置与松手路径都走信号，窗口自己的 dragEnterEvent / dropEvent
    // 已删除——否则两套判定会重叠，而过滤器还会把事件拦掉，留下永远不执行的死分支
    d->m_dropHandler = new UrlDropHandler(this, this);
    connect(d->m_dropHandler, &UrlDropHandler::dragActiveChanged, this,
            &DockWindow::onExternalDragActiveChanged);
    connect(d->m_dropHandler, &UrlDropHandler::dragMoved, this, &DockWindow::onExternalDragMoved);
    connect(d->m_dropHandler, &UrlDropHandler::pathsDropped, this, &DockWindow::onPathsDropped);

    // 让位动画的步进跟随「绘制帧率」设置（30/60/90/120），只在有拖入状态或动画没收敛时运行
    applyFrameRate(d->m_model.settings().renderFps);
    d->m_drop.animation().timer().setSingleShot(false);
    connect(&d->m_drop.animation().timer(), &QTimer::timeout, this,
            &DockWindow::advanceDropAnimation);

    // 悬停放大的弹簧动画：光标位置与放大强度任一未收敛时，动画器每 5ms 发一次 updated()，
    // 这里重算本帧布局与窗口几何；静止时它自己停表，不占 CPU
    connect(&d->m_magnify, &MagnifyAnimator::updated, this, &DockWindow::updateMagnifyFrame);
    // 滑入动画结束后再放行放大：动画期间逐帧 setGeometry 会与位置动画抢同一个属性
    connect(&d->m_slide, &QPropertyAnimation::finished, this, &DockWindow::resumeMagnify);
}

/**
 * @brief 建显示器变化信号与贴边唤出轮询（隐藏态唤出、离开即收起、全屏让位）。
 */
void DockWindow::initRevealTimer()
{
    // 显示器增删或窗口跨屏时重新计算几何
    connect(qGuiApp, &QGuiApplication::screenAdded, this,
            [this](QScreen*)
            {
                updateScreenGeometry();
            });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this,
            [this](QScreen*)
            {
                updateScreenGeometry();
            });

    d->m_revealTimer.setInterval(kRevealPollMs);
    connect(&d->m_revealTimer, &QTimer::timeout, this,
            [this]()
            {
                // 这一支轮询同时管两件事：隐藏态的贴边唤出，以及「贴边唤出后光标离开就收起」。
                // 只靠 leaveEvent 不够：贴边唤出时光标在屏幕边上、并不在 dock 上，
                // 之后挪走也不会产生 leave，dock 会一直挂在桌面上。
                // 启动台与文件夹子菜单打开时不参与：它们自身占屏，收起 dock 会把面板留下
                if (d->m_launchPad.isActive() || d->m_folderMenu != nullptr)
                {
                    return;
                }
                const QPoint cursor = QCursor::pos();
                if (d->m_visibility.isHidden())
                {
                    // 免打扰期间不自动唤出：否则「隐藏Dock」等于没生效；
                    // 滑出动画还没结束也不唤出，否则会从半路把窗口拉回去
                    if (!d->m_visibility.isDoNotDisturb() &&
                        d->m_slide.state() != QAbstractAnimation::Running &&
                        dock::AutoHide::shouldReveal(cursor, d->m_revealArea, dockEdge(),
                                                     fullscreenAppFocused()))
                    {
                        showDock();
                        // 记录来源：只有贴边唤出的 dock 才由本定时器负责「离开就收起」，
                        // 热键 / 菜单 / 二次启动唤出的由用户自己掌握
                        d->m_edgeRevealed = true;
                    }
                    return;
                }
                if (!d->m_edgeRevealed)
                {
                    return;
                }
                // 前台切到全屏应用（游戏启动、全屏视频开始播放）：贴边唤出的 dock 让开，
                // 不要压在用户正在操作的画面上
                if (fullscreenAppFocused())
                {
                    if (!d->m_visibility.isHidePending())
                    {
                        scheduleHide();
                    }
                    return;
                }
                // 保持区 = 当前窗口矩形 ∪ 唤出条带（贴边不动时光标就停在条带里，不在 dock 上）。
                // 用实时几何而不是静止矩形：悬停放大时窗口比静止矩形更大，只看静止矩形会在
                // 光标还压在放大后的边缘时就把 dock 收走
                const bool keepAlive =
                    dock::AutoHide::isInKeepAliveZone(cursor, QRect(pos(), size()), d->m_revealArea,
                                                      dockEdge()) ||
                    cursorOverPreview();
                if (keepAlive)
                {
                    cancelHide();
                    return;
                }
                // 只在没有待执行隐藏时排一次：每次 tick 都 start() 会让延迟隐藏永远等不到
                if (!d->m_visibility.isHidePending())
                {
                    scheduleHide();
                }
            });
}

/**
 * @brief 按配置里的条目类型启动运行指示与回收站监听（没有对应条目就不占系统资源）。
 */
void DockWindow::startSystemMonitors()
{
    // 运行指示：监听可切换窗口变化，驱动固定 App 条目的指示点绘制
    // %SystemRoot% 路径键：系统工具（notepad/mspaint）Win11 下进程在 WindowsApps，
    // 完整路径对不上；只对 %SystemRoot% 下的目标按文件名兜底，其他目录不做文件名匹配
    d->m_systemRootKey =
        core::processPathKey(QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot")));
    connect(&d->m_runningApps, &win::RunningAppsMonitor::processesChanged, this,
            &DockWindow::updateRunningState);
    const bool hasApp = std::any_of(d->m_model.items().cbegin(), d->m_model.items().cend(),
                                    [](const core::DockItem& item)
                                    {
                                        return core::traitsOf(item.itemClass).runningIndicator;
                                    });
    if (hasApp)
    {
        QString runningError;
        if (!d->m_runningApps.start(&runningError))
        {
            qCWarning(lcDock) << "running apps monitor failed:" << runningError;
        }
    }

    // 回收站监听：只有配置里放了回收站条目才注册外壳通知，避免无谓的系统资源占用。
    // 空 / 满状态只影响右键菜单项（清空可用性），图标不再双帧切换。
    const bool hasRecycle =
        std::any_of(d->m_model.items().cbegin(), d->m_model.items().cend(),
                    [](const core::DockItem& item)
                    {
                        return core::traitsOf(item.itemClass).needsRecycleMonitor;
                    });
    if (hasRecycle)
    {
        QString monitorError;
        if (!d->m_recycleBin.start(&monitorError))
        {
            qCWarning(lcDock) << "recycle bin monitor failed:" << monitorError;
        }
    }
}
}  // namespace my_dock::ui
