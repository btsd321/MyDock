/**
 * @file   ComApartment.hpp
 * @brief  当前线程 COM 套间初始化的作用域守卫。
 *
 * @details
 * 构造时按指定套间模型调用 `CoInitializeEx`，析构时按需配对 `CoUninitialize`：
 * - `S_OK`（本线程首次初始化）与 `S_FALSE`（本线程已按同一模型初始化过）都算成功，
 *   两者都必须配对一次 `CoUninitialize`；
 * - `RPC_E_CHANGED_MODE`（本线程已按另一种模型初始化）不配对反初始化，也不能当成
 *   本次请求的模型可用：`initialized()` 与 `usable()` 都返回 false，调用方据此报错。
 *
 * @note 头文件只用 Qt 类型，HRESULT 以 `qint32` 透出（二者都是 32 位有符号整数），
 *       使用方不必为它 include `windows.h`。
 *
 * @warning 守卫只管当前线程，不可跨线程移动或拷贝。
 */

#pragma once

#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief COM 套间初始化守卫。
 */
class ComApartment final
{
public:
    /**
     * @brief 套间模型。
     */
    enum class Model : qint32
    {
        SingleThreaded = 0,  ///< 单线程套间（`COINIT_APARTMENTTHREADED`）
        MultiThreaded = 1    ///< 多线程套间（`COINIT_MULTITHREADED`）
    };

    /**
     * @brief 按指定模型初始化当前线程的 COM。
     * @param model 套间模型。
     */
    explicit ComApartment(Model model);

    /// @brief 初始化成功时配对 `CoUninitialize`。
    ~ComApartment();

    Q_DISABLE_COPY(ComApartment)

    /**
     * @brief 本对象是否完成了初始化（需要配对反初始化）。
     * @return `CoInitializeEx` 返回 `S_OK` 或 `S_FALSE` 时为 true。
     */
    bool initialized() const;

    /**
     * @brief 当前线程的 COM 是否按请求的套间模型可用。
     * @return `CoInitializeEx` 返回 `S_OK` 或 `S_FALSE` 时为 true；`RPC_E_CHANGED_MODE`
     *         （线程是另一种模型）与其它失败都返回 false。
     * @note 本类不查询线程的实际套间类型，只按本次 `CoInitializeEx` 的结果判断。
     */
    bool usable() const;

    /**
     * @brief 初始化调用的原始返回值。
     * @return `CoInitializeEx` 的 HRESULT。
     */
    qint32 result() const;

private:
    qint32 m_result{0};   ///< `CoInitializeEx` 的返回值
    bool m_owned{false};  ///< 是否由本对象完成初始化（需要配对反初始化）
};
}  // namespace my_dock::win
