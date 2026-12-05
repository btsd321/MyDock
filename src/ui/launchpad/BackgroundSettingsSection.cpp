/**
 * @file   BackgroundSettingsSection.cpp
 * @brief  背景设置段的实现：四个来源页、模糊 / 不透明度 / 壁纸声音与颜色 / 图片选择。
 */
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QVBoxLayout>

#include "core/PathText.hpp"
#include "launcher/LaunchPadModel.hpp"
#include "render/SkinLoader.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/common/UiStyle.hpp"
#include "ui/launchpad/BackgroundSettingsSection.hpp"
#include "ui/launchpad/LaunchPadSettingsWidgets.hpp"
#include "win/system/DesktopWallpaper.hpp"

namespace my_dock::ui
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

BackgroundSettingsSection::BackgroundSettingsSection(QWidget* parent)
    : QWidget(parent), m_skin(render::SkinLoader::defaultSpec())
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    // 与对话框其余各段一致：段标题 / 来源选择器 / 详情栈 / 行卡片之间留 8px
    layout->setSpacing(8);

    QWidget* panel = this;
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
    addSettingRow(layout, tr("模糊强度"), m_blurSlider, m_blurValueLabel);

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
    addSettingRow(layout, tr("背景不透明度"), m_backgroundOpacitySlider, m_opacityValueLabel);

    // 壁纸声音：只有 Wallpaper Engine 的视频 / 场景壁纸自带音轨，其它来源整行置灰。
    // 默认关闭（与 Lively 的做法一致）：启动台一打开就出声是惊吓，不是功能。
    // 三个控件装进一个容器，才能共用 addSettingRow 的「标签 + 控件 + 尾部」布局。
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
    addSettingRow(layout, tr("壁纸声音"), audioControls);

    // 所有编辑类控件都走同一个出口 onControlEdited()
    connect(m_blurSlider, &QSlider::valueChanged, this,
            &BackgroundSettingsSection::onControlEdited);
    connect(m_backgroundOpacitySlider, &QSlider::valueChanged, this,
            &BackgroundSettingsSection::onControlEdited);
    connect(m_audioToggle, &QCheckBox::toggled, this, &BackgroundSettingsSection::onControlEdited);
    connect(m_audioVolumeSlider, &QSlider::valueChanged, this,
            &BackgroundSettingsSection::onControlEdited);
    connect(m_backgroundPathEdit, &QLineEdit::textChanged, this,
            &BackgroundSettingsSection::onControlEdited);
    // 来源切换由分段选择器统一发 currentChanged；程序回填时 m_applying 会吞掉。
    connect(m_backgroundSourceControl, &SegmentedControl::currentChanged, this,
            &BackgroundSettingsSection::onControlEdited);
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
    // 两个选文件 / 选颜色的按钮不在「即时写回」路径上
    connect(m_backgroundBrowseButton, &QPushButton::clicked, this,
            &BackgroundSettingsSection::chooseBackgroundImage);
    connect(m_backgroundColorButton, &QPushButton::clicked, this,
            &BackgroundSettingsSection::chooseBackgroundColor);

    updateDerivedUi();
}

void BackgroundSettingsSection::setSkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    m_backgroundSourceControl->setStyle(uiStyleFromSkin(skin));
    updateColorSwatch();
    update();
}

void BackgroundSettingsSection::setSettings(const launcher::LaunchPadSettings& settings)
{
    // 回填期间控件会发 valueChanged / toggled / textChanged：置标志让 onControlEdited() 直接返回
    m_applying = true;
    m_settings = settings;
    m_backgroundSourceControl->setCurrentIndex(static_cast<qint32>(settings.backgroundSource));
    m_backgroundColorEdit->setText(settings.backgroundColor);
    m_backgroundPathEdit->setText(core::toUserPath(settings.backgroundPath));
    m_backgroundPathEdit->setCursorPosition(0);
    m_blurSlider->setValue(settings.backgroundBlur);
    m_backgroundOpacitySlider->setValue(settings.backgroundOpacity);
    m_audioToggle->setChecked(settings.backgroundAudioEnabled);
    m_audioVolumeSlider->setValue(settings.backgroundAudioVolume);
    m_applying = false;
    updateDerivedUi();
}

launcher::LaunchPadSettings BackgroundSettingsSection::backgroundSettings() const
{
    launcher::LaunchPadSettings settings = m_settings;

    // 来源只由分段选择器决定；没有选中项（理论上不会）时退回系统壁纸
    const qint32 sourceIndex = m_backgroundSourceControl->currentIndex();
    settings.backgroundSource = sourceIndex < 0
                                    ? launcher::LaunchPadBackgroundSource::SystemWallpaper
                                    : static_cast<launcher::LaunchPadBackgroundSource>(sourceIndex);

    // 切到别的来源时保留图片路径，用户切回「图片」还能看到上次选的图；
    // 只有当前来源是图片时才把输入框里的新路径写回设置
    const QString editedPath = m_backgroundPathEdit->text().trimmed();
    if (settings.backgroundSource == launcher::LaunchPadBackgroundSource::CustomImage &&
        !editedPath.isEmpty())
    {
        settings.backgroundPath = editedPath;
    }
    const QString editedColor = launcher::normalizeBackgroundColor(m_backgroundColorEdit->text());
    if (!editedColor.isEmpty())
    {
        settings.backgroundColor = editedColor;
    }
    settings.backgroundBlur = m_blurSlider->value();
    settings.backgroundOpacity = m_backgroundOpacitySlider->value();
    settings.backgroundAudioEnabled = m_audioToggle->isChecked();
    settings.backgroundAudioVolume = m_audioVolumeSlider->value();
    return settings;
}

void BackgroundSettingsSection::refreshStatus()
{
    refreshBackgroundStatus();
}

void BackgroundSettingsSection::onControlEdited()
{
    if (m_applying)
    {
        return;
    }
    updateDerivedUi();
    // 把控件值收回本段的设置副本：颜色输入失效时按它恢复，来源切走后路径也还留着
    m_settings = backgroundSettings();
    emit edited();
}

void BackgroundSettingsSection::updateDerivedUi()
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

void BackgroundSettingsSection::buildBackgroundSourceSelector(QVBoxLayout* layout)
{
    QWidget* panel = layout->parentWidget();
    m_backgroundSourceControl = new SegmentedControl(panel);
    m_backgroundSourceControl->setObjectName(QStringLiteral("backgroundSourceControl"));
    m_backgroundSourceControl->setAccessibleName(tr("背景来源"));
    m_backgroundSourceControl->setItems({tr("系统壁纸"), tr("纯色"), tr("当前壁纸"), tr("图片")});
    m_backgroundSourceControl->setStyle(uiStyleFromSkin(m_skin));
    layout->addWidget(m_backgroundSourceControl);
}
void BackgroundSettingsSection::buildSystemBackgroundPage(QStackedWidget* stack)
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
void BackgroundSettingsSection::buildSolidBackgroundPage(QStackedWidget* stack)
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
void BackgroundSettingsSection::buildEngineBackgroundPage(QStackedWidget* stack)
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
void BackgroundSettingsSection::buildImageBackgroundPage(QStackedWidget* stack)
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
void BackgroundSettingsSection::updateColorSwatch()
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
void BackgroundSettingsSection::refreshBackgroundStatus()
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
void BackgroundSettingsSection::chooseBackgroundColor()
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
void BackgroundSettingsSection::chooseBackgroundImage()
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

}  // namespace my_dock::ui
