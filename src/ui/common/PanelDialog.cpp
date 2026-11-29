/**
 * @file   PanelDialog.cpp
 * @brief  悬浮面板类对话框的公共外壳实现。
 */

#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QWidget>

#include "ui/common/PanelDialog.hpp"

namespace my_dock::ui
{
namespace
{
/// 关闭按钮边长：与标题栏高度一致，再大就压住标题
constexpr qint32 kCloseButtonSide = 22;
}  // namespace

QPushButton* makePanelButton(QWidget* parent, const QString& text, const QString& objectName)
{
    auto* button = new QPushButton(text, parent);
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    if (!objectName.isEmpty())
    {
        button->setObjectName(objectName);
    }
    return button;
}

void applyPanelDialogChrome(QDialog& dialog, qint32 width, const QString& objectName)
{
    dialog.setObjectName(objectName);
    dialog.setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    dialog.setAttribute(Qt::WA_TranslucentBackground);
    dialog.setModal(true);
    dialog.setFixedWidth(width);
}

QLabel* addHeaderSubtitle(QWidget* parent, const QString& text)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(QStringLiteral("subtitle"));
    label->setAlignment(Qt::AlignCenter);
    return label;
}

void balanceHeaderForTitle(QHBoxLayout* header)
{
    // 右侧关闭按钮占 kCloseButtonSide；左侧补同宽 + 间距，标题中心才落回面板中心
    header->insertSpacing(0, kCloseButtonSide + header->spacing());
}

QPushButton* addHeaderCloseButton(QWidget* header, QDialog* dialog)
{
    // header 必须有父窗口：否则按钮既进不了布局也没有所有者，形同泄漏
    Q_ASSERT(header != nullptr);
    // compact：QSS 里去掉通用按钮的左右内边距，否则 22px 的方按钮内容区会被挤成负数
    auto* closeButton = makePanelButton(header, QStringLiteral("×"), QStringLiteral("compact"));
    closeButton->setFixedSize(kCloseButtonSide, kCloseButtonSide);
    if (dialog != nullptr)
    {
        QObject::connect(closeButton, &QPushButton::clicked, dialog, &QDialog::reject);
    }
    return closeButton;
}
}  // namespace my_dock::ui
