/**
 * @file   TodoWidget.cpp
 * @brief  待办小部件实现：纯逻辑模型、自绘列表、输入态子控件与防抖落盘。
 *
 * @details
 * 文件分成两段：
 * - **纯逻辑**（`TodoModel` / `clampTodoText` / 布局与命中测试）：不依赖 QWidget 与 IO，
 *   用例可以直接喂 JSON、断言上限与往返结果；
 * - **窗口**（`TodoWidget`）：只在 `applySettings()` 里读一次存储，之后的内存模型是唯一事实，
 *   每次改动经 1 秒防抖写回，`onDispose()` 强制 flush。
 *
 * @note 日志一律经 `ctx->log()`（分类 `mydock.widgets.todo`），本文件不定义自己的
 *       `QLoggingCategory`，避免出现两套分类名。
 *
 * @warning 绘制路径（`paintContent()`）里禁止 IO 与新建字体：字体与颜色都在
 *          `updateCachedStyle()` 里按皮肤与缩放档位预先算好。
 */
#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QEvent>
#include <QFont>
#include <QJsonArray>
#include <QJsonValue>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QString>
#include <QStringView>
#include <QWheelEvent>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/TodoWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

namespace my_dock::widgets
{
namespace
{
/// 空列表提示的文案。
QString emptyHintText()
{
    return QCoreApplication::translate("my_dock::widgets::TodoWidget", "没有待办，点击 + 添加");
}
}  // namespace

QString clampTodoText(QStringView text)
{
    QString result = text.toString().trimmed();
    // 截断按 UTF-16 码元计：与 QLineEdit::maxLength 的口径一致，输入时与落盘后都成立。
    if (result.size() > kTodoMaxTextLength)
    {
        result.truncate(kTodoMaxTextLength);
    }
    return result;
}

TodoWidget::TodoWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    // 构造不做 IO：读盘在 applySettings()（setContext 会立即调用一次）里完成
    setContext(context);
}

WidgetWindow* TodoWidget::create(WidgetContext* context)
{
    return new TodoWidget(context);
}

qsizetype TodoWidget::itemCount() const
{
    return m_model.items.size();
}

const TodoModel& TodoWidget::model() const
{
    return m_model;
}

bool TodoWidget::isInputActive() const
{
    // 用 isHidden() 而不是 isVisible()：父窗口没显示时 isVisible() 恒为 false，
    // 那样输入态在无头用例里永远判成「没打开」。
    return m_input != nullptr && !m_input->isHidden();
}

QString TodoWidget::statusText() const
{
    return m_statusText;
}

void TodoWidget::applySettings(const QJsonObject& settings)
{
    Q_UNUSED(settings)  // 待办没有设置项（契约 §7）
    if (!m_loaded)
    {
        loadFromStorage();
    }
    updateCachedStyle();
    updateInputGeometry();
    update();
}

void TodoWidget::onSkinChanged(const render::SkinSpec& skin)
{
    Q_UNUSED(skin)  // 基类已经把配色折算进缓存，这里只需要重建字体与子控件样式
    updateCachedStyle();
    updateInputGeometry();
}

void TodoWidget::onDispose()
{
    // 契约 §5：卸载前必须落盘；输入态里没提交的正文直接丢弃（用户没按回车确认）
    finishInput(false);
    if (m_writeTimer != 0)
    {
        WidgetContext* source = context();
        if (source != nullptr)
        {
            source->clearTimer(m_writeTimer);
        }
        m_writeTimer = 0;
    }
    flushStorage();
    if (m_statusTimer != 0)
    {
        WidgetContext* source = context();
        if (source != nullptr)
        {
            source->clearTimer(m_statusTimer);
        }
        m_statusTimer = 0;
    }
}

void TodoWidget::loadFromStorage()
{
    m_loaded = true;
    WidgetContext* source = context();
    WidgetStorage* storage = source != nullptr ? source->storage() : nullptr;
    if (storage == nullptr)
    {
        return;  // 没有数据文件（例如宿主没给路径）：空列表即可
    }
    m_model = TodoModel::fromJson(storage->read());
    clampScroll();
}

void TodoWidget::scheduleWrite()
{
    m_dirty = true;
    WidgetContext* source = context();
    if (source == nullptr)
    {
        return;
    }
    if (m_writeTimer != 0)
    {
        source->clearTimer(m_writeTimer);
        m_writeTimer = 0;
    }
    // 连续编辑合并成一次写入：1 秒内没有新改动才落盘（契约 §5）
    m_writeTimer = source->setTimeout(kWidgetStorageDebounceMs,
                                      [this]()
                                      {
                                          m_writeTimer = 0;
                                          flushStorage();
                                      });
}

void TodoWidget::flushStorage()
{
    WidgetContext* source = context();
    WidgetStorage* storage = source != nullptr ? source->storage() : nullptr;
    if (storage == nullptr)
    {
        m_dirty = false;
        return;
    }
    if (!m_dirty)
    {
        return;  // 没有改动就不写
    }

    const QJsonObject payload = m_model.toJson();
    if (!storage->write(payload))
    {
        // 契约 §10.4：write() 返回 false 表示内容被丢弃，必须让用户看见
        m_dirty = true;
        showStatus(tr("保存失败：内容超出上限，未写入"));
        if (source != nullptr)
        {
            source->log(WidgetLogLevel::Warning, QStringLiteral("待办写入被拒绝（超出上限）"));
        }
        return;
    }
    m_dirty = false;
    // 立即落盘：宿主存储自己也有防抖，这里已经等过一次 1 秒，不再叠一层延迟
    QString error;
    if (!storage->flush(&error) && source != nullptr)
    {
        source->log(WidgetLogLevel::Warning, QStringLiteral("待办落盘失败：%1").arg(error));
    }
}

void TodoWidget::showStatus(QStringView text)
{
    m_statusText = text.toString();
    WidgetContext* source = context();
    if (source == nullptr)
    {
        update();
        return;
    }
    if (m_statusTimer != 0)
    {
        source->clearTimer(m_statusTimer);
        m_statusTimer = 0;
    }
    if (!m_statusText.isEmpty())
    {
        m_statusTimer = source->setTimeout(kTodoStatusVisibleMs,
                                           [this]()
                                           {
                                               m_statusTimer = 0;
                                               m_statusText.clear();
                                               update();
                                           });
    }
    update();
}

void TodoWidget::beginInput()
{
    if (m_model.isFull())
    {
        showStatus(tr("最多 %1 条待办").arg(kTodoMaxItems));
        return;
    }
    if (m_input == nullptr)
    {
        m_input = new QLineEdit(this);
        m_input->setObjectName(QStringLiteral("todoInput"));
        // 上限在输入时就生效：QLineEdit 直接截住超长输入
        m_input->setMaxLength(kTodoMaxTextLength);
        m_input->setFrame(false);
        m_input->setPlaceholderText(tr("回车确认，Esc 取消"));
        connect(m_input, &QLineEdit::returnPressed, this,
                [this]()
                {
                    finishInput(true);
                });
        m_input->installEventFilter(this);
        m_input->hide();
    }
    updateCachedStyle();
    updateInputGeometry();
    m_input->clear();
    m_input->show();
    m_input->raise();
    m_input->setFocus(Qt::OtherFocusReason);
    update();
}

void TodoWidget::finishInput(bool commit)
{
    if (m_input == nullptr || m_input->isHidden())
    {
        return;
    }
    const QString text = m_input->text();
    m_input->hide();
    if (!commit)
    {
        update();
        return;
    }
    if (text.trimmed().isEmpty())
    {
        // 空输入按「取消」处理：用户点到别处时不该冒出一条「待办为空」的报错
        update();
        return;
    }
    const QString createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    if (m_model.add(text, createdAt))
    {
        // 新条目追加在末尾：滚到能看见它的位置，否则用户会以为没加上
        const TodoLayout layout = computeTodoLayout(contentRect(), scalePercent());
        if (layout.visibleRows > 0)
        {
            m_scroll = qMax<qsizetype>(0, m_model.items.size() - layout.visibleRows);
        }
        scheduleWrite();
    }
    else
    {
        showStatus(tr("待办为空或已达上限"));
    }
    update();
}

void TodoWidget::updateInputGeometry()
{
    if (m_input == nullptr)
    {
        return;
    }
    const QRect content = contentRect();
    if (content.isEmpty())
    {
        m_input->hide();
        return;
    }
    const TodoLayout layout = computeTodoLayout(content, scalePercent());
    const qint32 left = layout.addButtonRect.right() + 1 + todoScaled(kTodoRowGap, scalePercent());
    const qint32 right = content.right();
    if (right <= left)
    {
        m_input->hide();
        return;
    }
    m_input->setGeometry(left, layout.toolbarRect.top(), right - left + 1,
                         layout.toolbarRect.height());
}

void TodoWidget::updateCachedStyle()
{
    const qint32 scalePercent = this->scalePercent();
    m_itemFont = font();
    m_itemFont.setPixelSize(qMax(8, todoScaled(13, scalePercent)));
    m_hintFont = font();
    m_hintFont.setPixelSize(qMax(8, todoScaled(11, scalePercent)));

    if (m_input == nullptr)
    {
        return;
    }
    // 子控件用皮肤色：背景透明，边框与文字跟随皮肤，右键调透明度时观感一致
    const QColor text = textColor().isValid() ? textColor() : palette().color(QPalette::WindowText);
    const QColor border = borderColor().isValid() ? borderColor() : palette().color(QPalette::Mid);
    m_input->setFont(m_itemFont);
    m_input->setStyleSheet(QStringLiteral("QLineEdit{background:transparent;border:1px solid %1;"
                                          "border-radius:3px;padding:0 4px;color:%2;}")
                               .arg(border.name(QColor::HexArgb), text.name(QColor::HexArgb)));
}

void TodoWidget::clampScroll()
{
    const TodoLayout layout = computeTodoLayout(contentRect(), scalePercent());
    const qsizetype maxScroll = qMax<qsizetype>(0, m_model.items.size() - layout.visibleRows);
    m_scroll = qBound<qsizetype>(0, m_scroll, maxScroll);
}

void TodoWidget::wheelEvent(QWheelEvent* event)
{
    const TodoLayout layout = computeTodoLayout(contentRect(), scalePercent());
    if (layout.visibleRows <= 0 || m_model.items.size() <= layout.visibleRows)
    {
        event->ignore();
        return;
    }
    // 每 120 个单位滚一行；方向与系统一致：向上滚看到更靠前的条目
    const qint32 steps = event->angleDelta().y() / 120;
    const qsizetype maxScroll = qMax<qsizetype>(0, m_model.items.size() - layout.visibleRows);
    m_scroll = qBound<qsizetype>(0, m_scroll - static_cast<qsizetype>(steps), maxScroll);
    update();
    event->accept();
}

void TodoWidget::onClicked(const QPoint& contentPos)
{
    const QRect content = contentRect();
    if (content.isEmpty())
    {
        return;
    }
    const TodoLayout layout = computeTodoLayout(content, scalePercent());
    // 布局矩形与 contentRect() 同一坐标系（窗口坐标），而来的是内容区相对坐标：先换算
    const QPoint hit = contentPos + content.topLeft();

    if (layout.addButtonRect.contains(hit))
    {
        beginInput();
        return;
    }

    for (qsizetype i = 0; i < layout.visibleRows; ++i)
    {
        const QRect row = todoRowRect(layout, i);
        if (!row.contains(hit))
        {
            continue;
        }
        const qsizetype index = m_scroll + i;
        if (index >= m_model.items.size())
        {
            return;
        }
        // 尾部「×」删除；勾选框与正文都算勾选（契约 §7 允许点击勾选）
        if (todoDeleteRect(row).contains(hit))
        {
            if (m_model.removeAt(index))
            {
                clampScroll();
                scheduleWrite();
                update();
            }
            return;
        }
        if (m_model.toggle(index))
        {
            scheduleWrite();
            update();
        }
        return;
    }
}

bool TodoWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (m_input != nullptr && watched == m_input)
    {
        if (event->type() == QEvent::KeyPress)
        {
            const auto* keyEvent = static_cast<QKeyEvent*>(event);
            if (keyEvent->key() == Qt::Key_Escape)
            {
                finishInput(false);
                return true;
            }
        }
        if (event->type() == QEvent::FocusOut)
        {
            // 焦点离开输入框就当作确认：用户已经点别处，不该把文字一直挂在输入框里
            finishInput(true);
            return false;
        }
    }
    return WidgetWindow::eventFilter(watched, event);
}

void TodoWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    if (contentRect.isEmpty())
    {
        return;
    }
    const TodoLayout layout = computeTodoLayout(contentRect, scalePercent());
    const QColor text = textColor();
    const QColor hint = text.isValid() ? text : palette().color(QPalette::WindowText);

    // 条目
    painter.setFont(m_itemFont);
    for (qsizetype i = 0; i < layout.visibleRows; ++i)
    {
        const qsizetype index = m_scroll + i;
        if (index >= m_model.items.size())
        {
            break;
        }
        const QRect row = todoRowRect(layout, i);
        const TodoItem& item = m_model.items.at(index);
        const QRect check = todoCheckRect(row);
        const QRect remove = todoDeleteRect(row);

        // 勾选框：完成后在框内画一个对号，颜色统一取皮肤文字色
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(hint, 1.0));
        painter.drawRoundedRect(check, 3, 3);
        if (item.done)
        {
            const QPoint left(check.left() + check.width() / 4, check.center().y());
            const QPoint bottom(check.center().x(), check.bottom() - check.height() / 4);
            const QPoint right(check.right() - check.width() / 4, check.top() + check.height() / 4);
            painter.drawLine(left, bottom);
            painter.drawLine(bottom, right);
        }

        // 正文：完成的条目降透明度，仍然完整可读
        // 完成的条目降透明度，仍然完整可读（口径与其它内置小部件一致）
        painter.setPen(item.done ? dimmedColor(hint, 0.5) : hint);
        const qint32 textLeft = check.right() + 1 + todoScaled(kTodoRowGap, scalePercent());
        const qint32 textWidth = remove.left() - textLeft - todoScaled(kTodoRowGap, scalePercent());
        if (textWidth > 0)
        {
            painter.drawText(QRect(textLeft, row.top(), textWidth, row.height()),
                             Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, item.text);
        }

        // 「×」删除
        painter.setPen(QPen(hint, 1.0));
        const qint32 inset = qMax<qint32>(2, remove.width() / 4);
        painter.drawLine(remove.topLeft() + QPoint(inset, inset),
                         remove.bottomRight() - QPoint(inset, inset));
        painter.drawLine(remove.bottomLeft() + QPoint(inset, -inset),
                         remove.topRight() - QPoint(inset, -inset));
    }

    // 空列表提示
    if (m_model.isEmpty() && layout.visibleRows > 0)
    {
        painter.setFont(m_hintFont);
        painter.setPen(dimmedColor(hint, 0.6));
        painter.drawText(layout.listRect, Qt::AlignCenter | Qt::TextWordWrap, emptyHintText());
    }

    // 底部工具栏：「+」、计数与提示
    painter.setFont(m_hintFont);
    const QColor buttonColor =
        m_model.isFull() ? QColor(hint.red(), hint.green(), hint.blue(), hint.alpha() / 2) : hint;
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(buttonColor, 1.0));
    painter.drawRoundedRect(layout.addButtonRect, 3, 3);
    const QPoint plusCenter = layout.addButtonRect.center();
    const qint32 plusArm = qMax<qint32>(3, layout.addButtonRect.width() / 4);
    painter.drawLine(QPoint(plusCenter.x() - plusArm, plusCenter.y()),
                     QPoint(plusCenter.x() + plusArm, plusCenter.y()));
    painter.drawLine(QPoint(plusCenter.x(), plusCenter.y() - plusArm),
                     QPoint(plusCenter.x(), plusCenter.y() + plusArm));

    const qint32 counterRight = contentRect.right();
    const QString counter = QStringLiteral("%1/%2").arg(m_model.items.size()).arg(kTodoMaxItems);
    painter.setPen(hint);
    painter.drawText(QRect(layout.toolbarRect.left(), layout.toolbarRect.top(),
                           counterRight - layout.toolbarRect.left(), layout.toolbarRect.height()),
                     Qt::AlignVCenter | Qt::AlignRight, counter);

    if (!m_statusText.isEmpty())
    {
        painter.setPen(hint);
        const qint32 statusLeft =
            layout.addButtonRect.right() + 1 + todoScaled(kTodoRowGap, scalePercent());
        const qint32 statusWidth =
            counterRight - statusLeft - todoScaled(kTodoRowGap * 3, scalePercent());
        if (statusWidth > 0)
        {
            painter.drawText(QRect(statusLeft, layout.toolbarRect.top(), statusWidth,
                                   layout.toolbarRect.height()),
                             Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, m_statusText);
        }
    }
}

namespace
{
/// 内置小部件的注册信息：待办不联网，尺寸用契约里的默认值。
const WidgetDescriptor s_descriptor{WidgetType::Todo, false,
                                    widgetTypeDefaultSize(WidgetType::Todo)};

/// 静态注册器：宿主不需要维护「有哪些小部件」的清单。
const WidgetRegistrar s_registrar(s_descriptor, &TodoWidget::create);
}  // namespace
}  // namespace my_dock::widgets
