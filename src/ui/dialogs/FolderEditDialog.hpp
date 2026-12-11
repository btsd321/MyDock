/**
 * @file   FolderEditDialog.hpp
 * @brief  列表菜单子条目的添加 / 编辑对话框：预览 + 名称 + 目标 + 图标 + 类型。
 *
 * @details
 * 形态与「图标设置」同款面板：无边框半透明外壳 + 标题行（标题 + ×）+ 一句说明 +
 * 图标预览 + 名称 / 目标（带「浏览…」）/ 类型三段表单 + 「修正图标 / 选择图标 / 保存」。
 * 外壳、配色与按钮样式全部复用 `PanelDialog` / `MenuTheme::panelStyleSheet()`，
 * 不再是一张系统默认的白底表单。
 *
 * 与 dock 条目「图标设置」的差异只有一处：子条目的名称是独立字段（`DockChildItem::name`），
 * 因此这里可编辑；类型下拉只列出能力表允许作为子条目的类型（App / Url / Folder / Separator）。
 *
 * 约定：
 * - 对话框不写配置、不弹确认框：保存只把填好的 `DockChildItem` 交回调用方，落盘由 DockWindow 做；
 * - 校验失败的提示写在面板内的说明行里（系统消息框会破坏面板配色，也没有必要打断）；
 * - 编辑既有子条目时沿用原 id，新建时生成新 id。
 */
#pragma once

#include <QDialog>

class QVBoxLayout;
#include <QPoint>
#include <QString>
#include <QTimer>

#include "core/DockItem.hpp"
#include "render/Skin.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QMouseEvent;
class QPushButton;
class QShowEvent;

namespace my_dock::win
{
class IconLoader;
}  // namespace my_dock::win

namespace my_dock::ui
{
/**
 * @brief 添加或编辑子条目的面板式对话框。
 */
class FolderEditDialog : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造对话框。
     * @param loader 与 dock 共享的图标解析器（预览与最终图标同一套规则）。
     * @param skin 当前皮肤，决定面板配色与预览图标的描边色。
     * @param parent 父窗口。
     * @param existing 要编辑的已有子条目；为 nullptr 表示新建。
     */
    FolderEditDialog(win::IconLoader& loader, const render::SkinSpec& skin,
                     QWidget* parent = nullptr, const core::DockChildItem* existing = nullptr);

    /**
     * @brief 从对话框字段构建子条目。
     * @return 填充好的 DockChildItem；输入不完整（非分隔线时名称或目标为空）时 id 为空。
     * @note 编辑既有子条目时 id 沿用原值；新建时生成 8 位 id。
     */
    core::DockChildItem result() const;

    /// @brief 当前填写是否完整（分隔线只看类型）。
    bool isInputValid() const;

protected:
    /**
     * @brief 显示后按窗口真实像素比重新解析一次预览。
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
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 搭建面板内的全部控件（构造时调用一次）。
     */
    void buildPanel();

    /**
     * @brief 搭建标题行：居中标题、右上关闭按钮与副标题。
     * @param layout 面板的主布局。
     * @param panel 面板控件（父对象）。
     */
    void buildHeaderSection(QVBoxLayout* layout, QWidget* panel);

    /**
     * @brief 搭建预览与表单（名称 / 目标 / 类型 / 提示）。
     * @param layout 面板的主布局。
     * @param panel 面板控件（父对象）。
     */
    void buildFormSection(QVBoxLayout* layout, QWidget* panel);

    /**
     * @brief 搭建底部按钮行（修正图标 / 选择图标 / 保存）。
     * @param layout 面板的主布局。
     * @param panel 面板控件（父对象）。
     */
    void buildButtonRow(QVBoxLayout* layout, QWidget* panel);

    /**
     * @brief 连接控件信号并设置默认按钮与回车行为。
     */
    void wireSignals();

    /**
     * @brief 弹文件 / 文件夹选择框更换目标，成功后刷新预览。
     */
    void onBrowse();

    /**
     * @brief 类型切换：分隔线禁用名称与目标，其余类型反过来。
     */
    void onTypeChanged();

    /**
     * @brief 选择自定义图标文件（只接受能解码的图片或 shell 能提取图标的文件）。
     */
    void onPickIcon();

    /**
     * @brief 清空自定义图标，回到目标自带的图标。
     */
    void onResetIcon();

    /**
     * @brief 按当前目标 / 图标 / 类型重新解析并刷新预览。
     */
    void refreshPreview();

    /**
     * @brief 按当前输入刷新保存按钮与说明行（校验提示也写在这里）。
     */
    void updateValidity();

    win::IconLoader& m_loader;  ///< 图标解析器（不拥有）
    render::SkinSpec m_skin;    ///< 当前皮肤（预览描边色与面板配色）
    /// 编辑既有子条目时的原始副本：导出时从它出发，只覆盖本对话框真正编辑的字段。
    /// 不做整份重建，否则 `note` 这类没在本对话框里出现的字段会被静默清空
    core::DockChildItem m_existing;
    core::ItemClass m_itemClass{core::ItemClass::App};  ///< 当前类型
    QString m_iconPath;                                 ///< 自定义图标路径；空表示用目标自带的图标
    /// 既有子条目的类型不在下拉里（历史配置 / 不可作为子条目的类型）：记下占位项下标，
    /// 用户显式改成受支持的类型后要能重新变回有效
    qint32 m_placeholderIndex{-1};
    /// 预览去抖：目标栏每敲一个字符就解析一次图标会做 stat + 光栅化，
    /// 长路径（尤其是网络 / 移动盘）会把 GUI 线程拖住，也让图标缓存被中间态塞满
    QTimer m_previewTimer;

    QLabel* m_preview{nullptr};         ///< 64px 图标预览
    QLineEdit* m_nameEdit{nullptr};     ///< 显示名
    QLineEdit* m_targetEdit{nullptr};   ///< 启动目标
    QComboBox* m_typeCombo{nullptr};    ///< 类型下拉
    QLabel* m_hint{nullptr};            ///< 说明 / 校验提示
    QPushButton* m_browse{nullptr};     ///< 「浏览…」
    QPushButton* m_pickIcon{nullptr};   ///< 「选择图标」
    QPushButton* m_resetIcon{nullptr};  ///< 「修正图标」
    QPushButton* m_save{nullptr};       ///< 「保存」
    QPoint m_dragOffset;                ///< 拖动时「光标 - 窗口左上角」的偏移
    bool m_dragging{false};             ///< 是否正在拖动窗口
};
}  // namespace my_dock::ui
