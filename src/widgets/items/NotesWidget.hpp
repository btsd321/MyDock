/**
 * @file   NotesWidget.hpp
 * @brief  便签小部件：多行正文、自动保存、64 KiB 上限与失焦立即落盘。
 *
 * @details
 * 契约 [docs/widget-host.md] §7 的 `notes` 一行：多行便签，自动保存，正文上限
 * `kNotesMaxBytes`（64 KiB，按 UTF-8 字节计）。落盘走 `ctx->storage()`
 * （`widget-data/<id>.json`），连续输入用 `ctx->setTimeout(1000, …)` 合并写入，
 * 失焦与卸载（`onDispose()`）时立即 `flush()`——**不是每次按键都写盘**。
 *
 * 编辑态整体用子控件（`QTextEdit`）：多行文本的行内编辑、选中、输入法与滚动都由 Qt
 * 负责，比自己实现一套光标与键盘输入可靠得多；`paintContent()` 只负责底部那行状态提示
 * 与分隔线，因此绘制路径里仍然没有 IO。
 *
 * 纯逻辑（UTF-8 字节计数、按字节截断、JSON 往返）抽成本文件的自由函数，可以在无 GUI 的
 * 用例里直接断言，尤其是「多字节字符正好卡在上限」这种最容易写错的情形。
 *
 * @note
 * - 构造只做成员初始化与 `setContext()`，读盘发生在 `applySettings()` 第一次调用时。
 * - `write()` 返回 false 时底部显示「便签太大，未保存」，3 秒后消失；同时 `ctx->log()`
 *   记一条 warning。绝不静默丢内容。
 * - 坏文件（不是 JSON、`text` 不是字符串、超长）一律按空便签或截断处理。
 *
 * @warning `paintContent()` 每帧调用：只画状态行与分隔线，禁止 IO 与新建字体。
 */

#pragma once

#include <QFont>
#include <QJsonObject>
#include <QRect>
#include <QString>
#include <QStringView>
#include <QtGlobal>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"

class QEvent;
class QObject;
class QResizeEvent;
class QTextEdit;

namespace my_dock::widgets
{
/// 便签数据文件的版本号；字段结构变化时递增。
inline constexpr qint32 kNotesStoreVersion = 1;

/// 底部状态行的高度（逻辑像素，scale = 100）。
inline constexpr qint32 kNotesStatusHeight = 16;

/// 状态提示的显示时长（毫秒）。
inline constexpr qint32 kNotesStatusVisibleMs = 3000;

/**
 * @brief 算一段文本的 UTF-8 字节数（不构造 `QByteArray`）。
 * @param text 文本。
 * @return UTF-8 字节数；一个 BMP 汉字 3 字节，一个代理对（emoji）4 字节。
 * @note 上限判定每一帧都可能用到，因此逐码元累加，避免为了量长度复制整段正文。
 */
qint32 notesUtf8Length(QStringView text);

/**
 * @brief 按 UTF-8 字节上限截断文本（不会切断代理对）。
 * @param text 原文。
 * @param maxBytes 字节上限；小于等于 0 时返回空串。
 * @return 截断后的文本，保证 `notesUtf8Length()` 不超过 `maxBytes`。
 */
QString truncateNotesText(QStringView text, qint32 maxBytes);

/**
 * @brief 从数据文件内容取正文。
 * @param object 文件解析出的 JSON 对象。
 * @param maxBytes 字节上限（用于挡住被外部改大的文件）。
 * @return 正文；结构不对时返回空串，超长时按字节截断。
 */
QString notesTextFromJson(const QJsonObject& object, qint32 maxBytes);

/**
 * @brief 把正文序列化为数据文件内容。
 * @param text 正文。
 * @return `{"version":1,"text":"..."}`。
 */
QJsonObject notesToJson(QStringView text);

/**
 * @brief 便签小部件窗口。
 */
class NotesWidget final : public WidgetWindow
{
    Q_OBJECT

public:
    /**
     * @brief 构造并绑定上下文。
     * @param context 宿主上下文，生命周期必须长于本窗口。
     */
    explicit NotesWidget(WidgetContext* context);

    /**
     * @brief 工厂创建函数（`WidgetRegistrar` 用）。
     * @param context 宿主上下文。
     * @return 堆上的窗口，所有权交给宿主。
     */
    static WidgetWindow* create(WidgetContext* context);

    /// @brief 当前正文（诊断与用例断言用）。
    QString text() const;

    /// @brief 底部提示文本；空串表示没有提示。
    QString statusText() const;

protected:
    void paintContent(QPainter& painter, const QRect& contentRect) override;
    void applySettings(const QJsonObject& settings) override;
    void onSkinChanged(const render::SkinSpec& skin) override;
    void onDispose() override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /**
     * @brief 创建 `QTextEdit` 子控件并接好信号（首次绑定时调用一次）。
     */
    void ensureEditor();

    /**
     * @brief 从 `widget-data/<id>.json` 读一次正文（只在首次绑定上下文时调用）。
     */
    void loadFromStorage();

    /**
     * @brief 按 1 秒防抖排一次写入；已有待写内容时只重排定时器。
     */
    void scheduleWrite();

    /**
     * @brief 立即把正文写回存储，并处理 `write() == false`。
     */
    void flushStorage();

    /**
     * @brief 显示一行底部提示，`kNotesStatusVisibleMs` 后自动清除。
     * @param text 提示文本；空串表示立即清除。
     */
    void showStatus(QStringView text);

    /**
     * @brief 按当前皮肤与缩放档位刷新缓存字体与编辑器样式（绘制路径之外调用）。
     */
    void updateCachedStyle();

    /**
     * @brief 按内容区摆放编辑器与状态行。
     */
    void updateEditorGeometry();

    /**
     * @brief 正文变化时的统一入口：截断超限内容并排一次写入。
     */
    void onTextChanged();

    /// 正文编辑器（子控件，随窗口析构）
    QTextEdit* m_editor{nullptr};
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
    /// 正文字体（已按档位折算）
    QFont m_bodyFont;
    /// 状态行字体（已按档位折算）
    QFont m_statusFont;
};
}  // namespace my_dock::widgets
