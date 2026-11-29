/**
 * @file   tst_urldrophandler.cpp
 * @brief  外部文件拖放处理器的事件语义测试：accept/ignore、去重、状态通知与 Copy 动作。
 *
 * @details
 * 用例全部用合成事件（`QCoreApplication::sendEvent`）驱动一个真 QWidget，不经过操作系统
 * 拖放，因此不需要真实桌面：
 * - 构造即打开目标的 `acceptDrops()`；
 * - DragEnter / DragMove 只在携带**存在的本地文件**时接受，且状态信号只发一次；
 * - DragMove 每次都发 `dragMoved`，坐标是 `target->mapToGlobal(局部坐标)`（屏幕坐标系）；
 * - Drop 必须按 `Qt::CopyAction` 接受（即使源提议 Move），否则资源管理器会删掉原文件；
 *   源不提供 Copy 时 enter / move / drop 都要拒绝，并携带松手位置供下游判断落点；
 * - 没有可用本地路径时 enter 一律 ignore，且不发任何信号。
 *
 * @note DragMove / Drop 只会派发给「DragEnter 已被接受」的目标（QApplication::notify 按
 *       QDragManager::currentTarget 重定向），因此拒绝类用例必须先让 enter 通过，
 *       否则后续事件根本到不了过滤器、断言等于免检。
 *
 * @note 事件构造按 Qt 6 的签名：`QDragEnterEvent(QPoint, DropActions, QMimeData*, buttons,
 *       modifiers)` / `QDropEvent(QPointF, DropActions, QMimeData*, buttons, modifiers)`；
 *       MIME 数据由用例持有，生命周期覆盖 sendEvent。
 */
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QList>
#include <QMimeData>
#include <QPoint>
#include <QPointF>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QWidget>
#include <QtGlobal>
#include <memory>

#include <QtTest/QtTest>

#include "ui/common/UrlDropHandler.hpp"

namespace
{
using my_dock::ui::UrlDropHandler;

/**
 * @brief 在临时目录里造一个内容为占位符的本地文件。
 * @param dir 临时目录。
 * @param name 文件名。
 * @return 文件的绝对路径；父目录不可用时返回空串。
 */
QString writeStubFile(const QTemporaryDir& dir, const QString& name)
{
    const QString path = dir.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return {};
    }
    file.write("stub");
    file.close();
    return path;
}

/**
 * @brief 把一组 URL 写进 MIME 数据。
 * @param mime 待填充的 MIME 数据（QMimeData 不可拷贝，所以由调用方持有）。
 * @param urls 待写入的 URL 列表（保持顺序）。
 */
void fillUrlMime(QMimeData& mime, const QList<QUrl>& urls)
{
    mime.setUrls(urls);
}
}  // namespace

/**
 * @brief UrlDropHandler 测试夹具。
 */
class UrlDropHandlerTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 构造处理器即给目标打开 acceptDrops。
     */
    void constructor_enablesAcceptDrops();

    /**
     * @brief 带重复与远程 URL 的 enter：接受、只发一次 true、localPaths 去重且排除远程。
     */
    void dragEnter_acceptsLocalPathsOnce();

    /**
     * @brief 连续 DragMove：位置信号每次都发，状态信号仍只发一次。
     */
    void dragMove_emitsPositionEveryTimeButStateOnce();

    /**
     * @brief DragLeave 把状态复位并发出 false。
     */
    void dragLeave_resetsActiveState();

    /**
     * @brief Drop 发路径、复位状态，并强制 Copy —— 源提议 Move 时也不能接受 Move。
     */
    void drop_forcesCopyAction();

    /**
     * @brief 没有本地路径的 enter：ignore 且不发信号。
     */
    void enterWithoutLocalPaths_ignoredAndSilent();

    /**
     * @brief localPaths 的边界：空指针、无 urls、只有远程 URL、已删除的本地文件都返回空。
     */
    void localPaths_skipsUnusableEntries();

    /**
     * @brief 目标为空指针时构造与销毁都不崩溃（窗口用 QPointer 传进来时可能为空）。
     */
    void constructor_nullTargetIsHarmless();

    /**
     * @brief 源只提供 MoveAction 时 DragEnter 被拒绝（DragMove / Drop 因此不会被派发）。
     */
    void copyNotOffered_rejectsDragEnter();

    /**
     * @brief Enter 被接受后源撤回 Copy：DragMove 与 Drop 都必须拒绝，不能靠 setDropAction 兜底。
     */
    void copyWithdrawnAfterEnter_rejectsMoveAndDrop();

    /**
     * @brief 先发 dragActiveChanged(false) 再发 pathsDropped（下游靠这个顺序收高亮再落点）。
     */
    void dropEmitsActiveResetBeforePaths();

    /**
     * @brief DragMove 不重新 stat：Enter 后删掉源文件，move 仍被接受并报位置。
     */
    void dragMove_doesNotRevalidateFileExistence();

    /**
     * @brief 拖动中途变成不可接受（MIME 里没有本地文件）时复位状态并发 false。
     */
    void dragMove_becomingUnacceptable_resetsState();

    /**
     * @brief 目标窗口先于处理器销毁时，处理器析构不崩（QPointer 已置空）。
     */
    void targetDestroyedBeforeHandler_isHarmless();
};

void UrlDropHandlerTest::constructor_enablesAcceptDrops()
{
    QWidget target;
    QVERIFY(!target.acceptDrops());

    UrlDropHandler handler(&target);
    QVERIFY(target.acceptDrops());
}

void UrlDropHandlerTest::dragEnter_acceptsLocalPathsOnce()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = writeStubFile(dir, QStringLiteral("first.txt"));
    const QString second = writeStubFile(dir, QStringLiteral("second.txt"));
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);
    QSignalSpy dropSpy(&handler, &UrlDropHandler::pathsDropped);
    QVERIFY(activeSpy.isValid());
    QVERIFY(movedSpy.isValid());
    QVERIFY(dropSpy.isValid());

    QMimeData mime;
    fillUrlMime(
        mime, {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second), QUrl::fromLocalFile(first),
               QUrl(QStringLiteral("https://example.com/page"))});

    // localPaths：去重保序，远程 URL 被排除
    QCOMPARE(UrlDropHandler::localPaths(&mime), QStringList({first, second}));

    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QVERIFY(enter.isAccepted());
    // 接受的是 Copy，而不是事件提议的动作（源可能是 Move）
    QCOMPARE(enter.dropAction(), Qt::CopyAction);
    QCOMPARE(activeSpy.count(), 1);
    QCOMPARE(activeSpy.at(0).at(0).toBool(), true);
    // Enter 只报状态，不报位置（位置从第一次 DragMove 开始）
    QCOMPARE(movedSpy.count(), 0);
    // enter 只是状态通知，不应该当成「已经放下」
    QCOMPARE(dropSpy.count(), 0);
}

void UrlDropHandlerTest::dragMove_emitsPositionEveryTimeButStateOnce()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("moving.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QCOMPARE(activeSpy.count(), 1);
    QCOMPARE(movedSpy.count(), 0);

    constexpr qint32 kMoveCount = 3;
    for (qint32 step = 0; step < kMoveCount; ++step)
    {
        const QPoint localPosition(5 + step, 5);
        QDragMoveEvent move(localPosition, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&target, &move);
        QVERIFY(move.isAccepted());
        QCOMPARE(move.dropAction(), Qt::CopyAction);
        // 每次都发位置，且坐标是「目标窗口局部 → 屏幕」的换算结果（单位屏幕像素）
        QCOMPARE(movedSpy.count(), step + 1);
        QCOMPARE(movedSpy.at(step).at(0).toPoint(), target.mapToGlobal(localPosition));
    }
    // 状态从「无」到「有」仍只发过一次：位置信号高频、状态信号不去重就会刷高亮
    QCOMPARE(activeSpy.count(), 1);
}

void UrlDropHandlerTest::dragLeave_resetsActiveState()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("leaving.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QCOMPARE(activeSpy.count(), 1);

    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(&target, &leave);
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);

    // 已经复位后再来一次 DragLeave 不应再发（状态没有变化）
    QDragLeaveEvent again;
    QCoreApplication::sendEvent(&target, &again);
    QCOMPARE(activeSpy.count(), 2);
}

void UrlDropHandlerTest::drop_forcesCopyAction()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("dropped.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy dropSpy(&handler, &UrlDropHandler::pathsDropped);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QCOMPARE(activeSpy.count(), 1);

    // 资源管理器的真实情形：Shift 拖拽提议 MoveAction。这里先确认构造出来的事件确实在提议 Move，
    // 否则下面「不接受 Move」的断言会因为事件本身就是 Copy 而假绿
    const QPoint dropLocalPosition(11, 7);
    QDropEvent drop(QPointF(dropLocalPosition), Qt::CopyAction | Qt::MoveAction, &mime,
                    Qt::LeftButton, Qt::ShiftModifier);
    QCOMPARE(drop.proposedAction(), Qt::MoveAction);

    QCoreApplication::sendEvent(&target, &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(drop.dropAction(), Qt::CopyAction);
    QCOMPARE(dropSpy.count(), 1);
    QCOMPARE(dropSpy.at(0).at(0).toStringList(), QStringList({filePath}));
    // 落点按屏幕坐标给出，下游据此判断命中 Folder 图标还是 dock 空白
    QCOMPARE(dropSpy.at(0).at(1).toPoint(), target.mapToGlobal(dropLocalPosition));
    // 释放后状态复位
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);
}

void UrlDropHandlerTest::enterWithoutLocalPaths_ignoredAndSilent()
{
    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy dropSpy(&handler, &UrlDropHandler::pathsDropped);

    QMimeData mime;
    mime.setText(QStringLiteral("只是文本"));

    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QVERIFY(!enter.isAccepted());
    QCOMPARE(activeSpy.count(), 0);
    QCOMPARE(dropSpy.count(), 0);
    // 说明：DragMove / Drop 只会派发给「DragEnter 已被接受」的目标
    // （QApplication::notify 按 QDragManager::currentTarget 重定向），
    // 所以 Enter 被忽略后再合成 move / drop 根本到不了过滤器，断言它们等于免检，
    // 这里不再写。Drop 自身的拒绝路径由「文件在拖动中被删」与「源撤回 Copy」两条用例覆盖
}

void UrlDropHandlerTest::localPaths_skipsUnusableEntries()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("present.txt"));
    QVERIFY(!filePath.isEmpty());
    const QString missing = dir.filePath(QStringLiteral("gone.txt"));

    QVERIFY(UrlDropHandler::localPaths(nullptr).isEmpty());

    QMimeData textMime;
    textMime.setText(QStringLiteral("no urls"));
    QVERIFY(UrlDropHandler::localPaths(&textMime).isEmpty());

    // 只有远程 URL：一条都不能收
    QMimeData remoteMime;
    fillUrlMime(remoteMime, {QUrl(QStringLiteral("https://example.com/a")),
                             QUrl(QStringLiteral("ftp://example.com/b"))});
    QVERIFY(UrlDropHandler::localPaths(&remoteMime).isEmpty());

    // 已不存在的本地文件（拖拽期间被删）跳过，存在的保持原有顺序
    QMimeData mixedMime;
    fillUrlMime(mixedMime, {QUrl::fromLocalFile(missing), QUrl::fromLocalFile(filePath)});
    QCOMPARE(UrlDropHandler::localPaths(&mixedMime), QStringList({filePath}));
}

void UrlDropHandlerTest::constructor_nullTargetIsHarmless()
{
    UrlDropHandler handler(nullptr);
    // 没有目标就没有可接受的拖放；静态接口仍可独立使用
    QVERIFY(UrlDropHandler::localPaths(nullptr).isEmpty());
}

void UrlDropHandlerTest::copyNotOffered_rejectsDragEnter()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("move-only.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});

    // 源只提供 Move：先确认事件确实不让 Copy，避免下面的拒绝断言因为事件本身含 Copy 而假绿
    QDragEnterEvent enter(QPoint(3, 3), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QVERIFY(!enter.possibleActions().testFlag(Qt::CopyAction));
    QVERIFY(enter.possibleActions().testFlag(Qt::MoveAction));
    QCoreApplication::sendEvent(&target, &enter);
    QVERIFY(!enter.isAccepted());
    QCOMPARE(activeSpy.count(), 0);
    QCOMPARE(movedSpy.count(), 0);
    // Enter 被拒后 DragMove / Drop 不会被派发到本目标（QApplication::notify 按
    // QDragManager::currentTarget 重定向），那两条分支的 Copy 守卫由下一条用例覆盖
}

void UrlDropHandlerTest::copyWithdrawnAfterEnter_rejectsMoveAndDrop()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("guard.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);
    QSignalSpy dropSpy(&handler, &UrlDropHandler::pathsDropped);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(1, 1), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QVERIFY(enter.isAccepted());
    QCOMPARE(activeSpy.count(), 1);

    // 源在拖动中撤回 Copy（possibleActions 只剩 Move）：DragMove 必须拒绝并复位状态
    QDragMoveEvent move(QPoint(2, 2), Qt::MoveAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QVERIFY(!move.possibleActions().testFlag(Qt::CopyAction));
    QCoreApplication::sendEvent(&target, &move);
    QVERIFY(!move.isAccepted());
    QCOMPARE(movedSpy.count(), 0);
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);

    // 同样的 Drop 也必须拒绝：不能靠 setDropAction 静默回退后再 accept
    QDropEvent drop(QPointF(2, 2), Qt::MoveAction, &mime, Qt::LeftButton, Qt::ShiftModifier);
    QCOMPARE(drop.proposedAction(), Qt::MoveAction);
    QCoreApplication::sendEvent(&target, &drop);
    QVERIFY(!drop.isAccepted());
    QCOMPARE(dropSpy.count(), 0);
}

void UrlDropHandlerTest::dropEmitsActiveResetBeforePaths()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("ordered.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QStringList order;
    connect(
        &handler, &UrlDropHandler::dragActiveChanged, &handler,
        [&order](bool active)
        {
            order.append(active ? QStringLiteral("active:true") : QStringLiteral("active:false"));
        });
    connect(&handler, &UrlDropHandler::pathsDropped, &handler,
            [&order](const QStringList&, const QPoint&)
            {
                order.append(QStringLiteral("dropped"));
            });

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);

    QDropEvent drop(QPointF(5, 5), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                    Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &drop);
    QVERIFY(drop.isAccepted());

    // 下游在 pathsDropped 里要「先收掉拖入高亮、再按落点建条目」，顺序不能反
    QCOMPARE(order, QStringList({QStringLiteral("active:true"), QStringLiteral("active:false"),
                                 QStringLiteral("dropped")}));
}

void UrlDropHandlerTest::dragMove_doesNotRevalidateFileExistence()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("vanishing.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);
    QSignalSpy dropSpy(&handler, &UrlDropHandler::pathsDropped);

    QMimeData mime;
    fillUrlMime(mime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QVERIFY(enter.isAccepted());

    // 拖动过程中源文件被删：DragMove 只做轻量检查（不 stat），仍接受并报位置
    QVERIFY(QFile::remove(filePath));
    QDragMoveEvent move(QPoint(6, 6), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &move);
    QVERIFY(move.isAccepted());
    QCOMPARE(movedSpy.count(), 1);

    // Drop 重新做完整判定，发现文件已不存在：拒绝，且不发 pathsDropped
    QDropEvent drop(QPointF(6, 6), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &drop);
    QVERIFY(!drop.isAccepted());
    QCOMPARE(dropSpy.count(), 0);
    QCOMPARE(activeSpy.count(), 2);
}

void UrlDropHandlerTest::targetDestroyedBeforeHandler_isHarmless()
{
    // 目标窗口先于处理器销毁：处理器析构时 QPointer 已置空，不能再去 removeEventFilter。
    // 用 unique_ptr 只为在这一条用例里控制「先销毁目标」的顺序，不涉及生产代码
    auto target = std::make_unique<QWidget>();
    UrlDropHandler handler(target.get());
    QVERIFY(target->acceptDrops());

    target.reset();

    // 处理器仍可安全使用静态接口，析构（函数返回时）也不能崩
    QVERIFY(UrlDropHandler::localPaths(nullptr).isEmpty());
}

void UrlDropHandlerTest::dragMove_becomingUnacceptable_resetsState()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("switch.txt"));
    QVERIFY(!filePath.isEmpty());

    QWidget target;
    UrlDropHandler handler(&target);
    QSignalSpy activeSpy(&handler, &UrlDropHandler::dragActiveChanged);
    QSignalSpy movedSpy(&handler, &UrlDropHandler::dragMoved);

    QMimeData fileMime;
    fillUrlMime(fileMime, {QUrl::fromLocalFile(filePath)});
    QDragEnterEvent enter(QPoint(5, 5), Qt::CopyAction, &fileMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &enter);
    QCOMPARE(activeSpy.count(), 1);

    // 同一窗口上换成「不含本地文件」的拖拽：必须复位状态并发 false，
    // 否则上游会一直以为拖入高亮还亮着
    QMimeData textMime;
    textMime.setText(QStringLiteral("只是文本"));
    QDragMoveEvent move(QPoint(6, 6), Qt::CopyAction, &textMime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &move);
    QVERIFY(!move.isAccepted());
    QCOMPARE(activeSpy.count(), 2);
    QCOMPARE(activeSpy.at(1).at(0).toBool(), false);
    QCOMPARE(movedSpy.count(), 0);
}

QTEST_MAIN(UrlDropHandlerTest)

#include "tst_urldrophandler.moc"
