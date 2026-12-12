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
#include "ui/launchpad/LaunchPadWindow_p.hpp"
#include "ui/launchpad/PlatformNativeBridge.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

Q_LOGGING_CATEGORY(lcLaunchpad, "mydock.launcher")

#include "ui/launchpad/detail/WindowPresentation.hpp"

namespace my_dock::ui
{
using detail::windowPresentationEnabled;

LaunchPadWindow::Private::Private(LaunchPadWindow* owner) : q(owner), m_iconCache(m_iconLoader)
{
}

LaunchPadWindow::LaunchPadWindow(QWidget* parent)
    : QWidget(parent), d(std::make_unique<Private>(this))
{
    initWindowFlags();
    // 分批预热的硬上界：达到上限后 warm() 返回 false，本轮立即结束
    d->m_iconCache.setEntryLimit(kMaxIconCacheEntries);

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
        return d->m_slidePhase == SlidePhase::Opening;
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
    d->m_backdropPresenter.setCallbacks(std::move(backdropCallbacks));

    // 背景 / 图标刷新去抖：滑杆连续拖动只解码最后一次，避免几十次全屏解码排队
    d->m_backgroundRefreshTimer.setSingleShot(true);
    d->m_backgroundRefreshTimer.setInterval(kBackgroundRefreshDelayMs);
    connect(&d->m_backgroundRefreshTimer, &QTimer::timeout, this,
            [this]()
            {
                // 窗口不可见时不做读盘：隐藏期间没人看背景，下次 showEvent 会重新排一次
                if (!isVisible())
                {
                    return;
                }
                d->m_backdropPresenter.reload();
                scheduleIconWarm();
                applyWindowBlurBackdrop();
                update();
            });

    setWindowTitle(tr("启动台"));

    // 外部拖入：accept/ignore、只接本地文件、Copy 语义都由公共处理器保证；
    // 本窗口只接三件事——位置（更新虚线占位）、状态（压掉悬停/选中/角标）、松手（发 entriesDropped）
    d->m_dropHandler = std::make_unique<UrlDropHandler>(this);
    connect(d->m_dropHandler.get(), &UrlDropHandler::dragMoved, this,
            [this](const QPoint& globalPosition)
            {
                onExternalDragMoved(globalPosition);
            });
    connect(d->m_dropHandler.get(), &UrlDropHandler::dragActiveChanged, this,
            [this](bool active)
            {
                onExternalDragActiveChanged(active);
            });
    connect(d->m_dropHandler.get(), &UrlDropHandler::pathsDropped, this,
            [this](const QStringList& paths, const QPoint& globalPosition)
            {
                onExternalPathsDropped(paths, globalPosition);
            });

    // 让位动画：默认 16ms 推进一帧（setRenderFps() 会按绘制帧率改步进），只在进度没到 0 / 1 时运行
    d->m_dropAnimationTimer.setInterval(kDropAnimationFrameMs);
    connect(&d->m_dropAnimationTimer, &QTimer::timeout, this,
            &LaunchPadWindow::advanceDropAnimation);
    // 30fps 的 CoarseTimer 会被 Windows 量化成 ~46.9ms（~21fps），动画必须用精确定时器
    d->m_slideTimer.setTimerType(Qt::PreciseTimer);
    d->m_dropAnimationTimer.setTimerType(Qt::PreciseTimer);
    d->m_slideTimer.setInterval(kSlideFrameMs);
    connect(&d->m_slideTimer, &QTimer::timeout, this, &LaunchPadWindow::advanceSlideAnimation);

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
        d->m_contentOverlay = new LaunchPadContentOverlay(this);
        d->m_contentOverlay->setGeometry(rect());
        d->m_contentOverlay->show();
    }
}

void LaunchPadWindow::setSource(launcher::LaunchPadSource* source)
{
    d->m_source = source;
    // 设置（放置区域、图标尺寸）可能随数据源变化：先重算布局，再按新索引重建视图
    updateLayout();
    refresh();
    qCInfo(lcLaunchpad) << "source" << (source == nullptr ? "detached" : "attached");
}

launcher::LaunchPadSource* LaunchPadWindow::source() const
{
    return d->m_source;
}

qsizetype LaunchPadWindow::itemCount() const
{
    return d->m_filtered.size();
}

void LaunchPadWindow::setSkin(const render::SkinSpec& skin)
{
    // 换肤会改虚线颜色与透明度：网格缓存必须重画
    invalidateDragGridCache();
    d->m_skin = skin;

    update();
}

void LaunchPadWindow::showOnCursorScreen()
{
    // 退场动画中再次打开：取消待关闭，重新播入场，而不是让窗口继续滑走
    if (d->m_slidePhase == SlidePhase::Closing)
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
    d->m_scrollOffset = 0;
    d->m_wheelRemainder = 0;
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
    d->m_backdropPresenter.setBackdropOpacity(opacity);
}

void LaunchPadWindow::setDockEdge(Qt::Edge edge)
{
    d->m_dockEdge = edge;
}

void LaunchPadWindow::setRenderFps(qint32 fps)
{
    // 档位表与吸附规则由 core 统一维护：手改配置的越界值也收敛到 30/60/90/120
    const qint32 snapped = core::snapRenderFps(fps);
    const qint32 intervalMs = qMax<qint32>(1, 1000 / snapped);
    d->m_slideTimer.setInterval(intervalMs);
    d->m_dropAnimationTimer.setInterval(intervalMs);
    // 动态背景帧率不超过绘制帧率，也不超过默认上限（全屏视频按 30fps 足够，省 CPU / GPU）
    d->m_backdropPresenter.setMaxFps(qMin<qint32>(snapped, wallpaper::kDefaultBackdropMaxFps));
}

void LaunchPadWindow::setBackdropPlayerFactory(BackdropPlayerFactory factory)
{
    d->m_backdropPresenter.setPlayerFactory(std::move(factory));
    // 换了创建函数：旧播放器与失败记录都作废，下次刷新背景时按新函数重建
    d->m_backdropPresenter.stop();
}

void LaunchPadWindow::applyFilter(const QString& query)
{
    d->m_filtered =
        d->m_source != nullptr ? d->m_source->filter(query) : QList<launcher::LaunchEntry>();
    // 空态文案要区分「一条都没有」与「过滤后没结果」：这里算一次缓存，
    // 绘制路径每帧只读这个布尔值（等价于 entries().isEmpty()，但不做列表复制）
    d->m_sourceHasEntries = d->m_source != nullptr && !d->m_source->entries().isEmpty();
    // 过滤后条目集合完全变了：选中项与悬停项都回到起点
    d->m_selected = -1;
    d->m_hoverIndex = -1;
    // 条目数变了，每行列数与内容总高都要重算（水平居中按实际用到的列数算）。
    // 这里不清零滚动偏移：删除 / 拖动排序后用户还想停在原处，只有 refresh() 会回到顶部
    updateLayout();
    // updateLayout 只在尺寸合法时改 m_gridOrigin；这里再兜一次顶部起点，
    // 保证「新一批条目从最上面开始看」
    if (d->m_gridArea.isValid())
    {
        d->m_gridOrigin.setY(d->m_gridArea.top() - d->m_scrollOffset);
    }
    // 批量编辑态保留：过滤结果变化不该把用户刚进入的批量模式踢出去
    scheduleIconWarm();
    update();
    qCDebug(lcLaunchpad) << "filter" << query << "->" << d->m_filtered.size() << "items";
}

void LaunchPadWindow::setSelection(qsizetype index)
{
    if (d->m_filtered.isEmpty())
    {
        d->m_selected = -1;
        return;
    }

    d->m_selected = qBound<qsizetype>(0, index, d->m_filtered.size() - 1);

    // 滚动到可见：选中项在放置区域之上/之下时，把视角挪过去，键盘导航才不会「选中了但看不见」
    const QRect cell = flowCellRect(d->m_selected);
    if (cell.isValid() && !d->m_gridArea.isEmpty())
    {
        if (cell.top() < d->m_gridArea.top())
        {
            setScrollOffset(d->m_scrollOffset - (d->m_gridArea.top() - cell.top()));
        }
        else if (cell.bottom() > d->m_gridArea.bottom())
        {
            setScrollOffset(d->m_scrollOffset + (cell.bottom() - d->m_gridArea.bottom()));
        }
    }
    update();
}

void LaunchPadWindow::moveSelection(qsizetype rowDelta, qsizetype columnDelta)
{
    const qsizetype total = d->m_filtered.size();
    if (total <= 0)
    {
        d->m_selected = -1;
        return;
    }

    if (d->m_selected < 0)
    {
        // 还没选中任何条目：从第一个条目开始
        setSelection(0);
        return;
    }

    if (columnDelta != 0)
    {
        // 左右按线性下标移动：行末右 = 下一行首格，行首左 = 上一行末格；
        // 越过第一个 / 最后一个条目就停住不动
        const qsizetype target = d->m_selected + (columnDelta > 0 ? 1 : -1);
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
    const qint32 currentSlot = slotOf(d->m_selected);
    const qint32 wantedSlot =
        currentSlot +
        static_cast<qint32>(rowDelta) * static_cast<qint32>(qMax<qsizetype>(1, d->m_flowColumns));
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
    if (d->m_filtered.isEmpty())
    {
        return;  // 空结果：Enter / 空格都不做任何事
    }
    if (d->m_selected >= 0 && d->m_selected < d->m_filtered.size())
    {
        activateEntry(d->m_selected);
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
    if (index < 0 || index >= d->m_filtered.size())
    {
        return;
    }
    // 启动逻辑与右键菜单的「打开」共用一份实现（记录启动次数 → 打开 → 发 entryLaunched → 收起）
    launchEntry(d->m_filtered.at(index));
}
void LaunchPadWindow::scheduleBackgroundRefresh()
{
    // 去抖：每次请求都重启同一个单次定时器。滑杆连续拖动会连发几十次 settingsEdited，
    // 只有最后一次（松手前的最终值）会真正解码壁纸，不会排队几十次全屏解码
    d->m_backgroundRefreshTimer.start();
}

}  // namespace my_dock::ui
