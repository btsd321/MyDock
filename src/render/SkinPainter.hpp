/**
 * @file   SkinPainter.hpp
 * @brief  皮肤绘制层：把 SkinSpec 画成三段式背景、悬停高亮、间隔符与运行点。
 *
 * @details
 * 只依赖 Qt Gui（QPainter / QPixmap / QImage），不依赖 QWidget，也不读设置：集成层
 * 换肤后调用 setSkin()，窗口层在尺寸 / 皮肤 / DPR 变化后调用 prewarmBackground()
 * 预热，paintEvent 里只调用 paintBackground / paintHover / paintSeparator /
 * paintRunDot，方向回退与位图缓存全部收在本类内部。
 *
 * 三段式背景的合成结果按「皮肤 id × 停靠边 × 目标尺寸 × DPR」缓存成 QPixmap：
 * 命中后 paintBackground 只做一次 drawPixmap，不在绘制路径里缩放或旋转图片。
 * 缺图方向按 docs/skin-format.md §4.2 从 bottom 三段翻转 / 旋转推导（横向图片推导
 * 竖向图片），bottom 也不齐全时该方向退回圆角加颜色。
 *
 * @note
 * - 只在 GUI 线程使用：缓存是普通成员容器，没有加锁。
 * - **窗口层必须在目标尺寸、皮肤或 DPR 变化后调用 prewarmBackground()**，否则下一帧
 *   会在绘制路径里同步读图并分配全尺寸画布。paintBackground 保留未命中时的兜底合成
 *   （保证不画错），但那是异常路径，不要依赖它。
 * - 颜色绘制的实际 Alpha = round(color.alpha() * opacity / 100)；图片背景用
 *   QPainter::setOpacity 与调用方已有的透明度相乘。两条路径都 save()/restore()，
 *   不把画笔、颜色与透明度状态泄漏给调用方。
 * - 背景缓存同时受「条数 32」与「总字节 32 MiB」两个上限约束，超限整表清空。
 * - 图片加载失败按**路径**记入负缓存：同一张坏图只告警一次，也不会因尺寸变化重复读盘。
 *
 * @warning 绘制路径禁止打日志；只有图片加载失败这类一次性异常才 qCWarning。
 */

#pragma once

#include <QColor>
#include <QHash>
#include <QList>
#include <QPixmap>
#include <QRect>
#include <QSet>
#include <QSize>
#include <QString>
#include <Qt>
#include <cstddef>

#include "render/Skin.hpp"

class QPainter;

namespace my_dock::render
{
/**
 * @brief 背景位图缓存的键（POD，绘制路径上不做字符串拼接）。
 */
struct BackgroundKey
{
    QString skinId;                 ///< 皮肤标识，换肤后不会命中旧皮肤的位图
    Qt::Edge edge{Qt::BottomEdge};  ///< 停靠边，四个方向各缓存一份
    QSize size;                     ///< 目标矩形尺寸（逻辑像素）
    qint32 dprHundred{100};         ///< 量化后的设备像素比 ×100（见 quantizedDpr）

    /**
     * @brief 判断两个键是否相同。
     * @param other 另一个键。
     * @return 四个字段都相等时返回 true。
     */
    bool operator==(const BackgroundKey& other) const;
};

/**
 * @brief 把整型字段混入哈希种子。
 * @param seed 已有种子。
 * @param value 待混入的值。
 * @return 新种子。
 * @note qint32 没有关联命名空间，ADL 找不到 Qt 的 qHash 重载，所以手工混合。
 */
inline size_t mixHash(size_t seed, quint32 value)
{
    return seed ^ (static_cast<size_t>(value) + 0x9e3779b9U + (seed << 6) + (seed >> 2));
}

/**
 * @brief BackgroundKey 的哈希函数。
 * @param key 缓存键。
 * @param seed 上层混入的种子。
 * @return 组合后的哈希值。
 */
inline size_t qHash(const BackgroundKey& key, size_t seed = 0)
{
    size_t result = qHash(key.skinId, seed);
    result = mixHash(result, static_cast<quint32>(key.edge));
    result = mixHash(result, static_cast<quint32>(key.size.width()));
    result = mixHash(result, static_cast<quint32>(key.size.height()));
    return mixHash(result, static_cast<quint32>(key.dprHundred));
}

/**
 * @brief 运行点图片缓存的键（POD）。
 */
struct RunDotKey
{
    QString skinId;          ///< 皮肤标识：换肤后图片可能换一张
    QSize size;              ///< 运行点矩形尺寸（逻辑像素）
    qint32 dprHundred{100};  ///< 量化后的设备像素比 ×100

    /**
     * @brief 判断两个键是否相同。
     * @param other 另一个键。
     * @return 三个字段都相等时返回 true。
     */
    bool operator==(const RunDotKey& other) const;
};

/**
 * @brief RunDotKey 的哈希函数。
 * @param key 缓存键。
 * @param seed 上层混入的种子。
 * @return 组合后的哈希值。
 */
inline size_t qHash(const RunDotKey& key, size_t seed = 0)
{
    size_t result = qHash(key.skinId, seed);
    result = mixHash(result, static_cast<quint32>(key.size.width()));
    result = mixHash(result, static_cast<quint32>(key.size.height()));
    return mixHash(result, static_cast<quint32>(key.dprHundred));
}

/**
 * @brief 按 SkinSpec 绘制 dock 的各个部件。
 */
class SkinPainter
{
public:
    /**
     * @brief 构造一个使用默认皮肤（无图片、颜色未设置）的绘制器。
     * @note 默认皮肤的 QColor 是无效色，绘制时会被跳过；正式使用前必须 setSkin()。
     */
    SkinPainter();

    /**
     * @brief 用指定皮肤构造绘制器。
     * @param skin 皮肤描述，按值拷贝保存。
     */
    explicit SkinPainter(const SkinSpec& skin);

    /**
     * @brief 替换当前皮肤并清空全部缓存。
     * @param skin 新的皮肤描述，按值拷贝保存。
     * @note 换肤后应先调 prewarmBackground() 再绘制，避免首帧在绘制路径里合成。
     */
    void setSkin(const SkinSpec& skin);

    /**
     * @brief 取当前皮肤。
     * @return 当前皮肤的常量引用，生命周期同本对象。
     */
    const SkinSpec& skin() const;

    /**
     * @brief 只更新皮肤透明度，不清空位图缓存。
     * @param percent 0–100 的百分比，越界按边界截断。
     * @note 右键菜单调档位时用：颜色路径在绘制时按新 Alpha 换算，图片路径用
     *       setOpacity 相乘，都不依赖缓存里的位图内容。
     */
    void setOpacity(qint32 percent);

    /**
     * @brief 在绘制路径之外预先合成背景位图（换肤、尺寸或 DPR 变化后由窗口层调用）。
     * @param target dock 条矩形（逻辑像素）。
     * @param edge 停靠边，决定三段排列方向与图片回退方向。
     * @param dpr 设备像素比，按 quantizedDpr 量化后参与缓存键与合成。
     * @note 结果写进缓存；图片读不到时也会留下失败记录，后续绘制直接走颜色路径。
     */
    void prewarmBackground(const QRect& target, Qt::Edge edge, qreal dpr);

    /**
     * @brief 绘制 dock 背景：有三段图片走三段式，没有图片走圆角加颜色。
     * @param painter 目标画笔，绘制后状态不变。
     * @param target dock 条矩形（逻辑像素）；水平 dock 宽度为主轴长度、高度为厚度，
     *               竖直 dock 高度为主轴长度、宽度为厚度。
     * @param edge 停靠边，决定三段排列方向与图片回退方向。
     * @param dpr 设备像素比；参与缓存键，并与目标尺寸一起决定合成位图的物理分辨率。
     * @warning 未命中缓存时会同步合成（含读图与全尺寸画布分配）。窗口层必须按
     *          @ref prewarmBackground 的约定预热，否则该帧会在绘制路径里做 IO。
     */
    void paintBackground(QPainter& painter, const QRect& target, Qt::Edge edge, qreal dpr);

    /**
     * @brief 绘制按「量化尺寸」缓存的背景，并在主轴方向拉伸到当前目标尺寸。
     * @param painter    目标画笔，绘制后状态不变。
     * @param target     本帧 dock 条矩形（逻辑像素）。
     * @param cachedSize 预热时使用的量化尺寸；交叉轴必须与 target 相同，主轴允许差一个步长。
     * @param edge       停靠边，决定主轴是宽还是高。
     * @param dpr        设备像素比。
     * @warning 未命中缓存时同样会同步合成，窗口层必须先用 cachedSize 调 prewarmBackground()。
     *
     * @details
     * 悬停放大的 dock 条每帧宽度都不同（逐帧增长），按**精确尺寸**缓存会每帧合成一次
     * 背景位图（读 3 张图 + 全尺寸画布 + 上传），代价远超一次拉伸贴图。这里把主轴长度
     * 量化到固定步长后再预热 / 复用，绘制时按 `targetLength / cachedLength` 缩放。
     *
     * @note 只沿主轴缩放，比例 ≤ 一个量化步长（相对整条长度通常 < 5%）：两端圆角最多
     *       偏半个像素，看不出来；交叉轴绝不缩放，条厚保持逐像素准确。
     * @note 缩放走画笔的世界变换 + `drawPixmap(QPointF, pixmap)`，不用 source 矩形：
     *       后者对带 DPR 的位图是设备像素坐标，容易与逻辑坐标混用。
     */
    void paintBackgroundStretched(QPainter& painter, const QRect& target, const QSize& cachedSize,
                                  Qt::Edge edge, qreal dpr);

    /**
     * @brief 绘制悬停高亮。
     * @param painter 目标画笔，绘制后状态不变。
     * @param iconRect 图标矩形（逻辑像素）；高亮按 metrics.hoverInset 外扩。
     */
    void paintHover(QPainter& painter, const QRect& iconRect) const;

    /**
     * @brief 绘制间隔符：沿交叉轴画线（线宽取 metrics.separatorThickness），两端各内缩
     * metrics.separatorInset。
     * @param painter 目标画笔，绘制后状态不变。
     * @param iconRect 间隔符占用的图标矩形（逻辑像素）。
     * @param edge 停靠边：底 / 顶边时线是竖直的，左 / 右边时线是水平的。
     */
    void paintSeparator(QPainter& painter, const QRect& iconRect, Qt::Edge edge) const;

    /**
     * @brief 在给定矩形里绘制运行指示（圆点或图片）。
     * @param painter 目标画笔，绘制后状态不变。
     * @param dotRect 运行点矩形（逻辑像素），由 dock::DockLayout::runDotRect 算出；
     *                绘制层不推导几何位置，只在矩形内居中画圆或贴图。
     * @param dpr 设备像素比；按它把 runDot 图片预缩放成物理像素位图。
     * @warning 图片模式加载失败时退回圆点并记录一次 warning。
     */
    void paintRunDot(QPainter& painter, const QRect& dotRect, qreal dpr);

    /**
     * @brief 清空背景、运行点图片与图片失败记录。
     * @note setSkin() 会自动调用；换 DPI、换尺寸时不必手工调用（缓存键含这两项）。
     */
    void clearCache();

#ifdef MYDOCK_TESTING
    /**
     * @brief 测试专用：返回背景缓存中当前的位图列表。
     * @return 缓存的位图副本；空位图表示该键的合成失败（缺图）。
     */
    QList<QPixmap> cachedBackgroundsForTesting() const;

    /**
     * @brief 测试专用：返回累计的合成次数（每次进入合成就 +1）。
     * @return 合成次数，用于证明缓存命中时不再合成。
     */
    qint32 composeCountForTesting() const;
#endif

private:
    /**
     * @brief 三段式图片在「源空间」里的排列方向。
     */
    enum class SegmentAxis : qint32
    {
        Horizontal = 0,  ///< 主轴沿 x：左右排列，图片按原样使用
        Vertical = 1     ///< 主轴沿 y：上下排列，图片按原样使用
    };

    /**
     * @brief 由 bottom 三段推导目标方向时对位图做的变换。
     */
    enum class SegmentOrientation : qint32
    {
        None = 0,                     ///< 不变换：方向自带三段图片，或目标就是底边
        FlipVertical = 1,             ///< 垂直翻转：顶边回退
        Rotate90Clockwise = 2,        ///< 顺时针 90°：左边回退
        Rotate90CounterClockwise = 3  ///< 逆时针 90°：右边回退
    };

    /**
     * @brief 某个方向最终要用的三段图片及其排列 / 变换方式。
     */
    struct ResolvedBackground
    {
        const SkinBackground* background{nullptr};                 ///< 指向 m_skin 内部的三段配置
        SegmentAxis axis{SegmentAxis::Horizontal};                 ///< 源空间排列方向
        SegmentOrientation orientation{SegmentOrientation::None};  ///< 相对目标方向的变换

        /**
         * @brief 是否成功解析出可绘制的一段背景。
         * @return 四个方向都没有完整图片时返回 false，调用方应退回颜色绘制。
         */
        bool isValid() const
        {
            return background != nullptr;
        }
    };

    /**
     * @brief 按回退规则解析某个停靠边实际使用的三段图片。
     * @param edge 停靠边。
     * @return 解析结果；valid() 为 false 表示该方向只能按颜色绘制。
     */
    ResolvedBackground resolveBackground(Qt::Edge edge) const;

    /**
     * @brief 取背景位图：命中缓存直接返回，未命中才合成并写缓存。
     * @param target 目标矩形（逻辑像素）。
     * @param edge 停靠边。
     * @param dpr 设备像素比，内部量化后使用。
     * @return 背景位图；空位图表示该方向应按颜色绘制（无图或图片不可用）。
     */
    QPixmap backgroundPixmap(const QRect& target, Qt::Edge edge, qreal dpr);

    /**
     * @brief 合成一张目标尺寸的背景位图（不做缓存查找）。
     * @param resolved 解析好的三段来源与变换方式。
     * @param target 目标矩形（逻辑像素）。
     * @param edge 停靠边；决定主轴与厚度取目标矩形的哪一边。
     * @param dpr 已量化的设备像素比。
     * @return 已设置 devicePixelRatio 的位图；图片读不到时返回空位图。
     */
    QPixmap composePixmap(const ResolvedBackground& resolved, const QRect& target, Qt::Edge edge,
                          qreal dpr);

    /**
     * @brief 记录一张读不到的图片路径，只在首次记录时告警。
     * @param path 已解析的图片路径。
     */
    void markImageFailed(const QString& path);

    /**
     * @brief 写入背景缓存，超过条数或字节上限时先整表清空。
     * @param key 缓存键。
     * @param pixmap 合成结果；空位图表示合成失败，用于负缓存。
     */
    void storeBackground(const BackgroundKey& key, const QPixmap& pixmap);

    /**
     * @brief 取运行点图片的缩放位图（按目标矩形尺寸 × DPR 预缩放并缓存）。
     * @param logicalSize 运行点矩形尺寸（逻辑像素）。
     * @param dpr 设备像素比，内部量化后使用。
     * @return 位图；加载失败返回空位图，且只在首次失败时记录 warning。
     */
    QPixmap runDotPixmap(const QSize& logicalSize, qreal dpr);

    /**
     * @brief 按颜色绘制圆角背景（无图片皮肤与图片加载失败时的降级路径）。
     * @param painter 目标画笔，绘制后状态不变。
     * @param target 目标矩形（逻辑像素）。
     */
    void paintColorBackground(QPainter& painter, const QRect& target) const;

    /**
     * @brief 把颜色乘以皮肤 opacity。
     * @param color 皮肤里配置的颜色。
     * @return Alpha 已换算的颜色；无效色原样返回。
     */
    QColor blended(const QColor& color) const;

    /**
     * @brief 取 opacity 的 0–1 系数，用于图片合成。
     * @return qBound(0, opacity / 100, 1)。
     */
    qreal opacityFactor() const;

    SkinSpec m_skin;                                  ///< 当前皮肤，整体替换
    QHash<BackgroundKey, QPixmap> m_backgroundCache;  ///< 合成后的背景位图
    qint64 m_backgroundBytes{0};                      ///< 背景缓存占用的字节数估算
    QHash<RunDotKey, QPixmap> m_runDotImages;         ///< 运行点图片，空值表示加载失败
    QSet<QString> m_failedImages;                     ///< 确认读不到的图片路径
    qint32 m_composeCount{0};                         ///< 合成次数（仅测试断言用）
};
}  // namespace my_dock::render
