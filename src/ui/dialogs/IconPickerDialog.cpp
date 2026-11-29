/**
 * @file   IconPickerDialog.cpp
 * @brief  通用图标选择器实现（形态与用法见头文件说明）。
 *
 * @details 布局自上而下：标题行（标题 + 关闭）、一句居中说明、可滚动的图标网格、截断提示、按钮行。
 *          图标按钮是「浅底 + 2px 描边」的方块，悬停换描边色、选中用皮肤强调色描边，
 *          因此内置的黑色 内置图标与彩色系统图标在同一块面板里都看得清。
 *
 * @note 宽度按列数算出来就固定下来（夹在 [kMinWidth, kMaxWidth]），高度按可见行数算：
 *       单排图标过多时横向滚动，行数过多时纵向滚动，窗口本身不会被条目数量撑变形。
 */

#include <QColor>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QToolButton>
#include <QVBoxLayout>

#include "render/Skin.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PanelDialog.hpp"
#include "ui/dialogs/IconPickerDialog.hpp"

namespace my_dock::ui
{
namespace
{
/// 图标按钮边长（逻辑像素）：容得下 26px 图标与 2px 描边。
constexpr qint32 kCellSide = 44;
/// 按钮里图标本身的边长。
constexpr qint32 kGlyphSide = 26;
/// 相邻按钮的间距。
constexpr qint32 kCellSpacing = 8;
/// 网格最多显示几行，再多就纵向滚动。
constexpr qint32 kMaxVisibleRows = 3;
/// 对话框宽度的下限与上限：单排图标过多时横向滚动，不把窗口撑到屏幕外。
constexpr qint32 kMinWidth = 280;
constexpr qint32 kMaxWidth = 620;
/// 面板左右内边距（与布局里的 setContentsMargins 一致，算宽度时要用）。
constexpr qint32 kPanelPadding = 16;
/// 滚动条的预留宽度：不预留时多行网格会多出一条横向滚动条，最后一列被切掉。
constexpr qint32 kScrollBarRoom = 18;

/**
 * @brief 图标按钮的浅色底（不随皮肤变：黑色 内置图标在任何皮肤上都靠它才可见）。
 * @return 固定的浅灰白。
 */
QColor cellBackground()
{
    return QColor(246, 246, 250);
}

/**
 * @brief 由皮肤生成选择器样式表。
 * @param skin 当前皮肤。
 * @return 面板样式（与其它对话框同一套配色）+ 图标按钮的悬停 / 选中描边。
 */
QString pickerStyleSheet(const render::SkinSpec& skin)
{
    // 选中描边优先用皮肤里的「启动台选中色」；皮肤没配时用中性蓝，
    // 保证「哪个是选中的」永远有可见反馈
    const QColor accent =
        skin.colors.selection.isValid() ? skin.colors.selection : QColor(90, 160, 255);
    // 悬停描边必须比 #F6F6FA 底色深：原来用半透明白，叠在浅底上几乎看不见
    const QColor hoverBorder(120, 120, 132, 200);
    const QString cells =
        QStringLiteral(
            "QFrame#panel QToolButton#iconCell{"
            "background-color:%1;"
            "border:2px solid transparent;"
            "border-radius:8px;"
            "padding:0px;}"
            "QFrame#panel QToolButton#iconCell:hover{border:2px solid %2;}"
            "QFrame#panel QToolButton#iconCell:checked{border:2px solid %3;}"
            "QFrame#panel QLabel#hint{color:%4;font-size:11px;}")
            .arg(render::cssColor(cellBackground()), render::cssColor(hoverBorder),
                 render::cssColor(accent), render::cssColor(QColor(154, 154, 154)));
    return panelStyleSheet(skin) + cells;
}

/**
 * @brief 建一个统一样式的按钮。
 * @param parent 父窗口。
 * @param text 按钮文字。
 * @param objectName 供 QSS 特判的对象名（空串表示普通按钮）。
 * @return 按钮指针。
 */
QPushButton* makeButton(QWidget* parent, const QString& text, const QString& objectName = {})
{
    auto* button = new QPushButton(text, parent);
    button->setCursor(Qt::PointingHandCursor);
    button->setAutoDefault(false);
    if (!objectName.isEmpty())
    {
        button->setObjectName(objectName);
    }
    return button;
}

/**
 * @brief 把「只有图标」的列表补成带空路径的条目。
 * @param icons 候选图标。
 * @return 路径为空的条目列表，顺序与入参一致。
 */
QList<IconPickerEntry> toEntries(const QList<QIcon>& icons)
{
    QList<IconPickerEntry> entries;
    entries.reserve(icons.size());
    for (const QIcon& icon : icons)
    {
        entries.append(IconPickerEntry{QString(), icon});
    }
    return entries;
}

/**
 * @brief 搭出可滚动的图标区骨架。
 * @param panel 面板控件（滚动区的父级）。
 * @param grid 输出参数：网格布局，按钮由 `populate()` 往里填。
 * @param scroll 输出参数：滚动区，由调用方接到外层布局里。
 * @return 网格容器控件。
 */
QWidget* makeScrollHost(QWidget* panel, QGridLayout*& grid, QScrollArea*& scroll)
{
    scroll = new QScrollArea(panel);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* content = new QWidget(scroll);
    grid = new QGridLayout(content);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(kCellSpacing);
    scroll->setWidget(content);
    return content;
}
}  // namespace

IconPickerDialog::IconPickerDialog(const QString& title, const QList<IconPickerEntry>& entries,
                                   qint32 columns, const render::SkinSpec& skin, QWidget* parent)
    : QDialog(parent), m_entries(entries), m_columns(qMax<qint32>(1, columns))
{
    setObjectName(QStringLiteral("mydockPanelDialog"));
    setWindowTitle(title);
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(pickerStyleSheet(skin));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    outer->addWidget(panel);

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(kPanelPadding, 12, kPanelPadding, 14);
    layout->setSpacing(10);

    // ---- 标题行：标题居中、关闭按钮靠右 ----
    auto* header = new QHBoxLayout();
    header->setSpacing(6);
    auto* titleLabel = new QLabel(title, panel);
    titleLabel->setObjectName(QStringLiteral("title"));
    titleLabel->setAlignment(Qt::AlignCenter);
    // compact：QSS 里去掉通用按钮的左右内边距，否则 22px 的方按钮内容区会被挤成负数
    auto* closeButton = makeButton(panel, QStringLiteral("×"), QStringLiteral("compact"));
    closeButton->setFixedSize(22, 22);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    balanceHeaderForTitle(header);
    header->addWidget(titleLabel, 1);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);

    layout->addWidget(addHeaderSubtitle(panel, tr("单击选中，双击替换当前条目的图标")));

    // ---- 图标区 ----
    m_content = makeScrollHost(panel, m_grid, m_scroll);
    layout->addWidget(m_scroll);

    // ---- 截断提示：只有条目超过上限时才显示 ----
    m_note = new QLabel(panel);
    m_note->setObjectName(QStringLiteral("hint"));
    m_note->setText(tr("仅显示前 %1 个").arg(kIconPickerMaxItems));
    m_note->setVisible(false);
    layout->addWidget(m_note);

    // ---- 按钮行：取消 / 确定 ----
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(8);
    auto* cancelButton = makeButton(panel, tr("取消"));
    m_acceptButton = makeButton(panel, tr("确定"), QStringLiteral("primary"));
    // 没有选中项时「确定」没有意义，先禁用；选中第一个图标后才放开
    m_acceptButton->setEnabled(false);
    m_acceptButton->setDefault(true);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_acceptButton, &QPushButton::clicked, this, &IconPickerDialog::acceptSelected);
    buttons->addStretch(1);
    buttons->addWidget(cancelButton);
    buttons->addWidget(m_acceptButton);
    layout->addLayout(buttons);

    populate();
}

IconPickerDialog::IconPickerDialog(const QString& title, const QList<QIcon>& icons, qint32 columns,
                                   const render::SkinSpec& skin, QWidget* parent)
    : IconPickerDialog(title, toEntries(icons), columns, skin, parent)
{
}

qint32 IconPickerDialog::selectedIndex() const
{
    return m_selected;
}

QString IconPickerDialog::selectedPath() const
{
    if (m_selected < 0 || static_cast<qsizetype>(m_selected) >= m_entries.size())
    {
        return {};
    }
    return m_entries.at(static_cast<qsizetype>(m_selected)).path;
}

void IconPickerDialog::populate()
{
    const qsizetype shown = qMin<qsizetype>(m_entries.size(), kIconPickerMaxItems);
    const qsizetype columns = static_cast<qsizetype>(m_columns);
    for (qsizetype index = 0; index < shown; ++index)
    {
        auto* cell = new QToolButton(m_content);
        cell->setObjectName(QStringLiteral("iconCell"));
        // 用属性记住条目下标：用例据此定位「第几个图标」，双击判定的回填也靠它
        cell->setProperty("iconIndex", static_cast<qint32>(index));
        cell->setCheckable(true);
        cell->setAutoRaise(true);
        cell->setCursor(Qt::PointingHandCursor);
        cell->setIconSize(QSize(kGlyphSide, kGlyphSide));
        cell->setFixedSize(kCellSide, kCellSide);
        cell->setIcon(m_entries.at(index).icon);
        const QString path = m_entries.at(index).path;
        cell->setToolTip(path.isEmpty() ? tr("第 %1 个图标").arg(index + 1) : path);
        cell->installEventFilter(this);
        const qint32 cellIndex = static_cast<qint32>(index);
        // 单击只选中，「确定」再确认：一排几十个图标时误触不会直接关掉窗口
        connect(cell, &QToolButton::clicked, this,
                [this, cellIndex]()
                {
                    selectIndex(cellIndex);
                });
        m_grid->addWidget(cell, static_cast<qint32>(index / columns),
                          static_cast<qint32>(index % columns));
        m_cells.append(cell);
    }

    // 尺寸：宽度按「实际用到的列数」算，高度按「最多三行」算
    const qint32 usedColumns = static_cast<qint32>(qMin<qsizetype>(columns, shown));
    const qint32 pitch = kCellSide + kCellSpacing;
    const qint32 contentWidth = qMax(0, usedColumns * pitch - kCellSpacing);
    const qint32 dialogWidth =
        qBound(kMinWidth, contentWidth + kPanelPadding * 2 + kScrollBarRoom, kMaxWidth);
    const qint32 rowCount = static_cast<qint32>((shown + columns - 1) / columns);
    const qint32 visibleRows = qMax<qint32>(1, qMin(rowCount, kMaxVisibleRows));
    // 单排图标被上限裁窄时一定出现横向滚动条，高度要给它留位，否则图标被切掉一半
    const bool needsHorizontalBar = contentWidth > dialogWidth - kPanelPadding * 2;
    const qint32 contentHeight =
        visibleRows * pitch - kCellSpacing + (needsHorizontalBar ? kScrollBarRoom : 0);
    m_scroll->setFixedSize(dialogWidth - kPanelPadding * 2, contentHeight);
    setFixedWidth(dialogWidth);

    m_note->setVisible(m_entries.size() > kIconPickerMaxItems);
}

void IconPickerDialog::selectIndex(qint32 index)
{
    if (index < 0 || static_cast<qsizetype>(index) >= m_cells.size())
    {
        return;
    }
    m_selected = index;
    // 自己做互斥：QToolButton 不加 QButtonGroup 也能被程序改成 checked，
    // 这里逐个同步，状态与 m_selected 不会各说各话
    for (qsizetype i = 0; i < m_cells.size(); ++i)
    {
        m_cells.at(i)->setChecked(i == static_cast<qsizetype>(index));
    }
    if (m_acceptButton != nullptr)
    {
        m_acceptButton->setEnabled(true);
    }
}

void IconPickerDialog::acceptSelected()
{
    if (m_selected < 0)
    {
        return;
    }
    accept();
}

void IconPickerDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_placed)
    {
        return;
    }
    // 尺寸在 populate() 之后才定下来，所以定位放在 showEvent；只做一次，用户拖过之后
    // 再显示不该被拉回中心
    m_placed = true;
    QRect area;
    if (QWidget* owner = parentWidget())
    {
        area = owner->frameGeometry();
    }
    if (area.isEmpty() && screen() != nullptr)
    {
        // 父窗口还没真正显示（geometry 全零）时退回屏幕可用区域，否则会摆到屏幕外
        area = screen()->availableGeometry();
    }
    if (!area.isEmpty())
    {
        move(area.center() - rect().center());
    }
}

void IconPickerDialog::mousePressEvent(QMouseEvent* event)
{
    // 只有左键按在面板本体上才拖动：图标按钮自己会吃掉事件，而标题 / 提示行 / 滚动区
    // 不消费按下事件，会冒泡到这里，必须用 childAt() 确认命中的就是 panel
    QWidget* hit = childAt(event->position().toPoint());
    const bool onPanel = hit != nullptr && hit->objectName() == QStringLiteral("panel");
    if (event->button() == Qt::LeftButton && onPanel)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void IconPickerDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton))
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void IconPickerDialog::mouseReleaseEvent(QMouseEvent* event)
{
    // 只响应左键释放：拖动中再按一下右键，它的 release 不该结束拖动
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}

void IconPickerDialog::done(int result)
{
    // 取消 / Esc / 右上角关闭都走这里：先清掉选中项，再交给基类收尾，
    // 保证「没有确认过」时 selectedIndex() 一定是 -1
    if (result != QDialog::Accepted)
    {
        m_selected = -1;
    }
    QDialog::done(result);
}

bool IconPickerDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::MouseButtonDblClick)
    {
        const auto* cell = qobject_cast<QToolButton*>(watched);
        if (cell != nullptr)
        {
            // 双击 = 点选 + 确认：选中项先落到 m_selected，再走同一条确认出口
            selectIndex(cell->property("iconIndex").toInt());
            acceptSelected();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}
}  // namespace my_dock::ui
