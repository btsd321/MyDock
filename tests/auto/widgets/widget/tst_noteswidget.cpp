/**
 * @file   tst_noteswidget.cpp
 * @brief  `NotesWidget` 的单元测试：UTF-8 字节上限、按字节截断、防抖 / 失焦落盘与坏文件容错。
 *
 * @details
 * 覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §7 的 `notes` 一行与 §5
 * 的持久化约定：
 * - UTF-8 字节计数（ASCII / 拉丁扩展 / BMP 汉字 / 代理对各有不同宽度）；
 * - 按字节截断不会切断代理对，且截断后长度不超过上限；
 * - JSON 往返、坏文件 / 缺字段 / 超长文件的容错；
 * - GUI：载入已有正文、1 秒防抖落盘、失焦立即 flush、`onDispose()` flush、
 *   超出 64 KiB 时截断并提示、`write()` 被拒绝时提示。
 *
 * @note GUI 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`。
 */

#include <QApplication>
#include <QEvent>
#include <QFont>
#include <QHash>
#include <QJsonObject>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTextEdit>
#include <QTimer>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/NotesWidget.hpp"

class QNetworkAccessManager;

using my_dock::render::SkinSpec;
using my_dock::widgets::NotesWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;

namespace
{
/**
 * @brief 内存版存储：可以拒绝写入（模拟内容超过 `kWidgetStorageMaxBytes`）。
 */
class FakeStorage final : public WidgetStorage
{
public:
    QJsonObject read() override
    {
        return m_data;
    }

    bool write(const QJsonObject& data) override
    {
        m_writeCount += 1;
        if (m_rejectWrites)
        {
            return false;
        }
        m_data = data;
        return true;
    }

    bool flush(QString* error = nullptr) override
    {
        Q_UNUSED(error)
        m_flushCount += 1;
        return true;
    }

    /// @brief 预置读到的内容。
    void setData(const QJsonObject& data)
    {
        m_data = data;
    }

    /// @brief 是否拒绝写入。
    void setRejectWrites(bool reject)
    {
        m_rejectWrites = reject;
    }

    qint32 writeCount() const
    {
        return m_writeCount;
    }

    qint32 flushCount() const
    {
        return m_flushCount;
    }

private:
    QJsonObject m_data;          ///< 内存里的内容
    bool m_rejectWrites{false};  ///< 是否拒绝写入
    qint32 m_writeCount{0};      ///< write() 调用次数
    qint32 m_flushCount{0};      ///< flush() 调用次数
};

/**
 * @brief 最小的假上下文：设置、皮肤、存储 + 真实的宿主托管定时器。
 *
 * @note 继承 `QObject` 只是为了给托管定时器提供父子树（与 `WidgetContextImpl` 一致）。
 */
class FakeContext final : public QObject, public WidgetContext
{
public:
    FakeContext() : m_skin(my_dock::render::SkinLoader::defaultSpec())
    {
    }

    QString instanceId() const override
    {
        return QStringLiteral("w-notes");
    }

    WidgetType type() const override
    {
        return WidgetType::Notes;
    }

    QJsonObject settings() const override
    {
        return m_settings;
    }

    void setSettingsChangedHandler(std::function<void(const QJsonObject&)> handler) override
    {
        m_settingsHandler = std::move(handler);
    }

    const SkinSpec& skin() const override
    {
        return m_skin;
    }

    void setSkinChangedHandler(std::function<void(const SkinSpec&)> handler) override
    {
        m_skinHandler = std::move(handler);
    }

    WidgetStorage* storage() override
    {
        return &m_storage;
    }

    WidgetTimerId setInterval(qint32 intervalMs, std::function<void()> callback) override
    {
        return createTimer(intervalMs, std::move(callback), false);
    }

    WidgetTimerId setTimeout(qint32 timeoutMs, std::function<void()> callback) override
    {
        return createTimer(timeoutMs, std::move(callback), true);
    }

    void clearTimer(WidgetTimerId id) override
    {
        auto found = m_timers.find(id);
        if (found == m_timers.end())
        {
            return;
        }
        QTimer* timer = found.value();
        m_timers.erase(found);
        timer->stop();
        timer->deleteLater();
    }

    void log(WidgetLogLevel level, QStringView message) override
    {
        Q_UNUSED(level)
        m_logs.append(message.toString());
    }

    QNetworkAccessManager* network() override
    {
        return nullptr;  // 便签不联网
    }

    /// @brief 预置存储里的内容。
    void setStorageData(const QJsonObject& data)
    {
        m_storage.setData(data);
    }

    /// @brief 取存储指针（用例要切换「拒绝写入」）。
    FakeStorage* storageImpl()
    {
        return &m_storage;
    }

    qint32 storageWriteCount() const
    {
        return m_storage.writeCount();
    }

    qint32 storageFlushCount() const
    {
        return m_storage.flushCount();
    }

private:
    /**
     * @brief 建一个真实定时器并挂在本对象上。
     * @param intervalMs 间隔或延时（毫秒）。
     * @param callback 到期回调。
     * @param singleShot 是否一次性。
     * @return 自增句柄。
     */
    WidgetTimerId createTimer(qint32 intervalMs, std::function<void()> callback, bool singleShot)
    {
        if (intervalMs <= 0 || !callback)
        {
            return 0;
        }
        auto* timer = new QTimer(this);
        timer->setSingleShot(singleShot);
        const WidgetTimerId id = m_nextTimerId++;
        m_timers.insert(id, timer);
        connect(timer, &QTimer::timeout, this,
                [this, id, callback = std::move(callback)]()
                {
                    auto found = m_timers.find(id);
                    if (found != m_timers.end())
                    {
                        QTimer* fired = found.value();
                        m_timers.erase(found);
                        fired->stop();
                        fired->deleteLater();
                    }
                    callback();
                });
        timer->start(intervalMs);
        return id;
    }

    QJsonObject m_settings;                                     ///< 设置（便签为空）
    SkinSpec m_skin;                                            ///< 皮肤
    FakeStorage m_storage;                                      ///< 内存存储
    std::function<void(const QJsonObject&)> m_settingsHandler;  ///< 设置订阅者
    std::function<void(const SkinSpec&)> m_skinHandler;         ///< 皮肤订阅者
    QHash<WidgetTimerId, QTimer*> m_timers;                     ///< 托管定时器
    WidgetTimerId m_nextTimerId{1};                             ///< 自增句柄
    QStringList m_logs;                                         ///< 收到的日志
};

/**
 * @brief 取编辑器子控件。
 * @param widget 便签窗口。
 * @return 编辑器；没建出来时返回 nullptr。
 */
QTextEdit* editorOf(NotesWidget* widget)
{
    return widget->findChild<QTextEdit*>(QStringLiteral("notesEditor"));
}
}  // namespace

/**
 * @brief `NotesWidget` 测试夹具。
 */
class NotesWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过
    void initTestCase();

    /// UTF-8 字节计数：ASCII / 拉丁扩展 / 汉字 / 代理对
    void utf8Length_countsMultiByte();

    /// 按字节截断：不切断代理对，且截断后不超过上限
    void truncate_stopsOnByteBoundary();

    /// JSON 往返与坏文件 / 缺字段容错
    void json_roundTripAndBadInput();

    /// 启动时从存储载入正文
    void widget_loadsStoredText();

    /// 1 秒防抖：连续输入只写一次，且不会立刻写
    void widget_debouncesWrites();

    /// 失焦立即 flush，不等防抖
    void widget_flushesOnFocusOut();

    /// onDispose() 强制 flush
    void widget_flushOnDispose();

    /// 超过 64 KiB 的输入被截断到上限并提示
    void widget_truncatesOverLimit();

    /// write() 被拒绝时显示提示
    void widget_showsStatusWhenWriteRejected();
};

void NotesWidgetTest::initTestCase()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; set MYDOCK_GUI_TESTS=1 to run");
    }
}

void NotesWidgetTest::utf8Length_countsMultiByte()
{
    using my_dock::widgets::notesUtf8Length;
    QCOMPARE(notesUtf8Length(QStringLiteral("abc")), qint32(3));
    QCOMPARE(notesUtf8Length(QString()), qint32(0));
    // é 是 U+00E9，两字节
    QCOMPARE(notesUtf8Length(QStringLiteral("é")), qint32(2));
    // 一个汉字三字节
    QCOMPARE(notesUtf8Length(QStringLiteral("便签")), qint32(6));
    // emoji U+1F600 是一个代理对，四字节
    const QString emoji = QString::fromUcs4(
        []() -> const char32_t*
        {
            static const char32_t points[] = {0x1F600, 0};
            return points;
        }());
    QCOMPARE(emoji.size(), qsizetype(2));
    QCOMPARE(notesUtf8Length(emoji), qint32(4));
    // 混合：1 + 2 + 3 + 4
    QCOMPARE(notesUtf8Length(QStringLiteral("aé便") + emoji), qint32(10));
}

void NotesWidgetTest::truncate_stopsOnByteBoundary()
{
    using my_dock::widgets::kNotesMaxBytes;
    using my_dock::widgets::notesUtf8Length;
    using my_dock::widgets::truncateNotesText;

    QCOMPARE(truncateNotesText(QStringLiteral("abcdef"), 4), QStringLiteral("abcd"));
    QCOMPARE(truncateNotesText(QStringLiteral("abcdef"), 0), QString());
    QCOMPARE(truncateNotesText(QString(), 10), QString());
    // 上限 4 字节：1 字节的 a + 3 字节的「便」正好放下，「签」放不下
    QCOMPARE(truncateNotesText(QStringLiteral("a便签"), 4), QStringLiteral("a便"));
    QCOMPARE(notesUtf8Length(truncateNotesText(QStringLiteral("a便签"), 4)), qint32(4));

    // 代理对不能被切开：上限 6 字节时 1+4=5 放下，第二个 emoji 放不下
    const QString twoEmoji = QString::fromUcs4(
        []() -> const char32_t*
        {
            static const char32_t points[] = {0x1F600, 0x1F601, 0};
            return points;
        }());
    const QString cut = truncateNotesText(twoEmoji, 6);
    QCOMPARE(cut.size(), qsizetype(2));
    QCOMPARE(notesUtf8Length(cut), qint32(4));

    // 恰好等于上限：不截断
    const QString exact(static_cast<qsizetype>(kNotesMaxBytes), QLatin1Char('x'));
    QCOMPARE(truncateNotesText(exact, kNotesMaxBytes).size(), exact.size());
    QCOMPARE(truncateNotesText(exact + QLatin1Char('y'), kNotesMaxBytes).size(), exact.size());
}

void NotesWidgetTest::json_roundTripAndBadInput()
{
    using my_dock::widgets::kNotesMaxBytes;
    using my_dock::widgets::notesTextFromJson;
    using my_dock::widgets::notesToJson;

    const QJsonObject serialized = notesToJson(QStringLiteral("多行\n便签"));
    QCOMPARE(serialized.value(QStringLiteral("version")).toInt(),
             static_cast<int>(my_dock::widgets::kNotesStoreVersion));
    QCOMPARE(notesTextFromJson(serialized, kNotesMaxBytes), QStringLiteral("多行\n便签"));

    // 坏结构 / 缺字段 / 类型不对：按空便签处理
    QCOMPARE(notesTextFromJson(QJsonObject(), kNotesMaxBytes), QString());
    QCOMPARE(notesTextFromJson(QJsonObject{{QStringLiteral("text"), 42}}, kNotesMaxBytes),
             QString());
    // 超长内容按字节上限截断
    const QString huge(static_cast<qsizetype>(kNotesMaxBytes) + 100, QLatin1Char('z'));
    QCOMPARE(notesTextFromJson(QJsonObject{{QStringLiteral("text"), huge}}, kNotesMaxBytes).size(),
             static_cast<qsizetype>(kNotesMaxBytes));
}

void NotesWidgetTest::widget_loadsStoredText()
{
    FakeContext context;
    context.setStorageData(QJsonObject{{QStringLiteral("version"), 1},
                                       {QStringLiteral("text"), QStringLiteral("旧的便签")}});
    NotesWidget widget(&context);
    QCOMPARE(widget.text(), QStringLiteral("旧的便签"));
    // 载入不算改动：不应该自己往回写
    QCOMPARE(context.storageWriteCount(), 0);

    // 坏文件：空便签而不是崩溃
    FakeContext broken;
    broken.setStorageData(QJsonObject{{QStringLiteral("text"), 42}});
    NotesWidget brokenWidget(&broken);
    QCOMPARE(brokenWidget.text(), QString());
}

void NotesWidgetTest::widget_debouncesWrites()
{
    FakeContext context;
    NotesWidget widget(&context);
    QTextEdit* editor = editorOf(&widget);
    QVERIFY(editor != nullptr);

    editor->setPlainText(QStringLiteral("第一版"));
    QCOMPARE(context.storageWriteCount(), 0);
    QTest::qWait(300);
    QCOMPARE(context.storageWriteCount(), 0);

    // 1 秒内继续输入：只写一次
    editor->setPlainText(QStringLiteral("第二版"));
    QTRY_COMPARE(context.storageWriteCount(), 1);
    QVERIFY(context.storageFlushCount() >= 1);
}

void NotesWidgetTest::widget_flushesOnFocusOut()
{
    FakeContext context;
    NotesWidget widget(&context);
    QTextEdit* editor = editorOf(&widget);
    QVERIFY(editor != nullptr);

    editor->setPlainText(QStringLiteral("失焦前的内容"));
    QCOMPARE(context.storageWriteCount(), 0);

    // 契约 §7：失焦立即落盘，不等 1 秒防抖
    QEvent focusOut(QEvent::FocusOut);
    QApplication::sendEvent(editor, &focusOut);
    QCOMPARE(context.storageWriteCount(), 1);
    QVERIFY(context.storageFlushCount() >= 1);
}

void NotesWidgetTest::widget_flushOnDispose()
{
    FakeContext context;
    NotesWidget widget(&context);
    QTextEdit* editor = editorOf(&widget);
    QVERIFY(editor != nullptr);

    editor->setPlainText(QStringLiteral("卸载前的内容"));
    QCOMPARE(context.storageWriteCount(), 0);
    widget.dispose();
    QCOMPARE(context.storageWriteCount(), 1);
    QVERIFY(context.storageFlushCount() >= 1);
    QVERIFY(widget.isDisposed());
}

void NotesWidgetTest::widget_truncatesOverLimit()
{
    using my_dock::widgets::kNotesMaxBytes;
    using my_dock::widgets::notesUtf8Length;

    FakeContext context;
    NotesWidget widget(&context);
    QTextEdit* editor = editorOf(&widget);
    QVERIFY(editor != nullptr);

    // 多字节字符 + 超过上限：必须截断到 64 KiB 以内（不能按字符数算）
    const QString overLimit =
        QString(static_cast<qsizetype>(kNotesMaxBytes), QChar(0x4FBF)) + QStringLiteral("尾巴");
    editor->setPlainText(overLimit);

    QTRY_VERIFY(!widget.statusText().isEmpty());
    QVERIFY(widget.statusText().contains(QStringLiteral("64 KiB")));
    QVERIFY(notesUtf8Length(widget.text()) <= kNotesMaxBytes);
}

void NotesWidgetTest::widget_showsStatusWhenWriteRejected()
{
    FakeContext context;
    NotesWidget widget(&context);
    QTextEdit* editor = editorOf(&widget);
    QVERIFY(editor != nullptr);

    context.storageImpl()->setRejectWrites(true);
    editor->setPlainText(QStringLiteral("写不进去的内容"));

    QTRY_COMPARE(context.storageWriteCount(), 1);
    // write() 返回 false 必须让用户看得见
    QTRY_VERIFY(!widget.statusText().isEmpty());
    QVERIFY(widget.statusText().contains(QStringLiteral("未保存")));
    // 内容仍在编辑器里，没有被丢掉
    QCOMPARE(widget.text(), QStringLiteral("写不进去的内容"));
}

QTEST_MAIN(NotesWidgetTest)

#include "tst_noteswidget.moc"
