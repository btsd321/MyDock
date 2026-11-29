/**
 * @file   EmptyState.hpp
 * @brief  空状态：居中图标 + 一句说明 + 可选主按钮。
 *
 * @details
 * 启动台空态、搜索无结果、列表为空都该给「下一步做什么」，而不是一块空白。
 * 组件固定为：56 px 图标、15 号标题、12 号次要说明、可选主按钮，整体居中。
 *
 * @note 图标用 `QIcon` 接收，调用方可传 `:/icons/app/*.png`（玻璃砖）或
 *       `:/icons/ui/*.svg`（线性，需自行染色）；组件不关心来源。
 */
#pragma once

#include <QIcon>
#include <QString>
#include <QWidget>

#include "ui/common/UiStyle.hpp"

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace my_dock::ui
{

class EmptyState : public QWidget
{
    Q_OBJECT

public:
    explicit EmptyState(QWidget* parent = nullptr);

    /// 应用令牌并重绘。
    void setStyle(const UiStyle& style);
    /// 居中图标（空图标则不占位）。
    void setIcon(const QIcon& icon);
    /// 标题文字。
    void setTitle(const QString& title);
    /// 说明文字（空串则隐藏）。
    void setDescription(const QString& description);
    /// 主按钮文字；空串表示不显示按钮。
    void setActionText(const QString& text);
    /// 主按钮（没有按钮时为空）。
    QPushButton* actionButton() const;

signals:
    /// 主按钮被点击。
    void actionTriggered();

private:
    void applyTextStyle();

    UiStyle m_style;
    QLabel* m_icon = nullptr;
    QLabel* m_title = nullptr;
    QLabel* m_description = nullptr;
    QPushButton* m_action = nullptr;
    QVBoxLayout* m_root = nullptr;
};
}  // namespace my_dock::ui
