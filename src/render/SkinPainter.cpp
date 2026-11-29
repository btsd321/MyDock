/**
 * @file   SkinPainter.cpp
 * @brief  皮肤绘制层实现：三段式背景合成、方向回退、位图缓存与各部件绘制。
 *
 * @details
 * 合成分三步：按目标边算出「源空间」（主轴沿 x 或 y，交叉轴恒为 dock 条厚度）、
 * 把三段画进源空间画布（中段按 fill 拉伸或平铺）、用显式写死系数的世界变换映射到
 * 目标设备像素。世界变换直接写成 QTransform 的六个系数，不依赖乘法结合顺序，
 * 也不依赖 QImage 是否自动应用 devicePixelRatio：DPR 显式写进矩阵。
 *
 * @note 读图失败按**路径**记入 m_failedImages：同一张坏图只告警一次，换尺寸也不重读；
 *       合成只发生在缓存未命中（prewarmBackground 或兜底路径），绘制时只剩一次贴图。
 */
#include <QBrush>
#include <QFileInfo>
#include <QImage>
#include <QLoggingCategory>
#include <QPainter>
#include <QPainterPath>
#include <QPair>
#include <QPen>
#include <QPixmap>
#include <QTransform>
#include <QtMath>
#include <cmath>

#include "render/SkinPainter.hpp"

Q_LOGGING_CATEGORY(lcSkinPainter, "mydock.skinpainter")

namespace my_dock::render
{
namespace
{
/// 背景位图缓存条目上限：超过后整表清空，与启动台图标缓存同一策略。
constexpr qsizetype kBackgroundCacheLimit = 32;
/// 背景位图缓存总字节上限（4 字节 / 像素估算），防止 4K 宽 dock 撑爆内存。
constexpr qint64 kMaxBackgroundCacheBytes = 32LL * 1024 * 1024;
/// 运行点图片缓存条目上限。
constexpr qsizetype kRunDotCacheLimit = 32;
/// 中段平铺的最小步长（逻辑像素）：步长过小时按拉伸处理，避免零宽度的重复绘制。
constexpr qreal kMinTileStep = 0.5;
/// 三段式图片统一转成的不透明/预乘格式：绘制快，且翻转与旋转可以逐像素搬运。
constexpr QImage::Format kSegmentFormat = QImage::Format_ARGB32_Premultiplied;

/**
 * @brief 把设备像素比量化到百分之一档位（缓存键与合成必须用同一个值）。
 * @param dpr 原始设备像素比。
 * @return 量化后的比率；非正数按 1.0 处理，避免合成出 0 尺寸位图。
 */
qreal quantizedDpr(qreal dpr)
{
    const qreal quantized = static_cast<qreal>(qRound(dpr * 100.0)) / 100.0;
    return quantized > 0.0 ? quantized : 1.0;
}

/**
 * @brief 读取一张三段式背景图片并统一成预乘格式。
 * @param path 已解析的图片路径。
 * @return 图像；路径为空或加载失败时返回空图像。
 */
QImage loadSegmentImage(const QString& path)
{
    QImage image;
    if (path.isEmpty() || !image.load(path))
    {
        return QImage();
    }
    return image.convertToFormat(kSegmentFormat);
}

/**
 * @brief 取图片在主轴方向上的长度（端口图片按自身长度放置，交叉轴才拉伸）。
 * @param image 已加载的图片。
 * @param alongY 主轴是否为竖直方向。
 * @return 逻辑像素长度：竖直时取高度，水平时取宽度。
 */
qreal segmentExtent(const QImage& image, bool alongY)
{
    const QSizeF logical = image.deviceIndependentSize();
    return alongY ? logical.height() : logical.width();
}

/**
 * @brief 把一张段落图片画进源空间的主轴区间（交叉轴拉伸到 thickness）。
 * @param painter 已设置 worldTransform 的画笔，坐标是源空间逻辑像素。
 * @param image 段落图片。
 * @param start 主轴起点。
 * @param length 主轴长度。
 * @param alongY 主轴是否为竖直方向。
 * @param thickness 交叉轴长度（dock 条厚度）。
 */
void drawSegment(QPainter& painter, const QImage& image, qreal start, qreal length, bool alongY,
                 qreal thickness)
{
    if (length <= 0.0 || thickness <= 0.0 || image.isNull())
    {
        return;
    }
    const QRectF destination =
        alongY ? QRectF(0.0, start, thickness, length) : QRectF(start, 0.0, length, thickness);
    painter.drawImage(destination, image, QRectF(image.rect()));
}

/**
 * @brief 把中段图片按自身主轴长度平铺填满区间，超出部分裁掉。
 * @param painter 已设置 worldTransform 的画笔，坐标是源空间逻辑像素。
 * @param image 中段图片；start / length / alongY / thickness 含义同 drawSegment。
 */
void drawTiledSegment(QPainter& painter, const QImage& image, qreal start, qreal length,
                      bool alongY, qreal thickness)
{
    const qreal step = segmentExtent(image, alongY);
    if (step < kMinTileStep)
    {
        drawSegment(painter, image, start, length, alongY, thickness);
        return;
    }
    // 用裁剪代替「只画可见部分」：最后一块可能被切掉一部分，正是平铺应有的效果
    const QRectF clip =
        alongY ? QRectF(0.0, start, thickness, length) : QRectF(start, 0.0, length, thickness);
    painter.save();
    painter.setClipRect(clip, Qt::IntersectClip);
    // 迭代次数按「区间长度 / 步长」一次算出，再用整数下标求位置：
    // 用 qreal 计数器累加会在长 dock 上累积舍入误差，末块位置可能偏出一像素
    const qsizetype tileCount = static_cast<qsizetype>(std::ceil(length / step));
    for (qsizetype tile = 0; tile < tileCount; ++tile)
    {
        const qreal position = start + static_cast<qreal>(tile) * step;
        drawSegment(painter, image, position, step, alongY, thickness);
    }
    painter.restore();
}
}  // namespace

bool BackgroundKey::operator==(const BackgroundKey& other) const
{
    return skinId == other.skinId && edge == other.edge && size == other.size &&
           dprHundred == other.dprHundred;
}

bool RunDotKey::operator==(const RunDotKey& other) const
{
    return skinId == other.skinId && size == other.size && dprHundred == other.dprHundred;
}

SkinPainter::SkinPainter() = default;

SkinPainter::SkinPainter(const SkinSpec& skin) : m_skin(skin)
{
}

void SkinPainter::setSkin(const SkinSpec& skin)
{
    m_skin = skin;
    clearCache();
}

const SkinSpec& SkinPainter::skin() const
{
    return m_skin;
}

void SkinPainter::setOpacity(qint32 percent)
{
    // 只改透明度：颜色路径按新 Alpha 现算，图片路径用 setOpacity 相乘，都不需要重建位图
    m_skin.opacity = qBound<qint32>(0, percent, 100);
}

void SkinPainter::clearCache()
{
    m_backgroundCache.clear();
    m_backgroundBytes = 0;
    m_runDotImages.clear();
    m_failedImages.clear();
}

#ifdef MYDOCK_TESTING
QList<QPixmap> SkinPainter::cachedBackgroundsForTesting() const
{
    return m_backgroundCache.values();
}
qint32 SkinPainter::composeCountForTesting() const
{
    return m_composeCount;
}
#endif

void SkinPainter::prewarmBackground(const QRect& target, Qt::Edge edge, qreal dpr)
{
    if (target.isEmpty())
    {
        return;
    }
    // 只做查缓存 / 合成 / 写缓存，不碰画笔：绘制路径随后直接命中
    backgroundPixmap(target, edge, dpr);
}

void SkinPainter::paintBackground(QPainter& painter, const QRect& target, Qt::Edge edge, qreal dpr)
{
    if (target.isEmpty())
    {
        return;
    }

    const QPixmap pixmap = backgroundPixmap(target, edge, dpr);
    if (pixmap.isNull())
    {
        paintColorBackground(painter, target);
        return;
    }

    painter.save();
    painter.setOpacity(painter.opacity() * opacityFactor());  // 相乘，不覆盖
    painter.drawPixmap(QPointF(target.topLeft()), pixmap);
    painter.restore();
}

void SkinPainter::paintBackgroundStretched(QPainter& painter, const QRect& target,
                                           const QSize& cachedSize, Qt::Edge edge, qreal dpr)
{
    if (target.isEmpty() || cachedSize.isEmpty())
    {
        return;
    }

    // 量化尺寸必须与 prewarm 时一致，否则仍是每帧合成；交叉轴也参与缓存键，
    // 因此调用方必须传同一厚度下的尺寸
    const QPixmap pixmap = backgroundPixmap(QRect(QPoint(0, 0), cachedSize), edge, dpr);
    if (pixmap.isNull())
    {
        paintColorBackground(painter, target);
        return;
    }

    const bool vertical = (edge == Qt::LeftEdge || edge == Qt::RightEdge);
    const qreal cachedLength =
        static_cast<qreal>(vertical ? cachedSize.height() : cachedSize.width());
    const qreal targetLength = static_cast<qreal>(vertical ? target.height() : target.width());
    const qreal factor = (cachedLength > 0.0) ? targetLength / cachedLength : 1.0;

    painter.save();
    painter.setOpacity(painter.opacity() * opacityFactor());  // 相乘，不覆盖
    // 只沿主轴缩放：交叉轴（条厚）保持逐像素准确，圆角与描边不会被拉扁
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.translate(target.topLeft());
    painter.scale(vertical ? 1.0 : factor, vertical ? factor : 1.0);
    painter.drawPixmap(QPointF(0.0, 0.0), pixmap);
    painter.restore();
}

void SkinPainter::paintHover(QPainter& painter, const QRect& iconRect) const
{
    const QColor color = blended(m_skin.colors.hover);
    if (iconRect.isEmpty() || !color.isValid())
    {
        return;
    }
    const qint32 inset = qMax<qint32>(0, m_skin.metrics.hoverInset);
    const QRect hoverRect = iconRect.adjusted(-inset, -inset, inset, inset);
    if (hoverRect.isEmpty())
    {
        return;
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    const qreal radius = static_cast<qreal>(qMax<qint32>(0, m_skin.metrics.hoverRadius));
    painter.drawRoundedRect(QRectF(hoverRect), radius, radius);
    painter.restore();
}

void SkinPainter::paintSeparator(QPainter& painter, const QRect& iconRect, Qt::Edge edge) const
{
    const QColor color = blended(m_skin.colors.separator);
    if (iconRect.isEmpty() || !color.isValid())
    {
        return;
    }
    const qint32 inset = qMax<qint32>(0, m_skin.metrics.separatorInset);
    const bool verticalDock = (edge == Qt::LeftEdge || edge == Qt::RightEdge);
    // 线沿交叉轴：底 / 顶边画竖线，长度取图标高度；左 / 右边画横线，长度取图标宽度
    const qint32 length = (verticalDock ? iconRect.width() : iconRect.height()) - 2 * inset;
    if (length <= 0)
    {
        return;
    }

    painter.save();
    // 1px 线用整像素矩形填充（画笔线宽 1 时 Qt 会把坐标取整，端点会跳到相邻一列）：
    // 起点落在主轴内缩处，中心取交叉轴中心的整数像素，位置完全确定。
    painter.setRenderHint(QPainter::Antialiasing, false);
    const qreal mainStart = static_cast<qreal>(verticalDock ? iconRect.x() : iconRect.y()) + inset;
    const qreal crossCenter =
        static_cast<qreal>(verticalDock ? iconRect.y() : iconRect.x()) +
        static_cast<qreal>(verticalDock ? iconRect.height() : iconRect.width()) / 2.0;
    // 线宽来自皮肤（默认 3px）：1px 在高 DPI 下几乎看不见，太细的分隔线起不到分组作用
    const qint32 thickness = qBound<qint32>(render::SkinMetrics::kMinSeparatorThickness,
                                            m_skin.metrics.separatorThickness,
                                            render::SkinMetrics::kMaxSeparatorThickness);
    const qint32 crossStart = qFloor(crossCenter) - (thickness - 1) / 2;
    const QRectF line = verticalDock ? QRectF(mainStart, crossStart, length, thickness)
                                     : QRectF(crossStart, mainStart, thickness, length);
    painter.fillRect(line, color);
    painter.restore();
}

void SkinPainter::paintRunDot(QPainter& painter, const QRect& dotRect, qreal dpr)
{
    if (dotRect.isEmpty())
    {
        return;
    }

    if (m_skin.runDot.kind == RunDotKind::Image)
    {
        const QPixmap image = runDotPixmap(dotRect.size(), dpr);
        if (!image.isNull())
        {
            painter.save();
            painter.setOpacity(painter.opacity() * opacityFactor());  // 相乘，不覆盖
            // 位图已按 dotRect × DPR 预缩放，这里只居中：尺寸取逻辑尺寸（物理像素 ÷ DPR）
            const QSizeF logical = image.deviceIndependentSize();
            const QPointF topLeft(
                static_cast<qreal>(dotRect.x()) + (dotRect.width() - logical.width()) / 2.0,
                static_cast<qreal>(dotRect.y()) + (dotRect.height() - logical.height()) / 2.0);
            painter.drawPixmap(topLeft, image);
            painter.restore();
            return;
        }
    }  // 图片不可用：runDotPixmap 已告警并负缓存，退回圆点

    const QColor color = blended(m_skin.runDot.color);
    if (!color.isValid())
    {
        return;
    }
    // 圆点内切于给定矩形：正方形时就是 dotRect 本身，非正方形时按短边取圆并居中
    const qreal diameter = static_cast<qreal>(qMin(dotRect.width(), dotRect.height()));
    const QRectF dot(static_cast<qreal>(dotRect.x()) + (dotRect.width() - diameter) / 2.0,
                     static_cast<qreal>(dotRect.y()) + (dotRect.height() - diameter) / 2.0,
                     diameter, diameter);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawEllipse(dot);
    painter.restore();
}

SkinPainter::ResolvedBackground SkinPainter::resolveBackground(Qt::Edge edge) const
{
    ResolvedBackground resolved;
    const bool verticalAxis = (edge == Qt::LeftEdge || edge == Qt::RightEdge);
    const SkinBackground& own = backgroundFor(m_skin.backgrounds, edge);
    if (own.isComplete())
    {
        // 该方向自带三段：竖直边按上下排列原样使用，水平边按左右排列原样使用
        resolved.background = &own;
        resolved.axis = verticalAxis ? SegmentAxis::Vertical : SegmentAxis::Horizontal;
        return resolved;
    }

    const SkinBackground& base = m_skin.backgrounds.bottom;
    if (!base.isComplete())
    {
        // bottom 也不齐全：该方向按颜色绘制，忽略其他方向的图片（§4.2 第 3 条）
        return resolved;
    }

    resolved.background = &base;
    resolved.axis = SegmentAxis::Horizontal;
    // 回退只用 bottom 作基准：top 垂直翻转，left 顺时针、right 逆时针 90°
    resolved.orientation = (edge == Qt::TopEdge)     ? SegmentOrientation::FlipVertical
                           : (edge == Qt::LeftEdge)  ? SegmentOrientation::Rotate90Clockwise
                           : (edge == Qt::RightEdge) ? SegmentOrientation::Rotate90CounterClockwise
                                                     : SegmentOrientation::None;
    return resolved;
}

QPixmap SkinPainter::backgroundPixmap(const QRect& target, Qt::Edge edge, qreal dpr)
{
    const qreal ratio = quantizedDpr(dpr);
    const BackgroundKey key{m_skin.id, edge, target.size(), qRound(ratio * 100.0)};
    const auto cached = m_backgroundCache.constFind(key);
    if (cached != m_backgroundCache.constEnd())
    {
        return cached.value();
    }

    const ResolvedBackground resolved = resolveBackground(edge);
    const SkinBackground* const background = resolved.background;
    // 没有完整图片或已知有坏图：留一条空位图负缓存，绘制时按颜色走
    if (background == nullptr || m_failedImages.contains(background->left) ||
        m_failedImages.contains(background->middle) || m_failedImages.contains(background->right))
    {
        storeBackground(key, QPixmap());
        return QPixmap();
    }

    const QPixmap pixmap = composePixmap(resolved, target, edge, ratio);
    storeBackground(key, pixmap);
    return pixmap;
}

void SkinPainter::markImageFailed(const QString& path)
{
    if (m_failedImages.contains(path))
    {
        return;
    }
    m_failedImages.insert(path);
    // 只打印文件名：用户皮肤目录属于本机路径，不进日志
    qCWarning(lcSkinPainter) << "skin image load failed, using color fill:" << m_skin.id
                             << QFileInfo(path).fileName();
}

QPixmap SkinPainter::composePixmap(const ResolvedBackground& resolved, const QRect& target,
                                   Qt::Edge edge, qreal dpr)
{
    ++m_composeCount;
    const SkinBackground& background = *resolved.background;
    // 主轴长度与厚度由**目标边**决定：竖向目标的长度在 y 上，横向目标在 x 上
    const bool targetVertical = (edge == Qt::LeftEdge || edge == Qt::RightEdge);
    const qint32 mainLength = targetVertical ? target.height() : target.width();
    const qint32 thickness = targetVertical ? target.width() : target.height();
    if (mainLength <= 0 || thickness <= 0)
    {
        return QPixmap();
    }

    const QImage leftImage = loadSegmentImage(background.left);
    const QImage middleImage = loadSegmentImage(background.middle);
    const QImage rightImage = loadSegmentImage(background.right);
    if (leftImage.isNull() || middleImage.isNull() || rightImage.isNull())
    {
        // 按路径记住坏图：同一张图只告警一次，换尺寸也不会重复读盘
        const QList<QPair<QImage, QString>> segments{{leftImage, background.left},
                                                     {middleImage, background.middle},
                                                     {rightImage, background.right}};
        for (const auto& segment : segments)
        {
            if (segment.first.isNull())
            {
                markImageFailed(segment.second);
            }
        }
        return QPixmap();
    }

    const QSize physicalSize(qRound(static_cast<qreal>(target.width()) * dpr),
                             qRound(static_cast<qreal>(target.height()) * dpr));
    if (physicalSize.isEmpty())
    {
        return QPixmap();
    }

    // 源空间：水平图片左右排列（宽 = 主轴长度、高 = 厚度），竖向图片上下排列
    // （宽 = 厚度、高 = 主轴长度）。方向取的是**图片来源**的方向，与目标边无关。
    const bool sourceAlongY = (resolved.axis == SegmentAxis::Vertical);
    const qreal thicknessExtent = static_cast<qreal>(thickness);
    const qreal sourceWidth = sourceAlongY ? thicknessExtent : static_cast<qreal>(mainLength);
    const qreal sourceHeight = sourceAlongY ? static_cast<qreal>(mainLength) : thicknessExtent;
    const qreal totalLength = static_cast<qreal>(mainLength);
    const qreal startLength = qMin(segmentExtent(leftImage, sourceAlongY), totalLength);
    const qreal endLength =
        qMin(segmentExtent(rightImage, sourceAlongY), qMax<qreal>(0.0, totalLength - startLength));
    const qreal endStart = totalLength - endLength;
    const qreal middleLength = qMax<qreal>(0.0, endStart - startLength);

    QImage canvas(physicalSize, kSegmentFormat);
    canvas.fill(Qt::transparent);

    {
        QPainter painter(&canvas);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        // 圆角裁剪要走抗锯齿路径，否则四个角是硬边台阶
        painter.setRenderHint(QPainter::Antialiasing, true);
        // 统一圆角：三段图按 Radius=0 生成，四条边的圆角都由这里按 metrics.cornerRadius 裁；
        // 用裁剪而不是画完再抠，避免依赖合成模式的实现差异
        const qreal clipRadius =
            static_cast<qreal>(qMax<qint32>(0, m_skin.metrics.cornerRadius)) * dpr;
        if (clipRadius > 0.0)
        {
            QPainterPath clip;
            clip.addRoundedRect(QRectF(0, 0, canvas.width(), canvas.height()), clipRadius,
                                clipRadius);
            painter.setClipPath(clip);
        }
        // 「源空间逻辑坐标 → 目标设备像素」的六个系数按 QTransform 文档的映射式直接写：
        // x' = m11*x + m21*y + dx，y' = m12*x + m22*y + dy
        QTransform toDevice;
        switch (resolved.orientation)
        {
            case SegmentOrientation::FlipVertical:
                // (x, y) → (x, 高 - y)：顶边回退，外侧边跟着从下翻到上
                toDevice = QTransform(dpr, 0.0, 0.0, -dpr, 0.0, dpr * sourceHeight);
                break;
            case SegmentOrientation::Rotate90Clockwise:
                // (x, y) → (高 - y, x)：左边回退，外侧边从下转左
                toDevice = QTransform(0.0, dpr, -dpr, 0.0, dpr * sourceHeight, 0.0);
                break;
            case SegmentOrientation::Rotate90CounterClockwise:
                // (x, y) → (y, 宽 - x)：右边回退，外侧边从下转右
                toDevice = QTransform(0.0, -dpr, dpr, 0.0, 0.0, dpr * sourceWidth);
                break;
            case SegmentOrientation::None:
            default:
                toDevice = QTransform::fromScale(dpr, dpr);
                break;
        }
        painter.setWorldTransform(toDevice);

        drawSegment(painter, leftImage, 0.0, startLength, sourceAlongY, thicknessExtent);
        if (middleLength > 0.0)
        {
            if (background.fill == SegmentFill::Tile)
            {
                drawTiledSegment(painter, middleImage, startLength, middleLength, sourceAlongY,
                                 thicknessExtent);
            }
            else
            {
                drawSegment(painter, middleImage, startLength, middleLength, sourceAlongY,
                            thicknessExtent);
            }
        }
        drawSegment(painter, rightImage, endStart, endLength, sourceAlongY, thicknessExtent);

        // PNG 端段是方角，圆角处的外描边会随裁剪一起消失：只在四个圆角补边框弧，
        // 直边不动（直边由 PNG 自带描边负责，避免整圈重描把边缘像素盖掉）
        const qint32 borderWidth = qMax<qint32>(0, m_skin.metrics.borderWidth);
        const qreal cornerRadius = qMin<qreal>(static_cast<qreal>(m_skin.metrics.cornerRadius),
                                               qMin(sourceWidth, sourceHeight) / 2.0);
        if (clipRadius > 0.0 && borderWidth > 0 && m_skin.colors.border.isValid())
        {
            const qreal inset = static_cast<qreal>(borderWidth) / 2.0;
            painter.setPen(QPen(m_skin.colors.border, borderWidth));
            painter.setBrush(Qt::NoBrush);
            const qreal w = sourceWidth;
            const qreal h = sourceHeight;
            const qreal r = cornerRadius;
            const QRectF topLeft(inset, inset, qMax<qreal>(0.0, 2.0 * (r - inset)),
                                 qMax<qreal>(0.0, 2.0 * (r - inset)));
            const QRectF topRight(w - 2.0 * r + inset, inset, qMax<qreal>(0.0, 2.0 * (r - inset)),
                                  qMax<qreal>(0.0, 2.0 * (r - inset)));
            const QRectF bottomRight(w - 2.0 * r + inset, h - 2.0 * r + inset,
                                     qMax<qreal>(0.0, 2.0 * (r - inset)),
                                     qMax<qreal>(0.0, 2.0 * (r - inset)));
            const QRectF bottomLeft(inset, h - 2.0 * r + inset, qMax<qreal>(0.0, 2.0 * (r - inset)),
                                    qMax<qreal>(0.0, 2.0 * (r - inset)));
            painter.drawArc(topLeft, 90 * 16, 90 * 16);
            painter.drawArc(topRight, 0, 90 * 16);
            painter.drawArc(bottomRight, 270 * 16, 90 * 16);
            painter.drawArc(bottomLeft, 180 * 16, 90 * 16);
        }
    }

    canvas.setDevicePixelRatio(dpr);
    QPixmap pixmap = QPixmap::fromImage(canvas);
    pixmap.setDevicePixelRatio(dpr);
    return pixmap;
}

void SkinPainter::storeBackground(const BackgroundKey& key, const QPixmap& pixmap)
{
    // 字节数按 4 字节 / 像素估算；空位图（负缓存）不计入
    const auto bytesOf = [](const QPixmap& image) -> qint64
    {
        return image.isNull() ? 0 : static_cast<qint64>(image.width()) * image.height() * 4;
    };
    const qint64 bytes = bytesOf(pixmap);
    const auto existing = m_backgroundCache.constFind(key);
    if (existing != m_backgroundCache.constEnd())
    {
        // 同键重建：先把旧位图的占用扣掉，避免字节数只增不减
        m_backgroundBytes -= bytesOf(existing.value());
        m_backgroundCache.erase(existing);
    }
    // 条数或字节超限就整表清空：按需重建，比 LRU 简单，命中行为可预测
    if (m_backgroundCache.size() >= kBackgroundCacheLimit ||
        m_backgroundBytes + bytes > kMaxBackgroundCacheBytes)
    {
        m_backgroundCache.clear();
        m_backgroundBytes = 0;
    }
    m_backgroundCache.insert(key, pixmap);
    m_backgroundBytes += bytes;
}

QPixmap SkinPainter::runDotPixmap(const QSize& logicalSize, qreal dpr)
{
    if (logicalSize.isEmpty())
    {
        return QPixmap();
    }
    const qreal ratio = quantizedDpr(dpr);
    const RunDotKey key{m_skin.id, logicalSize, qRound(ratio * 100.0)};
    const auto cached = m_runDotImages.constFind(key);
    if (cached != m_runDotImages.constEnd())
    {
        return cached.value();  // 空位图 = 此前已加载失败，不再读盘也不刷日志
    }
    QPixmap pixmap;
    const QString path = m_skin.runDot.image;
    QImage image;
    if (!path.isEmpty() && !m_failedImages.contains(path) && image.load(path))
    {
        const QSize physical(
            qMax<qint32>(1, qRound(static_cast<qreal>(logicalSize.width()) * ratio)),
            qMax<qint32>(1, qRound(static_cast<qreal>(logicalSize.height()) * ratio)));
        image = image.convertToFormat(kSegmentFormat)
                    .scaled(physical, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        image.setDevicePixelRatio(ratio);
        pixmap = QPixmap::fromImage(image);
        pixmap.setDevicePixelRatio(ratio);
    }
    else if (!m_failedImages.contains(path))
    {
        // 只告警一次：路径（含空路径）进失败集合后不再重复读盘
        m_failedImages.insert(path);
        qCWarning(lcSkinPainter) << "run dot image load failed, falling back to dot:"
                                 << QFileInfo(path).fileName();
    }

    if (m_runDotImages.size() >= kRunDotCacheLimit)
    {
        m_runDotImages.clear();
    }
    m_runDotImages.insert(key, pixmap);
    return pixmap;
}

void SkinPainter::paintColorBackground(QPainter& painter, const QRect& target) const
{
    if (target.isEmpty())
    {
        return;
    }
    const QColor fill = blended(m_skin.colors.background);
    const QColor border = blended(m_skin.colors.border);
    const qint32 borderWidth = qMax<qint32>(0, m_skin.metrics.borderWidth);
    const qreal radius = static_cast<qreal>(qMax<qint32>(0, m_skin.metrics.cornerRadius));
    if (!fill.isValid() && (borderWidth == 0 || !border.isValid()))
    {
        return;
    }

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    // 边框按半宽内缩，整条描边都落在目标矩形内，不会被窗口边缘裁掉一半
    const qreal inset = static_cast<qreal>(borderWidth) / 2.0;
    const QRectF body = QRectF(target).adjusted(inset, inset, -inset, -inset);
    painter.setPen((borderWidth > 0 && border.isValid()) ? QPen(border, borderWidth)
                                                         : QPen(Qt::NoPen));
    painter.setBrush(fill.isValid() ? QBrush(fill) : QBrush(Qt::NoBrush));
    painter.drawRoundedRect(body, radius, radius);
    painter.restore();
}

QColor SkinPainter::blended(const QColor& color) const
{
    const qreal factor = opacityFactor();
    if (!color.isValid() || factor >= 1.0)
    {
        return color;
    }
    QColor result = color;
    result.setAlpha(qRound(static_cast<qreal>(color.alpha()) * factor));
    return result;
}

qreal SkinPainter::opacityFactor() const
{
    return qBound<qreal>(0.0, static_cast<qreal>(m_skin.opacity) / 100.0, 1.0);
}
}  // namespace my_dock::render
