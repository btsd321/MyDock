/**
 * @file   SettingCard.cpp
 * @brief  设置分组卡片的实现（见头文件说明）。
 */
#include <QFont>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>

#include "ui/common/SettingCard.hpp"
#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{
SettingCard::SettingCard(QWidget* parent) : QFrame(parent)
{
    setAttribute(Qt::WA_StyledBackground, false);
    setAutoFillBackground(false);

    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(m_style.space4, m_style.space3, m_style.space4, m_style.space3);
    m_root->setSpacing(m_style.space2);

    m_title = new QLabel(this);
    m_title->setTextInteractionFlags(Qt::NoTextInteraction);
    m_root->addWidget(m_title);

    m_description = new QLabel(this);
    m_description->setWordWrap(true);
    m_root->addWidget(m_description);

    m_content = new QVBoxLayout();
    m_content->setContentsMargins(0, m_style.space2, 0, 0);
    m_content->setSpacing(m_style.space2);
    m_root->addLayout(m_content);
    syncHeaderVisibility();
}

void SettingCard::setStyle(const UiStyle& style)
{
    m_style = style;
    m_root->setContentsMargins(style.space4, style.space3, style.space4, style.space3);
    m_root->setSpacing(style.space2);
    m_content->setContentsMargins(0, style.space2, 0, 0);
    m_content->setSpacing(style.space2);

    QFont titleFont = font();
    titleFont.setPixelSize(style.sectionSize);
    titleFont.setWeight(QFont::DemiBold);
    m_title->setFont(titleFont);
    m_title->setStyleSheet(QStringLiteral("color: %1; font-size: %2px; font-weight: 600;")
                               .arg(style.text.name())
                               .arg(style.sectionSize));

    QFont captionFont = font();
    captionFont.setPixelSize(style.captionSize);
    m_description->setFont(captionFont);
    m_description->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
                                     .arg(style.textDim.name())
                                     .arg(style.captionSize));
    update();
}

void SettingCard::setTitle(const QString& title)
{
    m_title->setText(title);
    syncHeaderVisibility();
}

void SettingCard::setDescription(const QString& description)
{
    m_description->setText(description);
    syncHeaderVisibility();
}

QVBoxLayout* SettingCard::contentLayout() const
{
    return m_content;
}

void SettingCard::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF rect = QRectF(this->rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath path;
    path.addRoundedRect(rect, m_style.radiusCard, m_style.radiusCard);
    painter.fillPath(path, m_style.card);
    painter.setPen(QPen(m_style.border, 1.0));
    painter.drawPath(path);
}

void SettingCard::syncHeaderVisibility()
{
    m_title->setVisible(!m_title->text().isEmpty());
    m_description->setVisible(!m_description->text().isEmpty());
}
}  // namespace my_dock::ui
