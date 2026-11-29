/**
 * @file   WidgetWindow.cpp
 * @brief  小部件窗口基类的实现：置底、拖动、鼠标穿透、缩放几何与皮肤配色。
 *
 * @details
 * 窗口职责分成三块：
 * - **窗口层级**：无边框 `Qt::Tool` + `WA_TranslucentBackground`，不进任务栏与 Alt+Tab；
 *   显示后与每次被激活后都用 `SetWindowPos(HWND_BOTTOM)` 压回 z 序底层
 *   （契约 §6，不挂 WorkerW）；
 * - **交互**：左键拖动移动，松开后经注入的回调把最终位置交还宿主；锁定后
 *   `WA_TransparentForMouseEvents` + `WS_EX_TRANSPARENT` 双重鼠标穿透；
 * - **绘制**：`paintEvent` 只贴 `applySkin()` 缓存好的颜色与圆角，再调 `paintContent()`，
 *   绘制路径里没有 IO、没有日志、没有大对象分配。
 *
 * @note
 * - `WS_EX_TRANSPARENT` 需要窗口是分层窗口才生效；`Qt::WA_TranslucentBackground`
 *   会让 Qt 打开 `WS_EX_LAYERED`，两者是配套的，不要去掉任何一个。
 * - 置底与穿透都要原生句柄，因此统一等到 `showEvent` 里设置；`setLocked()` 在窗口
 *   尚未创建句柄时只设置 Qt 属性，句柄创建后再补齐扩展样式。
 * - 非 Windows 平台（以及 Qt 的 minimal / offscreen 平台）跳过全部 Win32 调用：
 *   那些平台的 `winId()` 不是真正的 HWND，调用 SetWindowPos 只会失败。
 *
 * @warning `paintContent()` 是本文件的唯一绘制扩展点；派生类覆写 `paintEvent` 会绕过
 *          背景与透明度口径，请不要这么做。
 */
#include <QColor>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QRectF>
#include <QShowEvent>
#include <QString>
#include <QTimer>
#include <QtGlobal>
#include <QtMath>
#include <utility>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetWindow.hpp"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 判断当前平台是否能安全调用 Win32 窗口 API。
 * @return Windows 平台且 Qt 使用真实窗口系统时返回 true。
 * @note 在 minimal / offscreen 平台（无头自测、ctest）上 `winId()` 不是真正的 HWND，
 *       调用 SetWindowPos / SetWindowLongPtr 只会失败并污染错误码，因此直接跳过。
 */
bool hasNativeWindow()
{
#ifdef Q_OS_WIN
    return QGuiApplication::platformName().compare(QStringLiteral("windows"),
                                                   Qt::CaseInsensitive) == 0;
#else
    return false;
#endif
}
}  // namespace

WidgetWindow::WidgetWindow(QWidget* parent) : QWidget(parent)
{
    initWindowFlags();
    applyScaleGeometry();
}

WidgetWindow::~WidgetWindow() = default;

void WidgetWindow::initWindowFlags()
{
    // Tool 窗口不进任务栏与 Alt+Tab；不置顶——小部件按契约 §6 置底
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    // 显示时不抢焦点：小部件是被动显示的信息面板
    setAttribute(Qt::WA_ShowWithoutActivating);
    // 不按键也收到 mouseMove，拖动才跟手
    setMouseTracking(true);
}

void WidgetWindow::setContext(WidgetContext* context)
{
    if (m_context == context)
    {
        return;
    }

    if (m_context != nullptr)
    {
        // 解绑旧上下文：订阅回调用 QPointer 弱引用窗口，这里只是尽早断开通知
        m_context->setSkinChangedHandler(nullptr);
        m_context->setSettingsChangedHandler(nullptr);
    }

    m_context = context;
    if (m_context == nullptr)
    {
        return;
    }

    if (!m_typeExplicit)
    {
        m_type = m_context->type();
    }
    if (m_instanceId.isEmpty())
    {
        m_instanceId = m_context->instanceId();
    }

    // 订阅变化：QPointer 在窗口销毁后自动置空，因此上下文晚于窗口销毁也不会回调野指针
    const QPointer<WidgetWindow> guard(this);
    m_context->setSkinChangedHandler(
        [guard](const render::SkinSpec& skin)
        {
            if (guard.isNull())
            {
                return;
            }
            guard->applySkin(skin);
        });
    m_context->setSettingsChangedHandler(
        [guard](const QJsonObject& settings)
        {
            if (guard.isNull())
            {
                return;
            }
            guard->applySettings(settings);
            guard->update();
        });

    // 同步顺序：先皮肤（配色缓存），再几何（类型与缩放），最后交给 applySettings()。
    // 派生类常把设置里的数值换算成像素尺寸，必须能读到「已经按新类型缩放好」的
    // contentRect()，否则首帧会用旧尺寸排版。
    applySkin(m_context->skin());
    applyScaleGeometry();
    applySettings(m_context->settings());
    update();
}

WidgetContext* WidgetWindow::context() const
{
    return m_context;
}

void WidgetWindow::setInstanceId(const QString& instanceId)
{
    m_instanceId = instanceId;
}

QString WidgetWindow::instanceId() const
{
    return m_instanceId;
}

void WidgetWindow::setWidgetType(WidgetType type)
{
    m_type = type;
    m_typeExplicit = true;
    applyScaleGeometry();
    updateTitleCache();
}

WidgetType WidgetWindow::widgetType() const
{
    return m_type;
}

void WidgetWindow::setScreenName(const QString& screenName)
{
    m_screenName = screenName;
}

QString WidgetWindow::screenName() const
{
    return m_screenName;
}

void WidgetWindow::setScalePercent(qint32 percent)
{
    m_scalePercent = normalizedScalePercent(percent);
    applyScaleGeometry();
    applyMouseTransparency();
    updateTitleCache();
    update();
}

qint32 WidgetWindow::scalePercent() const
{
    return m_scalePercent;
}

QSize WidgetWindow::widgetWindowSize(WidgetType type, qint32 scalePercent)
{
    return my_dock::widgets::widgetWindowSize(type, scalePercent);
}

QSize WidgetWindow::contentSize() const
{
    // 与 WidgetStore 的断屏拉回估算共用同一个折算函数；标题栏占用的高度计入窗口尺寸，
    // 否则内容区会比旧版少一条标题带（时钟这类矮窗口会被压扁）
    return widgetWindowSize(m_type, m_scalePercent);
}

QRect WidgetWindow::headerRect() const
{
    const qint32 padding = qRound(static_cast<qreal>(kWidgetContentPadding) *
                                  static_cast<qreal>(m_scalePercent) / 100.0);
    const qint32 header = qRound(static_cast<qreal>(kWidgetHeaderHeight) *
                                 static_cast<qreal>(m_scalePercent) / 100.0);
    return QRect(padding, padding, qMax<qint32>(0, width() - 2 * padding), qMax<qint32>(0, header));
}

QRect WidgetWindow::contentRect() const
{
    const qint32 padding = qRound(static_cast<qreal>(kWidgetContentPadding) *
                                  static_cast<qreal>(m_scalePercent) / 100.0);
    const qint32 gap =
        qRound(static_cast<qreal>(kWidgetHeaderGap) * static_cast<qreal>(m_scalePercent) / 100.0);
    const QRect header = headerRect();
    return rect().adjusted(padding, padding + header.height() + gap, -padding, -padding);
}

void WidgetWindow::updateTitleCache()
{
    const qreal scale = static_cast<qreal>(m_scalePercent) / 100.0;
    m_titleFont = font();
    m_titleFont.setPixelSize(qMax<qint32>(10, qRound(12.0 * scale)));
    m_titleFont.setWeight(QFont::DemiBold);

    const QRect header = headerRect();
    const qint32 dotSide = qMax<qint32>(4, qRound(6.0 * scale));
    const qint32 gap = qRound(6.0 * scale);
    const qint32 textWidth = qMax<qint32>(0, header.width() - dotSide - gap * 2);
    const QFontMetrics metrics(m_titleFont);
    m_titleText =
        metrics.elidedText(widgets::widgetTypeDisplayName(m_type), Qt::ElideRight, textWidth);
}

void WidgetWindow::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateTitleCache();
}
void WidgetWindow::setLocked(bool locked)
{
    if (m_locked == locked)
    {
        // 重复设置同一状态也要补一次扩展样式（句柄可能刚创建完）
        applyMouseTransparency();
        return;
    }

    m_locked = locked;
    if (m_locked)
    {
        // 锁定会切断鼠标事件：正在拖动时必须主动收尾（还回 grabMouse、清拖动状态），
        // 否则要等下一个 release 才能解开，而锁定的窗口根本收不到 release。
        // 这里不回调位置处理器：本次拖动的落点没有经过用户确认，不该落盘。
        finishDrag(false);
    }
    applyMouseTransparency();
    // 光标：锁定时保持普通箭头（点击会穿透到下层窗口），解锁后交还系统默认
    if (m_locked)
    {
        setCursor(Qt::ArrowCursor);
    }
    else
    {
        unsetCursor();
    }
}

bool WidgetWindow::isLocked() const
{
    return m_locked;
}

void WidgetWindow::applySkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    updateCachedColors();
    // 派生类的缓存重建走钩子：绘制路径里不许再算配色
    onSkinChanged(m_skin);
    update();
}

const render::SkinSpec& WidgetWindow::skin() const
{
    return m_skin;
}

QColor WidgetWindow::backgroundColor() const
{
    return m_backgroundColor;
}

QColor WidgetWindow::borderColor() const
{
    return m_borderColor;
}

QColor WidgetWindow::textColor() const
{
    return m_textColor;
}

QColor WidgetWindow::blendedColor(const QColor& color) const
{
    return render::blendedOpacity(color, m_skin.opacity);
}

qint32 WidgetWindow::cornerRadius() const
{
    return m_cornerRadius;
}

void WidgetWindow::updateCachedColors()
{
    // 面板色优先，缺省退回 dock 背景色：皮肤允许只配一套颜色
    const render::SkinColors& colors = m_skin.colors;
    const QColor background =
        colors.panelBackground.isValid() ? colors.panelBackground : colors.background;
    const QColor border = colors.panelBorder.isValid() ? colors.panelBorder : colors.border;
    const QColor text = colors.text.isValid() ? colors.text : colors.label;

    // 统一口径：颜色 Alpha × 皮肤 opacity（与 SkinPainter 一致，见 docs/skin-format.md §5）
    m_backgroundColor = render::blendedOpacity(background, m_skin.opacity);
    m_borderColor = render::blendedOpacity(border, m_skin.opacity);
    m_textColor = render::blendedOpacity(text, m_skin.opacity);
    m_cornerRadius = m_skin.metrics.cornerRadius;
    m_borderWidth = m_skin.metrics.borderWidth;

    // 强调色：selection 是低饱和高亮，直接画几乎看不见；低饱和时换品牌青并提高不透明度
    QColor accent = colors.selection;
    if (!accent.isValid() || accent.hsvSaturation() < 60)
    {
        accent = QColor(0x58, 0xC8, 0xE8);
        accent.setAlpha(qMin(255, qMax(90, colors.selection.alpha() * 3)));
    }
    m_accentColor = render::blendedOpacity(accent, m_skin.opacity);
    updateTitleCache();
}

void WidgetWindow::dispose()
{
    if (m_disposed)
    {
        return;
    }
    m_disposed = true;

    // 拖动中卸载：先把鼠标还回去，否则宿主会一直收不到点击；位置不回写（实例马上要销毁）
    finishDrag(false);
    // 契约 §10.4：只调钩子，回收定时器 / 存储 / 网络是宿主在 teardown() 里的事
    onDispose();
}

bool WidgetWindow::isDisposed() const
{
    return m_disposed;
}

void WidgetWindow::setPositionChangedHandler(std::function<void(const QPoint&)> handler)
{
    m_positionChangedHandler = std::move(handler);
}

void WidgetWindow::applySettings(const QJsonObject& settings)
{
    // 基类没有自己的设置项；派生类在这里解析 settings 并重建缓存
    Q_UNUSED(settings)
}

void WidgetWindow::onDispose()
{
    // 基类不持有需要主动释放的资源（定时器与存储归宿主回收）
}

void WidgetWindow::onSkinChanged(const render::SkinSpec& skin)
{
    // 基类已经把配色折算进缓存；派生类在这里重建与皮肤相关的字体 / 渐变 / 图标
    Q_UNUSED(skin)
}

void WidgetWindow::onClicked(const QPoint& contentPos)
{
    // 基类没有可点击的内容：待办勾选、天气署名链接等交互由派生类实现
    Q_UNUSED(contentPos)
}

void WidgetWindow::paintContent(QPainter& painter, const QRect& contentRect)
{
    // 基类不画内容：派生类在这里绘制
    Q_UNUSED(painter)
    Q_UNUSED(contentRect)
}

void WidgetWindow::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)  // 透明窗口每次整块重绘

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.save();

    const qreal radius = static_cast<qreal>(qMax<qint32>(0, m_cornerRadius));
    if (m_backgroundColor.isValid() || m_borderColor.isValid())
    {
        const qreal borderWidth = static_cast<qreal>(qMax<qint32>(0, m_borderWidth));
        const qreal inset = borderWidth / 2.0;
        const QRectF box = QRectF(rect()).adjusted(inset, inset, -inset, -inset);

        // 深玻璃：顶部略亮的纵向渐变，比单色平涂更有层次
        QBrush fill(Qt::NoBrush);
        if (m_backgroundColor.isValid())
        {
            QLinearGradient gradient(box.topLeft(), box.bottomLeft());
            QColor top = m_backgroundColor.lighter(112);
            top.setAlpha(m_backgroundColor.alpha());
            gradient.setColorAt(0.0, top);
            gradient.setColorAt(1.0, m_backgroundColor);
            fill = QBrush(gradient);
        }
        painter.setBrush(fill);
        painter.setPen((m_borderWidth > 0 && m_borderColor.isValid())
                           ? QPen(m_borderColor, borderWidth)
                           : QPen(Qt::NoPen));
        painter.drawRoundedRect(box, radius, radius);
    }

    // 统一标题栏：强调色圆点 + 小部件名称 + 底部细分割线（字体与文本都在缓存里）
    const QRect header = headerRect();
    if (!header.isEmpty())
    {
        const qreal scale = static_cast<qreal>(m_scalePercent) / 100.0;
        const qint32 dotSide = qMax<qint32>(4, qRound(6.0 * scale));
        const QPointF dotCenter(header.left() + dotSide / 2.0, header.center().y() + 0.5);
        painter.setPen(Qt::NoPen);
        painter.setBrush(m_accentColor.isValid() ? m_accentColor : QColor(0x58, 0xC8, 0xE8));
        painter.drawEllipse(dotCenter, dotSide / 2.0, dotSide / 2.0);

        painter.setFont(m_titleFont);
        painter.setPen(m_textColor.isValid() ? m_textColor : QColor(Qt::white));
        const QRect textRect = header.adjusted(dotSide + qRound(6.0 * scale), 0, 0, 0);
        painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, m_titleText);

        QColor divider = m_borderColor.isValid() ? m_borderColor : m_textColor;
        divider.setAlphaF(divider.alphaF() * 0.27F);
        painter.setPen(QPen(divider, 1.0));
        const qreal dividerY = static_cast<qreal>(header.bottom()) + 0.5;
        painter.drawLine(QPointF(header.left(), dividerY), QPointF(header.right() + 1, dividerY));
    }

    painter.restore();
    paintContent(painter, contentRect());
}
void WidgetWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);

    // 原生句柄此刻才稳定存在：置底与鼠标穿透都在这里补齐
    pushToBottom();
    applyMouseTransparency();
}

void WidgetWindow::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && !m_locked && !m_disposed)
    {
        m_dragging = true;
        m_dragMoved = false;
        // 记住光标相对窗口左上角的偏移：拖动过程中窗口跟随光标，不会突然跳到光标中心
        m_dragOffset = event->globalPosition().toPoint() - geometry().topLeft();
        // 抓取鼠标：拖到窗口外松手时仍能收到 release，避免状态卡死
        if (!m_mouseGrabbed)
        {
            grabMouse();
            m_mouseGrabbed = true;
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void WidgetWindow::mouseMoveEvent(QMouseEvent* event)
{
    // 锁定的窗口既不该拖动也不该响应内容交互：事件本该被 OS 穿透掉，这里再兜一层
    if (m_locked || m_disposed)
    {
        event->ignore();
        return;
    }
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        const QPoint target = event->globalPosition().toPoint() - m_dragOffset;
        if (target != pos())
        {
            move(target);
            // 位置真的变了才算拖动：否则同一次按下后的松开会被当成单击
            m_dragMoved = true;
        }
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void WidgetWindow::mouseReleaseEvent(QMouseEvent* event)
{
    if (m_locked || m_disposed)
    {
        // 锁定/卸载后不再有拖动收尾，也不触发单击
        event->ignore();
        return;
    }
    if (event->button() == Qt::LeftButton && m_dragging)
    {
        // 先取出本次按下是否移动过：finishDrag() 会清掉状态
        const bool moved = m_dragMoved;
        const QPoint localPosition = event->position().toPoint();
        finishDrag(moved);
        if (!moved)
        {
            // 原位松开 = 单击：把内容区坐标交给派生类做命中测试（拖动不触发它）
            const QRect content = contentRect();
            if (content.contains(localPosition))
            {
                onClicked(localPosition - content.topLeft());
            }
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void WidgetWindow::finishDrag(bool reportPosition)
{
    const bool moved = m_dragMoved;
    m_dragging = false;
    m_dragMoved = false;
    if (m_mouseGrabbed)
    {
        releaseMouse();
        m_mouseGrabbed = false;
    }
    // 只点了没动、或者调用方明确要求不回调（锁定 / 卸载）：都不落盘
    if (!moved || !reportPosition)
    {
        return;
    }

    // 只在拖动结束时回写位置：拖动过程中每帧落盘会让窗口跟手变差（契约 §6）
    if (m_positionChangedHandler)
    {
        m_positionChangedHandler(pos());
    }
}

bool WidgetWindow::event(QEvent* event)
{
    const bool handled = QWidget::event(event);
    // 被点击后 Windows 会把窗口提到最前：立刻压回底层，保持「置底」语义（契约 §6）
    if (event->type() == QEvent::WindowActivate)
    {
        pushToBottom();
    }
    return handled;
}

void WidgetWindow::contextMenuEvent(QContextMenuEvent* event)
{
    // 锁定 / 已卸载的窗口不弹菜单：锁定靠 WA_TransparentForMouseEvents 只挡得住鼠标，
    // 键盘的 Menu 键仍然会走到这里（契约 §6）
    if (m_locked || m_disposed)
    {
        event->ignore();
        return;
    }
    // 所有小部件共用同一个右键菜单：宿主层统一「删除」，各部件不用各写一份
    const std::unique_ptr<QMenu> menu(createContextMenu());
    if (menu == nullptr)
    {
        event->ignore();
        return;
    }
    // 菜单项的副作用在 createContextMenu() 里接好；exec() 是嵌套事件循环，
    // 删除必须等它返回后再做——否则会在菜单自己的事件循环里销毁本窗口
    menu->exec(event->globalPos());
    consumeRemoveRequest();
}

void WidgetWindow::consumeRemoveRequest()
{
    if (!m_removeRequested)
    {
        return;
    }
    m_removeRequested = false;
    WidgetContext* context = m_context;
    if (context != nullptr)
    {
        // 宿主会 dispose + deleteLater：本函数返回前 this 仍然有效，之后不再碰成员
        context->requestRemove();
    }
}

QMenu* WidgetWindow::createContextMenu()
{
    // 无父对象：菜单由调用方的 unique_ptr 独占，避免"Qt 父对象 + unique_ptr"双重持有
    auto* menu = new QMenu();
    menu->setObjectName(QStringLiteral("widgetContextMenu"));
    // 圆角 + 半透明需要无边框 + 分层窗口，否则 Windows 会用窗口底色填满圆角、alpha 不参与合成
    menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint |
                         Qt::NoDropShadowWindowHint);
    menu->setAttribute(Qt::WA_TranslucentBackground);
    // 用皮肤色给菜单上色：小部件是自绘窗口，默认菜单在深色壁纸上对比度不够
    const QColor background = backgroundColor();
    const QColor text = textColor();
    const QColor border = borderColor();
    const render::SkinSpec& currentSkin = skin();
    QColor hover = render::blendedOpacity(currentSkin.colors.hover, currentSkin.opacity);
    if (!hover.isValid())
    {
        hover = QColor(text.red(), text.green(), text.blue(), 60);
    }
    if (background.isValid() && text.isValid())
    {
        const QString borderColor =
            border.isValid() ? border.name(QColor::HexArgb) : QStringLiteral("transparent");
        menu->setStyleSheet(QStringLiteral("QMenu{background:%1;color:%2;border:1px solid %3;"
                                           "padding:4px;border-radius:6px;}"
                                           "QMenu::item{padding:6px 18px;border-radius:4px;}"
                                           "QMenu::item:selected{background:%4;}")
                                .arg(background.name(QColor::HexArgb), text.name(QColor::HexArgb),
                                     borderColor, hover.name(QColor::HexArgb)));
    }
    QAction* removeAction = menu->addAction(tr("删除"));
    removeAction->setObjectName(QStringLiteral("removeInstance"));
    // 只登记「用户选了删除」：真正的删除由 contextMenuEvent 在 exec() 返回后触发，
    // 避免在菜单的嵌套事件循环里销毁本窗口
    connect(removeAction, &QAction::triggered, this,
            [this]()
            {
                m_removeRequested = true;
            });
    return menu;
}
void WidgetWindow::pushToBottom()
{
    if (!hasNativeWindow())
    {
        return;
    }
#ifdef Q_OS_WIN
    // 与 applyMouseTransparency() 一致：句柄还没创建时交给 showEvent 补，避免空句柄调用
    if (windowHandle() == nullptr)
    {
        return;
    }
    const auto handle = reinterpret_cast<HWND>(winId());
    if (handle == nullptr)
    {
        return;
    }
    // 不改位置、尺寸、激活状态，只调整 z 序：放到最底层
    SetWindowPos(handle, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#endif
}

void WidgetWindow::revealTemporarily(qint32 durationMs)
{
    if (m_disposed || !hasNativeWindow() || windowHandle() == nullptr)
    {
        return;
    }
    if (durationMs <= 0)
    {
        // 契约：<= 0 等于「不要浮起」，直接落回最底层，不能把窗口永久钉在最前
        pushToBottom();
        return;
    }
    // raise() 在各平台都等价于「不激活地提到最前」（Windows 上是 HWND_TOP + SWP_NOACTIVATE），
    // 不用手搓 SetWindowPos：不激活就不会触发 WindowActivate → pushToBottom
    raise();
    // 置底窗口在 z 序变化后不一定会收到新的绘制请求：强制重画一次，否则要等下一次
    // 前台切换（例如按 Win 打开开始菜单）才会被 DWM 合成出来，表现为「添加后没反应」
    update();
    repaint();
    if (m_revealTimer == nullptr)
    {
        m_revealTimer = new QTimer(this);
        m_revealTimer->setSingleShot(true);
        connect(m_revealTimer, &QTimer::timeout, this,
                [this]()
                {
                    pushToBottom();
                });
    }
    // start() 会重排同一个定时器：连续新增实例时只有最后一次生效，不叠加回调
    m_revealTimer->start(durationMs);
}
void WidgetWindow::applyMouseTransparency()
{
    // Qt 层面：锁定后不派发鼠标事件，光标也不会变成可拖动样式
    setAttribute(Qt::WA_TransparentForMouseEvents, m_locked);

    if (!hasNativeWindow())
    {
        return;
    }
#ifdef Q_OS_WIN
    // 句柄还没创建时只留 Qt 属性，showEvent 里会再补一次
    if (windowHandle() == nullptr)
    {
        return;
    }
    const auto handle = reinterpret_cast<HWND>(winId());
    if (handle == nullptr)
    {
        return;
    }

    // WS_EX_TRANSPARENT：让点击穿透到下面的窗口；它依赖 WS_EX_LAYERED，
    // 而 WA_TranslucentBackground 已经把窗口变成分层窗口，两者是配套的
    LONG_PTR style = GetWindowLongPtr(handle, GWL_EXSTYLE);
    const LONG_PTR previous = style;
    if (m_locked)
    {
        style |= WS_EX_TRANSPARENT;
    }
    else
    {
        style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    }
    if (style == previous)
    {
        return;
    }
    SetWindowLongPtr(handle, GWL_EXSTYLE, style);
    // 扩展样式要配 SWP_FRAMECHANGED 才会立刻生效
    SetWindowPos(handle, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
#endif
}

void WidgetWindow::applyScaleGeometry()
{
    const QSize size = contentSize();
    if (size.isValid() && !size.isEmpty())
    {
        resize(size);
    }
}
}  // namespace my_dock::widgets
