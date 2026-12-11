/**
 * @file   DockWindow.cpp
 * @brief  Dock 主窗口实现：配置加载、图标绘制、悬停与启动。
 *
 * @details
 * 窗口在构造时加载配置并按条目数量算出宽度，绘制时按 DockLayout 给出的矩形
 * 逐个贴图标。鼠标命中同样走 DockLayout，保证「看到的」和「点到的」一致。
 *
 * @note
 * - 透明窗口依赖分层窗口（Qt 在 WA_TranslucentBackground 下自动处理），
 *   不要再用 Win32 直接改窗口样式，否则与 Qt 的窗口管理冲突。
 * - 图标来自系统 shell，不打包任何第三方皮肤素材。
 * - 配色、内边距与运行点样式来自 render::SkinManager，绘制交给 render::SkinPainter：
 *   paintEvent 只贴 SkinPainter 预合成的背景位图，绘制路径里不读图、不合成。
 * - 小部件宿主（`widgets::WidgetHostSupervisor`）与全局热键（`win::GlobalHotkey`）只由
 *   菜单 / 快捷键槽驱动，`paintEvent`、悬停与布局路径一律不调用它们的命令入口，
 *   否则会在绘制回调里排队等套接字响应或引发事件风暴。
 * - 窗口预览的存续由保活带 + 预览条自身矩形判定（见 `cursorOverPreview()`），
 *   点击缩略图经 `win::activateWindow()` 激活目标窗口：`ui` 层只拿 quintptr 句柄，
 *   不直接 include windows.h。
 *
 * @warning paintEvent 内禁止创建 QPixmap / QFileIconProvider 等重对象，
 *          图标与字体走缓存，避免每帧触发 shell 调用。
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
/**
 * @brief 建协作对象并接上它们的基础信号（工作区、拖放、帧节奏、宿主与热键）。
 */
void DockWindow::initControllers()
{
    // 工作区预留释放后统一重算屏幕几何：隐藏路径与设置路径共用这一个出口
    connect(&m_workArea, &DockWorkAreaController::released, this,
            &DockWindow::updateScreenGeometry);

    // 拖放控制器：布局几何、重绘与自动隐藏状态机都通过回调交给窗口，控制器本身不依赖窗口
    m_drop.configure({[this]()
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
                          m_visibility.setExternalDragActive(active);
                      }});

    // 帧节奏：动画期间的重绘请求合并到单次定时器上，绘制频率才等于所选帧率；
    // 节拍变化时要同时下发给让位动画、悬停放大与启动台，否则它们还按旧节拍推进。
    // 必须装在 applySkin() 之前：它内部的几何重算会走 updateMagnifyFrame() → 请求重绘
    m_frames.configure(
        [this]()
        {
            update();
        },
        [this](qint32 fps, qint32 intervalMs)
        {
            m_drop.animation().timer().setInterval(intervalMs);
            // 悬停放大同样是软件绘制：节拍一起跟随，否则选 30 帧时仍按 5ms 重画
            m_magnify.setFrameIntervalMs(intervalMs);
            // 启动台窗口可能还没建：控制器先存下，建窗时补下发
            m_launchPad.setRenderFps(fps);
        });
    // 小部件宿主与全局热键：构造只建对象（WidgetHostSupervisor 由 m_widgetHost 持有，
    // 它不读文件、不起进程），真正的 start() / RegisterHotKey 推迟到首次 showEvent，
    // 避免构造期占用系统级资源
    connectHostSignals();
    m_hotkeys.reset(new win::GlobalHotkey(this));
    connect(m_hotkeys.data(), &win::GlobalHotkey::activated, this, &DockWindow::onHotkeyActivated);
}

/**
 * @brief 接上各控制器与定时器的信号：滑动、可见性、设置保存、提示、预览与启动台。
 */
void DockWindow::wireControllerSignals()
{
    // 自动隐藏：离开后延迟隐藏，隐藏态轮询光标以唤出
    m_slide.setTargetObject(this);
    m_slide.setPropertyName("pos");
    m_slide.setDuration(kSlideDurationMs);
    m_slide.setEasingCurve(QEasingCurve::OutCubic);

    // 延迟来自设置（默认 450ms）；applySettings() 在用户改设置后会同步更新
    m_visibility.setHideDelayMs(m_model.settings().hideDelayMs);

    // 设置改动的落盘防抖：300ms 内的连续改动只写一次
    m_settingsSaveTimer.setSingleShot(true);
    m_settingsSaveTimer.setInterval(300);
    connect(&m_settingsSaveTimer, &QTimer::timeout, this,
            [this]()
            {
                QString error;
                if (!m_model.save(&error))
                {
                    qCWarning(lcDock) << "save dock settings failed:" << error;
                }
            });
    connect(&m_visibility, &DockVisibilityController::hideTimerFired, this, &DockWindow::hideDock);

    // 图标名提示延迟显示：扫过图标时不弹提示（省掉每次悬停切换建/移 tooltip 的开销），
    // 停在同一图标上超过 kTipDelayMs 才显示
    m_tipTimer.setSingleShot(true);
    m_tipTimer.setInterval(kTipDelayMs);
    connect(&m_tipTimer, &QTimer::timeout, this, &DockWindow::showHoverTip);

    // 预览条存续轮询：只在预览可见期间跑，判断光标是否已经离开 dock 与预览条
    m_previewTimer.setInterval(kPreviewPollMs);
    connect(&m_previewTimer, &QTimer::timeout, this, &DockWindow::pollPreviewHover);
    // 点中预览条里的缩略图：把对应窗口提到前台再收起预览（预览自己不做激活）
    connect(&m_thumbnail, &ThumbnailView::slotActivated, this, &DockWindow::activatePreviewWindow);

    // 启动台关闭后恢复自动隐藏：closed() 在 closeEvent 里发出，此时窗口还没真正隐藏，
    // 推迟一轮事件循环再判断 isActive()，否则新排的隐藏会被占用判断吞掉
    connect(&m_launchPad, &LaunchPadController::entriesChanged, this,
            [this]()
            {
                // 条目增删改期间启动台是占用态，会把隐藏请求吞掉；改完补排一次
                if (!underMouse())
                {
                    scheduleHide();
                }
            });
    // 启动台的「添加图标」复用应用中心的添加窗口：选中的条目写进启动台而不是 dock
    connect(&m_launchPad, &LaunchPadController::addIconRequested, this,
            &DockWindow::openAppCenterForLaunchPad);

    connect(&m_launchPad, &LaunchPadController::closed, this,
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
    m_dropHandler = new UrlDropHandler(this, this);
    connect(m_dropHandler, &UrlDropHandler::dragActiveChanged, this,
            &DockWindow::onExternalDragActiveChanged);
    connect(m_dropHandler, &UrlDropHandler::dragMoved, this, &DockWindow::onExternalDragMoved);
    connect(m_dropHandler, &UrlDropHandler::pathsDropped, this, &DockWindow::onPathsDropped);

    // 让位动画的步进跟随「绘制帧率」设置（30/60/90/120），只在有拖入状态或动画没收敛时运行
    applyFrameRate(m_model.settings().renderFps);
    m_drop.animation().timer().setSingleShot(false);
    connect(&m_drop.animation().timer(), &QTimer::timeout, this, &DockWindow::advanceDropAnimation);

    // 悬停放大的弹簧动画：光标位置与放大强度任一未收敛时，动画器每 5ms 发一次 updated()，
    // 这里重算本帧布局与窗口几何；静止时它自己停表，不占 CPU
    connect(&m_magnify, &MagnifyAnimator::updated, this, &DockWindow::updateMagnifyFrame);
    // 滑入动画结束后再放行放大：动画期间逐帧 setGeometry 会与位置动画抢同一个属性
    connect(&m_slide, &QPropertyAnimation::finished, this, &DockWindow::resumeMagnify);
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

    m_revealTimer.setInterval(kRevealPollMs);
    connect(&m_revealTimer, &QTimer::timeout, this,
            [this]()
            {
                // 这一支轮询同时管两件事：隐藏态的贴边唤出，以及「贴边唤出后光标离开就收起」。
                // 只靠 leaveEvent 不够：贴边唤出时光标在屏幕边上、并不在 dock 上，
                // 之后挪走也不会产生 leave，dock 会一直挂在桌面上。
                // 启动台与文件夹子菜单打开时不参与：它们自身占屏，收起 dock 会把面板留下
                if (m_launchPad.isActive() || m_folderMenu != nullptr)
                {
                    return;
                }
                const QPoint cursor = QCursor::pos();
                if (m_visibility.isHidden())
                {
                    // 免打扰期间不自动唤出：否则「隐藏Dock」等于没生效；
                    // 滑出动画还没结束也不唤出，否则会从半路把窗口拉回去
                    if (!m_visibility.isDoNotDisturb() &&
                        m_slide.state() != QAbstractAnimation::Running &&
                        dock::AutoHide::shouldReveal(cursor, m_revealArea, dockEdge(),
                                                     fullscreenAppFocused()))
                    {
                        showDock();
                        // 记录来源：只有贴边唤出的 dock 才由本定时器负责「离开就收起」，
                        // 热键 / 菜单 / 二次启动唤出的由用户自己掌握
                        m_edgeRevealed = true;
                    }
                    return;
                }
                if (!m_edgeRevealed)
                {
                    return;
                }
                // 前台切到全屏应用（游戏启动、全屏视频开始播放）：贴边唤出的 dock 让开，
                // 不要压在用户正在操作的画面上
                if (fullscreenAppFocused())
                {
                    if (!m_visibility.isHidePending())
                    {
                        scheduleHide();
                    }
                    return;
                }
                // 保持区 = 当前窗口矩形 ∪ 唤出条带（贴边不动时光标就停在条带里，不在 dock 上）。
                // 用实时几何而不是静止矩形：悬停放大时窗口比静止矩形更大，只看静止矩形会在
                // 光标还压在放大后的边缘时就把 dock 收走
                const bool keepAlive =
                    dock::AutoHide::isInKeepAliveZone(cursor, QRect(pos(), size()), m_revealArea,
                                                      dockEdge()) ||
                    cursorOverPreview();
                if (keepAlive)
                {
                    cancelHide();
                    return;
                }
                // 只在没有待执行隐藏时排一次：每次 tick 都 start() 会让延迟隐藏永远等不到
                if (!m_visibility.isHidePending())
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
    m_systemRootKey =
        core::processPathKey(QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot")));
    connect(&m_runningApps, &win::RunningAppsMonitor::processesChanged, this,
            &DockWindow::updateRunningState);
    const bool hasApp = std::any_of(m_model.items().cbegin(), m_model.items().cend(),
                                    [](const core::DockItem& item)
                                    {
                                        return core::traitsOf(item.itemClass).runningIndicator;
                                    });
    if (hasApp)
    {
        QString runningError;
        if (!m_runningApps.start(&runningError))
        {
            qCWarning(lcDock) << "running apps monitor failed:" << runningError;
        }
    }

    // 回收站监听：只有配置里放了回收站条目才注册外壳通知，避免无谓的系统资源占用。
    // 空 / 满状态只影响右键菜单项（清空可用性），图标不再双帧切换。
    const bool hasRecycle =
        std::any_of(m_model.items().cbegin(), m_model.items().cend(),
                    [](const core::DockItem& item)
                    {
                        return core::traitsOf(item.itemClass).needsRecycleMonitor;
                    });
    if (hasRecycle)
    {
        QString monitorError;
        if (!m_recycleBin.start(&monitorError))
        {
            qCWarning(lcDock) << "recycle bin monitor failed:" << monitorError;
        }
    }
}

DockWindow::DockWindow(QWidget* parent)
    : QWidget(parent), m_iconCache(m_iconLoader), m_desktopIcons(sessionScopedDesktopIconsOps())
{
    initWindowFlags();
    initControllers();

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
            dock::hitIndexAt(m_layout, m_frameLayout, m_frameLeadingShift,
                             event->position().toPoint(), itemCount(), isDragGeometry());
        // 分隔符也允许按住拖动：它同样参与排序，不能成为拖不动的死块
        if (index >= 0 && index < itemCount())
        {
            m_pressIndex = index;
            m_pressPosition = event->position().toPoint();
            m_dragging = false;
            // 抓取鼠标：拖到窗口外松手时仍能收到 release，避免状态卡死
            grabMouse();
            m_mouseGrabbed = true;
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
    m_cursorMain = m_layout.mainAxis(localPosition);
    // 放大用指针的**屏幕坐标**：窗口悬停变长后局部坐标会整体漂移，用它反推峰值会偏一个
    // leading，并与绘制 / 命中的坐标系不一致（见 magnifyCursorValue）
    m_lastPointerGlobal = mapToGlobal(localPosition);
    m_magnifyPointerValid = true;
    updateHover(dock::hitIndexAt(m_layout, m_frameLayout, m_frameLeadingShift, localPosition,
                                 itemCount(), isDragGeometry()));
    if (!magnifyBlocked())
    {
        // 逐帧跟随光标：弹簧平滑后的位置喂给放大内核，相邻图标的倍率因此连续变化。
        // 顺便把强度拉满：拖拽 / 滑入结束后的第一次移动就能把放大状态自愈回来
        updateMagnifyCursor();
        m_magnify.setAmount(1.0);
    }

    if ((event->buttons() & Qt::LeftButton) && m_pressIndex >= 0)
    {
        const QPoint current = event->position().toPoint();
        if (!m_dragging && (current - m_pressPosition).manhattanLength() >=
                               QGuiApplication::styleHints()->startDragDistance())
        {
            m_dragging = true;
            m_dragTarget = m_pressIndex;
            m_dragCursorMain = m_cursorMain;
            // 拖拽期间不放大：让位平移与放大位移叠加会让被拖图标与邻居一起错位
            freezeMagnify();
            beginDragShift();
        }
        if (m_dragging)
        {
            // 拖动期间只记落点、不改数据顺序：绘制层按落点把邻居缓动到新格子，
            // 松手时（mouseReleaseEvent）才真正 moveItem + 落盘
            const qsizetype target = m_layout.nearestIndex(m_cursorMain, count);
            if (target >= 0 && target != m_dragTarget)
            {
                m_dragTarget = target;
                refreshDragOffsetTargets();
            }
            m_dragCursorMain = m_cursorMain;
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

    const bool wasDragging = m_dragging;
    const qsizetype dragFrom = m_pressIndex;
    const qsizetype dragTarget = m_dragTarget;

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
        dock::hitIndexAt(m_layout, m_frameLayout, m_frameLeadingShift, event->position().toPoint(),
                         itemCount(), isDragGeometry());
    if (index >= 0 && index < count)
    {
        const core::DockItem& item = m_model.items().at(index);
        if (core::traitsOf(item.itemClass).launchable)
        {
            launchItem(item, index);
        }
    }
}

void DockWindow::leaveEvent(QEvent* event)
{
    // 未进入拖拽就离开窗口：取消按下状态，否则会一直阻止自动隐藏
    if (!m_dragging)
    {
        endPress();
    }

    m_cursorMain = -1;
    m_tipTimer.stop();
    // 离开即把放大强度收到 0：弹簧负责过渡，窗口随之缩回静止矩形。
    // 放大用的**指针位置保留**：清掉它会让内核立刻回全 1 / 零增长，
    // 而 amount 弹簧还在衰减，收缩就变成一帧瞬跳
    m_magnify.setAmount(0.0);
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
    if (m_edgeRevealed &&
        dock::AutoHide::isInKeepAliveZone(QCursor::pos(), m_visibleRect, m_revealArea, dockEdge()))
    {
        cancelHide();
        return;
    }
    // 文件夹子菜单打开时不调 scheduleHide（指针移入子菜单会触发 leaveEvent）
    if (m_folderMenu == nullptr)
    {
        scheduleHide();
    }
    QWidget::leaveEvent(event);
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

void DockWindow::updateHover(qsizetype index)
{
    if (index == m_hoverIndex)
    {
        return;
    }

    m_hoverIndex = index;
    const qsizetype count = itemCount();
    if (index >= 0 && index < count)
    {
        setCursor(Qt::PointingHandCursor);
        // 提示框延迟到「停稳」再显示：扫过图标期间不建窗口
        m_tipTimer.stop();
        QToolTip::hideText();
        m_tipTimer.start();

        // 窗口预览：悬停在运行中的 App 条目上时弹出 DWM 缩略图（设置里可关）
        const core::DockItem& item = m_model.items().at(index);
        if (m_model.settings().showHoverPreview && isItemRunning(item))
        {
            const QString key = targetKey(item.target);
            const win::RunningSnapshot& snap = m_runningApps.snapshot();
            QList<QPair<quintptr, QString>> handles;
            for (const win::RunningWindow& w : snap.windows)
            {
                if (w.pathKey == key)
                {
                    handles.append({w.handle, w.title});
                }
            }
            // 预览条是独立顶层窗口，锚点必须是屏幕坐标；它同时也是保活带的起点，
            // 用户穿过图标与预览条之间的间隙时靠它算出「还该不该保留预览」。
            // 锚点交叉轴取整条 dock 条（含为放大预留的厚度），否则预览条会压住放大后的图标；
            // 停靠边一并传下去：预览条要放到 dock 外侧，否则会挡住相邻图标 / 跑出屏幕
            // 锚点取**变换后**的图标矩形：预览条要跟着放大后的图标走，否则悬停放大时
            // 预览条会明显偏到邻居那一侧
            const QRect anchorRect = m_layout.previewAnchorRect(dock::frameItemRect(
                m_layout, m_frameLayout, m_frameLeadingShift, index, itemCount()));
            const QRect anchor(mapToGlobal(anchorRect.topLeft()), anchorRect.size());
            m_thumbnail.show(handles, anchor, dockEdge());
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
        unsetCursor();
        // 光标已离开图标，但可能正穿在图标与预览条之间的间隙里：保活带内保留预览与
        // 存续轮询，否则一离开图标预览就消失，用户根本走不到预览条、点不到缩略图
        if (cursorOverPreview())
        {
            return;
        }
        hidePreview();
    }
    update();
}

QRect DockWindow::previewKeepAliveZone() const
{
    if (!m_thumbnail.isVisible() || m_previewAnchor.isEmpty())
    {
        return {};
    }
    // 预览条是独立顶层窗口：两侧矩形都必须是屏幕坐标，不能用 dock 的客户区坐标
    return dock::previewKeepAliveZone(m_previewAnchor, m_thumbnail.frameGeometry());
}

bool DockWindow::cursorOverPreview() const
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

void DockWindow::hidePreview()
{
    m_previewTimer.stop();
    m_thumbnail.hide();
    // 锚点跟着预览一起失效：保活带不能指向上一次弹过预览的图标
    m_previewAnchor = QRect();
}

void DockWindow::activatePreviewWindow(quintptr handle)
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
    m_cursorMain = -1;
    m_magnify.setAmount(0.0);
    update();
    // 光标此刻在预览条上而不在 dock 上，离开时排的隐藏已被取消，这里补排一次，
    // 否则自动隐藏开着时 dock 会一直挂在桌面上
    if (!underMouse())
    {
        scheduleHide();
    }
}

void DockWindow::pollPreviewHover()
{
    if (!m_thumbnail.isVisible())
    {
        m_previewTimer.stop();
        return;
    }
    // 停在 dock 上、保活带里或预览条上都不收起：这样用户可以从图标穿过间隙、
    // 移到预览条里挑一个窗口点开
    if (underMouse() || cursorOverPreview())
    {
        return;
    }
    hidePreview();
    // 光标从图标进入保活带时 leaveEvent() 走了 cancelHide()，用户最后没点缩略图、
    // 直接离开到桌面的话没人再排隐藏，自动隐藏的 dock 会一直钉在桌面上直到光标
    // 再进出一次。走到这里光标必不在 dock 上（underMouse() 已为 false），补排一次
    scheduleHide();
}

void DockWindow::showHoverTip()
{
    const qsizetype count = itemCount();
    if (m_hoverIndex < 0 || m_hoverIndex >= count || m_dragging || m_drop.externalDragActive() ||
        m_visibility.isContextMenuOpen() || m_model.settings().hideItemNames)
    {
        return;
    }

    // 锚点取**变换后**的矩形：放大后图标中心外移，用静止矩形会让提示框挂在邻居头上。
    // 交叉轴仍按整条厚度计算（预览 / 提示都摆在条外，不能压住放大后的图标顶部）
    const QRect iconRect = dock::frameItemRect(m_layout, m_frameLayout, m_frameLeadingShift,
                                               m_hoverIndex, itemCount());
    const QString& name = m_model.items().at(m_hoverIndex).name;
    // 右边停靠时按文字宽度估算提示框大小，由 DockLayout 把锚点整体左移：
    // 提示框只能从锚点向右下展开，贴着屏幕右边缘会被夹回并盖住图标与光标
    const qint32 tipWidth =
        (dockEdge() == Qt::RightEdge)
            ? QFontMetrics(QToolTip::font()).horizontalAdvance(name) + kTipPaddingEstimate
            : 0;
    const QPoint anchor = m_layout.toolTipAnchor(iconRect, dockEdge(), tipWidth);
    QToolTip::showText(mapToGlobal(anchor), name, this);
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
        m_lastPointerGlobal = mapToGlobal(local);
        m_magnifyPointerValid = true;
        m_cursorMain = m_layout.mainAxis(local);
        const qreal cursor =
            dock::magnifyCursorValue(m_layout, itemCount(), m_visibleRect, m_lastPointerGlobal);
        if (cursor >= 0.0)
        {
            m_magnify.snapTo(cursor, m_magnify.amount());
        }
        m_magnify.setAmount(1.0);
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
    if (!m_launchPadPrewarmScheduled)
    {
        m_launchPadPrewarmScheduled = true;
        QTimer::singleShot(1200, this,
                           [this]()
                           {
                               // 用户在延时内已经按 Alt+Q 打开了启动台：预热会直接落到可见窗口上，
                               // 跳过这一次（打开路径已经付过初始化成本）
                               if (m_launchPad.isActive())
                               {
                                   return;
                               }
                               m_launchPad.prewarm();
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
    m_skinPainter.prewarmBackground(rect(), dockEdge(), devicePixelRatioF());
    applyBackdrop();

    // 自动隐藏模式不占用工作区，否则隐藏后仍会留下一条无法使用的空白
    refreshWorkAreaReservation();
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

void DockWindow::closeEvent(QCloseEvent* event)
{
    m_workArea.release();

    // 契约 §10.4 的卸载顺序：先放开全局热键（系统级资源，进程退出前就该还回去），
    // 再让宿主正常退出（发 host.shutdown，异步；2 秒内没退出由监督者 kill），
    // 然后落盘 dock.json，最后结束事件循环。
    // shutdownHost() 立即返回、不阻塞 GUI：它的等待由监督者内部的定时器完成，
    // 宿主若真卡住，析构里的有界 waitForFinished() 会兜底结束进程，不会留下孤儿
    m_hotkeys->unregisterAll();
    m_widgetHost.supervisor().shutdownHost();
    // 壁纸辅助进程同理（只在启动台用过动态背景时才存在；没启动过为空操作）
    m_launchPad.shutdownWallpaperHost();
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

    if (m_workArea.isAttached() && m_workArea.callbackMessage() != 0)
    {
        if (msg->message == m_workArea.callbackMessage())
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
    hidePreview();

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

// ---- 小部件宿主与全局快捷键 ----

}  // namespace my_dock::ui
