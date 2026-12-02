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
#include "ui/launchpad/LaunchPadSettingsDialog.hpp"
#include "win/system/DesktopWallpaper.hpp"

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
/// 背景来源选择器的高度由 SegmentedControl 自己决定。
/// 来源详情卡的最小高度：四个页面切换时面板高度不跳。
constexpr qint32 kBackgroundCardHeight = 64;
/// 缩略图 / 色块的边长。
constexpr qint32 kThumbSide = 44;
/// 纯色十六进制输入框与「选择…」按钮的宽度。
constexpr qint32 kColorEditWidth = 92;
constexpr qint32 kColorButtonWidth = 64;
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
 * @brief 生成圆角缩略图（只按目标尺寸解码，不整图解码）。
 * @param path 图片路径；空路径返回空位图。
 * @param side 逻辑边长。
 * @param devicePixelRatio 目标像素比。
 * @return 已裁成正方形、带圆角与像素比的位图；读取 / 解码失败返回空位图。
 */
QPixmap roundedThumbnail(const QString& path, qint32 side, qreal devicePixelRatio)
{
    if (path.isEmpty())
    {
        return {};
    }
    const qreal dpr = devicePixelRatio > 0.0 ? devicePixelRatio : 1.0;
    const qint32 pixelSide = qMax<qint32>(1, qRound(static_cast<qreal>(side) * dpr));
    const QSize targetPx(pixelSide, pixelSide);

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sourceSize = reader.size();
    if (sourceSize.isValid() && !sourceSize.isEmpty())
    {
        // 按「铺满目标方框」的尺寸解码，再由下面的裁剪取中心，避免整张 4K 壁纸进内存
        reader.setScaledSize(sourceSize.scaled(targetPx, Qt::KeepAspectRatioByExpanding));
    }
    QImage image = reader.read();
    if (image.isNull())
    {
        return {};
    }
    image = image.scaled(targetPx, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    if (image.width() < targetPx.width() || image.height() < targetPx.height())
    {
        return {};
    }
    const QPoint offset((image.width() - targetPx.width()) / 2,
                        (image.height() - targetPx.height()) / 2);
    image = image.copy(QRect(offset, targetPx));

    QPixmap rounded(targetPx);
    rounded.fill(Qt::transparent);
    QPainter painter(&rounded);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath clip;
    const qreal radius = 8.0 * dpr;
    clip.addRoundedRect(
        QRectF(0.0, 0.0, static_cast<qreal>(pixelSide), static_cast<qreal>(pixelSide)), radius,
        radius);
    painter.setClipPath(clip);
    painter.drawImage(0, 0, image);
    painter.end();
    rounded.setDevicePixelRatio(dpr);
    return rounded;
}

/**
 * @brief 建一个固定边长、居中显示的缩略图标签。
 * @param parent 父窗口。
 * @param objectName 供 QSS 与用例定位的对象名。
 * @return 标签指针。
 */
QLabel* makeThumbLabel(QWidget* parent, const QString& objectName)
{
    auto* label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setFixedSize(kThumbSide, kThumbSide);
    label->setAlignment(Qt::AlignCenter);
    return label;
}

/**
 * @brief 把缩略图写进标签；路径不可用时显示占位文字。
 * @param label 目标标签。
 * @param path 图片路径。
 * @param fallback 读取失败时的占位文字。
 * @param devicePixelRatio 目标像素比。
 */
void applyThumbnail(QLabel* label, const QString& path, const QString& fallback,
                    qreal devicePixelRatio)
{
    const QPixmap thumbnail = roundedThumbnail(path, kThumbSide, devicePixelRatio);
    if (thumbnail.isNull())
    {
        label->setPixmap(QPixmap());
        label->setText(fallback);
        return;
    }
    label->setText(QString());
    label->setPixmap(thumbnail);
}

/**
 * @brief 由颜色生成色块的内联样式。
 * @param color 色块颜色。
 * @param border 边框颜色。
 * @return 可直接交给 `setStyleSheet()` 的样式。
 */
QString swatchStyle(const QColor& color, const QColor& border)
{
    return QStringLiteral("background-color:%1;border:1px solid %2;border-radius:8px;")
        .arg(color.name(QColor::HexRgb), border.name(QColor::HexRgb));
}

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
    buildBackgroundSourceSelector(layout);

    // 来源详情：四页固定在同一个栈里，切换来源只换页，面板高度不跳
    m_backgroundStack = new QStackedWidget(panel);
    m_backgroundStack->setObjectName(QStringLiteral("backgroundSourceStack"));
    buildSystemBackgroundPage(m_backgroundStack);
    buildSolidBackgroundPage(m_backgroundStack);
    buildEngineBackgroundPage(m_backgroundStack);
    buildImageBackgroundPage(m_backgroundStack);
    layout->addWidget(m_backgroundStack);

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

    // 壁纸声音：只有 Wallpaper Engine 的视频 / 场景壁纸自带音轨，其它来源整行置灰。
    // 默认关闭（与 Lively 的做法一致）：启动台一打开就出声是惊吓，不是功能。
    // 三个控件装进一个容器，才能共用 addRow 的「标签 + 控件 + 尾部」布局。
    auto* audioControls = new QWidget(panel);
    auto* audioLayout = new QHBoxLayout(audioControls);
    audioLayout->setContentsMargins(0, 0, 0, 0);
    audioLayout->setSpacing(8);
    m_audioToggle = new QCheckBox(tr("播放壁纸声音"), audioControls);
    m_audioToggle->setObjectName(QStringLiteral("backgroundAudioToggle"));
    m_audioToggle->setChecked(m_settings.backgroundAudioEnabled);
    audioLayout->addWidget(m_audioToggle, 0);
    m_audioVolumeSlider = new QSlider(Qt::Horizontal, audioControls);
    m_audioVolumeSlider->setObjectName(QStringLiteral("backgroundAudioVolumeSlider"));
    m_audioVolumeSlider->setRange(launcher::kMinBackgroundAudioVolume,
                                  launcher::kMaxBackgroundAudioVolume);
    m_audioVolumeSlider->setValue(m_settings.backgroundAudioVolume);
    m_audioVolumeSlider->setFixedWidth(kSliderWidth);
    audioLayout->addWidget(m_audioVolumeSlider, 0);
    m_audioValueLabel = new QLabel(audioControls);
    m_audioValueLabel->setObjectName(QStringLiteral("audioValueLabel"));
    m_audioValueLabel->setFixedWidth(kPercentLabelWidth);
    m_audioValueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    audioLayout->addWidget(m_audioValueLabel, 0);
    addRow(layout, tr("壁纸声音"), audioControls);
}

void LaunchPadSettingsDialog::buildBackgroundSourceSelector(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    m_backgroundSourceControl = new SegmentedControl(panel);
    m_backgroundSourceControl->setObjectName(QStringLiteral("backgroundSourceControl"));
    m_backgroundSourceControl->setAccessibleName(tr("背景来源"));
    m_backgroundSourceControl->setItems({tr("系统壁纸"), tr("纯色"), tr("当前壁纸"), tr("图片")});
    m_backgroundSourceControl->setStyle(uiStyleFromSkin(m_skin));
    layout->addWidget(m_backgroundSourceControl);
}

void LaunchPadSettingsDialog::buildSystemBackgroundPage(QStackedWidget* stack)
{
    auto* page = new QFrame(stack);
    page->setObjectName(QStringLiteral("backgroundSystemPage"));
    page->setMinimumHeight(kBackgroundCardHeight);
    auto* row = new QHBoxLayout(page);
    row->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    row->setSpacing(10);

    m_backgroundSystemThumb = makeThumbLabel(page, QStringLiteral("backgroundSystemThumb"));
    auto* text = new QVBoxLayout();
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(2);
    auto* title = new QLabel(tr("Windows 桌面壁纸"), page);
    title->setObjectName(QStringLiteral("backgroundCardTitle"));
    m_backgroundSystemDetail = new QLabel(page);
    m_backgroundSystemDetail->setObjectName(QStringLiteral("backgroundCardDetail"));
    m_backgroundSystemDetail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text->addWidget(title);
    text->addWidget(m_backgroundSystemDetail);
    text->addStretch(1);

    row->addWidget(m_backgroundSystemThumb, 0, Qt::AlignVCenter);
    row->addLayout(text, 1);
    stack->addWidget(page);
}

void LaunchPadSettingsDialog::buildSolidBackgroundPage(QStackedWidget* stack)
{
    auto* page = new QFrame(stack);
    page->setObjectName(QStringLiteral("backgroundSolidPage"));
    page->setMinimumHeight(kBackgroundCardHeight);
    auto* row = new QHBoxLayout(page);
    row->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    row->setSpacing(10);

    m_backgroundColorSwatch = new QLabel(page);
    m_backgroundColorSwatch->setObjectName(QStringLiteral("backgroundColorSwatch"));
    m_backgroundColorSwatch->setFixedSize(kThumbSide, kThumbSide);

    auto* text = new QVBoxLayout();
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(2);
    auto* title = new QLabel(tr("纯色"), page);
    title->setObjectName(QStringLiteral("backgroundCardTitle"));
    auto* detail = new QLabel(tr("十六进制颜色，例如 #12141a"), page);
    detail->setObjectName(QStringLiteral("backgroundCardDetail"));
    text->addWidget(title);
    text->addWidget(detail);
    text->addStretch(1);

    m_backgroundColorEdit = new QLineEdit(page);
    m_backgroundColorEdit->setObjectName(QStringLiteral("backgroundColorEdit"));
    m_backgroundColorEdit->setFixedWidth(kColorEditWidth);
    m_backgroundColorEdit->setMaxLength(7);
    m_backgroundColorEdit->setPlaceholderText(QStringLiteral("#12141a"));
    m_backgroundColorButton =
        makeButton(page, tr("选择…"), QStringLiteral("backgroundColorButton"));
    m_backgroundColorButton->setFixedWidth(kColorButtonWidth);

    row->addWidget(m_backgroundColorSwatch, 0, Qt::AlignVCenter);
    row->addLayout(text, 1);
    row->addWidget(m_backgroundColorEdit, 0, Qt::AlignVCenter);
    row->addWidget(m_backgroundColorButton, 0, Qt::AlignVCenter);
    stack->addWidget(page);
}

void LaunchPadSettingsDialog::buildEngineBackgroundPage(QStackedWidget* stack)
{
    auto* page = new QFrame(stack);
    page->setObjectName(QStringLiteral("backgroundEnginePage"));
    page->setMinimumHeight(kBackgroundCardHeight);
    auto* row = new QHBoxLayout(page);
    row->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    row->setSpacing(10);

    auto* badge = new QLabel(QStringLiteral("WE"), page);
    badge->setObjectName(QStringLiteral("backgroundEngineBadge"));
    badge->setFixedSize(kThumbSide, kThumbSide);
    badge->setAlignment(Qt::AlignCenter);

    auto* text = new QVBoxLayout();
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(2);
    auto* title = new QLabel(tr("Wallpaper Engine 当前壁纸"), page);
    title->setObjectName(QStringLiteral("backgroundCardTitle"));
    auto* detail = new QLabel(page);
    detail->setObjectName(QStringLiteral("backgroundCardDetail"));
    detail->setWordWrap(true);
    detail->setText(
        tr("跟随启动台所在显示器的当前壁纸；视频、场景、图片可用，"
           "未运行或类型不支持时回退系统壁纸"));
    text->addWidget(title);
    text->addWidget(detail);
    text->addStretch(1);

    row->addWidget(badge, 0, Qt::AlignVCenter);
    row->addLayout(text, 1);
    stack->addWidget(page);
}

void LaunchPadSettingsDialog::buildImageBackgroundPage(QStackedWidget* stack)
{
    auto* page = new QFrame(stack);
    page->setObjectName(QStringLiteral("backgroundImagePage"));
    page->setMinimumHeight(kBackgroundCardHeight);
    auto* row = new QHBoxLayout(page);
    row->setContentsMargins(kRowHMargin, kRowVMargin, kRowHMargin, kRowVMargin);
    row->setSpacing(10);

    m_backgroundImageThumb = makeThumbLabel(page, QStringLiteral("backgroundImageThumb"));

    auto* text = new QVBoxLayout();
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(3);
    auto* title = new QLabel(tr("图片"), page);
    title->setObjectName(QStringLiteral("backgroundCardTitle"));
    auto* pathRow = new QHBoxLayout();
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(8);
    m_backgroundPathEdit = new QLineEdit(page);
    m_backgroundPathEdit->setObjectName(QStringLiteral("backgroundPathEdit"));
    m_backgroundPathEdit->setReadOnly(true);
    m_backgroundPathEdit->setPlaceholderText(tr("未选择图片"));
    m_backgroundPathEdit->setText(core::toUserPath(m_settings.backgroundPath));
    // setText 会把光标移到末尾：长路径要把它拨回起点，否则右侧截断看不到盘符
    m_backgroundPathEdit->setCursorPosition(0);
    m_backgroundBrowseButton =
        makeButton(page, tr("浏览…"), QStringLiteral("backgroundBrowseButton"));
    m_backgroundBrowseButton->setFixedWidth(kBrowseButtonWidth);
    pathRow->addWidget(m_backgroundPathEdit, 1);
    pathRow->addWidget(m_backgroundBrowseButton, 0);

    text->addWidget(title);
    text->addLayout(pathRow);
    text->addStretch(1);

    row->addWidget(m_backgroundImageThumb, 0, Qt::AlignVCenter);
    row->addLayout(text, 1);
    stack->addWidget(page);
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
    connect(m_audioToggle, &QCheckBox::toggled, this, &LaunchPadSettingsDialog::onControlEdited);
    connect(m_audioVolumeSlider, &QSlider::valueChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    connect(m_backgroundPathEdit, &QLineEdit::textChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    // 来源切换由分段选择器统一发 currentChanged；程序回填时 m_applying 会吞掉。
    connect(m_backgroundSourceControl, &SegmentedControl::currentChanged, this,
            &LaunchPadSettingsDialog::onControlEdited);
    // 颜色输入：只在输入已经构成合法 #rrggbb 时写回；半截输入不打断用户，
    // 失焦时若仍不合法再恢复上一个合法值
    connect(m_backgroundColorEdit, &QLineEdit::textEdited, this,
            [this](const QString& text)
            {
                if (!launcher::normalizeBackgroundColor(text).isEmpty())
                {
                    onControlEdited();
                }
            });
    connect(m_backgroundColorEdit, &QLineEdit::editingFinished, this,
            [this]()
            {
                if (launcher::normalizeBackgroundColor(m_backgroundColorEdit->text()).isEmpty())
                {
                    QSignalBlocker blocker(m_backgroundColorEdit);
                    m_backgroundColorEdit->setText(m_settings.backgroundColor);
                }
            });

    // 下面四个不在「即时写回设置」的路径上：两个是选文件 / 选颜色，两个是关闭 / 复位
    connect(m_backgroundBrowseButton, &QPushButton::clicked, this,
            &LaunchPadSettingsDialog::chooseBackgroundImage);
    connect(m_backgroundColorButton, &QPushButton::clicked, this,
            &LaunchPadSettingsDialog::chooseBackgroundColor);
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
    m_backgroundSourceControl->setCurrentIndex(static_cast<qint32>(m_settings.backgroundSource));
    m_backgroundColorEdit->setText(m_settings.backgroundColor);
    m_backgroundPathEdit->setText(core::toUserPath(m_settings.backgroundPath));
    m_backgroundPathEdit->setCursorPosition(0);
    m_blurSlider->setValue(m_settings.backgroundBlur);
    m_backgroundOpacitySlider->setValue(m_settings.backgroundOpacity);
    m_audioToggle->setChecked(m_settings.backgroundAudioEnabled);
    m_audioVolumeSlider->setValue(m_settings.backgroundAudioVolume);
    m_applying = false;
    updateDerivedUi();
}

void LaunchPadSettingsDialog::syncFromWidgets()
{
    m_settings.areaPercent = m_areaSpin->value();
    m_settings.iconSize = m_iconSizeSpin->value();
    m_settings.cellSizePercent = m_cellSizeSpin->value();
    m_settings.showNames = m_showNamesCheck->isChecked();

    // 来源只由分段选择器决定；没有选中项（理论上不会）时退回系统壁纸
    const qint32 sourceIndex = m_backgroundSourceControl->currentIndex();
    m_settings.backgroundSource =
        sourceIndex < 0 ? launcher::LaunchPadBackgroundSource::SystemWallpaper
                        : static_cast<launcher::LaunchPadBackgroundSource>(sourceIndex);

    // 切到别的来源时保留图片路径，用户切回「图片」还能看到上次选的图；
    // 只有当前来源是图片时才把输入框里的新路径写回设置
    const QString editedPath = m_backgroundPathEdit->text().trimmed();
    if (m_settings.backgroundSource == launcher::LaunchPadBackgroundSource::CustomImage &&
        !editedPath.isEmpty())
    {
        m_settings.backgroundPath = editedPath;
    }
    const QString editedColor = launcher::normalizeBackgroundColor(m_backgroundColorEdit->text());
    if (!editedColor.isEmpty())
    {
        m_settings.backgroundColor = editedColor;
    }
    m_settings.backgroundBlur = m_blurSlider->value();
    m_settings.backgroundOpacity = m_backgroundOpacitySlider->value();
    m_settings.backgroundAudioEnabled = m_audioToggle->isChecked();
    m_settings.backgroundAudioVolume = m_audioVolumeSlider->value();
}

void LaunchPadSettingsDialog::updateDerivedUi()
{
    const qint32 sourceIndex = m_backgroundSourceControl->currentIndex();
    const auto source = sourceIndex < 0
                            ? launcher::LaunchPadBackgroundSource::SystemWallpaper
                            : static_cast<launcher::LaunchPadBackgroundSource>(sourceIndex);

    qint32 pageIndex = 0;
    switch (source)
    {
        case launcher::LaunchPadBackgroundSource::SystemWallpaper:
            pageIndex = 0;
            break;
        case launcher::LaunchPadBackgroundSource::SolidColor:
            pageIndex = 1;
            break;
        case launcher::LaunchPadBackgroundSource::WallpaperEngine:
            pageIndex = 2;
            break;
        case launcher::LaunchPadBackgroundSource::CustomImage:
            pageIndex = 3;
            break;
    }
    m_backgroundStack->setCurrentIndex(pageIndex);

    const bool solid = source == launcher::LaunchPadBackgroundSource::SolidColor;
    const bool custom = source == launcher::LaunchPadBackgroundSource::CustomImage;
    // 纯色没有可模糊的内容：禁用滑杆但保留原值，切回图片 / 壁纸后原值还在
    m_blurSlider->setEnabled(!solid);
    m_blurValueLabel->setEnabled(!solid);
    m_blurSlider->setToolTip(solid ? tr("纯色背景不需要模糊") : QString());

    // 壁纸声音只对动态来源有意义：系统壁纸 / 纯色 / 静态图片都没有音轨
    const bool audioCapable = source == launcher::LaunchPadBackgroundSource::WallpaperEngine;
    m_audioToggle->setEnabled(audioCapable);
    m_audioVolumeSlider->setEnabled(audioCapable && m_audioToggle->isChecked());
    m_audioValueLabel->setEnabled(audioCapable && m_audioToggle->isChecked());
    m_audioVolumeSlider->setToolTip(audioCapable ? QString() : tr("只有视频 / 场景壁纸有声音"));
    m_audioValueLabel->setText(tr("%1%").arg(m_audioVolumeSlider->value()));
    m_backgroundPathEdit->setEnabled(custom);
    m_backgroundBrowseButton->setEnabled(custom);
    m_backgroundColorEdit->setEnabled(solid);
    m_backgroundColorButton->setEnabled(solid);
    m_blurValueLabel->setText(tr("%1%").arg(m_blurSlider->value()));
    m_opacityValueLabel->setText(tr("%1%").arg(m_backgroundOpacitySlider->value()));

    updateColorSwatch();
    // 缩略图与系统壁纸文件名只随来源变化刷新；拖滑杆不必反复解码缩略图
    if (static_cast<qint32>(source) != m_statusSource)
    {
        refreshBackgroundStatus();
    }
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

void LaunchPadSettingsDialog::updateColorSwatch()
{
    const QString normalized = launcher::normalizeBackgroundColor(m_backgroundColorEdit->text());
    QColor color(normalized.isEmpty() ? m_settings.backgroundColor : normalized);
    if (!color.isValid())
    {
        color = QColor(launcher::defaultBackgroundColor());
    }
    m_backgroundColorSwatch->setStyleSheet(swatchStyle(color, panelTextDimColor(m_skin)));
    m_backgroundColorSwatch->setToolTip(color.name(QColor::HexRgb));
}

void LaunchPadSettingsDialog::refreshBackgroundStatus()
{
    const qint32 sourceIndex = m_backgroundSourceControl->currentIndex();
    const auto source = sourceIndex < 0
                            ? launcher::LaunchPadBackgroundSource::SystemWallpaper
                            : static_cast<launcher::LaunchPadBackgroundSource>(sourceIndex);
    m_statusSource = static_cast<qint32>(source);

    if (source == launcher::LaunchPadBackgroundSource::SystemWallpaper)
    {
        const QString systemPath = win::systemWallpaperPath();
        const QString fileName = QFileInfo(systemPath).fileName();
        m_backgroundSystemDetail->setText(
            fileName.isEmpty() ? tr("未检测到系统壁纸（可能是纯色桌面）") : fileName);
        m_backgroundSystemDetail->setToolTip(systemPath);
        applyThumbnail(m_backgroundSystemThumb, systemPath, QStringLiteral("—"),
                       devicePixelRatioF());
    }
    if (source == launcher::LaunchPadBackgroundSource::CustomImage)
    {
        applyThumbnail(m_backgroundImageThumb, m_settings.backgroundPath, QStringLiteral("—"),
                       devicePixelRatioF());
    }
}

void LaunchPadSettingsDialog::chooseBackgroundColor()
{
    const QColor current = QColor(m_settings.backgroundColor);
    const QColor picked = QColorDialog::getColor(current, this, tr("选择背景颜色"));
    if (!picked.isValid())
    {
        return;
    }
    const QString normalized = launcher::normalizeBackgroundColor(picked.name(QColor::HexRgb));
    if (normalized.isEmpty())
    {
        return;
    }
    // setText 不会触发 textEdited（那是用户输入才发的），因此这里显式走一次统一出口
    m_backgroundColorEdit->setText(normalized);
    updateColorSwatch();
    onControlEdited();
}

void LaunchPadSettingsDialog::slideOutFromLeft(const QRect& launcherRect)
{
    // 面板可能在上次打开后隔了很久才复用：系统壁纸可能换了，重刷一次缩略图与文件名
    refreshBackgroundStatus();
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
    // 一次写回路径 + 切到「图片」来源：期间置 m_applying，避免 textChanged / idToggled
    // 各发一次设置；最后统一走 onControlEdited() 只发一次
    const bool wasApplying = m_applying;
    m_applying = true;
    m_backgroundPathEdit->setText(core::toUserPath(QFileInfo(path).absoluteFilePath()));
    m_backgroundSourceControl->setCurrentIndex(
        static_cast<qint32>(launcher::LaunchPadBackgroundSource::CustomImage));
    m_applying = wasApplying;
    // 先让 syncFromWidgets() 把新路径写进 m_settings，再刷新缩略图；顺序反过来会读到旧路径
    onControlEdited();
    refreshBackgroundStatus();
}

void LaunchPadSettingsDialog::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    // 整份面板样式（底色 / 文字 / 卡片 / 选中描边）都来自皮肤：换肤后必须整体重建
    setStyleSheet(dialogStyleSheet(skin));
    m_backgroundSourceControl->setStyle(uiStyleFromSkin(skin));
    updateColorSwatch();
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