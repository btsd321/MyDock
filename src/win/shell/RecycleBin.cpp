/**
 * @file   RecycleBin.cpp
 * @brief  回收站查询、清空、系统图标与外壳通知监听的 Win32 实现。
 *
 * @details
 * - SHQueryRecycleBinW(nullptr) 合计所有驱动器；在线程池执行，线程内自行初始化 COM。
 * - 图标取 SHGetStockIconInfo 给出的资源位置，再用 SHDefExtractIconW 按多个尺寸提取，
 *   比 SHGSI_LARGEICON 的 32px 清晰，放大到 1.25 倍也不糊。
 * - 外壳通知挂在 HWND_MESSAGE 窗口上，使用 SHCNRF_NewDelivery，
 *   收到消息后必须 SHChangeNotification_Lock/Unlock 释放共享内存。
 *
 * @note 外壳对回收站的通知并不可靠（不同 Windows 版本行为不一），兜底轮询间隔见 kFallbackPollMs。
 *
 * @warning 消息窗口的 GWLP_USERDATA 保存 this 指针，stop() 必须先清空再销毁窗口，避免悬垂回调。
 */
#include <QImage>
#include <QPixmap>
#include <array>

#include <QtConcurrent/QtConcurrentRun>

#include "win/shell/RecycleBin.hpp"

// clang-format off
// windows.h 必须先于 shellapi.h / shlobj.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/// 外壳通知消息号（发给隐藏消息窗口）。
constexpr UINT kShellNotifyMessage = WM_APP + 0x20;
/// 合并密集通知的去抖间隔（毫秒）：删除一批文件会连续触发几十条通知。
constexpr qint32 kDebounceMs = 300;
/// 兜底轮询间隔（毫秒）：外壳通知丢失时，最多这么久后图标会自我纠正。
constexpr qint32 kFallbackPollMs = 15000;
/// 提取系统图标的尺寸序列（像素），覆盖 100%~200% 缩放下的 dock 图标。
constexpr std::array<qint32, 6> kIconSizes = {256, 128, 96, 64, 48, 32};
/// 消息窗口类名；Win32 API 边界只接受以 NUL 结尾的宽字符串，这里是唯一例外。
const wchar_t* const kWindowClassName = L"my_dock.RecycleBinMonitor";

/**
 * @brief 记录错误描述。
 * @param error 可选输出参数。
 * @param message 错误文本。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 消息窗口过程：把外壳通知转给监听器。
 * @param hwnd 消息窗口句柄。
 * @param message 消息号。
 * @param wParam 消息参数。
 * @param lParam 消息参数。
 * @return 消息处理结果。
 */
LRESULT CALLBACK monitorWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == kShellNotifyMessage)
    {
        // NewDelivery 模式：必须锁定再解锁，否则共享内存泄漏
        PIDLIST_ABSOLUTE* pidls = nullptr;
        LONG event = 0;
        HANDLE lock = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(wParam),
                                                static_cast<DWORD>(lParam), &pidls, &event);
        if (lock != nullptr)
        {
            SHChangeNotification_Unlock(lock);
        }

        auto* monitor =
            reinterpret_cast<RecycleBinMonitor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (monitor != nullptr)
        {
            monitor->refresh();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

/**
 * @brief 注册消息窗口类（进程内只注册一次）。
 * @return 已注册或注册成功返回 true。
 */
bool ensureWindowClass()
{
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(WNDCLASSEXW);
    if (GetClassInfoExW(GetModuleHandleW(nullptr), kWindowClassName, &windowClass) != 0)
    {
        return true;
    }

    windowClass.cbSize = sizeof(WNDCLASSEXW);
    windowClass.lpfnWndProc = monitorWindowProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = kWindowClassName;
    return RegisterClassExW(&windowClass) != 0;
}
}  // namespace

RecycleBinState queryRecycleBin()
{
    // 线程池线程没有初始化 COM；外壳内部可能用到，按 MTA 初始化并成对释放
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    SHQUERYRBINFO info{};
    info.cbSize = sizeof(SHQUERYRBINFO);
    const HRESULT result = SHQueryRecycleBinW(nullptr, &info);

    if (SUCCEEDED(comResult))
    {
        CoUninitialize();
    }

    RecycleBinState state;
    if (SUCCEEDED(result))
    {
        state.valid = true;
        state.itemCount = static_cast<qint64>(info.i64NumItems);
        state.sizeBytes = static_cast<qint64>(info.i64Size);
    }
    return state;
}

bool emptyRecycleBin(WId owner, bool confirm, QString* error)
{
    // 带确认时让系统弹确认框与进度条（行为与资源管理器一致）；不播放提示音
    DWORD flags = SHERB_NOSOUND;
    if (!confirm)
    {
        flags |= SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI;
    }

    const HRESULT result =
        SHEmptyRecycleBinW(reinterpret_cast<HWND>(static_cast<quintptr>(owner)), nullptr, flags);
    if (FAILED(result))
    {
        // 用户在确认框点「否」也会返回失败码，调用方据此不提示错误
        setError(error, QStringLiteral("清空回收站未完成（HRESULT 0x%1）")
                            .arg(static_cast<quint32>(result), 8, 16, QLatin1Char('0')));
        return false;
    }
    return true;
}

QIcon recycleBinStockIcon(bool full)
{
    SHSTOCKICONINFO info{};
    info.cbSize = sizeof(SHSTOCKICONINFO);
    const SHSTOCKICONID id = full ? SIID_RECYCLERFULL : SIID_RECYCLER;
    if (FAILED(SHGetStockIconInfo(id, SHGSI_ICONLOCATION, &info)))
    {
        return QIcon();
    }

    QIcon icon;
    for (const qint32 size : kIconSizes)
    {
        HICON handle = nullptr;
        // nIconSize 低字为大图标尺寸、高字为小图标尺寸；只取大图标
        const UINT sizes =
            static_cast<UINT>(MAKELONG(static_cast<WORD>(size), static_cast<WORD>(size)));
        if (SHDefExtractIconW(info.szPath, info.iIcon, 0, &handle, nullptr, sizes) != S_OK ||
            handle == nullptr)
        {
            continue;
        }
        const QImage image = QImage::fromHICON(handle);
        DestroyIcon(handle);
        if (!image.isNull())
        {
            icon.addPixmap(QPixmap::fromImage(image));
        }
    }
    return icon;
}

RecycleBinMonitor::RecycleBinMonitor(QObject* parent) : QObject(parent)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(kDebounceMs);
    connect(&m_debounce, &QTimer::timeout, this, &RecycleBinMonitor::startQuery);

    m_fallback.setInterval(kFallbackPollMs);
    connect(&m_fallback, &QTimer::timeout, this, &RecycleBinMonitor::startQuery);

    connect(&m_watcher, &QFutureWatcher<RecycleBinState>::finished, this,
            &RecycleBinMonitor::onQueryFinished);
}

RecycleBinMonitor::~RecycleBinMonitor()
{
    stop();
    // 后台查询只读系统状态、不引用 this，等待其结束即可安全析构 watcher
    m_watcher.waitForFinished();
}

bool RecycleBinMonitor::start(QString* error)
{
    if (isActive())
    {
        return true;
    }
    if (!ensureWindowClass())
    {
        setError(error, QStringLiteral("注册回收站监听窗口类失败"));
        return false;
    }

    HWND hwnd = CreateWindowExW(0, kWindowClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (hwnd == nullptr)
    {
        setError(error, QStringLiteral("创建回收站监听窗口失败"));
        return false;
    }
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    m_window = reinterpret_cast<quintptr>(hwnd);

    // 外壳通知：回收站虚拟文件夹下的增删改；注册失败只降级为轮询
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &pidl)))
    {
        SHChangeNotifyEntry entry{};
        entry.pidl = pidl;
        entry.fRecursive = TRUE;
        const LONG events = SHCNE_CREATE | SHCNE_DELETE | SHCNE_MKDIR | SHCNE_RMDIR |
                            SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER | SHCNE_UPDATEDIR |
                            SHCNE_UPDATEITEM | SHCNE_UPDATEIMAGE;
        m_registration = static_cast<quint32>(SHChangeNotifyRegister(
            hwnd, SHCNRF_ShellLevel | SHCNRF_InterruptLevel | SHCNRF_NewDelivery, events,
            kShellNotifyMessage, 1, &entry));
        CoTaskMemFree(pidl);
    }

    m_fallback.start();
    startQuery();
    return true;
}

void RecycleBinMonitor::stop()
{
    m_debounce.stop();
    m_fallback.stop();

    if (m_registration != 0)
    {
        SHChangeNotifyDeregister(static_cast<ULONG>(m_registration));
        m_registration = 0;
    }
    if (m_window != 0)
    {
        HWND hwnd = reinterpret_cast<HWND>(m_window);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
        m_window = 0;
    }
}

bool RecycleBinMonitor::isActive() const
{
    return m_window != 0;
}

void RecycleBinMonitor::refresh()
{
    if (isActive())
    {
        m_debounce.start();
    }
}

bool RecycleBinMonitor::isKnown() const
{
    return m_known;
}

bool RecycleBinMonitor::isFull() const
{
    return m_full;
}

void RecycleBinMonitor::startQuery()
{
    if (m_watcher.isRunning())
    {
        m_queryPending = true;
        return;
    }
    m_queryPending = false;
    m_watcher.setFuture(QtConcurrent::run(&queryRecycleBin));
}

void RecycleBinMonitor::onQueryFinished()
{
    const RecycleBinState state = m_watcher.result();
    if (state.valid)
    {
        const bool full = state.itemCount > 0;
        if (!m_known || full != m_full)
        {
            m_known = true;
            m_full = full;
            emit fullChanged(full);
        }
    }

    if (m_queryPending && isActive())
    {
        startQuery();
    }
}
}  // namespace my_dock::win
