/**
 * @file   AppCenterDialog.cpp
 * @brief  应用中心对话框的实现。
 */
#include <QButtonGroup>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

#include "core/PathText.hpp"
#include "launcher/LaunchPadModel.hpp"
#include "ui/common/EmptyState.hpp"
#include "ui/common/MenuTheme.hpp"
#include "ui/common/PageHeader.hpp"
#include "ui/common/UiStyle.hpp"
#include "ui/dialogs/AppCenterDialog.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::ui
{
namespace
{
/// 内置目录条目：显示名、类型、目标（可为空）、图标资源。
struct BuiltinEntry
{
    const char* name;
    core::ItemClass itemClass;
    const char* target;
    const char* icon;
};

/**
 * @brief 内置目录（小部件应用 + 图标应用）。
 * @return 条目列表。
 * @note `target` 的含义由 `itemClass` 决定：Widget 是小部件类型名、App 是可执行文件名、
 * Url 是 URI、Power 是 win::powerActionKey() 的稳定动作键（target 为空表示弹电源菜单）。
 */
QList<BuiltinEntry> builtinEntries()
{
    return {
        {"时钟", core::ItemClass::Widget, "clock", ":/icons/app/clock.png"},
        {"日历", core::ItemClass::Widget, "calendar", ":/icons/app/calendar.png"},
        {"系统监控", core::ItemClass::Widget, "sysmon", ":/icons/app/cpu.png"},
        {"频谱", core::ItemClass::Widget, "spectrum", ":/icons/app/spectrum.png"},
        {"电池", core::ItemClass::Widget, "battery", ":/icons/app/battery.png"},
        {"待办", core::ItemClass::Widget, "todo", ":/icons/app/todo.png"},
        {"便签", core::ItemClass::Widget, "notes", ":/icons/app/note.png"},
        {"天气", core::ItemClass::Widget, "weather", ":/icons/app/weather.png"},
        // 列表菜单是「装着文件夹 / 网址 / 应用的容器」，不能借用文件夹图标：
        // 用户看到文件夹砖会以为它只能指向一个目录
        {"列表菜单", core::ItemClass::Folder, "", ":/icons/app/list-menu.png"},
        {"启动台", core::ItemClass::Launchpad, "", ":/icons/app/launchpad.png"},
        {"电源", core::ItemClass::Power, "", ":/icons/app/power.png"},
        {"回收站", core::ItemClass::Recycle, "shell:RecycleBinFolder", ":/icons/app/trash.png"},
        {"开始菜单", core::ItemClass::StartMenu, "", ":/icons/app/start-menu.png"},
        {"计算机", core::ItemClass::Url, "shell:MyComputerFolder", ":/icons/app/computer.png"},
        {"终端", core::ItemClass::App, "cmd.exe", ":/icons/app/terminal.png"},
        {"设置", core::ItemClass::Url, "ms-settings:", ":/icons/app/settings.png"},
        {"任务管理器", core::ItemClass::App, "taskmgr.exe", ":/icons/app/task-manager.png"},
        {"记事本", core::ItemClass::App, "notepad.exe", ":/icons/app/notepad.png"},
        {"分隔符", core::ItemClass::Separator, "", ":/icons/app/separator.png"},
        {"计算器", core::ItemClass::App, "calc.exe", ":/icons/app/calculator.png"},
        {"截图", core::ItemClass::App, "snippingtool.exe", ":/icons/app/screenshot.png"},
        {"锁定", core::ItemClass::Power, "lock", ":/icons/app/lock.png"},
        {"睡眠", core::ItemClass::Power, "sleep", ":/icons/app/sleep.png"},
        {"注销", core::ItemClass::Power, "signout", ":/icons/app/logout.png"},
        {"重启", core::ItemClass::Power, "restart", ":/icons/app/restart.png"},
        {"关机", core::ItemClass::Power, "shutdown", ":/icons/app/shutdown.png"},
    };
}

/**
 * @brief 生成条目 id。
 * @return 8 位 UUID 片段（与「自定义添加」一致）。
 */
QString makeId()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

/**
 * @brief 解析系统可执行文件路径。
 * @param name 可执行文件名（含 .exe）。
 * @return 绝对路径；找不到时返回原名，交给 ShellExecute 解析。
 */
QString resolveExecutable(const QString& name)
{
    const QString found = QStandardPaths::findExecutable(name);
    return found.isEmpty() ? name : core::toUserPath(found);
}

/**
 * @brief 补全网址协议头。
 * @param text 用户输入。
 * @return 带 scheme 的地址；空输入返回空串。
 */
QString normalizeUrl(const QString& text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
    {
        return {};
    }
    if (trimmed.contains(QStringLiteral("://")) || trimmed.startsWith(QStringLiteral("mailto:")))
    {
        return trimmed;
    }
    return QStringLiteral("https://") + trimmed;
}

/**
 * @brief 把 内置SVG 光栅化并染成面板文字色。
 * @param resource 资源路径。
 * @param tint 描边色。
 * @return 染色后的图标；解码失败返回空图标。
 */
QIcon tintedSvg(const QString& resource, const QColor& tint)
{
    // 玻璃砖图标（:/icons/app/*.png）自带配色，染色会把砖面与字形压成单色剪影
    if (resource.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive))
    {
        return QIcon(resource);
    }
    const QPixmap source(resource);
    if (source.isNull())
    {
        return {};
    }
    QPixmap pixmap = source.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap tinted(pixmap.size());
    tinted.fill(Qt::transparent);
    QPainter painter(&tinted);
    painter.drawPixmap(0, 0, pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(tinted.rect(), tint);
    painter.end();
    return QIcon(tinted);
}
/**
 * @brief 左侧页签对应的页面下标。
 *
 * @details 下标必须与构造函数里的 `tabs` 列表、`m_pages->addWidget()` 顺序一致。
 *          用具名枚举而不是字面量：以后插入一页时，不会静默把「切到系统应用页就刷新索引」
 *          挂到错误的页上（那类错误编译期与用例都看不出来）。
 */
enum class PageIndex : qint32
{
    Widgets = 0,  ///< 小部件应用
    Icons = 1,    ///< 图标应用
    System = 2,   ///< 系统应用
    Url = 3,      ///< 网址
};

/**
 * @brief 取页签下标的数值形式（QButtonGroup 的 id 是 qint32）。
 * @param page 页面枚举。
 * @return 对应下标。
 */
qint32 pageIndex(PageIndex page)
{
    return static_cast<qint32>(page);
}
}  // namespace

AppCenterDialog::AppCenterDialog(const render::SkinSpec& skin, QWidget* parent)
    : QDialog(parent), m_skin(skin)
{
    m_style = uiStyleFromSkin(skin);
    // 系统应用索引：解析快捷方式并按最终 exe 去重/过滤，必须在首次 rebuildIndex 之前注入
    m_model.setShortcutResolver(
        [](const QString& path)
        {
            return win::resolveShortcutTarget(path);
        });
    m_model.setIndexFilteringEnabled(true);
    setObjectName(QStringLiteral("mydockPanelDialog"));
    setWindowTitle(tr("应用中心"));
    setWindowFlag(Qt::FramelessWindowHint, true);
    // 从启动台打开时父窗口是全屏的启动台，普通 Dialog 会被它盖住：显式要求置顶
    setWindowFlag(Qt::WindowStaysOnTopHint, true);
    setAttribute(Qt::WA_TranslucentBackground);
    setMinimumSize(760, 540);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    root->addWidget(panel);

    auto* panelLayout = new QHBoxLayout(panel);
    panelLayout->setContentsMargins(16, 16, 16, 16);
    panelLayout->setSpacing(16);

    // ---- 左侧页签 ----
    auto* side = new QVBoxLayout();
    side->setSpacing(6);
    auto* title = new QLabel(tr("应用中心"), panel);
    title->setObjectName(QStringLiteral("title"));
    side->addWidget(title);
    side->addSpacing(8);

    auto* group = new QButtonGroup(this);
    group->setExclusive(true);
    const QStringList tabs = {tr("小部件应用"), tr("图标应用"), tr("系统应用"), tr("网址")};
    for (qint32 index = 0; index < tabs.size(); ++index)
    {
        auto* button = new QToolButton(panel);
        button->setText(tabs.at(index));
        button->setCheckable(true);
        button->setAutoRaise(true);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setCursor(Qt::PointingHandCursor);
        group->addButton(button, index);
        side->addWidget(button);
    }
    side->addStretch(1);
    auto* closeButton = new QPushButton(tr("关闭"), panel);
    closeButton->setObjectName(QStringLiteral("primary"));
    closeButton->setCursor(Qt::PointingHandCursor);
    closeButton->setAutoDefault(false);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    side->addWidget(closeButton);
    panelLayout->addLayout(side);

    // ---- 右侧页面 ----
    // 顺序必须与上面的 tabs、下面的 PageIndex 一致
    m_pages = new QStackedWidget(panel);
    m_pages->addWidget(makeBuiltinPage(true));
    m_pages->addWidget(makeBuiltinPage(false));
    m_pages->addWidget(makeSystemPage());
    m_pages->addWidget(makeUrlPage());
    Q_ASSERT(m_pages->count() == tabs.size());
    panelLayout->addWidget(m_pages, 1);

    connect(group, &QButtonGroup::idClicked, this,
            [this](qint32 id)
            {
                m_pages->setCurrentIndex(id);
                if (id == pageIndex(PageIndex::System))
                {
                    reloadSystemApps(m_systemQuery != nullptr ? m_systemQuery->text() : QString());
                }
            });
    if (QAbstractButton* first = group->button(0))
    {
        first->setChecked(true);
    }

    applySkin(skin);
}

void AppCenterDialog::mousePressEvent(QMouseEvent* event)
{
    // 无标题栏：左键按在面板空白处即开始拖整窗；按钮 / 列表自己会消费掉按下事件
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = true;
        m_dragOffset = event->globalPosition().toPoint() - frameGeometry().topLeft();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void AppCenterDialog::mouseMoveEvent(QMouseEvent* event)
{
    if (m_dragging && (event->buttons() & Qt::LeftButton) != 0)
    {
        move(event->globalPosition().toPoint() - m_dragOffset);
        event->accept();
        return;
    }
    QDialog::mouseMoveEvent(event);
}

void AppCenterDialog::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
    {
        m_dragging = false;
    }
    QDialog::mouseReleaseEvent(event);
}

void AppCenterDialog::applySkin(const render::SkinSpec& skin)
{
    m_skin = skin;
    setStyleSheet(panelStyleSheet(skin));
    // 内置图标是构建时按旧皮肤文字色光栅化的：换肤后必须重染色，
    // 否则面板换了、图标还是旧描边色
    const QColor tint = menuTextColor(skin);
    for (auto it = m_builtinButtons.cbegin(); it != m_builtinButtons.cend(); ++it)
    {
        it.key()->setIcon(tintedSvg(it.value(), tint));
    }
    m_style = uiStyleFromSkin(skin);
    for (PageHeader* header : m_headers)
    {
        if (header != nullptr)
        {
            header->setStyle(m_style);
        }
    }
    if (m_systemEmpty != nullptr)
    {
        m_systemEmpty->setStyle(m_style);
    }
}

QWidget* AppCenterDialog::makeBuiltinPage(bool widgetsOnly)
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* header = new PageHeader(page);
    header->setStyle(m_style);
    header->setTitle(widgetsOnly ? tr("小部件应用") : tr("图标应用"));
    header->setSubtitle(widgetsOnly ? tr("选中后直接在桌面创建小部件，不加入 Dock")
                                    : tr("选中后在 Dock 上新增一个图标"));
    m_headers.append(header);
    layout->addWidget(header);
    auto* grid = new QGridLayout();
    grid->setSpacing(12);
    const QColor tint = menuTextColor(m_skin);
    qint32 column = 0;
    qint32 row = 0;
    for (const BuiltinEntry& entry : builtinEntries())
    {
        // 小部件应用与图标应用分两页展示：分类只由条目类型决定，不另立一张清单
        const bool isWidget = entry.itemClass == core::ItemClass::Widget;
        if (isWidget != widgetsOnly)
        {
            continue;
        }
        auto* button = new QToolButton(page);
        button->setText(QString::fromUtf8(entry.name));
        button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        button->setIconSize(QSize(48, 48));
        button->setIcon(tintedSvg(QString::fromLatin1(entry.icon), tint));
        m_builtinButtons.insert(button, QString::fromLatin1(entry.icon));
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumSize(136, 112);
        const QString name = QString::fromUtf8(entry.name);
        const core::ItemClass itemClass = entry.itemClass;
        const QString target = QString::fromLatin1(entry.target);
        const QString icon = QString::fromLatin1(entry.icon);
        connect(button, &QToolButton::clicked, this,
                [this, name, itemClass, target, icon]()
                {
                    addBuiltin(name, itemClass, target, icon);
                });
        grid->addWidget(button, row, column);
        if (++column == 4)
        {
            column = 0;
            ++row;
        }
    }
    layout->addLayout(grid);
    layout->addStretch(1);

    // 18 个条目在 150% 缩放的 1080p 上会超出面板高度：包一层滚动区，
    // 否则最下面一行（重启 / 关机）点不到也滚不到
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(page);
    return scroll;
}

QWidget* AppCenterDialog::makeSystemPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* header = new PageHeader(page);
    header->setStyle(m_style);
    header->setTitle(tr("系统应用"));
    header->setSubtitle(tr("来自开始菜单与 PATH，双击添加到 Dock"));
    m_headers.append(header);
    layout->addWidget(header);

    auto* refreshRow = new QHBoxLayout();
    refreshRow->setSpacing(8);
    auto* refreshButton = new QPushButton(tr("刷新"), page);
    refreshButton->setAutoDefault(false);
    refreshButton->setCursor(Qt::PointingHandCursor);
    connect(refreshButton, &QPushButton::clicked, this,
            [this]()
            {
                m_indexBuilt = false;
                reloadSystemApps(m_systemQuery != nullptr ? m_systemQuery->text() : QString());
            });
    refreshRow->addWidget(refreshButton);
    refreshRow->addStretch(1);
    layout->addLayout(refreshRow);

    m_systemQuery = new QLineEdit(page);
    m_systemQuery->setPlaceholderText(tr("搜索开始菜单 / PATH 中的应用"));
    m_systemQuery->setClearButtonEnabled(true);
    connect(m_systemQuery, &QLineEdit::textChanged, this,
            [this](const QString& text)
            {
                reloadSystemApps(text);
            });
    layout->addWidget(m_systemQuery);

    m_systemList = new QListWidget(page);
    m_systemList->setViewMode(QListView::IconMode);
    m_systemList->setIconSize(QSize(40, 40));
    m_systemList->setGridSize(QSize(136, 100));
    m_systemList->setResizeMode(QListView::Adjust);
    m_systemList->setMovement(QListView::Static);
    m_systemList->setWordWrap(true);
    m_systemList->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(m_systemList, 1);

    m_systemEmpty = new EmptyState(page);
    m_systemEmpty->setStyle(m_style);
    m_systemEmpty->setIcon(QIcon(QStringLiteral(":/icons/app/app-center.png")));
    m_systemEmpty->setTitle(tr("没有找到应用"));
    m_systemEmpty->setActionText(tr("刷新索引"));
    connect(m_systemEmpty, &EmptyState::actionTriggered, this,
            [this]()
            {
                m_indexBuilt = false;
                reloadSystemApps(m_systemQuery != nullptr ? m_systemQuery->text() : QString());
            });
    m_systemEmpty->hide();
    layout->addWidget(m_systemEmpty, 1);

    // 双击（或回车）添加：条目目标存在 Qt::UserRole，避免每项各连一次信号
    connect(m_systemList, &QListWidget::itemActivated, this,
            [this](QListWidgetItem* activated)
            {
                if (activated == nullptr)
                {
                    return;
                }
                const QString target = activated->data(Qt::UserRole).toString();
                if (target.isEmpty())
                {
                    // 「索引扫描失败」这类占位行没有目标：不能添加成一条死图标
                    return;
                }
                core::DockItem item;
                item.id = makeId();
                item.name = activated->text();
                item.target = target;
                item.itemClass = core::ItemClass::App;
                emit itemChosen(item);
            });
    return page;
}

QWidget* AppCenterDialog::makeUrlPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* header = new PageHeader(page);
    header->setStyle(m_style);
    header->setTitle(tr("网址"));
    header->setSubtitle(tr("名称 + 地址，添加后出现在 Dock 上"));
    m_headers.append(header);
    layout->addWidget(header);

    auto* row = new QHBoxLayout();
    row->setSpacing(8);
    m_urlName = new QLineEdit(page);
    m_urlName->setPlaceholderText(tr("名称"));
    m_urlTarget = new QLineEdit(page);
    m_urlTarget->setPlaceholderText(tr("网址，例如 https://www.example.com"));
    auto* addButton = new QPushButton(tr("添加"), page);
    addButton->setObjectName(QStringLiteral("primary"));
    addButton->setCursor(Qt::PointingHandCursor);
    addButton->setAutoDefault(false);
    row->addWidget(m_urlName, 1);
    row->addWidget(m_urlTarget, 2);
    row->addWidget(addButton, 0);
    layout->addLayout(row);

    auto* hint = new QLabel(tr("只需填写名称与网址；添加后会作为网址图标出现在 dock 上。"), page);
    hint->setObjectName(QStringLiteral("hint"));
    layout->addWidget(hint);
    layout->addStretch(1);

    connect(addButton, &QPushButton::clicked, this,
            [this]()
            {
                const QString name = m_urlName->text().trimmed();
                const QString target = normalizeUrl(m_urlTarget->text());
                if (name.isEmpty() || target.isEmpty())
                {
                    return;
                }
                core::DockItem item;
                item.id = makeId();
                item.name = name;
                item.target = target;
                item.itemClass = core::ItemClass::Url;
                item.iconPath = QStringLiteral(":/icons/ui/link.svg");
                emit itemChosen(item);
                m_urlName->clear();
                m_urlTarget->clear();
                m_urlName->setFocus();
            });
    return page;
}

void AppCenterDialog::refreshSystemApps()
{
    m_indexBuilt = false;
    reloadSystemApps(m_systemQuery != nullptr ? m_systemQuery->text() : QString());
}

void AppCenterDialog::reloadSystemApps(const QString& query)
{
    if (m_systemList == nullptr)
    {
        return;
    }
    m_systemList->clear();
    QString error;
    if (!m_indexBuilt)
    {
        // 只在首次进入 / 显式刷新时扫描：输入框的每次 textChanged 只做内存过滤
        if (m_model.rebuildIndex(&error))
        {
            m_indexBuilt = true;
        }
        else
        {
            m_systemList->addItem(
                new QListWidgetItem(tr("索引扫描失败：%1").arg(error), m_systemList));
            return;
        }
    }
    for (const launcher::LaunchEntry& entry : m_model.filter(query))
    {
        auto* listItem = new QListWidgetItem(entry.name, m_systemList);
        listItem->setData(Qt::UserRole, entry.target);
        listItem->setToolTip(entry.target);
        // 图标用与 dock 同一套解析（shell 图标），不做染色：系统应用本身是彩色的
        const QPixmap pixmap = m_iconLoader.pixmap(entry.target, entry.iconPath, 32,
                                                   devicePixelRatioF(), core::ItemClass::App);
        if (!pixmap.isNull())
        {
            listItem->setIcon(QIcon(pixmap));
        }
    }
    const bool empty = m_systemList->count() == 0;
    m_systemList->setVisible(!empty);
    if (m_systemEmpty != nullptr)
    {
        m_systemEmpty->setDescription(query.isEmpty()
                                          ? tr("开始菜单与 PATH 里没有可添加的应用")
                                          : tr("没有匹配「%1」的应用，换个关键词试试").arg(query));
        m_systemEmpty->setVisible(empty);
    }
    if (!empty)
    {
        m_systemList->setCurrentRow(0);
    }
}

void AppCenterDialog::addBuiltin(const QString& name, core::ItemClass itemClass,
                                 const QString& target, const QString& iconResource)
{
    // 小部件不是 dock 图标：它的落点是桌面窗口，交给调用方直接创建实例
    if (itemClass == core::ItemClass::Widget)
    {
        emit widgetChosen(target);
        return;
    }

    core::DockItem item;
    item.id = makeId();
    item.name = name;
    item.itemClass = itemClass;
    item.iconPath = iconResource;
    item.target = target;
    if (itemClass == core::ItemClass::App && !target.isEmpty())
    {
        item.target = resolveExecutable(target);
    }
    emit itemChosen(item);
}
}  // namespace my_dock::ui
