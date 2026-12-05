/**
 * @file   IconPickerDialog.hpp
 * @brief  通用图标选择器：把一组候选图标铺成网格 / 一排，返回用户选中的条目。
 *
 * @details
 * 启动台的「图标设置」有两处要从多个候选里挑一个：
 * - 「修正图标」：目标文件（exe / dll / lnk）里往往带多个系统图标，横向一排铺开；
 * - 「选择图标」：内置 内置图标库，按网格铺开。
 * 两者的交互完全一致（选中高亮、双击或「确定」确认、取消 / Esc 放弃），因此合并成一个
 * 通用选择器；标题、候选条目与每行列数都由调用方给。
 *
 * @note
 * - 选择器不碰文件系统、也不判断图标含义：只把传入的 `QIcon` 铺开，选中后由调用方读
 *   `selectedIndex()` / `selectedPath()` 决定回填哪个字段。
 * - 调用方用 `open()` 而不是 `exec()`：图标设置本身是模态对话框，再套一层阻塞事件循环
 *   既无必要，也会让「打开选择器」这一步在用例里无法驱动。
 * - 条目超过 `kIconPickerMaxItems` 时只铺前 64 个并在底部注明，避免一次创建上千个控件。
 * - 图标按钮的底色是浅色：内置 内置图标是黑色描边，深色面板上直接铺会看不见
 *   （与预览方块的浅底一致，做到「选到什么就看到什么」）。
 */

#pragma once

#include <QDialog>
#include <QIcon>
#include <QList>
#include <QPoint>
#include <QString>
#include <QtGlobal>

#include "ui/common/WindowDragMover.hpp"

class QEvent;
class QGridLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QMouseEvent;
class QShowEvent;
class QToolButton;
class QWidget;

namespace my_dock::render
{
struct SkinSpec;
}  // namespace my_dock::render

namespace my_dock::ui
{
/// 单次展示的图标上限：超出的部分不铺开，只在底部注明。
constexpr qsizetype kIconPickerMaxItems = 64;

/**
 * @brief 选择器的一项：展示用图标 + 调用方用来识别选中项的路径。
 */
struct IconPickerEntry
{
    QString path;  ///< 资源路径或文件路径，只回传给调用方；可空
    QIcon icon;    ///< 展示用图标；为空时按钮是空白格（不是错误）
};

/**
 * @brief 通用图标选择器。
 *
 * @details 布局自上而下：标题行（标题 + 关闭）、可滚动的图标区、截断提示、按钮行。
 *          图标按钮固定边长，悬停 / 选中靠 QSS 的 `:hover` / `:checked` 表示。
 */
class IconPickerDialog final : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 用「(路径, 图标)」列表构造。
     * @param title 对话框标题（同时用作窗口标题）。
     * @param entries 候选条目；列表顺序就是回传的下标顺序。
     * @param columns 每行列数；大于条目数时是单排（横向滚动），1 表示竖排。
     * @param skin 当前皮肤，决定面板配色与选中描边色。
     * @param parent 父窗口；选择器随父窗口销毁。
     */
    IconPickerDialog(const QString& title, const QList<IconPickerEntry>& entries, qint32 columns,
                     const render::SkinSpec& skin, QWidget* parent = nullptr);

    /**
     * @brief 只有图标、不需要回传路径时的便捷构造。
     * @param title 对话框标题。
     * @param icons 候选图标；列表顺序就是回传的下标顺序。
     * @param columns 每行列数。
     * @param skin 当前皮肤。
     * @param parent 父窗口。
     * @note 走这个构造时 `selectedPath()` 恒为空串，调用方按下标自己映射。
     */
    IconPickerDialog(const QString& title, const QList<QIcon>& icons, qint32 columns,
                     const render::SkinSpec& skin, QWidget* parent = nullptr);

    /**
     * @brief 选中的条目下标。
     * @return 0 起的下标；未选中、点「取消」或按 Esc 关闭时返回 -1。
     */
    qint32 selectedIndex() const;

    /**
     * @brief 选中条目携带的路径。
     * @return 选中项的 `path`；未选中返回空串，用只有图标的构造时也恒为空串。
     */
    QString selectedPath() const;

protected:
    /**
     * @brief 关闭对话框时统一收敛结果。
     * @param result `QDialog::Accepted` 或 `QDialog::Rejected`。
     * @note 只要不是 Accepted（取消 / Esc / 右上角关闭），就把选中项清成 -1：
     *       调用方按「取消 → -1」处理即可，不必再记「用户点过图标没有」。
     */
    void done(int result) override;

    /**
     * @brief 双击图标直接确认。
     * @param watched 事件接收者（图标按钮）。
     * @param event 事件。
     * @return 已经确认并关闭对话框时返回 true，其余交回基类。
     * @note `QToolButton` 没有 `doubleClicked` 信号，只能在这里识别；单击仍然只选中不确认。
     */
    bool eventFilter(QObject* watched, QEvent* event) override;

    /**
     * @brief 显示前把窗口挪到父窗口中央。
     * @param event 显示事件。
     * @note 尺寸在布局与 populate() 之后才确定，构造时算中心会偏。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 无边框窗口的拖动起点。
     * @param event 鼠标按下事件；左键且落在面板空白处才开始拖动。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 拖动窗口。
     * @param event 鼠标移动事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 结束拖动。
     * @param event 鼠标释放事件。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 按列数铺开图标按钮、接线，并按行数定下滚动区尺寸。
     */
    void populate();

    /**
     * @brief 记录选中项，同步高亮与「确定」的可用性。
     * @param index 条目下标；越界时忽略。
     */
    void selectIndex(qint32 index);

    /**
     * @brief 确认当前选中项；没有选中项时什么也不做。
     */
    void acceptSelected();

    QList<IconPickerEntry> m_entries;      ///< 候选条目（可能长于实际铺开的 64 个）
    QList<QToolButton*> m_cells;           ///< 图标按钮，下标与 m_entries 一一对应
    QGridLayout* m_grid{nullptr};          ///< 图标按钮的网格布局
    QScrollArea* m_scroll{nullptr};        ///< 图标区滚动容器
    QWidget* m_content{nullptr};           ///< 滚动区里的网格容器
    QLabel* m_note{nullptr};               ///< 超出上限时的提示行
    QPushButton* m_acceptButton{nullptr};  ///< 「确定」，没有选中项时禁用
    qint32 m_columns{1};                   ///< 每行列数，至少 1
    bool m_placed{false};                  ///< 是否已经按父窗口定位过一次
    WindowDragMover m_dragMover;           ///< 无边框窗口拖动（ui/common/WindowDragMover）
    qint32 m_selected{-1};                 ///< 当前选中下标，-1 表示未选
};
}  // namespace my_dock::ui
