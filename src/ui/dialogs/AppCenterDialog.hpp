/**
 * @file   AppCenterDialog.hpp
 * @brief  应用中心：把小部件添加到桌面，把内置图标、系统应用与网址添加到 dock。
 *
 * @details 左侧四页（小部件应用 / 图标应用 / 系统应用 / 网址），右侧按页展示可添加的条目：
 *          - 小部件应用：8 个内置小部件，选中后**直接在桌面创建窗口**，不加入 Dock
 *            （经 `widgetChosen()` 交给调用方，dock 只负责转给宿主）；
 *          - 图标应用：列表菜单、启动台、电源、回收站、开始菜单、分隔符、计算器、截图；
 *          - 系统应用：复用启动台索引（开始菜单 / PATH）扫描结果；
 *          - 网址：只填名称与地址，不做分类浏览。
 *          图标类条目经 `itemChosen()` 交给调用方写入配置，对话框保持打开，
 *          方便连续添加多个图标。
 */
#ifndef MY_DOCK_UI_APPCENTERDIALOG_HPP
#define MY_DOCK_UI_APPCENTERDIALOG_HPP

#include <QDialog>
#include <QHash>
#include <QList>
#include <QPoint>

#include "core/DockItem.hpp"
#include "launcher/LaunchPadModel.hpp"
#include "render/Skin.hpp"
#include "ui/common/UiStyle.hpp"
#include "win/shell/IconLoader.hpp"

class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QToolButton;

namespace my_dock::ui
{
class EmptyState;
class PageHeader;

/**
 * @brief 应用中心对话框。
 */
class AppCenterDialog final : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造应用中心。
     * @param skin 当前皮肤（决定面板配色）。
     * @param parent 父窗口。
     */
    explicit AppCenterDialog(const render::SkinSpec& skin, QWidget* parent = nullptr);

    /**
     * @brief 重新套用皮肤样式（对话框打开期间换肤时调用）。
     * @param skin 新皮肤。
     */
    void applySkin(const render::SkinSpec& skin);

signals:
    /**
     * @brief 用户选定了一个要添加到 dock 的条目。
     * @param item 已填好类型、目标与图标的条目（id 由这里生成）。
     * @note 只对图标类条目发出；小部件走 `widgetChosen()`，落点在桌面而不是 dock。
     */
    void itemChosen(const my_dock::core::DockItem& item);

    /**
     * @brief 用户选定了一个要放到桌面的小部件。
     * @param widgetType 小部件类型标识（与 `WidgetInstance::type` 同一套字符串）。
     * @note 调用方负责创建实例；已经存在同类型实例时应让它显示，而不是再建一个。
     */
    void widgetChosen(const QString& widgetType);

protected:
    /**
     * @brief 记下拖动起点：面板没有标题栏，按在空白处拖动整窗。
     * @param event 鼠标按下事件。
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
     * @brief 建内置条目页（小部件应用 / 图标应用共用一套格子布局）。
     * @param widgetsOnly true 只列 `ItemClass::Widget`，false 只列其余内置条目。
     * @return 页面控件。
     */
    QWidget* makeBuiltinPage(bool widgetsOnly);

    /**
     * @brief 建系统应用页（索引扫描 + 搜索）。
     * @return 页面控件。
     */
    QWidget* makeSystemPage();

    /**
     * @brief 建网址页（名称 + 地址 + 添加）。
     * @return 页面控件。
     */
    QWidget* makeUrlPage();

    /**
     * @brief 重新扫描系统应用索引（保持当前关键词），供「刷新」按钮与空态共用。
     */
    void refreshSystemApps();

    /**
     * @brief 刷新系统应用列表。
     * @param query 过滤关键字（空表示全部）。
     */
    void reloadSystemApps(const QString& query = QString());

    /**
     * @brief 把内置目录条目加进 dock。
     * @param name 条目显示名。
     * @param itemClass 条目类型。
     * @param target 启动目标（可为空）。
     * @param iconResource 内置图标资源路径。
     */
    void addBuiltin(const QString& name, core::ItemClass itemClass, const QString& target,
                    const QString& iconResource);

    bool m_dragging{false};                         ///< 是否正在拖动窗口
    QPoint m_dragOffset;                            ///< 拖动起点相对窗口左上角的偏移
    UiStyle m_style;                                ///< 由皮肤派生的窗口令牌
    QList<PageHeader*> m_headers;                   ///< 各页页头，换肤时统一刷新
    EmptyState* m_systemEmpty{nullptr};             ///< 系统应用无结果时的空态
    render::SkinSpec m_skin;                        ///< 当前皮肤（决定面板与图标描边色）
    win::IconLoader m_iconLoader;                   ///< 系统应用列表的 shell 图标（不做染色）
    launcher::LaunchPadModel m_model;               ///< 系统应用索引（复用启动台的扫描结果）
    QHash<QToolButton*, QString> m_builtinButtons;  ///< 内置按钮 → 图标资源（换肤重染色）
    bool m_indexBuilt{false};  ///< 系统应用索引是否已扫描（输入时只过滤，不重扫）
    QStackedWidget* m_pages{nullptr};
    QListWidget* m_systemList{nullptr};
    QLineEdit* m_systemQuery{nullptr};
    QLineEdit* m_urlName{nullptr};
    QLineEdit* m_urlTarget{nullptr};
};
}  // namespace my_dock::ui

#endif  // MY_DOCK_UI_APPCENTERDIALOG_HPP
