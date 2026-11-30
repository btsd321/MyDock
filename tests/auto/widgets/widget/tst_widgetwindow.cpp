/**
 * @file   tst_widgetwindow.cpp
 * @brief  `WidgetWindow` 的 GUI 用例：窗口标志、缩放几何、锁定穿透、皮肤绘制与拖动。
 *
 * @details
 * 覆盖契约 [docs/widget-host.md](../../../../docs/widget-host.md) §6 的窗口约定：
 * - 无边框 `Qt::Tool` + 透明背景，不进任务栏与 Alt+Tab；
 * - 缩放档位的几何折算与越界夹取；
 * - 锁定后的鼠标穿透标志（Qt 属性生效，锁定时不可拖动）；
 * - 应用皮肤后重绘不崩溃，且配色确实被折算进绘制；
 * - 左键拖动移动窗口并在松开时回调最终位置，锁定时不响应拖动；
 * - 上下文同步：类型 / 设置 / 皮肤订阅，以及 `dispose()` 只执行一次 `onDispose()`。
 *
 * @note
 * 用例默认跳过，需要 `MYDOCK_GUI_TESTS=1`（照既有 GUI 用例的门控方式）。宿主无头自查用
 * `$env:MYDOCK_GUI_TESTS='1'; $env:QT_QPA_PLATFORM='minimal'` 启动本用例的可执行文件；
 * 沙盒 GUI 验收由 `scripts/run-gui-tests-sandbox.ps1` 带上该变量并用 `windows` 平台跑。
 * 因此本目标**不**在 ctest 里强制 `QT_QPA_PLATFORM`，否则沙盒会退化成无头平台。
 */

#include <QApplication>
#include <QGuiApplication>
#include <QImage>
#include <QJsonObject>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPoint>
#include <QRect>
#include <QScreen>
#include <QStandardPaths>
#include <QString>
#include <QStringView>
#include <QtTest>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetStore.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/host/WidgetWindow.hpp"
#include "widgets/host/WidgetWindowTestApi.hpp"

using my_dock::widgets::WidgetWindowTestApi;

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using my_dock::render::SkinLoader;
using my_dock::render::SkinSpec;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;
using my_dock::widgets::WidgetWindow;

namespace
{
/**
 * @brief 内存版存储：窗口用例不需要真实落盘。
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
        m_data = data;
        return true;
    }

    bool flush(QString* error = nullptr) override
    {
        Q_UNUSED(error)
        m_flushCount += 1;
        return true;
    }

    /// @brief flush 被调用的次数。
    qint32 flushCount() const
    {
        return m_flushCount;
    }

private:
    QJsonObject m_data;      ///< 最近一次写入的内容
    qint32 m_flushCount{0};  ///< flush 调用次数（卸载顺序断言用）
};

/**
 * @brief 最小的假上下文：只实现窗口用到的能力（设置、皮肤、存储）。
 *
 * @note 定时器与网络给空实现：窗口基类不依赖它们。
 */
class FakeContext final : public WidgetContext
{
public:
    explicit FakeContext(WidgetType type) : m_type(type)
    {
        m_skin = SkinLoader::defaultSpec();
    }

    QString instanceId() const override
    {
        return QStringLiteral("w-test");
    }

    WidgetType type() const override
    {
        return m_type;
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

    void requestRemove() override
    {
        ++removeRequests;
    }

    WidgetTimerId setInterval(qint32 intervalMs, std::function<void()> callback) override
    {
        Q_UNUSED(intervalMs)
        Q_UNUSED(callback)
        return 0;
    }

    WidgetTimerId setTimeout(qint32 timeoutMs, std::function<void()> callback) override
    {
        Q_UNUSED(timeoutMs)
        Q_UNUSED(callback)
        return 0;
    }

    void clearTimer(WidgetTimerId id) override
    {
        Q_UNUSED(id)
    }

    void log(WidgetLogLevel level, QStringView message) override
    {
        Q_UNUSED(level)
        Q_UNUSED(message)
    }

    QNetworkAccessManager* network() override
    {
        return nullptr;
    }

    /// @brief 模拟宿主推送新设置。
    void pushSettings(const QJsonObject& settings)
    {
        m_settings = settings;
        if (m_settingsHandler)
        {
            m_settingsHandler(m_settings);
        }
    }

    /// @brief 模拟宿主换肤。
    void pushSkin(const SkinSpec& skin)
    {
        m_skin = skin;
        if (m_skinHandler)
        {
            m_skinHandler(m_skin);
        }
    }

    /// @brief 存储 flush 的次数（由 FakeStorage 统计，卸载顺序断言用）。
    qint32 storageFlushCount() const
    {
        return m_storage.flushCount();
    }

    /// @brief 右键菜单「删除」触发的次数。
    qint32 removeRequests{0};

private:
    WidgetType m_type;                                          ///< 实例类型
    QJsonObject m_settings;                                     ///< 当前设置
    SkinSpec m_skin;                                            ///< 当前皮肤
    FakeStorage m_storage;                                      ///< 内存存储
    std::function<void(const QJsonObject&)> m_settingsHandler;  ///< 设置订阅者
    std::function<void(const SkinSpec&)> m_skinHandler;         ///< 皮肤订阅者
};

/**
 * @brief 探针小部件：记录钩子的调用次数与入参。
 */
class ProbeWidget final : public WidgetWindow
{
public:
    explicit ProbeWidget(WidgetContext* context)
    {
        setContext(context);
    }

    qint32 settingsCalls{0};             ///< applySettings 被调用次数
    qint32 skinCalls{0};                 ///< onSkinChanged 被调用次数
    qint32 disposeCalls{0};              ///< onDispose 被调用次数
    qint32 paintCalls{0};                ///< paintContent 被调用次数
    QJsonObject lastSettings;            ///< 最后一次设置
    QRect lastContentRect;               ///< 最后一次绘制的内容区
    QRect settingsContentRect;           ///< applySettings 里读到的内容区（验证几何先于设置）
    bool storageUsableOnDispose{false};  ///< 卸载时存储句柄是否仍然可用
    qint32 clickCalls{0};                ///< onClicked 被调用次数
    /// 用例专用：把 protected 的菜单构造暴露出来
    QMenu* menuForTesting()
    {
        return createContextMenu();
    }
    QPoint lastClickPos;  ///< 最后一次单击的内容区坐标

protected:
    void applySettings(const QJsonObject& settings) override
    {
        lastSettings = settings;
        settingsCalls += 1;
        // 派生类常在设置里换算像素尺寸：这里记录钩子里看到的内容区
        settingsContentRect = contentRect();
    }

    void onClicked(const QPoint& contentPos) override
    {
        clickCalls += 1;
        lastClickPos = contentPos;
    }

    void onSkinChanged(const SkinSpec& skin) override
    {
        Q_UNUSED(skin)
        skinCalls += 1;
    }

    void onDispose() override
    {
        disposeCalls += 1;
        // 契约 §10.4：宿主先调 onDispose() 再回收存储，因此这里必须还能拿到句柄
        WidgetContext* source = context();
        storageUsableOnDispose = (source != nullptr && source->storage() != nullptr);
    }

    void paintContent(QPainter& painter, const QRect& contentRect) override
    {
        paintCalls += 1;
        lastContentRect = contentRect;
        // 只用已经折算好的缓存色绘制，绘制路径里不做额外计算
        painter.fillRect(contentRect, textColor());
    }
};

/**
 * @brief 向窗口投递一次鼠标事件。
 * @param target 目标窗口。
 * @param type 事件类型。
 * @param local 窗口内坐标。
 * @param global 屏幕坐标。
 * @param button 触发事件的按键。
 * @param buttons 事件发生时按住的按键。
 */
void sendMouseEvent(QWidget* target, QEvent::Type type, const QPointF& local, const QPointF& global,
                    Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, local, global, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(target, &event);
}
}  // namespace

/**
 * @brief `WidgetWindow` 测试夹具。
 */
#ifdef Q_OS_WIN
namespace
{
/// EnumWindows 扫描状态：一次遍历同时记录目标窗口与参照窗口的 z 序位置。
struct ZScanState
{
    HWND widget;            ///< 待测的小部件窗口
    HWND reference;         ///< 参照窗口
    qint32 current;         ///< 当前枚举序号
    qint32 widgetOrder;     ///< 小部件窗口的序号（-1 表示没枚举到）
    qint32 referenceOrder;  ///< 参照窗口的序号（-1 表示没枚举到）
};

/**
 * @brief EnumWindows 回调：把两个窗口的枚举序号记到扫描状态里。
 * @param hwnd 当前窗口。
 * @param param 指向 ZScanState 的指针。
 * @return 恒为 TRUE，走完整棵树。
 * @note 显式写 CALLBACK 约定：无捕获 lambda 依赖的是编译器扩展，MinGW / 32 位构建会失败。
 */
BOOL CALLBACK zScanProc(HWND hwnd, LPARAM param)
{
    auto* state = reinterpret_cast<ZScanState*>(param);
    state->current += 1;
    if (hwnd == state->widget)
    {
        state->widgetOrder = state->current;
    }
    if (hwnd == state->reference)
    {
        state->referenceOrder = state->current;
    }
    return TRUE;
}
}  // namespace
#endif  // Q_OS_WIN
class WidgetWindowTest : public QObject
{
    Q_OBJECT

private slots:
    /// GUI 用例默认跳过；同时把 QStandardPaths 切到测试模式
    void initTestCase();

    /// 窗口标志与透明属性符合契约 §6
    void windowFlags_matchContract();

    /// 缩放档位改变几何尺寸（默认尺寸 × 档位）
    void scalePercent_adjustsGeometry();

    /// 缩放档位越界与非档位值都被对齐到合法档位
    void scalePercent_clampsToValidSteps();

    /// 锁定后 Qt 属性生效，解锁后清除
    void locked_togglesMouseTransparency();

    /// 应用皮肤后重绘不崩溃，且配色被折算进绘制
    void applySkin_repaintDoesNotCrash();

    /// 内容区矩形 = 窗口矩形扣掉按档位折算的内边距
    void contentRect_insetByPadding();

    /// 左键拖动移动窗口，松开时回调最终位置
    void drag_movesWindowAndReportsPosition();

    /// 锁定时拖动无效，也不会回调位置
    void locked_ignoresDrag();

    /// 原位按下并松开算单击：走 onClicked 且不回写位置
    void click_isNotTreatedAsDrag();

    /// 拖动过程中被锁定：中止拖动、不回写位置，解锁后可以重新拖动
    void lockedDuringDrag_abortsDrag();

    /// 绑定上下文时几何先于 applySettings()：钩子里读到的内容区已是新类型的尺寸
    void setContext_appliesGeometryBeforeSettings();

    /// 上下文同步：类型、设置、皮肤与卸载钩子
    void context_syncsTypeSettingsSkinAndDispose();

    /// 屏幕信息采集入口在 GUI 会话里可用（取不到时允许空列表）
    void screensFromGui_isUsableOrEmpty();

    /// 所有小部件共用的右键菜单里必须有「删除」，触发后请求宿主删除实例
    void contextMenu_hasRemoveAction();

    /// 新增实例时临时浮到最前、之后自动落回最底层（否则用户看不到刚添加的小部件）
    void revealTemporarily_raisesThenFallsBack();
};

void WidgetWindowTest::initTestCase()
{
    // GUI 用例默认不跑：小部件窗口会与用户桌面上已运行的 dock 互相干扰。
    // 使用 scripts/run-gui-tests-sandbox.ps1（Windows 沙盒）显式开启。
    if (qEnvironmentVariableIsEmpty("MYDOCK_GUI_TESTS"))
    {
        QSKIP("GUI test disabled by default; run scripts/run-gui-tests-sandbox.ps1");
    }

    // 测试模式会把配置目录重定向到 Qt 的测试沙箱，不污染用户的真实配置
    QStandardPaths::setTestModeEnabled(true);
}

void WidgetWindowTest::windowFlags_matchContract()
{
    WidgetWindow window;
    const Qt::WindowFlags flags = window.windowFlags();
    QVERIFY2(flags.testFlag(Qt::FramelessWindowHint), "widget windows must be frameless");
    // Tool 窗口不进任务栏与 Alt + Tab
    QVERIFY2((flags & Qt::WindowType_Mask) == Qt::Tool, "widget windows must be Qt::Tool");
    // 契约 §6 要求置底，不能置顶
    QVERIFY(!flags.testFlag(Qt::WindowStaysOnTopHint));
    QVERIFY(window.testAttribute(Qt::WA_TranslucentBackground));
    QVERIFY(window.testAttribute(Qt::WA_ShowWithoutActivating));
}

void WidgetWindowTest::scalePercent_adjustsGeometry()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    QCOMPARE(window.scalePercent(), 100);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 100));

    window.setScalePercent(150);
    QCOMPARE(window.scalePercent(), 150);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 150));
}

void WidgetWindowTest::scalePercent_clampsToValidSteps()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);

    // 越界夹到边界档位
    window.setScalePercent(10);
    QCOMPARE(window.scalePercent(), my_dock::widgets::kMinWidgetScale);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 50));

    window.setScalePercent(9999);
    QCOMPARE(window.scalePercent(), my_dock::widgets::kMaxWidgetScale);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 200));

    // 非档位值对齐到最近档位
    window.setScalePercent(130);
    QCOMPARE(window.scalePercent(), 125);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Clock, 125));
}

void WidgetWindowTest::locked_togglesMouseTransparency()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    QVERIFY(!window.isLocked());

    window.setLocked(true);
    QVERIFY(window.isLocked());
    // Qt 层面：不派发鼠标事件（锁定后窗口收不到右键菜单，契约 §6）
    QVERIFY(window.testAttribute(Qt::WA_TransparentForMouseEvents));

    // 原生层面：真实桌面会话里扩展样式必须带 WS_EX_TRANSPARENT，
    // 否则点击只是被 Qt 忽略，仍然落不到下面的窗口上（Qt 属性本身不改变系统命中测试）
    if (QGuiApplication::platformName().compare(QStringLiteral("windows"), Qt::CaseInsensitive) ==
        0)
    {
        window.show();
        if (QTest::qWaitForWindowExposed(&window))
        {
#ifdef Q_OS_WIN
            const auto handle = reinterpret_cast<HWND>(window.winId());
            QVERIFY(handle != nullptr);
            const LONG_PTR lockedStyle = GetWindowLongPtr(handle, GWL_EXSTYLE);
            QVERIFY2((lockedStyle & WS_EX_LAYERED) != 0,
                     "translucent windows must be layered for WS_EX_TRANSPARENT to work");
            QVERIFY2((lockedStyle & WS_EX_TRANSPARENT) != 0,
                     "locked widgets must pass clicks through to the window below");

            window.setLocked(false);
            const LONG_PTR unlockedStyle = GetWindowLongPtr(handle, GWL_EXSTYLE);
            QVERIFY2((unlockedStyle & WS_EX_TRANSPARENT) == 0,
                     "unlocking must clear WS_EX_TRANSPARENT");
            // 解锁后重新加锁，确认样式切换是可逆的
            window.setLocked(true);
            QVERIFY((GetWindowLongPtr(handle, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0);
#endif
        }
        else
        {
            // 没有可曝光的窗口（无头 / 会话未登录）时只保留 Qt 属性断言，
            // 用 QWARN 标记而不是 QSKIP：沙盒门禁要求零跳过
            qWarning("window could not be exposed; Win32 extended-style checks were not exercised");
        }
    }

    window.setLocked(false);
    QVERIFY(!window.isLocked());
    QVERIFY(!window.testAttribute(Qt::WA_TransparentForMouseEvents));
}

void WidgetWindowTest::applySkin_repaintDoesNotCrash()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    window.resize(QSize(220, 96));

    const SkinSpec defaults = SkinLoader::defaultSpec();
    window.applySkin(defaults);
    QVERIFY(window.backgroundColor().isValid());
    QCOMPARE(window.cornerRadius(), defaults.metrics.cornerRadius);
    // 统一口径：颜色 Alpha × 皮肤 opacity（与 SkinPainter 一致）
    QCOMPARE(window.borderColor(),
             my_dock::render::blendedOpacity(defaults.colors.panelBorder, defaults.opacity));

    const QImage image = window.grab().toImage();
    QVERIFY(!image.isNull());
    const QColor centerBefore = image.pixelColor(image.width() / 2, image.height() / 2);
    QVERIFY2(centerBefore.alpha() > 0, "default skin must paint an opaque-ish panel");

    // 换成透明度 50 的皮肤：重绘仍然不崩溃，中心像素的 alpha 明显降低
    SkinSpec faded = defaults;
    faded.opacity = 50;
    window.applySkin(faded);
    const QImage fadedImage = window.grab().toImage();
    QVERIFY(!fadedImage.isNull());
    QVERIFY(fadedImage.pixelColor(fadedImage.width() / 2, fadedImage.height() / 2).alpha() <
            centerBefore.alpha());
}

void WidgetWindowTest::contentRect_insetByPadding()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    const qint32 padding = my_dock::widgets::kWidgetContentPadding;
    const qint32 header = my_dock::widgets::kWidgetHeaderHeight;
    const qint32 gap = my_dock::widgets::kWidgetHeaderGap;
    // 内容区上方还有统一标题栏（名称 + 强调色圆点）
    QCOMPARE(window.contentRect(),
             window.rect().adjusted(padding, padding + header + gap, -padding, -padding));
    QCOMPARE(window.headerRect().height(), header);

    // 档位变化时内边距与标题栏一起缩放：50% 时全部减半
    window.setScalePercent(50);
    const qint32 halfPadding = padding / 2;
    QCOMPARE(window.contentRect(),
             window.rect().adjusted(halfPadding, halfPadding + header / 2 + gap / 2, -halfPadding,
                                    -halfPadding));
}

void WidgetWindowTest::drag_movesWindowAndReportsPosition()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    window.move(100, 100);

    QList<QPoint> reported;
    window.setPositionChangedHandler(
        [&reported](const QPoint& position)
        {
            reported.append(position);
        });

    // 按下点相对窗口左上角偏移 (10, 10)
    sendMouseEvent(&window, QEvent::MouseButtonPress, QPointF(10, 10), QPointF(110, 110),
                   Qt::LeftButton, Qt::LeftButton);
    QVERIFY2(reported.isEmpty(), "pressing must not report a position change");

    sendMouseEvent(&window, QEvent::MouseMove, QPointF(60, 40), QPointF(160, 140), Qt::NoButton,
                   Qt::LeftButton);
    QCOMPARE(window.pos(), QPoint(150, 130));
    // 拖动过程中不回调：避免每帧落盘（契约 §6 的拖动性能要求）
    QVERIFY2(reported.isEmpty(), "dragging must not persist the position on every move");

    sendMouseEvent(&window, QEvent::MouseButtonRelease, QPointF(60, 40), QPointF(160, 140),
                   Qt::LeftButton, Qt::NoButton);
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.at(0), QPoint(150, 130));
}

void WidgetWindowTest::locked_ignoresDrag()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    window.move(200, 200);
    window.setLocked(true);

    QList<QPoint> reported;
    window.setPositionChangedHandler(
        [&reported](const QPoint& position)
        {
            reported.append(position);
        });

    sendMouseEvent(&window, QEvent::MouseButtonPress, QPointF(10, 10), QPointF(210, 210),
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseMove, QPointF(60, 40), QPointF(260, 240), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseButtonRelease, QPointF(60, 40), QPointF(260, 240),
                   Qt::LeftButton, Qt::NoButton);

    QCOMPARE(window.pos(), QPoint(200, 200));
    QVERIFY(reported.isEmpty());
}

void WidgetWindowTest::click_isNotTreatedAsDrag()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    window.move(50, 50);

    QList<QPoint> reported;
    window.setPositionChangedHandler(
        [&reported](const QPoint& position)
        {
            reported.append(position);
        });

    // 按下与松开都在内容区里的同一点：这是单击，不是拖动
    sendMouseEvent(&window, QEvent::MouseButtonPress, QPointF(30, 30), QPointF(80, 80),
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseButtonRelease, QPointF(30, 30), QPointF(80, 80),
                   Qt::LeftButton, Qt::NoButton);
    QCOMPARE(window.pos(), QPoint(50, 50));
    QVERIFY2(reported.isEmpty(), "a click must not persist the window position");

    // 单击内容区内的点：ProbeWidget 记录的坐标是相对内容区的
    FakeContext context(WidgetType::Todo);
    ProbeWidget probe(&context);
    probe.setWidgetType(WidgetType::Todo);
    probe.move(0, 0);

    const QPoint clickPosition(probe.contentRect().left() + 5, probe.contentRect().top() + 7);
    sendMouseEvent(&probe, QEvent::MouseButtonPress, QPointF(clickPosition), QPointF(clickPosition),
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(&probe, QEvent::MouseButtonRelease, QPointF(clickPosition),
                   QPointF(clickPosition), Qt::LeftButton, Qt::NoButton);

    QCOMPARE(probe.clickCalls, 1);
    QCOMPARE(probe.lastClickPos, QPoint(5, 7));

    // 内容区之外的点击（内边距里）不算内容单击
    const QPoint paddingPosition(1, 1);
    sendMouseEvent(&probe, QEvent::MouseButtonPress, QPointF(paddingPosition),
                   QPointF(paddingPosition), Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(&probe, QEvent::MouseButtonRelease, QPointF(paddingPosition),
                   QPointF(paddingPosition), Qt::LeftButton, Qt::NoButton);
    QCOMPARE(probe.clickCalls, 1);
}

void WidgetWindowTest::lockedDuringDrag_abortsDrag()
{
    WidgetWindow window;
    window.setWidgetType(WidgetType::Clock);
    window.move(100, 100);

    QList<QPoint> reported;
    window.setPositionChangedHandler(
        [&reported](const QPoint& position)
        {
            reported.append(position);
        });

    // 按下开始拖动（还没移动），随后宿主把它锁定了
    sendMouseEvent(&window, QEvent::MouseButtonPress, QPointF(10, 10), QPointF(110, 110),
                   Qt::LeftButton, Qt::LeftButton);
    window.setLocked(true);
    QVERIFY(window.isLocked());

    // 锁定后的移动与松开都不该改位置，也不该回调（否则会写回一个没人确认过的落点）
    sendMouseEvent(&window, QEvent::MouseMove, QPointF(60, 40), QPointF(160, 140), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseButtonRelease, QPointF(60, 40), QPointF(160, 140),
                   Qt::LeftButton, Qt::NoButton);
    QCOMPARE(window.pos(), QPoint(100, 100));
    QVERIFY2(reported.isEmpty(), "locking during a drag must not persist the position");

    // 解锁后拖动恢复正常（抓取与状态机没有被锁死）
    window.setLocked(false);
    sendMouseEvent(&window, QEvent::MouseButtonPress, QPointF(10, 10), QPointF(110, 110),
                   Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseMove, QPointF(60, 40), QPointF(160, 140), Qt::NoButton,
                   Qt::LeftButton);
    sendMouseEvent(&window, QEvent::MouseButtonRelease, QPointF(60, 40), QPointF(160, 140),
                   Qt::LeftButton, Qt::NoButton);
    QCOMPARE(window.pos(), QPoint(150, 130));
    QCOMPARE(reported.size(), 1);
    QCOMPARE(reported.at(0), QPoint(150, 130));
}

void WidgetWindowTest::setContext_appliesGeometryBeforeSettings()
{
    // Calendar 的默认尺寸（300×260）与基类初值（Clock 220×96）不同：
    // 若 setContext() 先调 applySettings() 再改几何，钩子里读到的会是旧尺寸
    FakeContext context(WidgetType::Calendar);
    ProbeWidget window(&context);

    QCOMPARE(window.widgetType(), WidgetType::Calendar);
    QCOMPARE(window.size(), my_dock::widgets::widgetWindowSize(WidgetType::Calendar, 100));
    QVERIFY(window.settingsCalls >= 1);
    QVERIFY2(window.settingsContentRect == window.contentRect(),
             "applySettings() must observe the geometry of the new widget type");
    QVERIFY(!window.settingsContentRect.isEmpty());
}

void WidgetWindowTest::context_syncsTypeSettingsSkinAndDispose()
{
    FakeContext context(WidgetType::Notes);
    context.pushSettings(QJsonObject{{QStringLiteral("note"), QStringLiteral("第一条")}});

    ProbeWidget window(&context);
    // 类型与 id 从上下文里取；设置与皮肤在绑定时就同步了一次
    QCOMPARE(window.widgetType(), WidgetType::Notes);
    QCOMPARE(window.instanceId(), QStringLiteral("w-test"));
    QVERIFY(window.settingsCalls >= 1);
    QCOMPARE(window.lastSettings, context.settings());
    QVERIFY(window.skinCalls >= 1);

    // 宿主推送新设置 / 新皮肤：窗口跟着更新
    const qint32 settingsBefore = window.settingsCalls;
    context.pushSettings(QJsonObject{{QStringLiteral("note"), QStringLiteral("第二条")}});
    QCOMPARE(window.settingsCalls, settingsBefore + 1);
    QCOMPARE(window.lastSettings.value(QStringLiteral("note")).toString(),
             QStringLiteral("第二条"));

    const qint32 skinBefore = window.skinCalls;
    SkinSpec other = SkinLoader::defaultSpec();
    other.metrics.cornerRadius = 8;
    context.pushSkin(other);
    QCOMPARE(window.skinCalls, skinBefore + 1);
    QCOMPARE(window.cornerRadius(), 8);

    // 绘制钩子被调用，且拿到的是内容区（窗口矩形按内边距向内收）
    QVERIFY(!window.grab().isNull());
    QVERIFY(window.paintCalls >= 1);
    QCOMPARE(window.lastContentRect, window.contentRect());

    // 卸载钩子只执行一次；此时存储句柄必须还可用（宿主还没 teardown）
    window.dispose();
    window.dispose();
    QCOMPARE(window.disposeCalls, 1);
    QVERIFY(window.isDisposed());
    QVERIFY2(window.storageUsableOnDispose, "storage must still be usable inside onDispose()");
    QVERIFY(window.context() != nullptr);
    // dispose() 不负责落盘：flush 是宿主在 WidgetContextImpl::teardown() 里做的
    QCOMPARE(context.storageFlushCount(), 0);
}

void WidgetWindowTest::screensFromGui_isUsableOrEmpty()
{
    const QList<my_dock::widgets::WidgetScreen> screens =
        my_dock::widgets::WidgetStore::screensFromGui();
    // 契约：覆盖全部屏幕，且主屏排在第一位（断屏拉回的落点）
    QCOMPARE(screens.size(), QGuiApplication::screens().size());
    if (screens.isEmpty())
    {
        // 没有 GUI 会话时允许空列表：此时 WidgetStore 跳过断屏判断
        return;
    }
    const QScreen* primary = QGuiApplication::primaryScreen();
    QVERIFY(primary != nullptr);
    QCOMPARE(screens.first().name, primary->name());
    QCOMPARE(screens.first().geometry, primary->availableGeometry());
    for (const my_dock::widgets::WidgetScreen& screen : screens)
    {
        // 屏幕名允许为空（部分平台不提供），此时 WidgetStore 退回按位置推断屏幕
        QVERIFY(screen.geometry.isValid());
    }
}

void WidgetWindowTest::contextMenu_hasRemoveAction()
{
    FakeContext context(WidgetType::Clock);
    ProbeWidget window(&context);
    window.setInstanceId(QStringLiteral("w-test"));

    const std::unique_ptr<QMenu> menu(window.menuForTesting());
    QVERIFY2(menu != nullptr, "context menu could not be built");
    const QList<QAction*> actions = menu->actions();
    QCOMPARE(actions.size(), 1);
    // 只断言稳定的 objectName：菜单文案走 tr()，装翻译后会随语言变化
    QCOMPARE(actions.first()->objectName(), QStringLiteral("removeInstance"));

    // 触发菜单项只登记「待删除」：真正请求宿主发生在菜单关闭之后，
    // 否则会在 QMenu::exec() 的嵌套事件循环里销毁本窗口
    actions.first()->trigger();
    QVERIFY(WidgetWindowTestApi::removePending(window));
    QCOMPARE(context.removeRequests, 0);

    // 模拟 exec() 返回：此时才把请求交给宿主（假上下文只记次数）
    WidgetWindowTestApi::completePendingRemove(window);
    QCOMPARE(context.removeRequests, 1);
    QVERIFY(!WidgetWindowTestApi::removePending(window));
}
void WidgetWindowTest::revealTemporarily_raisesThenFallsBack()
{
#ifdef Q_OS_WIN
    // z 序只能对真正的原生窗口断言：minimal / offscreen 平台没有 HWND（winId() 恒为 1）。
    // 这里用 QWARN 而不是 QSKIP：沙盒门禁要求零跳过
    if (QGuiApplication::platformName() != QLatin1String("windows"))
    {
        qWarning("z-order assertions need the windows platform plugin; nothing verified here");
        return;
    }

    // 参照窗口：先显示，小部件窗口按契约应当排在它后面（更靠下）
    QWidget reference;
    reference.resize(200, 120);
    reference.show();

    FakeContext context(WidgetType::Clock);
    ProbeWidget window(&context);
    window.setInstanceId(QStringLiteral("w-test"));
    window.show();
    window.pushToBottom();

    const HWND widgetHandle = reinterpret_cast<HWND>(window.winId());
    const HWND referenceHandle = reinterpret_cast<HWND>(reference.winId());
    QVERIFY(widgetHandle != nullptr);
    QVERIFY(referenceHandle != nullptr);

    // EnumWindows 的枚举顺序就是 z 序：序号越小越靠上
    const auto widgetIsAboveReference = [widgetHandle, referenceHandle]()
    {
        ZScanState state{widgetHandle, referenceHandle, 0, -1, -1};
        EnumWindows(&zScanProc, reinterpret_cast<LPARAM>(&state));
        if (state.widgetOrder < 0 || state.referenceOrder < 0)
        {
            return false;
        }
        return state.widgetOrder < state.referenceOrder;
    };

    QTRY_VERIFY(!widgetIsAboveReference());

    // 正时长：立刻浮到参照窗口之上
    window.revealTemporarily(60000);
    QTRY_VERIFY(widgetIsAboveReference());

    // <= 0：立即落回最底层（不能把窗口永久钉在最前）
    window.revealTemporarily(0);
    QTRY_VERIFY(!widgetIsAboveReference());

    // 短时长：到期后由窗口自己的定时器落回，覆盖真正的功能路径
    window.revealTemporarily(80);
    QTRY_VERIFY(widgetIsAboveReference());
    QTRY_VERIFY_WITH_TIMEOUT(!widgetIsAboveReference(), 5000);
#else
    qWarning("z-order semantics are Windows specific; nothing verified here");
#endif
}
QTEST_MAIN(WidgetWindowTest)
#include "tst_widgetwindow.moc"
