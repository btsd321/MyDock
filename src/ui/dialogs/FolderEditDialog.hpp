/**
 * @file   FolderEditDialog.hpp
 * @brief  添加 / 编辑子条目对话框。
 *
 * @details
 * 用户右键 Folder 条目 →「添加子条目…」时弹出此对话框。
 * 包含名称、目标路径（带浏览按钮）、类型下拉（App / Url / Separator）。
 * 确认后返回填充好的 DockChildItem。
 */
#pragma once

#include <QDialog>

#include "core/DockItem.hpp"

class QComboBox;
class QLineEdit;

namespace my_dock::ui
{
/**
 * @brief 添加或编辑子条目的对话框。
 */
class FolderEditDialog : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造对话框。
     * @param parent 父窗口。
     * @param existing 要编辑的已有子条目；为 nullptr 表示新建。
     */
    explicit FolderEditDialog(QWidget* parent = nullptr,
                              const core::DockChildItem* existing = nullptr);

    /**
     * @brief 从对话框字段构建子条目。
     * @return 填充好的 DockChildItem；用户取消时返回空 id。
     */
    core::DockChildItem result() const;

private:
    QLineEdit* m_nameEdit{nullptr};
    QLineEdit* m_targetEdit{nullptr};
    QComboBox* m_typeCombo{nullptr};
    core::DockChildItem m_result;

    void onBrowse();
    void onTypeChanged();
};
}  // namespace my_dock::ui
