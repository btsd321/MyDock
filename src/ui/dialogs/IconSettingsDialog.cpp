/**
 * @file   IconSettingsDialog.cpp
 * @brief  「图标设置」对话框实现（形态与字段见头文件说明）。
 *
 * @details 布局自上而下：标题行（标题 + 关闭）、一句居中说明、128px 预览、显示名、目标路径行、
 *          按钮行（修正图标 / 选择图标 / 保存）。窗口无系统标题栏，靠标题行与空白区拖拽移动。
 */
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QStandardPaths>
#include <QVBoxLayout>

#include "core/ItemClassTraits.hpp"
#include "core/PathText.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/common/WindowDragMover.hpp"
#include "ui/dialogs/IconSettingsDialog.hpp"
#include "win/shell/IconLoader.hpp"

namespace my_dock::ui
{
namespace
{
/// 预览图标边长（逻辑像素）。
constexpr qint32 kPreviewSize = 128;

/// 校验图片时解码到的尺寸：图标最终只有几十像素，没必要整图解码。
constexpr qint32 kIconValidationSize = 64;
}  // namespace

IconSettingsDialog::IconSettingsDialog(const core::DockItem& item, win::IconLoader& loader,
                                       const render::SkinSpec& skin, QWidget* parent)
    : QDialog(parent), m_loader(loader), m_item(item), m_skin(skin)
{
    setWindowTitle(tr("图标设置"));
    applyPanelDialogChrome(*this, 300);
    setStyleSheet(panelStyleSheet(skin));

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
    auto* title = new QLabel(tr("图标设置"), panel);
    title->setObjectName(QStringLiteral("title"));
    title->setAlignment(Qt::AlignCenter);
    auto* closeButton = addHeaderCloseButton(panel, this);
    balanceHeaderForTitle(header);
    header->addWidget(title, 1);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);

    layout->addWidget(addHeaderSubtitle(panel, tr("名称、目标与图标外观，保存后生效")));

    // ---- 预览 ----
    m_preview = new QLabel(panel);
    m_preview->setFixedSize(kPreviewSize, kPreviewSize);
    m_preview->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_preview, 0, Qt::AlignHCenter);

    // ---- 显示名（只读） ----
    m_name = new QLabel(panel);
    m_name->setObjectName(QStringLiteral("itemName"));
    m_name->setAlignment(Qt::AlignCenter);
    m_name->setWordWrap(true);
    layout->addWidget(m_name);

    // ---- 目标路径 + 修改 ----
    auto* pathRow = new QHBoxLayout();
    pathRow->setSpacing(8);
    m_path = new QLineEdit(panel);
    m_path->setReadOnly(true);
    auto* editButton = makePanelButton(panel, tr("修改"), QStringLiteral("compact"));
    editButton->setFixedWidth(56);
    // 带子条目的 Folder 改目标会被降级成 App，而 DockModel 只在 holdsChildren 时序列化
    // children —— 保存后子条目会被整块丢掉。这种情况直接禁止改目标。
    const bool holdsChildren =
        core::traitsOf(m_item.itemClass).holdsChildren && !m_item.children.isEmpty();
    if (holdsChildren)
    {
        editButton->setEnabled(false);
        editButton->setToolTip(tr("带子条目的文件夹菜单不能改目标，请先删除子条目"));
    }
    else if (m_item.itemClass == core::ItemClass::Url)
    {
        // URL 条目在本对话框里没有「编辑 URI」的输入框，换目标只会把它降级成 App
        // 并丢掉原来的 URI，因此直接禁掉（需要改地址请删除后重新添加）
        editButton->setEnabled(false);
        editButton->setToolTip(tr("网址条目不支持在图标设置里改目标"));
    }
    connect(editButton, &QPushButton::clicked, this, &IconSettingsDialog::chooseTarget);
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(editButton, 0);
    layout->addLayout(pathRow);

    // ---- 按钮行：修正图标 / 选择图标 / 保存 ----
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    QPushButton* resetButton = makePanelButton(panel, tr("修正图标"));
    QPushButton* pickIconButton = makePanelButton(panel, tr("选择图标"));
    QPushButton* saveButton = makePanelButton(panel, tr("保存"), QStringLiteral("primary"));
    connect(resetButton, &QPushButton::clicked, this, &IconSettingsDialog::resetIcon);
    connect(pickIconButton, &QPushButton::clicked, this, &IconSettingsDialog::chooseIconFile);
    connect(saveButton, &QPushButton::clicked, this, &QDialog::accept);
    // QDialog 里 QPushButton 默认 autoDefault：焦点在「×」或「修正图标」上按回车会误触，
    // 这里只让「保存」响应回车
    for (QPushButton* button : findChildren<QPushButton*>())
    {
        button->setAutoDefault(false);
    }
    saveButton->setDefault(true);
    saveButton->setAutoDefault(true);
    buttons->addWidget(resetButton);
    buttons->addWidget(pickIconButton);
    buttons->addWidget(saveButton);
    layout->addLayout(buttons);

    m_name->setText(m_item.name);
    m_path->setText(m_item.target);
    // setText 会把光标移到末尾：长路径要在这里把它拨回起点，否则右侧截断看不到盘符/目录开头
    m_path->setCursorPosition(0);
    refreshPreview();
}

QString IconSettingsDialog::editedTarget() const
{
    return m_item.target;
}

QString IconSettingsDialog::editedIconPath() const
{
    return m_item.iconPath;
}

QString IconSettingsDialog::editedName() const
{
    return m_item.name;
}

core::ItemClass IconSettingsDialog::editedItemClass() const
{
    return m_item.itemClass;
}

void IconSettingsDialog::refreshPreview()
{
    // 走与 dock 主界面同一个解析入口：目标 + 自定义图标 + 类型三项决定最终位图
    const QPixmap pixmap =
        m_loader.pixmap(m_item, kPreviewSize, devicePixelRatioF(), menuTextColor(m_skin).rgba());
    if (pixmap.isNull())
    {
        // QLabel 的 setText 会清掉旧 pixmap，反之亦然；两者只能二选一，不能都调
        m_preview->setText(tr("无图标"));
        return;
    }
    m_preview->setPixmap(pixmap);
}

void IconSettingsDialog::chooseTarget()
{
    if (core::traitsOf(m_item.itemClass).holdsChildren && !m_item.children.isEmpty())
    {
        return;
    }

    if (m_item.itemClass == core::ItemClass::Folder)
    {
        // 文件夹快捷图标：换目录而不是换文件，类型保持 Folder（点击仍然打开目录）
        const QString dir = QFileDialog::getExistingDirectory(this, tr("选择文件夹"), m_item.target,
                                                              QFileDialog::ShowDirsOnly);
        if (dir.isEmpty())
        {
            return;
        }
        const QFileInfo info(dir);
        m_item.target = core::toUserPath(info.absoluteFilePath());
        m_item.itemClass = core::ItemClass::Folder;
        m_item.name = info.fileName().isEmpty() ? info.absoluteFilePath() : info.fileName();
    }
    else
    {
        // 程序 / URL：换文件，类型归一成 App（getOpenFileName 只返回文件）
        const QString path =
            QFileDialog::getOpenFileName(this, tr("选择图标对应的目标"), m_item.target,
                                         tr("程序 (*.exe *.EXE *.lnk *.LNK);;所有文件 (*.*)"));
        if (path.isEmpty())
        {
            return;
        }
        const QFileInfo info(path);
        m_item.target = core::toUserPath(info.absoluteFilePath());
        m_item.itemClass = core::ItemClass::App;
        // 名字跟随新目标：DockModel 只在 name 为空时才回退成文件名，
        // 这里不同步会把旧名字写回配置，与「名字来自目标文件」的约定矛盾
        m_item.name = info.completeBaseName();
    }

    m_name->setText(m_item.name);
    m_path->setText(m_item.target);
    m_path->setCursorPosition(0);
    refreshPreview();
}

void IconSettingsDialog::chooseIconFile()
{
    // 选择 + 后缀过滤 + 可用性校验（含拒绝提示）都在 ui/common/IconFile 里，
    // 与文件夹编辑对话框共用一份
    const QString absolute = pickIconFile(this, tr("选择图标文件"));
    if (absolute.isEmpty())
    {
        return;
    }
    // 不再单独用 QIcon 判空：classifyIconFile() 已经真解码过一帧，两处走同一套插件
    m_item.iconPath = absolute;
    refreshPreview();
}
void IconSettingsDialog::resetIcon()
{
    m_item.iconPath.clear();
    refreshPreview();
}

void IconSettingsDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // 构造时窗口还没附着到屏幕，devicePixelRatioF() 用的是主屏比例：
    // 在混合 DPI 下预览会按错误档位光栅化，显示后再补一次
    refreshPreview();
}

void IconSettingsDialog::mousePressEvent(QMouseEvent* event)
{
    // 无边框窗口没有系统标题栏可拖：按在面板空白处即拖动整窗，子控件自己消费的事件不受影响
    if (m_dragMover.press(this, event))
    {
        return;
    }
    QDialog::mousePressEvent(event);
}

void IconSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragMover.move(this, event))
    {
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void IconSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    m_dragMover.release(event);
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui
