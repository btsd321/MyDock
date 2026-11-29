/**
 * @file   NotesWidget.cpp
 * @brief  便签小部件实现：UTF-8 字节上限、字节截断、JSON 往返与防抖 / 失焦落盘。
 *
 * @details
 * 文件分成两段：
 * - **纯逻辑**（`notesUtf8Length` / `truncateNotesText` / `notesTextFromJson` / `notesToJson`）：
 *   逐码元算 UTF-8 长度、按字节截断且不切断代理对，用例可以直接喂任意字符串；
 * - **窗口**（`NotesWidget`）：`QTextEdit` 负责编辑，`applySettings()` 里读一次存储，
 *   改动经 1 秒防抖写回，失焦与卸载立即 flush。
 *
 * @note 日志一律经 `ctx->log()`（分类 `mydock.widgets.notes`）。
 *
 * @warning 绘制路径里只画状态行与分隔线；字体与颜色都在 `updateCachedStyle()` 里算好。
 */
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFont>
#include <QJsonValue>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QString>
#include <QStringView>
#include <QTextEdit>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/NotesWidget.hpp"

namespace my_dock::widgets
{
namespace
{
/**
 * @brief 判一个 UTF-16 码元是否开启一个代理对。
 * @param text 文本。
 * @param index 码元下标。
 * @return 该码元与其后一码元构成代理对返回 true。
 */
bool startsSurrogatePair(QStringView text, qsizetype index)
{
    if (index + 1 >= text.size())
    {
        return false;
    }
    return text.at(index).isHighSurrogate() && text.at(index + 1).isLowSurrogate();
}

/**
 * @brief 单个码元（或代理对）占用的 UTF-8 字节数。
 * @param unit UTF-16 码元。
 * @param paired 该码元是否开启一个代理对。
 * @return 1（ASCII）、2（拉丁扩展）、3（BMP 汉字等）或 4（代理对）。
 */
qint32 utf8Width(char16_t unit, bool paired)
{
    if (paired)
    {
        return 4;
    }
    if (unit < 0x80)
    {
        return 1;
    }
    if (unit < 0x800)
    {
        return 2;
    }
    return 3;
}

/// 状态行上方的分隔线粗细（逻辑像素）。
constexpr qint32 kStatusSeparatorWidth = 1;

/**
 * @brief 按缩放档位折算一个逻辑像素值。
 * @param logical 逻辑像素值（scale = 100）。
 * @param scalePercent 缩放档位（50–200）。
 * @return 折算后的像素值，至少 1。
 */
qint32 scaled(qint32 logical, qint32 scalePercent)
{
    const qint32 percent = qMax(scalePercent, kMinWidgetScale);
    return qMax(1, qRound(static_cast<qreal>(logical) * static_cast<qreal>(percent) / 100.0));
}
}  // namespace

qint32 notesUtf8Length(QStringView text)
{
    qint32 bytes = 0;
    for (qsizetype index = 0; index < text.size(); ++index)
    {
        const bool paired = startsSurrogatePair(text, index);
        bytes += utf8Width(text.at(index).unicode(), paired);
        if (paired)
        {
            ++index;  // 代理对算一个码点，跳过低位代理
        }
    }
    return bytes;
}

QString truncateNotesText(QStringView text, qint32 maxBytes)
{
    if (maxBytes <= 0 || text.isEmpty())
    {
        return QString();
    }
    qint32 bytes = 0;
    qsizetype end = 0;
    while (end < text.size())
    {
        const bool paired = startsSurrogatePair(text, end);
        const qint32 width = utf8Width(text.at(end).unicode(), paired);
        if (bytes + width > maxBytes)
        {
            break;  // 下一个码点放不下：直接停在这里，绝不切开代理对
        }
        bytes += width;
        end += paired ? 2 : 1;
    }
    return text.left(end).toString();
}

QString notesTextFromJson(const QJsonObject& object, qint32 maxBytes)
{
    const QJsonValue value = object.value(QStringLiteral("text"));
    if (!value.isString())
    {
        return QString();  // 坏文件按空便签处理
    }
    return truncateNotesText(value.toString(), maxBytes);
}

QJsonObject notesToJson(QStringView text)
{
    QJsonObject object;
    object.insert(QStringLiteral("version"), kNotesStoreVersion);
    object.insert(QStringLiteral("text"), text.toString());
    return object;
}

NotesWidget::NotesWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    // 构造不做 IO：编辑器与正文都在 applySettings()（setContext 会立即调用）里准备
    setContext(context);
}

WidgetWindow* NotesWidget::create(WidgetContext* context)
{
    return new NotesWidget(context);
}

QString NotesWidget::text() const
{
    return m_editor != nullptr ? m_editor->toPlainText() : QString();
}

QString NotesWidget::statusText() const
{
    return m_statusText;
}

void NotesWidget::applySettings(const QJsonObject& settings)
{
    Q_UNUSED(settings)  // 便签没有设置项（契约 §7）
    ensureEditor();
    if (!m_loaded)
    {
        loadFromStorage();
    }
    updateCachedStyle();
    updateEditorGeometry();
    update();
}

void NotesWidget::onSkinChanged(const render::SkinSpec& skin)
{
    Q_UNUSED(skin)  // 基类已经把配色折算进缓存，这里只需要重建字体与编辑器样式
    updateCachedStyle();
    updateEditorGeometry();
}

void NotesWidget::onDispose()
{
    // 契约 §5：失焦与关闭都要立即落盘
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

void NotesWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    updateEditorGeometry();
}

void NotesWidget::ensureEditor()
{
    if (m_editor != nullptr)
    {
        return;
    }
    m_editor = new QTextEdit(this);
    m_editor->setObjectName(QStringLiteral("notesEditor"));
    m_editor->setAcceptRichText(false);
    m_editor->setFrameShape(QFrame::NoFrame);
    m_editor->setPlaceholderText(tr("写点什么…"));
    m_editor->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    connect(m_editor, &QTextEdit::textChanged, this, &NotesWidget::onTextChanged);
    m_editor->installEventFilter(this);
}

void NotesWidget::loadFromStorage()
{
    m_loaded = true;
    ensureEditor();
    WidgetContext* source = context();
    WidgetStorage* storage = source != nullptr ? source->storage() : nullptr;
    if (storage == nullptr)
    {
        return;  // 没有数据文件（例如宿主没给路径）：空便签即可
    }
    const QJsonObject stored = storage->read();
    const QString text = notesTextFromJson(stored, kNotesMaxBytes);
    // 载入不是用户输入：先屏蔽信号，避免把「读盘」当成一次改动又写回去
    const QSignalBlocker blocker(m_editor);
    m_editor->setPlainText(text);
    m_dirty = false;
}

void NotesWidget::onTextChanged()
{
    if (m_editor == nullptr || !m_loaded)
    {
        return;
    }
    // 上限在输入时就生效：超出 64 KiB 时截断并提示，而不是等写盘失败才发现
    const QString current = m_editor->toPlainText();
    const qint32 bytes = notesUtf8Length(current);
    if (bytes > kNotesMaxBytes)
    {
        const QString truncated = truncateNotesText(current, kNotesMaxBytes);
        const int cursor = m_editor->textCursor().position();
        {
            const QSignalBlocker blocker(m_editor);
            m_editor->setPlainText(truncated);
            // 光标尽量留在原处，用户不会因为一次截断丢掉当前位置
            QTextCursor restored = m_editor->textCursor();
            restored.setPosition(qMin(cursor, static_cast<int>(truncated.size())));
            m_editor->setTextCursor(restored);
        }
        showStatus(tr("便签已超过 64 KiB，超出部分未保存"));
    }
    scheduleWrite();
}

void NotesWidget::scheduleWrite()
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
    // 连续输入合并成一次写入：1 秒内没有新输入才落盘（契约 §5）
    m_writeTimer = source->setTimeout(kWidgetStorageDebounceMs,
                                      [this]()
                                      {
                                          m_writeTimer = 0;
                                          flushStorage();
                                      });
}

void NotesWidget::flushStorage()
{
    if (!m_dirty)
    {
        return;  // 没有改动就不写：失焦与卸载也会走到这里
    }
    WidgetContext* source = context();
    WidgetStorage* storage = source != nullptr ? source->storage() : nullptr;
    if (storage == nullptr)
    {
        m_dirty = false;
        return;
    }
    const QString text = this->text();
    if (!storage->write(notesToJson(text)))
    {
        // 契约 §10.4：write() 返回 false 表示内容被丢弃，必须让用户看见
        showStatus(tr("便签太大，未保存"));
        if (source != nullptr)
        {
            source->log(WidgetLogLevel::Warning, QStringLiteral("便签写入被拒绝（超出上限）"));
        }
        return;
    }
    m_dirty = false;
    // 立即落盘：宿主存储自己也有防抖，这里已经等过一次 1 秒，不再叠一层延迟
    QString error;
    if (!storage->flush(&error) && source != nullptr)
    {
        source->log(WidgetLogLevel::Warning, QStringLiteral("便签落盘失败：%1").arg(error));
    }
}

void NotesWidget::showStatus(QStringView text)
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
        m_statusTimer = source->setTimeout(kNotesStatusVisibleMs,
                                           [this]()
                                           {
                                               m_statusTimer = 0;
                                               m_statusText.clear();
                                               update();
                                           });
    }
    update();
}

void NotesWidget::updateCachedStyle()
{
    const qint32 scalePercent = this->scalePercent();
    m_bodyFont = font();
    m_bodyFont.setPixelSize(qMax(8, scaled(13, scalePercent)));
    m_statusFont = font();
    m_statusFont.setPixelSize(qMax(8, scaled(11, scalePercent)));

    if (m_editor == nullptr)
    {
        return;
    }
    // 背景透明、无边框：让窗口基类画的圆角面板透上来，右键调透明度时观感一致
    const QColor text = textColor().isValid() ? textColor() : palette().color(QPalette::WindowText);
    const QColor highlight =
        borderColor().isValid() ? borderColor() : palette().color(QPalette::Highlight);
    m_editor->setFont(m_bodyFont);
    m_editor->setStyleSheet(
        QStringLiteral("QTextEdit{background:transparent;border:none;padding:0;color:%1;"
                       "selection-background-color:%2;selection-color:%3;}")
            .arg(text.name(QColor::HexArgb), highlight.name(QColor::HexArgb),
                 text.name(QColor::HexArgb)));
}

void NotesWidget::updateEditorGeometry()
{
    if (m_editor == nullptr)
    {
        return;
    }
    const QRect content = contentRect();
    if (content.isEmpty())
    {
        m_editor->hide();
        return;
    }
    const qint32 statusHeight = scaled(kNotesStatusHeight, scalePercent());
    const QRect editorRect(content.left(), content.top(), content.width(),
                           qMax(0, content.height() - statusHeight));
    m_editor->setGeometry(editorRect);
    m_editor->show();
}

bool NotesWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (m_editor != nullptr && watched == m_editor && event->type() == QEvent::FocusOut)
    {
        // 契约 §7：失焦立即落盘，不等 1 秒防抖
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
    }
    return WidgetWindow::eventFilter(watched, event);
}

void NotesWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    if (contentRect.isEmpty())
    {
        return;
    }
    const QColor text = textColor().isValid() ? textColor() : palette().color(QPalette::WindowText);
    const qint32 statusHeight = scaled(kNotesStatusHeight, scalePercent());
    const QRect statusRect(contentRect.left(), contentRect.bottom() - statusHeight + 1,
                           contentRect.width(), statusHeight);

    // 状态行上方的分隔线：提示与正文之间的视觉边界
    QColor separator = text;
    separator.setAlphaF(separator.alphaF() * 0.3F);
    painter.setPen(QPen(separator, kStatusSeparatorWidth));
    painter.drawLine(statusRect.left(), statusRect.top() - 1, statusRect.right(),
                     statusRect.top() - 1);

    if (m_statusText.isEmpty())
    {
        return;
    }
    painter.setFont(m_statusFont);
    painter.setPen(text);
    painter.drawText(statusRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                     m_statusText);
}

namespace
{
/// 内置小部件的注册信息：便签不联网，尺寸用契约里的默认值。
const WidgetDescriptor s_descriptor{WidgetType::Notes, false,
                                    widgetTypeDefaultSize(WidgetType::Notes)};

/// 静态注册器：宿主不需要维护「有哪些小部件」的清单。
const WidgetRegistrar s_registrar(s_descriptor, &NotesWidget::create);
}  // namespace
}  // namespace my_dock::widgets
