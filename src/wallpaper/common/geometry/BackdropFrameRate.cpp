/**
 * @file   BackdropFrameRate.cpp
 * @brief  BackdropFrameRate 的实现：刷新率整数分之一的帧率选择。
 */
#include <cmath>

#include "wallpaper/common/geometry/BackdropFrameRate.hpp"
#include "wallpaper/common/types/WallpaperTypes.hpp"

namespace my_dock::wallpaper
{
namespace
{
/// 判定「整除」的容差（单位：刷新周期）：驱动上报常带小数（59.94 / 119.88），
/// 容差取 1% 个周期 —— 既接纳小数刷新率，又能挡住 144/29=4.966 这种几十帧就错开一拍的组合。
constexpr qreal kPeriodsEpsilon = 0.01;
}  // namespace

qint32 chooseBackdropFps(qint32 maxFps, qreal refreshHz)
{
    const qint32 limit = qMax<qint32>(1, maxFps);
    // 未知（<= 1）与非有限值都按「没有刷新率信息」处理，避免把 inf 转成 int
    if (!std::isfinite(refreshHz) || !(refreshHz > 1.0) || refreshHz > kMaxDisplayRefreshHz)
    {
        return limit;
    }

    // 从「每个视频帧占几个刷新周期」由小到大找：周期数越少帧率越高。
    // 判据放在「周期数」而不是「频率」上：119.88Hz 上 60fps 是 1.998 个周期，仍算整数比；
    // 144Hz 上 29fps 是 4.966 个周期，差 0.7%，几十帧就会错开一整拍，不能算。
    qint32 best = 0;
    for (qint32 periods = 1; periods <= static_cast<qint32>(refreshHz); ++periods)
    {
        const qreal candidate = refreshHz / static_cast<qreal>(periods);
        if (candidate > static_cast<qreal>(limit) + 0.5)
        {
            continue;
        }
        const qint32 fps = qRound(candidate);
        // 取整后仍不能超过用户上限（例如 limit=100、refresh=100.5 时不得返回 101）
        if (fps < 1 || fps > limit)
        {
            continue;
        }
        const qreal exactPeriods = refreshHz / static_cast<qreal>(fps);
        if (qAbs(exactPeriods - static_cast<qreal>(periods)) > kPeriodsEpsilon)
        {
            continue;
        }
        best = fps;
        break;
    }
    if (best <= 0)
    {
        // 刷新率低到连一帧都排不下（或全部被上限卡掉）：保持上限
        return limit;
    }
    if (best < kMinBackdropFps)
    {
        // 整除但帧率太低：宁可轻微不整除，也不要画面明显变慢
        return limit;
    }
    return best;
}

qint32 refreshPeriodsFor(qint32 fps, qreal refreshHz)
{
    if (!std::isfinite(refreshHz) || !(refreshHz > 1.0) || refreshHz > kMaxDisplayRefreshHz ||
        fps <= 0)
    {
        return 0;
    }
    const qreal periods = refreshHz / static_cast<qreal>(fps);
    const qreal rounded = qRound(periods);
    if (rounded < 1.0 || qAbs(periods - rounded) > kPeriodsEpsilon)
    {
        return 0;
    }
    return static_cast<qint32>(rounded);
}
}  // namespace my_dock::wallpaper
