/**
 * @file   PanelDialog.hpp
 * @brief  悬浮面板类对话框的公共外壳：无边框 + 半透明 + 标题栏关闭按钮。
 *
 * @details
 * 图标设置、启动台图标设置这类「贴在窗口上的面板」对话框，外壳代码逐字相同：
 * 对象名、窗口标志、半透明属性、固定宽度、标题栏里 22px 的关闭按钮。复制两份会
 * 让「改一次样式要改两处」，所以抽到这里。
 *
 * @note 只依赖 QtWidgets，不持有状态；调用点在对话框构造函数里。
 */

#pragma once

#include <QString>
#include <QtGlobal>

class QDialog;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QWidget;

namespace my_dock::ui
{
/**
 * @brief 建一个面板按钮（手型光标、可选 objectName）。
 * @param parent 父窗口。
 * @param text 按钮文字。
 * @param objectName 可选的 objectName（QSS 靠它选中特殊按钮）。
 * @return 新建的按钮，所有权交给 parent。
 * @note 统一关闭 `autoDefault`：对话框里的按钮默认会抢回车键，面板上的「×」「浏览」
 *       被回车触发过一次就是误操作。
 */
QPushButton* makePanelButton(QWidget* parent, const QString& text, const QString& objectName = {});

/**
 * @brief 把对话框套成悬浮面板外壳。
 * @param dialog 目标对话框。
 * @param width 固定宽度（逻辑像素）。
 * @param objectName 面板的 objectName，默认 `mydockPanelDialog`（QSS 依赖它）。
 */
void applyPanelDialogChrome(QDialog& dialog, qint32 width,
                            const QString& objectName = QStringLiteral("mydockPanelDialog"));

/**
 * @brief 在标题栏右侧放一个 22px 的「×」关闭按钮。
 * @param header 标题栏布局所属的父窗口。
 * @param dialog 目标对话框；点击按钮走 `QDialog::reject()`。
 * @return 新建的关闭按钮，所有权交给 header。
 */
QPushButton* addHeaderCloseButton(QWidget* header, QDialog* dialog);

/**
 * @brief 在标题行下建一条居中的说明文字（objectName=`subtitle`）。
 * @param parent 父窗口。
 * @param text 说明文字。
 * @return 新建的 QLabel，所有权交给 parent。
 * @note 字号与颜色由 `panelStyleSheet()` 的 `QLabel#subtitle` 规则统一，调用方不要另设样式。
 */
QLabel* addHeaderSubtitle(QWidget* parent, const QString& text);

/**
 * @brief 给标题行左侧补一个与关闭按钮等宽的占位，让标题与说明共用同一中心线。
 * @param header 标题行布局。
 */
void balanceHeaderForTitle(QHBoxLayout* header);
}  // namespace my_dock::ui
