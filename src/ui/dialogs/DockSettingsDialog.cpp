/**
 * @file   DockSettingsDialog.cpp
 * @brief  Dock 设置窗口实现（形态与页签见头文件说明）。
 *
 * @details 顶部是标题 + 关闭 + 五个页签，下面是可滚动的「行卡片」列表；每个控件改动后
 *          立刻把整份设置交给调用方（不设「确定 / 取消」，改动即时生效）。
 *
 *          「快捷键」页是本文件里唯一的编辑型页面：7 行「动作名 + QKeySequenceEdit」，
 *          每次改动先把注册不了的组合清空并说明原因，再按原生绑定重算冲突、标红、
 *          最后发出整份设置。窗口本身没有系统标题栏，拖动由 `mousePressEvent()` 一带
 *          的三个事件处理器实现。
 */
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QPair>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStringList>
#include <QToolButton>
#include <QVBoxLayout>
#include <array>
#include <utility>

#include "core/AppInfo.hpp"
#include "core/HotkeyText.hpp"
#include "ui/common/ExplorerReveal.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PageHeader.hpp"
#include "ui/common/SegmentedControl.hpp"
#include "ui/common/UiStyle.hpp"
#include "ui/dialogs/DockSettingsDialog.hpp"
#include "win/input/GlobalHotkey.hpp"
#include "win/system/AutoStart.hpp"

Q_LOGGING_CATEGORY(lcDockSettings, "mydock.ui.dock-settings")

namespace my_dock::ui
{
namespace
{
/**
 * @brief 建一个统一样式的普通按钮。
 * @param parent 父窗口。
 * @param text 按钮文字。
 * @return 按钮指针。
 */
QPushButton* makeButton(QWidget* parent, const QString& text)
{
    auto* button = new QPushButton(text, parent);
    button->setCursor(Qt::PointingHandCursor);
    // QDialog 里 QPushButton 默认 autoDefault：不加这句，回车会点中「×」把设置窗口关掉
    button->setAutoDefault(false);
    return button;
}

/**
 * @brief 冲突行的文字颜色样式。
 * @return 供 `setStyleSheet()` 使用的样式表片段。
 * @note 用亮红色文字而不是边框：`QKeySequenceEdit` 的可编辑区域是内部 QLineEdit，
 *       样式表会继承到子控件上，文字变色一定可见。
 */
QString conflictStyleSheet()
{
    return QStringLiteral("color: #d00;");
}

/**
 * @brief 把一条 PortableText 文本解析成按键序列。
 * @param text 配置里的文本；空串或无法解析时返回空序列（= 未设置）。
 * @return 解析结果。
 */
QKeySequence parseHotkeySequence(const QString& text)
{
    if (text.isEmpty())
    {
        return {};
    }
    return QKeySequence::fromString(text, QKeySequence::PortableText);
}
}  // namespace

DockSettingsDialog::DockSettingsDialog(const core::DockSettings& settings,
                                       const QList<render::SkinInfo>& skins,
                                       const render::SkinSpec& skin, QWidget* parent,
                                       FolderOpener openFolder)
    : QDialog(parent), m_settings(settings), m_skins(skins), m_openFolder(std::move(openFolder))
{
    m_style = uiStyleFromSkin(skin);
    setObjectName(QStringLiteral("mydockPanelDialog"));
    setWindowTitle(tr("Dock 设置"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setStyleSheet(panelStyleSheet(skin));
    setModal(true);
    resize(620, 460);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);

    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    outer->addWidget(panel);

    auto* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(16, 12, 16, 16);
    layout->setSpacing(10);

    // ---- 标题行 ----
    auto* header = new QHBoxLayout();
    auto* title = new QLabel(tr("Dock 设置"), panel);
    title->setObjectName(QStringLiteral("title"));
    auto* closeButton = makeButton(panel, QStringLiteral("×"));
    closeButton->setObjectName(QStringLiteral("compact"));
    closeButton->setFixedSize(22, 22);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    header->addWidget(title, 1);
    header->addWidget(closeButton, 0, Qt::AlignTop);
    layout->addLayout(header);

    // ---- 页签：分段选择器 ----
    const QStringList tabNames = {tr("位置"), tr("行为"), tr("美化"), tr("快捷键"), tr("关于")};
    m_tabs = new SegmentedControl(panel);
    m_tabs->setObjectName(QStringLiteral("tabs"));
    m_tabs->setStyle(m_style);
    m_tabs->setItems(tabNames);
    layout->addWidget(m_tabs);
    m_pages = new QStackedWidget(panel);
    layout->addWidget(m_pages, 1);

    // 页签与页面的对应关系在 addWidget 顺序里，点击时按 id 切页
    m_pages->addWidget(buildPositionPage());
    m_pages->addWidget(buildBehaviourPage());
    m_pages->addWidget(buildAppearancePage());
    m_pages->addWidget(buildHotkeyPage());
    m_pages->addWidget(buildAboutPage());
    connect(m_tabs, &SegmentedControl::currentChanged, this,
            [this](qint32 id)
            {
                if (id >= 0 && id < m_pages->count())
                {
                    m_pages->setCurrentIndex(id);
                }
            });
}

void DockSettingsDialog::mousePressEvent(QMouseEvent* event)
{
    // 无边框窗口（Qt::FramelessWindowHint）没有系统标题栏可以拖，必须自己实现：
    // 记住「光标全局坐标 - 窗口左上角」的偏移，移动时用它反推新的左上角。
    // 只吃左键；右击 / 中键交给基类。拖动只在标题行与面板空白处生效——标题 QLabel 与
    // 面板 QFrame 默认不接受鼠标事件，按在它们上面的事件会冒泡到这里，
    // 而 QSpinBox / QComboBox / QScrollArea / 按钮自己接受事件，交互不受影响。
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void DockSettingsDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void DockSettingsDialog::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        // 不结束拖动会让标志一直为真，之后任何移动都会把窗口带走
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}

QScrollArea* DockSettingsDialog::makePage(const QString& title, const QString& subtitle)
{
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(m_style.space2);
    if (!title.isEmpty())
    {
        auto* pageHeader = new PageHeader(content);
        pageHeader->setStyle(m_style);
        pageHeader->setTitle(title);
        pageHeader->setSubtitle(subtitle);
        m_headers.append(pageHeader);
        layout->addWidget(pageHeader);
    }
    layout->addStretch(1);
    scroll->setWidget(content);
    return scroll;
}

void DockSettingsDialog::addRow(QVBoxLayout* pageLayout, const QString& label, QWidget* control)
{
    auto* row = new QFrame(pageLayout->parentWidget());
    row->setObjectName(QStringLiteral("row"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(12, 8, 12, 8);
    auto* labelWidget = new QLabel(label, row);
    rowLayout->addWidget(labelWidget, 1);
    rowLayout->addWidget(control, 0);
    // 行插在末尾的 stretch 之前，保证从上往下排列
    pageLayout->insertWidget(pageLayout->count() - 1, row);
}

QCheckBox* DockSettingsDialog::addToggleRow(QVBoxLayout* pageLayout, const QString& label,
                                            bool value, const std::function<void(bool)>& apply)
{
    auto* box = new QCheckBox(pageLayout->parentWidget());
    box->setChecked(value);
    connect(box, &QCheckBox::toggled, this,
            [this, apply](bool checked)
            {
                apply(checked);
                notifyEdited();
            });
    addRow(pageLayout, label, box);
    return box;
}

void DockSettingsDialog::addSpinRow(QVBoxLayout* pageLayout, const SpinRowSpec& spec)
{
    // 回调是必填项：聚合初始化允许省略它，但省略后拖动数值会抛 std::bad_function_call
    Q_ASSERT(spec.apply != nullptr);
    auto* spin = new QSpinBox(pageLayout->parentWidget());
    spin->setRange(spec.minimum, spec.maximum);
    spin->setValue(spec.value);
    // 关闭键盘跟踪：逐字符输入会逐次发信号，而每次改动都会重读皮肤 / 重建布局
    spin->setKeyboardTracking(false);
    if (!spec.suffix.isEmpty())
    {
        spin->setSuffix(spec.suffix);
    }
    if (!spec.specialValue.isEmpty() && spec.minimum < 0)
    {
        spin->setSpecialValueText(spec.specialValue);
    }
    connect(spin, &QSpinBox::valueChanged, this,
            [this, apply = spec.apply](qint32 current)
            {
                apply(current);
                notifyEdited();
            });
    addRow(pageLayout, spec.label, spin);
}

QWidget* DockSettingsDialog::buildPositionPage()
{
    QScrollArea* scroll = makePage(tr("位置"), tr("停靠边与布局尺寸，修改即时生效"));
    auto* layout = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());

    // 停靠边：四个互斥按钮
    auto* edgeHost = new QWidget(scroll->widget());
    auto* edgeLayout = new QHBoxLayout(edgeHost);
    edgeLayout->setContentsMargins(0, 0, 0, 0);
    edgeLayout->setSpacing(4);
    auto* edgeGroup = new QButtonGroup(edgeHost);
    edgeGroup->setExclusive(true);
    const std::array<QPair<Qt::Edge, QString>, 4> edges = {{{Qt::TopEdge, tr("上")},
                                                            {Qt::BottomEdge, tr("下")},
                                                            {Qt::LeftEdge, tr("左")},
                                                            {Qt::RightEdge, tr("右")}}};
    for (qsizetype index = 0; index < static_cast<qsizetype>(edges.size()); ++index)
    {
        const auto& entry = edges.at(index);
        auto* button = new QToolButton(edgeHost);
        button->setText(entry.second);
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setChecked(m_settings.edge == entry.first);
        // 显式 id：addButton() 不带 id 会分配负数，idClicked 里的越界判断会把每次点击吞掉
        edgeGroup->addButton(button, static_cast<qint32>(index));
        edgeLayout->addWidget(button);
    }
    connect(edgeGroup, &QButtonGroup::idClicked, this,
            [this, edges](qint32 id)
            {
                if (id < 0 || id >= static_cast<qint32>(edges.size()))
                {
                    return;
                }
                m_settings.edge = edges.at(static_cast<qsizetype>(id)).first;
                notifyEdited();
            });
    addRow(layout, tr("停靠位置"), edgeHost);

    addSpinRow(layout, SpinRowSpec{tr("图标大小"), m_settings.iconSize, core::kMinIconSize,
                                   core::kMaxIconSize, tr(" px"), QString(), [this](qint32 value)
                                   {
                                       m_settings.iconSize = value;
                                   }});
    addSpinRow(layout,
               SpinRowSpec{tr("图标间距"), m_settings.iconSpacing, -1, core::kMaxIconSpacing,
                           tr(" px"), tr("跟随皮肤"), [this](qint32 value)
                           {
                               m_settings.iconSpacing = value;
                           }});
    addSpinRow(layout, SpinRowSpec{tr("主轴边距"), m_settings.mainAxisPadding, -1,
                                   core::kMaxMainAxisPadding, tr(" px"), tr("跟随皮肤"),
                                   [this](qint32 value)
                                   {
                                       m_settings.mainAxisPadding = value;
                                   }});
    addSpinRow(layout,
               SpinRowSpec{tr("图标放大"), m_settings.magnifyPercent, 0, core::kMaxMagnifyPercent,
                           tr("%"), QString(), [this](qint32 value)
                           {
                               m_settings.magnifyPercent = value;
                           }});
    return scroll;
}

QWidget* DockSettingsDialog::buildBehaviourPage()
{
    QScrollArea* scroll = makePage(tr("行为"), tr("自动隐藏、延迟与启动项"));
    auto* layout = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());

    addToggleRow(layout, tr("自动隐藏"), m_settings.autoHide,
                 [this](bool value)
                 {
                     m_settings.autoHide = value;
                 });
    addSpinRow(layout, SpinRowSpec{tr("隐藏延迟"), m_settings.hideDelayMs, 0, core::kMaxHideDelayMs,
                                   tr(" ms"), QString(), [this](qint32 value)
                                   {
                                       m_settings.hideDelayMs = value;
                                   }});
    addSpinRow(layout,
               SpinRowSpec{tr("列表菜单最多显示"), m_settings.folderMenuVisibleItems,
                           core::kMinFolderMenuVisibleItems, core::kMaxFolderMenuVisibleItems,
                           tr(" 个"), QString(), [this](qint32 value)
                           {
                               m_settings.folderMenuVisibleItems = value;
                           }});
    addToggleRow(layout, tr("占用桌面工作区（仅非自动隐藏时生效）"), m_settings.reserveWorkArea,
                 [this](bool value)
                 {
                     m_settings.reserveWorkArea = value;
                 });
    addToggleRow(layout, tr("显示运行指示"), m_settings.showRunDot,
                 [this](bool value)
                 {
                     m_settings.showRunDot = value;
                 });
    addToggleRow(layout, tr("悬停窗口预览"), m_settings.showHoverPreview,
                 [this](bool value)
                 {
                     m_settings.showHoverPreview = value;
                 });
    addToggleRow(layout, tr("隐藏图标名称提示"), m_settings.hideItemNames,
                 [this](bool value)
                 {
                     m_settings.hideItemNames = value;
                 });

    // 开机自启动：本页只管「想不想开」，真正写注册表的是 DockWindow；写入失败时它回调
    // 本对话框的 setAutoStartState() 回填开关并显示原因
    m_autoStartBox = addToggleRow(layout, tr("开机自启动"), m_settings.autoStart,
                                  [this](bool value)
                                  {
                                      m_settings.autoStart = value;
                                  });
    m_autoStartBox->setObjectName(QStringLiteral("autoStartBox"));
    m_autoStartBox->setToolTip(
        tr("登录 Windows 后自动启动 my_dock。\n"
           "注册表位置：HKEY_CURRENT_USER\\%1（值名 %2）\n"
           "当前程序：%3\n"
           "在任务管理器「启动」页禁用后，以任务管理器为准。")
            .arg(win::autoStartSubKey(), win::autoStartValueName(), win::autoStartCommand()));
    // 写入注册表失败时的红色说明：位置固定在这一行下方，文案由 DockWindow 回填
    m_autoStartErrorLabel = new QLabel(scroll->widget());
    m_autoStartErrorLabel->setObjectName(QStringLiteral("autoStartErrorLabel"));
    m_autoStartErrorLabel->setWordWrap(true);
    m_autoStartErrorLabel->setStyleSheet(conflictStyleSheet());
    m_autoStartErrorLabel->hide();
    layout->insertWidget(layout->count() - 1, m_autoStartErrorLabel);
    return scroll;
}

QWidget* DockSettingsDialog::buildAppearancePage()
{
    QScrollArea* scroll = makePage(tr("美化"), tr("皮肤、透明度、圆角与帧率"));
    auto* layout = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());

    auto* skinBox = new QComboBox(scroll->widget());
    for (const render::SkinInfo& info : m_skins)
    {
        skinBox->addItem(info.displayName, info.id);
    }
    // availableSkins() 只枚举皮肤目录，内置 default 不在其中：先把当前 skin 补进列表，
    // 否则默认皮肤下必然 findData() 失败、下拉框显示成别的皮肤
    if (skinBox->findData(m_settings.skin) < 0 && !m_settings.skin.isEmpty())
    {
        skinBox->insertItem(0, m_settings.skin, m_settings.skin);
    }
    const qint32 skinIndex = skinBox->findData(m_settings.skin);
    if (skinIndex >= 0)
    {
        skinBox->setCurrentIndex(skinIndex);
    }
    else if (skinBox->count() > 0)
    {
        // 仍然对不上（skin 为空等异常配置）：只把显示切到第一项，不改 m_settings ——
        // 静默改配置会在用户没动皮肤的情况下触发一次换肤
        skinBox->setCurrentIndex(0);
    }
    connect(skinBox, &QComboBox::currentIndexChanged, this,
            [this, skinBox](qint32 index)
            {
                m_settings.skin = skinBox->itemData(index).toString();
                notifyEdited();
            });
    addRow(layout, tr("皮肤"), skinBox);

    // -1 表示跟随皮肤：统一用「特殊值文案」表达，避免再放一个「跟随」开关
    addSpinRow(layout, SpinRowSpec{tr("透明度"), m_settings.opacity, -1, 100, tr("%"),
                                   tr("跟随皮肤"), [this](qint32 value)
                                   {
                                       m_settings.opacity = value;
                                   }});
    addSpinRow(layout, SpinRowSpec{tr("圆角"), m_settings.cornerRadius, -1, 48, tr(" px"),
                                   tr("跟随皮肤"), [this](qint32 value)
                                   {
                                       m_settings.cornerRadius = value;
                                   }});

    // 绘制帧率只给四档（档位表由 core 统一维护）：档位越高动画越顺，但占用 CPU 越多
    auto* fpsBox = new QComboBox(scroll->widget());
    fpsBox->setObjectName(QStringLiteral("renderFpsBox"));
    for (const qint32 fps : core::renderFpsLevels())
    {
        fpsBox->addItem(tr("%1 帧/秒").arg(fps), fps);
    }
    fpsBox->setToolTip(
        tr("软件绘制的目标帧率，影响 dock 与启动台动画。"
           "主机性能不足时 dock 会自动降一档；改档位或重新打开设置会回到所选档位。"));
    const qint32 fpsIndex = fpsBox->findData(m_settings.renderFps);
    if (fpsIndex >= 0)
    {
        fpsBox->setCurrentIndex(fpsIndex);
    }
    connect(fpsBox, &QComboBox::currentIndexChanged, this,
            [this, fpsBox](qint32 index)
            {
                m_settings.renderFps = fpsBox->itemData(index).toInt();
                notifyEdited();
            });
    addRow(layout, tr("绘制帧率"), fpsBox);
    return scroll;
}

QWidget* DockSettingsDialog::buildHotkeyPage()
{
    QScrollArea* scroll = makePage(tr("快捷键"), tr("全局快捷键会独占按键，冲突项会标红"));
    auto* layout = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());

    // 顶部说明沿用旧快捷键对话框的口径：留空 = 禁用，全局热键会独占按键
    m_hotkeyHintLabel = new QLabel(defaultHotkeyHintText(), scroll->widget());
    m_hotkeyHintLabel->setObjectName(QStringLiteral("hintLabel"));
    m_hotkeyHintLabel->setWordWrap(true);
    layout->insertWidget(layout->count() - 1, m_hotkeyHintLabel);

    // 7 行「动作名 + 按键编辑器」：行序就是 win::allHotkeyActions() 的顺序，
    // 与 HotkeySettings 的 7 个字段一一对应
    const QList<win::HotkeyAction> actions = win::allHotkeyActions();
    m_hotkeyEdits.reserve(actions.size());
    for (qsizetype index = 0; index < actions.size(); ++index)
    {
        auto* edit = new QKeySequenceEdit(scroll->widget());
        // 对象名固定成 hotkeyEdit<下标>：用例按下标断言，不依赖 findChildren 的顺序
        edit->setObjectName(QStringLiteral("hotkeyEdit%1").arg(index));
        m_hotkeyEdits.append(edit);
        addRow(layout, win::hotkeyActionTitle(actions.at(index)), edit);
    }

    // 冲突 / 非法提示放在行列表下方，无内容时隐藏，避免页高度跳动
    m_hotkeyConflictLabel = new QLabel(scroll->widget());
    m_hotkeyConflictLabel->setObjectName(QStringLiteral("conflictLabel"));
    m_hotkeyConflictLabel->setWordWrap(true);
    m_hotkeyConflictLabel->hide();
    layout->insertWidget(layout->count() - 1, m_hotkeyConflictLabel);

    // 批量操作按钮收在一张行卡片里、靠右对齐
    auto* buttonHost = new QWidget(scroll->widget());
    auto* buttonLayout = new QHBoxLayout(buttonHost);
    buttonLayout->setContentsMargins(0, 0, 0, 0);
    buttonLayout->setSpacing(6);
    QPushButton* defaultsButton = makeButton(buttonHost, tr("恢复默认"));
    defaultsButton->setObjectName(QStringLiteral("restoreDefaultsButton"));
    QPushButton* clearButton = makeButton(buttonHost, tr("全部清空"));
    clearButton->setObjectName(QStringLiteral("clearAllButton"));
    connect(defaultsButton, &QPushButton::clicked, this,
            &DockSettingsDialog::restoreDefaultHotkeys);
    connect(clearButton, &QPushButton::clicked, this, &DockSettingsDialog::clearAllHotkeys);
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(defaultsButton);
    buttonLayout->addWidget(clearButton);
    addRow(layout, tr("批量操作"), buttonHost);

    // 回填必须在接信号之前：构造期的 setKeySequence 不该发出 settingsEdited
    applyHotkeysToWidgets();
    for (qsizetype index = 0; index < m_hotkeyEdits.size(); ++index)
    {
        connect(m_hotkeyEdits.at(index), &QKeySequenceEdit::keySequenceChanged, this,
                [this, index](const QKeySequence& sequence)
                {
                    onHotkeyEdited(index, sequence);
                });
    }
    refreshHotkeyConflictState();
    return scroll;
}

QString DockSettingsDialog::defaultHotkeyHintText()
{
    return tr(
        "留空表示禁用该快捷键。全局快捷键会独占按键，例如 Alt+D 在浏览器里是"
        "「定位地址栏」，注册后浏览器收不到。");
}

void DockSettingsDialog::applyHotkeysToWidgets()
{
    const QList<win::HotkeyAction> actions = win::allHotkeyActions();
    const qsizetype count = qMin(actions.size(), m_hotkeyEdits.size());
    for (qsizetype index = 0; index < count; ++index)
    {
        // 批量写回靠 QSignalBlocker 抑制 keySequenceChanged：否则每设一行都会递归发一次
        // settingsEdited()，构造期也会在信号接好之后凭空发出设置改动
        const QSignalBlocker blocker(m_hotkeyEdits.at(index));
        m_hotkeyEdits.at(index)->setKeySequence(
            parseHotkeySequence(win::hotkeyText(m_settings.hotkeys, actions.at(index))));
    }
}

void DockSettingsDialog::syncHotkeysFromWidgets()
{
    const QList<win::HotkeyAction> actions = win::allHotkeyActions();
    const qsizetype count = qMin(actions.size(), m_hotkeyEdits.size());
    for (qsizetype index = 0; index < count; ++index)
    {
        win::setHotkeyText(
            &m_settings.hotkeys, actions.at(index),
            m_hotkeyEdits.at(index)->keySequence().toString(QKeySequence::PortableText));
    }
}

void DockSettingsDialog::onHotkeyEdited(qsizetype index, const QKeySequence& sequence)
{
    // 行号来自 buildHotkeyPage() 里按 m_hotkeyEdits 建的连接，理论上不会越界；
    // 这里仍然守一道，避免 QList::at() 在越界时直接崩
    if (index < 0 || index >= m_hotkeyEdits.size())
    {
        return;
    }
    QKeySequenceEdit* edit = m_hotkeyEdits.at(index);

    // 「一定注册不了」的组合（符号键、多段式序列）不能直接落盘：DockModel 会把它当禁用，
    // 用户却以为改成功了。这里当场**退回上一次的取值**并在页首说明原因，而不是清空：
    // 本页是即时生效、没有「取消」，清空等于把用户正在用的热键悄悄禁掉；退回旧值则
    // 不会破坏已有配置，用户看清提示后可以重录。
    // 注意：QKeySequenceEdit 在真实输入下只在 finishEditing()（松键 1 秒后 / Tab / 失焦）
    // 发一次 keySequenceChanged，纯修饰键不会产生中间态，所以这里不会打断用户录入。
    if (!sequence.isEmpty())
    {
        win::HotkeyBinding binding;
        if (!win::GlobalHotkey::toNative(sequence, &binding, nullptr))
        {
            const QList<win::HotkeyAction> actions = win::allHotkeyActions();
            const QString text = sequence.toString(QKeySequence::PortableText);
            const QString previous = index < actions.size()
                                         ? win::hotkeyText(m_settings.hotkeys, actions.at(index))
                                         : QString();
            // 屏蔽信号：这次回填本身不能再递归回到本槽
            const QSignalBlocker blocker(edit);
            edit->setKeySequence(parseHotkeySequence(previous));
            if (m_hotkeyHintLabel != nullptr)
            {
                m_hotkeyHintLabel->setText(
                    tr("%1 无法全局注册，已恢复为「%2」。请换一个组合重录。")
                        .arg(text, previous.isEmpty() ? tr("未设置") : previous));
            }
            refreshHotkeyConflictState();
            // 设置没有变化：不调用 syncHotkeysFromWidgets()/notifyEdited()，避免把旧值再写一遍
            return;
        }
    }

    // 合法改动后恢复默认说明，否则上一次的「已清空」提示会一直留在页面上
    if (m_hotkeyHintLabel != nullptr)
    {
        m_hotkeyHintLabel->setText(defaultHotkeyHintText());
    }
    refreshHotkeyConflictState();
    syncHotkeysFromWidgets();
    notifyEdited();
}

void DockSettingsDialog::refreshHotkeyConflictState()
{
    for (QKeySequenceEdit* edit : m_hotkeyEdits)
    {
        edit->setStyleSheet(QString());
    }

    const QList<win::HotkeyAction> actions = win::allHotkeyActions();
    QStringList messages;

    // 逐行算原生绑定：冲突要与运行期用同一套口径（VK + MOD），否则 Enter 与 Return、
    // Backtab 与 Shift+Tab 这类写法不同的序列在这里看着不冲突、运行期却打架
    QList<win::HotkeyBinding> bindings;
    QList<bool> usable;
    bindings.reserve(m_hotkeyEdits.size());
    usable.reserve(m_hotkeyEdits.size());
    for (qsizetype index = 0; index < m_hotkeyEdits.size(); ++index)
    {
        const QKeySequence sequence = m_hotkeyEdits.at(index)->keySequence();
        win::HotkeyBinding binding;
        const bool registerable =
            !sequence.isEmpty() && win::GlobalHotkey::toNative(sequence, &binding, nullptr);
        bindings.append(binding);
        usable.append(registerable);
        if (sequence.isEmpty())
        {
            continue;
        }
        if (!registerable)
        {
            // 符号键、小键盘标志、多段式序列：QKeySequence 能表示，RegisterHotKey 注册不了
            m_hotkeyEdits.at(index)->setStyleSheet(conflictStyleSheet());
            messages.append(tr("%1 不是有效的快捷键组合，请换一个")
                                .arg(sequence.toString(QKeySequence::PortableText)));
            continue;
        }
        // 没有修饰键的组合会把一个普通按键从所有程序手里抢走，值得单独提醒一句
        if (binding.modifiers == 0)
        {
            m_hotkeyEdits.at(index)->setStyleSheet(conflictStyleSheet());
            messages.append(tr("%1 没有修饰键，会独占该按键，建议加上 Ctrl / Alt / Shift / Meta")
                                .arg(sequence.toString(QKeySequence::PortableText)));
        }
    }

    // 再看「当前行与更早的行」是否落到同一个绑定：一对重复只提示一次，
    // 先占用的那个作为占用者
    for (qsizetype current = 0; current < m_hotkeyEdits.size(); ++current)
    {
        if (!usable.at(current))
        {
            continue;
        }
        for (qsizetype previous = 0; previous < current; ++previous)
        {
            if (!usable.at(previous) || bindings.at(previous) != bindings.at(current))
            {
                continue;
            }
            m_hotkeyEdits.at(current)->setStyleSheet(conflictStyleSheet());
            m_hotkeyEdits.at(previous)->setStyleSheet(conflictStyleSheet());
            if (current < actions.size() && previous < actions.size())
            {
                messages.append(tr("%1 已被「%2」占用")
                                    .arg(m_hotkeyEdits.at(current)->keySequence().toString(
                                             QKeySequence::PortableText),
                                         win::hotkeyActionTitle(actions.at(previous))));
            }
        }
    }

    if (m_hotkeyConflictLabel == nullptr)
    {
        return;
    }
    if (messages.isEmpty())
    {
        m_hotkeyConflictLabel->clear();
        m_hotkeyConflictLabel->setStyleSheet(QString());
        m_hotkeyConflictLabel->hide();
        return;
    }
    m_hotkeyConflictLabel->setStyleSheet(conflictStyleSheet());
    m_hotkeyConflictLabel->setText(messages.join(QLatin1Char('\n')));
    m_hotkeyConflictLabel->show();
}

void DockSettingsDialog::restoreDefaultHotkeys()
{
    // 出厂默认值只有 HotkeySettings 的成员初始值一处事实来源（core::hotkeyDefaultText 按动作取）
    for (qsizetype index = 0; index < m_hotkeyEdits.size(); ++index)
    {
        // 逐行屏蔽信号：批量写回只刷新一次提示、只发一次设置改动
        const QSignalBlocker blocker(m_hotkeyEdits.at(index));
        m_hotkeyEdits.at(index)->setKeySequence(
            parseHotkeySequence(core::hotkeyDefaultText(index)));
    }
    if (m_hotkeyHintLabel != nullptr)
    {
        m_hotkeyHintLabel->setText(defaultHotkeyHintText());
    }
    refreshHotkeyConflictState();
    syncHotkeysFromWidgets();
    // 批量改动只发一次设置改动
    notifyEdited();
}

void DockSettingsDialog::clearAllHotkeys()
{
    for (QKeySequenceEdit* edit : m_hotkeyEdits)
    {
        // 逐行屏蔽信号：批量清空只刷新一次提示、只发一次设置改动
        const QSignalBlocker blocker(edit);
        edit->setKeySequence(QKeySequence{});
    }
    if (m_hotkeyHintLabel != nullptr)
    {
        m_hotkeyHintLabel->setText(defaultHotkeyHintText());
    }
    refreshHotkeyConflictState();
    syncHotkeysFromWidgets();
    notifyEdited();
}

QWidget* DockSettingsDialog::buildAboutPage()
{
    QScrollArea* scroll = makePage(tr("关于"), tr("版本、Qt 与数据目录"));
    auto* layout = qobject_cast<QVBoxLayout*>(scroll->widget()->layout());

    auto* version = new QLabel(
        tr("my_dock %1（Qt %2）").arg(core::appVersion(), QString::fromLatin1(qVersion())),
        scroll->widget());
    layout->insertWidget(layout->count() - 1, version);

    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    auto* dirLabel = new QLabel(tr("数据目录：%1").arg(dataDir), scroll->widget());
    dirLabel->setWordWrap(true);
    layout->insertWidget(layout->count() - 1, dirLabel);

    QPushButton* openButton = makeButton(scroll->widget(), tr("打开数据目录"));
    connect(openButton, &QPushButton::clicked, this,
            [this, dataDir]()
            {
                QString error;
                bool opened = false;
                if (dataDir.trimmed().isEmpty())
                {
                    error = tr("数据目录路径为空");
                }
                else if (!QDir().mkpath(dataDir))
                {
                    error = tr("目录不存在且创建失败：%1").arg(QDir::toNativeSeparators(dataDir));
                }
                else
                {
                    // 与「打开文件位置」共用 ExplorerReveal：都走 explorer.exe，不经过
                    // QDesktopServices 的 ShellExecute 链（该链对目录可能静默失败）
                    opened = m_openFolder ? m_openFolder(dataDir) : openFolderInExplorer(dataDir);
                }
                if (opened)
                {
                    m_dataDirErrorLabel->clear();
                    m_dataDirErrorLabel->hide();
                    return;
                }
                const QString reason = error.isEmpty() ? tr("资源管理器启动失败") : error;
                qCWarning(lcDockSettings).noquote() << "open data directory failed:" << reason;
                m_dataDirErrorLabel->setText(tr("无法打开数据目录：%1").arg(reason));
                m_dataDirErrorLabel->show();
            });
    addRow(layout, tr("数据目录"), openButton);

    // 打开失败时的就地提示：不弹嵌套对话框，用户能看到具体原因而不是「点了没反应」
    m_dataDirErrorLabel = new QLabel(scroll->widget());
    m_dataDirErrorLabel->setObjectName(QStringLiteral("dataDirErrorLabel"));
    m_dataDirErrorLabel->setWordWrap(true);
    m_dataDirErrorLabel->setStyleSheet(conflictStyleSheet());
    m_dataDirErrorLabel->hide();
    layout->insertWidget(layout->count() - 1, m_dataDirErrorLabel);
    return scroll;
}

void DockSettingsDialog::applySkin(const render::SkinSpec& skin)
{
    // 皮肤在设置窗口打开期间被换掉时，重新套一次样式表，避免窗口还是旧配色
    setStyleSheet(panelStyleSheet(skin));
    m_style = uiStyleFromSkin(skin);
    if (m_tabs != nullptr)
    {
        m_tabs->setStyle(m_style);
    }
    for (PageHeader* header : m_headers)
    {
        if (header != nullptr)
        {
            header->setStyle(m_style);
        }
    }
}

void DockSettingsDialog::setAutoStartState(bool enabled, const QString& error)
{
    // 先同步副本：失败回滚后，下一次无关改动不能把没写成功的值原样再发出去
    m_settings.autoStart = enabled;
    if (m_autoStartBox != nullptr)
    {
        // 回填不能用正常的 toggled 路径：否则会再发一次 settingsEdited，和调用方的
        // 回滚互相打架（在错误提示里反复写注册表）
        const QSignalBlocker blocker(m_autoStartBox);
        m_autoStartBox->setChecked(enabled);
    }
    if (m_autoStartErrorLabel == nullptr)
    {
        return;
    }
    if (error.isEmpty())
    {
        m_autoStartErrorLabel->clear();
        m_autoStartErrorLabel->hide();
        return;
    }
    m_autoStartErrorLabel->setText(error);
    m_autoStartErrorLabel->show();
}

void DockSettingsDialog::notifyEdited()
{
    emit settingsEdited(m_settings);
}
}  // namespace my_dock::ui
