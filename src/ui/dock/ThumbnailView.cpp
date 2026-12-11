/**
 * @file   ThumbnailView.cpp
 * @brief  ThumbnailView 实现：DWM 缩略图注册、统一放大内核接入、几何与绘制。
 *
 * @details
 * DwmRegisterThumbnail 建立一条从源窗口到本窗口的合成管线，
 * DwmUpdateThumbnailProperties 设置目标矩形（窗口客户区坐标、物理像素）并启用渲染。
 * 槽的逻辑坐标需乘以 devicePixelRatio 后传入。
 *
 * 悬停放大走与 dock 图标同一套内核（dock::computeMagnifyLayout）：
 * - 条目 = 每个槽的基准宽度，间距 / 内边距沿用几何常量，基准尺寸取槽宽（sigma = 1.2 × 槽宽）；
 * - 光标来自动画器（弹簧平滑后的静止坐标），倍率上界 = 1 + (kPreviewHoverScale - 1) × 强度；
 * - 内核给出逐槽倍率、逐槽中心位移与两端增长量，本文件据此重建槽矩形与窗口几何；
 * - 窗口在主轴上按 leadingGrowth 平移（增长往哪边，窗口就往哪边挪），交叉轴上贴 dock 的近边
 *   固定、只朝屏幕内侧长；左右停靠没有朝 dock 的交叉轴边，高度以图标中心为轴上下对称生长。
 * 逐槽矩形 = 静止中心 + 内核位移 + leadingGrowth，宽高同时乘倍率（缩略图宽高比因此不变），
 * 再由 DWM 把源窗口拉伸填进这个矩形。
 *
 * 缩略图关系只在 show() 里注册一次，动画期间只刷目标矩形：重注册会闪。
 * 逐帧链路分成两个节拍：弹簧按 5ms 推进（约 200Hz），而窗口几何与 DWM 目标矩形
 * 按 DWM 的合成节拍（约 60fps）提交，节流窗口内被丢掉的那一帧由一次性定时器补上。
 * 绘制内容完全由已提交的槽矩形与窗口尺寸决定，所以重绘与提交同拍，不会画出被窗口裁掉的边框。
 *
 * 本窗口接收鼠标：光标停在槽上时显示手型，左键点中槽则发出 slotActivated()，
 * 由 DockWindow 把目标窗口提到前台。窗口因此不能用 Qt::WindowTransparentForInput
 * （那样点击会穿透到桌面），改用 Qt::WindowDoesNotAcceptFocus + WA_ShowWithoutActivating
 * 保证点击时不抢前台焦点、也不激活预览条自身。
 *
 * @note
 * - DwmRegisterThumbnail 只需要目标窗口句柄和本窗口句柄，不需要目标进程权限。
 * - DWM 缩略图关系与目标窗口的可见性无关：最小化或在其他桌面的窗口也能显示。
 * - 无头平台（minimal / offscreen）没有真正可注册的窗口：只跳过注册，几何照常算，
 *   槽的关系句柄留 0（widget 层用例靠这条链路断言布局与动画）。
 * - 注销关系必须在 HWND 仍有效时调用；DockWindow 析构 → ThumbnailView 析构 →
 *   此时父窗口还存在，DWM 调用是安全的。
 * - 槽矩形统一由 slotRect() 产出：paintEvent、updateDestinations 与点击命中都用它，
 *   三处一旦各写一份公式就会出现「看到的位置点不到」。
 */
#include <QColor>
#include <QEnterEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QScreen>
#include <algorithm>
#include <cmath>

#include "dock/DockLayout.hpp"
#include "dock/MagnifyLayout.hpp"
#include "render/SkinLoader.hpp"
#include "ui/dock/ThumbnailView.hpp"

// clang-format off
// windows.h 必须先于 dwmapi.h
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
// clang-format on

namespace my_dock::ui
{
namespace
{
/// 槽圆角（逻辑像素）。
constexpr qint32 kSlotRadius = 6;
}  // namespace

ThumbnailView::ThumbnailView(QWidget* parent)
    : QWidget(parent), m_skin(render::SkinLoader::defaultSpec())
{
    // 不再带 Qt::WindowTransparentForInput：点击缩略图必须由本窗口接收。
    // 不抢焦点靠 WindowDoesNotAcceptFocus（WS_EX_NOACTIVATE），
    // 配合 WA_ShowWithoutActivating 保证弹出 / 点击都不会激活预览条本身
    setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                   Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_NoSystemBackground);
    // 槽上要显示手型光标，需要收到鼠标移动事件
    setMouseTracking(true);

    // 动画器每推进一帧就重排一次：槽矩形、窗口几何与 DWM 目标矩形都在这条链路上
    connect(&m_animator, &MagnifyAnimator::updated, this, &ThumbnailView::applyFrame);

    // 提交节流：弹簧按 5ms 一拍推进，几何与 DWM 只按 DWM 的合成节拍（约 60fps）提交。
    // 定时器负责把节流窗口内被丢掉的那一帧在节拍点补上（弹簧收敛后不再有 updated()）
    m_commitTimer.setSingleShot(true);
    m_commitTimer.setInterval(kCommitIntervalMs);
    connect(&m_commitTimer, &QTimer::timeout, this, &ThumbnailView::applyFrame);

    QWidget::hide();
}

void ThumbnailView::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    update();
}

ThumbnailView::~ThumbnailView()
{
    unregisterAll();
}

QSize ThumbnailView::baseSlotSize() const
{
    return QSize(kSlotWidth, kSlotHeight);
}

QSize ThumbnailView::basePanelSize() const
{
    const qsizetype count = m_slots.size();
    if (count <= 0)
    {
        return {};
    }
    // 与旧固定槽宽布局逐像素一致：两侧内边距 + 全部槽 + 槽间间距
    const qint32 count32 = static_cast<qint32>(count);
    const qint32 width = 2 * kPadding + count32 * kSlotWidth + (count32 - 1) * kSlotSpacing;
    return QSize(width, kSlotHeight + 2 * kPadding);
}

QRect ThumbnailView::screenAreaFor(const QRect& anchorRect) const
{
#ifdef MYDOCK_TESTING
    if (!m_testScreenArea.isEmpty())
    {
        return m_testScreenArea;
    }
#endif
    const QScreen* screen = QGuiApplication::screenAt(anchorRect.center());
    if (screen == nullptr)
    {
        // 多屏切换瞬间 screenAt 可能返回空：退回主屏的可用区，至少不会算到屏幕外
        screen = QGuiApplication::primaryScreen();
    }
    if (screen == nullptr)
    {
        return {};
    }
    return screen->availableGeometry();
}

qreal ThumbnailView::magnifyRowEnd() const
{
    const qsizetype count = m_slots.size();
    if (count <= 0)
    {
        return 0.0;
    }
    const qreal width = static_cast<qreal>(kSlotWidth);
    return static_cast<qreal>(count) * width + static_cast<qreal>(count - 1) * kSlotSpacing;
}

qreal ThumbnailView::magnifyCursorFor(const QPointF& globalPosition) const
{
    if (m_basePanel.isEmpty())
    {
        return 0.0;
    }
    // 内核的静止坐标系以首槽左缘为 0。窗口在主轴上按 leadingGrowth 平移，
    // 因此「屏幕坐标 − 静止窗口原点 − 内边距」就是静止坐标，与当前帧的平移量无关。
    return globalPosition.x() - static_cast<qreal>(m_basePanel.left()) - kPadding;
}

qreal ThumbnailView::clampedMagnifyCursor() const
{
    const qreal raw = m_animator.cursor();
    if (!std::isfinite(raw))
    {
        // 非有限值不能漏进内核：它会一路乘到槽尺寸与窗口矩形里
        return 0.0;
    }
    // 夹的是弹簧值本身：阻尼比 0.9 会过冲，目标为 0 时值会短暂为负，
    // 而内核把 cursor < 0 当「没有光标」返回全 1 / 零增长 → 整条预览条闪缩
    return std::clamp(raw, 0.0, std::max<qreal>(0.0, magnifyRowEnd()));
}

ThumbnailView::MagnifySlack ThumbnailView::magnifySlack() const
{
    MagnifySlack slack;
    if (m_basePanel.isEmpty())
    {
        return slack;
    }

    // 朝屏幕内侧的余量 = 静止窗口到可用区边界的距离；没有可用区信息时给一个窗口宽度，
    // 让放大照常生效（此时窗口几何的夹取是唯一的约束）
    const qreal fallback = static_cast<qreal>(m_basePanel.width());
    const qreal leadingRoom = m_screenArea.isEmpty()
                                  ? fallback
                                  : static_cast<qreal>(m_basePanel.left() - m_screenArea.left());
    const qreal trailingRoom = m_screenArea.isEmpty()
                                   ? fallback
                                   : static_cast<qreal>(m_screenArea.right() + 1 -
                                                        (m_basePanel.left() + m_basePanel.width()));

    // 贴 dock 的一侧必须传 0：往那侧长会盖住 dock 图标。内核会把被夹掉的增长
    // 全部导向另一侧（单侧为 0 只表示方向受限，不禁止放大）
    slack.leading = (m_dockEdge == Qt::LeftEdge) ? 0.0 : std::max<qreal>(0.0, leadingRoom);
    slack.trailing = (m_dockEdge == Qt::RightEdge) ? 0.0 : std::max<qreal>(0.0, trailingRoom);
    return slack;
}

void ThumbnailView::show(const QList<QPair<quintptr, QString>>& handles, const QRect& anchorRect,
                         Qt::Edge dockEdge)
{
    // 每次弹出都从静止布局开始：上一次的悬停槽、手型光标、放大强度与槽矩形都不能带到新一轮
    m_hoverSlot = -1;
    unsetCursor();
    m_animator.snapTo(0.0, 0.0);
    m_animator.setActive(false);

    if (handles.isEmpty())
    {
        hide();
        return;
    }

    // 无头平台（minimal / offscreen）没有真正的 DWM 窗口，注册缩略图没有意义：
    // 只跳过注册，槽位与几何照常建立（关系句柄留 0），widget 层用例能断言布局与动画
    const QString platform = QGuiApplication::platformName();
    const bool headless =
        platform == QLatin1String("minimal") || platform == QLatin1String("offscreen");
    if (!headless)
    {
        // DWM 组合未开启时注册没有意义；调用 hide() 避免残留前次显示状态
        BOOL dwmEnabled = FALSE;
        if (FAILED(DwmIsCompositionEnabled(&dwmEnabled)) || !dwmEnabled)
        {
            hide();
            return;
        }
    }

    // 注销旧的关系
    unregisterAll();
    // 锚点、停靠边与屏幕可用区留一份：动画每帧都要用它们重算窗口位置
    m_anchorRect = anchorRect;
    m_dockEdge = dockEdge;
    m_screenArea = screenAreaFor(anchorRect);

    // 注册新关系（最多 kMaxThumbnails 个）。winId() 只在真的要注册时取：
    // 无头平台的 winId() 不是真实 HWND，拿去注册会破坏窗口栈
    const qsizetype count =
        qMin(static_cast<qsizetype>(handles.size()), static_cast<qsizetype>(kMaxThumbnails));
    const HWND self = headless ? nullptr : reinterpret_cast<HWND>(static_cast<quintptr>(winId()));
    for (qsizetype i = 0; i < count; ++i)
    {
        ThumbnailSlot slot;
        slot.handle = handles.at(i).first;
        slot.title = handles.at(i).second;
        if (!headless)
        {
            HTHUMBNAIL rel = nullptr;
            const HWND src = reinterpret_cast<HWND>(handles.at(i).first);
            if (FAILED(DwmRegisterThumbnail(self, src, &rel)))
            {
                // 注册失败的窗口直接跳过：留着空槽会在面板里挖出一块黑框
                continue;
            }
            slot.rel = reinterpret_cast<quintptr>(rel);
        }
        m_slots.append(slot);
    }

    if (m_slots.isEmpty())
    {
        hide();
        return;
    }

    // 静止布局的窗口矩形：摆放按停靠边避让到 dock 外侧（底边上 / 顶边下 / 左边右 / 右边左）
    // 并夹取到屏幕可用区。之后每一帧的几何都以它为准（贴 dock 的边由 applyFrame 保持不动）
    m_basePanel = dock::previewPanelRect(m_anchorRect, basePanelSize(), m_dockEdge, m_screenArea);
    if (m_basePanel.isEmpty())
    {
        hide();
        return;
    }

    m_animator.setActive(true);
    // 新一轮从静止布局开始：清掉上一轮的提交节流状态，首帧立即提交
    m_commitTimer.stop();
    m_commitClock.invalidate();
    m_commitCount = 0;
    // 先把静止布局摆好再显示：show 之前 setGeometry 才不会闪一帧
    applyFrame();
    QWidget::show();
    updateDestinations();
}

void ThumbnailView::hide()
{
    // 收起时把光标与强度一起归零并停表：只归零强度的话弹簧会冻结在 ~1，
    // 下一次 show() 的 snapTo 之前那段窗口里还会带着上一轮的值
    m_animator.snapTo(0.0, 0.0);
    m_animator.setActive(false);
    m_commitTimer.stop();
    m_commitClock.invalidate();
    m_hoverSlot = -1;
    unsetCursor();
    m_slotRects.clear();
    m_basePanel = QRect();
    m_anchorRect = QRect();
    unregisterAll();
    QWidget::hide();
}

void ThumbnailView::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // 整体背景：颜色来自皮肤的面板配色
    p.setPen(QPen(render::blendedOpacity(m_skin.colors.panelBorder, m_skin.opacity), 1));
    p.setBrush(render::blendedOpacity(m_skin.colors.panelBackground, m_skin.opacity));
    p.drawRoundedRect(rect().adjusted(0, 0, -1, -1), kSlotRadius + kPadding / 2,
                      kSlotRadius + kPadding / 2);

    // 每个槽的边框：读当前帧的槽矩形，动画时跟着槽一起长大 / 回落
    const qsizetype n = m_slots.size();
    for (qsizetype i = 0; i < n; ++i)
    {
        p.setPen(QPen(render::blendedOpacity(m_skin.colors.panelBorder, m_skin.opacity), 1));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(slotRect(i), kSlotRadius, kSlotRadius);
    }
}

void ThumbnailView::mouseMoveEvent(QMouseEvent* event)
{
    updateHoverSlot(event->position().toPoint());
    // 光标位置与强度每帧都喂给动画器：峰值跟着弹簧平滑后的光标走，
    // 而不是只在换槽时重定向（换槽不重启动画，扫过槽时观感连续）
    m_animator.setAmount(1.0);
    m_animator.setCursor(magnifyCursorFor(event->globalPosition()), 0.0, magnifyRowEnd());
    QWidget::mouseMoveEvent(event);
}

void ThumbnailView::enterEvent(QEnterEvent* event)
{
    // 进入面板就把强度拉到 1：弹簧会把它从 0 平滑升上来，不会一帧跳到位
    m_animator.setAmount(1.0);
    // 面板可能在静止光标下「长」出来，只有 Enter 没有 mouseMove：这里用事件自带的
    // 全局坐标先喂一次光标与悬停槽，否则内核拿默认的 0 会把第 0 槽当作峰值
    const QPoint position = event->position().toPoint();
    updateHoverSlot(position);
    m_animator.setCursor(magnifyCursorFor(event->globalPosition()), 0.0, magnifyRowEnd());
    QWidget::enterEvent(event);
}

void ThumbnailView::leaveEvent(QEvent* event)
{
    // 光标离开窗口：强度回到 0，弹簧把槽与整条预览条平滑收回静止布局
    m_hoverSlot = -1;
    unsetCursor();
    m_animator.setAmount(0.0);
    QWidget::leaveEvent(event);
}

void ThumbnailView::mouseReleaseEvent(QMouseEvent* event)
{
    // 只响应左键释放：命中哪个槽就激活哪个窗口；点空白区什么都不做
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mouseReleaseEvent(event);
        return;
    }

    // 用当前帧的槽矩形做命中：动画进行中窗口在长、槽在移，点击仍要落到正确的槽上
    const qsizetype index = slotIndexAt(event->position().toPoint());
    if (index >= 0)
    {
        // 不在这里 hide()：收起时机由 DockWindow 决定（激活失败同样要收起）
        emit slotActivated(m_slots.at(index).handle);
    }
    QWidget::mouseReleaseEvent(event);
}

QRect ThumbnailView::slotRect(qsizetype index) const
{
    // 槽矩形来自当前帧的布局（动画中每帧重算）：绘制、DWM 目标矩形与点击命中
    // 必须读同一份结果，否则「看到的位置」和「点到的位置」会错开
    return m_slotRects.value(index);
}

qsizetype ThumbnailView::slotIndexAt(const QPoint& position) const
{
    const qsizetype count = m_slots.size();
    for (qsizetype index = 0; index < count; ++index)
    {
        if (slotRect(index).contains(position))
        {
            return index;
        }
    }
    return -1;
}

void ThumbnailView::unregisterAll()
{
    for (const ThumbnailSlot& slot : m_slots)
    {
        if (slot.rel != 0)
        {
            DwmUnregisterThumbnail(reinterpret_cast<HTHUMBNAIL>(slot.rel));
        }
    }
    m_slots.clear();
}

void ThumbnailView::updateDestinations()
{
    const qsizetype n = m_slots.size();
    for (qsizetype i = 0; i < n; ++i)
    {
        if (m_slots.at(i).rel == 0)
        {
            continue;
        }

        // rcDestination 相对本窗口客户区，单位是物理像素：逻辑坐标按 devicePixelRatio 换算
        const qreal ratio = devicePixelRatioF();
        const QRect slot = slotRect(i);
        const RECT dst = {qRound(static_cast<qreal>(slot.left()) * ratio),
                          qRound(static_cast<qreal>(slot.top()) * ratio),
                          qRound(static_cast<qreal>(slot.left() + slot.width()) * ratio),
                          qRound(static_cast<qreal>(slot.top() + slot.height()) * ratio)};

        DWM_THUMBNAIL_PROPERTIES props{};
        props.dwFlags = DWM_TNP_VISIBLE | DWM_TNP_RECTDESTINATION | DWM_TNP_OPACITY |
                        DWM_TNP_SOURCECLIENTAREAONLY;
        props.fVisible = TRUE;
        props.rcDestination = dst;
        props.opacity = 230;
        props.fSourceClientAreaOnly = FALSE;
        DwmUpdateThumbnailProperties(reinterpret_cast<HTHUMBNAIL>(m_slots.at(i).rel), &props);
    }
}

void ThumbnailView::updateHoverSlot(const QPoint& position)
{
    const qsizetype index = slotIndexAt(position);
    if (index == m_hoverSlot)
    {
        return;
    }
    m_hoverSlot = index;
    // 命中槽时给手型光标，提示这里可以点；离开槽就撤销，空白区保持箭头
    if (index >= 0)
    {
        setCursor(Qt::PointingHandCursor);
    }
    else
    {
        unsetCursor();
    }
}

/**
 * @brief 计算每个槽的屏幕矩形（静止中心 + 布局位移 + leadingGrowth，宽高乘倍率）。
 * @param layout 放大布局。
 * @param baseWidth 基准槽宽。
 * @param baseHeight 基准槽高。
 * @param contentHeight 内容区高度（槽在其中垂直居中）。
 * @return 槽矩形列表，长度与 layout 一致。
 */
QList<QRect> ThumbnailView::slotRectsFor(const dock::MagnifyLayout& layout, qreal baseWidth,
                                         qreal baseHeight, qreal contentHeight) const
{
    const qsizetype slotCount = layout.scales.size();
    QList<QRect> rects;
    rects.reserve(slotCount);
    for (qsizetype index = 0; index < slotCount; ++index)
    {
        const qreal scale = std::max<qreal>(1.0, layout.scales.value(index, 1.0));
        const qreal width = baseWidth * scale;
        const qreal height = baseHeight * scale;
        const qreal restCenter =
            kPadding + static_cast<qreal>(index) * (baseWidth + kSlotSpacing) + baseWidth / 2.0;
        const qreal center = restCenter + layout.offsets.value(index) + layout.leadingGrowth;
        const qreal top = kPadding + (contentHeight - height) / 2.0;
        const qint32 left = qRound(center - width / 2.0);
        const qint32 right = qRound(center + width / 2.0);
        const qint32 topEdge = qRound(top);
        const qint32 bottomEdge = qRound(top + height);
        rects.append(QRect(left, topEdge, std::max<qint32>(1, right - left),
                           std::max<qint32>(1, bottomEdge - topEdge)));
    }
    return rects;
}

/**
 * @brief 计算预览条窗口几何（主轴随两端增长展开、交叉轴贴 dock 边固定）。
 * @param layout 放大布局。
 * @param contentHeight 内容区高度。
 * @param baseHeight 基准槽高。
 * @return 夹进屏幕可用区后的窗口矩形。
 */
QRect ThumbnailView::frameGeometryFor(const dock::MagnifyLayout& layout, qreal contentHeight,
                                      qreal baseHeight) const
{
    // 4. 窗口几何：主轴宽度随两端增长量扩张，增长往哪边窗口就往哪边挪；
    //    交叉轴上贴 dock 的近边不动、只朝屏幕内侧长
    const qint32 newWidth =
        m_basePanel.width() + qRound(layout.leadingGrowth + layout.trailingGrowth);
    const qint32 newHeight = m_basePanel.height() + qRound(contentHeight - baseHeight);
    qreal left = static_cast<qreal>(m_basePanel.left()) - layout.leadingGrowth;
    qreal top = m_basePanel.top();
    switch (m_dockEdge)
    {
        case Qt::TopEdge:
            // 顶边停靠：顶边（贴 dock 的边）固定，向下长
            top = m_basePanel.top();
            break;
        case Qt::LeftEdge:
        case Qt::RightEdge:
            // 左右停靠没有朝 dock 的交叉轴边：高度以图标中心为轴上下对称生长
            top = static_cast<qreal>(m_basePanel.top()) +
                  static_cast<qreal>(m_basePanel.height() - newHeight) / 2.0;
            break;
        case Qt::BottomEdge:
        default:
            // 底边停靠（以及非法组合值的兜底）：底边固定，向上长
            top = static_cast<qreal>(m_basePanel.top() + m_basePanel.height() - newHeight);
            break;
    }

    // 夹进屏幕可用区：slack 已经保证正常情况下用不到这段（贴 dock 那侧固定、外侧有余量），
    // 只在预览条本身就被夹过、或交叉轴撞边时兜底，避免窗口跑到屏幕外
    if (!m_screenArea.isEmpty())
    {
        const qint32 maxX = std::max(m_screenArea.left(), m_screenArea.right() + 1 - newWidth);
        const qint32 maxY = std::max(m_screenArea.top(), m_screenArea.bottom() + 1 - newHeight);
        left = std::clamp(left, static_cast<qreal>(m_screenArea.left()), static_cast<qreal>(maxX));
        top = std::clamp(top, static_cast<qreal>(m_screenArea.top()), static_cast<qreal>(maxY));
    }

    const QRect frame(qRound(left), qRound(top), newWidth, newHeight);
    return frame;
}

void ThumbnailView::applyFrame()
{
    const qsizetype count = m_slots.size();
    if (count <= 0 || m_basePanel.isEmpty())
    {
        return;
    }

    // 1. 统一内核：条目长度 = 基准槽宽（缩略图都参与放大），间距与基准尺寸沿用几何常量
    dock::MagnifyInput input;
    input.items.reserve(count);
    for (qsizetype index = 0; index < count; ++index)
    {
        input.items.append(dock::MagnifyItem{static_cast<qreal>(kSlotWidth), true});
    }
    input.spacing = kSlotSpacing;
    input.referenceSize = kSlotWidth;  // sigma = 1.2 × 基准槽宽
    // 光标取夹过的弹簧值：过冲产生的负值会被内核当成「没有光标」
    input.cursor = clampedMagnifyCursor();
    // 强度 0 时上界恰好是 1.0：内核返回全 1、零增长，窗口逐像素回到静止布局
    input.maxScale = 1.0 + (dock::kPreviewHoverScale - 1.0) * m_animator.amount();
    const MagnifySlack slack = magnifySlack();
    input.slackLeading = slack.leading;
    input.slackTrailing = slack.trailing;
    const dock::MagnifyLayout layout = dock::computeMagnifyLayout(input);

    // 2. 内容区高度：最高槽决定整条预览条的高度（各槽在内容区里垂直居中）
    const QSize baseSlot = baseSlotSize();
    const qreal baseWidth = static_cast<qreal>(baseSlot.width());
    const qreal baseHeight = static_cast<qreal>(baseSlot.height());
    qreal contentHeight = baseHeight;
    for (qsizetype index = 0; index < count; ++index)
    {
        const qreal scale = std::max<qreal>(1.0, layout.scales.value(index, 1.0));
        contentHeight = std::max(contentHeight, baseHeight * scale);
    }

    // 3. 逐槽矩形：静止中心 + 内核位移 + leadingGrowth（窗口在主轴上平移了同样距离）
    const QList<QRect> rects = slotRectsFor(layout, baseWidth, baseHeight, contentHeight);

    // 4. 窗口几何：主轴宽度随两端增长量扩张，增长往哪边窗口就往哪边挪
    const QRect frame = frameGeometryFor(layout, contentHeight, baseHeight);

    // 亚像素帧：槽矩形与上一提交帧逐项相同、窗口也不用改，没有任何可见变化。
    // 弹簧在收敛尾段每拍只走零点几像素，不挡掉的话会白刷 DWM 与重绘
    if (rects == m_slotRects && frame == geometry())
    {
        return;
    }

    // 几何与 DWM 只按 DWM 的合成节拍（约 60fps）提交：弹簧是 5ms 一拍，
    // 每拍都 SetWindowPos + 逐槽 DwmUpdateThumbnailProperties 只会灌满合成器队列。
    // 节流窗口内不重绘：绘制内容完全由已提交的槽矩形与窗口尺寸决定，
    // 提前按未提交的槽矩形重绘只会画出被窗口边缘裁掉一半的边框
    if (!commitDue())
    {
        scheduleCommit();
        return;
    }

    m_slotRects = rects;
    if (geometry() != frame)
    {
        // 只在真的变了才 SetWindowPos：静止时每帧重设同一矩形会白刷一次窗口
        setGeometry(frame);
    }
    // 只刷 DWM 目标矩形：不重建窗口、不重注册缩略图，重注册会闪
    updateDestinations();
    update();
    m_commitClock.restart();
    ++m_commitCount;
}

bool ThumbnailView::commitDue() const
{
    // 测试可以用 0 关掉节流；没有时钟基准（首帧 / 刚 show）时立即提交
    return m_commitIntervalMs <= 0 || !m_commitClock.isValid() ||
           m_commitClock.elapsed() >= m_commitIntervalMs;
}

void ThumbnailView::scheduleCommit()
{
    if (m_commitIntervalMs <= 0)
    {
        return;
    }
    // 剩余时间每拍都会缩短，重启定时器即可在节拍点落到正确时刻
    const qint64 remaining = m_commitIntervalMs - m_commitClock.elapsed();
    m_commitTimer.start(static_cast<qint32>(std::max<qint64>(1, remaining)));
}

}  // namespace my_dock::ui