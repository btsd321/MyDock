/**
 * @file   TodoWidget.hpp
 * @brief  待办小部件：列表增删改、勾选、1 秒防抖落盘与条数 / 长度上限。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `todo` 一行：列表每条一个勾选框 + 正文，「+」新增、
 * 点击勾选、尾部「×」删除、回车确认；正文上限 `kTodoMaxItems`（200）条、每条
 * `kTodoMaxTextLength`（500）字符，两个上限都在**输入时**生效（超长截断、超条数禁用新增）。
 *
 * 本文件把「数据」与「界面」拆成两层：
 * - `TodoModel` / `clampTodoText` 是**纯逻辑**：JSON 往返、增删改、上限判定，不碰 QWidget、
 *   不碰文件，因此可以在无 GUI 的用例里直接断言（`tests/widgets/todo-widget/`）；
 * - `TodoWidget` 只负责绘制、命中测试与落盘时机。数据一律走 `ctx->storage()`
 *   （`widget-data/<id>.json`），连续编辑用 `ctx->setTimeout(1000, …)` 合并写入，
 *   `onDispose()` 里强制 `flush()`。
 *
 * 编辑交互采用「输入态用子控件、展示态自绘」：平时整个面板由 `paintContent()` 自绘，
 * 点「+」时才显示一个 `QLineEdit` 子控件收正文，回车提交、Esc 取消。这样
 * `paintContent()` 的绘制路径里没有 IO、没有子控件布局，符合契约 §6 的性能约束。
 *
 * @note
 * - 构造只做成员初始化与 `setContext()`；读盘发生在 `applySettings()`（宿主绑定上下文时
 *   调用一次），绘制路径里不碰存储。
 * - `write()` 返回 false（内容超过 `kWidgetStorageMaxBytes`）时不会静默丢数据：窗口底部
 *   会显示一行「保存失败」提示，3 秒后自动消失，同时经 `ctx->log()` 记一条 warning。
 * - 文件缺失、损坏、字段类型不对都按「空列表」处理（`TodoModel::fromJson()` 逐项兜底），
 *   不让一个坏文件把小部件卡死。
 *
 * @warning `paintContent()` 每帧调用：禁止 IO、禁止创建 QPixmap / QFontMetrics。
 *          字体与颜色都在 `onSkinChanged()` / `updateCachedStyle()` 里预先算好。
 */

#pragma once

#include <QFont>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"

class QLineEdit;
class QWheelEvent;
class QEvent;
class QObject;

namespace my_dock::widgets
{
/// 待办数据文件的版本号；字段结构变化时递增。
inline constexpr qint32 kTodoStoreVersion = 1;

/// 待办列表的行高（逻辑像素，scale = 100）。
inline constexpr qint32 kTodoRowHeight = 24;

/// 待办底部工具栏（「+」、计数与提示）的高度（逻辑像素，scale = 100）。
inline constexpr qint32 kTodoToolbarHeight = 26;

/// 保存失败提示的显示时长（毫秒）。
inline constexpr qint32 kTodoStatusVisibleMs = 3000;

/// 勾选框边长（逻辑像素，scale = 100）。
inline constexpr qint32 kTodoCheckBoxSize = 14;

/// 行内元素之间的间距（逻辑像素，scale = 100）。
inline constexpr qint32 kTodoRowGap = 6;

/// 勾选框与「×」的内缩（逻辑像素，scale = 100）。
inline constexpr qint32 kTodoRowInset = 4;

/**
 * @brief 按缩放档位折算一个逻辑像素值。
 * @param logical 逻辑像素值（scale = 100）。
 * @param scalePercent 缩放档位（50–200）。
 * @return 折算后的像素值，至少 1。
 * @note 布局与绘制共用同一个折算口径，避免「画的位置」与「点的位置」差一两个像素。
 */
inline qint32 todoScaled(qint32 logical, qint32 scalePercent)
{
    const qint32 percent = qMax(scalePercent, kMinWidgetScale);
    return qMax(1, qRound(static_cast<qreal>(logical) * static_cast<qreal>(percent) / 100.0));
}

/**
 * @brief 一条待办。
 */
struct TodoItem
{
    QString text;       ///< 正文（已截断到 `kTodoMaxTextLength`，去掉首尾空白）
    bool done{false};   ///< 是否已完成
    QString createdAt;  ///< 创建时刻（ISO-8601 文本，空串表示未记录）
};

/**
 * @brief 按 `kTodoMaxTextLength` 截断待办正文并去掉首尾空白。
 * @param text 原始输入。
 * @return 处理后的正文；空白输入返回空串。
 * @note 截断按 UTF-16 码元计（与 `QLineEdit::maxLength` 的口径一致），
 *       500 个中文或 500 个西文字符都算 500。
 */
QString clampTodoText(QStringView text);
/**
 * @brief 待办列表的纯逻辑模型：增删改、上限与 JSON 往返。
 *
 * @details
 * 所有入口都做边界检查：下标越界、正文为空、超过 `kTodoMaxItems` 时返回 false 并保持
 * 内容不变，调用方据此提示用户，不需要自己再判一遍上限。
 *
 * @note 数据结构对应 `widget-data/<instanceId>.json`：
 * @code
 * {"version":1,"items":[{"text":"写周报","done":false,"createdAt":"2026-11-20T10:00:00"}]}
 * @endcode
 */
struct TodoModel
{
    QList<TodoItem> items;  ///< 待办条目，顺序即显示顺序

    /**
     * @brief 从数据文件内容还原列表。
     * @param object 文件解析出的 JSON 对象。
     * @return 还原后的模型；缺失 / 损坏 / 类型不对的条目被丢弃，`text` 为空也丢弃。
     * @note 外部改过的文件可能超过上限：只保留前 `kTodoMaxItems` 条。
     */
    static TodoModel fromJson(const QJsonObject& object)
    {
        TodoModel model;
        const QJsonArray array = object.value(QStringLiteral("items")).toArray();
        for (const QJsonValue& value : array)
        {
            if (!value.isObject())
            {
                continue;  // 结构不对的条目直接跳过，不让一个坏元素毁掉整张列表
            }
            const QJsonObject entry = value.toObject();
            const QString text = clampTodoText(entry.value(QStringLiteral("text")).toString());
            if (text.isEmpty())
            {
                continue;  // 空正文没有意义
            }
            TodoItem item;
            item.text = text;
            item.done = entry.value(QStringLiteral("done")).toBool(false);
            item.createdAt = entry.value(QStringLiteral("createdAt")).toString();
            model.items.append(item);
            if (model.isFull())
            {
                break;  // 外部改过的文件可能超上限：只保留前 kTodoMaxItems 条
            }
        }
        return model;
    }

    /**
     * @brief 序列化为数据文件内容。
     * @return `{"version":1,"items":[...]}`。
     */
    QJsonObject toJson() const
    {
        QJsonArray array;
        for (const TodoItem& item : items)
        {
            QJsonObject entry;
            entry.insert(QStringLiteral("text"), item.text);
            entry.insert(QStringLiteral("done"), item.done);
            if (!item.createdAt.isEmpty())
            {
                entry.insert(QStringLiteral("createdAt"), item.createdAt);
            }
            array.append(entry);
        }
        QJsonObject object;
        object.insert(QStringLiteral("version"), kTodoStoreVersion);
        object.insert(QStringLiteral("items"), array);
        return object;
    }

    /**
     * @brief 追加一条待办。
     * @param text 正文；首尾空白会被去掉、超长会截断。
     * @param createdAt 创建时刻文本；空串表示不记录。
     * @return 追加成功返回 true；正文为空或已满 `kTodoMaxItems` 条返回 false。
     */
    bool add(QStringView text, QStringView createdAt)
    {
        if (isFull())
        {
            return false;
        }
        const QString trimmed = clampTodoText(text);
        if (trimmed.isEmpty())
        {
            return false;
        }
        TodoItem item;
        item.text = trimmed;
        item.done = false;
        item.createdAt = createdAt.toString();
        items.append(item);
        return true;
    }

    /**
     * @brief 切换完成状态。
     * @param index 条目下标。
     * @return 下标有效返回 true。
     */
    bool toggle(qsizetype index)
    {
        if (index < 0 || index >= items.size())
        {
            return false;
        }
        items[index].done = !items[index].done;
        return true;
    }

    /**
     * @brief 删除一条待办。
     * @param index 条目下标。
     * @return 下标有效返回 true。
     */
    bool removeAt(qsizetype index)
    {
        if (index < 0 || index >= items.size())
        {
            return false;
        }
        items.removeAt(index);
        return true;
    }

    /**
     * @brief 改写一条待办的正文。
     * @param index 条目下标。
     * @param text 新正文；同样会截断与去空白。
     * @return 下标有效且正文非空返回 true。
     */
    bool setText(qsizetype index, QStringView text)
    {
        if (index < 0 || index >= items.size())
        {
            return false;
        }
        const QString trimmed = clampTodoText(text);
        if (trimmed.isEmpty())
        {
            return false;
        }
        items[index].text = trimmed;
        return true;
    }

    /// @brief 是否已达条数上限（此时「+」不可用）。
    bool isFull() const
    {
        return items.size() >= kTodoMaxItems;
    }

    /// @brief 是否没有条目（界面据此显示空列表提示）。
    bool isEmpty() const
    {
        return items.isEmpty();
    }
};

/**
 * @brief 待办内容区的布局结果。
 */
struct TodoLayout
{
    qint32 rowHeight{0};       ///< 行高（已按缩放档位折算）
    qint32 toolbarHeight{0};   ///< 底部工具栏高度（已按缩放档位折算）
    qsizetype visibleRows{0};  ///< 列表区一次能显示的行数
    QRect listRect;            ///< 列表区
    QRect toolbarRect;         ///< 底部工具栏
    QRect addButtonRect;       ///< 「+」按钮
};

/**
 * @brief 按内容区与缩放档位算待办布局。
 * @param content 内容区矩形（`contentRect()`，窗口坐标）。
 * @param scalePercent 缩放档位（50–200）。
 * @return 布局结果；内容区过小时行数为 0。返回的矩形与 `content` **同一坐标系**。
 * @note 纯算术，`paintContent()` 与命中测试共用同一份结果，绘制与点击不会错位。
 *       `onClicked()` 收到的是内容区相对坐标，命中前要先加上 `contentRect().topLeft()`。
 */
inline TodoLayout computeTodoLayout(const QRect& content, qint32 scalePercent)
{
    TodoLayout layout;
    layout.rowHeight = todoScaled(kTodoRowHeight, scalePercent);
    layout.toolbarHeight = todoScaled(kTodoToolbarHeight, scalePercent);

    const qint32 toolbarTop = content.bottom() - layout.toolbarHeight + 1;
    layout.toolbarRect = QRect(content.left(), toolbarTop, content.width(), layout.toolbarHeight);
    // 列表区 = 内容区减去底部工具栏；内容区过小时可能是负高度，按 0 处理
    const qint32 listHeight = qMax(0, toolbarTop - content.top());
    layout.listRect = QRect(content.left(), content.top(), content.width(), listHeight);
    layout.visibleRows = listHeight / layout.rowHeight;

    const qint32 buttonSize =
        qMax(todoScaled(kTodoRowGap * 2, scalePercent), layout.toolbarHeight - 4);
    const qint32 buttonTop = layout.toolbarRect.top() + (layout.toolbarHeight - buttonSize) / 2;
    layout.addButtonRect = QRect(content.left(), buttonTop, buttonSize, buttonSize);
    return layout;
}

/**
 * @brief 第 `visibleIndex` 行（相对可见区顶部）的矩形。
 * @param layout 布局。
 * @param visibleIndex 可见区内的行号，从 0 开始。
 * @return 行矩形；超出可见行数时返回空矩形。
 */
inline QRect todoRowRect(const TodoLayout& layout, qsizetype visibleIndex)
{
    if (visibleIndex < 0 || visibleIndex >= layout.visibleRows)
    {
        return QRect();
    }
    const QRect row(layout.listRect.left(),
                    layout.listRect.top() + static_cast<qint32>(visibleIndex) * layout.rowHeight,
                    layout.listRect.width(), layout.rowHeight);
    return row.intersected(layout.listRect);
}

/**
 * @brief 行内勾选框的矩形。
 * @param row 行矩形。
 * @return 居中的方形区域。
 */
inline QRect todoCheckRect(const QRect& row)
{
    if (row.isEmpty())
    {
        return QRect();
    }
    const qint32 inset = qMax(kTodoRowInset, row.height() / 6);
    const qint32 size = qMin(qMax(kTodoCheckBoxSize, row.height() - 2 * inset), row.height());
    return QRect(row.left() + inset, row.top() + (row.height() - size) / 2, size, size);
}

/**
 * @brief 行内「×」删除按钮的矩形。
 * @param row 行矩形。
 * @return 靠右的方形区域。
 */
inline QRect todoDeleteRect(const QRect& row)
{
    if (row.isEmpty())
    {
        return QRect();
    }
    const qint32 inset = qMax(kTodoRowInset, row.height() / 6);
    const qint32 size = qMin(qMax(kTodoCheckBoxSize, row.height() - 2 * inset), row.height());
    return QRect(row.right() - inset - size + 1, row.top() + (row.height() - size) / 2, size, size);
}

/**
 * @brief 待办小部件窗口。
 *
 * @details 继承 `WidgetWindow` 只为复用契约 §6 的窗口约定（置底、拖动、锁定穿透、缩放、
 * 皮肤折算），绘制与交互全部在本类里。
 */
class TodoWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造并绑定上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口。
     */
    explicit TodoWidget(WidgetContext* context);

    /**
     * @brief 工厂创建函数（`WidgetRegistrar` 用）。
     * @param context 宿主上下文。
     * @return 堆上的窗口，所有权交给宿主。
     */
    static WidgetWindow* create(WidgetContext* context);

    /// @brief 当前条目数（诊断与用例断言用）。
    qsizetype itemCount() const;

    /// @brief 当前模型（只读，用例断言用）。
    const TodoModel& model() const;

    /// @brief 输入态是否打开（`QLineEdit` 是否可见）。
    bool isInputActive() const;

    /// @brief 底部提示文本；空串表示没有提示。
    QString statusText() const;

protected:
    void paintContent(QPainter& painter, const QRect& contentRect) override;
    void onClicked(const QPoint& contentPos) override;
    void applySettings(const QJsonObject& settings) override;
    void onSkinChanged(const render::SkinSpec& skin) override;
    void onDispose() override;
    void wheelEvent(QWheelEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /**
     * @brief 从 `widget-data/<id>.json` 读一次列表（只在首次绑定上下文时调用）。
     */
    void loadFromStorage();

    /**
     * @brief 按 1 秒防抖排一次写入；已有待写内容时只重排定时器。
     */
    void scheduleWrite();

    /**
     * @brief 立即把模型写回存储，并处理 `write() == false`。
     */
    void flushStorage();

    /**
     * @brief 显示一行底部提示，`kTodoStatusVisibleMs` 后自动清除。
     * @param text 提示文本；空串表示立即清除。
     */
    void showStatus(QStringView text);

    /**
     * @brief 打开输入态：显示 `QLineEdit`、清空并聚焦。
     */
    void beginInput();

    /**
     * @brief 结束输入态。
     * @param commit true 表示把输入内容作为新条目提交；false 表示丢弃。
     */
    void finishInput(bool commit);

    /**
     * @brief 按当前布局与缩放档位摆放 `QLineEdit`。
     */
    void updateInputGeometry();

    /**
     * @brief 按当前皮肤与缩放档位刷新缓存字体与输入框样式（绘制路径之外调用）。
     */
    void updateCachedStyle();

    /**
     * @brief 把滚动偏移夹到合法范围（条目数或可见行数变化后调用）。
     */
    void clampScroll();

    /// 待办模型（内存视图，落盘时才序列化）
    TodoModel m_model;
    /// 是否已经从存储读过一次
    bool m_loaded{false};
    /// 是否还有未落盘的改动
    bool m_dirty{false};
    /// 防抖定时器句柄；0 表示没有排定的写入
    WidgetTimerId m_writeTimer{0};
    /// 提示定时器句柄；0 表示没有排定的清除
    WidgetTimerId m_statusTimer{0};
    /// 底部提示文本
    QString m_statusText;
    /// 列表滚动偏移（第一个可见条目的下标）
    qsizetype m_scroll{0};
    /// 输入态子控件；首次点「+」时创建
    QLineEdit* m_input{nullptr};
    /// 正文字体（已按档位折算）
    QFont m_itemFont;
    /// 提示与计数用的较小字体
    QFont m_hintFont;
};
}  // namespace my_dock::widgets
