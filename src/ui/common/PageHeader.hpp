/**
 * @file   PageHeader.hpp
 * @brief  对话框页头：标题 + 一句说明 + 右侧主操作，底部一条分隔线。
 *
 * @details
 * 五个设置页与应用中心各页原本只有零散控件，没有「这是哪一页」的视觉锚点。
 * `PageHeader` 固定为：20 号 SemiBold 标题、12 号次要说明、右侧可选操作控件，
 * 底部 1 px 分隔线；标题过长时省略号截断，不挤压右侧操作。
 */
#pragma once

#include <QString>
#include <QWidget>

#include "ui/common/UiStyle.hpp"

class QHBoxLayout;
class QLabel;

namespace my_dock::ui
{

class PageHeader : public QWidget
{
    Q_OBJECT

public:
    explicit PageHeader(QWidget* parent = nullptr);

    /// 应用令牌并重绘。
    void setStyle(const UiStyle& style);
    /// 页面标题。
    void setTitle(const QString& title);
    /// 标题下的一句说明（空串则隐藏）。
    void setSubtitle(const QString& subtitle);
    /// 右侧操作控件；传 nullptr 表示移除。控件所有权仍归调用方。
    void setAction(QWidget* action);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    UiStyle m_style;
    QLabel* m_title = nullptr;
    QLabel* m_subtitle = nullptr;
    QHBoxLayout* m_root = nullptr;
};
}  // namespace my_dock::ui
