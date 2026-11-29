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
#include <QDir>
#include <QEasingCurve>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMetaType>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QShowEvent>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

#include "render/Skin.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/launchpad/LaunchPadSettingsDialog.hpp"

namespace my_dock::ui
{
namespace
{
/// 对话框宽度（逻辑像素）：最宽的一行是「图片 + 路径 + 浏览…」，420 刚好放得下。
constexpr qint32 kDialogWidth = 420;
/// 停靠成「左侧整列」时的最小宽度：内容更宽时按内容宽
constexpr qint32 kPanelMinWidth = 360;
/// 面板左右内边距（与布局里的 setContentsMargins 一致）。
constexpr qint32 kPanelMargin = 18;
/// 行卡片的内边距：与 DockSettingsDialog 的 #row 卡片保持一致。
constexpr qint32 kRowHMargin = 12;
constexpr qint32 kRowVMargin = 8;
/// 段标题上方的额外间距：把三段在视觉上分开，不必加分隔线。
constexpr qint32 kSectionSpacing = 6;
/// 数字框固定宽度：各行右边缘对齐，不随内容长短漂移。
constexpr qint32 kControlWidth = 108;
/// 滑杆固定宽度：0..100 的行程太窄不好拖，也太宽会把标签挤掉。
constexpr qint32 kSliderWidth = 150;
/// 模糊百分比读数的宽度：三位数 + `%` 固定住，拖动时标签不会左右跳动。
constexpr qint32 kPercentLabelWidth = 40;
/// 「浏览…」按钮宽度与顶部 ✕ 的边长。
constexpr qint32 kBrowseButtonWidth = 64;
constexpr qint32 kCloseButtonSide = 22;
/// 图标边长 / 槽位倍率 / 模糊强度 / 放置区域的范围一律取数据层共享常量
/// （LaunchPadModel.hpp 的 kMin* / kMax*），面板放行的区间与落盘钳制口径保持一致。
constexpr qint32 kIconSizeStep = 4;
/// 槽位倍率（相对图标大小的百分比）的步长。
constexpr qint32 kCellSizeStep = 5;
/// 放置区域百分比的步长：直接复用数据层常量，避免「面板放行 10、落盘钳回 20」。
constexpr qint32 kAreaStep = 5;

/**
 * @brief 建一个统一样式的按钮。
 * @param parent 父窗口。
 * @param text 按钮文字。
 * @param objectName 供 QSS 与用例定位的对象名。
 * @return 按钮指针。
 * @note 统一关掉 autoDefault：QDialog 里焦点在别的按钮上按回车会误触，只有「关闭」重开。
 */
QPushButton* makeButton(QWidget* parent, const QString& text, const QString& objectName)
{
    auto* button = new QPushButton(text, parent);
    button->setObjectName(objectName);
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    return button;
}

/**
 * @brief 由皮肤生成面板样式表。
 * @param skin 当前皮肤。
 * @return `panelStyleSheet()` 补上三档缺项后的样式表。
 * @note 补的三档都是 `panelStyleSheet()` 没覆盖、而本对话框用到的：
 *       - `QRadioButton` 的文字色与指示圈：默认调色板是深字，落在深色面板上不可读；
 *       - 段标题只要字号与字重，颜色沿用 `QFrame#panel QLabel` 的统一文字色；
 *       - 百分比读数（模糊强度的 `percentValue` 与不透明度的 `opacityValueLabel`）
 *         右对齐同一套字号与颜色，避免拖动时数字左右跳、两行视觉不一致。
 */
QString dialogStyleSheet(const render::SkinSpec& skin)
{
    const QString text = render::cssColor(menuTextColor(skin));
    const QString extra =
        QStringLiteral(
            "QFrame#panel QRadioButton{color:%1;font-size:13px;spacing:8px;}"
            "QFrame#panel QRadioButton::indicator{"
            "width:14px;height:14px;border-radius:8px;border:1px solid %1;background:transparent;}"
            "QFrame#panel QRadioButton::indicator:checked{background:%1;}"
            "QFrame#panel QLabel#sectionTitle{font-size:12px;font-weight:600;}"
            "QFrame#panel QLabel#percentValue, QFrame#panel QLabel#opacityValueLabel{"
            "color:%1;font-size:12px;}")
            .arg(text);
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
    addRow(layout, tr("放置区域"), m_areaSpin);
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
    addRow(layout, tr("图标大小"), m_iconSizeSpin);

    m_cellSizeSpin = new QSpinBox(panel);
    m_cellSizeSpin->setObjectName(QStringLiteral("cellSizeSpin"));
    m_cellSizeSpin->setRange(launcher::kMinCellSizePercent, launcher::kMaxCellSizePercent);
    m_cellSizeSpin->setSingleStep(kCellSizeStep);
    m_cellSizeSpin->setSuffix(QStringLiteral(" %"));
    m_cellSizeSpin->setValue(m_settings.cellSizePercent);
    m_cellSizeSpin->setKeyboardTracking(false);
    m_cellSizeSpin->setFixedWidth(kControlWidth);
    addRow(layout, tr("槽位倍率"), m_cellSizeSpin);

    m_showNamesCheck = new QCheckBox(tr("显示名称"), panel);
    m_showNamesCheck->setObjectName(QStringLiteral("showNamesCheck"));
    m_showNamesCheck->setChecked(m_settings.showNames);
    addRow(layout, tr("名称"), m_showNamesCheck);
}

void LaunchPadSettingsDialog::buildBackgroundSection(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    addSectionTitle(layout, tr("背景"));

    // 壁纸来源：两个互斥单选。同一 parent（host）下自动互斥，不额外建 QButtonGroup
    m_backgroundFollowRadio = new QRadioButton(tr("跟随系统壁纸"), panel);
    m_backgroundFollowRadio->setObjectName(QStringLiteral("backgroundFollowRadio"));
    m_backgroundCustomRadio = new QRadioButton(tr("指定图片"), panel);
    m_backgroundCustomRadio->setObjectName(QStringLiteral("backgroundCustomRadio"));
    const bool custom = !m_settings.backgroundPath.isEmpty();
    m_backgroundCustomRadio->setChecked(custom);
    m_backgroundFollowRadio->setChecked(!custom);
    auto* radioHost = new QWidget(panel);
    auto* radioLayout = new QHBoxLayout(radioHost);
    radioLayout->setContentsMargins(0, 0, 0, 0);
    radioLayout->setSpacing(14);
    radioLayout->addWidget(m_backgroundFollowRadio);
    radioLayout->addWidget(m_backgroundCustomRadio);
    radioLayout->addStretch(1);
    addRow(layout, QString(), radioHost);

    // 图片路径行单独排版：路径输入框要吃掉剩余宽度，用 addRow 的固定宽度位置放不下
    auto* pathRow = new QFrame(panel);
    pathRow->setObjectName(QStringLiteral("row"));
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    pathLayout->setSpacing(8);
    m_backgroundPathEdit = new QLineEdit(pathRow);
    m_backgroundPathEdit->setObjectName(QStringLiteral("backgroundPathEdit"));
    m_backgroundPathEdit->setReadOnly(true);
    m_backgroundPathEdit->setPlaceholderText(tr("未选择图片"));
    m_backgroundPathEdit->setText(QDir::toNativeSeparators(m_settings.backgroundPath));
    // setText 会把光标移到末尾：长路径要把它拨回起点，否则右侧截断看不到盘符
    m_backgroundPathEdit->setCursorPosition(0);
    m_backgroundBrowseButton =
        makeButton(pathRow, tr("浏览…"), QStringLiteral("backgroundBrowseButton"));
    m_backgroundBrowseButton->setFixedWidth(kBrowseButtonWidth);
    pathLayout->addWidget(new QLabel(tr("图片"), pathRow), 0);
    pathLayout->addWidget(m_backgroundPathEdit, 1);
    pathLayout->addWidget(m_backgroundBrowseButton, 0);
    layout->addWidget(pathRow);

    m_blurSlider = new QSlider(Qt::Horizontal, panel);
    m_blurSlider->setObjectName(QStringLiteral("blurSlider"));
    m_blurSlider->setRange(launcher::kMinBackgroundBlur, launcher::kMaxBackgroundBlur);
    m_blurSlider->setValue(m_settings.backgroundBlur);
    m_blurSlider->setFixedWidth(kSliderWidth);
    m_blurValueLabel = new QLabel(panel);
    m_blurValueLabel->setObjectName(QStringLiteral("percentValue"));
    m_blurValueLabel->setFixedWidth(kPercentLabelWidth);
    m_blurValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    addRow(layout, tr("模糊强度"), m_blurSlider, m_blurValueLabel);

    // 背景不透明度：窗口是透明的，0 时只剩桌面、100 时与历史行为一致。
    // 读数标签用与模糊强度相同的 percentValue 样式，两行的视觉重量保持一致
    m_backgroundOpacitySlider = new QSlider(Qt::Horizontal, panel);
    m_backgroundOpacitySlider->setObjectName(QStringLiteral("backgroundOpacitySlider"));
    m_backgroundOpacitySlider->setRange(launcher::kMinBackgroundOpacity,
                                        launcher::kMaxBackgroundOpacity);
    m_backgroundOpacitySlider->setValue(m_settings.backgroundOpacity);
    m_backgroundOpacitySlider->setFixedWidth(kSliderWidth);
    m_opacityValueLabel = new QLabel(panel);
    m_opacityValueLabel->setObjectName(QStringLiteral("opacityValueLabel"));
    m_opacityValueLabel->setFixedWidth(kPercentLabelWidth);
    m_opacityValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    addRow(layout, tr("背景不透明度"), m_backgroundOpacitySlider, m_opacityValueLabel);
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

void LaunchPadSettingsDialog::addSectionTitle(QVBoxLayout* layout, const QString& text)
{
    auto* title = new QLabel(text, layout->parentWidget());
    title->setObjectName(QStringLiteral("sectionTitle"));
    layout->addSpacing(kSectionSpacing);
    layout->addWidget(title);
}

QFrame* LaunchPadSettingsDialog::addRow(QVBoxLayout* layout, const QString& label, QWidget* control,
                                        QWidget* trailing)
{
    QWidget* panel = layout->parentWidget();
    auto* row = new QFrame(panel);
    row->setObjectName(QStringLiteral("row"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    rowLayout->setSpacing(8);
    if (label.isEmpty())
    {
        rowLayout->addStretch(1);
    }
    else
    {
        rowLayout->addWidget(new QLabel(label, row), 1);
    }
    if (trailing != nullptr)
    {
        rowLayout->addWidget(trailing, 0);
    }
    rowLayout->addWidget(control, 0);
    layout->addWidget(row);
    return row;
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
    connect(m_blurSlider, &QSlider::valueChanged, this, &LaunchPadSettingsDialog::onControlEdited);
    connect(m_backgroundOpacitySlider, &QSlider::valueChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    connect(m_backgroundPathEdit, &QLineEdit::textChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    // 单选只在「被选中」时处理：切换来源时两个按钮各发一次 toggled，
    // 只认 checked == true 的那次，否则用户点一下会发两遍设置
    connect(m_backgroundFollowRadio, &QRadioButton::toggled, this,
            [this](bool checked)
            {
                if (checked)
                {
                    onControlEdited();
                }
            });
    connect(m_backgroundCustomRadio, &QRadioButton::toggled, this,
            [this](bool checked)
            {
                if (!checked)
                {
                    return;
                }
                // 只切单选不选文件时不要把 backgroundPath 写成空串：数据层把空路径定义为
                // 「跟随系统壁纸」，写进去等于把用户的选择悄悄吞掉。这里保留原值，
                // 等用户点「浏览…」选中文件后再更新（onControlEdited 里做的就是这个判断）
                onControlEdited();
            });

    // 下面三个不在「即时写回设置」的路径上：一个是选文件，两个是关闭 / 复位
    connect(m_backgroundBrowseButton, &QPushButton::clicked, this,
            &LaunchPadSettingsDialog::chooseBackgroundImage);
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
    const bool custom = !m_settings.backgroundPath.isEmpty();
    m_backgroundCustomRadio->setChecked(custom);
    m_backgroundFollowRadio->setChecked(!custom);
    m_backgroundPathEdit->setText(QDir::toNativeSeparators(m_settings.backgroundPath));
    m_backgroundPathEdit->setCursorPosition(0);
    m_blurSlider->setValue(m_settings.backgroundBlur);
    m_backgroundOpacitySlider->setValue(m_settings.backgroundOpacity);
    m_applying = false;
    updateDerivedUi();
}

void LaunchPadSettingsDialog::syncFromWidgets()
{
    m_settings.areaPercent = m_areaSpin->value();
    m_settings.iconSize = m_iconSizeSpin->value();
    m_settings.cellSizePercent = m_cellSizeSpin->value();
    m_settings.showNames = m_showNamesCheck->isChecked();
    // 「跟随系统壁纸」＝ 该字段为空（落盘层只认这个语义），所以切到跟随时就地清空
    const QString editedPath = m_backgroundPathEdit->text().trimmed();
    if (!m_backgroundCustomRadio->isChecked())
    {
        // 跟随系统壁纸：空路径就是这个含义
        m_settings.backgroundPath = QString();
    }
    else if (!editedPath.isEmpty())
    {
        m_settings.backgroundPath = editedPath;
    }
    // 选了「指定图片」但还没挑文件：保留 m_settings.backgroundPath 原值（不写空串）
    m_settings.backgroundBlur = m_blurSlider->value();
    m_settings.backgroundOpacity = m_backgroundOpacitySlider->value();
}

void LaunchPadSettingsDialog::updateDerivedUi()
{
    // 「跟随系统壁纸」时路径与浏览都不可用，但模糊强度仍然作用于系统壁纸，故不禁用滑杆
    const bool custom = m_backgroundCustomRadio->isChecked();
    m_backgroundPathEdit->setEnabled(custom);
    m_backgroundBrowseButton->setEnabled(custom);
    m_blurValueLabel->setText(tr("%1%").arg(m_blurSlider->value()));
    m_opacityValueLabel->setText(tr("%1%").arg(m_backgroundOpacitySlider->value()));
}

void LaunchPadSettingsDialog::onControlEdited()
{
    if (m_applying)
    {
        return;
    }
    syncFromWidgets();
    updateDerivedUi();
    emit settingsEdited(m_settings);
}

void LaunchPadSettingsDialog::slideOutFromLeft(const QRect& launcherRect)
{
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

void LaunchPadSettingsDialog::chooseBackgroundImage()
{
    const QString path =
        QFileDialog::getOpenFileName(this, tr("选择背景图片"), m_backgroundPathEdit->text(),
                                     tr("图片 (*.png *.jpg *.jpeg *.bmp *.webp)"));
    if (path.isEmpty())
    {
        return;
    }
    // 先写回输入框、再确保单选停在「指定图片」：textChanged 是唯一的同步入口，
    // 这样两条路径（先点单选再浏览 / 直接浏览）都只产生一次有效写回
    m_backgroundPathEdit->setText(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()));
    m_backgroundCustomRadio->setChecked(true);
}

void LaunchPadSettingsDialog::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    // 整份面板样式（底色 / 文字 / 单选圈）都来自皮肤：换肤后必须整体重建
    setStyleSheet(dialogStyleSheet(skin));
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
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void LaunchPadSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void LaunchPadSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}
}  // namespace my_dock::ui
