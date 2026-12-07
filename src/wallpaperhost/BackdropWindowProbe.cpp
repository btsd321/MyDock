/**
 * @file   BackdropWindowProbe.cpp
 * @brief  G5 穿刺窗口的实现：flip-model swapchain + 动画 + present 统计。
 */
#include "wallpaperhost/BackdropWindowProbe.hpp"

#include <QElapsedTimer>
#include <QSize>
#include <QLoggingCategory>
#include <QThread>

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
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
ComPtr<ID3D11Texture2D> g_backBuffer;
HWND g_window{nullptr};
QThread* g_thread{nullptr};
volatile bool g_running{false};

/**
 * @brief 窗口过程：穿刺窗口只需要「不激活、不处理输入」，其余交给默认实现。
 */
LRESULT CALLBACK probeProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_NCHITTEST:
        // 鼠标穿透：点击落到下面的窗口
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

/**
 * @brief 创建穿刺窗口：无边框、不激活、工具窗口（不进 Alt-Tab）、鼠标穿透。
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
        qCWarning(lcProbe) << "RegisterClassExW failed" << GetLastError();
        return false;
    }
    const DWORD exStyle = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    g_window = CreateWindowExW(exStyle, kProbeClass, kProbeTitle, WS_POPUP, 0, 0, width, height,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_window == nullptr)
    {
        qCWarning(lcProbe) << "CreateWindowExW failed" << GetLastError();
        return false;
    }
    ShowWindow(g_window, SW_SHOWNOACTIVATE);
    return true;
}

/**
 * @brief 建 D3D11 设备与 flip-model swapchain。
 */
bool createSwapChain(int width, int height)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &g_device,
                                   nullptr, &g_context);
    if (FAILED(hr))
    {
        qCWarning(lcProbe) << "D3D11CreateDevice failed" << static_cast<qint64>(hr);
        return false;
    }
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
    // flip model：back buffer 直接与 DWM 共享，才能走合成器直通
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    hr = factory->CreateSwapChainForHwnd(g_device.Get(), g_window, &desc, nullptr, nullptr,
                                         &g_swapChain);
    if (FAILED(hr))
    {
        qCWarning(lcProbe) << "CreateSwapChainForHwnd failed" << static_cast<qint64>(hr);
        return false;
    }
    return true;
}

/**
 * @brief 清屏成一条随时间滚动的渐变色（用来肉眼确认窗口真的在动）。
 */
void renderFrame(qint32 index)
{
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&g_backBuffer));
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(g_device->CreateRenderTargetView(g_backBuffer.Get(), nullptr, &rtv)))
    {
        return;
    }
    // 用一个随帧号变化的纯色：穿刺阶段只验证「能不能稳定上屏」，不做真正的绘制
    const float phase = static_cast<float>(index % 120) / 120.0F;
    const FLOAT color[4] = {phase, 1.0F - phase, 0.35F, 1.0F};
    g_context->ClearRenderTargetView(rtv.Get(), color);
    g_backBuffer.Reset();
}

/**
 * @brief 穿刺线程：按 vsync present，每秒打一行节奏统计。
 */
void runProbe(int width, int height)
{
    if (!createProbeWindow(width, height) || !createSwapChain(width, height))
    {
        return;
    }
    qCInfo(lcProbe).noquote() << "probe window created" << width << "x" << height;
    QElapsedTimer clock;
    clock.start();
    qint64 lastLog = 0;
    qint32 presents = 0;
    qint32 index = 0;
    while (g_running)
    {
        renderFrame(index++);
        // 阻塞到 vsync：present 的节奏就是屏幕的合成节奏
        const HRESULT hr = g_swapChain->Present(1, 0);
        if (FAILED(hr))
        {
            qCWarning(lcProbe) << "Present failed" << static_cast<qint64>(hr);
            break;
        }
        ++presents;
        const qint64 elapsed = clock.elapsed();
        if (elapsed - lastLog >= 1000)
        {
            const qreal seconds = static_cast<qreal>(elapsed - lastLog) / 1000.0;
            qCInfo(lcProbe).noquote() << "probe present rate" << (presents / seconds) << "/s";
            presents = 0;
            lastLog = elapsed;
        }
    }
    qCInfo(lcProbe) << "probe window destroyed";
    g_backBuffer.Reset();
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
    g_thread = QThread::create([screenWidth, screenHeight]()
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
    // Present(1, 0) 每帧都会返回，线程在一个刷新周期内退出
    if (!g_thread->wait(3000))
    {
        qCWarning(lcProbe) << "probe thread did not stop in time";
    }
    delete g_thread;
    g_thread = nullptr;
}
}  // namespace my_dock::wallpaperhost
