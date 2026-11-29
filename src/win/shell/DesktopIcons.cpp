/**
 * @file   DesktopIcons.cpp
 * @brief  桌面图标显隐的 Win32 / COM 实现。
 *
 * @details
 * 桌面图标可见性在 Shell 里是一个文件夹标志位 `FWF_NOICONS`，资源管理器右键菜单的
 * 「显示桌面图标」勾选项就是它的界面投影。拿到桌面视图的 `IFolderView2` 后：
 * - 读：`GetCurrentFolderFlags()`，与 `FWF_NOICONS` 与一下即可；
 * - 写：`SetCurrentFolderFlags(FWF_NOICONS, visible ? 0 : FWF_NOICONS)`。
 *
 * 取 `IFolderView2` 的链路（Shell 未公开更短的入口）：
 * `CLSID_ShellWindows` → `IShellWindows::FindWindowSW(SWC_DESKTOP, CSIDL_DESKTOP)` 拿到
 * 桌面窗口的 `IDispatch` → `IServiceProvider` →
 * `QueryService(SID_STopLevelBrowser, IID_IShellBrowser)` → `IShellBrowser::QueryActiveShellView()`
 * → `IShellView` → `QueryInterface(IFolderView2)`。
 *
 * 注意 `QueryService` 的第一个参数是**服务 ID**（`SID_STopLevelBrowser`），不是
 * `IID_IShellBrowser`；两者是不同的 GUID，传错时能否成功取决于 Shell 的实现细节，
 * 属于"碰巧能用"，必须用文档给的服务 ID。
 *
 * 为什么不用「向 `SHELLDLL_DefView` 发 `WM_COMMAND`(0x704B)」那条路：命令 id 未在 SDK 中
 * 公开、只能盲发一次"切换"（读不出当前状态），而且命令在不同 Windows 版本上会漂移。
 * 走 `IFolderView2` 时读写都用同一个标志位，失败也有 HRESULT 可以写进日志。
 *
 * @note COM 以单线程套间（STA）初始化：Qt 的 Windows 平台插件通常已经初始化过，
 *       此时 `CoInitializeEx` 返回 `S_FALSE`，按文档仍需配对 `CoUninitialize`。
 *
 * @warning 本文件只切换显隐，不持久化任何状态：用户重启资源管理器后桌面图标会回到
 *          资源管理器自己记住的状态，这正是契约要求的行为。
 */
#include <QLoggingCategory>
#include <QString>

#include "win/shell/DesktopIcons.hpp"

// clang-format off
// 系统头文件必须按依赖顺序单独引入，且不能被 clang-format 重排到 Qt 头文件之前
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <wrl/client.h>
// clang-format on

namespace my_dock::win
{
Q_LOGGING_CATEGORY(lcDesktopIcons, "mydock.win.desktopicons")

namespace
{
/// `SID_STopLevelBrowser`：桌面 `IServiceProvider` 上顶层浏览器（`IShellBrowser`）的服务 ID。
/// SDK 只在 `shlguid.h` 里 `EXTERN_C` 声明它（定义在 `uuid.lib`），这里按公开的 GUID 值本地定义，
/// 避免为一个常量多链一个库。**不要**用 `__uuidof(IShellBrowser)` 顶替：那是接口 IID，不是服务 ID。
constexpr GUID kTopLevelBrowserServiceId = {
    0x4C96BE40, 0x915C, 0x11CF, {0x99, 0xD3, 0x00, 0xAA, 0x00, 0x4A, 0xE8, 0x37}};

/// 桌面图标的文件夹标志位：置位表示「不显示图标」。
constexpr DWORD kHideIconsFlag = static_cast<DWORD>(FWF_NOICONS);

/**
 * @brief COM 套间初始化守卫：进入作用域时初始化，退出时按需反初始化。
 *
 * @note `SUCCEEDED(CoInitializeEx(...))` 覆盖 `S_OK`（首次初始化）与 `S_FALSE`
 *       （本线程已初始化过）两种成功返回，两者都要配对一次 `CoUninitialize`。
 */
class ComApartment final
{
public:
    ComApartment()
    {
        m_result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        m_owned = SUCCEEDED(m_result);
    }

    ~ComApartment()
    {
        if (m_owned)
        {
            ::CoUninitialize();
        }
    }

    Q_DISABLE_COPY(ComApartment)

    /**
     * @brief 判断当前线程的 COM 套间是否可用于 Shell 调用。
     * @return 初始化成功，或线程已经以多线程套间初始化（`RPC_E_CHANGED_MODE`，
     *         此时仍尝试调用，由调用方按 HRESULT 判断成败）时返回 true。
     */
    bool usable() const
    {
        return m_owned || m_result == RPC_E_CHANGED_MODE;
    }

    /**
     * @brief 初始化调用的原始返回值。
     * @return `CoInitializeEx` 的 HRESULT。
     */
    HRESULT result() const
    {
        return m_result;
    }

private:
    bool m_owned{false};       ///< 是否由本对象完成初始化（需要配对反初始化）
    HRESULT m_result{E_FAIL};  ///< 初始化返回值
};

/**
 * @brief 写入错误描述（调用方未请求错误文本时静默忽略）。
 * @param error 可选的错误输出参数。
 * @param message 错误描述。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 把 HRESULT 格式化成日志与错误提示里可读的十六进制。
 * @param result 待格式化的返回值。
 * @return 形如 `0x80004005` 的文本。
 */
QString hexCode(HRESULT result)
{
    return QStringLiteral("0x%1").arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0'));
}

/**
 * @brief 拼一条「第 X 步失败」的错误文本，同时写日志。
 * @param error 可选错误输出。
 * @param step 失败步骤的中文描述。
 * @param result 该步骤返回的 HRESULT。
 * @note 每一步都走这里，用户与日志都能看出卡在桌面视图获取链的哪一环，而不是笼统的「失败」。
 */
void reportStepFailure(QString* error, const QString& step, HRESULT result)
{
    const QString message = QStringLiteral("%1失败（%2）").arg(step, hexCode(result));
    setError(error, message);
    qCWarning(lcDesktopIcons) << message;
}

/**
 * @brief 取桌面视图的 `IFolderView2`。
 * @param view 输出参数，成功时写入接口指针（引用计数为 1）。
 * @param error 可选错误输出，失败时写入「第几步 + HRESULT」。
 * @return 成功返回 `S_OK`；失败返回对应的 HRESULT，并已在 error 里写清步骤。
 * @note 调用前必须已经初始化 COM 套间。
 */
HRESULT openDesktopFolderView(Microsoft::WRL::ComPtr<IFolderView2>* view, QString* error)
{
    if (view == nullptr)
    {
        return E_POINTER;
    }
    view->Reset();

    Microsoft::WRL::ComPtr<IShellWindows> shellWindows;
    HRESULT result = ::CoCreateInstance(__uuidof(ShellWindows), nullptr, CLSCTX_ALL,
                                        IID_PPV_ARGS(&shellWindows));
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("创建 ShellWindows 对象"), result);
        return result;
    }

    // SWC_DESKTOP + CSIDL_DESKTOP 是桌面窗口的唯一定位方式；SWFO_NEEDDISPATCH 要求
    // 同时返回 IDispatch，后面靠它 QueryService 出 IShellBrowser
    VARIANT location{};
    ::VariantInit(&location);
    location.vt = VT_I4;
    location.lVal = CSIDL_DESKTOP;
    VARIANT root{};
    ::VariantInit(&root);
    long desktopHandle = 0;
    Microsoft::WRL::ComPtr<IDispatch> dispatch;
    result = shellWindows->FindWindowSW(&location, &root, SWC_DESKTOP, &desktopHandle,
                                        SWFO_NEEDDISPATCH, &dispatch);
    if (SUCCEEDED(result) && dispatch == nullptr)
    {
        result = E_NOINTERFACE;
    }
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("定位桌面窗口（FindWindowSW）"), result);
        return result;
    }

    Microsoft::WRL::ComPtr<IServiceProvider> provider;
    result = dispatch.As(&provider);
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("取桌面窗口的 IServiceProvider"), result);
        return result;
    }

    Microsoft::WRL::ComPtr<IShellBrowser> browser;
    result = provider->QueryService(kTopLevelBrowserServiceId, IID_PPV_ARGS(&browser));
    if (SUCCEEDED(result) && browser == nullptr)
    {
        result = E_NOINTERFACE;
    }
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("取顶层浏览器（SID_STopLevelBrowser）"), result);
        return result;
    }

    Microsoft::WRL::ComPtr<IShellView> shellView;
    result = browser->QueryActiveShellView(&shellView);
    if (SUCCEEDED(result) && shellView == nullptr)
    {
        result = E_NOINTERFACE;
    }
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("取桌面当前视图（QueryActiveShellView）"), result);
        return result;
    }

    result = shellView.As(view);
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("把视图转成 IFolderView2"), result);
        return result;
    }
    return S_OK;
}

/**
 * @brief 读一次桌面图标的文件夹标志位。
 * @param view 桌面视图，必须非空。
 * @param flags 输出参数：`GetCurrentFolderFlags()` 的结果。
 * @param error 可选错误输出。
 * @return 读取成功返回 true。
 */
bool currentFolderFlags(IFolderView2* view, DWORD* flags, QString* error)
{
    if (view == nullptr || flags == nullptr)
    {
        return false;
    }
    const HRESULT result = view->GetCurrentFolderFlags(flags);
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("读取桌面图标标志位"), result);
        return false;
    }
    return true;
}
}  // namespace

std::optional<bool> DesktopIcons::isVisible(QString* error)
{
    const ComApartment apartment;
    if (!apartment.usable())
    {
        reportStepFailure(error, QStringLiteral("COM 初始化（读桌面图标状态）"),
                          apartment.result());
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IFolderView2> view;
    const HRESULT openResult = openDesktopFolderView(&view, error);
    if (FAILED(openResult) || view == nullptr)
    {
        return std::nullopt;
    }

    DWORD flags = 0;
    if (!currentFolderFlags(view.Get(), &flags, error))
    {
        return std::nullopt;
    }
    return (flags & kHideIconsFlag) == 0;
}

bool DesktopIcons::setVisible(bool visible, QString* error)
{
    const ComApartment apartment;
    if (!apartment.usable())
    {
        reportStepFailure(error, QStringLiteral("COM 初始化（切换桌面图标）"), apartment.result());
        return false;
    }

    Microsoft::WRL::ComPtr<IFolderView2> view;
    const HRESULT openResult = openDesktopFolderView(&view, error);
    if (FAILED(openResult) || view == nullptr)
    {
        return false;
    }

    // 已经是目标状态就不碰桌面：SetCurrentFolderFlags 会触发视图刷新，没必要白刷一次
    DWORD current = 0;
    if (!currentFolderFlags(view.Get(), &current, error))
    {
        return false;
    }
    const bool currentlyVisible = (current & kHideIconsFlag) == 0;
    if (currentlyVisible == visible)
    {
        return true;
    }

    // 掩码只覆盖 FWF_NOICONS：其他文件夹标志位（自动排列、对齐网格等）保持用户当前设置
    const HRESULT result =
        view->SetCurrentFolderFlags(kHideIconsFlag, visible ? 0 : kHideIconsFlag);
    if (FAILED(result))
    {
        reportStepFailure(error, QStringLiteral("切换桌面图标"), result);
        return false;
    }

    qCInfo(lcDesktopIcons) << "桌面图标已" << (visible ? "显示" : "隐藏");
    return true;
}
}  // namespace my_dock::win
