/**
 * @file   EmptyState.cpp
 * @brief  空状态的实现（见头文件说明）。
 */
#include <QFont>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "ui/common/EmptyState.hpp"
#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{
namespace
{
/// 空状态图标边长（逻辑像素）。
constexpr qint32 kEmptyIconExtent = 56;
}  // namespace

EmptyState::EmptyState(QWidget* parent) : QWidget(parent)
{
    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(m_style.space5, m_style.space5, m_style.space5, m_style.space5);
    m_root->setSpacing(m_style.space2);
    m_root->setAlignment(Qt::AlignCenter);

    m_icon = new QLabel(this);
    m_icon->setAlignment(Qt::AlignCenter);
    m_icon->setFixedSize(kEmptyIconExtent, kEmptyIconExtent);
    m_root->addWidget(m_icon, 0, Qt::AlignHCenter);

    m_title = new QLabel(this);
    m_title->setAlignment(Qt::AlignCenter);
    m_root->addWidget(m_title);

    m_description = new QLabel(this);
    m_description->setAlignment(Qt::AlignCenter);
    m_description->setWordWrap(true);
    m_root->addWidget(m_description);

    m_action = new QPushButton(this);
    m_action->setCursor(Qt::PointingHandCursor);
    m_action->hide();
    connect(m_action, &QPushButton::clicked, this, &EmptyState::actionTriggered);
    m_root->addWidget(m_action, 0, Qt::AlignHCenter);
    applyTextStyle();
}

void EmptyState::setStyle(const UiStyle& style)
{
    m_style = style;
    m_root->setContentsMargins(style.space5, style.space5, style.space5, style.space5);
    m_root->setSpacing(style.space2);
    applyTextStyle();
    if (m_action->isVisible())
    {
        setActionText(m_action->text());
    }
}

void EmptyState::setIcon(const QIcon& icon)
{
    if (icon.isNull())
    {
        m_icon->clear();
        m_icon->hide();
        return;
    }
    m_icon->setPixmap(icon.pixmap(kEmptyIconExtent, kEmptyIconExtent));
    m_icon->show();
}

void EmptyState::setTitle(const QString& title)
{
    m_title->setText(title);
}

void EmptyState::setDescription(const QString& description)
{
    m_description->setText(description);
    m_description->setVisible(!description.isEmpty());
}

void EmptyState::setActionText(const QString& text)
{
    m_action->setText(text);
    m_action->setVisible(!text.isEmpty());
    if (!text.isEmpty())
    {
        const qint32 padding = m_style.space3;
        m_action->setStyleSheet(
            QStringLiteral("QPushButton { color: %1; background: %2; border: 1px solid %3;"
                           " border-radius: %4px; padding: 6px %5px; font-size: %6px; }"
                           "QPushButton:hover { background: %7; }")
                .arg(m_style.text.name(), m_style.card.name(), m_style.border.name())
                .arg(m_style.radiusControl)
                .arg(padding)
                .arg(m_style.bodySize)
                .arg(m_style.cardHover.name()));
    }
}

QPushButton* EmptyState::actionButton() const
{
    return m_action;
}

void EmptyState::applyTextStyle()
{
    QFont titleFont = font();
    titleFont.setPixelSize(m_style.sectionSize);
    titleFont.setWeight(QFont::DemiBold);
    m_title->setFont(titleFont);
    m_title->setStyleSheet(QStringLiteral("color: %1; font-size: %2px; font-weight: 600;")
                               .arg(m_style.text.name())
                               .arg(m_style.sectionSize));

    QFont captionFont = font();
    captionFont.setPixelSize(m_style.captionSize);
    m_description->setFont(captionFont);
    m_description->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
                                     .arg(m_style.textDim.name())
                                     .arg(m_style.captionSize));
}
}  // namespace my_dock::ui
