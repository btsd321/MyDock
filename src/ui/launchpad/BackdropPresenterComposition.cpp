/**
 * @file   BackdropPresenterComposition.cpp
 * @brief  启动台背景的合成器节拍与取帧：帧就绪回调、轮询、合成 tick 与 vsync 节奏。
 *
 * @note 与 `BackdropPresenter.cpp` 同属同一个窗口协作对象，按子职责分文件；对象状态仍由
 *       BackdropPresenter 持有，这里只放方法实现。
 */
#include <QDir>
#include <QFile>
#include <QLoggingCategory>
#include <QScreen>
#include <QWidget>
#include <optional>
#include <utility>
#include <variant>

#include "ui/launchpad/BackdropPresenter.hpp"
#include "wallpaper/common/geometry/BackdropFrameRate.hpp"
#include "win/system/DesktopWallpaper.hpp"
#include "win/system/WallpaperEngineProbe.hpp"

namespace my_dock::ui
{
Q_DECLARE_LOGGING_CATEGORY(lcBackdrop)

void BackdropPresenter::attachFrameReadyCallback()
{
    if (m_player == nullptr)
    {
        return;
    }
    // 窗口呈现方式：句柄到了就打开共享纹理，每帧把下标交给呈现层
    m_player->setTextureHandlesCallback(
        [this](QSize frameSize, const QStringList& handles, qint32 generation)
        {
            m_compositorGeneration = generation;
            if (!m_compositor.setHandles(frameSize, handles))
            {
                qCWarning(lcBackdrop) << "shared texture handles rejected, staying on pixels";
                return;
            }
            m_compositor.setOpacity(m_compositorOpacity);
        });
    m_player->setFrameTextureCallback(
        [this](qint32 index, qint32 generation)
        {
            if (generation != m_compositorGeneration)
            {
                // 环重建过：旧句柄已失效，等新的 textureHandles 事件
                return;
            }
            m_compositor.setFrame(index);
        });
    m_player->setFrameReadyCallback(
        [this]()
        {
            // 合成节拍在跑时，重绘只由 vsync 驱动：收到新帧只更新「最新帧」，不在任意相位重绘，
            // 否则一帧里画两次、下一帧一次都不画，屏上时长又乱了
            if (m_compositionTicker.isRunning())
            {
                return;
            }
            // 队列化取帧：不在播放器自己的回调栈里取帧 / 重绘 —— 取帧时若判定播放器失败会
            // 销毁播放器，而此刻正停在它的 std::function 里；队列化顺带把同一批到达的多条
            // 唤醒合并成一次
            if (m_frameTakePending)
            {
                return;
            }
            m_frameTakePending = true;
            const bool queued = QMetaObject::invokeMethod(
                this,
                [this]()
                {
                    m_frameTakePending = false;
                    pollFrame();
                },
                Qt::QueuedConnection);
            if (!queued)
            {
                // 投递失败（接收者没有事件分发器）：立刻复位，别把后续通知一起吞掉
                m_frameTakePending = false;
            }
        });
}

void BackdropPresenter::pollFrame()
{
    if (m_player == nullptr)
    {
        m_framePollTimer.stop();
        return;
    }
    QString error;
    if (m_player->hasFailed(&error))
    {
        // 播放中失败（辅助进程放弃、解码 / 渲染致命错误）：同一来源不再重试，回退到系统壁纸
        qCWarning(lcBackdrop).noquote() << "dynamic backdrop failed:" << error;
        m_failedDynamicKey = m_playerKey;
        stopDynamicBackdrop();
        const launcher::LaunchPadSettings settings = currentSettings();
        refreshStaticBackdrop(
            m_probes.systemWallpaperPath ? m_probes.systemWallpaperPath() : QString(),
            qBound<qint32>(launcher::kMinBackgroundBlur, settings.backgroundBlur,
                           launcher::kMaxBackgroundBlur));
        if (m_callbacks.applyWindowBlur != nullptr)
        {
            m_callbacks.applyWindowBlur();
        }
        if (m_callbacks.repaint != nullptr)
        {
            m_callbacks.repaint();
        }
        return;
    }
    // 入场动画期间只接收第一帧：整屏换帧会和逐列滑入争同一帧的绘制时间
    const bool opening = m_callbacks.openingAnimation != nullptr && m_callbacks.openingAnimation();
    if (opening && !m_backdropFrame.isNull())
    {
        return;
    }
    std::optional<QImage> frame = m_player->takeFrame();
    if (!frame.has_value())
    {
        return;
    }
    const bool first = m_backdropFrame.isNull();
    m_backdropFrame = std::move(*frame);
    if (first && m_callbacks.applyWindowBlur != nullptr)
    {
        // 有了可用帧：系统模糊兜底不再需要
        m_callbacks.applyWindowBlur();
    }
    if (m_callbacks.repaint != nullptr)
    {
        m_callbacks.repaint();
    }
}

/**
 * @brief 一次桌面合成完成：按「每 N 个刷新周期换一帧」重绘。
 *
 * 隐藏后可能还有一拍 tick 已经在队列里（停止节拍时正在投递），所以这里必须再看一次可见性，
 * 否则会在不可见窗口上取帧与重绘 —— 与 pausePlayback() 的约定相反。
 */
void BackdropPresenter::onCompositionTick()
{
    if (m_player == nullptr || m_refreshPeriods <= 0)
    {
        return;
    }
    if (m_callbacks.isVisible != nullptr && !m_callbacks.isVisible())
    {
        return;
    }
    // 节拍已经在工作线程里按真实合成次数节流（每 N 个合成一次），这里直接重绘：
    // 取最新一帧，内容没更新时画面保持不变，帧在屏时长仍恒定
    pollFrame();
}

/**
 * @brief 合成节拍不可用（DwmFlush 失败或合成未被驱动）时的回退。
 *
 * 关掉节拍、清掉周期数，并把「帧就绪 → 重绘」需要的兜底轮询恢复起来。
 */
void BackdropPresenter::onCompositionUnavailable()
{
    qCInfo(lcBackdrop) << "vsync pacing unavailable, falling back to frame-ready repaint";
    m_refreshPeriods = 0;
    m_compositionTicker.stop();
    // 回退路径靠 frameReady 重绘，兜底轮询必须一起回来（否则丢一次唤醒就冻住一帧）
    if (m_player != nullptr && (m_callbacks.isVisible == nullptr || m_callbacks.isVisible()))
    {
        m_framePollTimer.start();
    }
}

/**
 * @brief 按当前刷新率与帧率决定是否启用合成节拍。
 *
 * 播放器可能晚于窗口创建（窗口 show 时还没有播放器），所以启动播放与创建播放器两处都要调用，
 * 帧率设置变化时也用它重新对齐。节拍可用时停掉兜底轮询（它会在任意相位补画），
 * 不可用时反过来把兜底轮询恢复起来；窗口不可见时不起节拍。
 */
void BackdropPresenter::syncVsyncPacing()
{
#if defined(MYDOCK_TESTING)
    // 用例跑在无头 / 最小平台上，没有真实的桌面合成（DwmFlush 只在真实桌面生效）：
    // 始终走「事件驱动 + 兜底轮询」，保证 hide/show、入场动画等行为可断言
    constexpr bool kVsyncPacingAvailable = false;
#else
    constexpr bool kVsyncPacingAvailable = true;
#endif  // MYDOCK_TESTING

    // 按刷新率决定是否启用合成节拍；刷新率未知时不启节拍，重绘由 frameReady + 兜底轮询驱动
    const qreal refreshHz =
        kVsyncPacingAvailable && m_callbacks.refreshHz != nullptr ? m_callbacks.refreshHz() : 0.0;
    const qint32 effectiveFps = wallpaper::chooseBackdropFps(m_maxFps, refreshHz);
    m_refreshPeriods = wallpaper::refreshPeriodsFor(effectiveFps, refreshHz);
    qCInfo(lcBackdrop).noquote() << "[vsync] refreshHz=" << refreshHz << "maxFps=" << m_maxFps
                                 << "effectiveFps=" << effectiveFps
                                 << "periods=" << m_refreshPeriods;
    if (m_player == nullptr || m_refreshPeriods <= 0)
    {
        m_compositionTicker.stop();
        // 与 onCompositionUnavailable() 一致：退回「收到新帧就重绘」时兜底轮询必须一起回来，
        // 否则丢一次唤醒就冻住一帧
        if (m_player != nullptr && (m_callbacks.isVisible == nullptr || m_callbacks.isVisible()))
        {
            m_framePollTimer.start();
        }
        return;
    }
    // 隐藏时不起节拍：否则线程照常按周期投递 tick，onCompositionTick() 又一个个丢掉，
    // 白白唤醒 GUI 线程
    if (m_callbacks.isVisible != nullptr && !m_callbacks.isVisible())
    {
        m_compositionTicker.stop();
        return;
    }
    // 合成节拍在跑时不需要兜底轮询：它会以任意相位补一次重绘，把恒定的帧时长打乱
    m_framePollTimer.stop();
    // 每 N 个真实合成换一帧（N = 刷新率 / 帧率的整数比）
    m_compositionTicker.start(m_refreshPeriods);
}
}  // namespace my_dock::ui
