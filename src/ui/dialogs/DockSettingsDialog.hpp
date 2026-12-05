/**
 * @file   DockSettingsDialog.hpp
 * @brief  「Dock 设置」窗口：位置 / 行为 / 美化 / 快捷键 / 关于 五页。
 *
 * @details
 * 形态：顶部 `SegmentedControl` 五段页签，每页以 `PageHeader` 开头、内容区是「行卡片」，
 * 修改即时生效、没有确定 / 取消。
 * 按本项目能力收敛的差异点：
 * - 只有五个页签；不提供数据页（备份导入导出、恢复默认）与多屏选择；
 * - 每个控件改动后立刻发出 `settingsEdited()`，由 DockWindow 落盘并应用，
 *   对话框自己不写配置、不碰皮肤管理；
 * - 「行为」页的开机自启动开关也只改设置：真正写注册表的是 DockWindow，写失败时由它
 *   调 `setAutoStartState()` 回填开关并显示原因；
 * - 「快捷键」页直接内联 7 行「动作名 + 按键编辑器」，边改边做原生绑定级别的冲突检测，
 *   不再套一个独立的快捷键对话框；
 * - 窗口是 `Qt::Dialog | Qt::FramelessWindowHint` 的无边框面板，没有系统标题栏可拖，
 *   所以拖动由本类自己实现（见 `mousePressEvent()` 一带）。
 *
 * @note 对话框是模态的：打开期间 dock 不自动隐藏（由调用方的 `m_contextMenuOpen` 保证）。
 * @note 快捷键页编辑期间，调用方必须先用 `GlobalHotkey::unregisterAll()` 释放全部全局热键：
 *       `RegisterHotKey` 是全局抢占，注册着的时候会把用户想录进 `QKeySequenceEdit` 的
 *       组合直接吞掉（还会真的触发 dock 动作）。窗口关闭后调用方必须**无条件**重新注册
 *       一次全部热键——不能只在「热键有改动」时才注册，否则开窗没改键会让所有热键失效。
 */
#pragma once

#include <QDialog>
#include <QKeySequence>
#include <QList>
#include <QPoint>
#include <functional>

#include "core/DockSettings.hpp"
#include "render/Skin.hpp"
#include "render/SkinManager.hpp"
#include "ui/common/UiStyle.hpp"

class QCheckBox;
class QComboBox;
class QFrame;
class QKeySequenceEdit;
class QLabel;
class QMouseEvent;
class QScrollArea;
class QSpinBox;
class QStackedWidget;
class QVBoxLayout;

namespace my_dock::ui
{
class PageHeader;
class SegmentedControl;
/**
 * @brief Dock 设置窗口。
 */
class DockSettingsDialog : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 打开文件夹的实现；返回 false 表示失败，原因由实现自己记日志或由调用方给默认文案。
     * @note 默认走 `explorer.exe`。用例注入假实现，避免真的弹出资源管理器窗口。
     */
    using FolderOpener = std::function<bool(const QString& path)>;

    /**
     * @brief 构造设置窗口。
     * @param settings 当前设置（对话框内部维护副本）。
     * @param skins 可选皮肤列表，用于「美化」页的下拉框。
     * @param skin 当前皮肤，决定面板配色。
     * @param parent 父窗口。
     * @param openFolder 打开数据目录的实现；留空时使用资源管理器。
     */
    DockSettingsDialog(const core::DockSettings& settings, const QList<render::SkinInfo>& skins,
                       const render::SkinSpec& skin, QWidget* parent, FolderOpener openFolder = {});

signals:
    /**
     * @brief 用户改动了某项设置。
     * @param settings 改动后的完整设置（调用方负责落盘与应用）。
     * @note 快捷键改动也走这里；但调用方不应在编辑过程中重新注册全局热键，
     *       要等 `exec()` 返回后再按整份设置注册。
     */
    void settingsEdited(const core::DockSettings& settings);

public:
    /**
     * @brief 重新套用皮肤样式（设置窗口打开期间换肤时调用）。
     * @param skin 新的皮肤。
     */
    void applySkin(const render::SkinSpec& skin);

    /**
     * @brief 回填「开机自启动」开关的显示状态与错误提示。
     * @param enabled 要让开关显示的值；同时写进内部设置副本 `m_settings.autoStart`，
     *                调用方必须保证它等于模型里（落盘）的值，否则下一次无关改动会把它
     *                重新发出去。
     * @param error 失败原因；空串表示成功，隐藏错误提示。
     * @note 两处调用：用户勾选后写注册表失败时传回滚后的旧值；打开设置窗口前对账失败时
     *       传配置里的值（注册表可能还是旧路径），用 `error` 说明原因。
     * @note 对话框自己只发设置改动、不写注册表；回填用 `QSignalBlocker`，不会递归触发
     *       `settingsEdited()`。
     */
    void setAutoStartState(bool enabled, const QString& error);

protected:
    /**
     * @brief 按下左键时记录拖动偏移。
     * @param event 鼠标事件。
     * @note 无边框窗口没有系统标题栏，只能自己实现拖动：偏移取「光标全局坐标 - 窗口左上角」。
     *       只处理左键，其余按键交给基类；标题 QLabel 与面板 QFrame 默认不接受鼠标事件，
     *       按在它们上面的拖动会冒泡到这里。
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
     * @note 不实现它会让拖动标志一直为真，之后任何移动都会把窗口带走。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 建一个「页」：滚动区 + 页头 + 纵向行布局。
     * @param title 页标题；为空时不建页头，只留滚动区与行布局。
     * @param subtitle 页标题下的一句说明，仅在 `title` 非空时使用。
     * @return 页容器；调用方用 `addRow()` 往里加行。
     */
    QScrollArea* makePage(const QString& title = QString(), const QString& subtitle = QString());

    /**
     * @brief 建一行「标签 + 控件」的行卡片。
     * @param pageLayout 页的纵向布局。
     * @param label 左侧标签文字。
     * @param control 右侧控件。
     */
    void addRow(QVBoxLayout* pageLayout, const QString& label, QWidget* control);

    /**
     * @brief 追加一行开关，改动时写回 `m_settings` 并发出信号。
     * @param pageLayout 页布局。
     * @param label 标签文字。
     * @param value 当前值。
     * @param apply 写值回调（把新值写进 `m_settings`）。
     * @return 新建的复选框；需要后续回填状态或换对象名时由调用方保存。
     */
    QCheckBox* addToggleRow(QVBoxLayout* pageLayout, const QString& label, bool value,
                            const std::function<void(bool)>& apply);

    /**
     * @brief 一行数字框的构造参数。
     * @note 聚成结构体而不是继续加形参：调用点读起来是「标签 + 值 + 范围 + 回调」，
     *       也能给「跟随皮肤」这类可选字段留默认值。
     */
    struct SpinRowSpec
    {
        QString label;                      ///< 标签文字
        qint32 value{0};                    ///< 当前值
        qint32 minimum{0};                  ///< 下界
        qint32 maximum{0};                  ///< 上界
        QString suffix;                     ///< 后缀（如 ` ms` / `%`）
        QString specialValue;               ///< 「特殊值」文案（如 `跟随皮肤` 对应 -1）
        std::function<void(qint32)> apply;  ///< 写值回调
    };

    /**
     * @brief 追加一行数字框（带单位后缀），改动时写回 `m_settings` 并发出信号。
     * @param pageLayout 页布局。
     * @param spec 这一行的标签、范围、后缀与写值回调。
     */
    void addSpinRow(QVBoxLayout* pageLayout, const SpinRowSpec& spec);

    /**
     * @brief 建「位置」页：停靠边与布局尺寸。
     */
    QWidget* buildPositionPage();

    /**
     * @brief 建「行为」页：自动隐藏、延迟、显示开关与开机自启动。
     */
    QWidget* buildBehaviourPage();

    /**
     * @brief 建「美化」页：皮肤、透明度、圆角与绘制帧率。
     */
    QWidget* buildAppearancePage();

    /**
     * @brief 建「快捷键」页：7 行「动作名 + 按键编辑器」，底部恢复默认 / 全部清空。
     */
    QWidget* buildHotkeyPage();

    /**
     * @brief 建「关于」页：版本、Qt 版本与数据目录。
     */
    QWidget* buildAboutPage();

    /**
     * @brief 快捷键页顶部说明的默认文案。
     * @return 「留空表示禁用…全局快捷键会独占按键…」的提示文本。
     * @note 清空不可注册的组合时提示会被临时替换，用户重新设置合法组合后用它恢复。
     */
    static QString defaultHotkeyHintText();

    /**
     * @brief 把 `m_settings.hotkeys` 回填到 7 个编辑框（不发出信号）。
     * @note 逐行用 `QSignalBlocker` 抑制 `keySequenceChanged`：回填与批量写回都不该
     *       递归发出 `settingsEdited()`，这里不另设「正在回填」标志位。
     */
    void applyHotkeysToWidgets();

    /**
     * @brief 把 7 个编辑框的当前序列写回 `m_settings.hotkeys`（PortableText）。
     */
    void syncHotkeysFromWidgets();

    /**
     * @brief 响应某一行的按键改动：清理不可注册的组合、刷新冲突提示、发出设置改动。
     * @param index 行号（0 起，等于对应动作的枚举值）。
     * @param sequence 编辑框的新序列。
     */
    void onHotkeyEdited(qsizetype index, const QKeySequence& sequence);

    /**
     * @brief 重新计算冲突与不可注册项：标红对应行并在底部给出说明。
     * @note 判定口径与运行期 `win::GlobalHotkey` 一致：按 `toNative()` 得到的
     *       VK + MOD 原生绑定两两判重，而不是比较文本。
     */
    void refreshHotkeyConflictState();

    /**
     * @brief 「恢复默认」：按 `core::hotkeyDefaultText()` 写回 7 行并发出一次设置改动。
     */
    void restoreDefaultHotkeys();

    /**
     * @brief 「全部清空」：清空 7 行（等于禁用全部动作）并发出一次设置改动。
     */
    void clearAllHotkeys();

    /**
     * @brief 把当前 `m_settings` 交给调用方（落盘 + 应用）。
     */
    void notifyEdited();

    UiStyle m_style;                         ///< 由皮肤派生的窗口令牌
    SegmentedControl* m_tabs{nullptr};       ///< 顶部页签
    QList<PageHeader*> m_headers;            ///< 各页页头，换肤时统一刷新
    core::DockSettings m_settings;           ///< 编辑中的设置副本
    QList<render::SkinInfo> m_skins;         ///< 可选皮肤
    FolderOpener m_openFolder;               ///< 「打开数据目录」的实现，空=资源管理器
    QLabel* m_dataDirErrorLabel{nullptr};    ///< 打开数据目录失败提示，无内容时隐藏
    QStackedWidget* m_pages{nullptr};        ///< 五页堆栈
    QList<QKeySequenceEdit*> m_hotkeyEdits;  ///< 7 个按键编辑器，下标即 HotkeyAction 的枚举值
    QLabel* m_hotkeyHintLabel{nullptr};      ///< 快捷键页顶部说明（清理提示也用它）
    QLabel* m_hotkeyConflictLabel{nullptr};  ///< 快捷键页冲突提示，无内容时隐藏
    QCheckBox* m_autoStartBox{nullptr};      ///< 「行为」页的开机自启动开关
    QLabel* m_autoStartErrorLabel{nullptr};  ///< 自启动写入失败提示，无内容时隐藏
    QPoint m_dragOffset;                     ///< 拖动时「光标全局坐标 - 窗口左上角」的偏移
    bool m_dragging{false};                  ///< 是否正在拖动窗口
};
}  // namespace my_dock::ui
