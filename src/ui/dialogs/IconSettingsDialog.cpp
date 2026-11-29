/**
 * @file   IconSettingsDialog.cpp
 * @brief  「图标设置」对话框实现（形态与字段见头文件说明）。
 *
 * @details 布局自上而下：标题行（标题 + 关闭）、一句居中说明、128px 预览、显示名、目标路径行、
 *          按钮行（修正图标 / 选择图标 / 保存）。窗口无系统标题栏，靠标题行与空白区拖拽移动。
 */
#include <QDir>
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
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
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

/**
 * @brief 图片类候选图标的后缀（过滤器用；能否解码仍由 QImageReader 判定）。
 */
QStringList imageSuffixes()
{
    return {QStringLiteral("png"), QStringLiteral("ico"), QStringLiteral("bmp"),
            QStringLiteral("jpg"), QStringLiteral("jpeg")};
}

/**
 * @brief 非图片、但 shell 能提取出专属图标的后缀。
 * @note 过滤器、白名单与提示文案都从这一份清单派生，避免三处各写一份后漂移。
 */
QStringList shellIconSuffixes()
{
    // 常见文档 / 压缩包 / 脚本也有各自的 shell 图标；不在这里列出的类型（如 .txt）
    // 只会拿到通用文件图标，仍然拒绝
    return {QStringLiteral("exe"),       QStringLiteral("dll"),  QStringLiteral("lnk"),
            QStringLiteral("url"),       QStringLiteral("msc"),  QStringLiteral("cpl"),
            QStringLiteral("appref-ms"), QStringLiteral("pdf"),  QStringLiteral("zip"),
            QStringLiteral("7z"),        QStringLiteral("rar"),  QStringLiteral("msi"),
            QStringLiteral("bat"),       QStringLiteral("cmd"),  QStringLiteral("ps1"),
            QStringLiteral("doc"),       QStringLiteral("docx"), QStringLiteral("xls"),
            QStringLiteral("xlsx"),      QStringLiteral("ppt"),  QStringLiteral("pptx"),
            QStringLiteral("mp3"),       QStringLiteral("mp4")};
}
}  // namespace

IconFileKind classifyIconFile(const QString& path)
{
    const QFileInfo info(path);
    if (path.isEmpty() || !info.exists() || !info.isFile())
    {
        return IconFileKind::Rejected;
    }
    // 图片：必须真能解码（canRead() 只看文件头，截断 / 损坏的 png 会漏过）。
    // 按图标尺寸缩放解码：整图解码在大图 / 解压炸弹上会卡顿甚至触发 Qt 的分配上限，
    // 那种情况下合法的大图会被误判成「无法解码」
    QImageReader reader(path);
    if (reader.canRead())
    {
        const QSize source = reader.size();
        const bool knownSize = source.isValid() && !source.isEmpty();
        // 尺寸过大直接拒绝：PNG/BMP 的 setScaledSize() 只是解码后缩放，
        // 真正的大图（或解压炸弹）会在 GUI 线程里整图解码
        constexpr qint32 kMaxIconDimension = 8192;
        if (knownSize &&
            (source.width() > kMaxIconDimension || source.height() > kMaxIconDimension))
        {
            return IconFileKind::Rejected;
        }
        // 只往小里缩：小图放大解码没有意义，还会多一次重采样
        if (knownSize &&
            (source.width() > kIconValidationSize || source.height() > kIconValidationSize))
        {
            // KeepAspectRatio 对超长图会算出 0（1x2000 → 0x64），空尺寸会让 read() 返回空图
            QSize scaled =
                source.scaled(QSize(kIconValidationSize, kIconValidationSize), Qt::KeepAspectRatio);
            scaled = QSize(qMax<qint32>(1, scaled.width()), qMax<qint32>(1, scaled.height()));
            reader.setScaledSize(scaled);
        }
        if (!reader.read().isNull())
        {
            return IconFileKind::Image;
        }
        // 解码失败一律拒绝：超大图（PNG 会在缩放前整图解码）在 IconLoader 侧同样解不出来，
        // 存下路径只会让 dock 渲染成空白图标，不如让用户换一张图
    }
    // 非图片：只有这些类型能由 shell 提取出有意义的图标；其余文件（txt 等）
    // 只会得到通用文档图标，接受它等于把用户的图标换成一张废图
    return shellIconSuffixes().contains(info.suffix().toLower()) ? IconFileKind::ShellIcon
                                                                 : IconFileKind::Rejected;
}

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
        m_item.target = QDir::toNativeSeparators(info.absoluteFilePath());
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
        m_item.target = QDir::toNativeSeparators(info.absoluteFilePath());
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
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    // 过滤器与下面的提示都从同一份后缀清单生成：三处各写一份就会漂移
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
    // 与 classifyIconFile() 共用同一套判定（不在这里再维护一份后缀表）：
    // 图片必须真能解码，非图片只接受 shell 能提取图标的类型
    const IconFileKind kind = classifyIconFile(absolute);
    if (kind == IconFileKind::Rejected)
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
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void IconSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void IconSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui
