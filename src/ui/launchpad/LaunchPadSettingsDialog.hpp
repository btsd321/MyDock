/**
 * @file   LaunchPadSettingsDialog.hpp
 * @brief  启动台设置面板：网格 / 图标 / 背景三组外观设置，改动即时生效。
 *
 * @details
 * 启动台设置面板的形态，按本项目能力收敛：
 * - 只有一页，纵向分成「网格 / 图标 / 背景」三段行卡片；
 * - 没有「确定 / 取消」：任一控件改动后立刻把整份设置经 `settingsEdited()` 交给调用方，
 *   由调用方决定怎么落盘、怎么重排网格（与 `DockSettingsDialog` 同一套交互约定）；
 * - 启动台是流式自动换行 + 滚动的单页布局，列数由放置区域宽度自动算，因此不提供行列数，
 *   只提供「放置区域」百分比；单页布局也没有翻页动画 / 页边距可调。
 *
 * @note
 * - 本类**不落盘**，也不引用 `LaunchPadItems` / `LaunchPadItemsStore`：设置持久化在调用方。
 * - 窗口没有系统标题栏（`Qt::FramelessWindowHint` + `Qt::WA_TranslucentBackground`），
 *   标题行与空白处可拖动；首次显示时相对 parent 居中。
 * - 模态（`setModal(true)`），调用方按 `exec()` 使用；落盘失败等提示由调用方负责。
 * - 每个可编辑控件都带 `objectName`（`areaSpin` / `iconSizeSpin` / `cellSizeSpin` /
 *   `showNamesCheck` / `backgroundFollowRadio` / `backgroundCustomRadio` /
 *   `backgroundPathEdit` / `backgroundBrowseButton` / `blurSlider` / `backgroundOpacitySlider` /
 *   `opacityValueLabel` / `resetButton` / `closeButton`），用例按名字定位。
 * - GUI 用例需要 `MYDOCK_GUI_TESTS=1`：对话框要真实创建窗口。
 */

#pragma once

#include <QDialog>
#include <QMetaType>
#include <QPoint>
#include <QString>

#include "launcher/LaunchPadModel.hpp"
#include "render/Skin.hpp"

class QCheckBox;
class QFrame;
class QKeyEvent;
class QLabel;
class QPropertyAnimation;
class QLineEdit;
class QMouseEvent;
class QPushButton;
class QRadioButton;
class QShowEvent;
class QSlider;
class QSpinBox;
class QVBoxLayout;

namespace my_dock::render
{
struct SkinSpec;
}  // namespace my_dock::render

// 信号参数是普通聚合值类型：声明成元类型后 QSignalSpy 与队列连接才能把它放进 QVariant。
// 与 LaunchPadItem / LaunchEntry 一样，声明放在使用它的 ui 层而不是 launcher 数据层：
// 那边是纯 QtCore 模型，不引入元类型系统。
Q_DECLARE_METATYPE(my_dock::launcher::LaunchPadSettings)

namespace my_dock::ui
{
/**
 * @brief 启动台设置面板。
 *
 * @details 三段设置与 `launcher::LaunchPadSettings` 的字段一一对应，控件改动后在
 *          `onControlEdited()` 里「读全部控件 → 刷新派生文字与可用性 → 发一次信号」，
 *          因此不存在「某个控件改了、派生状态没跟上」的死角。
 */
class LaunchPadSettingsDialog final : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造设置面板。
     * @param settings 当前设置（对话框内部维护副本，不直接改调用方数据）。
     * @param skin 当前皮肤，决定面板配色。
     * @param parent 父窗口；首次显示时按它的几何居中。
     */
    LaunchPadSettingsDialog(const launcher::LaunchPadSettings& settings,
                            const render::SkinSpec& skin, QWidget* parent = nullptr);

    /**
     * @brief 编辑中的设置副本。
     * @return 与控件当前状态一致的完整设置；调用方据此判断是否需要落盘。
     */
    launcher::LaunchPadSettings editedSettings() const;

    /**
     * @brief 换肤：按新皮肤重建整份面板样式。
     * @param skin 新皮肤。面板是长生命周期实例，不复用会一直显示旧配色。
     */
    void setSkin(const render::SkinSpec& skin);

public slots:
    /**
     * @brief 从启动台左侧滑出：窗口先摆到 launcher 左边外侧，再水平右移到位。
     * @param launcherRect 启动台窗口的屏幕矩形（面板贴它的左边缘、垂直居中）。
     * @note 只负责窗口位置与显隐动画，不改设置内容；重复调用会把窗口重新摆到位。
     */
    void slideOutFromLeft(const QRect& launcherRect);

    /**
     * @brief 水平左移收起，动画结束后隐藏。
     */
    void slideBackAndHide();

signals:
    /**
     * @brief 用户要求收起面板（✕ / 「关闭」/ Esc 都会发出）。
     * @note 面板是非模态的，收发时机由调用方决定（控制器负责播左移动画再隐藏）。
     */
    void closeRequested();
    /**
     * @brief 用户改动了某一项设置。
     * @param settings 改动后的完整设置。
     * @note 控件一改就发（拖动模糊滑杆会连续发）；「恢复默认」只发一次。
     *       本类不落盘，也不关闭对话框。
     */
    void settingsEdited(const launcher::LaunchPadSettings& settings);

protected:
    /**
     * @brief Esc 发出 closeRequested()，让调用方播收起动画（而不是直接 hide）。
     * @param event 键盘事件。
     */
    void keyPressEvent(QKeyEvent* event) override;

    /**
     * @brief 首次显示时按 parent 居中。
     * @param event 显示事件。
     * @note 只在第一次显示时摆位：用户拖动过之后再弹出不该被拉回 parent 中央。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 按下左键时记录拖动偏移。
     * @param event 鼠标事件。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 按住左键移动时整体平移窗口。
     * @param event 鼠标事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 松开左键时结束拖动。
     * @param event 鼠标事件。
     * @note 不实现它会让拖动标志一直为真，之后任何移动都会拖动窗口。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 建标题行：居中标题 + 右上角 ✕。
     * @param layout 面板的纵向布局。
     */
    void buildHeader(QVBoxLayout* layout);

    /**
     * @brief 建「网格」段：放置区域百分比与段标题。
     * @param layout 面板的纵向布局。
     * @note 启动台是流式布局，列数由放置区域宽度自动算，因此没有行数 / 列数输入。
     */
    void buildGridSection(QVBoxLayout* layout);

    /**
     * @brief 建「图标」段：图标边长与「显示名称」开关。
     * @param layout 面板的纵向布局。
     */
    void buildIconSection(QVBoxLayout* layout);

    /**
     * @brief 建「背景」段：壁纸来源单选、图片路径行、模糊强度与背景不透明度。
     * @param layout 面板的纵向布局。
     * @note 图片路径行单独排版（路径输入框要吃掉剩余宽度），不走 `addRow()`。
     */
    void buildBackgroundSection(QVBoxLayout* layout);

    /**
     * @brief 建底部按钮行：「恢复默认」在左、「关闭」在右。
     * @param layout 面板的纵向布局。
     */
    void buildButtonRow(QVBoxLayout* layout);

    /**
     * @brief 追加一个段标题。
     * @param layout 面板的纵向布局。
     * @param text 段标题文字。
     */
    void addSectionTitle(QVBoxLayout* layout, const QString& text);

    /**
     * @brief 追加一行「标签 + 控件」的行卡片。
     * @param layout 面板的纵向布局。
     * @param label 左侧标签文字；空串表示不占标签位（整行让给控件）。
     * @param control 右侧控件。
     * @param trailing 控件左侧的补充控件（如滑杆的百分比读数），可空。
     * @return 行卡片指针。
     */
    QFrame* addRow(QVBoxLayout* layout, const QString& label, QWidget* control,
                   QWidget* trailing = nullptr);

    /**
     * @brief 连接全部控件信号（构造末尾调用一次）。
     */
    void connectSignals();

    /**
     * @brief 把 `m_settings` 回填到所有控件，并刷新派生文字与可用性。
     * @note 回填期间置 `m_applying`，控件发出的 valueChanged / toggled / textChanged 不写回、
     *       不发信号；构造函数与「恢复默认」都靠它一次性对齐界面。
     */
    void applySettingsToWidgets();

    /**
     * @brief 从所有控件读出设置写回 `m_settings`。
     * @note 「跟随系统壁纸」＝ `backgroundPath` 为空，切换单选时就地清空，落盘层只认这个语义。
     */
    void syncFromWidgets();

    /**
     * @brief 刷新依赖其它控件的派生状态：模糊 / 不透明度百分比读数、图片路径行可用性。
     */
    void updateDerivedUi();

    /**
     * @brief 任一控件改动后的统一出口：读控件 → 刷新派生状态 → 发出 `settingsEdited()`。
     * @note `m_applying` 为真时直接返回，避免回填控件时发出成串信号。
     */
    void onControlEdited();

    /**
     * @brief 「恢复默认」：整体写回默认设置后只发一次 `settingsEdited()`。
     */
    void resetToDefaults();

    /**
     * @brief 「浏览…」：弹文件选择框挑背景图片，选中后写回路径输入框。
     */
    void chooseBackgroundImage();

    /**
     * @brief 把窗口摆到 parent 中央；没有 parent 时摆到当前屏幕可用区中央。
     */
    void centerOverParent();

    launcher::LaunchPadSettings m_settings;          ///< 编辑中的设置副本
    QSpinBox* m_areaSpin{nullptr};                   ///< 放置区域占窗口宽高的百分比（20–100）
    QSpinBox* m_iconSizeSpin{nullptr};               ///< 图标边长
    QSpinBox* m_cellSizeSpin{nullptr};               ///< 槽位相对图标的百分比（100–200）
    QCheckBox* m_showNamesCheck{nullptr};            ///< 是否显示名称
    QRadioButton* m_backgroundFollowRadio{nullptr};  ///< 跟随系统壁纸
    QRadioButton* m_backgroundCustomRadio{nullptr};  ///< 指定图片
    QLineEdit* m_backgroundPathEdit{nullptr};        ///< 只读的图片路径
    QPushButton* m_backgroundBrowseButton{nullptr};  ///< 「浏览…」
    QSlider* m_blurSlider{nullptr};                  ///< 壁纸模糊强度 0..100
    QLabel* m_blurValueLabel{nullptr};               ///< 模糊强度的百分比读数
    QSlider* m_backgroundOpacitySlider{nullptr};     ///< 背景不透明度 0..100
    QLabel* m_opacityValueLabel{nullptr};            ///< 背景不透明度的百分比读数
    QPushButton* m_resetButton{nullptr};             ///< 「恢复默认」
    QPushButton* m_closeButton{nullptr};             ///< 「关闭」
    QPropertyAnimation* m_slide{nullptr};            ///< 水平滑入/滑出动画
    QPoint m_dockedPos;                              ///< 滑入到位后的窗口位置
    bool m_docked{false};                            ///< 是否已经算过 m_dockedPos
    QPoint m_dragOffset;                             ///< 拖动时「光标 - 窗口左上角」的偏移
    bool m_dragging{false};                          ///< 是否正在拖动窗口
    bool m_applying{false};   ///< 是否正在把设置回填到控件（期间忽略控件信号）
    bool m_placed{false};     ///< 是否已定位过（滑入逻辑会自己置 true）
    render::SkinSpec m_skin;  ///< 当前皮肤（换肤时重建整份样式表）
};
}  // namespace my_dock::ui
