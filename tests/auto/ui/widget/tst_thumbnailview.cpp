/**
 * @file   tst_thumbnailview.cpp
 * @brief  预览条悬停放大用例：静止布局、统一内核放大、贴边生长、回落与动画中点击命中。
 *
 * @details
 * 真实 DWM 缩略图需要桌面合成器，无头平台只能验证布局与动画这条几何链路：
 * ThumbnailView 在 minimal / offscreen 平台跳过 DwmRegisterThumbnail（关系句柄留 0），
 * 但槽矩形、窗口几何、命中测试与动画与真机走同一套代码。
 * 无头虚拟屏幕只有 240×320（比预览条还窄，位置会被夹成固定值），
 * 用例用 setScreenAreaForTesting 指定一块 1920×1080 的可预测可用区。
 *
 * 动画不依赖真实定时器节拍：用例先接管动画器（setActive(false)），再用
 * advanceForTesting() 按固定步长把弹簧推到收敛，于是「静止布局逐像素一致」与
 * 「离开后逐像素回到静止」这类断言可以确定性地比较。接管动画器时一并把几何提交的
 * 60fps 节流关掉（setCommitIntervalForTesting(0)）：逐像素断言需要每一帧都落地；
 * 节流本身由 commit_throttlesGeometryAtDwmCadence 单独覆盖。
 *
 * 静止布局的基准仍是旧固定槽宽公式：两侧内边距 + 3×200 槽 + 2×8 间距，
 * 整条高 120 + 2×8；悬停放大的基准是「悬停槽变大、相邻槽被挤开、整条变宽变高」。
 */
#include <QEnterEvent>
#include <QtTest>

#include "dock/DockLayout.hpp"
#include "ui/common/MagnifyAnimator.hpp"
#include "ui/common/MagnifyAnimatorTestApi.hpp"
#include "ui/dock/ThumbnailView.hpp"
#include "ui/dock/ThumbnailViewTestApi.hpp"

using my_dock::ui::MagnifyAnimatorTestApi;

using my_dock::ui::MagnifyAnimator;
using my_dock::ui::ThumbnailView;
using my_dock::ui::ThumbnailViewTestApi;

namespace
{
/// 预览条槽基准宽度（与 ThumbnailView::kSlotWidth 一致）。
constexpr qint32 kBaseWidth = 200;
/// 预览条槽基准高度（与 ThumbnailView::kSlotHeight 一致）。
constexpr qint32 kBaseHeight = 120;
/// 槽间距（与 ThumbnailView::kSlotSpacing 一致）。
constexpr qint32 kSpacing = 8;
/// 预览条内边距（与 ThumbnailView::kPadding 一致）。
constexpr qint32 kPadding = 8;
/// 相邻槽在静止布局里的中心距：槽宽 + 间距。
constexpr qint32 kStaticCenterGap = kBaseWidth + kSpacing;
/// 3 个槽时静止布局的窗口宽度：两侧内边距 + 3 个槽 + 2 段间距。
constexpr qint32 kStaticPanelWidth = 3 * kBaseWidth + 2 * kSpacing + 2 * kPadding;
/// 推到收敛用的推进步数：1/120 s 一步共 1.5 s，远超弹簧收敛所需（约 0.3 s）。
constexpr qsizetype kSettleSteps = 180;
/// 单步推进的秒数：60fps 的一半步长，保证积分精度足够做逐像素断言。
constexpr qreal kStepSeconds = 1.0 / 120.0;

/**
 * @brief 用例使用的屏幕可用区：够大，预览条不会因为夹取而偏离按边摆放的结果。
 * @return 可用区矩形。
 */
QRect screenArea()
{
    return QRect(0, 0, 1920, 1080);
}

/**
 * @brief 造一组「句柄 + 标题」的缩略图输入。
 * @param count 个数。
 * @return 句柄从 1 递增的列表。
 */
QList<QPair<quintptr, QString>> makeHandles(qsizetype count)
{
    QList<QPair<quintptr, QString>> handles;
    for (qsizetype index = 0; index < count; ++index)
    {
        handles.append(
            {static_cast<quintptr>(index + 1), QStringLiteral("窗口 %1").arg(index + 1)});
    }
    return handles;
}

/**
 * @brief 给预览条发一个「光标在客户区某点」的鼠标移动事件。
 * @param view 预览条。
 * @param position 客户区坐标。
 */
void sendMouseMove(QWidget& view, const QPoint& position)
{
    QMouseEvent event(QEvent::MouseMove, QPointF(position), QPointF(view.mapToGlobal(position)),
                      Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &event);
}

/**
 * @brief 给预览条发鼠标进入事件（不发 mouseMove）。
 * @param view 预览条。
 * @param position 客户区坐标；全局坐标由 mapToGlobal 换算，和真实事件一致。
 */
void sendMouseEnter(QWidget& view, const QPoint& position)
{
    const QPointF local(position);
    const QPointF global(view.mapToGlobal(position));
    QEnterEvent event(local, local, global);
    QCoreApplication::sendEvent(&view, &event);
}

/**
 * @brief 给预览条发鼠标离开事件。
 * @param view 预览条。
 */
void sendMouseLeave(QWidget& view)
{
    QEvent event(QEvent::Leave);
    QCoreApplication::sendEvent(&view, &event);
}

/**
 * @brief 给预览条发左键释放事件。
 * @param view 预览条。
 * @param position 客户区坐标。
 */
void sendMouseRelease(QWidget& view, const QPoint& position)
{
    QMouseEvent event(QEvent::MouseButtonRelease, QPointF(position),
                      QPointF(view.mapToGlobal(position)), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &event);
}

/**
 * @brief 取矩形的中心（用起点 + 半长，避免 QRect::center() 对偶数边长向下取整）。
 * @param rect 矩形。
 * @return 中心点。
 */
QPoint centerOf(const QRect& rect)
{
    return QPoint(rect.x() + rect.width() / 2, rect.y() + rect.height() / 2);
}

/**
 * @brief 接管定时器：之后的动画只由用例手动推进，并且每帧都立即提交几何。
 * @param view 预览条。
 * @return 动画器指针。
 * @note 关掉 60fps 提交节流：逐像素断言需要每一帧的槽矩形与窗口几何都落地。
 *       节流本身由 commit_throttlesGeometryAtDwmCadence 用默认间隔单独覆盖。
 */
MagnifyAnimator* takeOverAnimation(ThumbnailView& view)
{
    MagnifyAnimator* animator = ThumbnailViewTestApi::animator(view);
    animator->setActive(false);
    ThumbnailViewTestApi::setCommitInterval(view, 0);
    return animator;
}

/**
 * @brief 按固定步长推进放大动画若干帧。
 * @param view  预览条。
 * @param steps 步数。
 * @note 每次推进真的会发出 updated()，所以槽矩形、窗口几何与命中矩阵都是逐帧更新的。
 */
void advanceFrames(ThumbnailView& view, qsizetype steps)
{
    for (qsizetype step = 0; step < steps; ++step)
    {
        MagnifyAnimatorTestApi::advance(*ThumbnailViewTestApi::animator(view), kStepSeconds);
    }
}

/**
 * @brief 把放大动画推到收敛。
 * @param view 预览条。
 * @note 收敛时动画器会把两根弹簧直接吸附到目标值，倍率因此**精确**等于目标，
 *       静止布局的逐像素断言才能成立。
 */
void settleAnimation(ThumbnailView& view)
{
    advanceFrames(view, kSettleSteps);
}

/**
 * @brief 把客户区矩形换算成屏幕坐标。
 * @param view 预览条。
 * @param rect 客户区矩形。
 * @return 屏幕坐标矩形。
 */
QRect toGlobal(const QWidget& view, const QRect& rect)
{
    return QRect(view.mapToGlobal(rect.topLeft()), rect.size());
}

/**
 * @brief 判断一组槽矩形是否都有效：有尺寸、不小于基准、彼此不重叠、都落在窗口内。
 * @param rects 当前帧槽矩形（客户区坐标）。
 * @param size  窗口尺寸。
 * @return 全部合法返回 true。
 * @note 参数名不能叫 `slots`：Qt 把它定义成空宏（`public slots:` 语法），会被预处理掉。
 */
bool slotsAreSane(const QList<QRect>& rects, const QSize& size)
{
    if (rects.isEmpty())
    {
        return false;
    }
    const QRect panel(QPoint(0, 0), size);
    for (qsizetype index = 0; index < rects.size(); ++index)
    {
        const QRect rect = rects.at(index);
        if (rect.width() < kBaseWidth || rect.height() < kBaseHeight)
        {
            return false;
        }
        if (!panel.contains(rect))
        {
            return false;
        }
        if (index > 0 && rect.intersects(rects.at(index - 1)))
        {
            return false;
        }
    }
    return true;
}
}  // namespace

/**
 * @brief 预览条用例夹具。
 */
class ThumbnailViewTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 没设置 MYDOCK_GUI_TESTS 时跳过：这些用例要真实的 QWidget 环境。
     */
    void initTestCase();

    /**
     * @brief show() 后是静止布局：尺寸与槽矩形等于固定槽宽的旧公式，底边贴住图标上方。
     */
    void show_buildsStaticLayout();

    /**
     * @brief 四条停靠边悬停后：悬停槽变大、相邻槽被挤开、整条变宽变高、贴 dock 的边不动。
     */
    void hover_growsSlotAndPushesNeighbours();

    /**
     * @brief 靠近屏幕边缘时倍率被内核压进可用余量：仍然放大，但绝不越出可用区。
     */
    void hover_limitsGrowthNearScreenEdge();

    /**
     * @brief 放大后的槽按当前帧命中；动画进行中点击也落到正确的槽。
     */
    void click_hitsCurrentSlotRects();

    /**
     * @brief 光标弹簧从右侧冲回左内边距时过冲到负值，放大也不能塌回静止布局。
     */
    void cursorSpring_keepsMagnifyWhenOvershootingLeftPadding();

    /**
     * @brief 只发 Enter 不发 mouseMove：强度升到 1，且峰值跟着指针落在指针下的槽上。
     */
    void enterEvent_feedsCursorWithoutMouseMove();

    /**
     * @brief 几何与 DWM 按约 60fps 提交而不是弹簧的 5ms 节拍，最后一帧仍会被补提交。
     */
    void commit_throttlesGeometryAtDwmCadence();

    /**
     * @brief hide() 把强度与光标一起归零并清空槽矩形，不留上一轮的状态。
     */
    void hide_resetsAnimatorState();
};

void ThumbnailViewTest::initTestCase()
{
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI 用例默认跳过；设置 MYDOCK_GUI_TESTS=1 运行");
    }
}

void ThumbnailViewTest::show_buildsStaticLayout()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    // 隐藏状态下没有槽矩形，也没有悬停槽
    QVERIFY(ThumbnailViewTestApi::slotRects(view).isEmpty());
    QCOMPARE(ThumbnailViewTestApi::hoverSlot(view), qsizetype(-1));

    const QRect anchor(900, 500, 48, 48);
    view.show(makeHandles(3), anchor, Qt::BottomEdge);
    QVERIFY(view.isVisible());
    QCOMPARE(ThumbnailViewTestApi::hoverSlot(view), qsizetype(-1));

    // 静止布局与固定槽宽的旧布局一致：3 个 200×120 槽 + 2 段间距 + 两侧内边距
    QCOMPARE(view.size(),
             QSize(3 * kBaseWidth + 2 * kSpacing + 2 * kPadding, kBaseHeight + 2 * kPadding));
    const QList<QRect> slotRects = ThumbnailViewTestApi::slotRects(view);
    QCOMPARE(slotRects.size(), qsizetype(3));
    QVERIFY2(slotsAreSane(slotRects, view.size()), "static slots must be sane");
    for (qsizetype index = 0; index < slotRects.size(); ++index)
    {
        QCOMPARE(slotRects.at(index),
                 QRect(kPadding + static_cast<qint32>(index) * kStaticCenterGap, kPadding,
                       kBaseWidth, kBaseHeight));
    }
    // 静止时整条预览条就是内核「倍率 1.0、零增长」的结果：没有任何多余的位移
    QCOMPARE(ThumbnailViewTestApi::animator(view)->amount(), 0.0);

    // 底边停靠：底边贴住图标上方一个间隙，且不压住触发图标
    QCOMPARE(view.pos().y() + view.size().height() + my_dock::dock::kPreviewPanelGap, anchor.top());
    QVERIFY2(!QRect(view.pos(), view.size()).intersects(anchor),
             "preview must not cover the trigger icon");

    // 空列表等价于 hide()：不留槽矩形
    const QList<QPair<quintptr, QString>> none;
    view.show(none, anchor, Qt::BottomEdge);
    QVERIFY(!view.isVisible());
    QVERIFY(ThumbnailViewTestApi::slotRects(view).isEmpty());
}

void ThumbnailViewTest::hover_growsSlotAndPushesNeighbours()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    const QRect anchor(900, 500, 48, 48);
    const QList<QPair<quintptr, QString>> handles = makeHandles(3);

    // 四条停靠边都要成立：悬停第一个槽（左端），贴 dock 的边固定，增长朝屏幕内侧
    for (const Qt::Edge edge : {Qt::BottomEdge, Qt::TopEdge, Qt::LeftEdge, Qt::RightEdge})
    {
        view.show(handles, anchor, edge);
        MagnifyAnimator* animator = takeOverAnimation(view);
        const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
        QCOMPARE(staticSlots.size(), qsizetype(3));
        const QRect staticFrame = view.geometry();
        // 静止布局里悬停槽中心对应的屏幕点：放大过程中光标始终停在这里
        const QPoint staticCursor = view.mapToGlobal(centerOf(staticSlots.at(0)));

        sendMouseMove(view, centerOf(staticSlots.at(0)));
        QCOMPARE(ThumbnailViewTestApi::hoverSlot(view), qsizetype(0));
        settleAnimation(view);
        // 强度收敛到 1：倍率上界等于 kPreviewHoverScale
        QCOMPARE(animator->amount(), 1.0);

        const QList<QRect> grownSlots = ThumbnailViewTestApi::slotRects(view);
        QCOMPARE(grownSlots.size(), qsizetype(3));
        QVERIFY2(slotsAreSane(grownSlots, view.size()), "magnified slots must be sane");

        // 1. 悬停槽变宽变高（宽高同乘倍率，缩略图宽高比不变）
        QVERIFY2(grownSlots.at(0).width() > staticSlots.at(0).width(), "hovered slot must widen");
        QVERIFY2(grownSlots.at(0).height() > staticSlots.at(0).height(),
                 "hovered slot must grow taller");
        // 2. 相邻槽被挤开：中心距大于静止槽距
        const QPoint hoveredCenter = centerOf(grownSlots.at(0));
        const QPoint neighbourCenter = centerOf(grownSlots.at(1));
        QVERIFY2(neighbourCenter.x() - hoveredCenter.x() > kStaticCenterGap,
                 "neighbour slot must be pushed away from the hovered one");
        // 3. 远离悬停处的那一侧增长明显更小：高斯衰减，不是整排一起变大
        QVERIFY2(grownSlots.at(2).width() < grownSlots.at(1).width(),
                 "far slot must grow less than the neighbour");

        // 4. 整条预览条变宽、变高：窗口背景跟着槽一起长
        const QRect grownFrame = view.geometry();
        QVERIFY2(grownFrame.width() > staticFrame.width(), "panel must widen");
        QVERIFY2(grownFrame.height() > staticFrame.height(), "panel must grow taller");

        // 5. 贴 dock 的近边不动，只朝屏幕内侧长
        switch (edge)
        {
            case Qt::BottomEdge:
                QCOMPARE(grownFrame.bottom(), staticFrame.bottom());
                QVERIFY2(grownFrame.top() < staticFrame.top(), "bottom dock must grow upwards");
                break;
            case Qt::TopEdge:
                QCOMPARE(grownFrame.top(), staticFrame.top());
                QVERIFY2(grownFrame.bottom() > staticFrame.bottom(),
                         "top dock must grow downwards");
                break;
            case Qt::LeftEdge:
                QCOMPARE(grownFrame.left(), staticFrame.left());
                QVERIFY2(grownFrame.right() > staticFrame.right(), "left dock must grow rightward");
                break;
            case Qt::RightEdge:
            default:
                QCOMPARE(grownFrame.right(), staticFrame.right());
                QVERIFY2(grownFrame.left() < staticFrame.left(), "right dock must grow leftward");
                break;
        }

        // 6. 悬停槽不再钉在静止屏幕位置：左 / 右停靠时朝 dock 那侧的 slack 为 0，
        //    增长全部导向另一侧，悬停槽中心必然外移（旧实现会做平移补偿把它钉住）
        if (edge == Qt::LeftEdge || edge == Qt::RightEdge)
        {
            const qint32 shift = (view.pos() + centerOf(grownSlots.at(0))).x() - staticCursor.x();
            QVERIFY2(qAbs(shift) > 8, "hovered slot must not be pinned to its static position");
        }

        // 7. 不钉位置，但也不能让缩略图从光标下滑走：光标仍在放大后的悬停槽里
        QVERIFY2(toGlobal(view, grownSlots.at(0)).contains(staticCursor),
                 "cursor must stay over the hovered slot");

        // 8. 离开：强度回到 0，窗口位置、尺寸与槽矩形逐像素回到静止布局
        sendMouseLeave(view);
        QCOMPARE(ThumbnailViewTestApi::hoverSlot(view), qsizetype(-1));
        settleAnimation(view);
        QCOMPARE(animator->amount(), 0.0);
        QCOMPARE(view.geometry(), staticFrame);
        QCOMPARE(ThumbnailViewTestApi::slotRects(view), staticSlots);
    }
}

void ThumbnailViewTest::hover_limitsGrowthNearScreenEdge()
{
    ThumbnailView view;
    // 预览条比可用区还宽的窄屏：静止布局已经被夹到左边，左侧余量为 0，
    // 右侧只剩 68px。内核会先按侧夹取、把增长全导向右侧，再不够就压低倍率，
    // 而不是让槽重叠或把窗口顶出可用区
    const QRect narrow(0, 0, 700, 1080);
    ThumbnailViewTestApi::setScreenArea(view, narrow);
    const QRect anchor(60, 900, 48, 48);
    view.show(makeHandles(3), anchor, Qt::BottomEdge);
    MagnifyAnimator* animator = takeOverAnimation(view);

    const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
    const QRect staticFrame = view.geometry();
    QCOMPARE(staticFrame.left(), narrow.left());

    sendMouseMove(view, centerOf(staticSlots.at(0)));
    settleAnimation(view);
    QCOMPARE(animator->amount(), 1.0);

    const QList<QRect> grownSlots = ThumbnailViewTestApi::slotRects(view);
    QVERIFY2(slotsAreSane(grownSlots, view.size()), "magnified slots must be sane");
    // 仍然放大：单侧余量为 0 只限制方向，不禁止放大
    QVERIFY2(grownSlots.at(0).width() > staticSlots.at(0).width(), "hovered slot must widen");
    QVERIFY2(view.width() > staticFrame.width(), "panel must widen");
    // 但绝不越出可用区：增长全在右侧余量里，左边贴住可用区（dock 那一侧）不动
    QVERIFY2(narrow.contains(view.geometry()), "panel must stay inside the screen area");
    QCOMPARE(view.geometry().left(), staticFrame.left());
}

void ThumbnailViewTest::click_hitsCurrentSlotRects()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    const QRect anchor(900, 500, 48, 48);
    const QList<QPair<quintptr, QString>> handles = makeHandles(3);
    view.show(handles, anchor, Qt::BottomEdge);
    takeOverAnimation(view);

    QSignalSpy spy(&view, &ThumbnailView::slotActivated);

    // 悬停最后一个槽并等动画收敛：槽被放大，右下角已经落在静止布局的槽外
    const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
    sendMouseMove(view, centerOf(staticSlots.at(2)));
    settleAnimation(view);
    const QList<QRect> grownSlots = ThumbnailViewTestApi::slotRects(view);
    const QRect grown = grownSlots.at(2);
    QVERIFY(grown.width() > staticSlots.at(2).width());

    // 用放大后槽的右下角附近点击：静止布局里这个点不在该槽内，命中必须用当前槽矩形
    const QPoint grownProbe(grown.x() + grown.width() - 3, grown.y() + grown.height() - 3);
    QVERIFY2(!staticSlots.at(2).contains(grownProbe),
             "probe must lie outside the static slot rect");
    sendMouseRelease(view, grownProbe);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).value<quintptr>(), handles.at(2).first);

    // 动画进行中就点：只推进几帧，槽已经长大但还没到峰值，命中仍要读当前帧矩形
    sendMouseLeave(view);
    settleAnimation(view);
    QCOMPARE(ThumbnailViewTestApi::animator(view)->amount(), 0.0);
    sendMouseMove(view, centerOf(ThumbnailViewTestApi::slotRects(view).at(1)));
    advanceFrames(view, 6);
    const QRect middle = ThumbnailViewTestApi::slotRects(view).at(1);
    QVERIFY2(middle.width() > staticSlots.at(1).width() + 4,
             "mid-animation slot must already be wider than the static one");
    const QPoint midProbe(middle.x() + middle.width() - 2, centerOf(middle).y());
    QVERIFY2(!staticSlots.at(1).contains(midProbe),
             "mid-animation probe must lie outside the static slot rect");
    sendMouseRelease(view, midProbe);
    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(1).at(0).value<quintptr>(), handles.at(1).first);
}

void ThumbnailViewTest::cursorSpring_keepsMagnifyWhenOvershootingLeftPadding()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    const QRect anchor(900, 500, 48, 48);
    view.show(makeHandles(3), anchor, Qt::BottomEdge);
    MagnifyAnimator* animator = takeOverAnimation(view);

    const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
    const QRect staticFrame = view.geometry();

    // 先在最后一个槽上放大到收敛
    sendMouseMove(view, centerOf(staticSlots.at(2)));
    settleAnimation(view);
    QVERIFY2(view.width() > staticFrame.width(), "panel must be grown before the return move");

    // 光标移进左内边距：静止坐标是负的，被 setCursor 夹到 0；弹簧从右侧冲回 0 时会过冲。
    // 阻尼比 0.9 的弹簧过冲幅度受动画器的吸附容差限制（约 0.05px），但足以跨过 0：
    // 若把弹簧值原样喂给内核，过冲到负值的那一帧会被当成「没有光标」直接塌回静止布局
    sendMouseMove(view, QPoint(kPadding / 2, kBaseHeight / 2));
    for (qsizetype frame = 0; frame < 120; ++frame)
    {
        advanceFrames(view, 1);
        QVERIFY2(view.width() > staticFrame.width(),
                 "magnify must not collapse while the cursor spring overshoots");
        QVERIFY2(ThumbnailViewTestApi::slotRects(view).at(0).width() >= staticSlots.at(0).width(),
                 "slot must not shrink below the base width on an overshoot frame");
    }

    settleAnimation(view);
    QCOMPARE(animator->amount(), 1.0);
    QVERIFY2(view.width() > staticFrame.width(), "panel must stay grown at the end");
    QVERIFY2(slotsAreSane(ThumbnailViewTestApi::slotRects(view), view.size()),
             "magnified slots must be sane");
}

void ThumbnailViewTest::enterEvent_feedsCursorWithoutMouseMove()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    const QRect anchor(900, 500, 48, 48);
    view.show(makeHandles(3), anchor, Qt::BottomEdge);
    MagnifyAnimator* animator = takeOverAnimation(view);

    const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
    // 只发 Enter、不发 mouseMove：面板在静止光标下「长」出来的那条路径
    sendMouseEnter(view, centerOf(staticSlots.at(2)));
    QCOMPARE(ThumbnailViewTestApi::hoverSlot(view), qsizetype(2));

    settleAnimation(view);
    QCOMPARE(animator->amount(), 1.0);

    const QList<QRect> grownSlots = ThumbnailViewTestApi::slotRects(view);
    QVERIFY2(slotsAreSane(grownSlots, view.size()), "magnified slots must be sane");
    // 峰值必须落在指针下的槽：Enter 不喂光标的话内核拿默认 0，会放大第 0 槽
    QVERIFY2(grownSlots.at(2).width() > grownSlots.at(1).width(),
             "peak must follow the pointer, not slot 0");
    QVERIFY2(grownSlots.at(1).width() > grownSlots.at(0).width(),
             "peak must follow the pointer, not slot 0");
    QVERIFY2(grownSlots.at(0).width() <= staticSlots.at(0).width() + 4,
             "slot 0 must stay near the base width");
}

void ThumbnailViewTest::commit_throttlesGeometryAtDwmCadence()
{
    const QRect anchor(900, 500, 48, 48);
    const QList<QPair<quintptr, QString>> handles = makeHandles(3);

    // 参照：关掉节流，逐帧提交，拿到收敛后的几何与槽矩形
    ThumbnailView reference;
    ThumbnailViewTestApi::setScreenArea(reference, screenArea());
    reference.show(handles, anchor, Qt::BottomEdge);
    ThumbnailViewTestApi::animator(reference)->setActive(false);
    ThumbnailViewTestApi::setCommitInterval(reference, 0);
    const QPoint hoverPoint = centerOf(ThumbnailViewTestApi::slotRects(reference).at(2));
    sendMouseMove(reference, hoverPoint);
    settleAnimation(reference);
    const QRect grownFrame = reference.geometry();
    const QList<QRect> grownSlots = ThumbnailViewTestApi::slotRects(reference);
    QVERIFY(grownFrame.width() > kStaticPanelWidth);
    // 亚像素帧不会重复提交：收敛尾段的槽矩形完全相同
    QVERIFY2(ThumbnailViewTestApi::commitCount(reference) < kSettleSteps,
             "sub-pixel frames must not re-commit the geometry");

    // 被测：保留默认的 60fps 提交节流，弹簧仍按固定步长跑满 180 帧
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    view.show(handles, anchor, Qt::BottomEdge);
    ThumbnailViewTestApi::animator(view)->setActive(false);
    sendMouseMove(view, hoverPoint);
    settleAnimation(view);
    // 提交次数远小于弹簧帧数：几何没有逐拍 SetWindowPos、DWM 也没有逐拍刷新
    QVERIFY2(ThumbnailViewTestApi::commitCount(view) < 20,
             "geometry commits must be throttled to the DWM composite cadence");
    // 节流窗口里被丢掉的那一帧由一次性定时器补上：最终几何与逐帧提交完全一致
    QTRY_COMPARE_WITH_TIMEOUT(view.geometry(), grownFrame, 2000);
    QCOMPARE(ThumbnailViewTestApi::slotRects(view), grownSlots);
}

void ThumbnailViewTest::hide_resetsAnimatorState()
{
    ThumbnailView view;
    ThumbnailViewTestApi::setScreenArea(view, screenArea());
    const QRect anchor(900, 500, 48, 48);
    view.show(makeHandles(3), anchor, Qt::BottomEdge);
    MagnifyAnimator* animator = takeOverAnimation(view);

    const QList<QRect> staticSlots = ThumbnailViewTestApi::slotRects(view);
    sendMouseMove(view, centerOf(staticSlots.at(1)));
    settleAnimation(view);
    QCOMPARE(animator->amount(), 1.0);
    QVERIFY(animator->cursor() > 0.0);

    // hide() 必须把强度与光标一起归零：只归零强度会让弹簧冻结在 ~1，
    // 下一轮 show() 的 snapTo 之前那段窗口里还带着上一轮的值
    view.hide();
    QCOMPARE(animator->amount(), 0.0);
    QCOMPARE(animator->cursor(), 0.0);
    QVERIFY(ThumbnailViewTestApi::slotRects(view).isEmpty());
}

QTEST_MAIN(ThumbnailViewTest)

#include "tst_thumbnailview.moc"
