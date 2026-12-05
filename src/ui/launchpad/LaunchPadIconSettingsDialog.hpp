/**
 * @file   LaunchPadIconSettingsDialog.hpp
 * @brief  启动台条目的「图标设置」：预览、改目标、修正图标、从内置图标库选图标。
 *
 * @details
 * 形态：圆角图标预览 + 居中显示名 + 可编辑的目标路径（「修改」）+
 * 底部「修正图标 / 选择图标 / 保存」。
 * 与本项目数据模型的对应关系（`launcher::LaunchPadItem`）：
 * - 显示名可编辑（`item.name`）：用户可以改图标下面显示的名字；
 * - 目标路径**可手输 / 粘贴**（网址也走这里），「修改」只是顺手提供一个文件选择框；
 * - 「修正图标」= 回到目标自带的系统图标，因此会清空 `iconPath` 并把选中的资源索引写进
 *   `iconIndex`；「选择图标」= 用内置图标库，因此会写 `iconPath` 并把 `iconIndex` 复位为 -1。
 *
 * @note
 * - 对话框只改 `target` / `iconPath` / `iconIndex` 三个字段，其余字段原样保留；
 *   保存时通过 `itemAccepted()` 把副本交回调用方，由调用方决定怎么落盘，本类不写配置。
 * - 预览走「自定义图标 → 目标里第 iconIndex 个系统图标 → shell 默认图标 → 内置兜底图标」的
 *   固定回退链，任一步解不出像素就继续往下走，全部失败时画占位方块，不会崩。
 * - 窗口没有系统标题栏，标题行与空白处可拖动；按钮等控件自己消费鼠标事件，不会误触发拖动。
 * - 用例需要 `MYDOCK_GUI_TESTS=1`：对话框要真实创建窗口。
 */

#pragma once

#include <QDialog>
#include <QMetaType>
#include <QPoint>
#include <QString>

#include "launcher/LaunchPadItem.hpp"
#include "render/Skin.hpp"
#include "ui/common/WindowDragMover.hpp"

class QLabel;
class QLineEdit;
class QMouseEvent;
class QPushButton;
class QShowEvent;

// 信号参数是普通聚合值类型：声明成元类型后 QSignalSpy 与队列连接才能把它放进 QVariant。
// 声明放在这里而不是 launcher 层：那是纯 QtCore 数据层，不引入元类型系统，本信号是唯一出口。
Q_DECLARE_METATYPE(my_dock::launcher::LaunchPadItem)

namespace my_dock::ui
{
/**
 * @brief 启动台条目的图标设置对话框。
 */
class LaunchPadIconSettingsDialog final : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造对话框。
     * @param item 待编辑的条目副本（对话框内部修改，不直接改模型）。
     * @param skin 当前皮肤，决定面板配色。
     * @param parent 父窗口。
     */
    LaunchPadIconSettingsDialog(const launcher::LaunchPadItem& item, const render::SkinSpec& skin,
                                QWidget* parent = nullptr);

    /**
     * @brief 编辑中的条目副本。
     * @return 三个可编辑字段是当前编辑值，其余字段与入参一致；未保存时也可读，供调用方预览。
     */
    launcher::LaunchPadItem editedItem() const;

signals:
    /**
     * @brief 用户点了「保存」。
     * @param item 只改了 target / iconPath / iconIndex 的条目副本。
     * @note 发出后对话框立即 accept；落盘由调用方负责，取消与关闭不发信号。
     */
    void itemAccepted(const launcher::LaunchPadItem& item);

protected:
    /**
     * @brief 显示后按真实像素比与内容区宽度重算预览。
     * @param event 显示事件。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 按下左键时记录拖动偏移。
     * @param event 鼠标事件。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 按住左键移动时整体平移窗口。
     * @param event 鼠标事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 松开左键时结束拖动。
     * @param event 鼠标事件。
     * @note 不实现它会让拖动标志一直为真，之后任何移动都会拖动窗口。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 重新合成预览方块（圆角浅底 + 居中图标，取不到图标时画占位）。
     * @note 图标解析（自定义图标 → 系统图标 → shell 默认图标 → 内置兜底）在 .cpp 里，
     *       按回退链顺序真解码，任何一步失败都继续往下走。
     */
    void refreshPreview();

    /**
     * @brief 目标路径变化后刷新「保存」可用性与红色提示。
     */
    void updateValidity();

    /**
     * @brief 设置或清除面板底部的红色提示行。
     * @param text 提示文案；空串表示隐藏。
     */
    void setHint(const QString& text);

    /**
     * @brief 弹文件选择框挑程序（exe / lnk），选中后写回输入框并刷新预览。
     */
    void chooseTarget();

    /**
     * @brief 「修正图标」：取目标里的全部图标，只有一个就直接用，多个就弹横向选择器。
     */
    void fixIcon();

    /**
     * @brief 「选择图标」：弹内置 内置图标库，选中后写 iconPath 并复位 iconIndex。
     */
    void chooseBuiltinIcon();

    /**
     * @brief 把系统图标索引写进条目并刷新预览（同时清空自定义图标）。
     * @param index 目标文件里的图标索引。
     */
    void applySystemIcon(qint32 index);

    /**
     * @brief 「保存」：校验通过后发出信号并 accept。
     */
    void commit();

    render::SkinSpec m_skin;         ///< 当前皮肤（面板配色与选择器共用）
    launcher::LaunchPadItem m_item;  ///< 编辑中的条目副本
    QLabel* m_preview{nullptr};      ///< 图标预览方块
    QLineEdit* m_name{nullptr};      ///< 可编辑的显示名
    QLineEdit* m_path{nullptr};      ///< 可编辑的目标路径
    QLabel* m_hint{nullptr};         ///< 校验失败时的红色提示行
    QPushButton* m_save{nullptr};    ///< 「保存」，目标非法时禁用
    WindowDragMover m_dragMover;     ///< 无边框窗口拖动（ui/common/WindowDragMover）
};
}  // namespace my_dock::ui
