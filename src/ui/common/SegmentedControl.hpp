/**
 * @file   SegmentedControl.hpp
 * @brief  分段选择器：等宽分段、圆角胶囊底、选中段用强调色描边与文字。
 *
 * @details
 * 用于「皮肤 / 透明度 / 页签」这类 2–5 项的单选。自绘而非 QTabBar：
 * QTabBar 的原生样式在深色皮肤上会留下浅色底与边框，且不能跟随时皮肤强调色。
 *
 * 交互：鼠标左键点选、左右方向键移动、Home / End 跳到首尾；选中变化发
 * `currentChanged(qint32)`。键盘焦点用 2 px 强调色外框表示。
 */
#pragma once

#include <QStringList>
#include <QWidget>

#include "ui/common/UiStyle.hpp"

namespace my_dock::ui
{

class SegmentedControl : public QWidget
{
    Q_OBJECT

public:
    explicit SegmentedControl(QWidget* parent = nullptr);

    /// 应用令牌并重绘。
    void setStyle(const UiStyle& style);
    /// 设置分段文本；会重置到第 0 段（越界时钳制）。
    void setItems(const QStringList& items);
    /// 分段文本。
    QStringList items() const;
    /// 当前选中下标；无分段时为 -1。
    qint32 currentIndex() const;
    /// 设置选中下标并发出 currentChanged；越界按 0 / 末段钳制。
    void setCurrentIndex(qint32 index);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    /// 选中段变化（程序设置与用户操作都会发出）。
    void currentChanged(qint32 index);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    QRectF segmentRect(qint32 index) const;
    qint32 indexAt(const QPointF& position) const;
    void applyIndex(qint32 index);

    UiStyle m_style;
    QStringList m_items;
    qint32 m_current = -1;
    qint32 m_hovered = -1;
};
}  // namespace my_dock::ui
