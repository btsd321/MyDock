/**
 * @file   FolderEditDialog.cpp
 * @brief  添加 / 编辑子条目对话框实现。
 */
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QUuid>
#include <QVBoxLayout>

#include "core/ItemClassTraits.hpp"
#include "core/PathText.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 类型下拉里的中文标签。
 * @param type 条目类型。
 * @return 展示用标签；未纳入下拉的类型返回空串（调用方已按能力表过滤）。
 */
QString typeLabel(core::ItemClass type)
{
    switch (type)
    {
        case core::ItemClass::App:
            return QCoreApplication::translate("my_dock::ui::FolderEditDialog", "应用 / 文件");
        case core::ItemClass::Url:
            return QCoreApplication::translate("my_dock::ui::FolderEditDialog", "网址");
        case core::ItemClass::Folder:
            return QCoreApplication::translate("my_dock::ui::FolderEditDialog", "文件夹快捷方式");
        case core::ItemClass::Separator:
            return QCoreApplication::translate("my_dock::ui::FolderEditDialog", "分隔线");
        case core::ItemClass::Recycle:
        case core::ItemClass::Power:
        case core::ItemClass::Launchpad:
        case core::ItemClass::Count:
            // 这些类型不能作为子条目，下拉里不会正常出现
            return {};
    }
    return {};
}
}  // namespace

FolderEditDialog::FolderEditDialog(QWidget* parent, const core::DockChildItem* existing)
    : QDialog(parent)
{
    setWindowTitle(existing != nullptr ? tr("编辑子条目") : tr("添加子条目"));
    setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
    setMinimumWidth(400);

    m_typeCombo = new QComboBox(this);
    // 可选项由能力表决定：既要能添加（userAddable），也要是 DockModel / FolderMenu
    // 接受的子条目类型（editableChild）
    for (const core::ItemClass type : core::kAllItemClasses)
    {
        const core::ItemClassTraits typeTraits = core::traitsOf(type);
        if (!typeTraits.userAddable || !typeTraits.editableChild)
        {
            continue;
        }
        m_typeCombo->addItem(typeLabel(type), QVariant::fromValue(type));
    }

    m_nameEdit = new QLineEdit(this);
    m_nameEdit->setPlaceholderText(tr("显示名称"));

    m_targetEdit = new QLineEdit(this);
    m_targetEdit->setPlaceholderText(tr("路径或 URL"));

    auto* browseBtn = new QPushButton(tr("浏览…"), this);
    connect(browseBtn, &QPushButton::clicked, this, &FolderEditDialog::onBrowse);

    auto* targetRow = new QHBoxLayout;
    targetRow->addWidget(m_targetEdit);
    targetRow->addWidget(browseBtn);
    targetRow->setContentsMargins(0, 0, 0, 0);

    auto* form = new QFormLayout;
    form->addRow(tr("类型："), m_typeCombo);
    form->addRow(tr("名称："), m_nameEdit);
    form->addRow(tr("目标："), targetRow);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(buttons);

    // 分隔线不需要名称和目标
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int)
            {
                onTypeChanged();
            });

    // 编辑既有条目时填入现有值
    if (existing != nullptr)
    {
        int idx = m_typeCombo->findData(QVariant::fromValue(existing->itemClass));
        if (idx < 0)
        {
            // 既有类型不在下拉里（历史配置 / 不可作为子条目的类型）：
            // 补一项可读的占位并禁用「确定」，避免下拉停在第 0 项后静默改成 App，
            // 也避免用户以为保存成功、实际被 DockModel 丢弃
            m_typeCombo->addItem(tr("不支持的类型（保存后会被丢弃）"),
                                 QVariant::fromValue(existing->itemClass));
            idx = m_typeCombo->count() - 1;
            if (QPushButton* okButton = buttons->button(QDialogButtonBox::Ok))
            {
                okButton->setEnabled(false);
            }
        }
        m_typeCombo->setCurrentIndex(idx);
        m_nameEdit->setText(existing->name);
        m_targetEdit->setText(existing->target);
    }
    onTypeChanged();
}

core::DockChildItem FolderEditDialog::result() const
{
    core::DockChildItem item;
    const auto cls = m_typeCombo->currentData().value<core::ItemClass>();
    item.itemClass = cls;

    if (cls == core::ItemClass::Separator)
    {
        // 分隔线只需一个稳定 id
        item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        item.name = tr("分隔线");
        return item;
    }

    item.name = m_nameEdit->text().trimmed();
    item.target = m_targetEdit->text().trimmed();

    if (item.name.isEmpty() || item.target.isEmpty())
    {
        // 调用方通过 id 是否为空判断是否有效
        return item;
    }

    item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    return item;
}

void FolderEditDialog::onBrowse()
{
    const auto cls = m_typeCombo->currentData().value<core::ItemClass>();
    QString path;
    if (cls == core::ItemClass::Folder)
    {
        path = QFileDialog::getExistingDirectory(this, tr("选择文件夹"));
    }
    else
    {
        path = QFileDialog::getOpenFileName(this, tr("选择文件"));
    }
    if (!path.isEmpty())
    {
        m_targetEdit->setText(core::toUserPath(path));
        if (m_nameEdit->text().trimmed().isEmpty())
        {
            m_nameEdit->setText(QFileInfo(path).completeBaseName());
        }
    }
}

void FolderEditDialog::onTypeChanged()
{
    const auto cls = m_typeCombo->currentData().value<core::ItemClass>();
    const bool isSep = (cls == core::ItemClass::Separator);
    m_nameEdit->setEnabled(!isSep);
    m_targetEdit->setEnabled(!isSep);
}
}  // namespace my_dock::ui
