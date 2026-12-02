/**
 * @file   LaunchPadWindow.cpp
 * @brief  LaunchPad 全屏网格启动器窗口的实现：壁纸背景、流式网格与导航。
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
 * @brief 在两个同尺寸格子之间做线性插值。
 * @param from 起点矩形。
 * @param to 终点矩形。
 * @param factor 插值系数 0..1（0 取 from，1 取 to）。
 * @return 插值后的矩形；任一矩形为空时返回另一个。
 * @note 让位动画里格子尺寸相同，只插值左上角、尺寸沿用起点，避免逐帧取整把格子抖宽。
 */
QRect interpolatedCellRect(const QRect& from, const QRect& to, qreal factor)
{
    if (from.isEmpty())
    {
        return to;
    }
    if (to.isEmpty())
    {
        return from;
    }
    const qreal x = static_cast<qreal>(from.x()) + static_cast<qreal>(to.x() - from.x()) * factor;
    const qreal y = static_cast<qreal>(from.y()) + static_cast<qreal>(to.y() - from.y()) * factor;
    return QRect(qRound(x), qRound(y), from.width(), from.height());
}

/**
 * @brief 壁纸描述的身份键：同一来源（同一路径 / 项目、同一显示器）只建一次播放器。
 * @param descriptor 壁纸描述。
 * @return 形如 `video|<路径>|Monitor0` 的键。
 */
QString backdropSourceKey(const wallpaper::WallpaperDescriptor& descriptor)
{
    QString key = std::visit(
        [](const auto& source) -> QString
        {
            using Source = std::decay_t<decltype(source)>;
            if constexpr (std::is_same_v<Source, wallpaper::ImageSource>)
            {
                return QStringLiteral("image|") + source.path;
            }
            else if constexpr (std::is_same_v<Source, wallpaper::VideoSource>)
            {
                return QStringLiteral("video|") + source.path;
            }
            else
            {
                return QStringLiteral("scene|") + source.projectDir + QLatin1Char('|') +
                       source.pkgPath;
            }
        },
        descriptor.source);
    key += QLatin1Char('|');
    key += descriptor.monitorKey;
    return key;
}

/**
 * @brief 取静态图片来源的路径。
 * @param descriptor 壁纸描述。
 * @return 图片路径；不是图片来源时为空。
 */
QString staticImagePath(const wallpaper::WallpaperDescriptor& descriptor)
{
    if (const auto* image = std::get_if<wallpaper::ImageSource>(&descriptor.source))
    {
        return image->path;
    }
    return {};
}

/**
 * @brief 把界面层的背景来源映射成解析器偏好。
 * @param source 启动台设置里的来源。
 * @return 对应的解析偏好；纯色不参与壁纸解析，按系统壁纸处理。
 */
wallpaper::BackdropPreference backdropPreference(launcher::LaunchPadBackgroundSource source)
{
    switch (source)
    {
        case launcher::LaunchPadBackgroundSource::WallpaperEngine:
            return wallpaper::BackdropPreference::WallpaperEngine;
        case launcher::LaunchPadBackgroundSource::CustomImage:
            return wallpaper::BackdropPreference::CustomImage;
        case launcher::LaunchPadBackgroundSource::SolidColor:
        case launcher::LaunchPadBackgroundSource::SystemWallpaper:
        default:
            return wallpaper::BackdropPreference::SystemWallpaper;
    }
}
}  // namespace

LaunchPadWindow::LaunchPadWindow(QWidget* parent) : QWidget(parent), m_iconCache(m_iconLoader)
{
    initWindowFlags();
    // 分批预热的硬上界：达到上限后 warm() 返回 false，本轮立即结束
    m_iconCache.setEntryLimit(kMaxIconCacheEntries);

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
                reloadBackground();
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
    m_slideTimer.setInterval(kSlideFrameMs);
    connect(&m_slideTimer, &QTimer::timeout, this, &LaunchPadWindow::advanceSlideAnimation);

    // 动态背景：帧轮询只在有播放器且窗口可见时运行，间隔按帧率上限算。
    // 必须用精确定时器：Windows 的默认定时器精度是 15.625ms，33ms 的 CoarseTimer 会被量化成
    // 46.875ms（=21.3fps），于是「设 30fps 实际只有 21fps」，看起来就是动一下卡一下。
    m_framePollTimer.setTimerType(Qt::PreciseTimer);
    m_slideTimer.setTimerType(Qt::PreciseTimer);
    m_dropAnimationTimer.setTimerType(Qt::PreciseTimer);
    m_framePollTimer.setInterval(qMax<qint32>(1, 1000 / m_backdropMaxFps));
    connect(&m_framePollTimer, &QTimer::timeout, this, &LaunchPadWindow::pollBackdropFrame);
    m_backdropProbes = win::makeBackdropProbes();
#if defined(MYDOCK_TESTING)
    // 测试目标默认不读本机 Wallpaper Engine：来源判定退化为「自定义背景 → 系统壁纸」，
    // 与接入动态背景之前的行为一致；需要 WE 来源的用例经 TestApi 注入探测函数
    m_backdropProbes.wallpaperEngineInstallDir = []()
    {
        return QString();
    };
#endif  // MYDOCK_TESTING

    updateLayout();
}

LaunchPadWindow::~LaunchPadWindow() = default;

void LaunchPadWindow::initWindowFlags()
{
    // Tool 窗口不进任务栏、不进 Alt+Tab；置顶后覆盖整个屏幕（含任务栏区域）
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    // 需要键盘焦点（方向键导航与 Esc 关闭），因此不设 WA_ShowWithoutActivating
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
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
}

void LaunchPadWindow::paintEvent(QPaintEvent* event)
{
    // 透明窗口整块重绘：Qt 已按更新区域裁剪画笔，这里不需要再读 event
    Q_UNUSED(event)
    // 第一帧才真正启动入场时钟：showEvent 之后的首帧可能被版面/索引/壁纸拖慢，
    // 提前起表会让动画在不可见时先走掉一截，看起来像「闪几下直接到终点」。
    // 只在入场阶段吃这个标记：退场先于首帧开始时（用户开完立刻关）不能重启动画时钟
    if (m_slidePending && m_slidePhase == SlidePhase::Opening)
    {
        m_slidePending = false;
        m_slideElapsedMs = 0;
        m_slideClock.restart();
        m_slideTimer.start();
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // 输入不透明底（必须每帧画、必须铺满整窗）：Windows 的透明顶层窗口按像素 alpha 做命中
    // 测试，alpha 完全为 0 的像素会把鼠标消息直接透给下层窗口。背景不透明度调到 0 时整屏都是
    // alpha 0，用户于是能「穿透」启动台点到桌面上被盖住的图标 / 窗口 —— 这与「启动台显示期间
    // 禁止操作下面的东西」正好相反。这里先铺一层 alpha = 1 的底色：肉眼完全看不出（1/255），
    // 但每个像素都不再是完全透明，命中测试就回到本窗口。
    // 用 CompositionMode_Source 直接替换像素（含上一帧残留）：窗口设了 WA_NoSystemBackground，
    // 不依赖系统背景是否会清屏，也不会出现「上一帧的不透明壁纸叠在底色上」。
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), QColor(0, 0, 0, kInputFloorAlpha));
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

#if defined(MYDOCK_TESTING)
    // 每次绘制先复位：本次若走兜底渐变，用例应当读到 -1 而不是上一次壁纸的不透明度
    m_lastPaintedBackgroundOpacity = -1;
#endif  // MYDOCK_TESTING

    // 背景：动态背景帧是降采样尺寸，按窗口逻辑尺寸平滑放大（SmoothPixmapTransform 已开）；
    // 静态壁纸位图已按当前尺寸与像素比生成，直接按逻辑坐标贴图；纯色直接铺一块颜色。
    // 不透明度来自设置（窗口是 WA_TranslucentBackground，降低后就会透出桌面）。
    // 三者都没有时退化为深色渐变，保证浅色壁纸/无壁纸时图标与文字依然可读
    const bool hasDynamicFrame = !m_backdropFrame.isNull();
    const bool hasStaticBackdrop = !m_backdrop.isNull();
    // 纯色不需要读盘：首帧可能在去抖的 reloadBackground() 之前就画了，这里直接按设置取色，
    // 避免先闪一下深色渐变再变成用户选的纯色
    QColor solidBackdrop = m_solidBackdrop;
    if (!solidBackdrop.isValid() &&
        settings().backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor)
    {
        solidBackdrop = QColor(settings().backgroundColor);
        if (!solidBackdrop.isValid())
        {
            solidBackdrop = QColor(launcher::defaultBackgroundColor());
        }
    }
    const bool hasSolidBackdrop = solidBackdrop.isValid();
    if (hasDynamicFrame || hasStaticBackdrop || hasSolidBackdrop)
    {
        const qint32 opacity =
            qBound<qint32>(launcher::kMinBackgroundOpacity, settings().backgroundOpacity,
                           launcher::kMaxBackgroundOpacity);
#if defined(MYDOCK_TESTING)
        // 记录本次绘制用的不透明度：用例在没有像素断言能力时据此验证滑杆生效
        m_lastPaintedBackgroundOpacity = opacity;
#endif  // MYDOCK_TESTING
        painter.setOpacity(static_cast<qreal>(opacity) / 100.0);
        if (hasDynamicFrame)
        {
            painter.drawImage(QRectF(rect()), m_backdropFrame);
        }
        else if (hasStaticBackdrop)
        {
            painter.drawPixmap(QPointF(0.0, 0.0), m_backdrop.pixmap());
        }
        else
        {
            painter.fillRect(rect(), solidBackdrop);
        }
        // 复位画笔不透明度：后续图标、文字、滚动条都必须按原色绘制
        painter.setOpacity(1.0);
    }
    else
    {
        // 兜底渐变始终不透明：它是「壁纸不可用」时的可读性降级路径，
        // 跟着调透会变成深色底透桌面、白字直接看不清
        QLinearGradient gradient(QPointF(0.0, 0.0), QPointF(0.0, static_cast<qreal>(height())));
        gradient.setColorAt(0.0, m_skin.colors.wallpaperFallbackTop);
        gradient.setColorAt(1.0, m_skin.colors.wallpaperFallbackBottom);
        painter.fillRect(rect(), gradient);
    }

    // 绘制范围单独裁剪：滚动时上下溢出的格子不能画到范围之外。
    // 外部拖入预览期间裁剪区会向下多一格（见 paintClipRect），让被让位的末行与末尾占位格可见
    const QRect clipRect = paintClipRect();
    painter.save();
    painter.setClipRect(clipRect, Qt::IntersectClip);
    drawDragGrid(painter);
    // 外部拖入的虚线占位格画在条目之前：让位的条目从它上面滑出去，不会和虚线互相打架
    drawDropPlaceholder(painter);
    const qsizetype count = m_filtered.size();
    const qsizetype draggedLocal = m_dragActive ? m_dragFrom : -1;
    for (qsizetype local = 0; local < count; ++local)
    {
        // 拖动中的条目不在这里画：它要能跟着光标画出放置区域，见下面的裁剪区外绘制
        if (local == draggedLocal)
        {
            continue;
        }
        // 只画与绘制范围相交的格子：条目多时滚动一屏就几百个，全画没必要。
        // 用绘制矩形而不是原位矩形：外部拖入的让位/回位动画会让条目跨格移动，
        // 按原位裁剪会把「从上面一行滑进视野」的条目、以及被让位到末行之外的条目漏掉
        if (!drawnCellRect(local).intersects(clipRect))
        {
            continue;
        }
        drawCell(painter, local);
    }
    painter.restore();
    if (draggedLocal >= 0 && draggedLocal < count)
    {
        // 被拖图标不受放置区域裁剪：拖到区域外也完整显示，松手时再判断落在哪个格子
        drawCell(painter, draggedLocal, true);
    }
    drawScrollBar(painter);

    if (m_filtered.isEmpty())
    {
        // 两种空态文案不同：数据源一条条目都没有是「还没添加图标」，过滤后没结果是「没搜到」。
        // 空态下上面一个格子都没画，因此不会留下空网格线或占位方块
        const QString hint = m_sourceHasEntries ? tr("没有匹配的应用") : tr("右键空白处添加图标");
        // 文案同样带一层阴影，保证浅色壁纸上可读
        painter.setPen(m_skin.colors.labelShadow);
        painter.drawText(m_gridArea.adjusted(1, 1, 1, 1), Qt::AlignCenter, hint);
        painter.setPen(m_skin.colors.emptyText);
        painter.drawText(m_gridArea, Qt::AlignCenter, hint);
    }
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
    m_backdropMaxFps = qMin<qint32>(snapped, wallpaper::kDefaultBackdropMaxFps);
    m_framePollTimer.setInterval(qMax<qint32>(1, 1000 / m_backdropMaxFps));
    if (m_player != nullptr)
    {
        m_player->updateSpec(
            backdropSpec(qBound<qint32>(launcher::kMinBackgroundBlur, settings().backgroundBlur,
                                        launcher::kMaxBackgroundBlur)));
    }
}

void LaunchPadWindow::setBackdropPlayerFactory(BackdropPlayerFactory factory)
{
    m_playerFactory = std::move(factory);
    // 换了创建函数：旧播放器与失败记录都作废，下次刷新背景时按新函数重建
    stopDynamicBackdrop();
    m_failedDynamicKey.clear();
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

    // 动态背景：恢复出帧并开始轮询；上次的最后一帧仍在，入场期间先显示它
    if (m_player != nullptr)
    {
        m_player->resume();
        m_framePollTimer.start();
    }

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
    m_framePollTimer.stop();
    if (m_player != nullptr)
    {
        m_player->pause();
    }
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
    // resizeEvent 内只做纯计算：重算几何 + 请求一次去抖刷新。
    // 读盘解码壁纸、解析 shell 图标都可能耗时几十毫秒，放在这里会让缩放卡顿
    updateLayout();
    scheduleBackgroundRefresh();
}

bool LaunchPadWindow::slideAnimationBlocksInput() const
{
    return m_slidePhase != SlidePhase::Idle;
}

void LaunchPadWindow::keyPressEvent(QKeyEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    switch (event->key())
    {
        case Qt::Key_Escape:
            close();
            return;
        case Qt::Key_PageDown:
            // 单页布局没有"页"：PageDown / PageUp 按一屏滚动
            setScrollOffset(m_scrollOffset + qMax<qint32>(1, m_gridArea.height()));
            return;
        case Qt::Key_PageUp:
            setScrollOffset(m_scrollOffset - qMax<qint32>(1, m_gridArea.height()));
            return;
        case Qt::Key_Down:
            moveSelection(1, 0);
            return;
        case Qt::Key_Up:
            moveSelection(-1, 0);
            return;
        case Qt::Key_Right:
            moveSelection(0, 1);
            return;
        case Qt::Key_Left:
            moveSelection(0, -1);
            return;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            // 回车兜底启动第一条（用户可能刚输入完就想直接确认）
            activateSelection(true);
            return;
        case Qt::Key_Space:
            // 空格不兜底：没有选中项就不猜
            activateSelection(false);
            return;
        default:
            break;
    }
    QWidget::keyPressEvent(event);
}

void LaunchPadWindow::mousePressEvent(QMouseEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton)
    {
        const qsizetype index = indexAt(event->position().toPoint());
        m_pressOnBlank = index < 0;
        if (index >= 0)
        {
            m_dragFrom = index;
            m_dragPressPos = event->position().toPoint();
            m_dragActive = false;
            m_dragTarget = index;
        }
    }
    QWidget::mousePressEvent(event);
}

void LaunchPadWindow::mouseMoveEvent(QMouseEvent* event)
{
    m_cursorPos = event->position().toPoint();
    const qsizetype globalIndex = indexAt(m_cursorPos);
    // 单页布局下「页内下标」就是全局下标，命中结果可以直接当悬停下标用
    const qsizetype hovered = globalIndex;

    // 拖动排序：超过系统拖动阈值才算拖动，避免点击时轻微抖动被当成拖动
    if ((event->buttons() & Qt::LeftButton) && m_dragFrom >= 0)
    {
        if (!m_dragActive && (event->position().toPoint() - m_dragPressPos).manhattanLength() >=
                                 QGuiApplication::styleHints()->startDragDistance())
        {
            m_dragActive = true;
            setCursor(Qt::ClosedHandCursor);
            // 进入拖动这一刻虚线网格才出现：必须把整个网格区域重画一次，
            // 之后每帧才只重画脏区（否则虚线只在第一个脏区里出现，看起来像残缺）
            m_lastDragDirtyRect = QRect();
            invalidateDragGridCache();
            update(m_gridArea);
            repaintDragArea();
        }
        if (m_dragActive)
        {
            // 落点按「图标中心」判定（不是光标）：抓边角拖动时两者能差半格，
            // 用光标会出现"图标看着在目标格上、松手却落回原格"
            m_dragTarget = dropSlotAt(dragCenter());
            // 只重画被拖图标走过的地方与目标格：整窗重绘壁纸 + 全部图标就是卡顿的来源
            repaintDragArea();
        }
        QWidget::mouseMoveEvent(event);
        return;
    }

    if (hovered != m_hoverIndex)
    {
        m_hoverIndex = hovered;
        if (hovered >= 0)
        {
            setCursor(Qt::PointingHandCursor);
        }
        else
        {
            unsetCursor();
        }
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void LaunchPadWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton)
    {
        const QPoint position = event->position().toPoint();
        const bool wasDragging = m_dragActive;
        const qsizetype dragFrom = m_dragFrom;

        // 松手坐标才是最终位置：先刷新光标，再按它推导的图标中心判定落点
        // （鼠标事件可能被压缩，最后一次 move 的坐标不一定等于 release 坐标）
        m_cursorPos = position;
        // 落点按图标中心算，必须在复位拖动状态之前取
        const QPoint dropCenter = wasDragging ? dragCenter() : QPoint();
        m_dragActive = false;
        m_dragFrom = -1;
        m_dragTarget = -1;
        unsetCursor();
        if (wasDragging)
        {
            // 拖拽结束只提交顺序，不触发启动。
            // 落点必须真的在某个格子内（松手位置命中 indexAt）：拖到放置区域外或格子间隙上
            // 一律取消本次移动，图标回到原位
            const qint32 dropSlot = dropSlotAt(dropCenter.isNull() ? position : dropCenter);

            // 落点与当前槽位相同才算「没变化」；目标槽位已有图标时由数据层互换
            if (dragFrom >= 0 && dropSlot >= 0 && dropSlot != slotOf(dragFrom))
            {
                emit entryMoveRequested(dragFrom, dropSlot);
            }
            update();
            return;
        }
        // 批量编辑态下角标优先命中：点在 ✕ / ✎ 上只发对应信号，绝不启动条目
        if (activateBadgeAt(position))
        {
            return;
        }
        const qsizetype globalIndex = indexAt(position);
        if (globalIndex >= 0)
        {
            activateEntry(globalIndex);
            return;
        }
        // 只有「按下也在空白处」才算点空白：在图标上按下、滑到空白松手不该关窗口；
        // 右键菜单刚收起时的那次点击也不算（否则点菜单项会把启动台连带关掉）
        // 弹出菜单还在（或刚收起）时的那次点击不算点空白：否则点菜单项会把启动台一起关掉
        const bool blankClickGuardActive =
            m_blankClickGuard.isValid() && m_blankClickGuard.elapsed() < m_blankClickSuppressMs;
        if (!m_pressOnBlank || QApplication::activePopupWidget() != nullptr ||
            blankClickGuardActive)
        {
            return;
        }
        // 点在空白处：编辑态退出编辑（角标随之消失），普通态直接关闭启动台
        if (m_batchEditing)
        {
            setBatchEditing(false);
            return;
        }
        close();
    }
    QWidget::mouseReleaseEvent(event);
}

void LaunchPadWindow::leaveEvent(QEvent* event)
{
    if (m_hoverIndex >= 0)
    {
        m_hoverIndex = -1;
        unsetCursor();
        update();
    }
    QWidget::leaveEvent(event);
}

void LaunchPadWindow::wheelEvent(QWheelEvent* event)
{
    if (slideAnimationBlocksInput())
    {
        event->ignore();
        return;
    }
    if (m_maxScroll <= 0)
    {
        QWidget::wheelEvent(event);
        return;
    }
    // 触控板 / 平滑滚动给的是 pixelDelta，鼠标滚轮给的是 angleDelta：
    // 前者直接按像素滚；后者按 8 单位一档累积，避免 15 / 40 这种小增量被整除成 0
    qint32 deltaPixels = 0;
    const QPoint pixelDelta = event->pixelDelta();
    if (!pixelDelta.isNull())
    {
        deltaPixels = pixelDelta.y();
    }
    else
    {
        m_wheelRemainder += event->angleDelta().y();
        const qint32 steps = m_wheelRemainder / kWheelStepUnit;
        m_wheelRemainder -= steps * kWheelStepUnit;
        deltaPixels = steps * qMax<qint32>(1, m_cellSize.height());
    }
    if (deltaPixels == 0)
    {
        // 增量还不足一档：吞掉事件但不滚动，等下一格累加到阈值
        event->accept();
        return;
    }
    setScrollOffset(m_scrollOffset - deltaPixels);
    event->accept();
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

QRect LaunchPadWindow::paintClipRect() const
{
    if (m_slidePhase != SlidePhase::Idle)
    {
        // 滑入滑出时格子会跨到网格区外，裁剪整窗才能看到「从 dock 边滑进来」
        return rect();
    }
    if (m_dropInsertion >= 0 && m_cellSize.height() > 0 && m_gridArea.isValid())
    {
        // 预览期间让位可能把最后一行推出放置区域：把裁剪区向下扩一格，被让位的条目与
        // 末尾追加位的占位格才不会整行被裁掉。放置区域本身没有可见边框，多画一格不改变观感
        return m_gridArea.adjusted(0, 0, 0, m_cellSize.height());
    }
    return m_gridArea;
}

void LaunchPadWindow::reloadBackground()
{
    // 来源由设置显式给出：纯色直接画，其余交给 wallpaper::resolveBackdrop；
    // 静态图片仍由 LaunchPadBackdrop 生成位图（缓存键、模糊、失败重试规则不变），
    // 视频 / 场景交给播放器，首帧到达前画深色渐变
    const launcher::LaunchPadSettings& current = settings();
    const qint32 blur = qBound<qint32>(launcher::kMinBackgroundBlur, current.backgroundBlur,
                                       launcher::kMaxBackgroundBlur);

    if (current.backgroundSource == launcher::LaunchPadBackgroundSource::SolidColor)
    {
        // 纯色不读盘、不解码：停掉动态播放器并清掉静态位图，避免旧背景叠在纯色上
        stopDynamicBackdrop();
        m_failedDynamicKey.clear();
        refreshStaticBackdrop(QString(), blur);
        m_solidBackdrop = QColor(current.backgroundColor);
        if (!m_solidBackdrop.isValid())
        {
            m_solidBackdrop = QColor(launcher::defaultBackgroundColor());
        }
        applyWindowBlurBackdrop();
        update();
        return;
    }

    m_solidBackdrop = QColor();
    wallpaper::BackdropRequest request;
    request.preference = backdropPreference(current.backgroundSource);
    request.customPath = current.backgroundPath;
    request.monitorIndex = backdropMonitorIndex();
    QString diagnostics;
    const std::optional<wallpaper::WallpaperDescriptor> descriptor =
        wallpaper::resolveBackdrop(request, m_backdropProbes, &diagnostics);
    qCDebug(lcLaunchpad).noquote() << "backdrop resolve:" << diagnostics;

    if (!descriptor.has_value())
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    if (wallpaper::isStaticImageSource(descriptor->source))
    {
        stopDynamicBackdrop();
        refreshStaticBackdrop(staticImagePath(*descriptor), blur);
        return;
    }

    const QString key = backdropSourceKey(*descriptor);
    if (key != m_failedDynamicKey && startDynamicBackdrop(*descriptor, key, blur))
    {
        // 动态背景工作中：不保留静态位图，首帧到达前按「没有背景」画深色渐变
        refreshStaticBackdrop(QString(), blur);
        return;
    }
    // 动态来源不可用（没有创建函数、启动失败或之前播放失败过）：回退到系统壁纸
    m_failedDynamicKey = key;
    stopDynamicBackdrop();
    refreshStaticBackdrop(
        m_backdropProbes.systemWallpaperPath ? m_backdropProbes.systemWallpaperPath() : QString(),
        blur);
}

void LaunchPadWindow::refreshStaticBackdrop(const QString& path, qint32 blur)
{
    LaunchPadBackdropRequest request;
    request.path = path;
    request.logicalSize = size();
    request.devicePixelRatio = devicePixelRatioF();
    request.blur = blur;
#if defined(MYDOCK_TESTING)
    // 用例据此断言「设置变化后背景确实重绘」：只有真的走了生成路径才计数
    if (m_backdrop.refresh(request))
    {
        ++m_backgroundReloadCount;
    }
#else
    m_backdrop.refresh(request);
#endif
}

bool LaunchPadWindow::startDynamicBackdrop(const wallpaper::WallpaperDescriptor& descriptor,
                                           const QString& key, qint32 blur)
{
    const wallpaper::PlaybackSpec spec = backdropSpec(blur);
    if (m_player != nullptr && m_playerKey == key)
    {
        // 同一来源：只下发新的尺寸 / 模糊 / 帧率，播放器自己判断要不要重建共享内存
        m_player->updateSpec(spec);
        return !m_player->hasFailed(nullptr);
    }
    stopDynamicBackdrop();
    if (!m_playerFactory)
    {
        return false;
    }
    m_player = m_playerFactory(descriptor);
    if (m_player == nullptr)
    {
        return false;
    }
    QString error;
    if (!m_player->start(spec, &error))
    {
        qCWarning(lcLaunchpad).noquote() << "dynamic backdrop start failed:" << error;
        m_player.reset();
        return false;
    }
    m_playerKey = key;
    if (isVisible())
    {
        m_framePollTimer.start();
    }
    qCInfo(lcLaunchpad).noquote() << "dynamic backdrop started:" << key;
    return true;
}

void LaunchPadWindow::stopDynamicBackdrop()
{
    m_framePollTimer.stop();
    m_player.reset();
    m_playerKey.clear();
    m_backdropFrame = QImage();
}

void LaunchPadWindow::pollBackdropFrame()
{
    if (m_player == nullptr)
    {
        m_framePollTimer.stop();
        return;
    }
    QString error;
    if (m_player->hasFailed(&error))
    {
        // 播放中失败（辅助进程放弃、解码 / 渲染致命错误）：同一来源不再重试，回退到系统壁纸
        qCWarning(lcLaunchpad).noquote() << "dynamic backdrop failed:" << error;
        m_failedDynamicKey = m_playerKey;
        stopDynamicBackdrop();
        refreshStaticBackdrop(
            m_backdropProbes.systemWallpaperPath ? m_backdropProbes.systemWallpaperPath()
                                                 : QString(),
            qBound<qint32>(launcher::kMinBackgroundBlur, settings().backgroundBlur,
                           launcher::kMaxBackgroundBlur));
        applyWindowBlurBackdrop();
        update();
        return;
    }
    // 入场动画期间只接收第一帧：整屏换帧会和逐列滑入争同一帧的绘制时间
    if (m_slidePhase == SlidePhase::Opening && !m_backdropFrame.isNull())
    {
        return;
    }
    std::optional<QImage> frame = m_player->takeFrame();
    if (!frame.has_value())
    {
        return;
    }
    const bool first = m_backdropFrame.isNull();
    m_backdropFrame = std::move(*frame);
    if (first)
    {
        // 有了可用帧：系统模糊兜底不再需要
        applyWindowBlurBackdrop();
    }
    update();
}

wallpaper::PlaybackSpec LaunchPadWindow::backdropSpec(qint32 blur) const
{
    wallpaper::PlaybackSpec spec;
    spec.logicalSize = size();
    spec.devicePixelRatio = devicePixelRatioF();
    spec.blur = blur;
    spec.maxFps = m_backdropMaxFps;
    // 壁纸音轨：静态来源（系统壁纸 / 纯色 / 指定图片）本来就没有音轨，宿主会忽略这两个字段
    spec.audioEnabled = settings().backgroundAudioEnabled;
    spec.audioVolume = settings().backgroundAudioVolume;
    return spec;
}

qint32 LaunchPadWindow::backdropMonitorIndex() const
{
    // Qt 在 Windows 上保留每块屏幕左上角的原生坐标（尺寸按像素比缩放），
    // 左上角点必然落在该显示器的 rcMonitor 里，可以直接交给按物理像素查找的 monitorIndexAt
    const QScreen* current = screen();
    if (current == nullptr)
    {
        return 0;
    }
    return win::monitorIndexAt(current->geometry().topLeft());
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
    const bool wantBlur =
        !solid && m_backdropFrame.isNull() && m_backdrop.isNull() && settings().backgroundBlur > 0;
    if (!win::setWindowBlurBehind(static_cast<quintptr>(winId()), wantBlur) && wantBlur)
    {
        qCDebug(lcLaunchpad) << "window blur unavailable, using solid backdrop";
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

QRect LaunchPadWindow::drawnCellRect(qsizetype index) const
{
    // 网格里每个条目固定占自己的槽位；只有被拖动的那个跟着光标走
    QRect cell = flowCellRect(index);
    // 外部拖入的让位：插入位及其之后的条目在「原位 → 下一格」之间按动画进度移动。
    // 逐格平移（而不是按偏移量整体平移）才能在跨行时也保持流式网格的排布
    if (m_dropInsertion >= 0 && m_dropProgress > 0.0 &&
        index >= static_cast<qsizetype>(m_dropInsertion))
    {
        cell = interpolatedCellRect(cell, dropPreviewCellRect(static_cast<qint32>(index) + 1),
                                    launcher::easeOutCubic(m_dropProgress));
    }
    if (m_dragActive && index == m_dragFrom && !cell.isEmpty())
    {
        cell.translate(m_cursorPos - m_dragPressPos);
    }
    // 入场 / 退场：整格按 dock 边滑入滑出；叠加在让位与拖动之后，三者不会同时出现
    // 拖动 / 外部拖入期间不叠加波浪偏移：两者都从 drawnCellRect 派生，叠在一起会错位
    if (m_slidePhase != SlidePhase::Idle && !m_dragActive && m_dropInsertion < 0 && !cell.isEmpty())
    {
        cell.translate(cellSlideOffset(index));
    }
    return cell;
}

qint32 LaunchPadWindow::slotOf(qsizetype index) const
{
    if (index < 0 || index >= m_filtered.size())
    {
        return -1;
    }
    // 数据层给了网格槽位就用它（允许空洞）；没给（例如测试里的假数据源）就按顺序紧排
    const qint32 slot = m_filtered.at(index).slot;
    return slot >= 0 ? slot : static_cast<qint32>(index);
}

qint32 LaunchPadWindow::columnOf(qsizetype index, qint32 columns) const
{
    const qint32 slot = slotOf(index);
    if (slot < 0)
    {
        return 0;
    }
    // 列号 = 槽位对行宽取余：槽位可以留空，因此不能用条目下标直接取余
    return slot % qMax<qint32>(1, columns);
}

qint32 LaunchPadWindow::labelExtent() const
{
    // 名称行占高：只在显示名称时占位（图标在「图标区」居中依赖它，两处必须同一口径）
    return settings().showNames ? kLabelGap + fontMetrics().height() : 0;
}

QRect LaunchPadWindow::flowCellRect(qsizetype index) const
{
    if (index < 0 || m_flowColumns < 1 || m_cellSize.width() <= 0)
    {
        return {};
    }
    // index 是条目下标，格子位置由它的网格槽位决定（槽位可以不连续，中间留空）。
    // 换算本身在 launcher::LaunchPadGrid 里（纯几何，可无 GUI 单测）
    const qint32 slot = slotOf(index);
    if (slot < 0)
    {
        return {};
    }
    const launcher::LaunchPadGrid grid{m_cellSize, m_gridOrigin,
                                       static_cast<qsizetype>(m_flowColumns)};
    return launcher::cellRectForSlot(grid, slot);
}

QPoint LaunchPadWindow::dragCenter() const
{
    if (!m_dragActive || m_dragFrom < 0)
    {
        return {};
    }
    // 被拖图标画在「原格 + 光标位移」处，它的中心就是判定落点的依据
    const QRect cell = drawnCellRect(m_dragFrom);
    return cell.isValid() ? cell.center() : QPoint();
}

qint32 LaunchPadWindow::dropSlotAt(const QPoint& position) const
{
    if (m_filtered.isEmpty())
    {
        return -1;
    }
    // 判定规则在 launcher::LaunchPadGrid 里（纯几何，可无 GUI 单测）；
    // 已占槽位用缓存列表，不在每次拖动帧里扫一遍条目
    const launcher::LaunchPadGrid grid{m_cellSize, m_gridOrigin,
                                       static_cast<qsizetype>(m_flowColumns)};
    return launcher::dropSlotFor(grid, m_gridArea, position, m_occupiedSlots);
}

qint32 LaunchPadWindow::insertionIndexAt(const QPoint& position) const
{
    if (m_filtered.isEmpty() || m_cellSize.width() <= 0 || m_cellSize.height() <= 0 ||
        m_flowColumns < 1)
    {
        return 0;
    }
    // 判定规则在 launcher::insertionIndexFor() 里（纯几何，可无 GUI 单测）；
    // 已占槽位用缓存列表，不在每次拖动帧里扫一遍条目
    const launcher::LaunchPadGrid grid{m_cellSize, m_gridOrigin,
                                       static_cast<qsizetype>(m_flowColumns)};
    return launcher::insertionIndexFor(grid, position, m_occupiedSlots);
}

QRect LaunchPadWindow::dropPreviewCellRect(qint32 insertion) const
{
    if (m_cellSize.width() <= 0 || m_cellSize.height() <= 0 || m_flowColumns < 1)
    {
        return {};
    }
    if (insertion >= 0 && insertion < static_cast<qint32>(m_filtered.size()))
    {
        // 插入位落在某个条目上：占位格就是它的格子，它连同其后的条目整体后移
        return flowCellRect(insertion);
    }
    if (insertion != static_cast<qint32>(m_filtered.size()))
    {
        return {};
    }
    // 追加到末尾：占位落在「最后一个条目的下一格」；空列表就是第 0 格
    qint32 slot = 0;
    if (!m_filtered.isEmpty())
    {
        const qint32 lastSlot = slotOf(m_filtered.size() - 1);
        if (lastSlot < 0)
        {
            return {};
        }
        slot = lastSlot + 1;
    }
    const launcher::LaunchPadGrid grid{m_cellSize, m_gridOrigin,
                                       static_cast<qsizetype>(m_flowColumns)};
    return launcher::cellRectForSlot(grid, slot);
}

void LaunchPadWindow::drawDropPlaceholder(QPainter& painter)
{
    if (m_dropInsertion < 0 || m_dropProgress <= 0.0)
    {
        return;
    }
    const QRect cell = dropPreviewCellRect(m_dropInsertion);
    if (cell.isEmpty())
    {
        return;
    }
    // 占位格按动画进度淡入：一层很淡的 accent 底 + 虚线边框，浅色壁纸上也能看清落点。
    // 只用画笔画刷，不分配位图、不做 IO（paintEvent 每帧都会走到这里）
    const qreal eased = launcher::easeOutCubic(m_dropProgress);
    const QColor accent =
        m_skin.colors.selection.isValid() ? m_skin.colors.selection : QColor(120, 160, 255);
    QColor fill = accent;
    fill.setAlpha(qRound(64.0 * eased));
    fill = render::blendedOpacity(fill, m_skin.opacity);
    QColor border = accent;
    border.setAlpha(qRound(210.0 * eased));
    border = render::blendedOpacity(border, m_skin.opacity);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(border, 1.0, Qt::DashLine));
    painter.setBrush(fill);
    painter.drawRoundedRect(
        QRectF(cell.adjusted(kDragGridInset, kDragGridInset, -kDragGridInset, -kDragGridInset)),
        kCellRadius, kCellRadius);
    painter.restore();
}

void LaunchPadWindow::onExternalDragMoved(const QPoint& globalPosition)
{
    const qint32 insertion = insertionIndexAt(mapFromGlobal(globalPosition));
    if (insertion == m_dropInsertion)
    {
        // 同一格内的移动不必重启动画：否则拖动过程中会一直从 0 重新播放，反而更晃
        return;
    }
    m_dropInsertion = insertion;
    m_dropExpanding = true;
    // 预览多占一格：内容高度 / 滚动范围要跟着加一行，被让位的末行与末尾占位格才在
    // 可绘制、可滚动范围内（松手 / 拖离时由 resetDropPreview() 恢复）
    updateContentExtent();
    if (m_dropProgress <= 0.0)
    {
        // 从「没有占位」进入：让位动画从 0 长到 1
        startDropAnimation();
    }
    // 进度已经到 1 时直接换目标（格子已排开，再播一次只会让条目来回抽动）。
    // 插入位变了会改内容高度与滚动条，这里整窗重绘一次（只在跨格时发生，不是每帧成本）
    update();
}

void LaunchPadWindow::onExternalDragActiveChanged(bool active)
{
    if (active)
    {
        // 拖外部文件时用户只关心落点：悬停高亮、选中高亮与批量编辑角标全部让位
        m_hoverIndex = -1;
        m_selected = -1;
        if (m_batchEditing)
        {
            setBatchEditing(false);
        }
        setCursor(Qt::DragCopyCursor);
        // 上一次拖拽可能还在收回途中：重新拖入时让动画从这个进度继续展开，不闪回 0
        m_dropExpanding = true;
        if (m_dropInsertion >= 0 && m_dropProgress < 1.0)
        {
            startDropAnimation();
        }
        update();
        return;
    }

    unsetCursor();
    m_dropExpanding = false;
    if (m_dropInsertion < 0)
    {
        // 没有占位可收：确保定时器不再空转
        m_dropAnimationTimer.stop();
        m_dropProgress = 0.0;
        update();
        return;
    }
    // 拖离 / 松手：让位动画反向收回，占位格随之淡出；到 0 后由 advanceDropAnimation() 清掉下标
    startDropAnimation();
}

void LaunchPadWindow::onExternalPathsDropped(const QStringList& paths, const QPoint& globalPosition)
{
    // 必须用松手坐标重新算一次插入下标：dragActiveChanged(false) 刚被发过，
    // 保存的中间状态可能已经过期（最后一次 DragMove 的坐标不等于松手坐标）
    const qint32 insertion = insertionIndexAt(mapFromGlobal(globalPosition));
    // 落盘由上层负责，窗口先收掉占位与动画：refresh() 会重建列表，留着旧下标只会画错格子
    resetDropPreview();
    update();
    emit entriesDropped(paths, insertion);
}

void LaunchPadWindow::resetDropPreview()
{
    if (m_dropInsertion < 0)
    {
        // 没有预览态：只确保定时器不空转（避免 refresh / hide 反复重算内容高度）
        m_dropAnimationTimer.stop();
        m_dropProgress = 0.0;
        m_dropExpanding = false;
        m_dropLastTickMs = 0;
        return;
    }
    m_dropAnimationTimer.stop();
    m_dropInsertion = -1;
    m_dropProgress = 0.0;
    m_dropExpanding = false;
    m_dropLastTickMs = 0;
    // 预览多占的那一格要还回去：内容高度、滚动范围与滚动条都回到真实条目数
    updateContentExtent();
}

void LaunchPadWindow::startDropAnimation()
{
    if (m_dropAnimationTimer.isActive())
    {
        // 已经在跑：不重置时钟，否则连续的 start 会把时间基准反复归零、动画几乎不前进
        return;
    }
    m_dropAnimationClock.restart();
    m_dropLastTickMs = 0;
    m_dropAnimationTimer.start();
}

void LaunchPadWindow::advanceDropAnimation()
{
    const qint64 now = m_dropAnimationClock.elapsed();
    const qint64 elapsedMs = qMax<qint64>(0, now - m_dropLastTickMs);
    m_dropLastTickMs = now;
    // 按实际经过时间推进：掉一帧不会让动画走走停停，总时长仍然接近 kDropShiftDurationMs
    const qreal step = static_cast<qreal>(elapsedMs) / static_cast<qreal>(kDropShiftDurationMs);
    const bool expanding = m_dropExpanding;
    m_dropProgress = qBound<qreal>(0.0, m_dropProgress + (expanding ? step : -step), 1.0);

    if ((expanding && m_dropProgress >= 1.0) || (!expanding && m_dropProgress <= 0.0))
    {
        m_dropAnimationTimer.stop();
        if (!expanding)
        {
            // 收回完成：占位下标真正清空，内容高度回到真实条目数；滚动条可能随之消失，
            // 动画已经结束，这里整窗重绘一次不算每帧成本
            m_dropInsertion = -1;
            updateContentExtent();
            update();
            return;
        }
    }
    // 动画只用重画网格区域（含预览多出来的一格），不整窗重绘壁纸与空态
    update(paintClipRect());
}

void LaunchPadWindow::setScrollOffset(qint32 offset)
{
    const qint32 clamped = qBound<qint32>(0, offset, m_maxScroll);
    if (clamped == m_scrollOffset)
    {
        return;
    }
    m_scrollOffset = clamped;
    // 排版原点随滚动量整体上移，命中测试与绘制都从它派生，因此只改这一个值
    m_gridOrigin.setY(m_gridArea.top() - m_scrollOffset);
    invalidateDragGridCache();
    update();
}

qsizetype LaunchPadWindow::indexAt(const QPoint& position) const
{
    const qint32 slot = slotAtPosition(position);
    if (slot < 0)
    {
        return -1;
    }
    // 槽位可以不连续：按「槽位 → 下标」缓存查表，命中不再扫全表
    const auto found = m_slotToIndex.constFind(slot);
    return found == m_slotToIndex.constEnd() ? -1 : found.value();
}

qint32 LaunchPadWindow::slotAtPosition(const QPoint& position) const
{
    if (m_cellSize.width() <= 0 || m_cellSize.height() <= 0 || m_flowColumns < 1)
    {
        return -1;
    }
    if (!m_gridArea.contains(position))
    {
        return -1;
    }
    const qint32 relativeX = position.x() - m_gridOrigin.x();
    const qint32 relativeY = position.y() - m_gridOrigin.y();
    if (relativeX < 0 || relativeY < 0)
    {
        return -1;
    }
    const qsizetype column = relativeX / m_cellSize.width();
    const qsizetype row = relativeY / m_cellSize.height();
    if (column >= m_flowColumns)
    {
        return -1;
    }
    return static_cast<qint32>(row * m_flowColumns + column);
}

void LaunchPadWindow::drawCell(QPainter& painter, qsizetype pageLocalIndex, bool forceDraw)
{
    // 单页布局：页内下标就是过滤结果里的全局下标
    const qsizetype globalIndex = pageLocalIndex;
    if (globalIndex < 0 || globalIndex >= m_filtered.size())
    {
        return;
    }

    // 拖动预览：被拖条目按光标位移跟着走，其余条目按落点平移让位
    const QRect cell = drawnCellRect(pageLocalIndex);
    if (cell.isEmpty() || (!forceDraw && !cell.intersects(paintClipRect())))
    {
        return;
    }

    // 外部拖入期间不画选中 / 悬停高亮：此刻用户关心的是「新图标落在哪」，
    // 高亮只会和虚线占位格抢视线；拖动进入时上层已经清掉这两个状态，这里再兜一道
    const bool externalDropActive = m_dropInsertion >= 0;
    if (!externalDropActive && (globalIndex == m_selected || pageLocalIndex == m_hoverIndex))
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(globalIndex == m_selected ? m_skin.colors.selection : m_skin.colors.hover);
        painter.drawRoundedRect(cell.adjusted(1, 1, -1, -1), kCellRadius, kCellRadius);
    }

    const launcher::LaunchEntry& entry = m_filtered.at(globalIndex);
    const qint32 iconSize = renderIconExtent();
    // 图标矩形与命中测试 / 角标几何共用一个算法（entryIconRect），三者不会错位
    const QRect iconRect = entryIconRect(pageLocalIndex);

    // 只贴预热好的位图：paintEvent 内绝不做图标解析（shell 解析 + 缩放是毫秒级）。
    // 三种状态统一在这里分流：已缓存 → 贴图；未预热（首帧、滚动后的头一两帧）或
    // 解析失败（负缓存里的空位图）→ 画同尺寸占位方块，等分批预热补齐
    const qreal dpr = devicePixelRatioF();
    // 选定过系统图标的条目走单独缓存；其余仍走 IconWarmCache（含负缓存）
    const QPixmap pixmap =
        (entry.iconPath.isEmpty() && entry.iconIndex >= 0)
            ? m_indexedIcons.value(entry.id)
            : m_iconCache.pixmap(entry.target, entry.iconPath, core::ItemClass::App, iconSize, dpr);
    if (!pixmap.isNull())
    {
        const QSizeF logical = pixmap.deviceIndependentSize();
        const QPointF topLeft(static_cast<qreal>(iconRect.x()) +
                                  (static_cast<qreal>(iconRect.width()) - logical.width()) / 2.0,
                              static_cast<qreal>(iconRect.y()) +
                                  (static_cast<qreal>(iconRect.height()) - logical.height()) / 2.0);
        painter.drawPixmap(topLeft, pixmap);
    }
    else
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(m_skin.colors.placeholder);
        painter.drawRoundedRect(iconRect, kCellRadius, kCellRadius);
    }

    if (settings().showNames)
    {
        // 名称：宽度受限时用省略号截断，避免长名字压到相邻格子；
        // 先画一层偏移 1px 的深色阴影再画白字，浅色壁纸上也能看清
        const QRect labelRect(cell.x() + kCellPadH, iconRect.bottom() + 1 + kLabelGap,
                              qMax<qint32>(0, cell.width() - kCellPadH * 2),
                              qMax<qint32>(0, cell.height() - kCellPadV - iconSize - kLabelGap));
        const qint32 labelFlags = Qt::AlignHCenter | Qt::AlignTop;
        const QString name =
            painter.fontMetrics().elidedText(entry.name, Qt::ElideRight, labelRect.width());
        painter.setPen(m_skin.colors.labelShadow);
        painter.drawText(labelRect.adjusted(1, 1, 1, 1), labelFlags, name);
        painter.setPen(m_skin.colors.label);
        painter.drawText(labelRect, labelFlags, name);
    }

    // 批量编辑角标画在最后：压在图标与名称之上，命中测试也优先于图标本体。
    // 放在 showNames 分支之外：不显示名称时角标同样要画；外部拖入期间一律不画
    if (!externalDropActive)
    {
        drawBadges(painter, pageLocalIndex);
    }
}

void LaunchPadWindow::invalidateDragGridCache()
{
    m_dragGridCache = QPixmap();
    m_dragGridCacheKey = 0;
}

void LaunchPadWindow::drawDragGrid(QPainter& painter)
{
    if (!m_dragActive || m_cellSize.width() <= 0 || m_cellSize.height() <= 0 || m_flowColumns < 1 ||
        m_gridArea.isEmpty())
    {
        return;
    }
    // 网格里每个格子长得一样：只缓存「一个格子」的小位图，每帧按格子贴图。
    // 这样既不逐帧重画上百个虚线圆角，也不会为了缓存整块网格分配几十 MB
    const quint32 key = static_cast<quint32>(m_cellSize.width()) * 10007u ^
                        static_cast<quint32>(m_cellSize.height()) * 1009u ^
                        m_skin.colors.panelBorder.rgba() ^
                        (static_cast<quint32>(m_skin.opacity) << 24);
    if (m_dragGridCache.isNull() || key != m_dragGridCacheKey)
    {
        QColor grid = m_skin.colors.panelBorder.isValid() ? m_skin.colors.panelBorder
                                                          : QColor(255, 255, 255, 90);
        grid.setAlpha(110);
        grid = render::blendedOpacity(grid, m_skin.opacity);

        const qreal dpr = devicePixelRatioF();
        QPixmap tile(QSize(m_cellSize.width(), m_cellSize.height()) * dpr);
        tile.setDevicePixelRatio(dpr);
        tile.fill(Qt::transparent);
        {
            QPainter tilePainter(&tile);
            tilePainter.setRenderHint(QPainter::Antialiasing, true);
            tilePainter.setPen(QPen(grid, 1.0, Qt::DashLine));
            tilePainter.setBrush(Qt::NoBrush);
            tilePainter.drawRoundedRect(QRectF(QRect(QPoint(0, 0), m_cellSize)
                                                   .adjusted(kDragGridInset, kDragGridInset,
                                                             -kDragGridInset, -kDragGridInset)),
                                        kCellRadius, kCellRadius);
        }
        m_dragGridCache = tile;
        m_dragGridCacheKey = key;
    }

    // 行数要把滚动偏移算进去：m_gridOrigin.y 已经减去 m_scrollOffset
    const qsizetype rows = qMax<qsizetype>(
        1, (m_gridArea.bottom() - m_gridOrigin.y()) / qMax<qint32>(1, m_cellSize.height()) + 1);
    for (qsizetype row = 0; row < rows; ++row)
    {
        for (qsizetype column = 0; column < m_flowColumns; ++column)
        {
            const QPoint topLeft(
                m_gridOrigin.x() + static_cast<qint32>(column) * m_cellSize.width(),
                m_gridOrigin.y() + static_cast<qint32>(row) * m_cellSize.height());
            if (!QRect(topLeft, m_cellSize).intersects(m_gridArea))
            {
                continue;
            }
            painter.drawPixmap(topLeft, m_dragGridCache);
        }
    }
}

void LaunchPadWindow::repaintDragArea()
{
    // 拖动只重画「被拖图标走过的区域」+「目标格」，而不是整窗（4K
    // 全窗重绘壁纸与全部图标就是卡顿来源）
    if (m_dragFrom < 0)
    {
        return;
    }
    // 图标可能被拖到窗口任意位置：用「上一次脏矩形 ∪ 当前图标矩形 ∪ 目标格」并集
    QRect dirty = m_lastDragDirtyRect;
    const QRect iconRect = drawnCellRect(m_dragFrom).adjusted(-4, -4, 4, 4);
    dirty |= iconRect;
    const QRect targetCell = flowCellRect(m_dragFrom);  // 原格（拖动后需要重画回原样）
    dirty |= targetCell;
    if (m_dragTarget >= 0)
    {
        // 目标格若被占用，图标要重画（它没移动，只是虚线高亮变了）
        for (qsizetype index = 0; index < m_filtered.size(); ++index)
        {
            if (slotOf(index) == m_dragTarget)
            {
                dirty |= flowCellRect(index).adjusted(-4, -4, 4, 4);
                break;
            }
        }
    }
    dirty &= rect();
    if (dirty.isEmpty())
    {
        return;
    }
    m_lastDragDirtyRect = iconRect;
    update(dirty);
}

void LaunchPadWindow::drawScrollBar(QPainter& painter)
{
    if (m_maxScroll <= 0 || m_scrollBarRect.isEmpty())
    {
        return;
    }
    const QColor track = render::blendedOpacity(
        m_skin.colors.panelBorder.isValid() ? m_skin.colors.panelBorder : QColor(255, 255, 255, 60),
        m_skin.opacity);
    QColor thumb =
        m_skin.colors.selection.isValid() ? m_skin.colors.selection : QColor(120, 160, 255, 200);
    thumb = render::blendedOpacity(thumb, m_skin.opacity);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal radius = static_cast<qreal>(kScrollBarWidth) / 2.0;

    // 轨道：整条绘制范围高，低对比度
    painter.setPen(Qt::NoPen);
    painter.setBrush(track);
    painter.drawRoundedRect(QRectF(m_scrollBarRect), radius, radius);

    // 滑块：高度按可见比例，位置按滚动偏移线性映射
    const qreal visibleRatio =
        qBound<qreal>(0.08,
                      static_cast<qreal>(m_gridArea.height()) /
                          qMax<qreal>(1.0, static_cast<qreal>(m_contentHeight)),
                      1.0);
    const qint32 trackHeight = m_scrollBarRect.height();
    const qint32 thumbHeight =
        qMax<qint32>(kScrollBarWidth * 2, qRound(static_cast<qreal>(trackHeight) * visibleRatio));
    const qint32 travel = qMax<qint32>(0, trackHeight - thumbHeight);
    const qint32 thumbTop =
        m_scrollBarRect.top() +
        (m_maxScroll > 0 ? qRound(static_cast<qreal>(travel) * static_cast<qreal>(m_scrollOffset) /
                                  static_cast<qreal>(m_maxScroll))
                         : 0);
    painter.setBrush(thumb);
    painter.drawRoundedRect(QRectF(m_scrollBarRect.left(), thumbTop, kScrollBarWidth, thumbHeight),
                            radius, radius);
    painter.restore();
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
}  // namespace my_dock::ui
