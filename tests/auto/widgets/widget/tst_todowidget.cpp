/**
 * @file   tst_todowidget.cpp
 * @brief  `TodoWidget` 的单元测试：纯逻辑模型、上限、布局命中与防抖 / 卸载落盘。
 *
 * @details
 * 覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §7 的 `todo` 一行与 §5
 * 的持久化约定：
 * - 正文截断与去空白（`kTodoMaxTextLength`）、条数上限（`kTodoMaxItems`）；
 * - JSON 往返、坏文件 / 缺字段 / 未知字段 / 超限文件的容错；
 * - 增删改的下标边界；
 * - 布局与命中矩形的一致性（「+」、行、勾选框、删除按钮）；
 * - GUI：载入已有条目、新增 / 勾选 / 删除、1 秒防抖后落盘、`onDispose()` 强制 flush、
 *   `write()` 被拒绝时显示提示。
 *
 * @note GUI 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`；宿主无头自查用
 * `$env:MYDOCK_GUI_TESTS='1'; $env:QT_QPA_PLATFORM='minimal'` 直接跑可执行文件。
 * 用例不写真实配置目录：存储用内存实现，路径一律不落盘。
 */

#include <QApplication>
#include <QFont>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtTest>

class QNetworkAccessManager;

#include "TodoWidgetTestFakes.hpp"
#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/items/TodoWidget.hpp"

using my_dock::render::SkinSpec;
using my_dock::widgets::TodoItem;
using my_dock::widgets::TodoLayout;
using my_dock::widgets::TodoModel;
using my_dock::widgets::TodoWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;

/**
 * @brief `TodoWidget` 测试夹具。
 */
class TodoWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过
    void initTestCase();

    /// 正文按 500 字符截断并去掉首尾空白
    void clampText_truncatesAndTrims();

    /// 坏 JSON / 缺字段 / 未知字段 / 空条目都按容错处理
    void model_fromJson_toleratesBadInput();

    /// 序列化往返保留正文、完成状态与创建时刻
    void model_roundTrip_preservesItems();

    /// 条数上限 200：第 201 条被拒绝
    void model_itemLimitRejectsTwoHundredFirst();

    /// 增删改的下标越界一律返回 false 且内容不变
    void model_editOperationsCheckBounds();

    /// 布局：行高、可见行数、「+」按钮都在内容区内
    void layout_placesRowsAndAddButtonInsideContent();

    /// 行内勾选框在左、删除按钮在右，且都落在行内
    void layout_rowHitRectsInsideRow();

    /// 启动时从存储载入已有条目
    void widget_loadsStoredItems();

    /// 新增 / 勾选 / 删除都作用到模型并排队写盘
    void widget_addToggleAndDelete();

    /// 1 秒防抖：连续编辑只写一次，且不会立刻写
    void widget_debouncesWrites();

    /// onDispose() 强制 flush，不等防抖
    void widget_flushOnDispose();

    /// write() 被拒绝时显示提示，且不静默丢数据
    void widget_showsStatusWhenWriteRejected();

    /// 满 200 条后「+」不再进入输入态
    void widget_blocksAddWhenFull();
};

void TodoWidgetTest::initTestCase()
{
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; set MYDOCK_GUI_TESTS=1 to run");
    }
}

void TodoWidgetTest::clampText_truncatesAndTrims()
{
    QCOMPARE(my_dock::widgets::clampTodoText(QStringLiteral("  写周报  ")),
             QStringLiteral("写周报"));
    QCOMPARE(my_dock::widgets::clampTodoText(QStringLiteral("   ")), QString());
    QCOMPARE(my_dock::widgets::clampTodoText(QString()), QString());

    const QString longText(600, QLatin1Char('a'));
    const QString clamped = my_dock::widgets::clampTodoText(longText);
    QCOMPARE(clamped.size(), static_cast<qsizetype>(my_dock::widgets::kTodoMaxTextLength));

    // 恰好 500 与 501 的边界
    const QString exact(static_cast<qsizetype>(my_dock::widgets::kTodoMaxTextLength),
                        QLatin1Char('b'));
    QCOMPARE(my_dock::widgets::clampTodoText(exact).size(), exact.size());
    QCOMPARE(my_dock::widgets::clampTodoText(exact + QLatin1Char('c')).size(), exact.size());
}

void TodoWidgetTest::model_fromJson_toleratesBadInput()
{
    // 空对象 / 非对象字段：空列表
    QCOMPARE(TodoModel::fromJson(QJsonObject()).items.size(), qsizetype(0));
    QJsonObject wrongType;
    wrongType.insert(QStringLiteral("items"), QStringLiteral("not an array"));
    QCOMPARE(TodoModel::fromJson(wrongType).items.size(), qsizetype(0));

    // 数组里混入非对象、空正文与未知字段：只保留合法条目，未知字段忽略
    QJsonArray items;
    items.append(QJsonValue(42));
    items.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("  ")}});
    items.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("有效条目")},
                             {QStringLiteral("done"), true},
                             {QStringLiteral("whatever"), QStringLiteral("忽略")}});
    QJsonObject data;
    data.insert(QStringLiteral("items"), items);
    const TodoModel model = TodoModel::fromJson(data);
    QCOMPARE(model.items.size(), qsizetype(1));
    QCOMPARE(model.items.first().text, QStringLiteral("有效条目"));
    QCOMPARE(model.items.first().done, true);

    // `done` 类型不对时按 false 处理
    QJsonObject badDone;
    badDone.insert(QStringLiteral("text"), QStringLiteral("未完成"));
    badDone.insert(QStringLiteral("done"), QStringLiteral("yes"));
    const TodoModel fallback =
        TodoModel::fromJson(QJsonObject{{QStringLiteral("items"), QJsonArray{badDone}}});
    QCOMPARE(fallback.items.size(), qsizetype(1));
    QCOMPARE(fallback.items.first().done, false);
}

void TodoWidgetTest::model_roundTrip_preservesItems()
{
    const TodoModel source = TodoModel::fromJson(twoItemsData());
    QCOMPARE(source.items.size(), qsizetype(2));

    const QJsonObject serialized = source.toJson();
    QCOMPARE(serialized.value(QStringLiteral("version")).toInt(),
             static_cast<int>(my_dock::widgets::kTodoStoreVersion));
    const TodoModel restored = TodoModel::fromJson(serialized);
    QCOMPARE(restored.items.size(), qsizetype(2));
    QCOMPARE(restored.items.at(0).text, QStringLiteral("写周报"));
    QCOMPARE(restored.items.at(0).done, false);
    QCOMPARE(restored.items.at(0).createdAt, QStringLiteral("2026-11-20T10:00:00Z"));
    QCOMPARE(restored.items.at(1).text, QStringLiteral("买咖啡"));
    QCOMPARE(restored.items.at(1).done, true);
}

void TodoWidgetTest::model_itemLimitRejectsTwoHundredFirst()
{
    TodoModel model;
    const qint32 limit = my_dock::widgets::kTodoMaxItems;
    for (qint32 index = 0; index < limit; ++index)
    {
        QVERIFY(model.add(QStringLiteral("条目 %1").arg(index), QString()));
    }
    QCOMPARE(model.items.size(), static_cast<qsizetype>(limit));
    QVERIFY(model.isFull());
    QVERIFY(!model.add(QStringLiteral("第 201 条"), QString()));
    QCOMPARE(model.items.size(), static_cast<qsizetype>(limit));

    // 文件里被外部改大到超限：只保留前 200 条
    QJsonArray array;
    for (qint32 index = 0; index <= limit; ++index)
    {
        array.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("条目 %1").arg(index)}});
    }
    const TodoModel loaded = TodoModel::fromJson(QJsonObject{{QStringLiteral("items"), array}});
    QCOMPARE(loaded.items.size(), static_cast<qsizetype>(limit));
}

void TodoWidgetTest::model_editOperationsCheckBounds()
{
    TodoModel model = TodoModel::fromJson(twoItemsData());
    QVERIFY(!model.toggle(-1));
    QVERIFY(!model.toggle(2));
    QVERIFY(!model.removeAt(5));
    QVERIFY(!model.setText(9, QStringLiteral("x")));
    QCOMPARE(model.items.size(), qsizetype(2));

    QVERIFY(model.toggle(0));
    QCOMPARE(model.items.at(0).done, true);
    QVERIFY(model.toggle(0));
    QCOMPARE(model.items.at(0).done, false);

    QVERIFY(model.setText(1, QStringLiteral("  换一杯茶  ")));
    QCOMPARE(model.items.at(1).text, QStringLiteral("换一杯茶"));
    QVERIFY(!model.setText(1, QStringLiteral("   ")));

    QVERIFY(model.removeAt(0));
    QCOMPARE(model.items.size(), qsizetype(1));
    QCOMPARE(model.items.first().text, QStringLiteral("换一杯茶"));
}

void TodoWidgetTest::layout_placesRowsAndAddButtonInsideContent()
{
    const QRect content(100, 50, 256, 276);
    const TodoLayout layout = my_dock::widgets::computeTodoLayout(content, 100);
    QVERIFY(layout.rowHeight > 0);
    QVERIFY(layout.visibleRows > 0);
    QVERIFY(content.contains(layout.listRect));
    QVERIFY(content.contains(layout.toolbarRect));
    QVERIFY(layout.toolbarRect.contains(layout.addButtonRect));
    // 列表区在工具栏上方，两者不重叠
    QVERIFY(layout.listRect.bottom() < layout.toolbarRect.top());

    // 缩放档位放大后行高与按钮一起变大
    const TodoLayout big = my_dock::widgets::computeTodoLayout(QRect(0, 0, 512, 552), 200);
    QVERIFY(big.rowHeight > layout.rowHeight);
    QVERIFY(big.addButtonRect.width() >= layout.addButtonRect.width());
}

void TodoWidgetTest::layout_rowHitRectsInsideRow()
{
    const QRect content(0, 0, 256, 276);
    const TodoLayout layout = my_dock::widgets::computeTodoLayout(content, 100);
    const QRect row = my_dock::widgets::todoRowRect(layout, 0);
    QVERIFY(!row.isEmpty());
    QVERIFY(layout.listRect.contains(row));

    const QRect check = my_dock::widgets::todoCheckRect(row);
    const QRect remove = my_dock::widgets::todoDeleteRect(row);
    QVERIFY(row.contains(check));
    QVERIFY(row.contains(remove));
    QVERIFY(check.right() < remove.left());
    // 越界的行号返回空矩形，命中测试据此不会误判
    QVERIFY(my_dock::widgets::todoRowRect(layout, layout.visibleRows).isEmpty());
    QVERIFY(my_dock::widgets::todoRowRect(layout, -1).isEmpty());
}

void TodoWidgetTest::widget_loadsStoredItems()
{
    FakeContext context;
    context.setStorageData(twoItemsData());
    TodoWidget widget(&context);
    QCOMPARE(widget.itemCount(), qsizetype(2));
    QCOMPARE(widget.model().items.at(0).text, QStringLiteral("写周报"));
    QCOMPARE(widget.model().items.at(1).done, true);
    // 载入不算改动：不应该自己往回写
    QCOMPARE(context.storageWriteCount(), 0);
}

void TodoWidgetTest::widget_addToggleAndDelete()
{
    FakeContext context;
    TodoWidget widget(&context);

    const TodoLayout layout =
        my_dock::widgets::computeTodoLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.addButtonRect.center());
    QVERIFY2(widget.isInputActive(), "clicking + must open the input line");

    auto* input = widget.findChild<QLineEdit*>(QStringLiteral("todoInput"));
    QVERIFY(input != nullptr);
    QVERIFY(!input->isHidden());
    input->setText(QStringLiteral("买牛奶"));
    pressReturn(input);
    QVERIFY(!widget.isInputActive());
    QCOMPARE(widget.itemCount(), qsizetype(1));
    QCOMPARE(widget.model().items.first().text, QStringLiteral("买牛奶"));

    // 点正文勾选
    const QRect row = my_dock::widgets::todoRowRect(layout, 0);
    clickAt(&widget, QPoint(row.center().x(), row.center().y()));
    QCOMPARE(widget.model().items.first().done, true);

    // 点尾部「×」删除
    clickAt(&widget, my_dock::widgets::todoDeleteRect(row).center());
    QCOMPARE(widget.itemCount(), qsizetype(0));
}

void TodoWidgetTest::widget_debouncesWrites()
{
    FakeContext context;
    TodoWidget widget(&context);

    const TodoLayout layout =
        my_dock::widgets::computeTodoLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.addButtonRect.center());
    auto* input = widget.findChild<QLineEdit*>(QStringLiteral("todoInput"));
    QVERIFY(input != nullptr);
    input->setText(QStringLiteral("第一条"));
    pressReturn(input);

    // 连续两次勾选：都在防抖窗口内，最后只写一次
    const QRect row = my_dock::widgets::todoRowRect(layout, 0);
    clickAt(&widget, row.center());
    QCOMPARE(context.storageWriteCount(), 0);
    // 防抖窗口内不写盘
    QTest::qWait(300);
    QCOMPARE(context.storageWriteCount(), 0);
    // 1 秒后落盘一次
    QTRY_COMPARE(context.storageWriteCount(), 1);
    QVERIFY(context.storageFlushCount() >= 1);
}

void TodoWidgetTest::widget_flushOnDispose()
{
    FakeContext context;
    TodoWidget widget(&context);

    const TodoLayout layout =
        my_dock::widgets::computeTodoLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.addButtonRect.center());
    auto* input = widget.findChild<QLineEdit*>(QStringLiteral("todoInput"));
    QVERIFY(input != nullptr);
    input->setText(QStringLiteral("卸载前落盘"));
    pressReturn(input);
    QCOMPARE(context.storageWriteCount(), 0);

    // 不等防抖：dispose() 里必须立刻写并 flush
    widget.dispose();
    QCOMPARE(context.storageWriteCount(), 1);
    QVERIFY(context.storageFlushCount() >= 1);
    QVERIFY(widget.isDisposed());
}

void TodoWidgetTest::widget_showsStatusWhenWriteRejected()
{
    FakeContext context;
    TodoWidget widget(&context);

    const TodoLayout layout =
        my_dock::widgets::computeTodoLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.addButtonRect.center());
    auto* input = widget.findChild<QLineEdit*>(QStringLiteral("todoInput"));
    QVERIFY(input != nullptr);
    input->setText(QStringLiteral("写不进去"));
    pressReturn(input);

    // 从这一刻起存储拒绝写入
    auto* storage = dynamic_cast<FakeStorage*>(context.storage());
    QVERIFY(storage != nullptr);
    storage->setRejectWrites(true);

    QTRY_VERIFY(context.storageWriteCount() >= 1);
    // write() 返回 false 必须让用户看得见，而不是静默丢数据
    QTRY_VERIFY(!widget.statusText().isEmpty());
    QVERIFY(widget.statusText().contains(QStringLiteral("保存失败")) ||
            widget.statusText().contains(QStringLiteral("未写入")));
    // 内容仍在内存模型里，没有被丢掉
    QCOMPARE(widget.itemCount(), qsizetype(1));
}

void TodoWidgetTest::widget_blocksAddWhenFull()
{
    QJsonArray array;
    for (qint32 index = 0; index < my_dock::widgets::kTodoMaxItems; ++index)
    {
        array.append(QJsonObject{{QStringLiteral("text"), QStringLiteral("条目 %1").arg(index)}});
    }
    FakeContext context;
    context.setStorageData(QJsonObject{{QStringLiteral("items"), array}});

    TodoWidget widget(&context);
    QCOMPARE(widget.itemCount(), static_cast<qsizetype>(my_dock::widgets::kTodoMaxItems));

    const TodoLayout layout =
        my_dock::widgets::computeTodoLayout(widget.contentRect(), widget.scalePercent());
    clickAt(&widget, layout.addButtonRect.center());
    // 已满：不进入输入态，并给出提示
    QVERIFY(!widget.isInputActive());
    QTRY_VERIFY(!widget.statusText().isEmpty());
}

QTEST_MAIN(TodoWidgetTest)

#include "tst_todowidget.moc"
