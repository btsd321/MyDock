/**
 * @file   tst_dockwindow.cpp
 * @brief  DockWindow 的 GUI 测试：悬停放大、自动隐藏、拖拽排序与外部文件拖入。
 *
 * @details
 * 这里不校验具体像素，只验证「鼠标 / 拖放事件进入窗口后数据与状态确实变化」，
 * 用于防止 setMouseTracking、事件过滤器接线之类的错误再次出现。
 * 用例需要真实桌面会话（QApplication + 窗口曝光），无桌面环境时跳过。
 *
 * 外部拖入用例用合成事件（QDragEnterEvent / QDragMoveEvent / QDropEvent + QMimeData）驱动：
 * 与真实拖放走同一条 UrlDropHandler 过滤器路径。注意 Qt 的派发规则——DragMove / Drop
 * 只会派发给「DragEnter 已被接受」的目标，因此每条用例都必须先发 DragEnter。
 */
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointF>
#include <QScopedPointer>
#include <QScreen>
#include <QStandardPaths>
#include <QStringList>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QUrl>
#include <optional>

#include <QtTest/QtTest>

#include "TestShortcut.hpp"
#include "core/DockModel.hpp"
#include "dock/AutoHide.hpp"
#include "launcher/LaunchPadItemsStore.hpp"
#include "ui/common/FolderMenu.hpp"
#include "ui/dock/DockWindow.hpp"
#include "ui/dock/DockWindowTestApi.hpp"

using my_dock::ui::DockWindowTestApi;
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "widgets/host/WidgetHostSupervisor.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "win/shell/DesktopIconsGuard.hpp"
#include "win/shell/IconLoader.hpp"
#include "win/shell/Taskbar.hpp"

namespace
{
/**
 * @brief 用例移动真实光标后负责复位，避免断言提前返回时把指针留在屏幕边缘。
 */
struct CursorRestorer
{
    const QPoint origin{QCursor::pos()};
    ~CursorRestorer()
    {
        QCursor::setPos(origin);
    }
};

/**
 * @brief 在顶层窗口里找启动台窗口。
 * @return 找到返回指针，否则返回 nullptr。
 * @note 启动台由 DockWindow 内部创建，测试不持有它的指针，只能从顶层窗口枚举。
 */
my_dock::ui::LaunchPadWindow* findLaunchPad()
{
    const QWidgetList widgets = QApplication::topLevelWidgets();
    for (QWidget* widget : widgets)
    {
        auto* launchPad = qobject_cast<my_dock::ui::LaunchPadWindow*>(widget);
        if (launchPad != nullptr)
        {
            return launchPad;
        }
    }
    return nullptr;
}

/**
 * @brief 在菜单里找标题包含关键字的子菜单。
 * @param menu 父菜单。
 * @param keyword 关键字（中文文案的一部分）。
 * @return 找到返回子菜单指针，否则返回 nullptr。
 */
QMenu* findSubmenu(QMenu* menu, const QString& keyword)
{
    if (menu == nullptr)
    {
        return nullptr;
    }
    for (QAction* action : menu->actions())
    {
        if (action->menu() != nullptr && action->text().contains(keyword))
        {
            return action->menu();
        }
    }
    return nullptr;
}

/**
 * @brief 在菜单里找标题包含关键字、且不是分隔符的条目。
 * @param menu 目标菜单。
 * @param keyword 关键字（中文文案的一部分）。
 * @return 找到返回条目指针，否则返回 nullptr。
 */
QAction* findAction(QMenu* menu, const QString& keyword)
{
    if (menu == nullptr)
    {
        return nullptr;
    }
    for (QAction* action : menu->actions())
    {
        if (!action->isSeparator() && action->text().contains(keyword))
        {
            return action;
        }
    }
    return nullptr;
}

/**
 * @brief 在顶层窗口里找已显示的文件夹子菜单。
 * @return 找到返回指针，否则返回 nullptr。
 * @note 菜单由 DockWindow 内部创建，测试不持有它的指针，只能从顶层窗口枚举。
 */
my_dock::ui::FolderMenu* findFolderMenu()
{
    const QWidgetList widgets = QApplication::topLevelWidgets();
    for (QWidget* widget : widgets)
    {
        auto* menu = qobject_cast<my_dock::ui::FolderMenu*>(widget);
        if (menu != nullptr && menu->isVisible())
        {
            return menu;
        }
    }
    return nullptr;
}

/**
 * @brief 在临时目录里造一个内容为占位符的本地文件。
 * @param dir 临时目录。
 * @param name 文件名。
 * @return 文件绝对路径；写入失败返回空串。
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
 * @brief 造一组可预测的 App 条目（target 都用 notepad，方便断言顺序）。
 * @param count 条目数量。
 * @return 条目列表，id / name 依次为 app-0、app-1……
 */
QList<my_dock::core::DockItem> makeAppItems(qsizetype count)
{
    QList<my_dock::core::DockItem> items;
    for (qsizetype i = 0; i < count; ++i)
    {
        my_dock::core::DockItem item;
        item.id = QStringLiteral("app-%1").arg(i);
        item.name = item.id;
        item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
        item.itemClass = my_dock::core::ItemClass::App;
        items.append(item);
    }
    return items;
}

/**
 * @brief 把一组本地路径写进 MIME 数据（拖放事件的载荷）。
 * @param mime 由调用方持有，生命周期必须覆盖 sendEvent。
 * @param paths 本地路径列表，保持顺序。
 */
void fillLocalFileMime(QMimeData& mime, const QStringList& paths)
{
    QList<QUrl> urls;
    urls.reserve(paths.size());
    for (const QString& path : paths)
    {
        urls.append(QUrl::fromLocalFile(path));
    }
    mime.setUrls(urls);
}

/**
 * @brief 发一个合成鼠标移动事件（窗口局部坐标）。
 * @param target 目标窗口。
 * @param point 窗口局部坐标。
 * @param buttons 事件携带的按下的键（拖动用例要传 LeftButton）。
 */
void sendMouseMove(QWidget& target, const QPoint& point, Qt::MouseButtons buttons = Qt::NoButton)
{
    const QPointF local(point);
    QMouseEvent event(QEvent::MouseMove, local, QPointF(target.mapToGlobal(point)), Qt::NoButton,
                      buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 发一个合成的进入事件（带真实坐标类型，避免把 QEvent 强转成 QEnterEvent）。
 * @param target 目标窗口。
 * @param point 窗口局部坐标。
 */
void sendEnterAt(QWidget& target, const QPoint& point)
{
    const QPointF local(point);
    QEnterEvent event(local, local, QPointF(target.mapToGlobal(point)));
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 发一个合成的离开事件。
 * @param target 目标窗口。
 */
void sendLeave(QWidget& target)
{
    QEvent event(QEvent::Leave);
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 造一个「底边停靠、不自动隐藏、放大倍率拉满」的 dock 并显示到静止状态。
 * @param window 目标窗口（调用方持有）。
 * @param count  App 条目数量。
 * @return 窗口成功曝光返回 true；false 表示当前会话没有可用桌面，调用方应 QSKIP。
 * @note 放大倍率不钉死的话，断言会随用户上次保存的 dock.json 变化；底边停靠让主轴是 x，
 *       窗口的增长方向与「左移多少」都能直接用 x / width 断言。
 * @note 显示时若真实光标恰好压在 dock 上会先触发一次 enter，因此这里显式离开并等弹簧
 *       回到 0：调用方才能把当前几何当成「静止矩形」。
 */
bool setupMagnifyWindow(my_dock::ui::DockWindow& window, qsizetype count)
{
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(count));
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.edge = Qt::BottomEdge;
    baseline.autoHide = false;
    baseline.reserveWorkArea = false;
    // 100% = 2.0 倍上限，几何变化足够大，断言不会被取整吃掉
    baseline.magnifyPercent = 100;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        return false;
    }

    // 等到「没有任何放大」：QTRY_* 只能在返回 void 的用例里用，这里手写有限轮询
    sendLeave(window);
    for (qint32 attempt = 0; attempt < 100; ++attempt)
    {
        if (DockWindowTestApi::animator(window).amount() < 1e-6)
        {
            break;
        }
        QTest::qWait(20);
    }
    return true;
}

/**
 * @brief 发一个 DragEnter：Qt 只把后续 DragMove / Drop 派发给已接受 enter 的目标。
 * @param target 目标窗口。
 * @param mime 拖拽载荷。
 * @param local 目标窗口局部坐标。
 */
void sendDragEnter(QWidget& target, const QMimeData& mime, const QPoint& local)
{
    QDragEnterEvent event(local, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 发一个 DragMove（拖动中的位置更新）。
 * @param target 目标窗口。
 * @param mime 拖拽载荷。
 * @param local 目标窗口局部坐标。
 */
void sendDragMove(QWidget& target, const QMimeData& mime, const QPoint& local)
{
    QDragMoveEvent event(local, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 发一个 Drop（松手）。
 * @param target 目标窗口。
 * @param mime 拖拽载荷。
 * @param local 目标窗口局部坐标。
 */
void sendDrop(QWidget& target, const QMimeData& mime, const QPoint& local)
{
    QDropEvent event(QPointF(local), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 发一个 DragLeave（拖出窗口）。
 * @param target 目标窗口。
 */
void sendDragLeave(QWidget& target)
{
    QDragLeaveEvent event;
    QCoreApplication::sendEvent(&target, &event);
}

/**
 * @brief 把设置钉成可预测的基线：底边停靠、不自动隐藏、不占工作区。
 * @param window 目标 dock 窗口。
 * @param hideDelayMs 隐藏延迟（自动隐藏用例用它把等待缩短到百毫秒级）。
 * @note 构造函数读的是真实 dock.json，不钉基线的话 drop 落点会随上次运行留下的
 *       edge / iconSize 变化，断言就不稳定。
 */
void applyDropBaseline(my_dock::ui::DockWindow& window, qint32 hideDelayMs = 0)
{
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.edge = Qt::BottomEdge;
    baseline.autoHide = hideDelayMs > 0;
    baseline.reserveWorkArea = false;
    if (hideDelayMs > 0)
    {
        baseline.hideDelayMs = hideDelayMs;
    }
    DockWindowTestApi::setSettings(window, baseline);
}

/**
 * @brief 两个图标之间的落点：插入下标含义是「中心在光标之前的条目数」。
 * @param window 目标 dock 窗口。
 * @param afterIndex 落点左侧的条目下标（-1 表示插到最前）。
 * @return 窗口局部坐标，主轴取两格之间的中点、交叉轴取图标中心。
 */
QPoint slotBoundary(const my_dock::ui::DockWindow& window, qsizetype afterIndex)
{
    if (afterIndex < 0)
    {
        // 最前：取第一个图标中心左侧一段，保证「没有任何中心在光标之前」
        const QRect first = DockWindowTestApi::iconRect(window, 0);
        return QPoint(first.center().x() - first.width(), first.center().y());
    }
    if (afterIndex + 1 >= DockWindowTestApi::items(window).size())
    {
        // 末尾：取最后一个图标中心右侧一段，保证「所有中心都在光标之前」
        const QRect last = DockWindowTestApi::iconRect(window, afterIndex);
        return QPoint(last.center().x() + last.width(), last.center().y());
    }
    const QPoint left = DockWindowTestApi::iconRect(window, afterIndex).center();
    const QPoint right = DockWindowTestApi::iconRect(window, afterIndex + 1).center();
    return QPoint((left.x() + right.x()) / 2, left.y());
}
}  // namespace

/**
 * @brief DockWindow 测试夹具。
 */
class DockWindowTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 把 QStandardPaths 切到测试模式，避免测试读写用户的真实 dock.json。
     */
    void initTestCase();

    /**
     * @brief 鼠标移到图标上后，窗口抓图应与初始画面不同。
     */
    void mouseMove_triggersMagnifiedRepaint();

    /**
     * @brief 悬停第 k 个图标：窗口主轴变长、起点朝增长方向移动、悬停图标视觉矩形变大，
     *        右侧邻居被挤开；离开后几何逐像素回到静止矩形。
     */
    void hoverMagnify_growsBarAndPushesNeighbours();

    /**
     * @brief 放大动画器初始强度为 0（静止），进入并悬停后收敛到 1。
     */
    void hoverMagnify_amountStartsAtZeroAndConverges();

    /**
     * @brief 离开窗口时按弹簧平滑收回：不能把光标坐标清成「无效」导致一帧瞬跳。
     */
    void hoverMagnify_leaveDecaysSmoothly();

    /**
     * @brief 光标弹簧过冲到负值时必须被夹回条范围，否则内核当作「无光标」把整条塌掉。
     */
    void hoverMagnify_negativeCursorOvershootKeepsGrowing();

    /**
     * @brief 点击落在「变换后」的图标矩形里：静止矩形不含该点，命中结果仍是被放大的条目。
     */
    void hoverMagnify_clickHitsTransformedIcon();

    /**
     * @brief 内部拖动排序期间放大强度保持 0：让位平移与放大位移不能叠加。
     */
    void hoverMagnify_suppressedWhileDragReordering();

    /**
     * @brief 外部拖入期间放大强度保持 0：插入位与让位逻辑继续按静止布局工作。
     */
    void hoverMagnify_suppressedWhileExternalDrag();

    /**
     * @brief 鼠标离开后应在延迟到期时下移隐藏。
     */
    void leave_triggersAutoHide();

    /**
     * @brief 拖拽排序后新顺序应写回 dock.json。
     */
    void dragReorder_persistsNewOrder();

    /**
     * @brief 点击 Launchpad 条目应在后台建好索引后弹出启动台，且关闭后不留全屏窗口。
     * @note 用例会短暂显示全屏启动台，因此打开后立即 close()，不阻塞事件循环。
     */
    void launchpadItem_opensLaunchPad();

    /**
     * @brief 图标右键菜单应含图标组（打开 / 添加图标▸ / 隐藏Dock / 退出Dock），
     *        空白处右键不出现图标组独有的条目。
     * @note 首个条目是内置默认条目；现在默认条目也允许删除，菜单里应当有「删除图标」。
     */
    void contextMenu_groupsAndIcons();

    /**
     * @brief 用户添加的条目可删；target 与 children 都为空的文件夹菜单同样可删，
     *        且不出现「打开」（点了不会有任何反应的入口）。
     */
    void contextMenu_userItemsAreDeletable();

    /**
     * @brief 改图标大小应重建布局并让窗口变宽（设置 → 几何的联动）。
     */
    void settings_iconSizeChangeResizesDock();

    /**
     * @brief 绘制帧率四档映射、慢帧自动降档与设置复位。
     */
    void renderFps_tiersAndAutoDowngrade();

    /**
     * @brief 菜单「隐藏Dock」应进入隐藏态，并在等待一轮后仍然保持隐藏（免打扰）。
     */
    void hideDockViaMenu_entersDoNotDisturb();

    /**
     * @brief 底边停靠自动隐藏后，窗口必须整块移出物理屏（不能停在任务栏上沿）。
     */
    void hideDock_bottomEdge_movesFullyOffScreen();

    /**
     * @brief 贴边不动时 dock 只唤出一次并保持，不能收起再唤出地循环播放上滑动画。
     */
    void revealZone_hoverDoesNotRevealRepeatedly();

    /**
     * @brief dock 摆放区域按任务栏常态厚度让位，任务栏是否自动隐藏都不遮挡它。
     */
    void placement_reservesTaskbarThickness();

    /**
     * @brief 快捷键唤出后不应再排自动隐藏（Alt+D 弹出即消失的回归用例）。
     */
    void toggleDock_showsAndStaysVisible();

    /**
     * @brief 换肤时应把「皮肤 id + 用户覆盖值」转发给宿主。
     */
    void skinChange_forwardsUserOverridesToHost();

    /**
     * @brief 拖到 Folder 图标上释放：追加为该 Folder 的 children，重复路径被跳过，落盘可重载。
     */
    void dropOnFolderIcon_appendsChild();

    /**
     * @brief 拖到启动台图标上应把应用加进启动台，dock 里不新增图标。
     */
    void dropOnLaunchpadIcon_addsToLaunchPad();

    /**
     * @brief 多条目 dock：拖到非 0 号 Folder 时只能命中 Folder，不能同时带上启动台落点。
     *
     * @details 回归 `qBound(0, -1, count-1)` 把「非容器」的 -1 夹成 0 的缺陷：
     *          那种情况下 folder 与 launchpad 会同时有效，落库优先走启动台。
     */
    void dropOnFolderIcon_multiItemTargetsOnlyFolder();

    /**
     * @brief 多条目 dock：拖到非 0 号启动台图标时只能命中启动台，folder 必须保持 -1。
     */
    void dropOnLaunchpadIcon_multiItemTargetsOnlyLaunchpad();

    /**
     * @brief 拖到第 k 个位置释放：新条目插到 k，落盘可重载。
     */
    void dropOnDock_insertsAtIndex();

    /**
     * @brief 一次拖多个文件：全部按顺序插到同一个落点。
     */
    void dropMultipleFiles_insertsAll();

    /**
     * @brief 拖入 .lnk：展示名取目标文件名、类为 App（.lnk 本体仍是 target）。
     */
    void dropShortcut_usesTargetNameAndAppClass();

    /**
     * @brief 拖拽压着 dock 时自动隐藏必须被抑制；DragLeave 后状态复位。
     */
    void externalDrag_suppressesAutoHide();

    /**
     * @brief DragMove 更新插入下标与让位动画目标，离开后动画收回。
     */
    void externalDrag_updatesInsertIndexAndOffsets();

    /**
     * @brief 在图标间隙的边界上松手：新条目落在占位块显示的那个下标。
     */
    void dropAtGapBoundary_landsAtShownIndex();

    /**
     * @brief 松手点比最后一帧更靠右时，落点仍以最后一帧为准（不按收回后的几何重算）。
     */
    void dropPastBoundary_keepsLastDragFrameIndex();

    /**
     * @brief 从未收到 DragMove（DragEnter 后直接松手）时，按松手坐标兜底算落点。
     */
    void dropWithoutDragMove_fallsBackToReleasePoint();

    /**
     * @brief 拖离后额外槽不立刻收回：要等让位动画收敛（否则尾部图标被裁）。
     */
    void extraSlotRearmsOnlyAfterAnimation();

    /**
     * @brief 扫过 Folder 与普通位置不反复改窗口几何（额外槽整次拖拽只展开一次）。
     */
    void dragAcrossFolder_keepsGeometry();

    /**
     * @brief 松手后不能排自动隐藏：dock 在成功落点后必须留在原地。
     */
    void dropCancelsPendingAutoHide();

    /**
     * @brief 菜单开着时 dock 顶层插入新条目，菜单落子项仍按 id 落到原 Folder。
     */
    void folderMenuDrop_targetsFolderById();

    /**
     * @brief
     * 点列表菜单图标进入选择状态：放大归零、位置固定、别的图标不放大；再点一次收起并恢复放大。
     */
    void folderMenu_togglesAndFreezesMagnify();

    /**
     * @brief Alt+I 经假桌面操作切换：隐藏写标记、显示删标记，不碰真实桌面与注册表。
     */
    void toggleDesktopIcons_tracksMarkerWithFakeOps();

    /**
     * @brief 有标记时恢复一次，重复触发不再切换；无标记时不动用户自己藏的图标。
     */
    void restoreHiddenDesktopIcons_isIdempotent();

    /**
     * @brief Alt+I 的隐藏 / 显示结果要写进设置，供下次启动恢复。
     */
    void toggleDesktopIcons_updatesPreference();

    /**
     * @brief 偏好为隐藏时，启动应用会隐藏图标并写标记；偏好为显示时不动桌面。
     */
    void applyDesktopIconsPreference_hidesWhenSaved();

    /**
     * @brief 启动隐藏 → 退出恢复后偏好仍在，下次启动还会隐藏。
     */
    void applyDesktopIconsPreference_restoreKeepsPreference();

    /**
     * @brief 启动应用偏好时，查询 / 切换失败返回 false，标记写入失败仍返回 true。
     */
    void applyDesktopIconsPreference_reportsFailures();

    /**
     * @brief 标记还在但图标已可见（用户手动显示过）：恢复时清除隐藏偏好。
     */
    void restoreHiddenDesktopIcons_manualShowClearsPreference();
};

void DockWindowTest::initTestCase()
{
    // GUI 测试默认不跑：窗口会与用户桌面上已运行的 dock 产生干扰。
    // 使用 scripts/run-gui-tests-sandbox.ps1（Windows 沙盒）显式开启。
    if (!qEnvironmentVariableIsSet("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    // 测试模式会把配置目录重定向到 Qt 的测试沙箱，不污染 %LOCALAPPDATA% 下的真实配置
    QStandardPaths::setTestModeEnabled(true);
}

void DockWindowTest::mouseMove_triggersMagnifiedRepaint()
{
    if (QGuiApplication::platformName().isEmpty())
    {
        QSKIP("no GUI platform available");
    }

    my_dock::ui::DockWindow window;
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    // RunningAppsMonitor 的首次枚举是异步的（QTimer::singleShot(0)），等待它完成
    QTest::qWait(50);

    const QImage before = window.grab().toImage();

    // 第二个图标的中心位于逻辑坐标 (100, 36)
    QMouseEvent moveEvent(QEvent::MouseMove, QPointF(100, 36), QPointF(100, 36), Qt::NoButton,
                          Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &moveEvent);
    QCoreApplication::processEvents();

    const QImage after = window.grab().toImage();
    QVERIFY2(before != after, "mouse move did not change the rendered dock");
}

void DockWindowTest::hoverMagnify_growsBarAndPushesNeighbours()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    QTest::qWait(50);

    // 没有任何交互时是静止几何
    const QRect restRect(window.pos(), window.size());
    const QRect iconRest = DockWindowTestApi::iconRect(window, 1);
    const QRect neighbourRest = DockWindowTestApi::iconRect(window, 2);

    sendEnterAt(window, iconRest.center());
    sendMouseMove(window, iconRest.center());

    // 弹簧收敛：强度到 1（放大倍率 = 配置上限）
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.9, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(window.width() > restRect.width(), 3000);

    // 窗口按两端增长变长并朝增长方向移动：底边停靠、光标在中间 → 起点侧左移
    QVERIFY2(window.x() < restRect.x(), "the bar must grow towards the leading side");
    QCOMPARE(window.y(), restRect.y());  // 交叉轴（条厚方向）不动

    // 关键：光标必须落在**悬停的那个图标**上，而不是被放大的邻居。
    // 光标坐标系若按窗口局部坐标反推（条变长后局部坐标漂移 leading），峰值会整体偏一格
    const QList<qreal> scales = DockWindowTestApi::frameScales(window);
    QCOMPARE(scales.size(), qsizetype(3));
    qsizetype peakIndex = 0;
    for (qsizetype index = 1; index < scales.size(); ++index)
    {
        if (scales.at(index) > scales.at(peakIndex))
        {
            peakIndex = index;
        }
    }
    QCOMPARE(peakIndex, qsizetype(1));

    // 悬停图标视觉上变大，右侧邻居被挤开。
    // frameItemRect 是**当前帧**窗口坐标，iconRect 是静止帧坐标：比较前要把静止中心
    // 补上「静止窗口 → 当前窗口」的平移量（window.x() 相对 restRect.x()），否则窗口左移
    // 会让这条断言恒真
    const qint32 frameShift = restRect.x() - window.x();
    const QRect iconVisual = DockWindowTestApi::frameItemRect(window, 1);
    QVERIFY2(iconVisual.width() > iconRest.width(), "the hovered icon must be magnified");
    const QRect neighbourVisual = DockWindowTestApi::frameItemRect(window, 2);
    QVERIFY2(neighbourVisual.center().x() > neighbourRest.center().x() + frameShift + 1,
             "the right neighbour must be pushed away");
    // 峰值图标仍停在光标下（两侧增长对称时它的位移接近 0，允许几像素的 erf 偏置）
    QVERIFY2(qAbs(iconVisual.center().x() - (iconRest.center().x() + frameShift)) <= 4,
             "the hovered icon must stay under the cursor");

    // 离开：强度回 0，几何逐像素回到静止矩形
    sendLeave(window);
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() < 0.05, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(QRect(window.pos(), window.size()), restRect, 3000);
}

void DockWindowTest::hoverMagnify_amountStartsAtZeroAndConverges()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 2))
    {
        QSKIP("window could not be exposed on this session");
    }

    // 静止时强度为 0、实际倍率为 1：没有被悬停拉起过就不该有任何放大
    QVERIFY(DockWindowTestApi::animator(window).amount() < 1e-6);
    QCOMPARE(DockWindowTestApi::frameMaxScale(window), 1.0);

    sendEnterAt(window, DockWindowTestApi::iconRect(window, 0).center());
    sendMouseMove(window, DockWindowTestApi::iconRect(window, 0).center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.99, 3000);
    // 强度到位后确实放大了，且不超过配置上限（基线把 magnifyPercent 钉成 100 → 2.0）。
    // 不写死 ==2.0：窄屏或贴边时内核会按屏幕余量压低有效倍率，那是合法结果
    const qreal maxScale = DockWindowTestApi::frameMaxScale(window);
    QVERIFY2(maxScale > 1.0, "reaching full amount must actually magnify");
    QVERIFY2(maxScale <= my_dock::dock::DockLayout::kMaxMagnifyScale + 1e-9,
             "effective scale must stay within the configured cap");
}

void DockWindowTest::hoverMagnify_leaveDecaysSmoothly()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    const QRect restRect(window.pos(), window.size());
    const QPoint hovered = DockWindowTestApi::iconRect(window, 1).center();
    sendEnterAt(window, hovered);
    sendMouseMove(window, hovered);
    QTRY_VERIFY_WITH_TIMEOUT(window.width() > restRect.width() + 4, 3000);

    // 离开窗口：强度目标 0，但**指针位置保留**，由 amount 弹簧把窗口平滑收回。
    // 若离开时把光标坐标清成「无效」，内核会立刻回全 1 / 零增长，收缩变成一帧瞬跳
    sendLeave(window);
    QTest::qWait(30);
    QVERIFY2(window.width() > restRect.width(),
             "leaving must not collapse the bar in a single frame");
    QVERIFY2(DockWindowTestApi::frameLeadingGrowth(window) +
                     DockWindowTestApi::frameTrailingGrowth(window) >
                 0.0,
             "growth must decay with the spring, not snap to zero");
    // 最终仍要完全回到静止矩形
    QTRY_COMPARE_WITH_TIMEOUT(QRect(window.pos(), window.size()), restRect, 3000);
}

void DockWindowTest::hoverMagnify_negativeCursorOvershootKeepsGrowing()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    const QRect restRect(window.pos(), window.size());

    // 弹簧阻尼 0.9 会过冲：光标停在条首 / 左内边距附近、目标接近 0 时，值会短暂变成
    // 亚像素负值。内核把 cursor < 0 当「无光标」→ 整条塌回静止布局、下一帧再弹回。
    // 这里直接把弹簧写成负值，断言喂给内核之前已经被夹回条范围
    DockWindowTestApi::forceMagnifyCursor(window, -0.4);
    QVERIFY2(DockWindowTestApi::frameMaxScale(window) > 1.0,
             "a negative overshoot must not be treated as 'no cursor'");
    QVERIFY2(DockWindowTestApi::frameLeadingGrowth(window) +
                     DockWindowTestApi::frameTrailingGrowth(window) >
                 0.0,
             "the bar must keep its growth while the cursor overshoots below zero");
    QVERIFY2(window.width() >= restRect.width(), "the bar must never shrink below its rest width");

    // 显著超调同样被夹住（不是只挡了 -0.x）
    DockWindowTestApi::forceMagnifyCursor(window, -25.0);
    QVERIFY2(DockWindowTestApi::frameMaxScale(window) > 1.0,
             "large overshoot must also be clamped");
    QVERIFY2(DockWindowTestApi::frameLeadingGrowth(window) +
                     DockWindowTestApi::frameTrailingGrowth(window) >
                 0.0,
             "large overshoot must keep the growth");
    QVERIFY2(window.width() >= restRect.width(), "the bar must never shrink below its rest width");
}

void DockWindowTest::hoverMagnify_clickHitsTransformedIcon()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    const QRect restLast = DockWindowTestApi::iconRect(window, 2);

    sendEnterAt(window, restLast.center());
    sendMouseMove(window, restLast.center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.9, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::frameItemRect(window, 2).width() > restLast.width(),
                             3000);

    // 取放大后视觉矩形的右沿：静止矩形里这里已经在图标之外了
    const QRect visual = DockWindowTestApi::frameItemRect(window, 2);
    const QPoint probe(visual.right() - 2, visual.center().y());
    QVERIFY2(!restLast.contains(probe), "probe must sit outside the resting rect");
    // 命中测试与按下事件都判给被放大的那个条目
    QCOMPARE(DockWindowTestApi::hitIndex(window, probe), qsizetype(2));
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(probe), QPointF(window.mapToGlobal(probe)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &press);
    QCOMPARE(DockWindowTestApi::pressedIndex(window), qsizetype(2));
    // 松开之前撤掉按下状态：用例不真的启动程序
    sendLeave(window);
}

void DockWindowTest::hoverMagnify_suppressedWhileDragReordering()
{
    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    const QPoint start = DockWindowTestApi::iconRect(window, 0).center();
    sendEnterAt(window, start);
    sendMouseMove(window, start);
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.9, 3000);

    // 按住第一个图标拖过阈值：进入拖动排序
    const QPoint end = start + QPoint(QGuiApplication::styleHints()->startDragDistance() + 20, 0);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(start), QPointF(window.mapToGlobal(start)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &press);
    sendMouseMove(window, end, Qt::LeftButton);

    // 拖动期间强度立即归零、本帧倍率全为 1：让位平移与放大位移不会叠加
    QVERIFY2(DockWindowTestApi::animator(window).amount() < 1e-9,
             "drag must zero the magnify amount");
    QCOMPARE(DockWindowTestApi::frameMaxScale(window), 1.0);
    const QList<qreal> scales = DockWindowTestApi::frameScales(window);
    QCOMPARE(scales.size(), qsizetype(3));
    for (const qreal scale : scales)
    {
        QCOMPARE(scale, 1.0);
    }

    // 松手：提交顺序并交还放大强度（落点在第一个图标附近，用例不校验启动）
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(end), QPointF(window.mapToGlobal(end)),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &release);
}

void DockWindowTest::hoverMagnify_suppressedWhileExternalDrag()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("magnify-suppressed.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    if (!setupMagnifyWindow(window, 3))
    {
        QSKIP("window could not be exposed on this session");
    }
    sendEnterAt(window, DockWindowTestApi::iconRect(window, 1).center());
    sendMouseMove(window, DockWindowTestApi::iconRect(window, 1).center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.9, 3000);

    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, DockWindowTestApi::iconRect(window, 0).center());
    QVERIFY(DockWindowTestApi::externalDragActive(window));
    // 拖入期间强度与倍率归零：插入位与让位都按静止布局命中
    QVERIFY2(DockWindowTestApi::animator(window).amount() < 1e-9,
             "external drag must zero the magnify amount");
    QCOMPARE(DockWindowTestApi::frameMaxScale(window), 1.0);

    // 落点判定仍在静止布局上：压在第二个图标中心 → 插入下标 1
    sendDragMove(window, mime, DockWindowTestApi::iconRect(window, 1).center());
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));
    sendDragLeave(window);
    QVERIFY(!DockWindowTestApi::externalDragActive(window));
}

void DockWindowTest::leave_triggersAutoHide()
{
    my_dock::ui::DockWindow window;
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    // 光标停在揭示条带里时，收起后会被轮询立刻唤回，测不出「离开即隐藏」；
    // 先把指针挪到屏幕中央，结束后由 CursorRestorer 复位
    const CursorRestorer restoreCursor;
    QScreen* screen = window.screen();
    QVERIFY(screen != nullptr);
    QCursor::setPos(screen->geometry().center());

    const qint32 visibleY = window.y();
    QEvent leaveEvent(QEvent::Leave);
    QApplication::sendEvent(&window, &leaveEvent);

    // 隐藏延迟 450ms + 动画 180ms，留足余量
    QTest::qWait(900);

    QVERIFY2(window.y() > visibleY, "dock did not move down after the pointer left");
}

void DockWindowTest::dragReorder_persistsNewOrder()
{
    // 先写入一份可预测的三条目配置
    my_dock::core::DockModel seed;
    QList<my_dock::core::DockItem> items;
    const char* ids[] = {"item-a", "item-b", "item-c"};
    for (qsizetype i = 0; i < 3; ++i)
    {
        my_dock::core::DockItem item;
        item.id = QString::fromLatin1(ids[i]);
        item.name = item.id;
        item.target = QStringLiteral("C:/Windows/notepad.exe");
        items.append(item);
    }
    seed.setItems(items);
    QString error;
    QVERIFY2(seed.save(&error), qPrintable(error));

    my_dock::ui::DockWindow window;
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const QPointF start(40, 36);
    const QPointF end(160, 36);
    const QPointF globalStart = window.mapToGlobal(start.toPoint());
    const QPointF globalEnd = window.mapToGlobal(end.toPoint());

    QMouseEvent press(QEvent::MouseButtonPress, start, globalStart, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(&window, &press);

    QMouseEvent move(QEvent::MouseMove, end, globalEnd, Qt::NoButton, Qt::LeftButton,
                     Qt::NoModifier);
    QApplication::sendEvent(&window, &move);

    QMouseEvent release(QEvent::MouseButtonRelease, end, globalEnd, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(&window, &release);

    my_dock::core::DockModel reloaded;
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 3);
    QCOMPARE(reloaded.items().at(0).id, QStringLiteral("item-b"));
    QCOMPARE(reloaded.items().at(1).id, QStringLiteral("item-c"));
    QCOMPARE(reloaded.items().at(2).id, QStringLiteral("item-a"));
}

void DockWindowTest::launchpadItem_opensLaunchPad()
{
    // 测试模式的配置目录在多次运行之间是持久的：先删掉上次留下的文件，
    // 末尾的「文件存在」断言才能证明本次关闭真的落过盘
    QFile::remove(my_dock::launcher::LaunchPadItemsStore::defaultFilePath());

    // 只放一个 Launchpad 条目：点击第一个图标即走启动台分支（该类型不带 target）
    my_dock::core::DockModel seed;
    my_dock::core::DockItem item;
    item.id = QStringLiteral("launchpad");
    item.name = QStringLiteral("启动台");
    item.itemClass = my_dock::core::ItemClass::Launchpad;
    seed.setItems({item});
    QString error;
    QVERIFY2(seed.save(&error), qPrintable(error));

    my_dock::ui::DockWindow window;
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const QPointF point(40, 36);
    const QPointF global = window.mapToGlobal(point.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, point, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(&window, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, point, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(&window, &release);

    // 索引在后台线程扫描开始菜单 / 桌面 / PATH，完成后才由 finished 回调创建窗口。
    // 超时留足余量：冷启动时首次扫描可能到秒级
    my_dock::ui::LaunchPadWindow* launchPad = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((launchPad = findLaunchPad()) != nullptr, 20000);
    QVERIFY2(launchPad->isVisible(), "launch pad was created but not shown");

    // 用例只验证「点击 → 弹出」这条链路：立刻关闭，避免全屏窗口遮住后续用例
    launchPad->close();
    QVERIFY2(!launchPad->isVisible(), "launch pad did not hide itself on close");

    // 关闭启动台会把用户条目写回 launchpad-items.json（启动台改成用户条目后不再有
    // launchpad.json）。initTestCase 已把 QStandardPaths 切到测试模式，路径落在 Qt
    // 测试沙箱，不会碰到 %LOCALAPPDATA% 下的真实配置
    const QString configPath = my_dock::launcher::LaunchPadItemsStore::defaultFilePath();
    QVERIFY2(QFileInfo::exists(configPath), qPrintable(configPath));

    // 启动台条目没有 shell 图标，图标由 IconLoader 自绘：验证非空、中心格不透明，
    // 并且换一个尺寸也能正常缩放（QIcon 按需缩放，不依赖固定的绘制边长）
    my_dock::win::IconLoader iconLoader;
    my_dock::core::DockItem iconItem;
    iconItem.id = QStringLiteral("launchpad-icon");
    iconItem.itemClass = my_dock::core::ItemClass::Launchpad;
    const QPixmap iconAt64 = iconLoader.pixmap(iconItem, 64, 1.0);
    QVERIFY2(!iconAt64.isNull(), "launchpad item resolved to an empty icon");
    const QImage iconImage = iconAt64.toImage();
    QVERIFY2(iconImage.pixelColor(iconImage.width() / 2, iconImage.height() / 2).alpha() > 0,
             "launchpad icon is blank in the centre");
    QVERIFY2(!iconLoader.pixmap(iconItem, 16, 2.0).isNull(),
             "launchpad icon failed to scale to a small size");
}

void DockWindowTest::contextMenu_groupsAndIcons()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);

    // 显式注入条目，避免依赖上一次用例写下的 dock.json（首跑与全量跑的 index 0 可能不同）
    my_dock::core::DockItem launchpadItem;
    launchpadItem.id = QStringLiteral("launchpad");
    launchpadItem.name = QStringLiteral("启动台");
    launchpadItem.itemClass = my_dock::core::ItemClass::Launchpad;
    DockWindowTestApi::setItems(window, {launchpadItem});

    // 图标上右键：图标组与 Dock 组同时出现
    {
        QScopedPointer<QMenu> menu(DockWindowTestApi::createContextMenu(window, 0));
        QVERIFY2(!menu.isNull(), "context menu could not be built");

        // 「打开」必须精确匹配：findAction 用 contains，会先命中「打开启动台」
        QAction* openAction = findAction(menu.data(), QStringLiteral("打开"));
        QVERIFY2(openAction != nullptr && openAction->text() == QStringLiteral("打开"),
                 "icon menu must start with the plain open entry");

        QMenu* addMenu = findSubmenu(menu.data(), QStringLiteral("添加图标"));
        QVERIFY2(addMenu != nullptr, "icon menu must offer the add-icon submenu");
        QVERIFY2(findAction(addMenu, QStringLiteral("自定义添加")) != nullptr,
                 "add-icon submenu is missing the custom-add entry");
        QVERIFY2(findAction(addMenu, QStringLiteral("添加文件夹")) != nullptr,
                 "add-icon submenu is missing the add-folder entry");

        QVERIFY2(findAction(menu.data(), QStringLiteral("Dock设置")) != nullptr,
                 "icon menu is missing the dock-settings entry");
        QVERIFY2(findAction(menu.data(), QStringLiteral("隐藏Dock")) != nullptr,
                 "icon menu is missing the hide entry");
        QVERIFY2(findAction(menu.data(), QStringLiteral("退出Dock")) != nullptr,
                 "icon menu is missing the quit entry");

        // 皮肤 / 透明度已移进「Dock设置 → 美化」：右键主菜单里不应再出现这两个子菜单，
        // 否则同一份设置有两套入口，容易只改一边
        QVERIFY2(findSubmenu(menu.data(), QStringLiteral("皮肤")) == nullptr,
                 "skin submenu must live in dock settings, not the context menu");
        QVERIFY2(findSubmenu(menu.data(), QStringLiteral("透明度")) == nullptr,
                 "opacity submenu must live in dock settings, not the context menu");

        // 默认条目现在也允许删除（用户要求：dock 上所有图标都可删）；
        // 「图标设置」仍隐藏：在图标设置里改目标会把它变成普通 App，入口就永久丢了
        QVERIFY2(findAction(menu.data(), QStringLiteral("删除图标")) != nullptr,
                 "built-in default item must expose the delete entry");
        QVERIFY2(findAction(menu.data(), QStringLiteral("图标设置")) == nullptr,
                 "functional singleton must not expose icon settings");
    }

    // 空白处右键：不出现图标组
    {
        QScopedPointer<QMenu> menu(DockWindowTestApi::createContextMenu(window, -1));
        QVERIFY2(!menu.isNull(), "blank-area menu could not be built");
        QVERIFY2(findAction(menu.data(), QStringLiteral("添加图标")) != nullptr,
                 "blank area must still offer adding icons");
        QVERIFY2(findAction(menu.data(), QStringLiteral("打开启动台")) != nullptr,
                 "blank area must still offer the launch pad");
        QVERIFY2(findAction(menu.data(), QStringLiteral("删除图标")) == nullptr,
                 "blank area must not expose the delete entry");
    }
}

void DockWindowTest::contextMenu_userItemsAreDeletable()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);

    // 用户添加的普通程序：可删、可编辑图标
    my_dock::core::DockItem appItem;
    appItem.id = QStringLiteral("user-app");
    appItem.name = QStringLiteral("用户程序");
    appItem.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    appItem.itemClass = my_dock::core::ItemClass::App;
    DockWindowTestApi::setItems(window, {appItem});
    {
        QScopedPointer<QMenu> menu(DockWindowTestApi::createContextMenu(window, 0));
        QVERIFY2(!menu.isNull(), "context menu could not be built");
        QVERIFY2(findAction(menu.data(), QStringLiteral("删除图标")) != nullptr,
                 "user-added item must expose the delete entry");
        QVERIFY2(findAction(menu.data(), QStringLiteral("图标设置")) != nullptr,
                 "user-added App item must expose icon settings");
    }

    // 「新建文件夹菜单」产生的空 Folder：target 与 children 都为空。
    // 它必须可删（否则用户再也删不掉自己建的菜单），但不能提供「打开」这种无动作入口
    my_dock::core::DockItem folderItem;
    folderItem.id = QStringLiteral("user-folder");
    folderItem.name = QStringLiteral("新菜单");
    folderItem.itemClass = my_dock::core::ItemClass::Folder;
    DockWindowTestApi::setItems(window, {folderItem});
    {
        QScopedPointer<QMenu> menu(DockWindowTestApi::createContextMenu(window, 0));
        QVERIFY2(!menu.isNull(), "context menu could not be built");
        QVERIFY2(findAction(menu.data(), QStringLiteral("删除图标")) != nullptr,
                 "empty folder menu must expose the delete entry");
        QAction* openAction = findAction(menu.data(), QStringLiteral("打开"));
        QVERIFY2(openAction == nullptr || openAction->text() != QStringLiteral("打开"),
                 "empty folder menu must not offer a no-op open entry");
    }
}

void DockWindowTest::skinChange_forwardsUserOverridesToHost()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);

    // 构造期应用皮肤时就会记录一次转发参数（宿主未就绪时只记录、不发命令）
    QVERIFY2(DockWindowTestApi::skinPushCount(window) >= 1,
             "skin was not forwarded on construction");
    const qint32 before = DockWindowTestApi::skinPushCount(window);
    DockWindowTestApi::applySkin(window);
    QVERIFY2(DockWindowTestApi::skinPushCount(window) > before,
             "skin change did not forward anything");

    // 转发的是用户覆盖值（-1 表示跟随皮肤），而不是皮肤折算后的最终值
    my_dock::core::DockModel model;
    QString error;
    QVERIFY2(model.load(&error), qPrintable(error));
    QCOMPARE(DockWindowTestApi::lastSkinPushId(window), model.settings().skin);
    QCOMPARE(DockWindowTestApi::lastSkinPushCornerRadius(window), model.settings().cornerRadius);
    QCOMPARE(DockWindowTestApi::lastSkinPushOpacity(window), model.settings().opacity);
}

void DockWindowTest::settings_iconSizeChangeResizesDock()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem first;
    first.id = QStringLiteral("a1");
    first.name = QStringLiteral("A1");
    first.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    first.itemClass = my_dock::core::ItemClass::App;
    my_dock::core::DockItem second = first;
    second.id = QStringLiteral("a2");
    second.name = QStringLiteral("A2");
    DockWindowTestApi::setItems(window, {first, second});
    // 先注入确定基线：构造函数会读真实 dock.json，持久化的 iconSize 可能已经很大
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.iconSize = 32;
    baseline.edge = Qt::BottomEdge;  // 底边停靠时改图标大小才是横向变宽
    baseline.autoHide = false;
    baseline.reserveWorkArea = false;  // 用例不碰真实工作区
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const QSize before = window.size();
    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.iconSize = 72;
    DockWindowTestApi::setSettings(window, settings);
    QTRY_VERIFY2(window.size().width() > before.width(),
                 "increasing iconSize must widen the dock window");
}

void DockWindowTest::renderFps_tiersAndAutoDowngrade()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    // 构造函数会读真实 dock.json：先注入确定基线，避免用户上次保存的帧率影响断言
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = false;
    baseline.renderFps = 120;
    DockWindowTestApi::setSettings(window, baseline);
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 120);
    QCOMPARE(DockWindowTestApi::dropAnimationInterval(window), 8);

    // 手改配置的越界值吸附到最近档位（100 → 90）
    baseline = DockWindowTestApi::settings(window);
    baseline.renderFps = 100;
    DockWindowTestApi::setSettings(window, baseline);
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 90);

    baseline = DockWindowTestApi::settings(window);
    baseline.renderFps = 120;
    DockWindowTestApi::setSettings(window, baseline);
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 120);

    // 19 帧慢帧还不降档，第 20 帧才降一档（120 → 90）
    for (qint32 frame = 0; frame < 19; ++frame)
    {
        DockWindowTestApi::notePaintCost(window, 100);
    }
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 120);
    // 中间夹一帧快帧就清零：再喂 19 帧慢帧仍然不降
    DockWindowTestApi::notePaintCost(window, 0);
    for (qint32 frame = 0; frame < 19; ++frame)
    {
        DockWindowTestApi::notePaintCost(window, 100);
    }
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 120);
    DockWindowTestApi::notePaintCost(window, 100);
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 90);
    QCOMPARE(DockWindowTestApi::dropAnimationInterval(window), 11);

    // 继续持续慢帧：90 → 60 → 30，最低档不再降
    for (qint32 frame = 0; frame < 20; ++frame)
    {
        DockWindowTestApi::notePaintCost(window, 100);
    }
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 60);
    QCOMPARE(DockWindowTestApi::dropAnimationInterval(window), 16);
    for (qint32 frame = 0; frame < 20; ++frame)
    {
        DockWindowTestApi::notePaintCost(window, 100);
    }
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 30);
    QCOMPARE(DockWindowTestApi::dropAnimationInterval(window), 33);
    for (qint32 frame = 0; frame < 60; ++frame)
    {
        DockWindowTestApi::notePaintCost(window, 100);
    }
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 30);

    // 重新应用设置即把运行期降档复位到用户选择的档位
    baseline = DockWindowTestApi::settings(window);
    baseline.renderFps = 60;
    DockWindowTestApi::setSettings(window, baseline);
    QCOMPARE(DockWindowTestApi::effectiveRenderFps(window), 60);
}

void DockWindowTest::revealZone_hoverDoesNotRevealRepeatedly()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("a1");
    item.name = QStringLiteral("A1");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    DockWindowTestApi::setItems(window, {item});
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = true;
    baseline.reserveWorkArea = false;
    baseline.edge = Qt::BottomEdge;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    QScreen* screen = window.screen();
    QVERIFY(screen != nullptr);
    const QRect screenBounds = screen->geometry();
    // 唤出条带按物理屏边界算（与任务栏是否自动隐藏无关）
    const QRect screenArea = screen->geometry();
    const CursorRestorer restoreCursor;

    // 先停在屏幕中央把 dock 收起
    QCursor::setPos(screenBounds.center());
    DockWindowTestApi::hideDock(window);
    QVERIFY2(DockWindowTestApi::dockHidden(window), "auto-hide should hide the dock");

    // 光标贴住屏幕底边（唤出条带）后不再移动：dock 应当只被唤出一次并一直保持。
    // 回归：唤出后 dock 停在任务栏上方，光标在条带里但不在 dock 上，
    // 旧的 leaveEvent 会排隐藏 → 收起 → 轮询再唤出，动画反复上滑。
    const QPoint bandPoint(screenArea.center().x(), screenArea.bottom());
    QCursor::setPos(bandPoint);
    QTRY_VERIFY_WITH_TIMEOUT(!DockWindowTestApi::dockHidden(window), 3000);

    // 持续 1.5 秒采样：一旦出现「收起」，就说明唤出动画又在循环
    QElapsedTimer holdClock;
    holdClock.start();
    while (holdClock.elapsed() < 1500)
    {
        QTest::qWait(50);
        QVERIFY2(!DockWindowTestApi::dockHidden(window),
                 "hovering the reveal band must keep the dock shown, not hide/reveal in a loop");
    }

    // 离开条带与 dock 后照常收起
    QCursor::setPos(screenBounds.center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::dockHidden(window), 3000);
}

void DockWindowTest::placement_reservesTaskbarThickness()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = true;
    baseline.reserveWorkArea = false;
    baseline.edge = Qt::BottomEdge;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    QScreen* screen = window.screen();
    QVERIFY(screen != nullptr);
    const std::optional<my_dock::win::TaskbarMetrics> taskbar =
        my_dock::win::taskbarMetrics(screen->geometry(), screen->devicePixelRatio());
    if (!taskbar.has_value())
    {
        QSKIP("no taskbar on this session");
    }
    if (taskbar->edge != Qt::BottomEdge)
    {
        QSKIP("taskbar is not on the bottom edge of this session");
    }

    // 无论任务栏当前是否自动隐藏，dock 的底边都必须在「屏幕底边 - 任务栏常态厚度」之上，
    // 否则唤出任务栏时会被 dock 遮住
    const qint32 taskbarTop = screen->geometry().bottom() - taskbar->thickness;
    QVERIFY2(window.geometry().bottom() <= taskbarTop,
             "dock must sit above the taskbar's normal thickness, hidden or not");
}

void DockWindowTest::hideDockViaMenu_entersDoNotDisturb()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("a1");
    item.name = QStringLiteral("A1");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    DockWindowTestApi::setItems(window, {item});
    // 注入确定的自动隐藏基线：构造函数读的是真实 dock.json，autoHide 可能已被关掉
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = true;
    baseline.reserveWorkArea = false;
    baseline.edge = Qt::BottomEdge;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    QScopedPointer<QMenu> menu(DockWindowTestApi::createContextMenu(window, 0));
    QAction* hideAction = nullptr;
    for (QAction* action : menu->actions())
    {
        if (!action->isSeparator() && action->text().startsWith(QStringLiteral("隐藏Dock")))
        {
            hideAction = action;
            break;
        }
    }
    QVERIFY2(hideAction != nullptr, "context menu has no hide entry");
    hideAction->trigger();
    QVERIFY2(DockWindowTestApi::dockHidden(window),
             "hide entry must put the dock into the hidden state");

    // 把光标放到屏幕下缘的唤出条带：免打扰必须压住唤出轮询。
    // 用 RAII 恢复光标：循环里的断言失败会提前 return，不恢复会把用户的指针留在屏幕边缘
    const CursorRestorer restoreCursor;
    QScreen* screen = QGuiApplication::primaryScreen();
    if (screen != nullptr)
    {
        // 唤出条带按物理屏边界算（与任务栏是否自动隐藏无关）
        const QRect area = screen->geometry();
        QCursor::setPos(QPoint(area.center().x(), area.bottom() - 1));
    }
    for (qint32 attempt = 0; attempt < 5; ++attempt)
    {
        QTest::qWait(60);
        QVERIFY2(
            DockWindowTestApi::dockHidden(window),
            "do-not-disturb must keep the dock hidden even with the cursor on the reveal strip");
    }
    // 自动隐藏收起（非用户主动隐藏）后关掉自动隐藏：应重新唤出
    DockWindowTestApi::showDock(window);
    my_dock::core::DockSettings autoHideAgain = DockWindowTestApi::settings(window);
    autoHideAgain.autoHide = true;
    DockWindowTestApi::setSettings(window, autoHideAgain);
    DockWindowTestApi::hideDock(window);
    QVERIFY2(DockWindowTestApi::dockHidden(window), "auto-hide should hide the dock");
    my_dock::core::DockSettings autoHideOff = DockWindowTestApi::settings(window);
    autoHideOff.autoHide = false;
    DockWindowTestApi::setSettings(window, autoHideOff);
    QTRY_VERIFY2(!DockWindowTestApi::dockHidden(window),
                 "disabling auto-hide must reveal an auto-hidden dock");

    // 关掉自动隐藏不能把「用户主动隐藏」的 dock 复活：先用菜单再隐藏一次（标记主动隐藏）
    menu.reset(DockWindowTestApi::createContextMenu(window, 0));
    QAction* hideAgain = nullptr;
    for (QAction* action : menu->actions())
    {
        if (!action->isSeparator() && action->text().startsWith(QStringLiteral("隐藏Dock")))
        {
            hideAgain = action;
            break;
        }
    }
    QVERIFY2(hideAgain != nullptr, "context menu has no hide entry");
    hideAgain->trigger();
    QVERIFY2(DockWindowTestApi::dockHidden(window), "hide entry must hide the dock again");

    // 先切回 true 再切 false：否则「由开切关」的转换根本不会发生，断言等于没测
    my_dock::core::DockSettings restoreAutoHide = DockWindowTestApi::settings(window);
    restoreAutoHide.autoHide = true;
    DockWindowTestApi::setSettings(window, restoreAutoHide);
    QVERIFY2(DockWindowTestApi::dockHidden(window), "user-hidden dock must stay hidden");

    my_dock::core::DockSettings after = DockWindowTestApi::settings(window);
    after.autoHide = false;
    DockWindowTestApi::setSettings(window, after);
    QVERIFY2(DockWindowTestApi::dockHidden(window),
             "user-hidden dock must stay hidden when auto-hide is off");
}

void DockWindowTest::hideDock_bottomEdge_movesFullyOffScreen()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("a1");
    item.name = QStringLiteral("A1");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    DockWindowTestApi::setItems(window, {item});
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = true;
    baseline.reserveWorkArea = false;
    baseline.edge = Qt::BottomEdge;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    QScreen* screen = window.screen();
    QVERIFY(screen != nullptr);
    const QRect screenBounds = screen->geometry();

    // 隐藏后会启动唤出轮询，而轮询直接读真实光标：光标若停在底部 3px 条带里，
    // dock 会在滑出动画完成前被唤回，断言就永远看不到越界位置。
    // 先把光标挪到屏幕中央，结束后由 RAII 复原
    const CursorRestorer restoreCursor;
    QCursor::setPos(screenBounds.center());

    DockWindowTestApi::hideDock(window);
    QVERIFY2(DockWindowTestApi::dockHidden(window), "auto-hide should hide the dock");

    // 滑出动画结束后窗口最多只留 kPeekPx 在自己这块屏内：
    // 单屏时是整块落到物理屏之外；多屏相邻时（隐藏会落到隔壁屏）退回探出 kPeekPx。
    // 两种都要求「几乎完全收起」，绝不能像修复前那样停在任务栏上沿、露出大半条 dock
    const qint32 maxVisibleY = screenBounds.bottom() - my_dock::dock::AutoHide::kPeekPx + 1;
    QTRY_VERIFY2(window.y() >= maxVisibleY,
                 "auto-hidden dock must leave the screen, not stop at the work-area edge");
}

void DockWindowTest::toggleDock_showsAndStaysVisible()
{
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem item;
    item.id = QStringLiteral("a1");
    item.name = QStringLiteral("A1");
    item.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    item.itemClass = my_dock::core::ItemClass::App;
    DockWindowTestApi::setItems(window, {item});
    my_dock::core::DockSettings baseline = DockWindowTestApi::settings(window);
    baseline.autoHide = true;
    baseline.reserveWorkArea = false;
    baseline.edge = Qt::BottomEdge;
    // 缩短隐藏延迟：用例只需要证明「唤出后确实排过一次隐藏就会失败」
    baseline.hideDelayMs = 120;
    DockWindowTestApi::setSettings(window, baseline);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    // 快捷键唤出时光标通常不在 dock 上，这正是「弹出即收起」的触发条件：
    // 把光标停在屏幕中央，并保证唤出轮询不会因为光标贴边而把 dock 再次唤出
    const CursorRestorer restoreCursor;
    QScreen* screen = window.screen();
    QVERIFY(screen != nullptr);
    QCursor::setPos(screen->geometry().center());

    DockWindowTestApi::hideDock(window);
    QVERIFY2(DockWindowTestApi::dockHidden(window), "auto-hide should hide the dock");

    DockWindowTestApi::toggleDock(window);
    QVERIFY2(!DockWindowTestApi::dockHidden(window), "toggle must reveal an auto-hidden dock");

    // 等三个隐藏延迟：唤出后不得再排自动隐藏，否则 dock 会在这段时间里自己滑下去
    QTest::qWait(baseline.hideDelayMs * 3);
    QVERIFY2(!DockWindowTestApi::dockHidden(window),
             "hotkey reveal must not schedule another auto-hide");
}
void DockWindowTest::dropOnFolderIcon_appendsChild()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("menu-child.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("menu");
    folder.name = QStringLiteral("菜单");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    DockWindowTestApi::setItems(window, {folder});
    applyDropBaseline(window);

    const QPoint target = DockWindowTestApi::iconRect(window, 0).center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});

    // DragMove 决定落点：压在 Folder 图标上就是「作为子项加入」，不是插入新图标
    sendDragEnter(window, mime, target);
    QVERIFY2(DockWindowTestApi::externalDragActive(window),
             "drag enter must switch the drop state on");
    sendDragMove(window, mime, target);
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(0));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));
    sendDrop(window, mime, target);

    QCOMPARE(DockWindowTestApi::items(window).size(), 1);
    const QList<my_dock::core::DockChildItem> children =
        DockWindowTestApi::items(window).at(0).children;
    QCOMPARE(children.size(), 1);
    QCOMPARE(children.at(0).name, QStringLiteral("menu-child"));
    QVERIFY2(children.at(0).itemClass == my_dock::core::ItemClass::App,
             "a dropped file must become an App child");
    QVERIFY2(!children.at(0).id.isEmpty(), "the child needs a stable id");

    // 落盘后重载仍在：重启 dock 不该丢刚拖进去的子项
    my_dock::core::DockModel reloaded;
    QString error;
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 1);
    QCOMPARE(reloaded.items().at(0).children.size(), 1);
    QCOMPARE(reloaded.items().at(0).children.at(0).target, children.at(0).target);

    // 同一个文件再拖一次：按归一后的 target 判重（大小写 / 斜杠 / 长路径前缀），不再追加
    sendDragEnter(window, mime, target);
    sendDrop(window, mime, target);
    QCOMPARE(DockWindowTestApi::items(window).at(0).children.size(), 1);
    QVERIFY2(!DockWindowTestApi::externalDragActive(window), "drop must reset the drop state");
}

void DockWindowTest::dropOnLaunchpadIcon_addsToLaunchPad()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("lp-added.txt"));
    QVERIFY(!filePath.isEmpty());

    // 启动台条目文件先清空：这条用例只关心「拖到图标上会加进启动台」，
    // 落位（最小空白网格）由 LaunchPadItems / LaunchPadController 的用例覆盖
    const QString launchpadPath = my_dock::launcher::LaunchPadItemsStore::defaultFilePath();
    QFile::remove(launchpadPath);

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem launchpadItem;
    launchpadItem.id = QStringLiteral("launchpad");
    launchpadItem.name = QStringLiteral("启动台");
    launchpadItem.itemClass = my_dock::core::ItemClass::Launchpad;
    DockWindowTestApi::setItems(window, {launchpadItem});
    applyDropBaseline(window);

    const QPoint target = DockWindowTestApi::iconRect(window, 0).center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});

    // 拖到启动台图标上：容器落点，既不是「在 dock 里插一格」也不是 Folder 子项
    sendDragEnter(window, mime, target);
    QVERIFY2(DockWindowTestApi::externalDragActive(window),
             "drag enter must switch the drop state on");
    sendDragMove(window, mime, target);
    QCOMPARE(DockWindowTestApi::externalDropLaunchPadIndex(window), qsizetype(0));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(-1));
    sendDrop(window, mime, target);

    // dock 里没有新增图标：应用进的是启动台
    QCOMPARE(DockWindowTestApi::items(window).size(), 1);
    QCOMPARE(DockWindowTestApi::items(window).at(0).itemClass, my_dock::core::ItemClass::Launchpad);
    QVERIFY2(!DockWindowTestApi::externalDragActive(window), "drop must reset the drop state");

    // 控制器已经落盘：启动台条目文件里多了一条，槽位是 0（空启动台的最小空格）
    QVERIFY2(QFileInfo::exists(launchpadPath),
             "dropping on the launchpad icon must persist a launchpad entry");
    QFile file(launchpadPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const QJsonArray items = root.value(QStringLiteral("items")).toArray();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("lp-added"));
    QCOMPARE(items.at(0).toObject().value(QStringLiteral("order")).toInt(-1), 0);

    // 同一个文件再拖一次：启动台按 target 去重，不会变成两条
    sendDragEnter(window, mime, target);
    sendDrop(window, mime, target);
    QFile reread(launchpadPath);
    QVERIFY(reread.open(QIODevice::ReadOnly));
    const QJsonArray after =
        QJsonDocument::fromJson(reread.readAll()).object().value(QStringLiteral("items")).toArray();
    reread.close();
    QCOMPARE(after.size(), 1);
    QCOMPARE(DockWindowTestApi::items(window).size(), 1);
}

void DockWindowTest::dropOnFolderIcon_multiItemTargetsOnlyFolder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("folder-only.txt"));
    QVERIFY(!filePath.isEmpty());

    // 启动台条目文件先清掉：本用例要断言「没有走启动台分支」，文件不应被创建
    const QString launchpadPath = my_dock::launcher::LaunchPadItemsStore::defaultFilePath();
    QFile::remove(launchpadPath);

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem startMenu;
    startMenu.id = QStringLiteral("start");
    startMenu.name = QStringLiteral("开始菜单");
    startMenu.itemClass = my_dock::core::ItemClass::StartMenu;
    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("menu");
    folder.name = QStringLiteral("菜单");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    DockWindowTestApi::setItems(window, {startMenu, folder});
    applyDropBaseline(window);

    const QPoint target = DockWindowTestApi::iconRect(window, 1).center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, target);
    sendDragMove(window, mime, target);

    // 关键断言：Folder 下标是 1 时，启动台落点必须仍是 -1（回归 qBound 把 -1 夹成 0）
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(1));
    QCOMPARE(DockWindowTestApi::externalDropLaunchPadIndex(window), qsizetype(-1));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));

    sendDrop(window, mime, target);
    QCOMPARE(DockWindowTestApi::items(window).size(), 2);
    const QList<my_dock::core::DockChildItem> children =
        DockWindowTestApi::items(window).at(1).children;
    QCOMPARE(children.size(), 1);
    QCOMPARE(children.at(0).name, QStringLiteral("folder-only"));
    QVERIFY2(!QFileInfo::exists(launchpadPath),
             "a Folder drop must not create or modify the launchpad items file");
}

void DockWindowTest::dropOnLaunchpadIcon_multiItemTargetsOnlyLaunchpad()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("lp-only.txt"));
    QVERIFY(!filePath.isEmpty());

    const QString launchpadPath = my_dock::launcher::LaunchPadItemsStore::defaultFilePath();
    QFile::remove(launchpadPath);

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    my_dock::core::DockItem startMenu;
    startMenu.id = QStringLiteral("start");
    startMenu.name = QStringLiteral("开始菜单");
    startMenu.itemClass = my_dock::core::ItemClass::StartMenu;
    my_dock::core::DockItem launchpadItem;
    launchpadItem.id = QStringLiteral("launchpad");
    launchpadItem.name = QStringLiteral("启动台");
    launchpadItem.itemClass = my_dock::core::ItemClass::Launchpad;
    DockWindowTestApi::setItems(window, {startMenu, launchpadItem});
    applyDropBaseline(window);

    const QPoint target = DockWindowTestApi::iconRect(window, 1).center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, target);
    sendDragMove(window, mime, target);

    // 关键断言：启动台下标的 1 时，Folder 落点必须仍是 -1，不能同时落到 0 号条目
    QCOMPARE(DockWindowTestApi::externalDropLaunchPadIndex(window), qsizetype(1));
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(-1));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));

    sendDrop(window, mime, target);
    QCOMPARE(DockWindowTestApi::items(window).size(), 2);
    QFile file(launchpadPath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonArray items =
        QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("items")).toArray();
    file.close();
    QCOMPARE(items.size(), 1);
    QCOMPARE(items.at(0).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("lp-only"));
}

void DockWindowTest::dropOnDock_insertsAtIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("dropped-one.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(3));
    applyDropBaseline(window);

    // 第 0 与第 1 个图标之间 = 插入下标 1
    const QPoint local = slotBoundary(window, 0);
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, local);
    sendDragMove(window, mime, local);
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));
    sendDrop(window, mime, local);

    const QList<my_dock::core::DockItem> after = DockWindowTestApi::items(window);
    QCOMPARE(after.size(), 4);
    QCOMPARE(after.at(0).name, QStringLiteral("app-0"));
    QCOMPARE(after.at(1).name, QStringLiteral("dropped-one"));
    QCOMPARE(after.at(2).name, QStringLiteral("app-1"));
    QCOMPARE(after.at(3).name, QStringLiteral("app-2"));
    QVERIFY2(after.at(1).itemClass == my_dock::core::ItemClass::App,
             "a dropped text file must become an App item");

    // 落盘后重载：顺序与条目都在，用户重启 dock 后新图标不该消失
    my_dock::core::DockModel reloaded;
    QString error;
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.items().size(), 4);
    QCOMPARE(reloaded.items().at(1).name, QStringLiteral("dropped-one"));

    // 重复拖同一个文件：跳过，不重复插
    QMimeData duplicate;
    fillLocalFileMime(duplicate, {filePath});
    sendDragEnter(window, duplicate, local);
    sendDrop(window, duplicate, local);
    QCOMPARE(DockWindowTestApi::items(window).size(), 4);
}

void DockWindowTest::dropMultipleFiles_insertsAll()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString first = writeStubFile(dir, QStringLiteral("multi-a.txt"));
    const QString second = writeStubFile(dir, QStringLiteral("multi-b.txt"));
    QVERIFY(!first.isEmpty());
    QVERIFY(!second.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(2));
    applyDropBaseline(window);

    const QPoint local = slotBoundary(window, 0);  // 插到 app-0 与 app-1 之间
    QMimeData mime;
    fillLocalFileMime(mime, {first, second});
    sendDragEnter(window, mime, local);
    sendDrop(window, mime, local);

    const QList<my_dock::core::DockItem> after = DockWindowTestApi::items(window);
    QCOMPARE(after.size(), 4);
    // 一次拖入保持拖拽里的顺序，都落在同一个落点、后面的依次后移
    QCOMPARE(after.at(1).name, QStringLiteral("multi-a"));
    QCOMPARE(after.at(2).name, QStringLiteral("multi-b"));
    QCOMPARE(after.at(3).name, QStringLiteral("app-1"));
}

void DockWindowTest::dropShortcut_usesTargetNameAndAppClass()
{
    // 不绑定 notepad：Windows Sandbox 的精简镜像里可能没有它。任取一个系统 exe 当
    // 快捷方式目标即可——用例只关心「展示名取目标文件名、.lnk 保留本体、类为 App」。
    QString sourceExe;
    const QStringList candidates{
        QStringLiteral("C:/Windows/System32/notepad.exe"),
        QStringLiteral("C:/Windows/System32/cmd.exe"),
        QStringLiteral("C:/Windows/System32/rundll32.exe"),
        QStringLiteral("C:/Windows/System32/write.exe"),
    };
    for (const QString& candidate : candidates)
    {
        if (QFileInfo::exists(candidate))
        {
            sourceExe = candidate;
            break;
        }
    }
    if (sourceExe.isEmpty())
    {
        QSKIP("no copyable system executable is available on this machine");
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString copiedTarget = dir.filePath(QStringLiteral("目标程序.exe"));
    QVERIFY2(QFile::copy(sourceExe, copiedTarget),
             "could not copy a stub target executable for the .lnk");
    // 大写后缀：个别安全软件只拦截小写 .lnk，Windows 的扩展名匹配不区分大小写
    const QString shortcut =
        my_dock::test::createShortcut(copiedTarget, dir.filePath(QStringLiteral("快捷方式.LNK")));
    if (shortcut.isEmpty())
    {
        QSKIP("could not create a .lnk on this machine");
    }

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(1));
    applyDropBaseline(window);

    const QPoint local = slotBoundary(window, 0);  // 追加到末尾
    QMimeData mime;
    fillLocalFileMime(mime, {shortcut});
    sendDragEnter(window, mime, local);
    sendDrop(window, mime, local);

    QCOMPARE(DockWindowTestApi::items(window).size(), 2);
    const my_dock::core::DockItem added = DockWindowTestApi::items(window).at(1);
    // target 保留 .lnk 本体：启动时由 shell 套用快捷方式里的参数 / 工作目录
    QCOMPARE(added.target, QFileInfo(shortcut).absoluteFilePath());
    QVERIFY2(added.itemClass == my_dock::core::ItemClass::App, "a .lnk must be an App item");
    // 展示名取快捷方式指向的目标文件名，而不是「快捷方式」
    QCOMPARE(added.name, QStringLiteral("目标程序"));
}

void DockWindowTest::externalDrag_suppressesAutoHide()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("hover-file.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(2));
    applyDropBaseline(window, 80);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const QPoint local = DockWindowTestApi::iconRect(window, 0).center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});

    // 先让状态机真的排上一次隐藏：Leave 等价于光标离开 dock
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&window, &leave);
    QTest::qWait(20);
    QVERIFY2(!DockWindowTestApi::dockHidden(window), "hide delay must not elapse within 20ms");

    // 拖拽压上来必须撤销已排的隐藏：dock 在拖动中滑走的话用户无处释放
    sendDragEnter(window, mime, local);
    QVERIFY2(DockWindowTestApi::externalDragActive(window),
             "drag enter must switch the drop state on");
    QTest::qWait(240);
    QVERIFY2(!DockWindowTestApi::dockHidden(window),
             "auto-hide must be suppressed while an external drag is over the dock");

    // 拖离：状态复位、占位块收回，自动隐藏交还状态机
    sendDragLeave(window);
    QVERIFY2(!DockWindowTestApi::externalDragActive(window),
             "drag leave must reset the drag state");
    QVERIFY2(!DockWindowTestApi::externalDropIndicatorActive(window),
             "the drop indicator must be gone after the drag leaves");
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(-1));
    QTRY_VERIFY2(DockWindowTestApi::externalDropOpen(window) < 0.02,
                 "the placeholder must retract after the drag leaves");
}

void DockWindowTest::externalDrag_updatesInsertIndexAndOffsets()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("moving.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(4));
    applyDropBaseline(window);

    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, DockWindowTestApi::iconRect(window, 0).center());
    QVERIFY2(DockWindowTestApi::externalDragActive(window),
             "drag enter must switch the drop state on");

    // 落在第 1、2 个图标之间：插入下标 2，其后的条目要让开一格
    sendDragMove(window, mime, slotBoundary(window, 1));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(2));
    const qreal stride = DockWindowTestApi::dropSlotStride(window);
    QVERIFY2(stride > 0.0, "the slot stride must be positive");
    QVERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 0)) < 0.5,
             "items before the gap must not move");
    QTRY_VERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 2) - stride) < 1.0,
                 "items after the gap must make room for one slot");
    QTRY_VERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 3) - stride) < 1.0,
                 "every item after the gap shifts by the same slot");
    QTRY_VERIFY2(DockWindowTestApi::externalDropOpen(window) > 0.9,
                 "the insertion placeholder must open up");

    // 落点前移一格：目标重算，新落点之后的条目重新让位
    sendDragMove(window, mime, slotBoundary(window, 0));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));
    QTRY_VERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 1) - stride) < 1.0,
                 "the new gap must open after the first item");
    QVERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 0)) < 0.5,
             "the first item stays before the gap");

    // 拖离：指示器与让位偏移一起收回；落点下标保留到下一轮拖拽（松手落库要用它）
    sendDragLeave(window);
    QVERIFY(!DockWindowTestApi::externalDragActive(window));
    QVERIFY2(!DockWindowTestApi::externalDropIndicatorActive(window),
             "the drop indicator must be gone after the drag leaves");
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));
    QTRY_VERIFY2(qAbs(DockWindowTestApi::externalDropOffset(window, 1)) < 0.5,
                 "the shift must retract after the drag leaves");
    QTRY_VERIFY2(DockWindowTestApi::externalDropOpen(window) < 0.02,
                 "the placeholder must retract after the drag leaves");
}
void DockWindowTest::dropAtGapBoundary_landsAtShownIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("boundary.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(3));
    applyDropBaseline(window);

    // 精确落在第 0 / 1 个图标中心的中点：再往右一点就会被判成下标 2
    const QPoint boundary = slotBoundary(window, 0);
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, boundary);
    sendDragMove(window, mime, boundary);
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));

    sendDrop(window, mime, boundary);
    QCOMPARE(DockWindowTestApi::items(window).size(), 4);
    QCOMPARE(DockWindowTestApi::items(window).at(1).name, QStringLiteral("boundary"));
    QCOMPARE(DockWindowTestApi::items(window).at(2).name, QStringLiteral("app-1"));
}

void DockWindowTest::dropPastBoundary_keepsLastDragFrameIndex()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("past-boundary.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(3));
    applyDropBaseline(window);

    const QPoint boundary = slotBoundary(window, 0);
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, boundary);
    sendDragMove(window, mime, boundary);
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(1));

    // 真实拖放里 release 位置可能与最后一帧差几个像素：越过第 1 个图标中心后按坐标重算
    // 会得到下标 2，但用户看到的是下标 1 的占位块。落点必须以最后一帧为准，
    // 否则「收起额外槽 + 条重新居中」之后重算会差一格
    const QPoint release = DockWindowTestApi::iconRect(window, 1).center() + QPoint(2, 0);
    sendDrop(window, mime, release);
    QCOMPARE(DockWindowTestApi::items(window).size(), 4);
    QCOMPARE(DockWindowTestApi::items(window).at(1).name, QStringLiteral("past-boundary"));
    QCOMPARE(DockWindowTestApi::items(window).at(2).name, QStringLiteral("app-1"));
}

void DockWindowTest::dropWithoutDragMove_fallsBackToReleasePoint()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("no-move.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(3));
    applyDropBaseline(window);

    // 只有 DragEnter：没有任何拖动帧，窗口也没有为插入位多留格子
    const QPoint boundary = slotBoundary(window, 0);
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, boundary);
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));
    QVERIFY(!DockWindowTestApi::externalDropIndicatorActive(window));

    // 兜底路径：按松手坐标算一次，仍然落在 app-0 与 app-1 之间
    sendDrop(window, mime, boundary);
    QCOMPARE(DockWindowTestApi::items(window).size(), 4);
    QCOMPARE(DockWindowTestApi::items(window).at(1).name, QStringLiteral("no-move"));
    QCOMPARE(DockWindowTestApi::items(window).at(2).name, QStringLiteral("app-1"));
}
void DockWindowTest::extraSlotRearmsOnlyAfterAnimation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("slot-rearm.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(3));
    applyDropBaseline(window);

    const qint32 baseWidth = window.width();
    const qint32 stride = qRound(DockWindowTestApi::dropSlotStride(window));
    QVERIFY2(stride > 0, "the slot stride must be positive");

    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, DockWindowTestApi::iconRect(window, 0).center());
    sendDragMove(window, mime, slotBoundary(window, 0));
    const qint32 grownWidth = window.width();
    QVERIFY2(grownWidth >= baseWidth + stride - 1, "insert mode must widen the dock by one slot");

    // 拖离：偏移还在退回途中（约 135ms），此时不能收回额外槽——否则尾部图标会被
    // 窗口边缘裁掉、占位块也会先消失
    sendDragLeave(window);
    QCOMPARE(window.width(), grownWidth);
    // 动画收敛之后才收回，窗口回到拖拽前的宽度
    QTRY_COMPARE_WITH_TIMEOUT(window.width(), baseWidth, 2000);
}

void DockWindowTest::dragAcrossFolder_keepsGeometry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("folder-sweep.txt"));
    QVERIFY(!filePath.isEmpty());

    // 第一个条目是 Folder（带子项），后两个是普通 App
    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("folder-a");
    folder.name = QStringLiteral("菜单");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    my_dock::core::DockChildItem child;
    child.id = QStringLiteral("child-a");
    child.name = QStringLiteral("子项");
    child.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    folder.children.append(child);

    QList<my_dock::core::DockItem> items = makeAppItems(2);
    items.prepend(folder);

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, items);
    applyDropBaseline(window);

    const qint32 baseWidth = window.width();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, DockWindowTestApi::iconRect(window, 0).center());
    sendDragMove(window, mime, slotBoundary(window, 1));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(2));
    const qint32 grownWidth = window.width();
    QVERIFY2(grownWidth > baseWidth, "the first insert-mode frame must widen the dock");

    // 扫到 Folder 图标上：进入 Folder 模式，但窗口几何不能跟着变
    // （否则每次扫过带 Folder 的 dock 都会重算几何 + 预热图标 + 预热背景 + AppBar 预留）
    sendDragMove(window, mime, DockWindowTestApi::iconRect(window, 0).center());
    QCOMPARE(DockWindowTestApi::externalDropFolderIndex(window), qsizetype(0));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(-1));
    QCOMPARE(window.width(), grownWidth);

    // 再扫回插入位：几何仍然不变
    sendDragMove(window, mime, slotBoundary(window, 1));
    QCOMPARE(DockWindowTestApi::externalDropInsertIndex(window), qsizetype(2));
    QCOMPARE(window.width(), grownWidth);

    sendDragLeave(window);
}

void DockWindowTest::dropCancelsPendingAutoHide()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("drop-nohide.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, makeAppItems(2));
    // 80ms 隐藏延迟：落点后只要排上隐藏，200ms 内一定滑走
    applyDropBaseline(window, 80);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const QPoint local = slotBoundary(window, 0);
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(window, mime, local);
    sendDragMove(window, mime, local);
    // UrlDropHandler 先发 dragActiveChanged(false)，再发 pathsDropped；前者在光标不在
    // dock 上时会排隐藏（underMouse 不可靠），落点分支必须把它撤掉
    sendDrop(window, mime, local);
    QCOMPARE(DockWindowTestApi::items(window).size(), 3);

    QTest::qWait(240);
    QVERIFY2(!DockWindowTestApi::dockHidden(window),
             "a successful drop must not leave an auto-hide pending");
}

void DockWindowTest::folderMenuDrop_targetsFolderById()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString filePath = writeStubFile(dir, QStringLiteral("menu-drop.txt"));
    QVERIFY(!filePath.isEmpty());

    my_dock::core::DockItem folderA;
    folderA.id = QStringLiteral("folder-a");
    folderA.name = QStringLiteral("菜单A");
    folderA.itemClass = my_dock::core::ItemClass::Folder;
    my_dock::core::DockChildItem child;
    child.id = QStringLiteral("a-child");
    child.name = QStringLiteral("子项");
    child.target = QStringLiteral("C:/Windows/System32/notepad.exe");
    folderA.children.append(child);

    my_dock::core::DockItem folderB;
    folderB.id = QStringLiteral("folder-b");
    folderB.name = QStringLiteral("菜单B");
    folderB.itemClass = my_dock::core::ItemClass::Folder;

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, {folderA, folderB});
    applyDropBaseline(window);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    // 点击 A（带子项的 Folder）弹出菜单
    const QPointF iconCenter = DockWindowTestApi::iconRect(window, 0).center();
    const QPointF iconGlobal = window.mapToGlobal(iconCenter.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, iconCenter, iconGlobal, Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, iconCenter, iconGlobal, Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &release);

    my_dock::ui::FolderMenu* menu = findFolderMenu();
    QVERIFY2(menu != nullptr, "clicking a folder with children must open the folder menu");

    // 菜单开着时在 A 之前插入另一个 Folder：A 的下标从 0 变成 1
    my_dock::core::DockItem folderC;
    folderC.id = QStringLiteral("folder-c");
    folderC.name = QStringLiteral("菜单C");
    folderC.itemClass = my_dock::core::ItemClass::Folder;
    QList<my_dock::core::DockItem> reordered = DockWindowTestApi::items(window);
    reordered.prepend(folderC);
    DockWindowTestApi::setItems(window, reordered);

    // 往菜单里拖入一个文件并松手
    const QPoint menuPoint = menu->rect().center();
    QMimeData mime;
    fillLocalFileMime(mime, {filePath});
    sendDragEnter(*menu, mime, menuPoint);
    sendDrop(*menu, mime, menuPoint);

    const auto childCountOf = [&window](const QString& id) -> qsizetype
    {
        for (const my_dock::core::DockItem& item : DockWindowTestApi::items(window))
        {
            if (item.id == id)
            {
                return item.children.size();
            }
        }
        return -1;
    };
    // 信号排队发射：等它送到 DockWindow，再断言落到了原 Folder（而不是现在下标 0 的 C）
    QTRY_COMPARE_WITH_TIMEOUT(childCountOf(QStringLiteral("folder-a")), qsizetype(2), 2000);
    QCOMPARE(childCountOf(QStringLiteral("folder-c")), qsizetype(0));
    QCOMPARE(childCountOf(QStringLiteral("folder-b")), qsizetype(0));
}

void DockWindowTest::folderMenu_togglesAndFreezesMagnify()
{
    my_dock::core::DockItem folder;
    folder.id = QStringLiteral("menu");
    folder.name = QStringLiteral("列表菜单");
    folder.itemClass = my_dock::core::ItemClass::Folder;
    my_dock::core::DockChildItem child;
    child.id = QStringLiteral("menu-child");
    child.name = QStringLiteral("子项");
    child.target = QStringLiteral("C:/__my_dock_missing__/child.exe");
    folder.children.append(child);

    my_dock::core::DockItem app;
    app.id = QStringLiteral("plain-app");
    app.name = QStringLiteral("缺失应用");
    app.itemClass = my_dock::core::ItemClass::App;
    // 不存在的目标：万一被误启动也只是 openUrl 失败，不会在测试机上拉起程序
    app.target = QStringLiteral("C:/__my_dock_missing__/app.exe");

    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setItems(window, {folder, app});
    applyDropBaseline(window);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window))
    {
        QSKIP("window could not be exposed on this session");
    }

    const auto clickIcon = [&window](qsizetype index)
    {
        const QPointF center = DockWindowTestApi::iconRect(window, index).center();
        const QPointF global = window.mapToGlobal(center.toPoint());
        QMouseEvent press(QEvent::MouseButtonPress, center, global, Qt::LeftButton, Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(&window, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, center, global, Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&window, &release);
    };

    // 先把悬停放大拉起来，证明「展开后被归零」不是本来就没放大
    sendMouseMove(window, DockWindowTestApi::iconRect(window, 0).center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.5, 2000);

    clickIcon(0);
    QVERIFY2(findFolderMenu() != nullptr, "点击带子项的 Folder 必须展开列表菜单");
    // 展开瞬间放大归零：图标回到静止尺寸，位置固定
    QCOMPARE(DockWindowTestApi::animator(window).amount(), 0.0);
    const QRect frozenFolderRect = DockWindowTestApi::iconRect(window, 0);
    const QRect frozenAppRect = DockWindowTestApi::iconRect(window, 1);

    // 指针移到另一个图标上（选择状态下允许点它）：不放大、位置也不动
    sendMouseMove(window, frozenAppRect.center());
    QTest::qWait(200);
    QVERIFY2(DockWindowTestApi::animator(window).amount() < 0.05,
             "列表菜单展开期间不得放大其他图标");
    QCOMPARE(DockWindowTestApi::iconRect(window, 0), frozenFolderRect);
    QCOMPARE(DockWindowTestApi::iconRect(window, 1), frozenAppRect);

    // 再点一次同一个图标：退出选择状态并收起菜单
    clickIcon(0);
    QVERIFY2(findFolderMenu() == nullptr, "再点一次列表菜单图标必须收起");

    // 退出后放大恢复：移到别的图标上重新放大
    sendMouseMove(window, DockWindowTestApi::iconRect(window, 1).center());
    QTRY_VERIFY_WITH_TIMEOUT(DockWindowTestApi::animator(window).amount() > 0.5, 2000);

    // 再打开一次，然后直接隐藏 dock：菜单必须跟着收起（不留在屏幕上）
    clickIcon(0);
    QVERIFY2(findFolderMenu() != nullptr, "再次点击仍应展开列表菜单");
    DockWindowTestApi::hideDock(window);
    QVERIFY2(findFolderMenu() == nullptr, "隐藏 dock 必须顺带收起列表菜单");
    QVERIFY(DockWindowTestApi::dockHidden(window));
}

namespace
{
/**
 * @brief 用例用的内存假桌面：可见性与标记都只存在内存里，并记录切换次数。
 */
struct FakeDesktopIcons
{
    bool visible{true};               ///< 当前桌面图标是否可见
    bool marker{false};               ///< 「由 dock 隐藏」标记是否存在
    bool failVisibilityQuery{false};  ///< 查询可见性时模拟 COM 不可用
    bool failSetVisible{false};       ///< 切换可见性时模拟失败
    bool failMarkerWrite{false};      ///< 读写标记时模拟注册表失败
    qint32 setVisibleCalls{0};        ///< setVisible 被调用的次数

    /**
     * @brief 生成指向本对象的操作集。
     * @return 操作集；本对象必须比使用它的窗口活得久。
     */
    my_dock::win::DesktopIconsOps ops()
    {
        my_dock::win::DesktopIconsOps result;
        result.isVisible = [this](QString* error) -> std::optional<bool>
        {
            if (failVisibilityQuery)
            {
                if (error != nullptr)
                {
                    *error = QStringLiteral("模拟查询失败");
                }
                return std::nullopt;
            }
            return visible;
        };
        result.setVisible = [this](bool target, QString* error)
        {
            ++setVisibleCalls;
            if (failSetVisible)
            {
                if (error != nullptr)
                {
                    *error = QStringLiteral("模拟切换失败");
                }
                return false;
            }
            visible = target;
            return true;
        };
        result.queryMarker = [this](QString*) -> std::optional<bool>
        {
            return marker;
        };
        result.writeMarker = [this](bool set, QString* error)
        {
            if (failMarkerWrite)
            {
                if (error != nullptr)
                {
                    *error = QStringLiteral("模拟写标记失败");
                }
                return false;
            }
            marker = set;
            return true;
        };
        return result;
    }
};
}  // namespace

void DockWindowTest::toggleDesktopIcons_tracksMarkerWithFakeOps()
{
    FakeDesktopIcons desktop;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    DockWindowTestApi::toggleDesktopIcons(window);
    QVERIFY(!desktop.visible);
    QVERIFY2(desktop.marker, "hiding through Alt+I must set the hidden-by-dock marker");

    DockWindowTestApi::toggleDesktopIcons(window);
    QVERIFY(desktop.visible);
    QVERIFY2(!desktop.marker, "showing through Alt+I must clear the marker");
    QCOMPARE(desktop.setVisibleCalls, 2);
}

void DockWindowTest::restoreHiddenDesktopIcons_isIdempotent()
{
    FakeDesktopIcons desktop;
    desktop.visible = false;
    desktop.marker = true;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    QVERIFY(window.restoreHiddenDesktopIcons(u"close"));
    QVERIFY(window.restoreHiddenDesktopIcons(u"aboutToQuit"));
    QVERIFY(window.restoreHiddenDesktopIcons(u"endSession"));
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
    QCOMPARE(desktop.setVisibleCalls, 1);

    // 没有标记：用户自己藏的图标不动
    desktop.visible = false;
    QVERIFY(window.restoreHiddenDesktopIcons(u"startup"));
    QVERIFY(!desktop.visible);
    QCOMPARE(desktop.setVisibleCalls, 1);
}

void DockWindowTest::toggleDesktopIcons_updatesPreference()
{
    FakeDesktopIcons desktop;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.desktopIconsHidden = false;
    DockWindowTestApi::setSettings(window, settings);

    DockWindowTestApi::toggleDesktopIcons(window);
    QVERIFY(!desktop.visible);
    QVERIFY2(DockWindowTestApi::settings(window).desktopIconsHidden,
             "Alt+I hiding must persist the hidden preference for the next start");

    DockWindowTestApi::toggleDesktopIcons(window);
    QVERIFY(desktop.visible);
    QVERIFY2(!DockWindowTestApi::settings(window).desktopIconsHidden,
             "Alt+I showing must clear the hidden preference");
}

void DockWindowTest::applyDesktopIconsPreference_hidesWhenSaved()
{
    FakeDesktopIcons desktop;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.desktopIconsHidden = true;
    DockWindowTestApi::setSettings(window, settings);

    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QVERIFY(!desktop.visible);
    QVERIFY2(desktop.marker, "startup hiding must set the hidden-by-dock marker");
    QCOMPARE(desktop.setVisibleCalls, 1);

    // 图标本来就是隐藏的：不再切换、也不写标记（dock 没有改变桌面）
    desktop.visible = false;
    desktop.marker = false;
    desktop.setVisibleCalls = 0;
    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QCOMPARE(desktop.setVisibleCalls, 0);
    QVERIFY(!desktop.marker);

    // 偏好为显示时启动不能动桌面
    settings.desktopIconsHidden = false;
    DockWindowTestApi::setSettings(window, settings);
    desktop.visible = true;
    desktop.marker = false;
    desktop.setVisibleCalls = 0;
    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QCOMPARE(desktop.setVisibleCalls, 0);
    QVERIFY(desktop.visible);
}

void DockWindowTest::applyDesktopIconsPreference_restoreKeepsPreference()
{
    FakeDesktopIcons desktop;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.desktopIconsHidden = true;
    DockWindowTestApi::setSettings(window, settings);

    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QVERIFY(!desktop.visible);
    QVERIFY(desktop.marker);

    // 退出恢复图标，但不能清偏好：否则下次启动（含开机自启）就不会再隐藏
    QVERIFY(window.restoreHiddenDesktopIcons(u"close"));
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
    QVERIFY2(DockWindowTestApi::settings(window).desktopIconsHidden,
             "restoring icons on close must keep the hidden preference");

    // 下一次启动还会按偏好隐藏
    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QVERIFY(!desktop.visible);
    QVERIFY(desktop.marker);
}

void DockWindowTest::applyDesktopIconsPreference_reportsFailures()
{
    FakeDesktopIcons desktop;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.desktopIconsHidden = true;
    DockWindowTestApi::setSettings(window, settings);

    // 桌面视图查询失败（资源管理器未就绪）：返回 false，不切换桌面
    desktop.failVisibilityQuery = true;
    QVERIFY(!DockWindowTestApi::applyDesktopIconsPreference(window));
    QCOMPARE(desktop.setVisibleCalls, 0);
    QVERIFY(desktop.visible);

    // 切换失败：同样返回 false
    desktop.failVisibilityQuery = false;
    desktop.failSetVisible = true;
    QVERIFY(!DockWindowTestApi::applyDesktopIconsPreference(window));
    QVERIFY(desktop.visible);

    // 桌面已隐藏但标记没写成功：状态已应用，返回 true，原因只写日志
    desktop.failSetVisible = false;
    desktop.failMarkerWrite = true;
    QVERIFY(DockWindowTestApi::applyDesktopIconsPreference(window));
    QVERIFY(!desktop.visible);
    QVERIFY(!desktop.marker);
}

void DockWindowTest::restoreHiddenDesktopIcons_manualShowClearsPreference()
{
    FakeDesktopIcons desktop;
    // 标记还在、图标已经可见 = 用户自己从资源管理器手动显示过
    desktop.visible = true;
    desktop.marker = true;
    my_dock::ui::DockWindow window;
    DockWindowTestApi::setHostAutoStart(window, false);
    DockWindowTestApi::setDesktopIconsOps(window, desktop.ops());

    my_dock::core::DockSettings settings = DockWindowTestApi::settings(window);
    settings.desktopIconsHidden = true;
    DockWindowTestApi::setSettings(window, settings);

    QVERIFY(window.restoreHiddenDesktopIcons(u"close"));
    QVERIFY(desktop.visible);
    QVERIFY(!desktop.marker);
    QVERIFY2(!DockWindowTestApi::settings(window).desktopIconsHidden,
             "manual showing must cancel the startup-hide preference");
}

QTEST_MAIN(DockWindowTest)
#include "tst_dockwindow.moc"
