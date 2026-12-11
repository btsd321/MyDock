/**
 * @file   LaunchPadWindow.cpp
 * @brief  LaunchPad 全屏网格启动器窗口的实现：生命周期、设置、滑动动画与选择导航。
 *
 * @details
 * 窗口把所有状态收敛在「过滤结果 + 滚动偏移 + 选中项」三个变量上：
 * - 过滤结果来自 `launcher::LaunchPadSource::filter()`，每次过滤词变化整体替换（当前只用空串）；
 * - 滚动偏移由内容总高与放置区域高度算出，滚轮 / PageUp / PageDown 都只改它；
 * - 选中项是过滤结果里的全局下标，键盘移动后自动把视角滚到可见位置。
 *
 * 几何（放置区域、网格、滚动条）在 `updateLayout()` 里一次算好，绘制与命中测试共用同一套
 * 矩形，保证「看到的」和「点到的」一致。
 *
 * 外部拖入（`UrlDropHandler`）只在本文件里做三件事：把屏幕坐标换成插入下标（纯几何在
 * launcher::insertionIndexFor）、推进让位动画（qreal 进度 + 跨行逐格平移，节拍由 setRenderFps()
 * 决定）、 在 paintEvent 里画出虚线占位格；accept/ignore 与 Copy 语义不在这里。
 *
 * @note
 * - 背景位图与图标位图都缓存，绘制路径只做哈希查找与贴图。
 * - Win32 调用全部在 `win::` 层（壁纸与窗口模糊），本文件不出现 `windows.h`。
 *
 * @warning 关闭只隐藏窗口，不要在这里调 `QCoreApplication::quit()`，否则会把 dock 一起退掉。
 */
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QScreen>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStyleHints>
#include <QTimer>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "core/DockSettings.hpp"
#include "launcher/LaunchPadGrid.hpp"
#include "launcher/LaunchPadLayout.hpp"
#include "launcher/LaunchPadSlide.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/PlatformNativeBridge.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

Q_LOGGING_CATEGORY(lcLaunchpad, "mydock.launcher")

namespace my_dock::ui
{
namespace
{
/**
 * @brief 是否走「窗口内 GPU 合成」的呈现方式。
 * @return 显式设置为 window、或平台插件是 windowsdcomp 时返回 true。
 * @note 测试目标跑在 minimal/offscreen 平台上，因此这里自然走像素路径。
 */
bool windowPresentationEnabled()
{
    // 显式设置优先（window / pixels 都可用于 A/B）；没设置时看平台插件：
    // 自编译的 windowsdcomp 下走窗口内 DComp 合成，真透明只在它之下成立
    const QString mode = qEnvironmentVariable("MYDOCK_PRESENT_MODE");
    if (!mode.isEmpty())
    {
        return mode.compare(QStringLiteral("window"), Qt::CaseInsensitive) == 0;
    }
    return QGuiApplication::platformName() == QLatin1String("windowsdcomp");
}
}  // namespace

LaunchPadWindow::LaunchPadWindow(QWidget* parent) : QWidget(parent), m_iconCache(m_iconLoader)
{
    initWindowFlags();
    // 分批预热的硬上界：达到上限后 warm() 返回 false，本轮立即结束
    m_iconCache.setEntryLimit(kMaxIconCacheEntries);

    // 背景取景：尺寸 / 像素比 / 设置 / 入场状态 / 重绘都由窗口注入，窗口只在回调里刷新自己
    BackdropPresenter::Callbacks backdropCallbacks;
    backdropCallbacks.logicalSize = [this]()
    {
        return size();
    };
    backdropCallbacks.devicePixelRatio = [this]()
    {
        return devicePixelRatioF();
    };
    backdropCallbacks.settings = [this]()
    {
        return settings();
    };
    backdropCallbacks.openingAnimation = [this]()
    {
        return m_slidePhase == SlidePhase::Opening;
    };
    backdropCallbacks.repaint = [this]()
    {
        update();
    };
    backdropCallbacks.applyWindowBlur = [this]()
    {
        applyWindowBlurBackdrop();
    };
    backdropCallbacks.monitorIndex = [this]()
    {
        const QScreen* current = screen();
        return current == nullptr ? 0 : win::monitorIndexAt(current->geometry().topLeft());
    };
    backdropCallbacks.refreshHz = [this]()
    {
        const QScreen* current = screen();
        return current == nullptr ? 0.0 : current->refreshRate();
    };
    backdropCallbacks.isVisible = [this]()
    {
        return isVisible();
    };
    m_backdropPresenter.setCallbacks(std::move(backdropCallbacks));

    // 背景 / 图标刷新去抖：滑杆连续拖动只解码最后一次，避免几十次全屏解码排队
    m_backgroundRefreshTimer.setSingleShot(true);
    m_backgroundRefreshTimer.setInterval(kBackgroundRefreshDelayMs);
    connect(&m_backgroundRefreshTimer, &QTimer::timeout, this,
            [this]()
            {
                // 窗口不可见时不做读盘：隐藏期间没人看背景，下次 showEvent 会重新排一次
                if (!isVisible())
                {
                    return;
                }
                m_backdropPresenter.reload();
                scheduleIconWarm();
                applyWindowBlurBackdrop();
                update();
            });

    setWindowTitle(tr("启动台"));

    // 外部拖入：accept/ignore、只接本地文件、Copy 语义都由公共处理器保证；
    // 本窗口只接三件事——位置（更新虚线占位）、状态（压掉悬停/选中/角标）、松手（发 entriesDropped）
    m_dropHandler = std::make_unique<UrlDropHandler>(this);
    connect(m_dropHandler.get(), &UrlDropHandler::dragMoved, this,
            [this](const QPoint& globalPosition)
            {
                onExternalDragMoved(globalPosition);
            });
    connect(m_dropHandler.get(), &UrlDropHandler::dragActiveChanged, this,
            [this](bool active)
            {
                onExternalDragActiveChanged(active);
            });
    connect(m_dropHandler.get(), &UrlDropHandler::pathsDropped, this,
            [this](const QStringList& paths, const QPoint& globalPosition)
            {
                onExternalPathsDropped(paths, globalPosition);
            });

    // 让位动画：默认 16ms 推进一帧（setRenderFps() 会按绘制帧率改步进），只在进度没到 0 / 1 时运行
    m_dropAnimationTimer.setInterval(kDropAnimationFrameMs);
    connect(&m_dropAnimationTimer, &QTimer::timeout, this, &LaunchPadWindow::advanceDropAnimation);
    // 30fps 的 CoarseTimer 会被 Windows 量化成 ~46.9ms（~21fps），动画必须用精确定时器
    m_slideTimer.setTimerType(Qt::PreciseTimer);
    m_dropAnimationTimer.setTimerType(Qt::PreciseTimer);
    m_slideTimer.setInterval(kSlideFrameMs);
    connect(&m_slideTimer, &QTimer::timeout, this, &LaunchPadWindow::advanceSlideAnimation);

    updateLayout();
}

LaunchPadWindow::~LaunchPadWindow() = default;

void LaunchPadWindow::initWindowFlags()
{
    // Tool 窗口不进任务栏、不进 Alt+Tab；置顶后覆盖整个屏幕（含任务栏区域）
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    // 两种呈现方式下窗口都必须是透明的：像素路径由 QPainter 画全部内容；窗口呈现方式下
    // Qt 的内容层（图标网格、滚动条）由平台插件的 DComp 承载，视频在它下面另一个 visual 里。
    // 透明属性必须在窗口创建前生效，否则 backing store 会是 RGB32、alpha 被丢弃。
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    // 需要键盘焦点（方向键导航与 Esc 关闭），因此不设 WA_ShowWithoutActivating
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    // 窗口呈现方式：视频由平台插件（windowsdcomp）的 DComp visual 提供，不在 Qt 的绘制链里；
    // Qt 只画内容层（图标网格、滚动条）
    if (windowPresentationEnabled())
    {
        m_contentOverlay = new LaunchPadContentOverlay(this);
        m_contentOverlay->setGeometry(rect());
        m_contentOverlay->show();
    }
}

void LaunchPadWindow::setSource(launcher::LaunchPadSource* source)
{
    m_source = source;
    // 设置（放置区域、图标尺寸）可能随数据源变化：先重算布局，再按新索引重建视图
    updateLayout();
    refresh();
    qCInfo(lcLaunchpad) << "source" << (source == nullptr ? "detached" : "attached");
}

launcher::LaunchPadSource* LaunchPadWindow::source() const
{
    return m_source;
}

qsizetype LaunchPadWindow::itemCount() const
{
    return m_filtered.size();
}

void LaunchPadWindow::setSkin(const render::SkinSpec& skin)
{
    // 换肤会改虚线颜色与透明度：网格缓存必须重画
    invalidateDragGridCache();
    m_skin = skin;

    update();
}

void LaunchPadWindow::showOnCursorScreen()
{
    // 退场动画中再次打开：取消待关闭，重新播入场，而不是让窗口继续滑走
    if (m_slidePhase == SlidePhase::Closing)
    {
        stopSlideAnimation();
    }
    updateScreenGeometry();
    show();
    raise();
    activateWindow();
}

void LaunchPadWindow::refresh()
{
    // refresh() 是「重新打开 / 换设置」的入口：回到顶部再排版
    m_scrollOffset = 0;
    m_wheelRemainder = 0;
    // 条目集合会被重建：外部拖入的占位下标按旧列表算的，必须作废，否则会画到错误的格子上
    resetDropPreview();
    // 设置面板改图标大小等只会走 refresh()：版面参数（格子尺寸、网格原点、实际图标边长）
    // 是 updateLayout() 算的，不重算就会出现「改了设置但网格没变」
    updateLayout();
    applyFilter(QString());
    // 背景位图与设置强相关（路径 / 模糊）：不在这里重排一次，运行中调这些参数
    // 就只有等下次 show / resize 才生效（用户看到的是「拉了滑杆没反应」）。
    // scheduleBackgroundRefresh() 是去抖的，且 reloadBackground() 有 key 缓存，
    // 连续调用不会重复解码同一张壁纸；不透明度不参与解码，只在绘制时叠加。
    scheduleBackgroundRefresh();
    applyBackdropOpacity();
}

void LaunchPadWindow::applyBackdropOpacity()
{
    // 窗口呈现方式下不透明度映射到视频层（DComp visual）的 alpha：0 = 完全透出桌面。
    // 像素路径仍由 paintContent 按同一设置画背景，不需要额外处理。
    const qint32 percent =
        qBound<qint32>(launcher::kMinBackgroundOpacity, settings().backgroundOpacity,
                       launcher::kMaxBackgroundOpacity);
    qreal opacity = qreal(percent) / qreal(launcher::kMaxBackgroundOpacity);
    m_backdropPresenter.setBackdropOpacity(opacity);
}

void LaunchPadWindow::setDockEdge(Qt::Edge edge)
{
    m_dockEdge = edge;
}

void LaunchPadWindow::setRenderFps(qint32 fps)
{
    // 档位表与吸附规则由 core 统一维护：手改配置的越界值也收敛到 30/60/90/120
    const qint32 snapped = core::snapRenderFps(fps);
    const qint32 intervalMs = qMax<qint32>(1, 1000 / snapped);
    m_slideTimer.setInterval(intervalMs);
    m_dropAnimationTimer.setInterval(intervalMs);
    // 动态背景帧率不超过绘制帧率，也不超过默认上限（全屏视频按 30fps 足够，省 CPU / GPU）
    m_backdropPresenter.setMaxFps(qMin<qint32>(snapped, wallpaper::kDefaultBackdropMaxFps));
}

void LaunchPadWindow::setBackdropPlayerFactory(BackdropPlayerFactory factory)
{
    m_backdropPresenter.setPlayerFactory(std::move(factory));
    // 换了创建函数：旧播放器与失败记录都作废，下次刷新背景时按新函数重建
    m_backdropPresenter.stop();
}

bool LaunchPadWindow::slideAnimationEnabled() const
{
#ifdef MYDOCK_TESTING
    return m_testSlideAnimationEnabled;
#else
    return true;
#endif
}

void LaunchPadWindow::startSlideAnimation(bool opening)
{
    if (!slideAnimationEnabled() || m_filtered.isEmpty())
    {
        m_slidePhase = SlidePhase::Idle;
        return;
    }

    const qsizetype count = m_filtered.size();
    // 波浪只覆盖「实际用到的列区间」：最后一排不满、或过滤后只剩几列结果时，
    // 不从第 0 列 / 网格最后一列起算，否则开头或结尾会有一段「屏幕不动但仍在屏蔽输入」的空等。
    // 首列与跨度在这里拍快照：动画期间列数若被 resize / DPI 变化改掉，
    // 逐列延迟与总时长仍按同一份口径（否则总时长会先到头：退场提前 close、入场提前放行输入）
    qint32 firstColumn = -1;
    qint32 lastColumn = -1;
    // 行宽也在起播时快照：列号由「槽位 % 行宽」算出，逐帧用实时行宽会让同一格在 resize 后
    // 跳到别的波浪位置，与下面的跨度快照对不上
    const qint32 layoutColumns = static_cast<qint32>(qMax<qsizetype>(1, m_flowColumns));
    m_slideLayoutColumns = layoutColumns;
    m_slideStartOpen.resize(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        m_slideStartOpen[index] = opening ? 0.0 : cellSlideVisibility(index);
        const qint32 column = columnOf(index, layoutColumns);
        firstColumn = (firstColumn < 0) ? column : qMin(firstColumn, column);
        lastColumn = qMax(lastColumn, column);
    }
    m_slideFirstColumn = qMax<qint32>(0, firstColumn);
    m_slideColumns = qMax<qint32>(1, lastColumn - m_slideFirstColumn + 1);
    m_slidePhase = opening ? SlidePhase::Opening : SlidePhase::Closing;
    m_slideElapsedMs = 0;
    if (opening)
    {
        // 首帧还没画出来：此刻启动时钟会让动画在真正可见前就跑掉一截，
        // 用户看到的是「闪几下直接出现在终点」。等第一次 paintEvent 再起表
        m_slidePending = true;
        m_slideTimer.stop();
    }
    else
    {
        // 退场先于入场首帧开始时（打开后立刻关）标记必须清掉，
        // 否则下一次 paintEvent 会重启动画时钟、把退场波浪倒回去
        m_slidePending = false;
        m_slideClock.restart();
        m_slideTimer.start();
    }
    update();
}

void LaunchPadWindow::advanceSlideAnimation()
{
    if (m_slidePhase == SlidePhase::Idle)
    {
        m_slideTimer.stop();
        return;
    }

    m_slideElapsedMs = m_slideClock.elapsed();
    // 总时长按起播时快照的横向跨度算，与逐列可见度同一份口径
    const qint64 total = launcher::slideTotalMs(m_slideColumns);
    if (m_slideElapsedMs >= total)
    {
        m_slideTimer.stop();
        if (m_slidePhase == SlidePhase::Closing)
        {
            // 退场播完才真正关闭：closed() 只发一次，dock 此时才恢复自动隐藏
            m_slidePhase = SlidePhase::Idle;
            m_allowClose = true;
            update();
            close();
            return;
        }
        m_slidePhase = SlidePhase::Idle;
        m_slideElapsedMs = 0;
    }
    update();
}

void LaunchPadWindow::stopSlideAnimation()
{
    m_slideTimer.stop();
    m_slidePhase = SlidePhase::Idle;
    m_slideElapsedMs = 0;
    m_slidePending = false;
    m_slideStartOpen.clear();
    m_slideFirstColumn = 0;
    m_slideColumns = 1;
    m_slideLayoutColumns = 1;
    m_allowClose = false;
}

qreal LaunchPadWindow::cellSlideVisibility(qsizetype index) const
{
    // 纯计算在 launcher::LaunchPadSlide 里（逐列延迟、缓动、退场起点都在那一处）
    launcher::SlideWaveState state;
    state.phase = m_slidePhase == SlidePhase::Opening   ? launcher::SlidePhase::Opening
                  : m_slidePhase == SlidePhase::Closing ? launcher::SlidePhase::Closing
                                                        : launcher::SlidePhase::Idle;
    state.elapsedMs = m_slideElapsedMs;
    // 跨度取起播时的快照（不是实时列数）：总时长与逐列延迟必须同一份口径
    state.columns = m_slideColumns;
    state.firstColumn = m_slideFirstColumn;
    state.cellCount = m_filtered.size();
    state.startOpen = m_slideStartOpen;
    // 波浪单位是「列」不是「条目下标」：槽位允许留空，列号必须由槽位算（见 columnOf）
    return launcher::cellSlideVisibility(state, index, columnOf(index, m_slideLayoutColumns));
}

QPoint LaunchPadWindow::cellSlideOffset(qsizetype index) const
{
    const qreal visible = cellSlideVisibility(index);
    if (visible >= 1.0)
    {
        return {};
    }

    // 从 dock 所在的边滑进来：底边 dock 从下方上滑，左边 dock 从左侧右滑
    const qreal hidden = 1.0 - visible;
    switch (m_dockEdge)
    {
        case Qt::TopEdge:
            return QPoint(0, -qRound(hidden * height()));
        case Qt::LeftEdge:
            return QPoint(-qRound(hidden * width()), 0);
        case Qt::RightEdge:
            return QPoint(qRound(hidden * width()), 0);
        case Qt::BottomEdge:
        default:
            return QPoint(0, qRound(hidden * height()));
    }
}

bool LaunchPadWindow::usesWindowPresentation() const
{
    // 呈现方式是进程级常量：读一次环境变量即可。paintEvent 每帧都会问，不能在热路径上读环境
    static const bool enabled = windowPresentationEnabled();
    return enabled;
}

void LaunchPadWindow::retryAttachWindowBackdrop()
{
    constexpr qint32 kMaxAttachAttempts = 20;
    if (m_backdropAttachAttempts >= kMaxAttachAttempts)
    {
        qCWarning(lcLaunchpad) << "windowsdcomp visual unavailable, backdrop stays on pixels";
        return;
    }
    ++m_backdropAttachAttempts;
    QTimer::singleShot(50, this,
                       [this]()
                       {
                           attachWindowBackdrop();
                       });
}

void LaunchPadWindow::prewarm()
{
    // dock 启动时就做掉首次打开要付的初始化成本：建原生窗口、算版面、重建索引并预热图标、
    // 绑定 DComp 背景层。窗口全程不显示，也不启动出帧（帧留到真正打开时再开始）
    (void)winId();
    updateScreenGeometry();
    updateLayout();
    refresh();
    // 只有窗口呈现方式才需要背景层：像素路径与没有 DComp visual 的平台取不到 visual，
    // 在这里绑定只会白白排一串短延迟重试
    if (usesWindowPresentation())
    {
        attachWindowBackdrop();
    }
    // 壁纸宿主同样要在这里预热：创建播放器、打开场景（含粒子 starttime 的逐帧预模拟）要几百
    // 毫秒，留到第一次打开会全部顶在首帧前面。这里按当前屏幕尺寸起一次，随后立刻暂停出帧：
    // 场景与共享纹理留在宿主里，真正打开时只下发一次 spec。
    QElapsedTimer backdropTimer;
    backdropTimer.start();
    m_backdropPresenter.reload();
    m_backdropPresenter.pausePlayback();
    qCInfo(lcLaunchpad) << "launchpad prewarmed:" << backdropTimer.elapsed() << "ms";
}

bool LaunchPadWindow::attachWindowBackdrop()
{
    // 视频层由平台插件（windowsdcomp）在自己的 visual 树里提供：root → [背景 visual, UI visual]。
    // 这里取出背景 visual 与它的两台设备，交给合成器挂共享纹理交换链。
    // 窗口可能还没真正创建（winId 会强制创建），插件的 DComp visual 也要等窗口建好之后才存在：
    // 取不到就短延迟重试有限次，而不是永久退回像素路径
    (void)winId();
    QWindow* handle = windowHandle();
    if (handle == nullptr)
    {
        retryAttachWindowBackdrop();
        return false;
    }
    void* visual = platformWindowResource(handle, "dcompvideovisual");
    void* device = platformWindowResource(handle, "dcompdevice");
    void* composition = platformWindowResource(handle, "dcompcompositiondevice");
    if (visual == nullptr || device == nullptr || composition == nullptr)
    {
        retryAttachWindowBackdrop();
        return false;
    }
    m_backdropAttachAttempts = 0;
    // 每次调用都重新绑定：插件每次 createBackgroundVisual() 都会新建一个 visual 并挂在
    // UI visual 之下，因此不存在「同一个 visual 重复绑定」，指针每次都不一样。
    // 重绑时 attachToVisual() 会用最近一次交付的共享纹理句柄重开，画面不会停在旧 visual 上
    const bool ok = m_backdropPresenter.attachCompositor(visual, device, composition);
    // 绑定成功才让宿主按共享纹理环交付（spec 的 Window 呈现方式）：失败时宿主继续交像素帧，
    // paintContent 仍能把视频画出来，背景不会是空的
    m_backdropPresenter.setPreferWindowPresentation(ok);
    qCInfo(lcLaunchpad) << "window backdrop attached" << ok;
    applyBackdropOpacity();
    return ok;
}

void LaunchPadWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    // 每次打开都按光标所在屏幕重新定位：多屏、缩放与任务栏状态都可能已经变化
    updateScreenGeometry();
    updateLayout();

    // 每次打开都从全量索引开始，并把键盘焦点交给窗口；
    // refresh() 内部会重建索引并预热图标（首帧要贴缓存，因此这里不推迟）
    refresh();

    // 壁纸是整屏级的读盘 + 缩放：交给去抖定时器（约 120ms），首帧先显示深色渐变，
    // 避免「窗口还没出来就已经在解码 4K 壁纸」
    scheduleBackgroundRefresh();

    if (windowPresentationEnabled())
    {
        // 窗口必须先真正创建（有 HWND 与 DComp visual）才能挂背景层；
        // 只有绑定成功时 attachWindowBackdrop() 才把宿主切到共享纹理环交付
        attachWindowBackdrop();
    }

    // 动态背景：恢复出帧并开始轮询；上次的最后一帧仍在，入场期间先显示它
    m_backdropPresenter.startPlayback();

    // 入场波浪：按 dock 所在边整体滑入，格子按「列」依次起步（同一列的图标同时出现）
    stopSlideAnimation();
    startSlideAnimation(true);

    qCInfo(lcLaunchpad) << "launchpad shown: items" << m_filtered.size();
}

void LaunchPadWindow::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // 拖动中被 hide / close / refresh 打断时状态会残留：清掉，避免下次打开还挂着"拿着图标"的样子
    m_dragActive = false;
    m_dragFrom = -1;
    m_dragTarget = -1;
    unsetCursor();
    // 外部拖入的占位与让位动画同样不能跨次残留：下次打开从「没有占位」开始
    resetDropPreview();
    // 下次打开不应该还停在批量编辑态：角标是「当前正在编辑」的信号，隐藏即结束编辑
    if (m_batchEditing)
    {
        setBatchEditing(false);
    }
    stopSlideAnimation();
    // 隐藏期间没人看背景：让辅助进程停止出帧，dock 也不再轮询
    m_backdropPresenter.pausePlayback();
}

void LaunchPadWindow::closeEvent(QCloseEvent* event)
{
    // 只是隐藏自己：Qt 不把 Qt::Tool 窗口算作「最后一个窗口」，进程不会因此退出；
    // 这里也不主动 quit()，否则 dock 会被一起退掉
    if (m_allowClose)
    {
        QWidget::closeEvent(event);
        qCInfo(lcLaunchpad) << "launchpad closed";
        emit closed();
        return;
    }
    if (m_slidePhase == SlidePhase::Closing)
    {
        // 退场动画进行中重复 close：等这一遍播完
        event->ignore();
        return;
    }
    if (slideAnimationEnabled() && !m_filtered.isEmpty())
    {
        // 先反向播放滑出，动画结束再真正 close（closed() 只发一次）
        event->ignore();
        m_allowClose = false;
        startSlideAnimation(false);
        return;
    }
    QWidget::closeEvent(event);
    qCInfo(lcLaunchpad) << "launchpad closed";
    emit closed();
}

void LaunchPadWindow::closeWithoutSlide()
{
    // 启动条目时用：用户点了图标就是要马上看到应用，不再花几百毫秒播退场波浪。
    // 已经收起时直接返回——Qt 的 close() 不看可见性、照样先送 QCloseEvent，
    // 再进来一次会让 closed() 发第二遍
    if (!isVisible())
    {
        return;
    }
    // 先停表复位——退场进行中残留的 Closing 相位会让 closeEvent 忽略这次关闭；
    // 再打开「已放行」标记，让 closeEvent 走真正的关闭分支（closed() 只发一次）
    stopSlideAnimation();
    m_allowClose = true;
    close();
    // close() 会同步走完 hideEvent → stopSlideAnimation()，放行标记不会留到下一次打开
}

void LaunchPadWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_contentOverlay != nullptr)
    {
        m_contentOverlay->setGeometry(rect());
    }
    // resizeEvent 内只做纯计算：重算几何 + 请求一次去抖刷新。
    // 读盘解码壁纸、解析 shell 图标都可能耗时几十毫秒，放在这里会让缩放卡顿
    updateLayout();
    scheduleBackgroundRefresh();
}

bool LaunchPadWindow::slideAnimationBlocksInput() const
{
    return m_slidePhase != SlidePhase::Idle;
}

void LaunchPadWindow::updateScreenGeometry()
{
    // 以光标所在屏幕为准，取不到时退回主屏：多屏下各屏尺寸与 DPI 都可能不同
    QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
    if (screen == nullptr)
    {
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr)
    {
        return;
    }
    // 用完整几何而不是 availableGeometry：启动台要覆盖任务栏所在的区域
    setGeometry(screen->geometry());
}

const launcher::LaunchPadSettings& LaunchPadWindow::settings() const
{
    // 未绑定数据源时用一份默认设置，保证布局与绘制仍然可算
    static const launcher::LaunchPadSettings fallback;
    return m_source != nullptr ? m_source->settings() : fallback;
}

qint32 LaunchPadWindow::iconExtent() const
{
    return qMax<qint32>(kMinIconSize, settings().iconSize);
}

qint32 LaunchPadWindow::renderIconExtent() const
{
    // 布局算过就用按可用区缩小后的边长，否则退回设置值（例如构造后立刻预热图标）
    return m_effectiveIconSize >= kMinIconSize ? m_effectiveIconSize : iconExtent();
}

void LaunchPadWindow::updateLayout()
{
    const launcher::LaunchPadSettings& current = settings();
    const QRect window = rect();
    if (window.width() <= 0 || window.height() <= 0)
    {
        // 窗口还没拿到有效尺寸（构造阶段），等 resizeEvent 再来一次
        return;
    }

    // 放置区、格子尺寸与列数的换算全在 launcher::computeLaunchPadLayout()（纯几何、可单测）：
    // 这里只把设置与窗口尺寸整理成输入，并处理「图标边长变了」的副作用
    launcher::LaunchPadLayoutInput layoutInput;
    layoutInput.windowSize = window.size();
    layoutInput.areaPercent =
        qBound<qint32>(launcher::kMinAreaPercent, current.areaPercent, launcher::kMaxAreaPercent);
    layoutInput.iconExtent = iconExtent();
    layoutInput.labelExtent = this->labelExtent();
    layoutInput.cellSizePercent = qBound<qint32>(
        launcher::kMinCellSizePercent, current.cellSizePercent, launcher::kMaxCellSizePercent);
    layoutInput.minIconSize = kMinIconSize;
    layoutInput.cellPadH = kCellPadH;
    layoutInput.cellPadV = kCellPadV;
    const launcher::LaunchPadLayout layout = launcher::computeLaunchPadLayout(layoutInput);

    m_gridArea = layout.gridArea;
    m_cellSize = layout.cellSize;
    m_flowColumns = layout.columns;
    if (layout.effectiveIconSize != m_effectiveIconSize)
    {
        // 图标边长变了，旧尺寸的位图没有复用价值；随后按新尺寸分帧重预热
        m_effectiveIconSize = layout.effectiveIconSize;
        m_iconCache.clear();
        m_indexedIcons.clear();
        scheduleIconWarm();
    }

    // 版面参数可能变了：拖动虚线网格缓存（按格子尺寸做键）作废后重算内容范围
    invalidateDragGridCache();
    // 内容高度、滚动范围、排版原点与滚动条由「条目数 + 预览是否多一格」决定
    updateContentExtent();
}

void LaunchPadWindow::rebuildSlotCache()
{
    m_slotToIndex.clear();
    m_occupiedSlots.clear();
    m_maxSlot = -1;
    for (qsizetype index = 0; index < m_filtered.size(); ++index)
    {
        const qint32 slot = slotOf(index);
        if (slot < 0)
        {
            continue;
        }
        m_slotToIndex.insert(slot, index);
        m_occupiedSlots.append(slot);
        m_maxSlot = qMax(m_maxSlot, slot);
    }
    std::sort(m_occupiedSlots.begin(), m_occupiedSlots.end());
}

void LaunchPadWindow::updateContentExtent()
{
    // 槽位缓存只依赖条目集合，几何不合法时也要建好，否则命中测试会读到上一批缓存
    rebuildSlotCache();
    if (!m_gridArea.isValid() || m_cellSize.width() <= 0 || m_cellSize.height() <= 0 ||
        m_flowColumns < 1)
    {
        return;
    }

    // 行数按「最大槽位」算：槽位可以不连续，内容高度由最下面那个图标决定
    const qint32 maxSlot = m_maxSlot;
    // 外部拖入预览期间多算一格：让位把插入位之后的条目整体后移一格，末尾还要留一格
    // 给占位格；不补这一格时最后一行会被推到滚动范围之外，滚动条与内容高度都少一行。
    // 拖离 / 松手后回到真实条目数（否则底部会多出一行空白、滚动条多一档）
    const qsizetype extraCells = m_dropInsertion >= 0 ? kPreviewExtraCells : 0;
    const qsizetype cells = (maxSlot < 0 ? 0 : static_cast<qsizetype>(maxSlot) + 1) + extraCells;
    const qsizetype rows = (cells + m_flowColumns - 1) / m_flowColumns;
    m_contentHeight = static_cast<qint32>(rows) * m_cellSize.height();
    m_maxScroll = qMax<qint32>(0, m_contentHeight - m_gridArea.height());
    const qint32 clampedScroll = qBound<qint32>(0, m_scrollOffset, m_maxScroll);
    if (clampedScroll != m_scrollOffset)
    {
        m_scrollOffset = clampedScroll;
        // 滚动偏移变了，拖动虚线网格缓存（按网格原点贴图）必须重画
        invalidateDragGridCache();
    }

    // 水平居中：整行格子数 × 格子宽度（与条目数无关），行内左对齐，多行时自然成列
    const qint32 usedWidth = static_cast<qint32>(m_flowColumns) * m_cellSize.width();
    m_gridOrigin = QPoint(m_gridArea.left() + qMax<qint32>(0, (m_gridArea.width() - usedWidth) / 2),
                          m_gridArea.top() - m_scrollOffset);

    // 右侧滚动条：只在需要滚动时占位（宽度固定，不挤压网格）。
    // 放置区域等于整个窗口时（areaPercent == 100），按「区域右边缘 + 间距」算会把轨道整个
    // 放到 rect() 之外被裁掉，单页布局就失去了唯一的滚动提示；这里夹进窗口内
    m_scrollBarRect = QRect();
    if (m_maxScroll > 0)
    {
        const qint32 barX =
            qMin(m_gridArea.right() + kScrollBarGap, rect().right() - kScrollBarWidth);
        m_scrollBarRect = QRect(barX, m_gridArea.top(), kScrollBarWidth, m_gridArea.height());
    }
}

void LaunchPadWindow::warmIconBatch()
{
    m_warmScheduled = false;

    // 隐藏时不做预热：窗口不可见时解析结果没人看，也可能是刚 close() 掉的窗口；
    // 下次 showEvent 的 refresh() 会重新排一次预热
    if (!isVisible())
    {
        return;
    }

    const qreal dpr = devicePixelRatioF();
    // 像素比变化（跨屏、系统缩放调整）时清空旧档位，避免位图按过时的像素比贴图；
    // 清空后游标归零，本轮重新从第一个条目开始
    if (m_iconCache.syncDevicePixelRatio(dpr))
    {
        m_warmCursor = 0;
    }

    // 分帧预热全部条目：启动台可能有几百个条目，全量解析图标会让打开动作明显变慢。
    // 每轮最多解析 kIconWarmBatch 个，剩下的排到下一轮事件循环，首帧因此不会被
    // 一整屏的 shell 解析卡住；未预热到的格子在绘制时画占位方块
    const qsizetype count = m_filtered.size();
    const qint32 iconSize = renderIconExtent();
    qsizetype warmed = 0;
    while (m_warmCursor < count && warmed < kIconWarmBatch)
    {
        const qsizetype local = m_warmCursor;
        ++m_warmCursor;
        // 单页布局下条目下标即绘制下标，不需要「页起点 + 页内下标」的换算
        const launcher::LaunchEntry& entry = m_filtered.at(local);
        // 已缓存（含解析失败的负缓存）：不占本批配额
        if (m_iconCache.contains(entry.target, entry.iconPath, core::ItemClass::App, iconSize,
                                 dpr) ||
            m_indexedIcons.contains(entry.id))
        {
            continue;
        }
        // 用户在「修正图标」里选定了第 N 个系统图标：IconWarmCache 只认 target + iconPath，
        // 这里单独取一次并留在 m_indexedIcons 里，绘制路径仍然只贴位图
        if (entry.iconPath.isEmpty() && entry.iconIndex >= 0)
        {
            // iconIndex 是「图标来源文件」里的索引：快捷方式要先解析到它指向的应用
            const QIcon icon = win::shellIconAt(win::iconSourcePath(entry.target), entry.iconIndex);
            const QPixmap pixmap =
                icon.isNull() ? QPixmap() : icon.pixmap(QSize(iconSize, iconSize), dpr);
            m_indexedIcons.insert(entry.id, pixmap);
            ++warmed;
            continue;
        }
        // 硬上界：条目数比缓存上限还大时不能一路涨到整列表，达到上限就结束本轮，
        // 剩余格子保持占位，下次 scheduleIconWarm() 清空重建
        if (!m_iconCache.warm(entry.target, entry.iconPath, core::ItemClass::App, iconSize, dpr))
        {
            // 达到上限：把游标推到末尾，本轮真正结束，避免逐格空转后续排定时器
            m_warmCursor = count;
            break;
        }
        ++warmed;
    }

    if (warmed > 0)
    {
        update();
    }
    if (m_warmCursor < count)
    {
        m_warmScheduled = true;
        QTimer::singleShot(0, this, &LaunchPadWindow::warmIconBatch);
    }
}

void LaunchPadWindow::scheduleIconWarm()
{
    // 给解析失败留一次重试机会：负缓存里的空位图在每次重新预热（重新显示 / 过滤重建 /
    // 重新过滤 / DPR 变化）时剔除，再由本轮重试。重试频率由这些用户动作决定，
    // 不会退化成每个绘制帧都打一次 shell
    m_iconCache.dropFailedEntries();

    // 缓存只增不减：开始新一轮预热前按上限判断，超了就整体清空重建。
    // 放在这里而不是批次中间，避免条目数超过上限时「清空 → 又填满」的反复循环
    if (m_iconCache.size() >= kMaxIconCacheEntries)
    {
        m_iconCache.clear();
        m_indexedIcons.clear();
    }
    // 从第一个条目重新开始：重新过滤、改图标尺寸都会走到这里
    m_warmCursor = 0;
    if (m_warmScheduled)
    {
        return;  // 已经排入下一批，批次内部会按新游标继续
    }
    m_warmScheduled = true;
    QTimer::singleShot(0, this, &LaunchPadWindow::warmIconBatch);
}

void LaunchPadWindow::applyFilter(const QString& query)
{
    m_filtered = m_source != nullptr ? m_source->filter(query) : QList<launcher::LaunchEntry>();
    // 空态文案要区分「一条都没有」与「过滤后没结果」：这里算一次缓存，
    // 绘制路径每帧只读这个布尔值（等价于 entries().isEmpty()，但不做列表复制）
    m_sourceHasEntries = m_source != nullptr && !m_source->entries().isEmpty();
    // 过滤后条目集合完全变了：选中项与悬停项都回到起点
    m_selected = -1;
    m_hoverIndex = -1;
    // 条目数变了，每行列数与内容总高都要重算（水平居中按实际用到的列数算）。
    // 这里不清零滚动偏移：删除 / 拖动排序后用户还想停在原处，只有 refresh() 会回到顶部
    updateLayout();
    // updateLayout 只在尺寸合法时改 m_gridOrigin；这里再兜一次顶部起点，
    // 保证「新一批条目从最上面开始看」
    if (m_gridArea.isValid())
    {
        m_gridOrigin.setY(m_gridArea.top() - m_scrollOffset);
    }
    // 批量编辑态保留：过滤结果变化不该把用户刚进入的批量模式踢出去
    scheduleIconWarm();
    update();
    qCDebug(lcLaunchpad) << "filter" << query << "->" << m_filtered.size() << "items";
}

void LaunchPadWindow::setSelection(qsizetype index)
{
    if (m_filtered.isEmpty())
    {
        m_selected = -1;
        return;
    }

    m_selected = qBound<qsizetype>(0, index, m_filtered.size() - 1);

    // 滚动到可见：选中项在放置区域之上/之下时，把视角挪过去，键盘导航才不会「选中了但看不见」
    const QRect cell = flowCellRect(m_selected);
    if (cell.isValid() && !m_gridArea.isEmpty())
    {
        if (cell.top() < m_gridArea.top())
        {
            setScrollOffset(m_scrollOffset - (m_gridArea.top() - cell.top()));
        }
        else if (cell.bottom() > m_gridArea.bottom())
        {
            setScrollOffset(m_scrollOffset + (cell.bottom() - m_gridArea.bottom()));
        }
    }
    update();
}

void LaunchPadWindow::moveSelection(qsizetype rowDelta, qsizetype columnDelta)
{
    const qsizetype total = m_filtered.size();
    if (total <= 0)
    {
        m_selected = -1;
        return;
    }

    if (m_selected < 0)
    {
        // 还没选中任何条目：从第一个条目开始
        setSelection(0);
        return;
    }

    if (columnDelta != 0)
    {
        // 左右按线性下标移动：行末右 = 下一行首格，行首左 = 上一行末格；
        // 越过第一个 / 最后一个条目就停住不动
        const qsizetype target = m_selected + (columnDelta > 0 ? 1 : -1);
        if (target >= 0 && target < total)
        {
            setSelection(target);
        }
        return;
    }

    if (rowDelta == 0)
    {
        return;
    }

    // 上下按「槽位」整行移动（槽位可能不连续，不能用列表下标加列数）：
    // 目标槽位 = 当前槽位 ± 列数，再找回占用该槽位的条目
    const qint32 currentSlot = slotOf(m_selected);
    const qint32 wantedSlot =
        currentSlot +
        static_cast<qint32>(rowDelta) * static_cast<qint32>(qMax<qsizetype>(1, m_flowColumns));
    if (wantedSlot < 0)
    {
        return;
    }
    for (qsizetype index = 0; index < total; ++index)
    {
        if (slotOf(index) == wantedSlot)
        {
            setSelection(index);
            return;
        }
    }
}

void LaunchPadWindow::activateSelection(bool allowDefault)
{
    if (m_filtered.isEmpty())
    {
        return;  // 空结果：Enter / 空格都不做任何事
    }
    if (m_selected >= 0 && m_selected < m_filtered.size())
    {
        activateEntry(m_selected);
        return;
    }
    if (!allowDefault)
    {
        // 空格键不兜底：没有选中项时不替用户猜要启动哪个
        return;
    }
    // 刚过滤完还没导航就想直接回车：启动第一条（相关度最高的那个），而不是让按键静默失效
    activateEntry(0);
}

void LaunchPadWindow::activateEntry(qsizetype index)
{
    if (index < 0 || index >= m_filtered.size())
    {
        return;
    }
    // 启动逻辑与右键菜单的「打开」共用一份实现（记录启动次数 → 打开 → 发 entryLaunched → 收起）
    launchEntry(m_filtered.at(index));
}
void LaunchPadWindow::scheduleBackgroundRefresh()
{
    // 去抖：每次请求都重启同一个单次定时器。滑杆连续拖动会连发几十次 settingsEdited，
    // 只有最后一次（松手前的最终值）会真正解码壁纸，不会排队几十次全屏解码
    m_backgroundRefreshTimer.start();
}

void LaunchPadWindow::applyWindowBlurBackdrop()
{
    // 壁纸拿不到（无壁纸或路径失效）且用户要求模糊时用系统模糊兜底；纯色背景不需要模糊，
    // 其余情况明确关闭，避免上一次打开时开启的强调策略残留。失败（系统不支持 / 无头平台）
    // 只记调试日志
    // 「没有可用背景帧」= 动态背景还没出首帧且没有静态位图与纯色
    const bool solid =
        settings().backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor;
    const bool wantBlur = !solid && m_backdropPresenter.frame().isNull() &&
                          m_backdropPresenter.staticBackdrop().isNull() &&
                          settings().backgroundBlur > 0;
    if (!win::setWindowBlurBehind(static_cast<quintptr>(winId()), wantBlur) && wantBlur)
    {
        qCDebug(lcLaunchpad) << "window blur unavailable, using solid backdrop";
    }
}

}  // namespace my_dock::ui
