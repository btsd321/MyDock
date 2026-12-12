/**
 * @file   DockItemPainter.hpp
 * @brief  dock 条目绘制协作类：背景、图标、悬停高亮、间隔符、运行点与拖入落点提示。
 *
 * @details
 * 只负责「把一帧画出来」：条目几何来自 dock::DockLayout，配色与位图来自
 * render::SkinPainter，图标位图来自 IconWarmCache / win::IconLoader，拖入落点来自
 * DockDropController。这些依赖全部在构造时注入，本类既不创建也不拥有它们；本类自己
 * 只持有「图标预热档位」这类只属于绘制的状态。
 *
 * 每帧的可变输入（窗口矩形、悬停 / 拖动下标、本帧放大结果、逐条目运行态）由
 * `DockWindow::paintEvent()` 装进 FrameState 传进来，本类不反查窗口、不读定时器。
 *
 * @note
 * - 只在 GUI 线程使用：内部状态与缓存都没有加锁。
 * - 绘制路径不分配画布、不格式化字符串：背景位图与图标位图都由窗口在绘制之外预热
 *   （`DockWindow::warmBackgroundForFrame()` / `warmIconCache()`）。
 *
 * @warning 本类不做布局重算：静止矩形、放大变换与让位偏移都必须是调用方算好的值。
 */
#pragma once

#include <QList>
#include <QPoint>
#include <QRect>
#include <QRgb>
#include <Qt>
#include <QtGlobal>

class QPainter;

namespace my_dock::core
{
class DockModel;
}  // namespace my_dock::core

namespace my_dock::dock
{
class DockLayout;
struct MagnifyLayout;
}  // namespace my_dock::dock

namespace my_dock::render
{
class SkinManager;
class SkinPainter;
}  // namespace my_dock::render

namespace my_dock::win
{
class IconLoader;
}  // namespace my_dock::win

namespace my_dock::ui
{
class DockDropController;
class IconWarmCache;

/**
 * @brief dock 条目的绘制器：一帧内画完背景、全部条目与拖入落点提示。
 */
class DockItemPainter
{
public:
    /**
     * @brief 构造注入的依赖，全部由 DockWindow 持有，本类只保留引用。
     */
    struct Dependencies
    {
        const core::DockModel& model;            ///< 条目数据：目标、图标路径与运行点开关
        const dock::DockLayout& layout;          ///< 版面：静止矩形、方向、图标边长与运行点几何
        const render::SkinManager& skinManager;  ///< 当前皮肤：内置矢量图标的描边色
        render::SkinPainter& skinPainter;        ///< 皮肤绘制器：背景、悬停、间隔符与运行点
        IconWarmCache& iconCache;                ///< 图标位图缓存：绘制只查、不解析
        win::IconLoader& iconLoader;             ///< 图标解析器：缓存未命中时的兜底来源
        const DockDropController& drop;          ///< 拖放落点与让位偏移（只读）
    };

    /**
     * @brief 每帧的绘制输入快照。
     * @note 字段都由窗口在 `paintEvent()` 里填入；本类不写它们，也不持有窗口指针。
     * @note 运行态是**按条目快照下来的布尔值**，不是回调：绘制期间不再反查窗口状态。
     */
    struct FrameState
    {
        QRect frameRect;                ///< 本帧窗口矩形（窗口局部坐标）
        qint32 quantizedMainLength{0};  ///< 背景缓存用的主轴量化长度
        Qt::Edge edge{Qt::BottomEdge};  ///< dock 停靠边
        qreal devicePixelRatio{1.0};    ///< 本帧设备像素比，参与背景缓存键
        qsizetype itemCount{0};         ///< 条目总数
        qsizetype hoverIndex{-1};       ///< 悬停条目下标，-1 表示无悬停
        bool dragging{false};           ///< 是否正在内部拖动排序
        qsizetype pressIndex{-1};       ///< 左键按下 / 拖动中的条目下标，-1 表示无
        QPoint pressPosition;           ///< 左键按下位置（窗口局部坐标）
        qint32 dragCursorMain{-1};      ///< 拖动时光标在主轴上的位置，-1 表示无
        qint32 frameLeadingShift{0};    ///< 本帧窗口相对静止矩形沿主轴的位移
        qreal slotStride{0.0};          ///< 一格沿主轴的步进，拖入占位块定位用
        /// 逐条目的运行态快照（下标与条目一一对应，已折算「是否显示运行点」开关），
        /// 决定是否画运行指示点；关闭运行指示时全为 false
        QList<bool> runningFlags;
    };

    /**
     * @brief 构造绘制器。
     * @param dependencies 依赖集合，生命周期必须长于本对象。
     */
    explicit DockItemPainter(Dependencies dependencies);

    /**
     * @brief 画一帧：背景 → 全部条目（拖动中的那个最后画）→ 拖入落点提示。
     * @param painter 目标画笔，坐标系为窗口局部坐标；画笔状态由调用方配置。
     * @param magnify 本帧的放大结果（逐项倍率与位移），由窗口的放大内核算好。
     * @param frame 本帧的其余绘制输入快照。
     * @note 绘制顺序固定：背景在最下，拖动中的条目压在被让位的邻居之上，
     *       落点提示画在所有条目之上。
     */
    void paint(QPainter& painter, const dock::MagnifyLayout& magnify, const FrameState& frame);

    /**
     * @brief 为每个条目预热悬停放大常用的尺寸档位。
     * @param devicePixelRatio 当前设备像素比；档位变化时先清掉旧像素比的位图。
     * @note 只在绘制之外调用（几何 / 条目 / 皮肤变化后），保证绘制路径大多只做缓存查找。
     * @note 档位按 `dock::warmIconSizes` 等步长抽样、档位数有上限（不是逐像素铺满整个放大
     *       区间）：覆盖不到的中间尺寸首次悬停时按需解析一次并写入缓存。
     * @note 已缓存的档位再次调用只是一次哈希查找；档位范围与描边色变化时会裁剪或清空缓存。
     */
    void warmIconCache(qreal devicePixelRatio);

private:
    /**
     * @brief 画背景：按量化尺寸取缓存位图，主轴方向拉伸到本帧长度。
     * @param painter 目标画笔。
     * @param frame 本帧的绘制输入快照。
     */
    void paintBackground(QPainter& painter, const FrameState& frame);

    /**
     * @brief 画单个条目：间隔符、悬停高亮、图标位图与运行指示点。
     * @param painter 目标画笔。
     * @param index 条目下标。
     * @param magnify 本帧放大结果，提供该条目的倍率与位移。
     * @param frame 本帧的绘制输入快照。
     * @note 只做一次 magnifiedItemRect 变换，不重算布局。
     */
    void drawItem(QPainter& painter, qsizetype index, const dock::MagnifyLayout& magnify,
                  const FrameState& frame);

    /**
     * @brief 画外部拖入的落点提示：插入位占位块与容器落点角标。
     * @param painter 目标画笔。
     * @param frame 本帧的绘制输入快照。
     */
    void paintDropIndicator(QPainter& painter, const FrameState& frame);

    const core::DockModel& m_model;            ///< 条目数据（不拥有）
    const dock::DockLayout& m_layout;          ///< 当前版面（不拥有）
    const render::SkinManager& m_skinManager;  ///< 当前皮肤来源（不拥有）
    render::SkinPainter& m_skinPainter;        ///< 皮肤绘制器（不拥有）
    IconWarmCache& m_iconCache;                ///< 图标位图缓存（不拥有）
    win::IconLoader& m_iconLoader;             ///< 图标解析器（不拥有）
    const DockDropController& m_drop;          ///< 拖放落点与让位偏移（不拥有）
    qint32 m_warmedMinSize{-1};                ///< 上一次预热的图标尺寸下界（范围变化时裁剪缓存）
    qint32 m_warmedMaxSize{-1};                ///< 上一次预热的图标尺寸上界（范围变化时裁剪缓存）
    QRgb m_lastIconTint{0};                    ///< 上一次预热使用的图标描边色（换文字色时清缓存）
};
}  // namespace my_dock::ui
