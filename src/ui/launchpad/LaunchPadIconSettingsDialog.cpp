/**
 * @file   LaunchPadIconSettingsDialog.cpp
 * @brief  启动台「图标设置」对话框实现（形态与字段见头文件说明）。
 *
 * @details 布局自上而下：标题行（标题 + 关闭）、一句居中说明、圆角图标预览、居中显示名、目标路径行
 *          （输入框 + 「修改」）、红色提示行、按钮行（修正图标 / 选择图标 / 保存）。
 *          窗口无系统标题栏，靠标题行与空白区拖动。
 *
 * @note 预览与校验都挂在路径输入框的 `textChanged` 上：手输、粘贴、「修改」选完文件都走
 *       同一条更新路径，不会出现「输入框变了、预览还没变」。
 */

#include <QColor>
#include <QDir>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QShowEvent>
#include <QUrl>
#include <QVBoxLayout>

#include "core/PathText.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/dialogs/IconPickerDialog.hpp"
#include "ui/launchpad/LaunchPadIconSettingsDialog.hpp"
#include "win/shell/ShellIcons.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::ui
{
namespace
{
/// 对话框宽度（逻辑像素）：固定宽度让三颗按钮与 160px 预览都不会被挤变形。
constexpr qint32 kDialogWidth = 320;
/// 面板左右内边距（与布局里的 setContentsMargins 一致，算预览边长时要用）。
constexpr qint32 kPanelHMargin = 18;
/// 预览方块边长的下限与上限：太小看不清图标，太大挤掉下面的按钮行。
constexpr qint32 kPreviewMinSide = 128;
constexpr qint32 kPreviewMaxSide = 160;
/// 预览方块圆角半径。
constexpr qint32 kPreviewRadius = 20;
/// 图标在图块里的占比：留白让圆角底露出来。
constexpr qreal kPreviewGlyphRatio = 0.66;
/// 「修改」按钮宽度：两个字加内边距，固定住避免路径长时被压窄。
constexpr qint32 kEditButtonWidth = 56;
/// 内置图标库的每行列数（内置图标边长 44px，8 列在 440px 左右）。
constexpr qint32 kBuiltinIconColumns = 8;

/**
 * @brief 预览方块的浅色底（不随皮肤变：黑色 内置图标靠它才在深色面板上可见）。
 * @return 固定的浅灰白。
 */
QColor previewBackground()
{
    return QColor(246, 246, 250);
}

/**
 * @brief 由皮肤生成对话框样式表。
 * @param skin 当前皮肤。
 * @return 面板样式（与其它对话框同一套配色）+ 红色提示行。
 * @note 面板样式表里没有「错误提示」这一档，这里单独补一条，免得各调用点各写一份行内样式。
 */
QString dialogStyleSheet(const render::SkinSpec& skin)
{
    const QString hint = QStringLiteral("QFrame#panel QLabel#hint{color:%1;font-size:11px;}")
                             .arg(render::cssColor(QColor(255, 118, 110)));
    return panelStyleSheet(skin) + hint;
}

/**
 * @brief 按内容区宽度决定预览方块边长。
 * @param contentWidth 面板内容区宽度（逻辑像素）。
 * @return 夹在 `[kPreviewMinSide, kPreviewMaxSide]` 之间的边长。
 * @note 窗口宽度固定，当前恒等于上限；留出换算，以后调宽度或字号时不必再改预览尺寸。
 */
qint32 previewSideFor(qint32 contentWidth)
{
    return qBound(kPreviewMinSide, contentWidth, kPreviewMaxSide);
}

/**
 * @brief 判断目标是否可以作为启动台条目保存。
 * @param target 输入框里的文本（允许首尾空白）。
 * @return 存在的绝对路径、或带 scheme 的网址返回 true；空串与不存在的路径返回 false。
 * @note 判据与落盘层的 `LaunchPadItemsStore` 保持一致（存在的绝对路径 + scheme 长度 > 1）：
 *       否则会出现「对话框不让保存，但存储层本来认这条」的死角（例如目标是目录的条目）。
 * @note 网址判定用 `QUrl(target)` 而不是 `QUrl::fromUserInput()`：后者会把不存在的本地路径
 *       归一成 `file://` URL，于是打错的盘符路径也被判成合法网址，保存按钮永远可点；
 *       盘符 `C:` 会被 `QUrl` 解析成长度 1 的 scheme，因此再要求 scheme 长度 > 1。
 */
bool isAcceptableTarget(const QString& target)
{
    const QString trimmed = target.trimmed();
    if (trimmed.isEmpty())
    {
        return false;
    }
    const QFileInfo info(trimmed);
    if (info.isAbsolute() && info.exists())
    {
        return true;
    }
    const QUrl url(trimmed);
    return url.isValid() && url.scheme().size() > 1;
}

/**
 * @brief 目标文件里可提取的一个图标及其真实索引。
 */
struct ShellIconCandidate
{
    qint32 index{-1};  ///< 该图标在文件里的索引，写回 `iconIndex`
    QIcon icon;        ///< 提取到的图标
};

/**
 * @brief 取目标文件里的候选图标。
 * @param target 条目目标（只有已存在的本地文件才可能有图标）。
 * @return 按索引升序的候选项，最多 `win::kShellIconPickerLimit` 个；没有图标返回空列表。
 * @note 逐索引调用 `win::shellIconAt()`，不用 `win::shellIcons()` 的返回值下标：
 *       后者会跳过提取失败的索引，列表下标不等于真实 `iconIndex`（见 ShellIcons.hpp 的
 *       warning），直接拿它写回会让「修正图标」选错图。
 */
QList<ShellIconCandidate> shellIconCandidates(const QString& target)
{
    QList<ShellIconCandidate> candidates;
    const QString path = win::iconSourcePath(target);
    const qint32 total = win::shellIconCount(path);
    if (total <= 0)
    {
        return candidates;
    }
    const qint32 limit = static_cast<qint32>(qMin<qsizetype>(total, win::kShellIconPickerLimit));
    candidates.reserve(limit);
    for (qint32 index = 0; index < limit; ++index)
    {
        QIcon icon = win::shellIconAt(path, index);
        if (icon.isNull())
        {
            // 单个索引取不出来是正常情况（资源缺失），跳过但保留其余索引的真实值
            continue;
        }
        candidates.append(ShellIconCandidate{index, icon});
    }
    return candidates;
}

/**
 * @brief 收集内置图标库条目。
 * @return 「资源路径 + 图标」列表，按文件名排序；资源缺失时为空列表。
 * @note 直接用编进资源的 内置图标集（`:/icons/ui/*.svg`），不新增素材、不维护清单：
 *       资源清单在根 CMakeLists 里，删改图标时两侧自然同步。
 */
QList<IconPickerEntry> builtinIconEntries()
{
    QList<IconPickerEntry> entries;
    const QDir dir(QStringLiteral(":/icons/ui"));
    const QStringList names = dir.entryList({QStringLiteral("*.svg")}, QDir::Files, QDir::Name);
    entries.reserve(names.size());
    for (const QString& name : names)
    {
        const QString path = dir.absoluteFilePath(name);
        // 展示也用原图：预览方块的浅底保证黑色描边可见，选到什么样、保存后就是什么样
        entries.append(IconPickerEntry{path, QIcon(path)});
    }
    return entries;
}

/**
 * @brief 按回退链解析出要画进预览的图标位图。
 * @param item 编辑中的条目副本。
 * @param side 预览方块边长（逻辑像素）。
 * @param dpr 目标设备像素比。
 * @return 回退链上第一个能解出像素的图标位图；全部失败返回空位图。
 *
 * @details 回退顺序（与 dock 主界面「自定义图标优先」的规则一致）：
 *          1. `iconPath` 非空：用户自己选的图标（资源路径或文件）；`.lnk` 走不带叠加的取图，
 *             避免预览出现快捷方式箭头；
 *          2. `target` 解析后的图标来源是已存在的文件且 `iconIndex >= 0`：取该文件里第
 *             iconIndex 个系统图标（`.lnk` 先解析到目标，否则取不到资源）；
 *          3. `target` 是 `.lnk`：取不带外壳叠加的图标（避免快捷方式箭头）；其余目标用
 *             `QFileIconProvider` 判定的默认图标（资源管理器里看到的那个）；
 *          4. 内置兜底图标 `:/icons/ui/apps.svg`。
 * @note 每一步都真解码一次（`QIcon::pixmap()` 为空才算失败）：`QIcon::isNull()` 对
 *       「文件打不开 / 缺 SVG 插件」的路径仍可能为假，只看它会把空白当成结果。
 */
QPixmap resolvePreviewPixmap(const launcher::LaunchPadItem& item, qint32 side, qreal dpr)
{
    const qreal ratio = dpr > 0.0 ? dpr : 1.0;
    const qint32 glyph = qMax<qint32>(1, qRound(static_cast<qreal>(side) * kPreviewGlyphRatio));
    const QSize glyphSize(glyph, glyph);

    if (!item.iconPath.isEmpty())
    {
        // 与 IconLoader 的自定义图标分支一致：.lnk 不能交给 QIcon（解不出来），
        // 先走不带叠加的 shell 取图，失败再退回 QIcon
        if (win::isShortcutPath(item.iconPath))
        {
            const QPixmap shortcut =
                win::shellIconWithoutOverlays(item.iconPath).pixmap(glyphSize, ratio);
            if (!shortcut.isNull())
            {
                return shortcut;
            }
        }
        const QPixmap custom = QIcon(item.iconPath).pixmap(glyphSize, ratio);
        if (!custom.isNull())
        {
            return custom;
        }
    }

    const QString target = item.target.trimmed();
    const QFileInfo info(target);
    // .lnk 的图标资源在目标文件里：ExtractIconExW 不解析快捷方式，
    // 索引必须按 iconSourcePath() 解析后的路径解释（与 shellIconCandidates() 一致）
    const QFileInfo iconSource(win::iconSourcePath(target));
    if (iconSource.isFile() && item.iconIndex >= 0)
    {
        const QPixmap fromTarget = win::shellIconAt(iconSource.absoluteFilePath(), item.iconIndex)
                                       .pixmap(glyphSize, ratio);
        if (!fromTarget.isNull())
        {
            return fromTarget;
        }
    }

    if (!target.isEmpty())
    {
        // .lnk 不能交给 QFileIconProvider：它取到的快捷方式图标带箭头；
        // 与 dock / 启动台主界面走同一条无叠加取图路径
        if (info.isFile() && win::isShortcutPath(target))
        {
            const QPixmap shortcut =
                win::shellIconWithoutOverlays(info.absoluteFilePath()).pixmap(glyphSize, ratio);
            if (!shortcut.isNull())
            {
                return shortcut;
            }
        }
        const QPixmap fallback = QFileIconProvider().icon(info).pixmap(glyphSize, ratio);
        if (!fallback.isNull())
        {
            return fallback;
        }
    }

    return QIcon(QStringLiteral(":/icons/ui/apps.svg")).pixmap(glyphSize, ratio);
}

/**
 * @brief 合成预览方块：圆角浅底 + 居中图标，取不到位图时画虚线占位。
 * @param glyph 图标位图（可空）。
 * @param side 方块边长（逻辑像素）。
 * @param dpr 目标设备像素比。
 * @return 非空的方块位图（已带像素比）。
 */
QPixmap composePreview(const QPixmap& glyph, qint32 side, qreal dpr)
{
    const qreal ratio = dpr > 0.0 ? dpr : 1.0;
    const qint32 pixels = qMax<qint32>(1, qRound(static_cast<qreal>(side) * ratio));
    QPixmap canvas(pixels, pixels);
    canvas.setDevicePixelRatio(ratio);
    canvas.fill(Qt::transparent);

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const QRectF box(0.5, 0.5, side - 1.0, side - 1.0);
    QPainterPath shape;
    shape.addRoundedRect(box, kPreviewRadius, kPreviewRadius);
    painter.fillPath(shape, previewBackground());

    if (!glyph.isNull())
    {
        // 位图自带像素比：按逻辑尺寸居中即可，不需要自己乘除 DPR
        const QSizeF logical(glyph.width() / glyph.devicePixelRatio(),
                             glyph.height() / glyph.devicePixelRatio());
        painter.drawPixmap(QPointF((side - logical.width()) / 2.0, (side - logical.height()) / 2.0),
                           glyph);
    }
    else
    {
        // 全部回退都失败：画一圈虚线，明确「这里本该是图标」而不是空白
        QPen pen(QColor(170, 170, 180));
        pen.setStyle(Qt::DashLine);
        painter.setPen(pen);
        painter.drawPath(shape);
    }
    painter.end();
    return canvas;
}

}  // namespace

LaunchPadIconSettingsDialog::LaunchPadIconSettingsDialog(const launcher::LaunchPadItem& item,
                                                         const render::SkinSpec& skin,
                                                         QWidget* parent)
    : QDialog(parent), m_skin(skin), m_item(item)
{
    // 注册信号参数类型，供 QSignalSpy 与队列连接按名字解析；qRegisterMetaType 幂等
    qRegisterMetaType<launcher::LaunchPadItem>("my_dock::launcher::LaunchPadItem");
    setWindowTitle(tr("图标设置"));
    applyPanelDialogChrome(*this, kDialogWidth);
    setStyleSheet(dialogStyleSheet(skin));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    outer->addWidget(panel);

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(kPanelHMargin, 12, kPanelHMargin, 16);
    layout->setSpacing(10);

    // ---- 标题行：标题居中、关闭按钮靠右 ----
    auto* header = new QHBoxLayout();
    header->setSpacing(6);
    auto* title = new QLabel(tr("图标设置"), panel);
    title->setObjectName(QStringLiteral("title"));
    title->setAlignment(Qt::AlignCenter);
    auto* closeButton = addHeaderCloseButton(panel, this);
    balanceHeaderForTitle(header);
    header->addWidget(title, 1);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);

    layout->addWidget(addHeaderSubtitle(panel, tr("从内置图标库更换图标并调整显示名称")));

    // ---- 图标预览 ----
    m_preview = new QLabel(panel);
    m_preview->setObjectName(QStringLiteral("preview"));
    m_preview->setAlignment(Qt::AlignCenter);
    const qint32 side = previewSideFor(kDialogWidth - kPanelHMargin * 2);
    m_preview->setFixedSize(side, side);
    layout->addWidget(m_preview, 0, Qt::AlignHCenter);

    // ---- 显示名（可编辑：用户可以改图标下面的名字）----
    m_name = new QLineEdit(panel);
    m_name->setObjectName(QStringLiteral("itemName"));
    m_name->setAlignment(Qt::AlignCenter);
    m_name->setPlaceholderText(tr("图标名称"));
    m_name->setMaxLength(64);
    layout->addWidget(m_name);

    // ---- 目标路径 + 修改 ----
    auto* pathRow = new QHBoxLayout();
    pathRow->setSpacing(8);
    m_path = new QLineEdit(panel);
    // 稳定对象名：名称框也是 QLineEdit，用例与自动化按名字取，不靠创建顺序
    m_path->setObjectName(QStringLiteral("targetPath"));
    m_path->setPlaceholderText(tr("程序路径或网址"));
    auto* editButton = makePanelButton(panel, tr("修改"), QStringLiteral("compact"));
    editButton->setFixedWidth(kEditButtonWidth);
    connect(editButton, &QPushButton::clicked, this, &LaunchPadIconSettingsDialog::chooseTarget);
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(editButton, 0);
    layout->addLayout(pathRow);

    // ---- 校验提示：只有目标非法时显示 ----
    m_hint = new QLabel(panel);
    m_hint->setObjectName(QStringLiteral("hint"));
    m_hint->setWordWrap(true);
    m_hint->setVisible(false);
    layout->addWidget(m_hint);

    // ---- 按钮行：修正图标 / 选择图标 / 保存 ----
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    QPushButton* fixButton = makePanelButton(panel, tr("修正图标"));
    QPushButton* pickButton = makePanelButton(panel, tr("选择图标"));
    m_save = makePanelButton(panel, tr("保存"), QStringLiteral("primary"));
    m_save->setDefault(true);
    m_save->setAutoDefault(true);
    connect(fixButton, &QPushButton::clicked, this, &LaunchPadIconSettingsDialog::fixIcon);
    connect(pickButton, &QPushButton::clicked, this,
            &LaunchPadIconSettingsDialog::chooseBuiltinIcon);
    connect(m_save, &QPushButton::clicked, this, &LaunchPadIconSettingsDialog::commit);
    buttons->addWidget(fixButton);
    buttons->addWidget(pickButton);
    buttons->addWidget(m_save);
    layout->addLayout(buttons);

    m_name->setText(m_item.name);
    // 只有本地绝对路径才转成 Windows 写法：这个输入框也接受网址，
    // 把 https:// 改成 https:\\ 会让 URL 失效
    m_path->setText(QFileInfo(m_item.target).isAbsolute() ? core::toUserPath(m_item.target)
                                                                  : m_item.target);
    // setText 会把光标移到末尾：长路径要在这里把它拨回起点，否则右侧截断看不到盘符/目录开头
    m_path->setCursorPosition(0);
    // 手输、粘贴、文件选择框最终都走这一条：一个入口同步目标、校验与预览
    // 名称即时同步：保存时直接带出去，不做二次解析
    connect(m_name, &QLineEdit::textChanged, this,
            [this](const QString& text)
            {
                m_item.name = text;
            });
    connect(m_path, &QLineEdit::textChanged, this,
            [this](const QString& text)
            {
                m_item.target = text;
                updateValidity();
                refreshPreview();
            });
    updateValidity();
    refreshPreview();
}

launcher::LaunchPadItem LaunchPadIconSettingsDialog::editedItem() const
{
    return m_item;
}

void LaunchPadIconSettingsDialog::refreshPreview()
{
    const qreal dpr = devicePixelRatioF();
    const qint32 side = m_preview->width();
    m_preview->setPixmap(composePreview(resolvePreviewPixmap(m_item, side, dpr), side, dpr));
}

void LaunchPadIconSettingsDialog::updateValidity()
{
    const bool valid = isAcceptableTarget(m_item.target);
    if (m_save != nullptr)
    {
        m_save->setEnabled(valid);
    }
    setHint(valid ? QString() : tr("目标不存在：请填写已存在的绝对路径或有效网址"));
}

void LaunchPadIconSettingsDialog::setHint(const QString& text)
{
    m_hint->setText(text);
    m_hint->setVisible(!text.isEmpty());
}

void LaunchPadIconSettingsDialog::chooseTarget()
{
    const QString path =
        QFileDialog::getOpenFileName(this, tr("选择启动目标"), m_path->text(),
                                     tr("程序 (*.exe *.EXE *.lnk *.LNK);;所有文件 (*.*)"));
    if (path.isEmpty())
    {
        return;
    }
    // 只写回输入框：textChanged 是唯一的同步入口，预览与校验都挂在它上面
    m_path->setText(core::toUserPath(QFileInfo(path).absoluteFilePath()));
}

void LaunchPadIconSettingsDialog::fixIcon()
{
    // 目标可能是快捷方式：.lnk 本身没有可用图标资源（取出来的是快捷方式箭头或空），
    // 要先解析到它指向的应用，再从应用里取图标；解析失败才退回快捷方式自身
    const QList<ShellIconCandidate> candidates = shellIconCandidates(m_item.target);
    if (candidates.isEmpty())
    {
        // 文本 / 网址 / 不存在的路径都没有图标资源：保持原状，只给一行提示
        setHint(tr("这个目标里没有可提取的图标"));
        return;
    }
    if (candidates.size() == 1)
    {
        // 只有一个图标时不必再让用户多点一次
        applySystemIcon(candidates.first().index);
        return;
    }

    QList<QIcon> icons;
    QList<qint32> indices;
    icons.reserve(candidates.size());
    indices.reserve(candidates.size());
    for (const ShellIconCandidate& candidate : candidates)
    {
        icons.append(candidate.icon);
        indices.append(candidate.index);
    }

    // 一排图标（每行 = 条目数 → 单行横向滚动），标题与「修正图标」按钮同名
    const qint32 columns = static_cast<qint32>(icons.size());
    auto* picker = new IconPickerDialog(tr("修正图标"), icons, columns, m_skin, this);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker, &QDialog::accepted, this,
            [this, picker, indices]()
            {
                const qsizetype picked = static_cast<qsizetype>(picker->selectedIndex());
                if (picked < 0 || picked >= indices.size())
                {
                    return;
                }
                applySystemIcon(indices.at(picked));
            });
    picker->open();
}

void LaunchPadIconSettingsDialog::chooseBuiltinIcon()
{
    const QList<IconPickerEntry> entries = builtinIconEntries();
    if (entries.isEmpty())
    {
        setHint(tr("内置图标库为空"));
        return;
    }
    auto* picker = new IconPickerDialog(tr("选择图标"), entries, kBuiltinIconColumns, m_skin, this);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    connect(picker, &QDialog::accepted, this,
            [this, picker]()
            {
                const QString path = picker->selectedPath();
                if (path.isEmpty())
                {
                    return;
                }
                // 内置图标是资源路径：写进 iconPath 并复位索引，预览随即改用它
                m_item.iconPath = path;
                m_item.iconIndex = -1;
                refreshPreview();
                // 顺手重算提示行：上一次「没有可提取图标」的提示到这里已经过期，
                // 目标非法时 updateValidity() 会重新把校验提示显示出来
                updateValidity();
            });
    picker->open();
}

void LaunchPadIconSettingsDialog::applySystemIcon(qint32 index)
{
    // 「修正图标」= 回到目标自带的系统图标：必须清掉自定义图标路径，
    // 否则预览与 dock 都仍优先用 iconPath，iconIndex 改了也看不出来
    m_item.iconIndex = index;
    m_item.iconPath.clear();
    refreshPreview();
    updateValidity();
}

void LaunchPadIconSettingsDialog::commit()
{
    // 按钮已按校验结果禁用，这里兜底（比如程序直接调用，或回车绕过了禁用态）
    if (!isAcceptableTarget(m_item.target))
    {
        return;
    }
    // 去掉首尾空白：手输/粘贴很容易带上，落盘后会让「路径存在」的判断漂移
    m_item.target = m_item.target.trimmed();
    // 名称也收敛一下：空名退回目标文件名（与加载路径的兜底一致），避免出现无名图标
    m_item.name = m_item.name.trimmed();
    if (m_item.name.isEmpty())
    {
        m_item.name = QFileInfo(m_item.target).completeBaseName();
        if (m_item.name.isEmpty())
        {
            m_item.name = m_item.target;
        }
    }
    emit itemAccepted(m_item);
    accept();
}

void LaunchPadIconSettingsDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // 构造时窗口还没附着到屏幕，devicePixelRatioF() 用的是主屏比例：
    // 混合 DPI 下预览会按错误档位光栅化，显示后再补一次
    refreshPreview();
}

void LaunchPadIconSettingsDialog::mousePressEvent(QMouseEvent* event)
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

void LaunchPadIconSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void LaunchPadIconSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui
