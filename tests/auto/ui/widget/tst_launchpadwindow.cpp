/**
 * @file   tst_launchpadwindow.cpp
 * @brief  LaunchPadWindow 的窗口层测试：假数据源、设置生效、滚动、键盘导航与右键菜单。
 *
 * @details
 * 这里用纯内存的 FakeSource 实现 launcher::LaunchPadSource，
 * 因此测试不需要链接数据层实现。
 * 用例只断言窗口层自己的状态（条目数、选中项、滚动偏移、可见性、菜单项与信号），
 * 不校验像素，避免在无头平台与不同 DPI 下抖动。
 *
 * 右键菜单与批量编辑的用例走 `MYDOCK_TESTING` 门控的钩子：
 * `setEntriesForTesting()` 直接注入条目，`createContextMenuForTesting() ` 取菜单而不 exec()
 * （exec() 会阻塞事件循环，用例会挂住），`badgeCenterForTesting()` 给出角标中心点后
 * 用真实鼠标事件点击，因此覆盖的是与用户点击同一条代码路径。
 * `setSettingsForTesting()` + `backgroundReloadCountForTesting()` 用来断言
 * 「运行中改设置后 refresh() 会让背景按新参数重绘」，同样不依赖像素。
 *
 * @note
 * - GUI 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`；宿主上可用
 *   `QT_QPA_PLATFORM=minimal` 快速自查。
 * - 导航断言不依赖真实桌面，只读窗口层自己的状态。
 * - 两个可选的环境变量用于人工核对画面（不影响断言）：
 *   `MYDOCK_LAUNCHPAD_SNAPSHOT` 渲染普通网格，`MYDOCK_LAUNCHPAD_BATCH_SNAPSHOT`
 *   渲染批量编辑态的角标。
 */
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QScopedPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtMath>
#include <array>

#include <QtTest/QtTest>

#include "launcher/LaunchPadModel.hpp"
#include "launcher/LaunchPadModelTestApi.hpp"
using my_dock::launcher::LaunchPadModelTestApi;

#include "launcher/LaunchPadSlide.hpp"
#include "ui/common/UrlDropHandler.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "ui/launchpad/LaunchPadWindowTestApi.hpp"

using my_dock::ui::LaunchPadWindowTestApi;

namespace
{
/**
 * @brief 造一条测试条目。
 * @param index 序号，用于生成 id 与名称。
 * @param target 启动目标；为空时用不存在的本地路径。
 * @return 条目。
 */
my_dock::launcher::LaunchEntry makeEntry(qsizetype index, const QString& target = QString())
{
    my_dock::launcher::LaunchEntry entry;
    entry.id = QStringLiteral("id-%1").arg(static_cast<qlonglong>(index));
    entry.name = QStringLiteral("App %1").arg(static_cast<qlonglong>(index));
    entry.target =
        target.isEmpty()
            ? QStringLiteral("C:/my_dock_test/missing-%1.exe").arg(static_cast<qlonglong>(index))
            : target;
    entry.source = my_dock::launcher::EntrySource::Programs;
    return entry;
}

/**
 * @brief 造 count 条测试条目。
 * @param count 条目数。
 * @return 条目列表。
 */
QList<my_dock::launcher::LaunchEntry> makeEntries(qsizetype count)
{
    QList<my_dock::launcher::LaunchEntry> entries;
    for (qsizetype index = 0; index < count; ++index)
    {
        entries.append(makeEntry(index));
    }
    return entries;
}

/**
 * @brief 在临时目录里造一个占位文件（拖入判定要求路径真实存在）。
 * @param dir 临时目录。
 * @param name 文件名。
 * @return 文件绝对路径；写不进去时返回空串。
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
 * @brief 按文案在菜单里找动作。
 * @param menu 目标菜单。
 * @param text 动作文案（不含助记符，本项目的菜单项都不带 &）。
 * @return 找到的动作；没有该项返回 nullptr。
 */
QAction* actionByText(QMenu* menu, const QString& text)
{
    const QList<QAction*> actions = menu->actions();
    for (QAction* action : actions)
    {
        if (action->text() == text)
        {
            return action;
        }
    }
    return nullptr;
}
/**
 * @brief 纯内存假数据源：条目名称形如 `App 0`，过滤按名称子串匹配。
 */
class FakeSource final : public my_dock::launcher::LaunchPadSource
{
public:
    /**
     * @brief 构造假数据源。
     * @param entryCount 条目数量。
     */
    FakeSource(qsizetype entryCount)
    {
        m_settings.iconSize = 48;
        m_settings.showNames = true;
        m_settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::SystemWallpaper;
        m_settings.backgroundBlur = 0;
        m_settings.backgroundOpacity = my_dock::launcher::kDefaultBackgroundOpacity;

        for (qsizetype index = 0; index < entryCount; ++index)
        {
            my_dock::launcher::LaunchEntry entry;
            entry.id = QStringLiteral("id-%1").arg(static_cast<qlonglong>(index));
            entry.name = QStringLiteral("App %1").arg(static_cast<qlonglong>(index));
            // 用不存在的本地路径作 target：万一有回归让按键/点击真的启动了条目，
            // openUrl 也只会失败返回，不会在测试机上拉起浏览器或应用
            entry.target =
                QStringLiteral("C:/my_dock_test/missing-%1.exe").arg(static_cast<qlonglong>(index));
            entry.source = my_dock::launcher::EntrySource::Programs;
            m_entries.append(entry);
        }
    }

    QList<my_dock::launcher::LaunchEntry> entries() const override
    {
        return m_entries;
    }

    QList<my_dock::launcher::LaunchEntry> filter(const QString& query) const override
    {
        if (query.trimmed().isEmpty())
        {
            return m_entries;
        }
        QList<my_dock::launcher::LaunchEntry> matched;
        for (const my_dock::launcher::LaunchEntry& entry : m_entries)
        {
            if (entry.name.contains(query, Qt::CaseInsensitive))
            {
                matched.append(entry);
            }
        }
        return matched;
    }

    const my_dock::launcher::LaunchPadSettings& settings() const override
    {
        return m_settings;
    }

    void recordLaunch(const QString& id) override
    {
        // 窗口层只要求「启动前调用一次」：这里记录下来供用例断言「启动的是哪一条」
        m_launchedIds.append(id);
    }

    /**
     * @brief 已记录的启动条目 id，按调用顺序。
     * @return id 列表。
     */
    const QStringList& launchedIds() const
    {
        return m_launchedIds;
    }

private:
    my_dock::launcher::LaunchPadSettings m_settings;  ///< 测试用的外观设置
    QList<my_dock::launcher::LaunchEntry> m_entries;  ///< 全量条目
    QStringList m_launchedIds;                        ///< recordLaunch 依次记录的条目 id
};
}  // namespace

/**
 * @brief LaunchPadWindow 测试夹具。
 */
class LaunchPadWindowTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 退场动画：close() 不立即隐藏，播完后 closed 只发一次。
     */
    void slideAnimation_closeWaitsForExitWave();
    /**
     * @brief 入场方向跟随 dock 所在边：底边上滑、顶边下滑、左边右滑、右边左滑。
     */
    void slideAnimation_directionFollowsDockEdge();

    /**
     * @brief 波浪按列推进：同一列的格子同时起步，右侧的列更晚起步。
     */
    void slideAnimation_waveStaggersColumns();

    /**
     * @brief 点图标启动时立即收起：不播退场波浪，点击结束窗口就已隐藏。
     */
    void launchingEntry_closesWithoutExitWave();

    /**
     * @brief 绘制帧率四档映射到动画步进：30→33ms、60→16ms、90→11ms、120→8ms，越界值吸附。
     */
    void renderFps_updatesAnimationTimerInterval();
    /**
     * @brief GUI 测试默认不跑，未设置 MYDOCK_GUI_TESTS 时整体跳过。
     */
    void initTestCase();

    /**
     * @brief setSource(nullptr) 后窗口显示空态且绘制不崩。
     */
    void setSourceNull_showsEmptyState();

    /**
     * @brief 绑定数据源后条目数正确，页数按契约恒为 1（单页流式布局）。
     */
    void setSource_buildsPages();

    /**
     * @brief 滚动偏移在 0..maxScroll 之间夹取，滚轮能把内容滚上来。
     */
    void scrolling_clampedAtEdges();

    /**
     * @brief 方向键在网格内移动选中项（左右线性、上下整行）。
     */
    void arrowKeys_moveSelectionInGrid();

    /**
     * @brief 反复按方向键时选中项始终落在 0..n-1。
     */
    void selection_staysInRange();

    /**
     * @brief 方向键在首尾/无相邻行时保持选中项不动，不回跳到首尾条目。
     */
    void arrowKeys_stayPutAtEdges();

    /**
     * @brief Esc 关闭窗口（隐藏且发出 closed），不结束进程。
     */
    void escape_closesWindow();

    /**
     * @brief 过滤后没有选中项时直接按 Enter，应启动第一条（不是从空结果里瞎猜）。
     */
    void applyFilter_thenReturn_startsFirstResult();

    /**
     * @brief 首帧（图标还没预热）也能正常绘制，不崩、尺寸正确。
     */
    void firstFrame_paintsBeforeIconWarm();

    /**
     * @brief 条目一条都没有时不画网格：网格区里任何点都命不中条目。
     */
    void emptyEntries_drawsNoGrid();

    /**
     * @brief 空白处菜单的三项动作齐全，且「批量编辑」能进出批量编辑模式。
     */
    void blankMenu_hasThreeActionsAndTogglesBatchEditing();

    /**
     * @brief 空白处左键 / 右键都会退出批量编辑模式。
     */
    void blankArea_exitsBatchEditing();

    /**
     * @brief 图标菜单的四项动作齐全，且非本地目标时「打开文件位置」为 disabled。
     */
    void entryMenu_hasEntryActionsAndRevealDisabledForUri();

    /**
     * @brief 批量编辑态下点角标只发删除 / 编辑信号，不启动条目、不关窗口。
     */
    void batchBadges_emitOnlyBadgeSignals();

    /**
     * @brief 拖动物图标到另一个格子后发出 entryMoveRequested（窗口不改数据）。
     */
    void dragging_emitsMoveRequested();

    /**
     * @brief 拖到放置区域外松手：取消本次移动，不发 entryMoveRequested。
     */
    void dragging_outsideAreaCancelsMove();

    /**
     * @brief 普通态点空白处关闭启动台，编辑态点空白处只退出编辑。
     */
    void blankClick_closesOrExitsBatchEditing();

    /**
     * @brief 右键菜单刚收起时的那次空白单击不能关掉启动台（否则点菜单项会连带关闭）。
     */
    void blankClickRightAfterMenu_isIgnored();

    /**
     * @brief 拖到「最后一个图标之后的空格子」也要生效：落点夹到末尾。
     */
    void dragging_intoEmptyGridMovesToEnd();

    /**
     * @brief 网格块整体水平居中：首末格子中心的中点应接近窗口中心。
     */
    void flowGrid_isHorizontallyCentered();

    /**
     * @brief 多行网格：拖到第二行的格子也要能落点（跨行换位）。
     */
    void dragging_acrossRowsLandsOnTargetCell();

    /**
     * @brief 抓图标的边角拖动时，落点按「图标中心」判定而不是光标位置。
     */
    void dragging_judgesDropByIconCenter();

    /**
     * @brief 改 areaPercent 会改变放置区域（列数或可用区随之变小）。
     */
    void areaPercent_changesPlacementArea();

    /**
     * @brief areaPercent 为 100 且内容溢出时，滚动条仍必须完整落在窗口内。
     */
    void areaPercentFullWidth_keepsScrollBarInside();

    /**
     * @brief 运行中改背景模糊后 refresh() 必须触发一次背景重载（键也包含新参数）。
     */
    void refresh_reloadsBackgroundAfterBlurChange();

    /**
     * @brief 只改不透明度不会重新解码壁纸，而是由绘制阶段按新值叠加。
     */
    void opacityChange_repaintsWithoutReload();

    /**
     * @brief 纯色来源：首帧就画设置里的颜色，不生成壁纸位图，也不开系统模糊。
     */
    void solidSource_paintsConfiguredColorWithoutReload();

    /**
     * @brief 背景不透明度调到 0 时整屏视觉透明，但每个像素仍必须输入不透明。
     */
    void fullTransparency_stillBlocksInput();

    /**
     * @brief 外部拖入：拖动中出现虚线占位与让位动画，同时压掉悬停 / 选中 / 批量编辑。
     */
    void externalDrop_previewsInsertionAndSuppressesDecorations();

    /**
     * @brief 外部拖入松手：发出 entriesDropped，路径与插入下标都要对，占位随之收回。
     */
    void externalDrop_emitsEntriesDroppedWithIndex();

    /**
     * @brief 非本地 URL 的拖入被忽略：不进入拖动态、不发 entriesDropped。
     */
    void externalDrop_ignoresNonLocalUrls();

    /**
     * @brief 预览多占一格：内容高度/滚动范围 +1 行，被让位的末行与末尾追加位都可见且可恢复。
     */
    void externalDrop_previewKeepsBottomRowVisible();
};

void LaunchPadWindowTest::initTestCase()
{
    // 与 DockWindow_test 一致：窗口会干扰真实桌面，默认只跑非 GUI 用例
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; set MYDOCK_GUI_TESTS=1 to run");
    }
}

void LaunchPadWindowTest::setSourceNull_showsEmptyState()
{
    my_dock::ui::LaunchPadWindow window;
    window.setSource(nullptr);
    window.show();
    QTest::qWait(20);

    QCOMPARE(window.itemCount(), static_cast<qsizetype>(0));
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(-1));

    // 强制走一遍绘制：空数据源下不能访问悬垂指针
    const QImage rendered = window.grab().toImage();
    QVERIFY(!rendered.isNull());
}

void LaunchPadWindowTest::setSource_buildsPages()
{
    FakeSource source(7);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);

    // 流式布局：7 条条目全在同一个滚动列表里
    QCOMPARE(window.itemCount(), static_cast<qsizetype>(7));
    QVERIFY(window.source() == &source);

    // 空数据源只在作用域内断言，并在离开作用域前解绑：假数据源不能比窗口活得短，
    // 否则窗口会留下悬垂指针（QCOMPARE 失败提前 return 时同样安全）
    {
        FakeSource emptySource(0);
        window.setSource(&emptySource);
        QCOMPARE(window.itemCount(), static_cast<qsizetype>(0));
        window.setSource(nullptr);
    }
    // 作用域外只断言「已解绑」的契约，不再访问已销毁的数据源
    QVERIFY(window.source() == nullptr);
    QCOMPARE(window.itemCount(), static_cast<qsizetype>(0));
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(-1));

    // 可选：把画面渲染成 PNG，便于在沙盒或真实桌面里人工核对布局（不影响断言）。
    // 用法：MYDOCK_LAUNCHPAD_SNAPSHOT=<png 路径>，固定按 1280x800 渲染。
    // 用 WA_DontShowOnScreen 让窗口「可见」但不真的出现在桌面上：只有 isVisible() 为真，
    // 去抖定时器到点后才会解码壁纸，否则快照永远是兜底渐变。
    if (qEnvironmentVariableIsSet("MYDOCK_LAUNCHPAD_SNAPSHOT"))
    {
        my_dock::ui::LaunchPadWindow snapshot;
        snapshot.setAttribute(Qt::WA_DontShowOnScreen);
        snapshot.setSource(&source);
        snapshot.resize(1280, 800);
        snapshot.show();
        // 布局生效 + 去抖定时器（kBackgroundRefreshDelayMs）跑完壁纸解码
        QTest::qWait(1500);
        QVERIFY(snapshot.grab().save(qEnvironmentVariable("MYDOCK_LAUNCHPAD_SNAPSHOT")));
    }
}

void LaunchPadWindowTest::scrolling_clampedAtEdges()
{
    // 启动台是单页流式布局：这里验证滚动偏移的夹取（0..maxScroll）
    // 200 个条目在任何窗口尺寸下都会超出一屏（每行最多 12 列），保证一定能滚动
    FakeSource source(200);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    QVERIFY2(LaunchPadWindowTestApi::maxScroll(window) > 0, "200 items should overflow one screen");
    QCOMPARE(LaunchPadWindowTestApi::scrollOffset(window), static_cast<qint32>(0));

    // 往下滚过头：停在最大值
    LaunchPadWindowTestApi::setScrollOffset(window, 999999);
    QCOMPARE(LaunchPadWindowTestApi::scrollOffset(window),
             LaunchPadWindowTestApi::maxScroll(window));
    // 往上滚过头：停在 0
    LaunchPadWindowTestApi::setScrollOffset(window, -999999);
    QCOMPARE(LaunchPadWindowTestApi::scrollOffset(window), static_cast<qint32>(0));

    // 滚轮向下滚一格：偏移增加，格子整体上移
    const QPoint before = LaunchPadWindowTestApi::cellCenter(window, 0);
    QWheelEvent wheel(QPointF(100, 100), QPointF(100, 100), QPoint(0, 0), QPoint(0, -120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&window, &wheel);
    QVERIFY(LaunchPadWindowTestApi::scrollOffset(window) > 0);
    QVERIFY(LaunchPadWindowTestApi::cellCenter(window, 0).y() < before.y());
}

void LaunchPadWindowTest::arrowKeys_moveSelectionInGrid()
{
    // 方向键语义（流式布局）：左右线性移动一格，上下按「当前每行列数」整行移动，
    // 越界时停在原地
    // 40 条 → 至少两行，行内下移才有的可移
    FakeSource source(40);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);

    QTest::keyClick(&window, Qt::Key_Right);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));

    QTest::keyClick(&window, Qt::Key_Right);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(1));
    QTest::keyClick(&window, Qt::Key_Left);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));

    // 下移一行：目标落在下一行的同一列；只有一列时就是 +1
    QTest::keyClick(&window, Qt::Key_Down);
    const qsizetype afterDown = LaunchPadWindowTestApi::selectedIndex(window);
    QVERIFY2(afterDown > 0 && afterDown < window.itemCount(), "down should move to a later item");
    QTest::keyClick(&window, Qt::Key_Up);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));
}

void LaunchPadWindowTest::selection_staysInRange()
{
    FakeSource source(7);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);

    const std::array<Qt::Key, 4> keys = {Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down};
    for (qsizetype step = 0; step < 40; ++step)
    {
        QTest::keyClick(&window, keys[static_cast<std::size_t>(step % 4)]);
        const qsizetype selected = LaunchPadWindowTestApi::selectedIndex(window);
        QVERIFY(selected >= 0);
        QVERIFY(selected < window.itemCount());
    }
}

void LaunchPadWindowTest::arrowKeys_stayPutAtEdges()
{
    // 流式布局的每行列数由窗口宽度决定，所以这里只断言与列数无关的边界语义：
    // 无选中时方向键先选中第一个、左/上在首个条目处保持不动、右/下在末尾处保持不动
    FakeSource source(7);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);

    QTest::keyClick(&window, Qt::Key_Right);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));

    // 首格按左 / 上：不动
    QTest::keyClick(&window, Qt::Key_Left);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));
    QTest::keyClick(&window, Qt::Key_Up);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));

    // 一直往右按到最后一个条目，再按仍停住
    for (qsizetype i = 0; i < 20; ++i)
    {
        QTest::keyClick(&window, Qt::Key_Right);
    }
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), window.itemCount() - 1);
    QTest::keyClick(&window, Qt::Key_Down);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), window.itemCount() - 1);
}

void LaunchPadWindowTest::escape_closesWindow()
{
    FakeSource source(5);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);
    QVERIFY(window.isVisible());

    QSignalSpy closedSpy(&window, &my_dock::ui::LaunchPadWindow::closed);
    QTest::keyClick(&window, Qt::Key_Escape);

    QVERIFY(!window.isVisible());
    QCOMPARE(closedSpy.count(), 1);
}

void LaunchPadWindowTest::applyFilter_thenReturn_startsFirstResult()
{
    FakeSource source(3);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(20);

    // 打开时 applyFilter() 会把选中项重置为 -1：此时直接回车应启动当前页第一条，
    // 而不是「按了没反应」。假数据源的 target 都不存在，openUrl 只会失败返回
    window.refresh();
    QCOMPARE(window.itemCount(), static_cast<qsizetype>(3));
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(-1));

    QTest::keyClick(&window, Qt::Key_Return);
    QCOMPARE(source.launchedIds().size(), 1);
    QCOMPARE(source.launchedIds().first(), QStringLiteral("id-0"));
}

void LaunchPadWindowTest::firstFrame_paintsBeforeIconWarm()
{
    FakeSource source(6);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();

    // grab() 返回的是物理像素位图（带 devicePixelRatio），窗口尺寸是逻辑像素；
    // 125% / 150% 缩放的桌面上两者相差一个像素比，必须换算后再比较，
    // 否则用例会在高 DPI 环境（例如 Windows 沙盒默认 150%）里误报
    const auto matchesLogicalSize = [&window](const QPixmap& frame)
    {
        const QSizeF logical = frame.deviceIndependentSize();
        return qRound(logical.width()) == window.width() &&
               qRound(logical.height()) == window.height();
    };

    // show() 不跑事件循环：此刻图标预热批次（singleShot(0)）还没执行，
    // 首帧必须能完全走「占位方块」路径正常画出来
    const QPixmap firstFrame = window.grab();
    QVERIFY(!firstFrame.isNull());
    QVERIFY(matchesLogicalSize(firstFrame));
    QCOMPARE(window.itemCount(), static_cast<qsizetype>(6));

    // 事件循环跑起来后预热会逐批补齐，第二次截图同样要正常（不崩、不掉尺寸）
    QTest::qWait(300);
    const QPixmap warmedFrame = window.grab();
    QVERIFY(!warmedFrame.isNull());
    QVERIFY(matchesLogicalSize(warmedFrame));
}

void LaunchPadWindowTest::emptyEntries_drawsNoGrid()
{
    my_dock::ui::LaunchPadWindow window;
    // 空条目注入：窗口进入「还没添加图标」的空态
    LaunchPadWindowTestApi::setEntries(window, QList<my_dock::launcher::LaunchEntry>());
    window.show();
    QTest::qWait(20);

    QCOMPARE(window.itemCount(), static_cast<qsizetype>(0));

    // 网格不存在：按格子中心与整屏采样两条路径断言「命中任何格子都返回 -1」
    for (qsizetype local = 0; local < 8; ++local)
    {
        QCOMPARE(LaunchPadWindowTestApi::hitTest(window,
                                                 LaunchPadWindowTestApi::cellCenter(window, local)),
                 static_cast<qsizetype>(-1));
    }
    for (qint32 y = 0; y < window.height(); y += 40)
    {
        for (qint32 x = 0; x < window.width(); x += 40)
        {
            QCOMPARE(LaunchPadWindowTestApi::hitTest(window, QPoint(x, y)),
                     static_cast<qsizetype>(-1));
        }
    }

    // 空态同样要能正常绘制（首帧与事件循环跑完各一次）
    QVERIFY(!window.grab().isNull());
    QTest::qWait(120);
    QVERIFY(!window.grab().isNull());
}

void LaunchPadWindowTest::blankMenu_hasThreeActionsAndTogglesBatchEditing()
{
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何，之前 resize 会被覆盖）
    window.resize(1280, 800);
    QTest::qWait(40);

    QScopedPointer<QMenu> menu(LaunchPadWindowTestApi::createContextMenu(window, -1));
    QVERIFY(!menu.isNull());

    // 三项动作齐全；「使用帮助」不在本次范围内，不做断言
    QVERIFY(actionByText(menu.data(), QStringLiteral("设置面板")) != nullptr);
    QVERIFY(actionByText(menu.data(), QStringLiteral("批量编辑")) != nullptr);
    QVERIFY(actionByText(menu.data(), QStringLiteral("添加图标")) != nullptr);

    // 另外两项各自发信号
    QSignalSpy settingsSpy(&window, &my_dock::ui::LaunchPadWindow::settingsRequested);
    QSignalSpy addSpy(&window, &my_dock::ui::LaunchPadWindow::addIconRequested);
    actionByText(menu.data(), QStringLiteral("设置面板"))->trigger();
    QCOMPARE(settingsSpy.count(), 1);
    actionByText(menu.data(), QStringLiteral("添加图标"))->trigger();
    QCOMPARE(addSpy.count(), 1);

    // 「批量编辑」是切换项：点一次进、再点一次出
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
    actionByText(menu.data(), QStringLiteral("批量编辑"))->trigger();
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));
    actionByText(menu.data(), QStringLiteral("批量编辑"))->trigger();
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
}

void LaunchPadWindowTest::blankArea_exitsBatchEditing()
{
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何，之前 resize 会被覆盖）
    window.resize(1280, 800);
    QTest::qWait(40);

    // 进入批量编辑：走菜单项（与用户操作同一条路径）
    {
        QScopedPointer<QMenu> menu(LaunchPadWindowTestApi::createContextMenu(window, -1));
        QVERIFY(actionByText(menu.data(), QStringLiteral("批量编辑")) != nullptr);
        actionByText(menu.data(), QStringLiteral("批量编辑"))->trigger();
    }
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));

    // 空白处左键退出
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                      LaunchPadWindowTestApi::blankAreaPoint(window));
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
    // 点空白处不应启动任何条目：窗口还在（启动会 close()）
    QVERIFY(window.isVisible());

    // 空白处右键退出：构建空白菜单本身就代表「空白处右键」
    {
        QScopedPointer<QMenu> menu(LaunchPadWindowTestApi::createContextMenu(window, -1));
        actionByText(menu.data(), QStringLiteral("批量编辑"))->trigger();
    }
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));
    QScopedPointer<QMenu> blankMenu(LaunchPadWindowTestApi::createContextMenu(window, -1));
    QVERIFY(!blankMenu.isNull());
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
}

void LaunchPadWindowTest::entryMenu_hasEntryActionsAndRevealDisabledForUri()
{
    QList<my_dock::launcher::LaunchEntry> entries;
    entries.append(makeEntry(0, QStringLiteral("C:/my_dock_test/local.exe")));
    entries.append(makeEntry(1, QStringLiteral("https://example.com/")));

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, entries);
    window.show();
    QTest::qWait(20);

    QScopedPointer<QMenu> localMenu(LaunchPadWindowTestApi::createContextMenu(window, 0));
    QVERIFY(!localMenu.isNull());
    QVERIFY(actionByText(localMenu.data(), QStringLiteral("打开")) != nullptr);
    QVERIFY(actionByText(localMenu.data(), QStringLiteral("打开文件位置")) != nullptr);
    QVERIFY(actionByText(localMenu.data(), QStringLiteral("图标设置")) != nullptr);
    QVERIFY(actionByText(localMenu.data(), QStringLiteral("删除图标")) != nullptr);
    // 本地路径可以定位
    QVERIFY(actionByText(localMenu.data(), QStringLiteral("打开文件位置"))->isEnabled());

    // 非本地目标（URI）：置灰而不是隐藏，用户能看出「这一项存在但用不了」
    QScopedPointer<QMenu> uriMenu(LaunchPadWindowTestApi::createContextMenu(window, 1));
    QVERIFY(!uriMenu.isNull());
    QAction* uriReveal = actionByText(uriMenu.data(), QStringLiteral("打开文件位置"));
    QVERIFY(uriReveal != nullptr);
    QVERIFY(!uriReveal->isEnabled());

    // 「图标设置」「删除图标」只发信号（确认框与落盘由上层负责）
    QStringList editedIds;
    QStringList deletedIds;
    connect(&window, &my_dock::ui::LaunchPadWindow::iconSettingsRequested, &window,
            [&editedIds](const my_dock::launcher::LaunchEntry& entry)
            {
                editedIds.append(entry.id);
            });
    connect(&window, &my_dock::ui::LaunchPadWindow::entryDeleteRequested, &window,
            [&deletedIds](const my_dock::launcher::LaunchEntry& entry)
            {
                deletedIds.append(entry.id);
            });

    actionByText(uriMenu.data(), QStringLiteral("图标设置"))->trigger();
    QCOMPARE(editedIds, QStringList{QStringLiteral("id-1")});
    actionByText(uriMenu.data(), QStringLiteral("删除图标"))->trigger();
    QCOMPARE(deletedIds, QStringList{QStringLiteral("id-1")});
    // 窗口不弹确认框，也不自己删条目：列表保持不变
    QCOMPARE(window.itemCount(), static_cast<qsizetype>(2));
}

void LaunchPadWindowTest::batchBadges_emitOnlyBadgeSignals()
{
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何，之前 resize 会被覆盖）
    window.resize(1280, 800);
    QTest::qWait(40);

    {
        QScopedPointer<QMenu> menu(LaunchPadWindowTestApi::createContextMenu(window, -1));
        actionByText(menu.data(), QStringLiteral("批量编辑"))->trigger();
    }
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));

    // 可选：把批量编辑态渲染成 PNG，便于人工核对角标位置与配色（不影响断言）。
    // 用法：MYDOCK_LAUNCHPAD_BATCH_SNAPSHOT=<png 路径>；按 1280x800 渲染，图标尺寸与
    // 角标边长因此接近真实桌面（无头平台的默认屏幕很小，图标会被压到最小值）
    if (qEnvironmentVariableIsSet("MYDOCK_LAUNCHPAD_BATCH_SNAPSHOT"))
    {
        window.resize(1280, 800);
        QTest::qWait(1500);
        QVERIFY(window.grab().save(qEnvironmentVariable("MYDOCK_LAUNCHPAD_BATCH_SNAPSHOT")));
    }

    QStringList launchedIds;
    QStringList editedIds;
    QStringList deletedIds;
    connect(&window, &my_dock::ui::LaunchPadWindow::entryLaunched, &window,
            [&launchedIds](const my_dock::launcher::LaunchEntry& entry)
            {
                launchedIds.append(entry.id);
            });
    connect(&window, &my_dock::ui::LaunchPadWindow::iconSettingsRequested, &window,
            [&editedIds](const my_dock::launcher::LaunchEntry& entry)
            {
                editedIds.append(entry.id);
            });
    connect(&window, &my_dock::ui::LaunchPadWindow::entryDeleteRequested, &window,
            [&deletedIds](const my_dock::launcher::LaunchEntry& entry)
            {
                deletedIds.append(entry.id);
            });

    // 角标落在图标内部：命中测试仍指向同一条目，但点击优先走角标
    const QPoint deleteCenter = LaunchPadWindowTestApi::badgeCenter(window, 0, false);
    QCOMPARE(LaunchPadWindowTestApi::hitTest(window, deleteCenter), static_cast<qsizetype>(0));

    // 点 ✕：只发删除，不启动、不关窗口
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, deleteCenter);
    QCOMPARE(deletedIds, QStringList{QStringLiteral("id-0")});
    QCOMPARE(editedIds, QStringList());
    QCOMPARE(launchedIds, QStringList());
    QVERIFY(window.isVisible());

    // 点 ✎：只发图标设置，同样不启动
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                      LaunchPadWindowTestApi::badgeCenter(window, 1, true));
    QCOMPARE(editedIds, QStringList{QStringLiteral("id-1")});
    QCOMPARE(deletedIds, QStringList{QStringLiteral("id-0")});
    QCOMPARE(launchedIds, QStringList());
    QVERIFY(window.isVisible());

    // 角标之外仍是正常启动：批量编辑只接管角标区域。
    // 用命中测试找一个「属于条目 2、且不在两个角标矩形内」的点，
    // 避免把断言绑死在具体像素布局（图标尺寸会随屏幕大小与 DPI 变化）
    const QRect deleteBadgeRect = LaunchPadWindowTestApi::badgeRect(window, 2, false);
    const QRect editBadgeRect = LaunchPadWindowTestApi::badgeRect(window, 2, true);
    QVERIFY(!deleteBadgeRect.isEmpty());
    QVERIFY(!editBadgeRect.isEmpty());

    QPoint launchPoint;
    for (qint32 y = 0; y < window.height() && launchPoint.isNull(); y += 4)
    {
        for (qint32 x = 0; x < window.width(); x += 4)
        {
            const QPoint candidate(x, y);
            if (LaunchPadWindowTestApi::hitTest(window, candidate) != 2)
            {
                continue;
            }
            if (deleteBadgeRect.contains(candidate) || editBadgeRect.contains(candidate))
            {
                continue;
            }
            launchPoint = candidate;
            break;
        }
    }
    QVERIFY(!launchPoint.isNull());

    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, launchPoint);
    QCOMPARE(launchedIds, QStringList{QStringLiteral("id-2")});
    QVERIFY(!window.isVisible());
}

void LaunchPadWindowTest::dragging_emitsMoveRequested()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    QSignalSpy moveSpy(&window, &my_dock::ui::LaunchPadWindow::entryMoveRequested);
    const QPoint from = LaunchPadWindowTestApi::cellCenter(window, 0);
    const QPoint to = LaunchPadWindowTestApi::cellCenter(window, 2);

    // 超过系统拖动阈值才算拖动：先按下，再分两步移动，最后松开
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(&window, from + QPoint(30, 0));
    QTest::mouseMove(&window, to);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, to);

    QCOMPARE(moveSpy.count(), 1);
    const QList<QVariant> args = moveSpy.takeFirst();
    QCOMPARE(args.at(0).value<qsizetype>(), static_cast<qsizetype>(0));
    QCOMPARE(args.at(1).value<qint32>(), static_cast<qint32>(2));
}

void LaunchPadWindowTest::dragging_outsideAreaCancelsMove()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何）
    window.resize(1280, 800);
    QTest::qWait(40);

    QSignalSpy moveSpy(&window, &my_dock::ui::LaunchPadWindow::entryMoveRequested);
    const QPoint from = LaunchPadWindowTestApi::cellCenter(window, 0);
    // 注意：网格块左右留白算「排到开头/末尾」的有效落点，所以这里必须真的落到
    // 放置区域之外（区域上下各有 10% 边距，取窗口左下角附近）
    const QPoint outside(6, window.height() - 6);
    QVERIFY(!LaunchPadWindowTestApi::gridArea(window).contains(outside));

    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(&window, from + QPoint(30, 0));
    QTest::mouseMove(&window, outside);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, outside);

    QCOMPARE(moveSpy.count(), 0);
    // 取消后仍然开着（拖动松手不该被当成"点空白关闭"）
    QVERIFY(window.isVisible());
}

void LaunchPadWindowTest::blankClick_closesOrExitsBatchEditing()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    const QPoint blank = LaunchPadWindowTestApi::blankAreaPoint(window);

    // 普通态：点空白直接关闭启动台
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, blank);
    QTRY_VERIFY(!window.isVisible());

    // 编辑态：点空白只退出编辑，窗口仍然开着
    window.show();
    QTest::qWait(30);
    LaunchPadWindowTestApi::setBatchEditing(window, true);
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, blank);
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
    QVERIFY(window.isVisible());
}

void LaunchPadWindowTest::dragging_intoEmptyGridMovesToEnd()
{
    // 只有 3 个图标：把第一个拖到网格块右侧留白（仍在放置区域内）应放到"最后一个之后"的空格
    FakeSource source(3);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何）
    window.resize(1280, 800);
    QTest::qWait(40);

    const qsizetype columns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY2(columns >= 2, "test needs at least two columns");
    const qint32 cellWidth = LaunchPadWindowTestApi::cellCenter(window, 0).x() -
                                         LaunchPadWindowTestApi::cellCenter(window, 1).x() >
                                     0
                                 ? LaunchPadWindowTestApi::cellCenter(window, 0).x() -
                                       LaunchPadWindowTestApi::cellCenter(window, 1).x()
                                 : LaunchPadWindowTestApi::cellCenter(window, 1).x() -
                                       LaunchPadWindowTestApi::cellCenter(window, 0).x();
    // 网格块左右留白 = (区域宽 - 列数 × 格宽) / 2；用几何算，不假设具体某格存在图标
    const QRect area = LaunchPadWindowTestApi::gridArea(window);
    // 第 0 行里最后一个已占用条目的右边缘（不是"最后一条"——它可能在下一行）
    const qsizetype lastInFirstRow = qMin(window.itemCount(), columns) - 1;
    const qint32 blockRightEdge =
        LaunchPadWindowTestApi::cellCenter(window, lastInFirstRow).x() + cellWidth / 2;
    const qint32 padding = area.right() - blockRightEdge;
    if (padding < 2)
    {
        QSKIP("放置区域宽度是格宽的整数倍，没有右侧留白可测");
    }
    const QPoint paddingPoint((blockRightEdge + area.right()) / 2,
                              LaunchPadWindowTestApi::cellCenter(window, 0).y());
    const QPoint from = LaunchPadWindowTestApi::cellCenter(window, 0);

    QSignalSpy moveSpy(&window, &my_dock::ui::LaunchPadWindow::entryMoveRequested);
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(&window, from + QPoint(30, 0));
    QTest::mouseMove(&window, paddingPoint);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, paddingPoint);

    QCOMPARE(moveSpy.count(), 1);
    const QList<QVariant> args = moveSpy.takeFirst();
    QCOMPARE(args.at(0).value<qsizetype>(), static_cast<qsizetype>(0));
    // 右侧留白 = 光标所在行的「最后一格之后」：只要求落在所有已占用槽位之后，
    // 具体格号随列数 / DPI 变化，不写死
    QVERIFY2(args.at(1).value<qint32>() >= window.itemCount(),
             qPrintable(QStringLiteral("target slot %1 should be after %2")
                            .arg(args.at(1).toInt())
                            .arg(window.itemCount())));
}

void LaunchPadWindowTest::flowGrid_isHorizontallyCentered()
{
    // 网格只由「放置区域宽度 ÷ 格子宽度」决定，和条目数无关：3 条与 40 条算出同样的列数
    FakeSource few(3);
    my_dock::ui::LaunchPadWindow smallWindow;
    smallWindow.setSource(&few);
    smallWindow.show();
    QTest::qWait(30);

    FakeSource many(40);
    my_dock::ui::LaunchPadWindow largeWindow;
    largeWindow.setSource(&many);
    largeWindow.show();
    QTest::qWait(30);

    const qsizetype fewColumns = LaunchPadWindowTestApi::gridColumns(smallWindow);
    QVERIFY2(fewColumns >= 1, "grid must have at least one column");
    QCOMPARE(LaunchPadWindowTestApi::gridColumns(largeWindow), fewColumns);

    // 整块水平居中：首格左边界 = (窗口宽 - 列数 × 格宽) / 2
    if (fewColumns >= 2)
    {
        const qint32 cellWidth = LaunchPadWindowTestApi::cellCenter(smallWindow, 1).x() -
                                 LaunchPadWindowTestApi::cellCenter(smallWindow, 0).x();
        const qint32 firstLeft =
            LaunchPadWindowTestApi::cellCenter(smallWindow, 0).x() - cellWidth / 2;
        const qint32 expectedLeft =
            (smallWindow.width() - static_cast<qint32>(fewColumns) * cellWidth) / 2;
        QVERIFY2(std::abs(firstLeft - expectedLeft) <= 2,
                 qPrintable(QStringLiteral("firstLeft=%1 expectedLeft=%2 cols=%3")
                                .arg(firstLeft)
                                .arg(expectedLeft)
                                .arg(fewColumns)));
    }
}

void LaunchPadWindowTest::dragging_acrossRowsLandsOnTargetCell()
{
    FakeSource source(40);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    // 目标 = 下一行第二列（列数由网格决定，不用写死）
    const qsizetype columns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY2(columns >= 2, "test needs at least two columns");
    const qsizetype targetIndex = columns + 1;
    QVERIFY(targetIndex < window.itemCount());

    QSignalSpy moveSpy(&window, &my_dock::ui::LaunchPadWindow::entryMoveRequested);
    const QPoint from = LaunchPadWindowTestApi::cellCenter(window, 0);
    const QPoint target = LaunchPadWindowTestApi::cellCenter(window, targetIndex);

    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, from);
    QTest::mouseMove(&window, from + QPoint(30, 0));
    QTest::mouseMove(&window, target);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, target);

    QCOMPARE(moveSpy.count(), 1);
    const QList<QVariant> args = moveSpy.takeFirst();
    QCOMPARE(args.at(0).value<qsizetype>(), static_cast<qsizetype>(0));
    QCOMPARE(args.at(1).value<qint32>(), static_cast<qint32>(targetIndex));
}

void LaunchPadWindowTest::dragging_judgesDropByIconCenter()
{
    FakeSource source(12);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    // 造一个够宽的窗口：至少 4 列才能构造「光标与图标中心分属不同格」的场景
    window.resize(1280, 800);
    QTest::qWait(40);
    const qsizetype columns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY2(columns >= 4, "需要至少 4 列才能构造该场景");
    const qint32 cellWidth = LaunchPadWindowTestApi::cellCenter(window, 1).x() -
                             LaunchPadWindowTestApi::cellCenter(window, 0).x();
    QVERIFY(cellWidth > 8);

    // 抓在图标左侧（偏移约 -48% 格宽），把图标中心挪到第 4 格靠左的位置：
    // 此时光标已经落到第 3 格，按光标判定会得到 2，按图标中心判定应得到 3
    const QPoint grabOffset(-(cellWidth * 48 / 100), 0);
    const QPoint press = LaunchPadWindowTestApi::cellCenter(window, 0) + grabOffset;
    const QPoint iconCenterTarget =
        LaunchPadWindowTestApi::cellCenter(window, 3) - QPoint(cellWidth * 45 / 100, 0);
    const QPoint release = iconCenterTarget + grabOffset;

    QSignalSpy moveSpy(&window, &my_dock::ui::LaunchPadWindow::entryMoveRequested);
    QTest::mousePress(&window, Qt::LeftButton, Qt::NoModifier, press);
    QTest::mouseMove(&window, press + QPoint(20, 0));
    QTest::mouseMove(&window, release);
    QTest::mouseRelease(&window, Qt::LeftButton, Qt::NoModifier, release);

    QCOMPARE(moveSpy.count(), 1);
    const QList<QVariant> args = moveSpy.takeFirst();
    QCOMPARE(args.at(0).value<qsizetype>(), static_cast<qsizetype>(0));
    QCOMPARE(args.at(1).value<qint32>(), static_cast<qint32>(3));
}

void LaunchPadWindowTest::blankClickRightAfterMenu_isIgnored()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    window.show();
    QTest::qWait(30);

    // 模拟「刚点完菜单项」：这一次空白单击必须被吞掉，窗口保持打开
    LaunchPadWindowTestApi::suppressBlankClick(window, 500);
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                      LaunchPadWindowTestApi::blankAreaPoint(window));
    QVERIFY(window.isVisible());

    // 屏蔽窗口过期后，空白单击恢复「关闭启动台」的行为
    LaunchPadWindowTestApi::suppressBlankClick(window, 0);
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                      LaunchPadWindowTestApi::blankAreaPoint(window));
    QTRY_VERIFY(!window.isVisible());
}

void LaunchPadWindowTest::areaPercent_changesPlacementArea()
{
    // 放置区域只由 areaPercent 决定：先量默认 80% 的几何，再把区域压到 30% 看它真的变小
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(12));
    window.show();
    QTest::qWait(40);
    window.resize(1280, 800);
    QTest::qWait(40);

    const QRect wideArea = LaunchPadWindowTestApi::gridArea(window);
    const qsizetype wideColumns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY(!wideArea.isEmpty());
    QVERIFY2(wideColumns >= 2, "默认 80% 放置区域应能放进多列");
    QCOMPARE(wideArea.center(), window.rect().center());

    my_dock::launcher::LaunchPadSettings settings;
    settings.areaPercent = 30;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.refresh();
    QTest::qWait(40);

    const QRect narrowArea = LaunchPadWindowTestApi::gridArea(window);
    // 区域宽高按百分比缩小（与 updateLayout() 用同一套 qRound 口径）
    QCOMPARE(narrowArea.width(), qRound(static_cast<qreal>(window.width()) * 30.0 / 100.0));
    QCOMPARE(narrowArea.height(), qRound(static_cast<qreal>(window.height()) * 30.0 / 100.0));
    QVERIFY2(narrowArea.width() < wideArea.width(), "areaPercent 变小后放置区域必须变窄");
    QVERIFY2(narrowArea.height() < wideArea.height(), "areaPercent 变小后放置区域必须变矮");
    // 整体仍然居中
    QCOMPARE(narrowArea.center(), window.rect().center());
    // 区域变窄后每行列数跟着变少（列数由「区域宽 ÷ 槽位宽」自动算）
    QVERIFY2(LaunchPadWindowTestApi::gridColumns(window) < wideColumns,
             "areaPercent 变小后每行列数必须减少");
    QVERIFY(LaunchPadWindowTestApi::gridColumns(window) >= 1);
}

void LaunchPadWindowTest::areaPercentFullWidth_keepsScrollBarInside()
{
    // 放置区域拉满（areaPercent = 100）时，滚动条若仍按「区域右边缘 + 间距」定位就会
    // 整个跑到窗口外被裁掉：单页布局唯一的滚动提示随之消失
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(200));
    window.show();
    QTest::qWait(30);
    window.resize(1280, 800);
    QTest::qWait(40);

    my_dock::launcher::LaunchPadSettings settings;
    settings.areaPercent = my_dock::launcher::kMaxAreaPercent;
    settings.iconSize = 96;  // 放大格子，保证 200 条一定超出一屏
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.refresh();
    QTest::qWait(40);

    QCOMPARE(LaunchPadWindowTestApi::gridArea(window), window.rect());
    QVERIFY2(LaunchPadWindowTestApi::maxScroll(window) > 0, "200 条在满宽放置区下仍然超出一屏");

    const QRect bar = LaunchPadWindowTestApi::scrollBarRect(window);
    QVERIFY2(!bar.isEmpty(), "内容溢出时必须画出滚动条");
    QVERIFY2(window.rect().contains(bar),
             qPrintable(QStringLiteral("scroll bar %1,%2 %3x%4 must stay inside window %5x%6")
                            .arg(bar.x())
                            .arg(bar.y())
                            .arg(bar.width())
                            .arg(bar.height())
                            .arg(window.width())
                            .arg(window.height())));
    QVERIFY(bar.width() > 0);
    QVERIFY(bar.height() > 0);
}

void LaunchPadWindowTest::refresh_reloadsBackgroundAfterBlurChange()
{
    // 造一张真实存在的背景图：无头平台上系统壁纸可能取不到，用显式路径才能保证真去解码
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString imagePath = dir.filePath(QStringLiteral("background.png"));
    QImage image(64, 64, QImage::Format_ARGB32);
    image.fill(QColor(90, 120, 200));
    QVERIFY(image.save(imagePath));

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    my_dock::launcher::LaunchPadSettings settings;
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::CustomImage;
    settings.backgroundPath = imagePath;
    settings.backgroundBlur = 0;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.resize(640, 480);
    window.show();
    // 背景解码由去抖定时器（约 120ms）触发：事件驱动等待，不用固定 sleep
    QTRY_VERIFY_WITH_TIMEOUT(LaunchPadWindowTestApi::backgroundReloadCount(window) >= 1, 5000);

    const qint32 baseCount = LaunchPadWindowTestApi::backgroundReloadCount(window);
    const QString baseKey = LaunchPadWindowTestApi::backgroundKey(window);
    QVERIFY2(!baseKey.isEmpty(), "背景生成成功后必须留下缓存键");
    QVERIFY2(baseKey.contains(QStringLiteral("blur=0")), qPrintable(baseKey));

    // 运行中只改模糊强度：refresh() 必须让背景按新参数重绘（这正是用户报的缺陷）
    settings.backgroundBlur = 60;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(LaunchPadWindowTestApi::backgroundReloadCount(window) > baseCount,
                             5000);
    QCOMPARE(LaunchPadWindowTestApi::backgroundReloadCount(window), baseCount + 1);
    const QString blurredKey = LaunchPadWindowTestApi::backgroundKey(window);
    QVERIFY2(blurredKey != baseKey, "改模糊后缓存键必须变化");
    QVERIFY2(blurredKey.contains(QStringLiteral("blur=60")), qPrintable(blurredKey));

    // 参数没变时再刷新：命中的是 key 缓存，不该再解一次图。
    // 否定断言必须真的等过一轮去抖窗口（120ms）才有意义，所以这里用有界等待。
    const qint32 afterBlur = LaunchPadWindowTestApi::backgroundReloadCount(window);
    window.refresh();
    QTest::qWait(300);
    QCOMPARE(LaunchPadWindowTestApi::backgroundReloadCount(window), afterBlur);
}

void LaunchPadWindowTest::opacityChange_repaintsWithoutReload()
{
    // 不透明度只在 paintEvent 里 setOpacity 叠加，不参与壁纸生成：改它不该重新解码
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString imagePath = dir.filePath(QStringLiteral("background.png"));
    QImage image(48, 48, QImage::Format_ARGB32);
    image.fill(QColor(30, 30, 30));
    QVERIFY(image.save(imagePath));

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    my_dock::launcher::LaunchPadSettings settings;
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::CustomImage;
    settings.backgroundPath = imagePath;
    settings.backgroundOpacity = my_dock::launcher::kDefaultBackgroundOpacity;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.resize(640, 480);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(LaunchPadWindowTestApi::backgroundReloadCount(window) >= 1, 5000);

    const qint32 baseCount = LaunchPadWindowTestApi::backgroundReloadCount(window);
    const QString baseKey = LaunchPadWindowTestApi::backgroundKey(window);
    QVERIFY2(!baseKey.isEmpty(), "背景生成成功后必须留下缓存键");
    // 缓存键只保留「影响生成结果」的参数，不透明度不在其中
    QVERIFY2(!baseKey.contains(QStringLiteral("opacity")), qPrintable(baseKey));

    // 基线绘制：grab() 强制走一次 paintEvent，记录用的就是设置值
    QVERIFY(!window.grab().isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window),
             my_dock::launcher::kDefaultBackgroundOpacity);

    settings.backgroundOpacity = 40;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.refresh();
    QVERIFY(!window.grab().isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window), 40);

    // 位图字节没变：不重新解码、不换键；给去抖定时器跑完后再确认一次
    QTest::qWait(300);
    QCOMPARE(LaunchPadWindowTestApi::backgroundReloadCount(window), baseCount);
    QCOMPARE(LaunchPadWindowTestApi::backgroundKey(window), baseKey);
    QVERIFY(!window.grab().isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window), 40);
}

void LaunchPadWindowTest::solidSource_paintsConfiguredColorWithoutReload()
{
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    my_dock::launcher::LaunchPadSettings settings;
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::SolidColor;
    settings.backgroundColor = QStringLiteral("#336699");
    settings.backgroundBlur = 50;
    settings.backgroundOpacity = 60;
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.resize(640, 480);
    window.show();

    // 首帧可能早于 120ms 的背景刷新去抖：paintEvent 必须直接按设置取纯色，
    // 不能先闪一下兜底渐变
    QVERIFY(!window.grab().isNull());
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window), 60);

    LaunchPadWindowTestApi::reloadBackground(window);
    QCOMPARE(LaunchPadWindowTestApi::solidBackdropColor(window), QColor(QStringLiteral("#336699")));
    QVERIFY2(LaunchPadWindowTestApi::backgroundKey(window).isEmpty(),
             "solid background must not generate a wallpaper bitmap");
    QVERIFY(!LaunchPadWindowTestApi::hasBackdropPlayer(window));
}

void LaunchPadWindowTest::fullTransparency_stillBlocksInput()
{
    // 背景不透明度调到 0 时视觉上完全透明，但每个像素必须仍有 alpha（1/255）：
    // 透明顶层窗口按像素 alpha 做命中测试，alpha 0 的像素会把鼠标事件透给下面被盖住的
    // 应用 —— 那正是「启动台开着却能点到下层窗口」的根因。这条用例锁住 paintEvent 的
    // 第一笔输入不透明底（kInputFloorAlpha），删掉它这里就会读到 alpha 0。
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString imagePath = dir.filePath(QStringLiteral("background.png"));
    QImage image(48, 48, QImage::Format_ARGB32);
    image.fill(QColor(30, 30, 30));
    QVERIFY(image.save(imagePath));

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    my_dock::launcher::LaunchPadSettings settings;
    settings.backgroundSource = my_dock::launcher::LaunchPadBackgroundSource::CustomImage;
    settings.backgroundPath = imagePath;
    settings.backgroundOpacity = 0;  // 完全透明
    LaunchPadWindowTestApi::setSettings(window, settings);
    window.resize(640, 480);
    window.show();
    QTRY_VERIFY_WITH_TIMEOUT(LaunchPadWindowTestApi::backgroundReloadCount(window) >= 1, 5000);

    const QImage painted = window.grab().toImage();
    QVERIFY(!painted.isNull());
    // 确认这一帧真的按 0 不透明度画了壁纸（否则下面的断言只是碰巧成立）
    QCOMPARE(LaunchPadWindowTestApi::lastPaintedBackgroundOpacity(window), 0);

    // 四角 + 中心 + 网格空白处：没有任何像素是完全透明的
    const QList<QPoint> samples{QPoint(1, 1),
                                QPoint(painted.width() - 2, 1),
                                QPoint(1, painted.height() - 2),
                                QPoint(painted.width() - 2, painted.height() - 2),
                                QPoint(painted.width() / 2, painted.height() / 2),
                                LaunchPadWindowTestApi::blankAreaPoint(window)};
    for (const QPoint& point : samples)
    {
        QVERIFY2(painted.rect().contains(point), "sample point must be inside the window");
        QVERIFY2(qAlpha(painted.pixel(point)) >= 1,
                 "every pixel must stay input-opaque (alpha >= 1) at opacity 0");
    }

    // 反向断言：空白处必须仍然「看起来完全透明」（alpha 只多出 1/255 的底），
    // 把输入不透明底换成不透明填色会让这条失败
    if (painted.hasAlphaChannel())
    {
        const QPoint blank = LaunchPadWindowTestApi::blankAreaPoint(window);
        QVERIFY2(qAlpha(painted.pixel(blank)) <= 2,
                 "opacity 0 must still look transparent on blank areas");
    }
}

void LaunchPadWindowTest::externalDrop_previewsInsertionAndSuppressesDecorations()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("dropped.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    // 几何相关用例：show() 之后再放大（showEvent 会按光标屏幕重设几何，之前 resize 会被覆盖）
    window.resize(1280, 800);
    QTest::qWait(40);

    // 先摆一个「选中 + 批量编辑」的状态：外部拖入必须把它们压下去
    LaunchPadWindowTestApi::setBatchEditing(window, true);
    QVERIFY(LaunchPadWindowTestApi::isBatchEditing(window));
    QTest::keyClick(&window, Qt::Key_Right);
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(0));

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(filePath)});
    const QPoint hover = LaunchPadWindowTestApi::cellCenter(window, 1);
    QDragEnterEvent enter(hover, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    QVERIFY(enter.isAccepted());
    // 拖入期间不画角标 / 选中 / 悬停：状态本身也要清掉
    QVERIFY(!LaunchPadWindowTestApi::isBatchEditing(window));
    QCOMPARE(LaunchPadWindowTestApi::selectedIndex(window), static_cast<qsizetype>(-1));

    // 光标停在第 2 格（下标 1）：插入下标 = 1，占位从这一格开始
    QDragMoveEvent move(hover, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &move);
    QVERIFY(move.isAccepted());
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(1));
    // 占位格就是第 2 个条目的格子；它前面的条目不动，它及其后的条目各后移一格
    QCOMPARE(LaunchPadWindowTestApi::dropPreviewCellRect(window).center(),
             LaunchPadWindowTestApi::cellCenter(window, 1));
    // 让位动画由 16ms 定时器推进：进度会从 0 长到 1
    QTRY_VERIFY_WITH_TIMEOUT(LaunchPadWindowTestApi::dropAnimationProgress(window) > 0.0, 1000);
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::dropAnimationProgress(window), 1.0, 1000);
    // 绘制矩形：下标 0 在原位；下标 1 已经走到第 3 个格子上（一格后移），两者不重叠
    QCOMPARE(LaunchPadWindowTestApi::drawnCellRect(window, 0).center(),
             LaunchPadWindowTestApi::cellCenter(window, 0));
    QCOMPARE(LaunchPadWindowTestApi::drawnCellRect(window, 1).center(),
             LaunchPadWindowTestApi::cellCenter(window, 2));
    // 插入下标与条目顺序 1:1：拖到第 k 个条目的格子上，下标就是 k（占位格也跟着走）
    for (qsizetype index = 0; index < window.itemCount(); ++index)
    {
        QDragMoveEvent moveToCell(LaunchPadWindowTestApi::cellCenter(window, index),
                                  Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                                  Qt::NoModifier);
        QCoreApplication::sendEvent(&window, &moveToCell);
        QVERIFY(moveToCell.isAccepted());
        QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(index));
        QCOMPARE(LaunchPadWindowTestApi::dropPreviewCellRect(window).center(),
                 LaunchPadWindowTestApi::cellCenter(window, index));
    }
    // 占位格与让位后的条目都在绘制路径里：强制走一次 paintEvent，确认几何不越界、不崩
    QVERIFY(!window.grab().isNull());

    // 拖离：占位与动画都要收回（下标回到 -1，进度精确回到 0，占位矩形消失）
    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(&window, &leave);
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::dropInsertionIndex(window),
                              static_cast<qint32>(-1), 1000);
    QCOMPARE(LaunchPadWindowTestApi::dropAnimationProgress(window), 0.0);
    QVERIFY(LaunchPadWindowTestApi::dropPreviewCellRect(window).isEmpty());
}

void LaunchPadWindowTest::externalDrop_emitsEntriesDroppedWithIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("dropped.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    window.resize(1280, 800);
    QTest::qWait(40);

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(filePath)});
    QSignalSpy dropSpy(&window, &my_dock::ui::LaunchPadWindow::entriesDropped);

    const QPoint target = LaunchPadWindowTestApi::cellCenter(window, 2);
    QDragEnterEvent enter(target, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    QVERIFY(enter.isAccepted());
    QDragMoveEvent move(target, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &move);
    QVERIFY(move.isAccepted());
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(2));

    // Shift 拖拽时源提议 Move：窗口必须按 Copy 接受松手（否则资源管理器会移走原文件）
    QDropEvent drop(QPointF(target), Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                    Qt::ShiftModifier);
    QCOMPARE(drop.proposedAction(), Qt::MoveAction);
    QCoreApplication::sendEvent(&window, &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(drop.dropAction(), Qt::CopyAction);

    QCOMPARE(dropSpy.count(), 1);
    const QList<QVariant> args = dropSpy.takeFirst();
    // 路径由公共处理器判过存在性：与 localPaths 的结果一致（分隔符口径也一致）
    QCOMPARE(args.at(0).toStringList(), my_dock::ui::UrlDropHandler::localPaths(&mime));
    QVERIFY(args.at(0).toStringList().first().endsWith(QStringLiteral("dropped.txt")));
    QCOMPARE(args.at(1).value<qint32>(), static_cast<qint32>(2));

    // 松手后占位立刻收回：窗口不保留旧插入下标
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(-1));
    QCOMPARE(LaunchPadWindowTestApi::dropAnimationProgress(window), 0.0);
}

void LaunchPadWindowTest::externalDrop_ignoresNonLocalUrls()
{
    my_dock::ui::LaunchPadWindow window;
    LaunchPadWindowTestApi::setEntries(window, makeEntries(4));
    window.show();
    QTest::qWait(30);
    window.resize(1280, 800);
    QTest::qWait(40);

    QMimeData mime;
    mime.setUrls({QUrl(QStringLiteral("https://example.com/app"))});
    QSignalSpy dropSpy(&window, &my_dock::ui::LaunchPadWindow::entriesDropped);

    const QPoint hover = LaunchPadWindowTestApi::cellCenter(window, 1);
    QDragEnterEvent enter(hover, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    // 非本地文件：公共处理器直接 ignore，窗口不进拖动态、不出现占位
    QVERIFY(!enter.isAccepted());
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(-1));

    QDropEvent drop(QPointF(hover), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &drop);
    QVERIFY(!drop.isAccepted());
    QCOMPARE(dropSpy.count(), 0);
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(-1));
}

void LaunchPadWindowTest::externalDrop_previewKeepsBottomRowVisible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("dropped.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::LaunchPadWindow window;
    // 先放足够多的条目把网格撑到多行，才能从格心间距反推出格子高度
    LaunchPadWindowTestApi::setEntries(window, makeEntries(200));
    window.show();
    QTest::qWait(30);
    window.resize(1280, 1200);
    QTest::qWait(60);

    const qsizetype columns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY2(columns >= 2, "test needs at least two columns");
    QVERIFY(window.itemCount() > columns);
    const qint32 cellHeight = LaunchPadWindowTestApi::cellCenter(window, columns).y() -
                              LaunchPadWindowTestApi::cellCenter(window, 0).y();
    QVERIFY2(cellHeight > 0, "cell height must be measurable from neighbouring rows");
    const QRect area = LaunchPadWindowTestApi::gridArea(window);
    const qsizetype rowsFit = area.height() / cellHeight;
    QVERIFY2(rowsFit >= 2, "placement area must fit at least two rows");

    // 造「刚好滚到底」的状态：内容比一屏多一行，滚到最大偏移时最后一行的底边贴住放置区底边，
    // 此时再让位一格 / 追加一格，多出来的那一行必然落在放置区之外（正是要修的边界）
    const qsizetype count = columns * (rowsFit + 1);
    LaunchPadWindowTestApi::setEntries(window, makeEntries(count));
    QTest::qWait(40);
    QCOMPARE(window.itemCount(), count);
    const qint32 baseMaxScroll = LaunchPadWindowTestApi::maxScroll(window);
    QVERIFY2(baseMaxScroll > 0, "content must overflow one screen for this test");
    LaunchPadWindowTestApi::setScrollOffset(window, baseMaxScroll);
    QTest::qWait(20);
    QCOMPARE(LaunchPadWindowTestApi::scrollOffset(window), baseMaxScroll);

    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(filePath)});
    // 光标落在放置区下方：插入下标 = 条目数（追加到末尾）
    const QPoint belowArea(area.center().x(), area.bottom() + 10);
    QVERIFY(!area.contains(belowArea));
    QDragEnterEvent enter(belowArea, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                          Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &enter);
    QVERIFY(enter.isAccepted());

    QDragMoveEvent move(belowArea, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &move);
    QVERIFY(move.isAccepted());
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(count));
    // 预览要比真实条目多算一格：滚动范围随内容高度长高一行（修 bug 之前这里恒等于基准值）
    QCOMPARE(LaunchPadWindowTestApi::maxScroll(window), baseMaxScroll + cellHeight);
    // 末尾追加位的占位格在放置区之外，但必须在「向下多一格」的绘制范围与窗口内，用户才看得见
    const QRect appendCell = LaunchPadWindowTestApi::dropPreviewCellRect(window);
    QVERIFY(!appendCell.isEmpty());
    QVERIFY2(!LaunchPadWindowTestApi::gridArea(window).contains(appendCell.center()),
             "append slot must sit below the placement area");
    QVERIFY2(LaunchPadWindowTestApi::dropPaintArea(window).contains(appendCell.center()),
             "preview paint area must be tall enough to show the append slot");
    QVERIFY2(window.rect().contains(appendCell.center()),
             "append slot must stay inside the window");
    // 真的走一遍绘制：占位格与滚动条都要画得出来
    QVERIFY(!window.grab().isNull());

    // 改拖到第 1 格：插入下标 0，最后一行被整体挤到放置区下方一格
    const QPoint firstCell = LaunchPadWindowTestApi::cellCenter(window, 0);
    QDragMoveEvent moveToFirst(firstCell, Qt::CopyAction | Qt::MoveAction, &mime, Qt::LeftButton,
                               Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &moveToFirst);
    QVERIFY(moveToFirst.isAccepted());
    QCOMPARE(LaunchPadWindowTestApi::dropInsertionIndex(window), static_cast<qint32>(0));
    QCOMPARE(LaunchPadWindowTestApi::dropPreviewCellRect(window).center(), firstCell);
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::dropAnimationProgress(window), 1.0, 1000);

    // 插入位是第 0 格：所有条目都后移一格，第 0 个条目从第 0 格走到第 1 格；
    // 最后一个条目被挤到放置区之外，但仍在绘制范围内（不会被整行裁掉）
    QCOMPARE(LaunchPadWindowTestApi::drawnCellRect(window, 0).center(),
             LaunchPadWindowTestApi::cellCenter(window, 1));
    const QRect shiftedLast = LaunchPadWindowTestApi::drawnCellRect(window, count - 1);
    QVERIFY2(!LaunchPadWindowTestApi::gridArea(window).contains(shiftedLast.center()),
             "shifted last row must leave the placement area");
    QVERIFY2(LaunchPadWindowTestApi::dropPaintArea(window).contains(shiftedLast.center()),
             "shifted last row must still be painted (clip extends one cell)");
    QVERIFY2(window.rect().contains(shiftedLast.center()),
             "shifted last row must stay inside the window");

    // 拖离：预览多占的一行要还回去，滚动范围与占位一起恢复
    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(&window, &leave);
    QTRY_COMPARE_WITH_TIMEOUT(LaunchPadWindowTestApi::dropInsertionIndex(window),
                              static_cast<qint32>(-1), 1000);
    QCOMPARE(LaunchPadWindowTestApi::maxScroll(window), baseMaxScroll);
    QVERIFY(LaunchPadWindowTestApi::dropPreviewCellRect(window).isEmpty());
}

void LaunchPadWindowTest::slideAnimation_directionFollowsDockEdge()
{
    FakeSource source(6);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    LaunchPadWindowTestApi::setSlideAnimationEnabled(window, true);

    const struct
    {
        Qt::Edge edge;
        bool horizontal;
        bool positive;
    } cases[] = {{Qt::BottomEdge, false, true},
                 {Qt::TopEdge, false, false},
                 {Qt::LeftEdge, true, false},
                 {Qt::RightEdge, true, true}};
    for (const auto& item : cases)
    {
        window.setDockEdge(item.edge);
        window.show();
        LaunchPadWindowTestApi::setSlideElapsed(window, 0);
        const QPoint offset = LaunchPadWindowTestApi::cellSlideOffset(window, 0);
        QCOMPARE(offset.x() != 0, item.horizontal);
        QCOMPARE(offset.y() != 0, !item.horizontal);
        QCOMPARE((item.horizontal ? offset.x() : offset.y()) > 0, item.positive);
        window.hide();
    }
}

void LaunchPadWindowTest::slideAnimation_waveStaggersColumns()
{
    // 条目足够多，保证至少能排出两行（同列跨行的格子才测得到）
    constexpr qsizetype kEntryCount = 24;
    FakeSource source(kEntryCount);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    LaunchPadWindowTestApi::setSlideAnimationEnabled(window, true);
    window.show();

    const qsizetype columns = LaunchPadWindowTestApi::gridColumns(window);
    QVERIFY2(columns >= 2, "至少排得下两列才能验证逐列波浪");
    QVERIFY2(columns < kEntryCount, "一行放得下全部条目，测不出同列同步");

    // 100ms：第 0 列已走一段，第 1 列刚起步
    LaunchPadWindowTestApi::setSlideElapsed(window, 100);
    const qreal first = LaunchPadWindowTestApi::cellSlideVisibility(window, 0);
    const qreal second = LaunchPadWindowTestApi::cellSlideVisibility(window, 1);
    QVERIFY2(first > second, "右边的列必须更晚起步");
    QVERIFY(first > 0.0 && first < 1.0);

    // 第 2 行第 0 列与第 0 格列号相同：可见度必须完全一致（波浪按列推进，不按条目下标）
    QCOMPARE(LaunchPadWindowTestApi::cellSlideVisibility(window, columns), first);

    // 总时长（单列时长 + 最后一列延迟）之后全部到位。波浪跨度按实际用到的列算：
    // 条目从第 0 槽位紧排，因此跨度 = 最后一条所在列 + 1
    const qint32 span = static_cast<qint32>((kEntryCount - 1) % columns) + 1;
    LaunchPadWindowTestApi::setSlideElapsed(window, my_dock::launcher::slideTotalMs(span));
    QCOMPARE(LaunchPadWindowTestApi::cellSlideVisibility(window, kEntryCount - 1), qreal(1));
    window.hide();
}

void LaunchPadWindowTest::launchingEntry_closesWithoutExitWave()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    LaunchPadWindowTestApi::setSlideAnimationEnabled(window, true);
    QSignalSpy closedSpy(&window, &my_dock::ui::LaunchPadWindow::closed);
    QSignalSpy launchedSpy(&window, &my_dock::ui::LaunchPadWindow::entryLaunched);
    window.show();
    QVERIFY(LaunchPadWindowTestApi::slideAnimationActive(window));
    // 入场波浪期间输入被屏蔽：先等它播完再点
    QTRY_VERIFY_WITH_TIMEOUT(!LaunchPadWindowTestApi::slideAnimationActive(window), 3000);

    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                      LaunchPadWindowTestApi::cellCenter(window, 0));
    // 立即收起：不进入退场相位、不等波浪播完，点击返回时窗口已隐藏、closed 只发一次
    QCOMPARE(launchedSpy.count(), 1);
    QCOMPARE(closedSpy.count(), 1);
    QVERIFY(!window.isVisible());
    QVERIFY(!LaunchPadWindowTestApi::slideAnimationActive(window));
}

void LaunchPadWindowTest::renderFps_updatesAnimationTimerInterval()
{
    my_dock::ui::LaunchPadWindow window;
    window.setSource(nullptr);

    // 30/60/90/120 → 1000/fps 取整；构造默认 60（16ms，不会把定时器设成 0ms）
    window.setRenderFps(30);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{33});
    window.setRenderFps(60);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{16});
    window.setRenderFps(90);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{11});
    window.setRenderFps(120);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{8});

    // 手改配置的越界值按最近档位收敛：100 → 90；5 → 30；500 → 120
    window.setRenderFps(100);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{11});
    window.setRenderFps(5);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{33});
    window.setRenderFps(500);
    QCOMPARE(LaunchPadWindowTestApi::animationFrameInterval(window), qint32{8});
}

void LaunchPadWindowTest::slideAnimation_closeWaitsForExitWave()
{
    FakeSource source(4);
    my_dock::ui::LaunchPadWindow window;
    window.setSource(&source);
    LaunchPadWindowTestApi::setSlideAnimationEnabled(window, true);
    QSignalSpy closedSpy(&window, &my_dock::ui::LaunchPadWindow::closed);
    window.show();
    QVERIFY(LaunchPadWindowTestApi::slideAnimationActive(window));

    window.close();
    // 退场期间窗口仍可见、信号未发；播完后才真正隐藏
    QVERIFY(window.isVisible());
    QCOMPARE(closedSpy.count(), 0);
    QTRY_COMPARE_WITH_TIMEOUT(closedSpy.count(), 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 3000);
}
QTEST_MAIN(LaunchPadWindowTest)

#include "tst_launchpadwindow.moc"
