/**
 * @file   FolderEditDialog.cpp
 * @brief  子条目添加 / 编辑对话框实现（形态与字段见头文件）。
 *
 * @details 布局自上而下：标题行（标题 + ×）、一句说明、图标预览、名称、目标行（输入 + 浏览）、
 *          类型下拉、校验提示、按钮行（修正图标 / 选择图标 / 保存）。窗口无系统标题栏，
 *          靠标题行与空白区拖拽移动。
 */
#include <QComboBox>
#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QStandardPaths>
#include <QUuid>
#include <QVBoxLayout>

#include "core/ItemClassTraits.hpp"
#include "core/PathText.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/dialogs/FolderEditDialog.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
namespace
{
/// 图标预览边长（逻辑像素）。
constexpr qint32 kPreviewSize = 64;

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

FolderEditDialog::FolderEditDialog(win::IconLoader& loader, const render::SkinSpec& skin,
                                   QWidget* parent, const core::DockChildItem* existing)
    : QDialog(parent), m_loader(loader), m_skin(skin)
{
    const bool editing = existing != nullptr;
    setWindowTitle(editing ? tr("图标设置") : tr("添加子条目"));
    if (editing)
    {
        // 标题与按钮状态在 buildPanel() 里就要读到 id，先赋值
        m_existing = *existing;
        m_iconPath = existing->iconPath;
        m_itemClass = existing->itemClass;
    }
    applyPanelDialogChrome(*this, 360);
    setStyleSheet(panelStyleSheet(m_skin));

    buildPanel();

    if (editing)
    {
        m_nameEdit->setText(existing->name);
        m_targetEdit->setText(existing->target);
        int idx = m_typeCombo->findData(QVariant::fromValue(existing->itemClass));
        if (idx < 0)
        {
            // 既有类型不在下拉里（历史配置 / 不可作为子条目的类型）：补一项可读的占位并禁用
            // 保存，避免下拉停在第 0 项后静默改成 App，也避免用户以为保存成功、实际被丢弃。
            // 记下占位项下标：用户显式改成受支持的类型后要能重新变回有效
            m_placeholderIndex = m_typeCombo->count();
            m_typeCombo->addItem(tr("不支持的类型（保存后会被丢弃）"),
                                 QVariant::fromValue(existing->itemClass));
            idx = m_placeholderIndex;
        }
        m_typeCombo->setCurrentIndex(idx);
    }
    onTypeChanged();
    refreshPreview();
}

void FolderEditDialog::buildPanel()
{
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    outer->addWidget(panel);

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(18, 12, 18, 16);
    layout->setSpacing(10);

    // ---- 标题行：标题居中、关闭按钮靠右 ----
    auto* header = new QHBoxLayout();
    auto* title = new QLabel(m_existing.id.isEmpty() ? tr("添加子条目") : tr("图标设置"), panel);
    title->setObjectName(QStringLiteral("title"));
    title->setAlignment(Qt::AlignCenter);
    auto* closeButton = addHeaderCloseButton(panel, this);
    balanceHeaderForTitle(header);
    header->addWidget(title, 1);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);

    layout->addWidget(
        addHeaderSubtitle(panel, tr("只会出现在这个列表菜单里，不改变 dock 上的图标")));

    // ---- 预览 ----
    m_preview = new QLabel(panel);
    m_preview->setFixedSize(kPreviewSize, kPreviewSize);
    m_preview->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_preview, 0, Qt::AlignHCenter);

    // ---- 名称 ----
    m_nameEdit = new QLineEdit(panel);
    m_nameEdit->setPlaceholderText(tr("显示在图标左侧的名称"));
    // ---- 目标 + 浏览 ----
    m_targetEdit = new QLineEdit(panel);
    m_targetEdit->setPlaceholderText(tr("路径或 URL"));
    m_browse = makePanelButton(panel, tr("浏览…"), QStringLiteral("compact"));
    m_browse->setFixedWidth(64);
    auto* targetRow = new QHBoxLayout();
    targetRow->setSpacing(8);
    targetRow->addWidget(m_targetEdit, 1);
    targetRow->addWidget(m_browse, 0);
    // ---- 类型 ----
    m_typeCombo = new QComboBox(panel);
    // 可选项由能力表决定：既要能添加（userAddable），也要是 DockModel / FolderMenu 接受的类型
    for (const core::ItemClass type : core::kAllItemClasses)
    {
        const core::ItemClassTraits traits = core::traitsOf(type);
        if (!traits.userAddable || !traits.editableChild)
        {
            continue;
        }
        m_typeCombo->addItem(typeLabel(type), QVariant::fromValue(type));
    }

    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setSpacing(8);
    form->addRow(tr("名称"), m_nameEdit);
    form->addRow(tr("目标"), targetRow);
    form->addRow(tr("类型"), m_typeCombo);
    layout->addLayout(form);

    // ---- 校验提示（也兼作说明行，避免弹系统消息框破坏面板配色）----
    m_hint = new QLabel(panel);
    m_hint->setObjectName(QStringLiteral("subtitle"));
    m_hint->setWordWrap(true);
    layout->addWidget(m_hint);

    // ---- 按钮行：修正图标 / 选择图标 / 保存 ----
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    m_resetIcon = makePanelButton(panel, tr("修正图标"));
    m_pickIcon = makePanelButton(panel, tr("选择图标"));
    m_save = makePanelButton(panel, tr("保存"), QStringLiteral("primary"));
    buttons->addWidget(m_resetIcon);
    buttons->addWidget(m_pickIcon);
    buttons->addStretch(1);
    buttons->addWidget(m_save);
    layout->addLayout(buttons);

    // 预览去抖：目标连续输入时只解析最后一次
    m_previewTimer.setSingleShot(true);
    m_previewTimer.setInterval(140);
    connect(&m_previewTimer, &QTimer::timeout, this, &FolderEditDialog::refreshPreview);

    connect(m_browse, &QPushButton::clicked, this, &FolderEditDialog::onBrowse);
    connect(m_pickIcon, &QPushButton::clicked, this, &FolderEditDialog::onPickIcon);
    connect(m_resetIcon, &QPushButton::clicked, this, &FolderEditDialog::onResetIcon);
    connect(m_save, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int)
            {
                onTypeChanged();
            });
    connect(m_nameEdit, &QLineEdit::textChanged, this,
            [this](const QString&)
            {
                updateValidity();
            });
    connect(m_targetEdit, &QLineEdit::textChanged, this,
            [this](const QString&)
            {
                // 去抖：每个字符都去解析图标会做 stat + 光栅化，长路径（尤其是网络盘）
                // 会把 GUI 线程拖住，也让图标缓存被一串中间态路径塞满
                m_previewTimer.start();
                updateValidity();
            });

    // QDialog 里 QPushButton 默认 autoDefault：焦点在「×」或「浏览」上按回车会误触，
    // 这里只让「保存」响应回车
    for (QPushButton* button : findChildren<QPushButton*>())
    {
        button->setAutoDefault(false);
    }
    m_save->setDefault(true);
    m_save->setAutoDefault(true);
    updateValidity();
}

core::DockChildItem FolderEditDialog::result() const
{
    // 从原始副本出发：只覆盖本对话框真正编辑的字段，`note` 等没在这里出现的字段原样保留
    core::DockChildItem item = m_existing;
    item.itemClass = m_itemClass;

    if (!isInputValid())
    {
        // 调用方通过 id 是否为空判断有效性
        item.id.clear();
        return item;
    }

    if (m_itemClass == core::ItemClass::Separator)
    {
        if (item.id.isEmpty())
        {
            item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        }
        item.name = tr("分隔线");
        // 分隔线没有目标与图标：顺手清掉沿用下来的旧值
        item.target.clear();
        item.iconPath.clear();
        return item;
    }

    // 编辑时沿用原 id：菜单右键动作按 id 回查模型，换 id 等于换了一条新子项
    if (item.id.isEmpty())
    {
        item.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    }
    item.name = m_nameEdit->text().trimmed();
    item.target = m_targetEdit->text().trimmed();
    item.iconPath = m_iconPath;
    return item;
}

bool FolderEditDialog::isInputValid() const
{
    // 「不支持的类型」占位项：保存出去也会被 DockModel 丢弃，直接判无效。
    // 用户显式把下拉改回受支持的类型后 currentIndex 就不再是占位项，这里自然恢复
    if (m_placeholderIndex >= 0 && m_typeCombo->currentIndex() == m_placeholderIndex)
    {
        return false;
    }
    if (m_typeCombo->currentData().value<core::ItemClass>() == core::ItemClass::Separator)
    {
        return true;
    }
    return !m_nameEdit->text().trimmed().isEmpty() && !m_targetEdit->text().trimmed().isEmpty();
}

void FolderEditDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // 构造时窗口还没附着到屏幕，devicePixelRatioF() 用的是主屏比例：
    // 混合 DPI 下预览会按错误档位光栅化，显示后再补一次
    refreshPreview();
}

void FolderEditDialog::onBrowse()
{
    QString path;
    if (m_itemClass == core::ItemClass::Folder)
    {
        path = QFileDialog::getExistingDirectory(this, tr("选择文件夹"), m_targetEdit->text(),
                                                 QFileDialog::ShowDirsOnly);
    }
    else
    {
        path = QFileDialog::getOpenFileName(this, tr("选择文件"), m_targetEdit->text(),
                                            tr("程序 (*.exe *.EXE *.lnk *.LNK);;所有文件 (*.*)"));
    }
    if (path.isEmpty())
    {
        return;
    }
    m_targetEdit->setText(core::toUserPath(QFileInfo(path).absoluteFilePath()));
    if (m_nameEdit->text().trimmed().isEmpty())
    {
        // 名称留空时按目标文件名兜底，省掉用户一次输入
        const QFileInfo info(path);
        m_nameEdit->setText(info.isDir() ? info.fileName() : info.completeBaseName());
    }
}

void FolderEditDialog::onTypeChanged()
{
    const auto type = m_typeCombo->currentData().value<core::ItemClass>();
    m_itemClass = type;
    const bool isSeparator = (type == core::ItemClass::Separator);
    m_nameEdit->setEnabled(!isSeparator);
    m_targetEdit->setEnabled(!isSeparator);
    m_browse->setEnabled(!isSeparator);
    m_preview->setVisible(!isSeparator);
    m_pickIcon->setEnabled(!isSeparator);
    m_resetIcon->setEnabled(!isSeparator);
    // 分隔线不画图标，也就没必要为目标去解析图标
    if (isSeparator)
    {
        m_previewTimer.stop();
    }
    refreshPreview();
    updateValidity();
}

void FolderEditDialog::onPickIcon()
{
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    // 过滤器与提示都从共享的后缀清单生成（与图标设置同一份，避免两处漂移）
    const QString imageFilter =
        QStringLiteral("*.%1").arg(imageSuffixes().join(QStringLiteral(" *.")));
    const QString shellFilter =
        QStringLiteral("*.%1").arg(shellIconSuffixes().join(QStringLiteral(" *.")));
    const QString path = QFileDialog::getOpenFileName(
        this, tr("选择图标文件"), startDir,
        tr("图标与图片 (%1);;可提取图标的文件 (%2);;所有文件 (*.*)").arg(imageFilter, shellFilter));
    if (path.isEmpty())
    {
        return;
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
    // 与图标设置共用同一套判定：图片必须真能解码，非图片只接受 shell 能提取图标的类型
    if (classifyIconFile(absolute) == IconFileKind::Rejected)
    {
        // 不传父窗口：面板样式表会沿 parentWidget 链继承给子对话框，消息框没有
        // QFrame#panel 背景，会变成「浅色文字 + 系统默认底色」的不可读组合
        QMessageBox box(QMessageBox::Warning, tr("选择图标"),
                        tr("请选择能解码的图片（%1）或可提取图标的文件（%2）：%3")
                            .arg(imageSuffixes().join(QStringLiteral(" / ")),
                                 shellIconSuffixes().join(QStringLiteral(" / ")), absolute),
                        QMessageBox::Ok, nullptr);
        box.exec();
        return;
    }
    m_iconPath = absolute;
    refreshPreview();
}

void FolderEditDialog::onResetIcon()
{
    m_iconPath.clear();
    refreshPreview();
}

void FolderEditDialog::refreshPreview()
{
    // 立即刷新（浏览 / 选图标 / 类型切换）时把去抖定时器一并停掉，避免多解析一次
    m_previewTimer.stop();
    if (m_preview == nullptr)
    {
        return;
    }
    if (m_itemClass == core::ItemClass::Separator)
    {
        m_preview->clear();
        return;
    }
    // 走与 dock 主界面同一个解析入口：目标 + 自定义图标 + 类型三项决定最终位图
    const QPixmap pixmap =
        m_loader.pixmap(m_targetEdit->text().trimmed(), m_iconPath, kPreviewSize,
                        devicePixelRatioF(), m_itemClass, menuTextColor(m_skin).rgba());
    if (pixmap.isNull())
    {
        // QLabel 的 setText 会清掉旧 pixmap，反之亦然；两者只能二选一
        m_preview->setText(tr("无图标"));
        return;
    }
    m_preview->setPixmap(pixmap);
}

void FolderEditDialog::updateValidity()
{
    if (m_save == nullptr)
    {
        return;
    }
    const bool valid = isInputValid();
    m_save->setEnabled(valid);
    if (m_itemClass == core::ItemClass::Separator)
    {
        m_hint->setText(tr("分隔线只画一条细线，用来分组"));
        return;
    }
    if (m_placeholderIndex >= 0 && m_typeCombo->currentIndex() == m_placeholderIndex)
    {
        m_hint->setText(tr("这个类型不能作为子条目，保存后会被丢弃；改成其它类型即可保存"));
        return;
    }
    if (m_targetEdit->text().trimmed().isEmpty())
    {
        m_hint->setText(tr("填上目标路径或网址后即可保存"));
        return;
    }
    if (m_nameEdit->text().trimmed().isEmpty())
    {
        m_hint->setText(tr("填上名称后即可保存；名称显示在图标左侧"));
        return;
    }
    m_hint->setText(tr("名称显示在图标左侧，图标可单独换成图片或可执行文件"));
}

void FolderEditDialog::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
    }
    QDialog::mousePressEvent(event);
}

void FolderEditDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton))
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void FolderEditDialog::mouseReleaseEvent(QMouseEvent* event)
{
    m_dragging = false;
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui
