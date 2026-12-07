/**
 * @file   BackdropWindow.cpp
 * @brief  BackdropWindow 的实现：窗口、flip-model swapchain 与呈现。
 */
#include <QLoggingCategory>

#include "wallpaperhost/BackdropWindow.hpp"

// clang-format off
// windows.h 必须先于 dwmapi.h 等依赖 HWND / HRESULT 的头
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
// clang-format on

#include <memory>

#include <wrl/client.h>

namespace my_dock::wallpaperhost
{
namespace
{
Q_LOGGING_CATEGORY(lcWindow, "mydock.wallpaper.backdropwindow")

constexpr wchar_t kWindowClass[] = L"my_dock_backdrop_window";
constexpr wchar_t kWindowTitle[] = L"my_dock backdrop";

/**
 * @brief 窗口过程：不激活、鼠标穿透，其余交给默认实现。
 * @param hwnd 窗口句柄。
 * @param message 消息号。
 * @param wParam 消息参数。
 * @param lParam 消息参数。
 * @return 处理结果。
 */
LRESULT CALLBACK backdropProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_NCHITTEST:
            // 鼠标事件交给下层窗口：背景窗口不接受任何输入
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}
}  // namespace

/// @brief 窗口与 swapchain 的实现细节。
struct BackdropWindow::Impl
{
    HWND window{nullptr};                                ///< 背景窗口
    QRect pixelRect;                                     ///< 窗口覆盖的物理像素矩形
    QSize surfaceSize;                                   ///< swapchain 的帧尺寸
    Microsoft::WRL::ComPtr<ID3D11Device> device;         ///< 解码器所在的设备
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;   ///< flip-model swapchain
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuffer;  ///< 第 0 号缓冲
    bool broken{false};                                  ///< 呈现失败 / 设备丢失
    bool occludedLogged{false};  ///< 是否已经记录过「被遮挡」                                  ///<
                                 ///< 呈现失败 / 设备丢失
};

/**
 * @brief 构造：不创建任何系统资源。
 */
BackdropWindow::BackdropWindow() : m_impl(std::make_unique<Impl>())
{
}

/// @brief 析构：释放窗口与 swapchain。
BackdropWindow::~BackdropWindow()
{
    destroy();
}

bool BackdropWindow::create(const QRect& pixelRect)
{
    if (pixelRect.isEmpty())
    {
        return false;
    }
    if (m_impl->window != nullptr)
    {
        // 已经在另一个显示器/尺寸上：直接搬到新矩形，swapchain 尺寸不变
        m_impl->pixelRect = pixelRect;
        SetWindowPos(m_impl->window, nullptr, pixelRect.x(), pixelRect.y(), pixelRect.width(),
                     pixelRect.height(), SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = backdropProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWindowClass;
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        qCWarning(lcWindow) << "RegisterClassExW failed" << GetLastError();
        return false;
    }
    // 壁纸层：不激活、工具窗口（不进 Alt-Tab）、鼠标穿透；不置顶，压在 z 序底部
    const DWORD exStyle = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT;
    m_impl->window = CreateWindowExW(exStyle, kWindowClass, kWindowTitle, WS_POPUP, pixelRect.x(),
                                     pixelRect.y(), pixelRect.width(), pixelRect.height(), nullptr,
                                     nullptr, GetModuleHandleW(nullptr), nullptr);
    if (m_impl->window == nullptr)
    {
        qCWarning(lcWindow) << "CreateWindowExW failed" << GetLastError();
        return false;
    }
    m_impl->pixelRect = pixelRect;
    return true;
}

bool BackdropWindow::ensureSurface(ID3D11Device* device, const QSize& frameSize)
{
    if (device == nullptr || frameSize.isEmpty())
    {
        return false;
    }
    // 只有「尺寸与设备都没变、且没有标记为损坏」才复用现有 surface：present 失败后要能重建
    if (m_impl->swapChain != nullptr && !m_impl->broken && m_impl->surfaceSize == frameSize &&
        m_impl->device.Get() == device)
    {
        return true;
    }
    m_impl->backBuffer.Reset();
    m_impl->swapChain.Reset();
    m_impl->surfaceSize = QSize();
    m_impl->broken = false;

    qCInfo(lcWindow) << "ensureSurface: step 1 query IDXGIDevice";
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgiDevice))))
    {
        qCWarning(lcWindow) << "QueryInterface(IDXGIDevice) failed";
        return false;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(&adapter)) || adapter == nullptr)
    {
        qCWarning(lcWindow) << "GetAdapter failed";
        m_impl->broken = true;
        return false;
    }
    qCInfo(lcWindow) << "ensureSurface: step 2 get factory";
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
    {
        qCWarning(lcWindow) << "GetParent(IDXGIFactory2) failed";
        m_impl->broken = true;
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(frameSize.width());
    desc.Height = static_cast<UINT>(frameSize.height());
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    // 帧比窗口小：由 DWM 线性放大到窗口尺寸（与「降采样出帧 + GUI 平滑放大」等价）
    desc.Scaling = DXGI_SCALING_STRETCH;
    qCInfo(lcWindow) << "ensureSurface: step 3 CreateSwapChainForHwnd" << frameSize;
    if (FAILED(factory->CreateSwapChainForHwnd(device, m_impl->window, &desc, nullptr, nullptr,
                                               &m_impl->swapChain)))
    {
        qCWarning(lcWindow) << "CreateSwapChainForHwnd failed";
        m_impl->broken = true;
        return false;
    }
    // 不等 vsync 时要限制在途帧数，否则 Present 会因为队列满而阻塞
    Microsoft::WRL::ComPtr<IDXGISwapChain2> swapChain2;
    if (SUCCEEDED(m_impl->swapChain.As(&swapChain2)))
    {
        swapChain2->SetMaximumFrameLatency(1);
    }
    qCInfo(lcWindow) << "ensureSurface: step 4 GetBuffer";
    if (FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))))
    {
        qCWarning(lcWindow) << "swapchain GetBuffer failed";
        m_impl->broken = true;
        return false;
    }
    m_impl->device = device;
    m_impl->surfaceSize = frameSize;
    qCInfo(lcWindow) << "ensureSurface: ready";
    return true;
}

QSize BackdropWindow::frameSize() const
{
    return m_impl->surfaceSize;
}

ID3D11Texture2D* BackdropWindow::backBuffer() const
{
    return m_impl->backBuffer.Get();
}

bool BackdropWindow::present()
{
    if (m_impl->swapChain == nullptr)
    {
        // 没有 surface 就谈不上呈现：按契约标记为不可用，调用方回退像素路径
        m_impl->broken = true;
        return false;
    }
    if (m_impl->broken)
    {
        return false;
    }
    // sync interval 0：不等待 vsync。背景窗口被启动台完全遮挡时，Present(1,0) 会一直阻塞
    // 不返回（实测 1 秒处彻底停住、无崩溃），因此节奏完全交给调用方按目标帧率排拍；
    // flip model 仍由 DWM 合成，不等 vsync 不代表会撕裂。
    const HRESULT hr = m_impl->swapChain->Present(0, 0);
    if (hr == DXGI_STATUS_OCCLUDED)
    {
        // 被遮挡：DXGI 允许继续提交，只是不会被显示。不算失败，也不重建 surface
        if (!m_impl->occludedLogged)
        {
            m_impl->occludedLogged = true;
            qCInfo(lcWindow) << "backdrop window occluded, continuing without vsync wait";
        }
        return true;
    }
    if (FAILED(hr))
    {
        qCWarning(lcWindow) << "Present failed" << static_cast<qint64>(hr);
        m_impl->broken = true;
        return false;
    }
    // flip model 下 Present 之后 back buffer 会轮换：必须重新取第 0 号缓冲，
    // 否则后续帧都画在已经不再显示的那一块上（表现为「present 正常但屏幕没画面」）
    m_impl->backBuffer.Reset();
    if (FAILED(m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(&m_impl->backBuffer))))
    {
        qCWarning(lcWindow) << "GetBuffer after Present failed";
        m_impl->broken = true;
        return false;
    }
    return true;
}

bool BackdropWindow::isBroken() const
{
    return m_impl->broken;
}

void BackdropWindow::show()
{
    if (m_impl->window == nullptr)
    {
        return;
    }
    ShowWindow(m_impl->window, SW_SHOWNOACTIVATE);
    // 压到 z 序最底：位于所有普通窗口之下，启动台（另一个顶层窗口）因此叠在它上面
    SetWindowPos(m_impl->window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void BackdropWindow::hide()
{
    if (m_impl->window == nullptr)
    {
        return;
    }
    ShowWindow(m_impl->window, SW_HIDE);
}

bool BackdropWindow::isVisible() const
{
    return m_impl->window != nullptr && IsWindowVisible(m_impl->window) != 0;
}

void BackdropWindow::pumpMessages()
{
    MSG message{};
    while (PeekMessageW(&message, m_impl->window, 0, 0, PM_REMOVE) != 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

void BackdropWindow::destroy()
{
    m_impl->backBuffer.Reset();
    m_impl->swapChain.Reset();
    m_impl->device.Reset();
    m_impl->surfaceSize = QSize();
    m_impl->broken = false;
    if (m_impl->window != nullptr)
    {
        DestroyWindow(m_impl->window);
        m_impl->window = nullptr;
    }
}
}  // namespace my_dock::wallpaperhost
