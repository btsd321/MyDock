/**
 * @file   BackdropPresenter.hpp
 * @brief  启动台背景的取景协作者：静态图片位图、动态壁纸播放器与帧轮询。
 *
 * @details
 * 从 `LaunchPadWindow` 抽出来的背景管线：来源解析（系统壁纸 / 纯色 / 当前壁纸 / 指定图片）、
 * 静态位图生成与缓存（`LaunchPadBackdrop`）、动态播放器的启动 / 暂停 / 失败回退、帧轮询。
 * 窗口只负责把「多大、几个像素、要不要模糊、是否入场中」告诉它，并接收 `repaint()` 回调。
 *
 * @note 数据层与播放器都不依赖 QWidget；窗口通过 Callbacks 注入尺寸、设置与重绘动作，
 *       因此这个类可以在无窗口用例里单独驱动（帧轮询与失败回退都不需要真实窗口）。
 */
#pragma once

#include <QColor>
#include <QImage>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>
#include <functional>
#include <memory>

#include "launcher/LaunchPadModel.hpp"
#include "ui/launchpad/BackdropCompositor.hpp"
#include "ui/launchpad/BackdropFrameLayer.hpp"
#include "ui/launchpad/CompositionTicker.hpp"
#include "ui/launchpad/LaunchPadBackdrop.hpp"
#include "wallpaper/BackdropPlayer.hpp"
#include "wallpaper/BackdropResolver.hpp"
#include "wallpaper/WallpaperTypes.hpp"

namespace my_dock::ui
{
/**
 * @brief 启动台背景的取景与播放。
 */
class BackdropPresenter final : public QObject
{
    Q_OBJECT

public:
    /// @brief 播放器创建函数（上层控制器在这里接入壁纸辅助进程）。
    using PlayerFactory = std::function<wallpaper::BackdropPlayerPtr(
        const wallpaper::WallpaperDescriptor& descriptor)>;

    /// @brief 窗口注入的上下文回调。
    struct Callbacks
    {
        std::function<QSize()> logicalSize;                     ///< 背景位图的目标逻辑尺寸
        std::function<qreal()> devicePixelRatio;                ///< 目标像素比
        std::function<launcher::LaunchPadSettings()> settings;  ///< 当前设置（返回副本）
        std::function<bool()> openingAnimation;                 ///< 是否正在播放入场动画
        std::function<void()> repaint;                          ///< 请求窗口重绘
        std::function<void()> applyWindowBlur;                  ///< 让窗口刷新系统模糊兜底
        std::function<qint32()> monitorIndex;                   ///< 窗口所在显示器下标
        std::function<bool()> isVisible;                        ///< 窗口是否可见（决定是否轮询）
        std::function<qreal()> refreshHz;                       ///< 窗口所在显示器的刷新率（Hz）
    };

    /**
     * @brief 构造取景器：装配帧轮询定时器。
     * @param parent 父对象。
     */
    explicit BackdropPresenter(QObject* parent = nullptr);

    ~BackdropPresenter() override;

    /**
     * @brief 注入窗口上下文回调（构造后设置一次）。
     * @param callbacks 回调集合。
     */
    void setCallbacks(Callbacks callbacks);

    /**
     * @brief 把「窗口内 GPU 背景层」挂到取景器上（窗口呈现方式下才需要）。
     * @param layer 实现 BackdropFrameLayer 的控件；空表示不交付共享纹理。
     * @note 设置后共享纹理句柄与帧事件都交给它，不再走 DComp 合成器。
     */
    void setFrameLayer(BackdropFrameLayer* layer);

    /// @brief 窗口内 GPU 背景层当前是否已有可采样的视频纹理。
    bool windowLayerHasVideo() const;

    /**
     * @brief 把合成器绑到平台插件交出的 DComp visual（窗口呈现方式下才需要）。
     * @param visual `IDCompositionVisual*`：UI visual 之下的背景层。
     * @param d3dDevice `ID3D11Device*`：插件用来建交换链的同一台设备。
     * @param compositionDevice `IDCompositionDevice*`：提交变更要用。
     * @return 合成器可用返回 true。
     * @note 失败时调用方应回退到像素路径。
     */
    bool attachCompositor(void* visual, void* d3dDevice, void* compositionDevice);

    /// @brief 合成器是否已可用（句柄已交付且交换链建好）。
    bool isCompositorReady() const;

    /// @brief 设置背景整体不透明度（窗口呈现方式映射到 visual alpha）。
    void setBackdropOpacity(qreal opacity);

    /**
     * @brief 设置播放器创建函数。
     * @param factory 创建函数；为空表示不支持动态背景，只回退静态壁纸。
     * @note 设置后清空失败键：允许重新尝试之前失败过的来源。
     */
    void setPlayerFactory(PlayerFactory factory);

    /**
     * @brief 指定是否用「窗口内 GPU 合成」交付视频帧。
     * @param prefer true 表示下发给宿主的 spec 用 `Window` 呈现方式。
     */
    void setPreferWindowPresentation(bool prefer);

    /**
     * @brief 设置动态背景帧率上限。
     * @param maxFps 帧率上限；会被夹到 1 以上。
     * @note 帧率随 spec 下发给宿主，同时重算 dock 侧的呈现节拍（每 N 个刷新周期换一帧）。
     *       取帧有两条路径：合成节拍可用时由节拍驱动（`frameReady` 只更新最新帧），
     *       不可用时退回「收到 `frameReady` 就重绘 + 250ms 兜底轮询」。
     */
    void setMaxFps(qint32 maxFps);

    /// @brief 兜底轮询定时器是否在运行（测试读）。
    bool framePollActive() const;

    /// @brief 当前帧率上限。
    qint32 maxFps() const;

    /**
     * @brief 按当前设置重新解析来源并准备背景（纯色 / 静态位图 / 动态播放）。
     */
    void reload();

    /**
     * @brief 从播放器取一帧（帧就绪回调的槽，也用作 250ms 兜底轮询的槽）。
     * @note 没有新帧、或入场动画期间已有首帧时为空操作。
     */
    void pollFrame();

    /// @brief 把「帧就绪」回调挂到当前播放器上（暂停时摘掉，恢复时重挂）。
    void attachFrameReadyCallback();

    /// @brief 一次桌面合成完成：按「每 N 个刷新周期换一帧」的节拍重绘。
    void onCompositionTick();

    /// @brief 合成节拍不可用：改为「收到新帧就重绘 + 250ms 兜底轮询」。
    void onCompositionUnavailable();

    /// @brief 按当前刷新率与帧率决定是否启用合成节拍（播放器可能晚于窗口创建）。
    void syncVsyncPacing();

    /// @brief 窗口显示：恢复播放器与帧就绪回调，并按当前刷新率启用合成节拍。
    void startPlayback();

    /// @brief 窗口隐藏：暂停播放器、停掉合成节拍与兜底轮询。
    void pausePlayback();

    /// @brief 彻底停止播放并清掉动态帧（保留静态位图）。
    void stop();

    /// @brief 当前纯色背景；不是纯色来源时返回无效颜色。
    QColor solidColor() const;

    /// @brief 当前动态帧；没有时为空图。
    QImage frame() const;

    /// @brief 静态背景位图（缓存规则见 LaunchPadBackdrop）。
    const LaunchPadBackdrop& staticBackdrop() const;

    /// @brief 是否有运行中的播放器。
    bool hasPlayer() const;

    /// @brief 当前播放器对应的来源键；没有播放器时为空。
    QString playerKey() const;

    /// @brief 背景位图真正重新生成过的次数（仅测试目标读取）。
    qint32 reloadCount() const;

    /// @brief 探测函数集合（用例可注入，替换本机 Wallpaper Engine 探测）。
    wallpaper::BackdropProbes& probes();

private:
    /// @brief 刷新静态位图（路径为空时清空）。
    void refreshStaticBackdrop(const QString& path, qint32 blur);
    /// @brief 启动动态播放器；失败返回 false。
    bool startDynamicBackdrop(const wallpaper::WallpaperDescriptor& descriptor, const QString& key,
                              qint32 blur);
    /// @brief 停止动态播放器并清掉当前帧。
    void stopDynamicBackdrop();
    /// @brief 生成播放参数。
    wallpaper::PlaybackSpec playbackSpec(qint32 blur) const;
    /// @brief 取当前设置副本。
    launcher::LaunchPadSettings currentSettings() const;

    Callbacks m_callbacks;                      ///< 窗口上下文
    LaunchPadBackdrop m_backdrop;               ///< 静态背景位图与缓存键
    QColor m_solidBackdrop;                     ///< 纯色背景
    PlayerFactory m_playerFactory;              ///< 播放器创建函数（可空）
    wallpaper::BackdropPlayerPtr m_player;      ///< 动态播放器
    BackdropCompositor m_compositor;            ///< 窗口呈现方式下的背景合成器
    BackdropFrameLayer* m_frameLayer{nullptr};  ///< 窗口内 GPU 背景层（可空）
    bool m_windowLayerHadVideo{false};          ///< 帧层是否已经有过可采样的纹理
    bool m_preferWindowPresentation{false};     ///< 是否要求宿主按共享纹理环交付
    qint32 m_compositorGeneration{-1};          ///< 当前句柄对应的环代号
    qreal m_compositorOpacity{1.0};             ///< 背景整体不透明度
    QString m_playerKey;                        ///< 当前播放器对应来源的身份键
    QString m_failedDynamicKey;                 ///< 播放失败过的来源键
    QImage m_backdropFrame;                     ///< 最近一帧动态画面
    QTimer m_framePollTimer;                    ///< 兜底轮询（事件丢失时补取）
    CompositionTicker m_compositionTicker;      ///< 桌面合成节拍（vsync 对齐）
    qint32 m_refreshPeriods{0};                 ///< 每帧占几个刷新周期（0 = 不按 vsync 走）
    bool m_frameTakePending{false};             ///< 是否已排入一次队列化的取帧
    wallpaper::BackdropProbes m_probes;         ///< 壁纸探测函数
    qint32 m_maxFps{wallpaper::kDefaultBackdropMaxFps};  ///< 帧率上限
    qint32 m_reloadCount{0};                             ///< 位图重新生成次数（测试读）
};
}  // namespace my_dock::ui
