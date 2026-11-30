/**
 * @file   tst_skinpainter.cpp
 * @brief  SkinPainter 的单元测试：三段式合成、方向回退、缓存与各部件绘制。
 *
 * @details
 * 用 QTemporaryDir 现生成纯色 / 分段 PNG，在离屏 QImage 上逐像素断言；不显示窗口、
 * 不依赖 :/skins/ 资源，因此可以在普通 ctest 里跑（不需要沙盒 GUI 用例）。
 *
 * @note 采样点由 verifySamples() 一次给出，容差 ±2：预乘格式往返换算会有 1–2 的误差；
 *       运行点几何由 dock::DockLayout::runDotRect 负责，本用例直接给矩形。
 */
#include <QColor>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QSize>
#include <QSizeF>
#include <QTemporaryDir>
#include <QTransform>
#include <QtMath>
#include <functional>

#include <QtTest/QtTest>

#include "render/SkinPainter.hpp"
#include "render/SkinPainterTestApi.hpp"
using my_dock::render::SkinPainterTestApi;

namespace render = my_dock::render;

/**
 * @brief SkinPainter 测试夹具。
 */
class SkinPainterTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();                                   ///< 生成共用的测试图片
    void paintBackground_stretchKeepsEndSegmentWidths();   ///< 两端固定宽度，中段拉伸
    void paintBackground_tileRepeatsAcrossMiddle();        ///< 中段按图长重复平铺
    void paintBackground_colorOnlyDrawsRoundedRect();      ///< 无图片：圆角 + 颜色
    void paintBackground_imageHonorsCornerRadius();        ///< 图片背景也按 cornerRadius 裁圆角
    void paintBackground_opacityHalvesAlpha();             ///< opacity 50 让 Alpha 减半
    void paintBackground_verticalDirectionsUseImages();    ///< 竖边：旋转回退 / 自带竖图
    void paintBackground_rotationKeepsOuterEdgeOutside();  ///< 旋转后外侧边贴屏幕
    void paintBackground_topFallbackFlipsVertically();     ///< 顶边回退是垂直翻转
    void paintBackground_devicePixelRatioIsPreserved();    ///< DPR=2 的位图与像素
    void paintBackground_cacheHitPrewarmAndFullClear();    ///< 命中/预热不合成、满则清空
    void paintBackground_setOpacityKeepsCache();           ///< 只调透明度不清缓存
    void paintBackground_missingImageFallsBackToColor();   ///< 坏图按颜色绘制且只读一次
    void paintBackground_narrowTargetClampsEndSegments();  ///< 目标比两端之和尚窄
    void paintBackground_stretchedReusesQuantizedCache();  ///< 量化预热后拉伸绘制不再合成
    void paintBackground_stretchedVerticalHighDpr();  ///< 竖直边沿高度拉伸、DPR=2、分界跟着移动
    void paintHover_expandsIconRect();                ///< 悬停外扩与圆角
    void paintSeparator_runsAlongCrossAxis();         ///< 间隔符沿交叉轴
    void paintSeparator_usesConfiguredThickness();    ///< 线宽取自皮肤
    void paintRunDot_dotFillsGivenRect();             ///< 圆点内切于给定矩形
    void paintRunDot_imageUsesConfiguredImage();      ///< 图片运行点贴图
    void paintRunDot_missingImageFallsBackToDot();    ///< 图片缺失退回圆点
    void painting_preservesCallerPainterState();      ///< 画笔状态零泄漏

private:
    /**
     * @brief 一个像素采样点。
     */
    struct Sample
    {
        qint32 x{0};   ///< x 坐标（像素）
        qint32 y{0};   ///< y 坐标（像素）
        QColor color;  ///< 期望颜色（含 Alpha）；Qt::transparent 表示必须全透明
    };

    /// 生成纯色 PNG（可带首列 / 末行标记），返回绝对路径。
    QString makePng(const QString& name, const QSize& size, const QColor& base,
                    const QColor& firstColumn = QColor(), const QColor& lastRow = QColor());
    /// 生成上下两半异色的 PNG，返回绝对路径。
    QString makeSplitPng(const QString& name, const QSize& size, const QColor& top,
                         const QColor& bottom);
    /// 在 size 大小的离屏画布上执行绘制回调并返回画布。
    QImage renderWith(const QSize& size, const std::function<void(QPainter&)>& paint) const;
    /// 按目标矩形画背景：画布尺寸 = 目标尺寸 × DPR，目标必须从 (0,0) 开始。
    QImage renderBackground(render::SkinPainter& painter, const QRect& target, Qt::Edge edge,
                            qreal dpr = 1.0) const;
    /// 构造被测皮肤：没有背景图片，颜色与 8 个 metrics 全部钉死。
    render::SkinSpec makeBaseSkin() const;
    /// 在基础皮肤上给 bottom 配三段图片。
    render::SkinSpec withBottomSegments(
        const QString& left, const QString& middle, const QString& right,
        render::SegmentFill fill = render::SegmentFill::Stretch) const;
    /// 逐点断言采样颜色，失败信息带坐标与实际颜色。
    void verifySamples(const QImage& canvas, const QList<Sample>& samples) const;
    /// 求非全透明像素的包围盒；整幅透明时返回空矩形。
    QRect alphaBoundingBox(const QImage& canvas) const;

    QTemporaryDir m_tempDir;      ///< 测试图片目录，析构时自动清理
    QString m_leftPng;            ///< 24×32 纯红
    QString m_middlePng;          ///< 16×32 纯绿
    QString m_rightPng;           ///< 24×32 纯蓝
    QString m_tileMiddlePng;      ///< 16×32，首列黄、其余绿（数平铺次数）
    QString m_outerLeftPng;       ///< 16×64 红 + 末行白（验证旋转后的外侧边）
    QString m_outerMiddlePng;     ///< 16×64 绿 + 末行白
    QString m_outerRightPng;      ///< 16×64 蓝 + 末行白
    QString m_flipLeftPng;        ///< 16×64，上半红、下半黑（验证垂直翻转）
    QString m_flipMiddlePng;      ///< 16×64，上半绿、下半黑
    QString m_flipRightPng;       ///< 16×64，上半蓝、下半黑
    QString m_verticalLeftPng;    ///< 32×24 纯红（竖边自带图片）
    QString m_verticalMiddlePng;  ///< 32×16 纯绿
    QString m_verticalRightPng;   ///< 32×24 纯蓝
    QString m_runDotPng;          ///< 8×8 纯洋红（运行点图片）
};

QString SkinPainterTest::makePng(const QString& name, const QSize& size, const QColor& base,
                                 const QColor& firstColumn, const QColor& lastRow)
{
    QImage image(size, QImage::Format_ARGB32);
    image.fill(base);
    if (firstColumn.isValid())
    {
        for (qint32 y = 0; y < size.height(); ++y)
        {
            image.setPixelColor(0, y, firstColumn);
        }
    }
    if (lastRow.isValid())
    {
        for (qint32 x = 0; x < size.width(); ++x)
        {
            image.setPixelColor(x, size.height() - 1, lastRow);
        }
    }
    const QString path = m_tempDir.filePath(name);
    return image.save(path, "PNG") ? path : QString();
}

QString SkinPainterTest::makeSplitPng(const QString& name, const QSize& size, const QColor& top,
                                      const QColor& bottom)
{
    QImage image(size, QImage::Format_ARGB32);
    image.fill(bottom);
    {
        QPainter painter(&image);
        painter.fillRect(QRect(0, 0, size.width(), size.height() / 2), top);
    }
    const QString path = m_tempDir.filePath(name);
    return image.save(path, "PNG") ? path : QString();
}

QImage SkinPainterTest::renderWith(const QSize& size,
                                   const std::function<void(QPainter&)>& paint) const
{
    QImage canvas(size, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    {
        QPainter target(&canvas);
        paint(target);
    }
    return canvas;
}

QImage SkinPainterTest::renderBackground(render::SkinPainter& painter, const QRect& target,
                                         Qt::Edge edge, qreal dpr) const
{
    const QSize size(qRound(static_cast<qreal>(target.width()) * dpr),
                     qRound(static_cast<qreal>(target.height()) * dpr));
    return renderWith(size,
                      [&](QPainter& target_)
                      {
                          if (dpr != 1.0)
                          {
                              target_.scale(dpr, dpr);
                          }
                          painter.paintBackground(target_, target, edge, dpr);
                      });
}

render::SkinSpec SkinPainterTest::makeBaseSkin() const
{
    render::SkinSpec skin;
    skin.id = QStringLiteral("test");
    skin.displayName = QStringLiteral("测试");
    skin.opacity = 100;
    skin.backdrop = render::BackdropKind::None;
    // 8 个 metrics 全部钉死，不依赖 SkinMetrics 的默认值
    skin.metrics.mainAxisPadding = 16;
    skin.metrics.crossAxisPadding = 12;
    skin.metrics.iconSpacing = 12;
    skin.metrics.cornerRadius = 18;
    skin.metrics.borderWidth = 1;
    skin.metrics.hoverInset = 4;
    skin.metrics.hoverRadius = 10;
    skin.metrics.separatorInset = 8;
    // 线宽单独钉成 1：这样单像素采样点能精确断言线条位置，线宽本身另有专门用例
    skin.metrics.separatorThickness = 1;
    // 颜色挑成彼此区分明显的值，断言失败时一眼能看出是哪个部件画错了
    skin.colors.background = QColor(18, 18, 22, 204);
    skin.colors.border = QColor(0, 255, 255, 255);
    skin.colors.hover = QColor(255, 0, 0, 128);
    skin.colors.separator = QColor(255, 0, 255, 255);
    skin.runDot.kind = render::RunDotKind::Dot;
    skin.runDot.color = QColor(0, 200, 255, 255);
    skin.runDot.size = 4;
    skin.runDot.offset = 6;
    return skin;
}

render::SkinSpec SkinPainterTest::withBottomSegments(const QString& left, const QString& middle,
                                                     const QString& right,
                                                     render::SegmentFill fill) const
{
    render::SkinSpec skin = makeBaseSkin();
    skin.backgrounds.bottom.left = left;
    skin.backgrounds.bottom.middle = middle;
    skin.backgrounds.bottom.right = right;
    skin.backgrounds.bottom.fill = fill;
    return skin;
}

void SkinPainterTest::verifySamples(const QImage& canvas, const QList<Sample>& samples) const
{
    for (const Sample& sample : samples)
    {
        const QColor actual = canvas.pixelColor(sample.x, sample.y);
        const bool near = qAbs(actual.alpha() - sample.color.alpha()) <= 2 &&
                          qAbs(actual.red() - sample.color.red()) <= 2 &&
                          qAbs(actual.green() - sample.color.green()) <= 2 &&
                          qAbs(actual.blue() - sample.color.blue()) <= 2;
        QVERIFY2(near, qPrintable(QStringLiteral("pixel(%1,%2)=%3 expected %4")
                                      .arg(sample.x)
                                      .arg(sample.y)
                                      .arg(actual.name(QColor::HexArgb),
                                           sample.color.name(QColor::HexArgb))));
    }
}

QRect SkinPainterTest::alphaBoundingBox(const QImage& canvas) const
{
    qint32 left = canvas.width();
    qint32 top = canvas.height();
    qint32 right = -1;
    qint32 bottom = -1;
    for (qint32 y = 0; y < canvas.height(); ++y)
    {
        for (qint32 x = 0; x < canvas.width(); ++x)
        {
            if (canvas.pixelColor(x, y).alpha() == 0)
            {
                continue;
            }
            left = qMin(left, x);
            top = qMin(top, y);
            right = qMax(right, x);
            bottom = qMax(bottom, y);
        }
    }
    return (right < 0) ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

void SkinPainterTest::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "temporary directory is not available");
    // 写盘失败会让后面的像素断言失去意义，就地判失败
    const auto make = [this](QString& slot, const QString& name, const QSize& size,
                             const QColor& base, const QColor& first = QColor(),
                             const QColor& last = QColor())
    {
        slot = makePng(name, size, base, first, last);
        QVERIFY2(!slot.isEmpty(), qPrintable(QStringLiteral("failed to write %1").arg(name)));
    };
    const QSize endSize(24, 32);
    const QSize middleSize(16, 32);
    // 厚度方向与目标一致（64），交叉轴不放大，末行标记才会是整像素
    const QSize outerSize(16, 64);
    make(m_leftPng, QStringLiteral("left.png"), endSize, Qt::red);
    make(m_middlePng, QStringLiteral("middle.png"), middleSize, Qt::green);
    make(m_rightPng, QStringLiteral("right.png"), endSize, Qt::blue);
    make(m_tileMiddlePng, QStringLiteral("tile.png"), middleSize, Qt::green, QColor(255, 255, 0));
    make(m_outerLeftPng, QStringLiteral("o-left.png"), outerSize, Qt::red, QColor(), Qt::white);
    make(m_outerMiddlePng, QStringLiteral("o-mid.png"), outerSize, Qt::green, QColor(), Qt::white);
    make(m_outerRightPng, QStringLiteral("o-right.png"), outerSize, Qt::blue, QColor(), Qt::white);
    make(m_verticalLeftPng, QStringLiteral("v-left.png"), QSize(32, 24), Qt::red);
    make(m_verticalMiddlePng, QStringLiteral("v-mid.png"), QSize(32, 16), Qt::green);
    make(m_verticalRightPng, QStringLiteral("v-right.png"), QSize(32, 24), Qt::blue);
    make(m_runDotPng, QStringLiteral("run-dot.png"), QSize(8, 8), Qt::magenta);
    // 上下两半异色的图用单独的实现（上半色 / 下半色）
    m_flipLeftPng = makeSplitPng(QStringLiteral("flip-left.png"), outerSize, Qt::red, Qt::black);
    m_flipMiddlePng =
        makeSplitPng(QStringLiteral("flip-middle.png"), outerSize, Qt::green, Qt::black);
    m_flipRightPng = makeSplitPng(QStringLiteral("flip-right.png"), outerSize, Qt::blue, Qt::black);
}

void SkinPainterTest::paintBackground_stretchKeepsEndSegmentWidths()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    const QImage canvas = renderBackground(painter, QRect(0, 0, 200, 64), Qt::BottomEdge);
    // 两端各 24（图片自身宽度），中段把 152 拉伸填满；交叉轴拉伸到厚度，上下不留空边
    verifySamples(canvas, {{12, 32, Qt::red},
                           {23, 32, Qt::red},
                           {24, 32, Qt::green},
                           {176, 32, Qt::blue},
                           {199, 32, Qt::blue},
                           {12, 6, Qt::red}});
}

void SkinPainterTest::paintBackground_tileRepeatsAcrossMiddle()
{
    render::SkinPainter painter(
        withBottomSegments(m_leftPng, m_tileMiddlePng, m_rightPng, render::SegmentFill::Tile));
    const QImage canvas = renderBackground(painter, QRect(0, 0, 200, 64), Qt::BottomEdge);
    // 中段从 24 开始、图片 16 宽：首列的黄色标记每隔 16 像素出现一次
    const QColor marker(255, 255, 0);
    verifySamples(canvas, {{24, 32, marker},
                           {40, 32, marker},
                           {56, 32, marker},
                           {32, 32, Qt::green},
                           {48, 32, Qt::green}});
}

void SkinPainterTest::paintBackground_colorOnlyDrawsRoundedRect()
{
    render::SkinPainter painter(makeBaseSkin());
    const QImage canvas = renderBackground(painter, QRect(0, 0, 200, 80), Qt::BottomEdge);
    // 中心是 colors.background；最外一圈是边框；四角与圆角外侧透明
    verifySamples(canvas, {{100, 40, QColor(18, 18, 22, 204)},
                           {100, 0, QColor(0, 255, 255, 255)},
                           {0, 0, Qt::transparent},
                           {2, 2, Qt::transparent},
                           {199, 79, Qt::transparent}});
}

void SkinPainterTest::paintBackground_imageHonorsCornerRadius()
{
    // 三段图按方形生成；圆角必须由 SkinPainter 按 skin.metrics.cornerRadius 统一裁，
    // 否则「圆角」设置对三套带图皮肤都不生效。
    render::SkinSpec skin = withBottomSegments(m_leftPng, m_middlePng, m_rightPng);
    skin.metrics.cornerRadius = 16;

    render::SkinPainter painter;
    painter.setSkin(skin);
    QCOMPARE(painter.skin().metrics.cornerRadius, 16);
    const QImage rounded = renderBackground(painter, QRect(0, 0, 200, 32), Qt::BottomEdge);
    QVERIFY2(rounded.pixelColor(0, 0).alpha() < 16, "圆角外必须透明");
    QCOMPARE(rounded.pixelColor(120, 16).alpha(), 255);

    // 圆角设为 0 时同一张图应画成方角：四角不再是透明
    skin.metrics.cornerRadius = 0;
    painter.setSkin(skin);
    const QImage square = renderBackground(painter, QRect(0, 0, 200, 32), Qt::BottomEdge);
    QCOMPARE(square.pixelColor(0, 0).alpha(), 255);
}
void SkinPainterTest::paintBackground_opacityHalvesAlpha()
{
    render::SkinSpec colorSkin = makeBaseSkin();
    colorSkin.opacity = 50;
    colorSkin.metrics.borderWidth = 0;
    colorSkin.colors.background = QColor(18, 18, 22, 255);
    render::SkinPainter colorPainter(colorSkin);
    // round(255 * 50 / 100) = 128
    verifySamples(renderBackground(colorPainter, QRect(0, 0, 120, 40), Qt::BottomEdge),
                  {{60, 20, QColor(18, 18, 22, 128)}});
    render::SkinSpec imageSkin = withBottomSegments(m_leftPng, m_middlePng, m_rightPng);
    imageSkin.opacity = 50;
    render::SkinPainter imagePainter(imageSkin);
    // 源图不透明，setOpacity(0.5) 合成后 Alpha 约 128
    verifySamples(renderBackground(imagePainter, QRect(0, 0, 120, 40), Qt::BottomEdge),
                  {{12, 20, QColor(255, 0, 0, 128)},
                   {60, 20, QColor(0, 255, 0, 128)},
                   {110, 20, QColor(0, 0, 255, 128)}});
}

void SkinPainterTest::paintBackground_verticalDirectionsUseImages()
{
    render::SkinPainter rotated(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    // 竖边目标：宽 = 厚度 64，高 = 长度 200。顺时针旋转：起始端（红）在上、结束端在下
    const QImage rotatedCanvas = renderBackground(rotated, QRect(0, 0, 64, 200), Qt::LeftEdge);
    verifySamples(rotatedCanvas, {{32, 8, Qt::red},
                                  {32, 23, Qt::red},
                                  {32, 24, Qt::green},
                                  {32, 176, Qt::blue},
                                  {0, 180, Qt::blue}});
    // 自带竖向三段：按自身高度（24）排列，宽度拉伸到厚度，中段拉伸填满剩余高度
    render::SkinSpec skin = makeBaseSkin();
    skin.backgrounds.left.left = m_verticalLeftPng;
    skin.backgrounds.left.middle = m_verticalMiddlePng;
    skin.backgrounds.left.right = m_verticalRightPng;
    render::SkinPainter ownImages(skin);
    verifySamples(renderBackground(ownImages, QRect(0, 0, 64, 200), Qt::LeftEdge),
                  {{32, 8, Qt::red}, {32, 24, Qt::green}, {32, 184, Qt::blue}});
}

void SkinPainterTest::paintBackground_rotationKeepsOuterEdgeOutside()
{
    render::SkinPainter painter(
        withBottomSegments(m_outerLeftPng, m_outerMiddlePng, m_outerRightPng));
    // 水平图片的末行（白）顺时针转到左边缘：外侧边始终贴屏幕边缘
    verifySamples(renderBackground(painter, QRect(0, 0, 64, 200), Qt::LeftEdge),
                  {{0, 30, Qt::white}, {0, 160, Qt::white}, {5, 8, Qt::red}});
    // 逆时针旋转同样把末行送到右边缘，但主轴顺序随之反转：起始端落到下端
    verifySamples(renderBackground(painter, QRect(0, 0, 64, 200), Qt::RightEdge),
                  {{63, 120, Qt::white}, {56, 8, Qt::blue}, {32, 192, Qt::red}});
}

void SkinPainterTest::paintBackground_topFallbackFlipsVertically()
{
    render::SkinPainter painter(withBottomSegments(m_flipLeftPng, m_flipMiddlePng, m_flipRightPng));
    // 源图上半有色、下半黑：底边原样，顶边上下颠倒，主轴三段顺序不变
    verifySamples(renderBackground(painter, QRect(0, 0, 64, 64), Qt::BottomEdge),
                  {{8, 8, Qt::red}, {8, 56, Qt::black}});
    verifySamples(renderBackground(painter, QRect(0, 0, 64, 64), Qt::TopEdge),
                  {{8, 8, Qt::black}, {8, 56, Qt::red}, {56, 56, Qt::blue}});
}

void SkinPainterTest::paintBackground_devicePixelRatioIsPreserved()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    // 逻辑 100×64、DPR=2：物理画布 200×128
    const QImage canvas = renderBackground(painter, QRect(0, 0, 100, 64), Qt::BottomEdge, 2.0);
    const QList<QPixmap> cached = SkinPainterTestApi::cachedBackgrounds(painter);
    QCOMPARE(cached.size(), qsizetype(1));
    QCOMPARE(cached.first().devicePixelRatio(), 2.0);
    QCOMPARE(cached.first().deviceIndependentSize(), QSizeF(100.0, 64.0));
    // 逻辑 24 → 物理 48，厚度方向铺满
    verifySamples(canvas,
                  {{47, 64, Qt::red}, {48, 64, Qt::green}, {199, 64, Qt::blue}, {2, 64, Qt::red}});
}

void SkinPainterTest::paintBackground_cacheHitPrewarmAndFullClear()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    const QRect target(0, 0, 120, 40);
    const QImage first = renderBackground(painter, target, Qt::BottomEdge);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 预热命中缓存：不重新合成，也不碰画笔
    painter.prewarmBackground(target, Qt::BottomEdge, 1.0);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 第二次绘制仍然命中，像素完全一致
    const QImage second = renderBackground(painter, target, Qt::BottomEdge);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    QVERIFY(second == first);
    // 33 个不同宽度 = 33 个不同缓存键；上限 32，第 33 次写入前整表清空
    for (qint32 index = 0; index < 33; ++index)
    {
        renderBackground(painter, QRect(0, 0, 120 + index, 40), Qt::BottomEdge);
    }
    QCOMPARE(SkinPainterTestApi::cachedBackgrounds(painter).size(), qsizetype(1));
}

void SkinPainterTest::paintBackground_setOpacityKeepsCache()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    const QRect target(0, 0, 120, 40);
    renderBackground(painter, target, Qt::BottomEdge);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 只调透明度：缓存不清、不重新合成，下次绘制立刻按新 Alpha 输出
    painter.setOpacity(50);
    QCOMPARE(SkinPainterTestApi::cachedBackgrounds(painter).size(), qsizetype(1));
    verifySamples(renderBackground(painter, target, Qt::BottomEdge),
                  {{12, 20, QColor(255, 0, 0, 128)}});
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 换肤才清缓存；透明度越界按边界截断
    painter.setSkin(makeBaseSkin());
    QCOMPARE(SkinPainterTestApi::cachedBackgrounds(painter).size(), qsizetype(0));
    painter.setOpacity(250);
    QCOMPARE(painter.skin().opacity, qint32(100));
    painter.setOpacity(-5);
    QCOMPARE(painter.skin().opacity, qint32(0));
}

void SkinPainterTest::paintBackground_missingImageFallsBackToColor()
{
    const QString missing = m_tempDir.filePath(QStringLiteral("missing.png"));
    QVERIFY(!QFileInfo::exists(missing));
    render::SkinPainter painter(withBottomSegments(missing, missing, missing));
    // 与无图皮肤一致：中心是 colors.background，四角透明
    verifySamples(renderBackground(painter, QRect(0, 0, 200, 80), Qt::BottomEdge),
                  {{100, 40, QColor(18, 18, 22, 204)}, {0, 0, Qt::transparent}});
    // 缓存里留一条空位图（负缓存），同键第二次不再合成
    const QList<QPixmap> cached = SkinPainterTestApi::cachedBackgrounds(painter);
    QCOMPARE(cached.size(), qsizetype(1));
    QVERIFY(cached.first().isNull());
    const qint32 count = SkinPainterTestApi::composeCount(painter);
    renderBackground(painter, QRect(0, 0, 200, 80), Qt::BottomEdge);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), count);
    // 换尺寸也不合成：坏图已按路径记住，直接短路并按颜色绘制
    verifySamples(renderBackground(painter, QRect(0, 0, 160, 80), Qt::BottomEdge),
                  {{80, 40, QColor(18, 18, 22, 204)}});
    QCOMPARE(SkinPainterTestApi::composeCount(painter), count);
}

void SkinPainterTest::paintBackground_narrowTargetClampsEndSegments()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    // 目标只有 40 宽，而两端各 24：右段被压到 16，中段退化为 0 宽
    const QImage canvas = renderBackground(painter, QRect(0, 0, 40, 32), Qt::BottomEdge);
    QCOMPARE(canvas.size(), QSize(40, 32));
    verifySamples(canvas,
                  {{6, 16, Qt::red}, {23, 16, Qt::red}, {24, 16, Qt::blue}, {36, 16, Qt::blue}});
}

void SkinPainterTest::paintBackground_stretchedReusesQuantizedCache()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    // 逐帧变长的 dock 条：按量化尺寸预热一次（这里量化到 128，本帧窗口 120）
    const QSize cached(128, 32);
    painter.prewarmBackground(QRect(QPoint(0, 0), cached), Qt::BottomEdge, 1.0);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));

    const QRect target(0, 0, 120, 32);
    const QImage canvas = renderWith(QSize(120, 32),
                                     [&](QPainter& target_)
                                     {
                                         target_.setOpacity(0.5);
                                         painter.paintBackgroundStretched(target_, target, cached,
                                                                          Qt::BottomEdge, 1.0);
                                         // 画笔状态零泄漏：透明度按皮肤相乘后必须复原
                                         QCOMPARE(target_.opacity(), 0.5);
                                     });
    // 命中量化缓存：只拉伸贴图，不重新合成（否则每帧都要读图 + 建全尺寸画布）
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 拉伸后整条仍被覆盖：两端色块落在正确的一侧，中间没有留白
    QCOMPARE(alphaBoundingBox(canvas), target);
    verifySamples(canvas, {{4, 16, QColor(255, 0, 0, 128)}, {115, 16, QColor(0, 0, 255, 128)}});
    // 分界取样：按 128 合成时右端色块从 104 开始，拉伸到 120 后提前到 120/128 × 104 = 97.5。
    // 实现若没做拉伸，x = 100 处仍是中段颜色（绿），这条断言会失败
    const QColor nearBoundary = canvas.pixelColor(100, 16);
    QVERIFY2(nearBoundary.blue() > 200 && nearBoundary.red() < 60,
             "the segment boundary must move with the stretched length");

    // 缓存里没有对应量化尺寸时退回归一化合成（不会画错，只是这一帧多一次合成）
    const QImage missing =
        renderWith(QSize(96, 32),
                   [&](QPainter& target_)
                   {
                       painter.paintBackgroundStretched(target_, QRect(0, 0, 96, 32), QSize(96, 32),
                                                        Qt::BottomEdge, 1.0);
                   });
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(2));
    verifySamples(missing, {{6, 16, Qt::red}, {91, 16, Qt::blue}});
}

void SkinPainterTest::paintBackground_stretchedVerticalHighDpr()
{
    // 竖直边（左边停靠）沿**高度**拉伸，DPR = 2：量化 128、本帧 120。
    // 分界会从「按 128 合成」的位置 104 移到 120/128 × 104 = 97.5，
    // 因此在 y = 100 取样可以把「根本没拉伸」的实现抓出来（那种实现这里仍是中段颜色）
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    const QSize cached(32, 128);
    painter.prewarmBackground(QRect(QPoint(0, 0), cached), Qt::LeftEdge, 2.0);
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));

    const QRect target(0, 0, 32, 120);
    const QImage canvas =
        renderWith(QSize(64, 240),
                   [&](QPainter& target_)
                   {
                       target_.scale(2.0, 2.0);
                       painter.paintBackgroundStretched(target_, target, cached, Qt::LeftEdge, 2.0);
                   });
    QCOMPARE(SkinPainterTestApi::composeCount(painter), qint32(1));
    // 整条（含两端）都被覆盖，交叉轴没有被拉伸
    QCOMPARE(alphaBoundingBox(canvas), QRect(0, 0, 64, 240));

    // 与「按精确尺寸合成」的结果逐点对照：拉伸只改主轴长度，图案位置必须一致
    render::SkinPainter exact(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    const QImage reference = renderBackground(exact, target, Qt::LeftEdge, 2.0);
    QCOMPARE(reference.size(), QSize(64, 240));
    const auto sameColor = [](const QColor& left, const QColor& right)
    {
        return qAbs(left.red() - right.red()) <= 3 && qAbs(left.green() - right.green()) <= 3 &&
               qAbs(left.blue() - right.blue()) <= 3 && qAbs(left.alpha() - right.alpha()) <= 3;
    };
    // 中点 x = 32（厚度方向 32 逻辑像素的一半）；取样点避开分界处一个像素
    for (const qint32 y : {5, 40, 95, 100, 114})
    {
        const QColor stretchedPixel = canvas.pixelColor(32, 2 * y);
        const QColor referencePixel = reference.pixelColor(32, 2 * y);
        QVERIFY2(sameColor(stretchedPixel, referencePixel),
                 qPrintable(QStringLiteral("y=%1: stretched %2 != exact %3")
                                .arg(y)
                                .arg(stretchedPixel.name())
                                .arg(referencePixel.name())));
    }
    // 分界点取样：拉伸后右端色块从 ~97.5 开始，y = 100 必须是右端颜色（蓝）。
    // 若实现把 128 宽的位图直接贴进 120 的画布（没有拉伸），这里仍是中段绿色
    const QColor nearBoundary = canvas.pixelColor(32, 2 * 100);
    QVERIFY2(nearBoundary.blue() > 200 && nearBoundary.red() < 60,
             "the segment boundary must move with the stretched length");

    // 竖向停靠的两端都不为空
    QVERIFY(canvas.pixelColor(32, 2 * 2).alpha() > 0);
    QVERIFY(canvas.pixelColor(32, 2 * 118).alpha() > 0);
}

void SkinPainterTest::paintHover_expandsIconRect()
{
    const render::SkinPainter painter(makeBaseSkin());
    const QRect iconRect(40, 20, 48, 48);
    const QImage canvas = renderWith(QSize(120, 90),
                                     [&](QPainter& p)
                                     {
                                         painter.paintHover(p, iconRect);
                                     });
    // hoverInset = 4 → 外扩矩形 (36, 16, 56, 56)；圆角 10 让角上一点露在圆角外
    verifySamples(canvas, {{38, 44, QColor(255, 0, 0, 128)},
                           {64, 44, QColor(255, 0, 0, 128)},
                           {34, 44, Qt::transparent},
                           {37, 17, Qt::transparent}});
}

void SkinPainterTest::paintSeparator_runsAlongCrossAxis()
{
    const render::SkinPainter painter(makeBaseSkin());
    const QColor separator(255, 0, 255, 255);
    // 水平 dock 画竖线：x 取图标中心，两端各内缩 8
    verifySamples(renderWith(QSize(120, 90),
                             [&](QPainter& p)
                             {
                                 painter.paintSeparator(p, QRect(40, 20, 48, 48), Qt::BottomEdge);
                             }),
                  {{64, 40, separator}, {59, 64, Qt::transparent}, {64, 27, Qt::transparent}});
    // 竖直 dock 画横线：y 取图标中心
    verifySamples(renderWith(QSize(120, 90),
                             [&](QPainter& p)
                             {
                                 painter.paintSeparator(p, QRect(20, 40, 48, 48), Qt::LeftEdge);
                             }),
                  {{40, 64, separator}, {59, 64, separator}, {40, 63, Qt::transparent}});
}

void SkinPainterTest::paintSeparator_usesConfiguredThickness()
{
    render::SkinSpec skin = makeBaseSkin();
    skin.metrics.separatorThickness = 3;
    const render::SkinPainter painter(skin);

    // 水平 dock 画竖线：线在图标主轴中央（x = 40 + 48/2 = 64），3px 覆盖 63..65；
    // 长度沿交叉轴（y），两端各内缩 8，所以取 y = 40 采样
    const QImage canvas =
        renderWith(QSize(120, 90),
                   [&](QPainter& p)
                   {
                       painter.paintSeparator(p, QRect(40, 20, 48, 48), Qt::BottomEdge);
                   });
    const QColor separator(255, 0, 255, 255);
    QCOMPARE(canvas.pixelColor(63, 40), separator);
    QCOMPARE(canvas.pixelColor(64, 40), separator);
    QCOMPARE(canvas.pixelColor(65, 40), separator);
    // 两侧紧邻像素必须透明：线宽不能溢出到 5px
    QCOMPARE(canvas.pixelColor(62, 40).alpha(), 0);
    QCOMPARE(canvas.pixelColor(66, 40).alpha(), 0);
}

void SkinPainterTest::paintRunDot_dotFillsGivenRect()
{
    const QColor dot(0, 200, 255, 255);
    render::SkinPainter painter(makeBaseSkin());
    // 几何由 dock::DockLayout::runDotRect 决定：绘制层只认矩形，四个方向只是矩形位置不同
    const QList<QRect> rects{QRect(120, 152, 4, 4), QRect(120, 96, 4, 4), QRect(92, 122, 4, 4),
                             QRect(152, 122, 4, 4)};
    for (const QRect& rect : rects)
    {
        const QImage canvas = renderWith(QSize(200, 180),
                                         [&](QPainter& p)
                                         {
                                             painter.paintRunDot(p, rect, 1.0);
                                         });
        QCOMPARE(alphaBoundingBox(canvas), rect);
        verifySamples(canvas, {{rect.center().x(), rect.center().y(), dot}});
    }
}

void SkinPainterTest::paintRunDot_imageUsesConfiguredImage()
{
    render::SkinSpec skin = makeBaseSkin();
    skin.runDot.kind = render::RunDotKind::Image;
    skin.runDot.image = m_runDotPng;
    render::SkinPainter painter(skin);
    const QRect dotRect(120, 150, 8, 8);
    const QImage canvas = renderWith(QSize(200, 180),
                                     [&](QPainter& p)
                                     {
                                         painter.paintRunDot(p, dotRect, 1.0);
                                     });
    QCOMPARE(alphaBoundingBox(canvas), dotRect);
    verifySamples(canvas,
                  {{120, 150, Qt::magenta}, {127, 157, Qt::magenta}, {119, 153, Qt::transparent}});
}

void SkinPainterTest::paintRunDot_missingImageFallsBackToDot()
{
    render::SkinSpec skin = makeBaseSkin();
    skin.runDot.kind = render::RunDotKind::Image;
    skin.runDot.image = m_tempDir.filePath(QStringLiteral("no-dot.png"));
    render::SkinPainter painter(skin);
    const QRect dotRect(120, 152, 4, 4);
    const QImage canvas = renderWith(QSize(200, 180),
                                     [&](QPainter& p)
                                     {
                                         painter.paintRunDot(p, dotRect, 1.0);
                                     });
    // 图片读不到：退回圆点，形状与位置仍由 dotRect 决定
    QCOMPARE(alphaBoundingBox(canvas), dotRect);
    verifySamples(canvas, {{dotRect.center().x(), dotRect.center().y(), QColor(0, 200, 255, 255)}});
}

void SkinPainterTest::painting_preservesCallerPainterState()
{
    render::SkinPainter painter(withBottomSegments(m_leftPng, m_middlePng, m_rightPng));
    QImage canvas(200, 120, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    QPainter target(&canvas);
    target.setOpacity(0.5);
    target.setPen(QPen(Qt::red, 3));
    target.setBrush(Qt::blue);
    target.setRenderHint(QPainter::Antialiasing, false);
    target.translate(7.0, 9.0);
    painter.paintBackground(target, QRect(0, 0, 100, 40), Qt::BottomEdge, 1.0);
    painter.paintHover(target, QRect(10, 10, 32, 32));
    painter.paintSeparator(target, QRect(10, 10, 32, 32), Qt::BottomEdge);
    painter.paintRunDot(target, QRect(10, 40, 4, 4), 1.0);
    QCOMPARE(target.opacity(), 0.5);
    QCOMPARE(target.pen().color(), QColor(Qt::red));
    QCOMPARE(target.pen().width(), 3);
    QCOMPARE(target.brush().color(), QColor(Qt::blue));
    QCOMPARE(target.renderHints().testFlag(QPainter::Antialiasing), false);
    QVERIFY(target.worldTransform() == QTransform().translate(7.0, 9.0));
    target.end();
    // 平移 (7,9) 生效：左段落在 (7,9) 处；调用方 0.5 透明度与皮肤 100% 相乘仍是 0.5
    verifySamples(canvas, {{12, 29, QColor(255, 0, 0, 128)}});
}

QTEST_MAIN(SkinPainterTest)

#include "tst_skinpainter.moc"
