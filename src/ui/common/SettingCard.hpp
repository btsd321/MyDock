/**
 * @file   SettingCard.hpp
 * @brief  设置页的分组卡片：圆角表面 + 标题 / 说明 + 内容布局。
 *
 * @details
 * 设置对话框原先是「一堆控件直接堆在页面上」，没有层级。`SettingCard` 把一组相关
 * 设置收进一张圆角卡片：`surface 1` 底色、1 px 描边、16 px 内边距，标题 15 号
 * SemiBold、说明 12 号次要色，内容由调用方塞进 `contentLayout()`。
 *
 * @note 卡片背景与描边全部在 `paintEvent` 里画，不用 QSS：QSS 的 `QFrame` 圆角
 *       在深色皮肤下会出现锯齿边，且会渗到子控件。
 * @note 颜色来自 `UiStyle`，换肤时调用 `setStyle()` 即可，不需要重建控件。
 */
#pragma once

#include <QFrame>
#include <QString>

#include "ui/common/UiStyle.hpp"

class QLabel;
class QVBoxLayout;

namespace my_dock::ui
{

class SettingCard : public QFrame
{
    Q_OBJECT

public:
    explicit SettingCard(QWidget* parent = nullptr);

    /// 应用令牌并重绘（换肤时调用）。
    void setStyle(const UiStyle& style);
    /// 卡片标题（空串则隐藏标题行）。
    void setTitle(const QString& title);
    /// 标题下方的一句说明（空串则隐藏说明行）。
    void setDescription(const QString& description);
    /// 内容布局：调用方在这里添加控件。
    QVBoxLayout* contentLayout() const;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void syncHeaderVisibility();

    UiStyle m_style;
    QLabel* m_title = nullptr;
    QLabel* m_description = nullptr;
    QVBoxLayout* m_content = nullptr;
    QVBoxLayout* m_root = nullptr;
};
}  // namespace my_dock::ui
