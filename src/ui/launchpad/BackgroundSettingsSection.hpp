/**
 * @file   BackgroundSettingsSection.hpp
 * @brief  启动台设置面板的「背景」段：来源选择、四个详情页、模糊 / 不透明度 / 声音行。
 *
 * @details
 * 从 `LaunchPadSettingsDialog` 里抽出来的协作者控件：对话框只负责把它放进布局，
 * 通过 `setSettings()` / `backgroundSettings()` 收设置，通过 `edited()` 信号知道用户改了东西。
 * 控件自己持有背景相关的全部状态（来源、颜色、图片路径、模糊、不透明度、声音）。
 *
 * @note 尺寸与控件工厂来自 `LaunchPadSettingsWidgets.hpp`；配色跟随 `setSkin()` 传入的皮肤。
 */
#pragma once

#include <QWidget>
#include <QtGlobal>

#include "launcher/LaunchPadModel.hpp"
#include "render/Skin.hpp"

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
class QStackedWidget;
class QVBoxLayout;

namespace my_dock::ui
{
class SegmentedControl;

/**
 * @brief 背景设置段：四个来源 + 各自详情页 + 模糊 / 不透明度 / 壁纸声音。
 */
class BackgroundSettingsSection final : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief 构造背景段并建好全部控件。
     * @param parent 父窗口。
     */
    explicit BackgroundSettingsSection(QWidget* parent = nullptr);

    /**
     * @brief 应用皮肤（只影响来源选择器与缩略图 / 色块的描边色）。
     * @param skin 当前皮肤。
     */
    void setSkin(const render::SkinSpec& skin);

    /**
     * @brief 把设置回填到控件。
     * @param settings 启动台设置；只读取背景相关字段。
     * @note 回填期间会屏蔽 `edited()`，避免程序改值被当成用户编辑。
     */
    void setSettings(const launcher::LaunchPadSettings& settings);

    /**
     * @brief 按当前控件值生成背景字段。
     * @return 只覆盖背景字段的设置副本（以 `setSettings()` 收到的为底）。
     */
    launcher::LaunchPadSettings backgroundSettings() const;

    /**
     * @brief 重新读取系统壁纸与图片缩略图。
     * @note 面板隔了很久才重新打开时系统壁纸可能已经换了，由对话框在弹出前调一次。
     */
    void refreshStatus();

signals:
    /// @brief 用户改了任一背景控件（含来源切换、颜色 / 图片选择）。
    void edited();

private:
    /// @brief 建来源选择器。
    void buildBackgroundSourceSelector(QVBoxLayout* layout);
    /// @brief 建「系统壁纸」详情页。
    void buildSystemBackgroundPage(QStackedWidget* stack);
    /// @brief 建「纯色」详情页。
    void buildSolidBackgroundPage(QStackedWidget* stack);
    /// @brief 建「当前壁纸」详情页。
    void buildEngineBackgroundPage(QStackedWidget* stack);
    /// @brief 建「图片」详情页。
    void buildImageBackgroundPage(QStackedWidget* stack);

    /// @brief 按来源切换详情页、刷新读数与可用性。
    void updateDerivedUi();
    /// @brief 刷新纯色色块。
    void updateColorSwatch();
    /// @brief 刷新系统壁纸 / 图片缩略图与文件名。
    void refreshBackgroundStatus();
    /// @brief 弹出颜色选择框。
    void chooseBackgroundColor();
    /// @brief 弹出图片选择框。
    void chooseBackgroundImage();
    /// @brief 任一控件变化后的统一出口：刷新派生状态并发 edited()。
    void onControlEdited();

    SegmentedControl* m_backgroundSourceControl{nullptr};  ///< 四个背景来源的分段选择器
    QStackedWidget* m_backgroundStack{nullptr};            ///< 来源专属设置页
    QLabel* m_backgroundSystemThumb{nullptr};              ///< 系统壁纸缩略图
    QLabel* m_backgroundSystemDetail{nullptr};             ///< 系统壁纸文件名 / 未检测到提示
    QLabel* m_backgroundColorSwatch{nullptr};              ///< 纯色色块
    QLineEdit* m_backgroundColorEdit{nullptr};             ///< 纯色十六进制输入
    QPushButton* m_backgroundColorButton{nullptr};         ///< 「选择…」颜色
    QLabel* m_backgroundImageThumb{nullptr};               ///< 指定图片缩略图
    QLineEdit* m_backgroundPathEdit{nullptr};              ///< 只读的图片路径
    QPushButton* m_backgroundBrowseButton{nullptr};        ///< 「浏览…」
    QSlider* m_blurSlider{nullptr};                        ///< 壁纸模糊强度 0..100
    QLabel* m_blurValueLabel{nullptr};                     ///< 模糊强度的百分比读数
    QSlider* m_backgroundOpacitySlider{nullptr};           ///< 背景不透明度 0..100
    QLabel* m_opacityValueLabel{nullptr};                  ///< 不透明度的百分比读数
    QCheckBox* m_audioToggle{nullptr};                     ///< 是否播放壁纸声音
    QSlider* m_audioVolumeSlider{nullptr};                 ///< 壁纸声音音量 0..100
    QLabel* m_audioValueLabel{nullptr};                    ///< 壁纸声音音量的百分比读数

    launcher::LaunchPadSettings m_settings;  ///< 背景字段的当前值（含来源 / 颜色 / 路径）
    render::SkinSpec m_skin;                 ///< 当前皮肤
    qint32 m_statusSource{-1};               ///< 上次刷新缩略图时的来源（避免拖滑杆反复解码）
    bool m_applying{false};                  ///< 程序回填中：吞掉 edited()
};
}  // namespace my_dock::ui
