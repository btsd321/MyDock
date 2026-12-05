/**
 * @file   LaunchPadSettingsDialog.cpp
 * @brief  启动台设置面板实现（字段、交互约定见头文件说明）。
 *
 * @details 布局自上而下：标题行（标题 + ✕）、一句居中说明、三段行卡片（网格 / 图标 / 背景）、
 *          底部按钮行（恢复默认 / 关闭）。窗口无系统标题栏，靠标题行与空白区拖动。
 *
 * @note 所有控件只挂一个出口 `onControlEdited()`：先读全部控件，再刷新派生文字与可用性，
 *       最后发一次 `settingsEdited()`。这样「改背景来源」也会顺带刷新百分比读数。
 */

#include <QCheckBox>
#include <QColorDialog>
#include <QEasingCurve>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMetaType>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "core/PathText.hpp"
#include "render/Skin.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/common/UiStyle.hpp"
#include "ui/common/WindowDragMover.hpp"
#include "ui/launchpad/BackgroundSettingsSection.hpp"
#include "ui/launchpad/LaunchPadSettingsDialog.hpp"
#include "ui/launchpad/LaunchPadSettingsWidgets.hpp"
#include "win/system/DesktopWallpaper.hpp"

namespace my_dock::ui
{
namespace
{
using detail::addSectionTitle;
using detail::addSettingRow;
using detail::applyThumbnail;
using detail::kBackgroundCardHeight;
using detail::kBrowseButtonWidth;
using detail::kColorButtonWidth;
using detail::kColorEditWidth;
using detail::kPercentLabelWidth;
using detail::kRowHMargin;
using detail::kRowVMargin;
using detail::kSliderWidth;
using detail::kThumbSide;
using detail::makeButton;
using detail::makeThumbLabel;
using detail::swatchStyle;
/// 对话框宽度（逻辑像素）：最宽的一行是「图片 + 路径 + 浏览…」，420 刚好放得下。
constexpr qint32 kDialogWidth = 420;
/// 停靠成「左侧整列」时的最小宽度：内容更宽时按内容宽
constexpr qint32 kPanelMinWidth = 360;
/// 面板左右内边距（与布局里的 setContentsMargins 一致）。
constexpr qint32 kPanelMargin = 18;
/// 数字框固定宽度：各行右边缘对齐，不随内容长短漂移。
constexpr qint32 kControlWidth = 108;
constexpr qint32 kCloseButtonSide = 22;
/// 图标边长 / 槽位倍率 / 模糊强度 / 放置区域的范围一律取数据层共享常量
/// （LaunchPadModel.hpp 的 kMin* / kMax*），面板放行的区间与落盘钳制口径保持一致。
constexpr qint32 kIconSizeStep = 4;
/// 槽位倍率（相对图标大小的百分比）的步长。
constexpr qint32 kCellSizeStep = 5;
/// 放置区域百分比的步长：直接复用数据层常量，避免「面板放行 10、落盘钳回 20」。
constexpr qint32 kAreaStep = 5;

/**
 * @brief 由皮肤生成面板样式表。
 * @param skin 当前皮肤。
 * @return `panelStyleSheet()` 补上本对话框专用规则后的样式表。
 * @note 补的规则都来自 `MenuTheme` 的派生色（surface / accent / 次要文字），
 *       不在对话框里另写一套十六进制：
 *       - 四个来源按钮做成四等分的 segmented control，选中态用描边 + 字重；
 *       - 段标题只要字号与字重，颜色沿用 `QFrame#panel QLabel` 的统一文字色；
 *       - 百分比读数（模糊强度的 `percentValue` 与不透明度的 `opacityValueLabel`）
 *         右对齐同一套字号与颜色，避免拖动时数字左右跳、两行视觉不一致；
 *       - 详情卡的标题 / 副标题、缩略图与色块的圆角边框。
 */
QString dialogStyleSheet(const render::SkinSpec& skin)
{
    const QString text = render::cssColor(menuTextColor(skin));
    const QString surface = render::cssColor(panelSurfaceColor(skin));
    const QString accent = render::cssColor(panelAccentColor(skin));
    const QString dim = render::cssColor(panelTextDimColor(skin));
    const QString extra =
        QStringLiteral(
            "QFrame#panel QLabel#sectionTitle{font-size:12px;font-weight:600;}"
            "QFrame#panel QLabel#percentValue, QFrame#panel QLabel#opacityValueLabel,"
            "QFrame#panel QLabel#audioValueLabel{"
            "QFrame#panel QLabel#backgroundCardTitle{font-size:13px;font-weight:600;}"
            "QFrame#panel QLabel#backgroundCardDetail{font-size:12px;color:%4;}"
            "QFrame#panel QFrame#backgroundSystemPage,"
            "QFrame#panel QFrame#backgroundSolidPage,"
            "QFrame#panel QFrame#backgroundEnginePage,"
            "QFrame#panel QFrame#backgroundImagePage{"
            "background-color:%2;border-radius:10px;}"
            "QFrame#panel QLabel#backgroundEngineBadge{"
            "background-color:%2;border:1px solid %3;border-radius:8px;"
            "color:%3;font-size:14px;font-weight:600;}"
            "QFrame#panel QLabel#backgroundSystemThumb,"
            "QFrame#panel QLabel#backgroundImageThumb{"
            "background-color:%2;border:1px solid %4;border-radius:8px;}"
            "QFrame#panel QLabel#backgroundColorSwatch{"
            "border:1px solid %4;border-radius:8px;}")
            .arg(text, surface, accent, dim);
    return panelStyleSheet(skin) + extra;
}
}  // namespace

LaunchPadSettingsDialog::LaunchPadSettingsDialog(const launcher::LaunchPadSettings& settings,
                                                 const render::SkinSpec& skin, QWidget* parent)
    : QDialog(parent), m_settings(settings)
{
    // 注册信号参数类型，供 QSignalSpy 与队列连接按名字解析；qRegisterMetaType 幂等
    qRegisterMetaType<launcher::LaunchPadSettings>("my_dock::launcher::LaunchPadSettings");
    setObjectName(QStringLiteral("mydockPanelDialog"));
    setWindowTitle(tr("启动台设置"));
    // 启动台本身是 Qt::Tool + WindowStaysOnTopHint 的全屏窗口：设置面板必须同样置顶，
    // 否则它会被全屏启动台整个盖住（用户看到的就是"点了没反应"）。
    // 用 Qt::Tool 而不是 Dialog：不占任务栏、不抢任务切换条目
    setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(dialogStyleSheet(skin));
    m_skin = skin;
    // 非模态：面板要贴住启动台左侧滑入滑出，用户还要能继续点启动台里的图标
    setModal(false);
    setMinimumWidth(kPanelMinWidth);
    resize(kDialogWidth, height());

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    outer->addWidget(panel);

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(kPanelMargin, 12, kPanelMargin, 16);
    layout->setSpacing(8);

    buildHeader(layout);
    buildGridSection(layout);
    buildIconSection(layout);
    buildBackgroundSection(layout);
    buildButtonRow(layout);
    // 贴左整列时窗口会被拉高：额外高度交给弹簧，卡片与分区标题保持原高
    layout->addStretch(1);
    connectSignals();
    applySettingsToWidgets();
    // 先定下尺寸：首次显示要按 parent 居中，而 showEvent 里拿到的宽高必须是最终值
    adjustSize();
}

launcher::LaunchPadSettings LaunchPadSettingsDialog::editedSettings() const
{
    return m_settings;
}

void LaunchPadSettingsDialog::buildHeader(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    auto* header = new QHBoxLayout();
    header->setSpacing(6);
    auto* title = new QLabel(tr("启动台设置"), panel);
    title->setObjectName(QStringLiteral("title"));
    title->setAlignment(Qt::AlignCenter);
    // compact：QSS 里去掉通用按钮的左右内边距，否则 22px 的方按钮内容区会被挤成负数
    auto* closeButton = makeButton(panel, QStringLiteral("×"), QStringLiteral("compact"));
    closeButton->setFixedSize(kCloseButtonSide, kCloseButtonSide);
    connect(closeButton, &QPushButton::clicked, this, &LaunchPadSettingsDialog::closeRequested);
    header->addWidget(title, 1);
    balanceHeaderForTitle(header);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);
    layout->addWidget(addHeaderSubtitle(panel, tr("网格、图标与背景；改动即时生效")));
}

void LaunchPadSettingsDialog::buildGridSection(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    addSectionTitle(layout, tr("网格"));

    // 启动台的列数由「放置区域宽度 ÷ 槽位宽度」自动算，行数随内容增长，
    // 所以这里不提供行列数，只提供放置区域占窗口宽高的百分比
    m_areaSpin = new QSpinBox(panel);
    m_areaSpin->setObjectName(QStringLiteral("areaSpin"));
    m_areaSpin->setRange(launcher::kMinAreaPercent, launcher::kMaxAreaPercent);
    m_areaSpin->setSingleStep(kAreaStep);
    m_areaSpin->setSuffix(QStringLiteral(" %"));
    m_areaSpin->setValue(m_settings.areaPercent);
    // 关闭键盘跟踪：逐字符输入会逐次发信号，而每次改动都要重排网格并交给调用方
    m_areaSpin->setKeyboardTracking(false);
    m_areaSpin->setFixedWidth(kControlWidth);
    addSettingRow(layout, tr("放置区域"), m_areaSpin);
}

void LaunchPadSettingsDialog::buildIconSection(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    addSectionTitle(layout, tr("图标"));

    m_iconSizeSpin = new QSpinBox(panel);
    m_iconSizeSpin->setObjectName(QStringLiteral("iconSizeSpin"));
    m_iconSizeSpin->setRange(launcher::kMinIconSize, launcher::kMaxIconSize);
    m_iconSizeSpin->setSingleStep(kIconSizeStep);
    m_iconSizeSpin->setSuffix(QStringLiteral(" px"));
    m_iconSizeSpin->setValue(m_settings.iconSize);
    m_iconSizeSpin->setKeyboardTracking(false);
    m_iconSizeSpin->setFixedWidth(kControlWidth);
    addSettingRow(layout, tr("图标大小"), m_iconSizeSpin);

    m_cellSizeSpin = new QSpinBox(panel);
    m_cellSizeSpin->setObjectName(QStringLiteral("cellSizeSpin"));
    m_cellSizeSpin->setRange(launcher::kMinCellSizePercent, launcher::kMaxCellSizePercent);
    m_cellSizeSpin->setSingleStep(kCellSizeStep);
    m_cellSizeSpin->setSuffix(QStringLiteral(" %"));
    m_cellSizeSpin->setValue(m_settings.cellSizePercent);
    m_cellSizeSpin->setKeyboardTracking(false);
    m_cellSizeSpin->setFixedWidth(kControlWidth);
    addSettingRow(layout, tr("槽位倍率"), m_cellSizeSpin);

    m_showNamesCheck = new QCheckBox(tr("显示名称"), panel);
    m_showNamesCheck->setObjectName(QStringLiteral("showNamesCheck"));
    m_showNamesCheck->setChecked(m_settings.showNames);
    addSettingRow(layout, tr("名称"), m_showNamesCheck);
}

void LaunchPadSettingsDialog::buildBackgroundSection(QVBoxLayout* layout)
{
    // 背景段整块是一个独立控件：来源 / 详情页 / 模糊 / 不透明度 / 声音都由它自己管，
    // 对话框只负责摆放、回填设置，并把它发出的 edited() 并进自己的 settingsEdited()
    m_backgroundSection = new BackgroundSettingsSection(layout->parentWidget());
    layout->addWidget(m_backgroundSection);
    connect(m_backgroundSection, &BackgroundSettingsSection::edited, this,
            [this]()
            {
                const launcher::LaunchPadSettings background =
                    m_backgroundSection->backgroundSettings();
                m_settings.backgroundSource = background.backgroundSource;
                m_settings.backgroundColor = background.backgroundColor;
                m_settings.backgroundPath = background.backgroundPath;
                m_settings.backgroundBlur = background.backgroundBlur;
                m_settings.backgroundOpacity = background.backgroundOpacity;
                m_settings.backgroundAudioEnabled = background.backgroundAudioEnabled;
                m_settings.backgroundAudioVolume = background.backgroundAudioVolume;
                emit settingsEdited(m_settings);
            });
}

void LaunchPadSettingsDialog::buildButtonRow(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    m_resetButton = makeButton(panel, tr("恢复默认"), QStringLiteral("resetButton"));
    m_closeButton = makeButton(panel, tr("关闭"), QStringLiteral("closeButton"));
    // 「关闭」是这一页的主操作：重开 autoDefault，回车即关（不会误触「恢复默认」）
    m_closeButton->setDefault(true);
    m_closeButton->setAutoDefault(true);
    buttons->addWidget(m_resetButton);
    buttons->addStretch(1);
    buttons->addWidget(m_closeButton);
    layout->addLayout(buttons);
}

void LaunchPadSettingsDialog::connectSignals()
{
    // 所有编辑类控件都走同一个出口 onControlEdited()，派生状态（百分比读数、路径行可用性）
    // 由它统一刷新，不在各个槽里各写一遍
    connect(m_areaSpin, &QSpinBox::valueChanged, this, &LaunchPadSettingsDialog::onControlEdited);
    connect(m_iconSizeSpin, &QSpinBox::valueChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    connect(m_cellSizeSpin, &QSpinBox::valueChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    connect(m_showNamesCheck, &QCheckBox::toggled, this, &LaunchPadSettingsDialog::onControlEdited);
    // 背景段的控件连接由 BackgroundSettingsSection 自己维护；它的 edited() 在
    // buildBackgroundSection() 里接上，对话框不再直接持有那些控件
    connect(m_resetButton, &QPushButton::clicked, this, &LaunchPadSettingsDialog::resetToDefaults);
    connect(m_closeButton, &QPushButton::clicked, this, &LaunchPadSettingsDialog::closeRequested);
}

void LaunchPadSettingsDialog::applySettingsToWidgets()
{
    // 回填期间控件会发 valueChanged / toggled / textChanged：置标志让 onControlEdited()
    // 直接返回，否则「恢复默认」会按控件个数发出十几次信号
    m_applying = true;
    m_areaSpin->setValue(m_settings.areaPercent);
    m_iconSizeSpin->setValue(m_settings.iconSize);
    m_cellSizeSpin->setValue(m_settings.cellSizePercent);
    m_showNamesCheck->setChecked(m_settings.showNames);
    m_applying = false;
    // 背景段的回填由它自己完成（同样会屏蔽它自己的 edited()）
    {
        m_backgroundSection->setSettings(m_settings);
    }
}

void LaunchPadSettingsDialog::syncFromWidgets()
{
    m_settings.areaPercent = m_areaSpin->value();
    m_settings.iconSize = m_iconSizeSpin->value();
    m_settings.cellSizePercent = m_cellSizeSpin->value();
    m_settings.showNames = m_showNamesCheck->isChecked();
    // 背景字段由 BackgroundSettingsSection::backgroundSettings() 在 edited() 槽里合并
}
void LaunchPadSettingsDialog::onControlEdited()
{
    if (m_applying)
    {
        return;
    }
    syncFromWidgets();
    emit settingsEdited(m_settings);
}

void LaunchPadSettingsDialog::slideOutFromLeft(const QRect& launcherRect)
{
    // 面板可能在上次打开后隔了很久才复用：系统壁纸可能换了，重刷一次缩略图与文件名
    // 面板可能在上次打开后隔了很久才复用：让背景段重刷一次缩略图与文件名
    m_backgroundSection->refreshStatus();
    // 宽度由内容决定，先让布局收敛再算位置，否则第一次弹出会偏。
    // 设置列表是贴在启动台左侧的「整列」，高度基本铺满屏幕
    adjustSize();
    const qint32 gap = 24;
    const qint32 verticalMargin = 16;
    const qint32 targetX = launcherRect.left() + gap;
    // 高度铺满（留上下边距），宽度不够时用最小宽度兜底
    const qint32 targetHeight = qMax<qint32>(height(), launcherRect.height() - verticalMargin * 2);
    const qint32 targetWidth = qMax<qint32>(width(), kPanelMinWidth);
    resize(targetWidth, targetHeight);
    const qint32 targetY = launcherRect.top() + verticalMargin;
    m_dockedPos = QPoint(targetX, targetY);
    m_docked = true;
    // show() 会同步触发 showEvent()：那里在 m_placed 为假时会按父窗口居中，
    // 位置必须完全由这里的滑入逻辑接管，所以先置 true
    m_placed = true;

    if (m_slide == nullptr)
    {
        m_slide = new QPropertyAnimation(this, "pos", this);
        m_slide->setDuration(180);
        m_slide->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_slide, &QPropertyAnimation::finished, this,
                [this]()
                {
                    // 左移动画结束后才真正隐藏：由 slideBackAndHide() 置的标记决定
                    if (!m_docked)
                    {
                        hide();
                    }
                });
    }
    if (isVisible() && m_slide != nullptr && m_slide->state() == QAbstractAnimation::Stopped &&
        pos() == m_dockedPos)
    {
        // 已经停靠到位：只抬到最前，不要先挪到屏幕外再滑回来（视觉上会闪一下）
        raise();
        return;
    }
    m_slide->stop();
    // 起点在到位位置左侧一屏宽处：视觉上就是「从左边滑出来」
    move(m_dockedPos - QPoint(width(), 0));
    show();
    raise();
    m_docked = true;
    m_slide->setStartValue(pos());
    m_slide->setEndValue(m_dockedPos);
    m_slide->start();
}

void LaunchPadSettingsDialog::slideBackAndHide()
{
    if (!isVisible())
    {
        return;
    }
    if (m_slide == nullptr)
    {
        hide();
        return;
    }
    m_slide->stop();
    m_docked = false;
    m_slide->setStartValue(pos());
    m_slide->setEndValue(m_dockedPos - QPoint(width(), 0));
    m_slide->start();
}

void LaunchPadSettingsDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape)
    {
        // 不直接 hide：交给调用方播收起动画
        emit closeRequested();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

void LaunchPadSettingsDialog::resetToDefaults()
{
    // 恢复默认 = 把默认设置整体写回所有控件（回填期间信号被 m_applying 吞掉），再统一发一次
    m_settings = launcher::LaunchPadSettings();
    applySettingsToWidgets();
    emit settingsEdited(m_settings);
}

void LaunchPadSettingsDialog::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    // 整份面板样式（底色 / 文字 / 卡片 / 选中描边）都来自皮肤：换肤后必须整体重建
    setStyleSheet(dialogStyleSheet(skin));
    if (m_backgroundSection != nullptr)
    {
        m_backgroundSection->setSkin(skin);
    }
    update();
}

void LaunchPadSettingsDialog::centerOverParent()
{
    // 没有 parent（用例或独立打开）时退回当前屏幕可用区，避免停在 (0, 0)
    QRect area;
    if (parentWidget() != nullptr)
    {
        area = parentWidget()->frameGeometry();
    }
    if (area.isEmpty())
    {
        const QScreen* current = screen();
        if (current == nullptr)
        {
            return;
        }
        area = current->availableGeometry();
    }
    move(area.center() - QPoint(width() / 2, height() / 2));
}

void LaunchPadSettingsDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_placed)
    {
        return;
    }
    m_placed = true;
    centerOverParent();
}

void LaunchPadSettingsDialog::mousePressEvent(QMouseEvent* event)
{
    // 无边框窗口没有系统标题栏可拖：按在面板空白处即拖动整窗，子控件自己消费的事件不受影响
    if (m_dragMover.press(this, event))
    {
        return;
    }
    QDialog::mousePressEvent(event);
}

void LaunchPadSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragMover.move(this, event))
    {
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void LaunchPadSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    m_dragMover.release(event);
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui