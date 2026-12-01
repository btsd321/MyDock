/**
 * @file   ComApartment.cpp
 * @brief  COM 套间初始化守卫的实现。
 *
 * @details 只调用 `CoInitializeEx` / `CoUninitialize`，链接项 `ole32` 由 my_dock_win 统一提供。
 */

#include "win/common/ComApartment.hpp"

// clang-format off
// windows.h 必须先于 objbase.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
// clang-format on

namespace my_dock::win
{
static_assert(sizeof(HRESULT) == sizeof(qint32), "HRESULT 必须是 32 位");

ComApartment::ComApartment(Model model)
{
    const DWORD flags = (model == Model::MultiThreaded)
                            ? static_cast<DWORD>(COINIT_MULTITHREADED)
                            : static_cast<DWORD>(COINIT_APARTMENTTHREADED);
    const HRESULT result = ::CoInitializeEx(nullptr, flags);
    m_result = static_cast<qint32>(result);
    // S_OK 与 S_FALSE 都要配对一次 CoUninitialize
    m_owned = SUCCEEDED(result);
}

ComApartment::~ComApartment()
{
    if (m_owned)
    {
        ::CoUninitialize();
    }
}

bool ComApartment::initialized() const
{
    return m_owned;
}

bool ComApartment::usable() const
{
    // 只认本次请求的套间模型：RPC_E_CHANGED_MODE 说明线程已按另一种模型初始化，
    // 对依赖套间亲和性的调用（Shell 的 IShellWindows / IFolderView2 等）不可用，
    // 报成功会让调用方在错误的套间里驱动这些对象
    return m_owned;
}

qint32 ComApartment::result() const
{
    return m_result;
}
}  // namespace my_dock::win
