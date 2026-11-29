/**
 * @file   PageHeader.cpp
 * @brief  页头的实现（见头文件说明）。
 */
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QVBoxLayout>

#include "ui/common/PageHeader.hpp"
#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{
PageHeader::PageHeader(QWidget* parent) : QWidget(parent)
{
    m_root = new QHBoxLayout(this);
    m_root->setContentsMargins(0, 0, 0, m_style.space2);
    m_root->setSpacing(m_style.space4);

    auto* textColumn = new QVBoxLayout();
    textColumn->setContentsMargins(0, 0, 0, 0);
    textColumn->setSpacing(2);

    m_title = new QLabel(this);
    m_title->setTextInteractionFlags(Qt::NoTextInteraction);
    textColumn->addWidget(m_title);

    m_subtitle = new QLabel(this);
    m_subtitle->setWordWrap(true);
    textColumn->addWidget(m_subtitle);
    m_root->addLayout(textColumn, 1);
    m_root->setAlignment(Qt::AlignVCenter);
}

void PageHeader::setStyle(const UiStyle& style)
{
    m_style = style;
    m_root->setContentsMargins(0, 0, 0, style.space2);
    m_root->setSpacing(style.space4);

    QFont titleFont = font();
    titleFont.setPixelSize(style.titleSize);
    titleFont.setWeight(QFont::DemiBold);
    m_title->setFont(titleFont);
    m_title->setStyleSheet(QStringLiteral("color: %1; font-size: %2px; font-weight: 600;")
                               .arg(style.text.name())
                               .arg(style.titleSize));

    QFont captionFont = font();
    captionFont.setPixelSize(style.captionSize);
    m_subtitle->setFont(captionFont);
    m_subtitle->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
                                  .arg(style.textDim.name())
                                  .arg(style.captionSize));
    updateGeometry();
    update();
}

void PageHeader::setTitle(const QString& title)
{
    m_title->setText(title);
    updateGeometry();
}

void PageHeader::setSubtitle(const QString& subtitle)
{
    m_subtitle->setText(subtitle);
    m_subtitle->setVisible(!subtitle.isEmpty());
    updateGeometry();
}

void PageHeader::setAction(QWidget* action)
{
    if (QWidget* previous = m_root->itemAt(1) ? m_root->itemAt(1)->widget() : nullptr)
    {
        m_root->removeWidget(previous);
    }
    if (action != nullptr)
    {
        m_root->addWidget(action, 0, Qt::AlignVCenter);
    }
}

QSize PageHeader::sizeHint() const
{
    const qint32 height = m_style.titleSize +
                          (m_subtitle->isVisible() ? m_style.captionSize + 4 : 0) + m_style.space3;
    return QSize(320, qMax(height, 40));
}

void PageHeader::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(m_style.border, 1.0));
    const qreal y = height() - 0.5;
    painter.drawLine(QPointF(0, y), QPointF(width(), y));
}
}  // namespace my_dock::ui
