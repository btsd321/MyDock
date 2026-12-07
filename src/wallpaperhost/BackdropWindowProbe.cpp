/**
 * @file   BackdropWindowProbe.cpp
 * @brief  独立 GPU 背景窗口的实现：flip-model swapchain + 呈现节奏统计。
 */
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLoggingCategory>
#include <QTextStream>
#include <QThread>
#include <algorithm>
#include <vector>

#include "wallpaperhost/BackdropWindowProbe.hpp"

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
// clang-format on

#include <wrl/client.h>

namespace my_dock::wallpaperhost
{
namespace
{
Q_LOGGING_CATEGORY(lcProbe, "mydock.wallpaper.backdropprobe")

using Microsoft::WRL::ComPtr;

constexpr wchar_t kProbeClass[] = L"my_dock_backdrop_probe";
constexpr wchar_t kProbeTitle[] = L"my_dock backdrop probe";

ComPtr<ID3D11Device> g_device;
ComPtr<ID3D11DeviceContext> g_context;
ComPtr<IDXGISwapChain1> g_swapChain;
ComPtr<IDCompositionDevice> g_dcompDevice;  ///< DComp 设备（仅 composition 模式）
ComPtr<IDCompositionTarget> g_dcompTarget;  ///< 绑定到该窗口的合成目标
ComPtr<IDCompositionVisual> g_dcompVisual;  ///< 挂 swapchain 的 visual
ComPtr<ID3D11Texture2D> g_backBuffer;
HWND g_window{nullptr};
QThread* g_thread{nullptr};
volatile bool g_running{false};
bool g_useComposition{false};  ///< true = CreateSwapChainForComposition + DComp visual

/// @brief 日志文件（TEMP\my_dock-perf\backdrop-probe.log）；首次调用时创建。
QFile* probeLogFile()
{
    static QFile* file = []() -> QFile*
    {
        const QString dir = QDir::tempPath() + QStringLiteral("/my_dock-perf");
        QDir().mkpath(dir);
        auto* opened = new QFile(dir + QStringLiteral("/backdrop-probe.log"));
        if (!opened->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        {
            delete opened;
            return nullptr;
        }
        return opened;
    }();
    return file;
}

/**
 * @brief 写一行日志：同时进 qCInfo 与日志文件。
 */
void probeLog(const QString& line)
{
    qCInfo(lcProbe).noquote() << line;
    if (QFile* file = probeLogFile(); file != nullptr)
    {
        QTextStream stream(file);
        stream << line << '\n';
        file->flush();
    }
}

/**
 * @brief 窗口过程：不激活、鼠标穿透。
 */
LRESULT CALLBACK probeProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

/**
 * @brief 创建背景窗口：无边框、不激活、工具窗口（不进 Alt-Tab）、鼠标穿透、不置顶。
 */
bool createProbeWindow(int width, int height)
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = probeProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kProbeClass;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        probeLog(QStringLiteral("RegisterClassExW failed %1").arg(GetLastError()));
        return false;
    }
    // 不置顶：这样它像「壁纸层」一样待在 z 序底部，启动台（在上面）才能覆盖它。
    // dcomp 模式加 WS_EX_NOREDIRECTIONBITMAP：窗口本身不参与重定向，内容全部由 DComp 合成
    const bool composition =
        qEnvironmentVariable("MYDOCK_BACKDROP_WINDOW_MODE", QStringLiteral("dcomp"))
            .compare(QStringLiteral("hwnd"), Qt::CaseInsensitive) != 0;
    DWORD exStyle = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    if (composition)
    {
        exStyle |= WS_EX_NOREDIRECTIONBITMAP;
    }
    g_window = CreateWindowExW(exStyle, kProbeClass, kProbeTitle, WS_POPUP, 0, 0, width, height,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_window == nullptr)
    {
        probeLog(QStringLiteral("CreateWindowExW failed %1").arg(GetLastError()));
        return false;
    }
    ShowWindow(g_window, SW_SHOWNOACTIVATE);
    // 压到 z 序最底：像壁纸层一样常驻桌面之下，不会挡住任何普通窗口
    SetWindowPos(g_window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return true;
}

/**
 * @brief 建 D3D11 设备与 flip-model swapchain。
 */
/**
 * @brief 建 D3D11 设备（dcomp / hwnd 两条路径共用）。
 * @return 成功返回 true。
 */
bool createDevice()
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const HRESULT hr =
        D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                          ARRAYSIZE(levels), D3D11_SDK_VERSION, &g_device, nullptr, &g_context);
    if (FAILED(hr))
    {
        probeLog(QStringLiteral("D3D11CreateDevice failed %1").arg(static_cast<qint64>(hr)));
        return false;
    }
    return true;
}

/**
 * @brief 建 HWND 直连 swapchain（对照路径）。
 */
bool createSwapChain(int width, int height)
{
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(g_device.As(&dxgiDevice)))
    {
        return false;
    }
    ComPtr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    const HRESULT hr = factory->CreateSwapChainForHwnd(g_device.Get(), g_window, &desc, nullptr,
                                                       nullptr, &g_swapChain);
    if (FAILED(hr))
    {
        probeLog(QStringLiteral("CreateSwapChainForHwnd failed %1").arg(static_cast<qint64>(hr)));
        return false;
    }
    return true;
}

/**
 * @brief 用 DirectComposition 承载 swapchain：由 DWM 合成，不受「窗口被遮挡限流」影响。
 * @return 全部成功返回 true。
 */
bool createCompositionSwapChain(int width, int height)
{
    // DComp 设备必须绑定到同一个 DXGI 设备，否则后面 SetContent 一定失败
    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(g_device.As(&dxgiDevice)))
    {
        return false;
    }
    const HRESULT deviceHr =
        DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(&g_dcompDevice));
    probeLog(
        QStringLiteral("dcomp DCompositionCreateDevice hr=%1").arg(static_cast<qint64>(deviceHr)));
    if (FAILED(deviceHr))
    {
        return false;
    }
    ComPtr<IDXGIAdapter> adapter;
    dxgiDevice->GetAdapter(&adapter);
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    // 合成 swapchain 走 premultiplied alpha：窗口整体不透明即可
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    HRESULT hr =
        factory->CreateSwapChainForComposition(g_device.Get(), &desc, nullptr, &g_swapChain);
    if (FAILED(hr))
    {
        probeLog(
            QStringLiteral("CreateSwapChainForComposition failed %1").arg(static_cast<qint64>(hr)));
        return false;
    }
    // 逐步骤打日志：卡在哪一步一目了然（这一步之前只打出 requested mode 就没下文了）
    HRESULT stepHr = g_dcompDevice->CreateTargetForHwnd(g_window, FALSE, &g_dcompTarget);
    probeLog(QStringLiteral("dcomp CreateTargetForHwnd hr=%1 target=%2")
                 .arg(static_cast<qint64>(stepHr))
                 .arg(g_dcompTarget != nullptr ? 1 : 0));
    if (FAILED(stepHr))
    {
        return false;
    }
    stepHr = g_dcompDevice->CreateVisual(&g_dcompVisual);
    probeLog(QStringLiteral("dcomp CreateVisual hr=%1").arg(static_cast<qint64>(stepHr)));
    if (FAILED(stepHr))
    {
        return false;
    }
    stepHr = g_dcompVisual->SetContent(g_swapChain.Get());
    probeLog(QStringLiteral("dcomp SetContent hr=%1").arg(static_cast<qint64>(stepHr)));
    if (FAILED(stepHr))
    {
        return false;
    }
    stepHr = g_dcompTarget->SetRoot(g_dcompVisual.Get());
    probeLog(QStringLiteral("dcomp SetRoot hr=%1").arg(static_cast<qint64>(stepHr)));
    if (FAILED(stepHr))
    {
        return false;
    }
    stepHr = g_dcompDevice->Commit();
    probeLog(QStringLiteral("dcomp Commit hr=%1").arg(static_cast<qint64>(stepHr)));
    if (FAILED(stepHr))
    {
        return false;
    }
    g_useComposition = true;
    return true;
}

/// @brief 把 backbuffer 清成随帧号变化的纯色：只用于肉眼确认窗口确实在刷新。
bool renderFrame(qint32 index)
{
    if (FAILED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&g_backBuffer))))
    {
        return false;
    }
    ComPtr<ID3D11RenderTargetView> rtv;
    const bool ok = SUCCEEDED(g_device->CreateRenderTargetView(g_backBuffer.Get(), nullptr, &rtv));
    if (ok)
    {
        const float phase = static_cast<float>(index % 120) / 120.0F;
        const FLOAT color[4] = {phase, 1.0F - phase, 0.35F, 1.0F};
        g_context->ClearRenderTargetView(rtv.Get(), color);
    }
    g_backBuffer.Reset();
    return ok;
}

/**
 * @brief 该窗口是否属于 my_dock 自己的进程（启动台是全屏窗口，不能当成「全屏应用」）。
 */
bool belongsToOwnApp(HWND hwnd)
{
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == 0)
    {
        return false;
    }
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (process == nullptr)
    {
        return false;
    }
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    bool own = false;
    if (QueryFullProcessImageNameW(process, 0, path, &size) != 0)
    {
        const QString name = QString::fromWCharArray(path).section(QLatin1Char('\\'), -1);
        own = name.compare(QStringLiteral("my_dock.exe"), Qt::CaseInsensitive) == 0 ||
              name.compare(QStringLiteral("my_dock_wallpaper.exe"), Qt::CaseInsensitive) == 0 ||
              name.compare(QStringLiteral("my_dock_widgets.exe"), Qt::CaseInsensitive) == 0;
    }
    CloseHandle(process);
    return own;
}

/**
 * @brief 前台窗口是否全屏（用于判断是否需要让出屏幕）。
 * @note 自家进程的窗口（启动台本身就是全屏）不算。
 */
QString describeForegroundWindow()
{
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr)
    {
        return QStringLiteral("<none>");
    }
    wchar_t title[256]{};
    wchar_t klass[128]{};
    GetWindowTextW(foreground, title, 256);
    GetClassNameW(foreground, klass, 128);
    DWORD processId = 0;
    GetWindowThreadProcessId(foreground, &processId);
    return QStringLiteral("\"%1\" class=%2 pid=%3")
        .arg(QString::fromWCharArray(title), QString::fromWCharArray(klass))
        .arg(processId);
}

bool foregroundIsFullscreen()
{
    const HWND foreground = GetForegroundWindow();
    if (foreground == nullptr || foreground == g_window || belongsToOwnApp(foreground))
    {
        return false;
    }
    RECT bounds{};
    if (GetWindowRect(foreground, &bounds) == 0)
    {
        return false;
    }
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor = MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
    if (GetMonitorInfoW(monitor, &info) == 0)
    {
        return false;
    }
    const RECT& screen = info.rcMonitor;
    return bounds.left <= screen.left && bounds.top <= screen.top && bounds.right >= screen.right &&
           bounds.bottom >= screen.bottom;
}

/// @brief 一秒窗口的 present 间隔统计。
struct PresentStats
{
    qint32 presents{0};            ///< 本窗口内的 present 次数
    std::vector<qreal> intervals;  ///< present 间隔（毫秒）

    /// @brief 记录一次 present。
    void add(qreal intervalMs)
    {
        ++presents;
        if (intervals.size() < 4096)
        {
            intervals.push_back(intervalMs);
        }
    }

    /// @brief 输出并复位。
    void flush(qreal seconds, qint32 frameIndex)
    {
        if (intervals.empty())
        {
            presents = 0;
            return;
        }
        std::vector<qreal> sorted = intervals;
        std::sort(sorted.begin(), sorted.end());
        const qreal p50 = sorted[sorted.size() / 2];
        const qreal p95 = sorted[std::min(sorted.size() - 1, sorted.size() * 95 / 100)];
        probeLog(QStringLiteral("probe present/s=%1 p50=%2ms p95=%3ms max=%4ms frames=%5")
                     .arg(QString::number(presents / seconds, 'f', 1))
                     .arg(QString::number(p50, 'f', 2))
                     .arg(QString::number(p95, 'f', 2))
                     .arg(QString::number(sorted.back(), 'f', 2))
                     .arg(frameIndex));
        presents = 0;
        intervals.clear();
    }
};

/**
 * @brief 背景窗口线程：按目标帧率 present，每秒统计一次呈现节奏。
 */
void runProbe(int width, int height)
{
    if (!createProbeWindow(width, height) || !createDevice())
    {
        return;
    }
    // 模式：dcomp（默认，DWM 合成、不受遮挡限流）/ hwnd（Present(1,0) 直连窗口）
    const QString mode =
        qEnvironmentVariable("MYDOCK_BACKDROP_WINDOW_MODE", QStringLiteral("dcomp"));
    const bool compositionFirst = mode.compare(QStringLiteral("hwnd"), Qt::CaseInsensitive) != 0;
    probeLog(QStringLiteral("probe requested mode=%1").arg(mode));
    bool created = false;
    if (compositionFirst)
    {
        created = createCompositionSwapChain(width, height);
        if (!created)
        {
            probeLog(QStringLiteral("falling back to HWND swapchain"));
        }
    }
    if (!created)
    {
        created = createSwapChain(width, height);
    }
    if (!created)
    {
        return;
    }
    // Alt-Tab 检查：带 WS_EX_TOOLWINDOW 且没有 WS_EX_APPWINDOW 的窗口不会出现在任务列表
    const LONG_PTR exStyle = GetWindowLongPtrW(g_window, GWL_EXSTYLE);
    probeLog(QStringLiteral("probe mode=%1")
                 .arg(g_useComposition ? QStringLiteral("dcomp") : QStringLiteral("hwnd")));
    probeLog(QStringLiteral("probe window created %1x%2 toolwindow=%3 appwindow=%4 topmost=%5")
                 .arg(width)
                 .arg(height)
                 .arg((exStyle & WS_EX_TOOLWINDOW) != 0 ? 1 : 0)
                 .arg((exStyle & WS_EX_APPWINDOW) != 0 ? 1 : 0)
                 .arg((exStyle & WS_EX_TOPMOST) != 0 ? 1 : 0));

    // 期望帧率：默认不降频（present 跟 vsync），MYDOCK_BACKDROP_WINDOW_FPS 可降到 60 等
    const qint32 targetFps =
        qMax<qint32>(1, qEnvironmentVariableIntValue("MYDOCK_BACKDROP_WINDOW_FPS"));
    const qreal targetMs = 1000.0 / static_cast<qreal>(targetFps);

    QElapsedTimer clock;
    clock.start();
    QElapsedTimer presentClock;
    presentClock.start();
    qint64 lastLog = 0;
    qint32 index = 0;
    bool hiddenForFullscreen = false;
    PresentStats stats;
    while (g_running)
    {
        // 只记录「前台是全屏应用」这一事实，不隐藏窗口：隐藏会让 present 被限流，
        // 反而测不出节奏
        const bool fullscreen = foregroundIsFullscreen();
        if (fullscreen != hiddenForFullscreen)
        {
            hiddenForFullscreen = fullscreen;
            probeLog(QStringLiteral("probe foreground %1 (fullscreen=%2)")
                         .arg(describeForegroundWindow())
                         .arg(fullscreen ? 1 : 0));
        }
        // 降频：到点才 present（Present(1,0) 仍会阻塞到下一个 vsync）
        if (targetMs > 0.0 && presentClock.elapsed() < static_cast<qint64>(targetMs))
        {
            QThread::msleep(1);
            continue;
        }
        const qreal intervalMs = static_cast<qreal>(presentClock.restart());
        if (!renderFrame(index++))
        {
            break;
        }
        // DComp 模式：Present(0,0) 交给 DWM 合成，不等 vsync、也不会被判「被遮挡」；
        // 节奏由下面的降频逻辑或 DwmFlush 决定
        const HRESULT hr = g_swapChain->Present(0, 0);
        if (FAILED(hr))
        {
            probeLog(QStringLiteral("Present failed %1").arg(static_cast<qint64>(hr)));
            break;
        }
        if (g_useComposition && targetMs <= 0.0)
        {
            // 没有 vsync 等待时用 DwmFlush 把节奏钉在合成节拍上
            DwmFlush();
        }
        stats.add(index > 1 ? intervalMs : (targetMs > 0.0 ? targetMs : 0.0));
        const qint64 elapsed = clock.elapsed();
        if (elapsed - lastLog >= 1000)
        {
            stats.flush(static_cast<qreal>(elapsed - lastLog) / 1000.0, index);
            lastLog = elapsed;
        }
    }
    probeLog(QStringLiteral("probe window destroyed"));
    g_backBuffer.Reset();
    g_dcompVisual.Reset();
    g_dcompTarget.Reset();
    g_dcompDevice.Reset();
    g_swapChain.Reset();
    g_context.Reset();
    g_device.Reset();
    if (g_window != nullptr)
    {
        DestroyWindow(g_window);
        g_window = nullptr;
    }
}
}  // namespace

bool startBackdropWindowProbe()
{
    if (g_thread != nullptr)
    {
        return true;
    }
    if (qEnvironmentVariableIntValue("MYDOCK_BACKDROP_WINDOW") != 1)
    {
        return false;
    }
    const qint32 screenWidth = GetSystemMetrics(SM_CXSCREEN);
    const qint32 screenHeight = GetSystemMetrics(SM_CYSCREEN);
    g_running = true;
    g_thread = QThread::create(
        [screenWidth, screenHeight]()
        {
            runProbe(screenWidth, screenHeight);
        });
    g_thread->setObjectName(QStringLiteral("backdrop-probe"));
    g_thread->start();
    return true;
}

void stopBackdropWindowProbe()
{
    g_running = false;
    if (g_thread == nullptr)
    {
        return;
    }
    if (!g_thread->wait(3000))
    {
        probeLog(QStringLiteral("probe thread did not stop in time"));
    }
    delete g_thread;
    g_thread = nullptr;
}
}  // namespace my_dock::wallpaperhost
