/**
 * @file   SegmentedControl.cpp
 * @brief  分段选择器的实现（见头文件说明）。
 */
#include <QFont>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include "ui/common/SegmentedControl.hpp"
#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{
namespace
{
/// 分段高度（逻辑像素）。
constexpr qint32 kSegmentHeight = 32;
}  // namespace

SegmentedControl::SegmentedControl(QWidget* parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void SegmentedControl::setStyle(const UiStyle& style)
{
    m_style = style;
    updateGeometry();
    update();
}

void SegmentedControl::setItems(const QStringList& items)
{
    m_items = items;
    m_hovered = -1;
    applyIndex(m_items.isEmpty() ? -1 : 0);
    updateGeometry();
    update();
}

QStringList SegmentedControl::items() const
{
    return m_items;
}

qint32 SegmentedControl::currentIndex() const
{
    return m_current;
}

void SegmentedControl::setCurrentIndex(qint32 index)
{
    applyIndex(index);
}

QSize SegmentedControl::sizeHint() const
{
    const QFontMetrics metrics(font());
    qint32 width = 0;
    for (const QString& item : m_items)
    {
        width += metrics.horizontalAdvance(item) + 2 * m_style.space4;
    }
    return QSize(qMax(width, 120), kSegmentHeight + 4);
}

QSize SegmentedControl::minimumSizeHint() const
{
    return sizeHint();
}

QRectF SegmentedControl::segmentRect(qint32 index) const
{
    if (index < 0 || index >= m_items.size() || m_items.isEmpty())
    {
        return {};
    }
    const qreal width = static_cast<qreal>(this->width()) / m_items.size();
    return QRectF(index * width, 0.0, width, kSegmentHeight);
}

qint32 SegmentedControl::indexAt(const QPointF& position) const
{
    if (m_items.isEmpty() || position.y() < 0 || position.y() > kSegmentHeight)
    {
        return -1;
    }
    const qint32 index = static_cast<qint32>(position.x() / (width() / m_items.size()));
    return qBound(0, index, m_items.size() - 1);
}

void SegmentedControl::applyIndex(qint32 index)
{
    if (m_items.isEmpty())
    {
        return;
    }
    const qint32 clamped = qBound(0, index, m_items.size() - 1);
    if (clamped == m_current)
    {
        return;
    }
    m_current = clamped;
    update();
    emit currentChanged(m_current);
}

void SegmentedControl::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF track(0.5, 0.5, width() - 1.0, kSegmentHeight);
    QPainterPath trackPath;
    trackPath.addRoundedRect(track, m_style.radiusControl, m_style.radiusControl);
    painter.fillPath(trackPath, m_style.card);
    painter.setPen(QPen(m_style.border, 1.0));
    painter.drawPath(trackPath);

    for (qint32 index = 0; index < m_items.size(); ++index)
    {
        const QRectF rect = segmentRect(index);
        if (index == m_current)
        {
            QPainterPath selected;
            selected.addRoundedRect(rect.adjusted(1.5, 1.5, -1.5, -1.5), m_style.radiusControl - 1,
                                    m_style.radiusControl - 1);
            painter.fillPath(selected, m_style.cardHover);
            painter.setPen(QPen(m_style.accent, 1.5));
            painter.drawPath(selected);
        }
        else if (index == m_hovered)
        {
            QPainterPath hovered;
            hovered.addRoundedRect(rect.adjusted(2.0, 2.0, -2.0, -2.0), m_style.radiusControl - 2,
                                   m_style.radiusControl - 2);
            painter.fillPath(hovered, m_style.cardHover);
        }

        QFont font = painter.font();
        font.setPixelSize(m_style.bodySize);
        font.setWeight(index == m_current ? QFont::DemiBold : QFont::Normal);
        painter.setFont(font);
        painter.setPen(index == m_current ? m_style.accent : m_style.textDim);
        painter.drawText(rect, Qt::AlignCenter, m_items.at(index));
    }

    if (hasFocus())
    {
        QPainterPath focus;
        focus.addRoundedRect(track.adjusted(-2, -2, 2, 2), m_style.radiusControl + 2,
                             m_style.radiusControl + 2);
        painter.setPen(QPen(m_style.accent, 2.0));
        painter.drawPath(focus);
    }
}

void SegmentedControl::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mousePressEvent(event);
        return;
    }
    const qint32 index = indexAt(event->position());
    if (index >= 0)
    {
        applyIndex(index);
    }
}

void SegmentedControl::mouseMoveEvent(QMouseEvent* event)
{
    const qint32 index = indexAt(event->position());
    if (index != m_hovered)
    {
        m_hovered = index;
        update();
    }
}

void SegmentedControl::leaveEvent(QEvent* event)
{
    m_hovered = -1;
    update();
    QWidget::leaveEvent(event);
}

void SegmentedControl::keyPressEvent(QKeyEvent* event)
{
    switch (event->key())
    {
        case Qt::Key_Left:
            applyIndex(m_current - 1);
            break;
        case Qt::Key_Right:
            applyIndex(m_current + 1);
            break;
        case Qt::Key_Home:
            applyIndex(0);
            break;
        case Qt::Key_End:
            applyIndex(m_items.size() - 1);
            break;
        default:
            QWidget::keyPressEvent(event);
            return;
    }
    event->accept();
}

void SegmentedControl::focusInEvent(QFocusEvent* event)
{
    update();
    QWidget::focusInEvent(event);
}

void SegmentedControl::focusOutEvent(QFocusEvent* event)
{
    update();
    QWidget::focusOutEvent(event);
}
}  // namespace my_dock::ui
