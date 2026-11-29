/**
 * @file   SysMonWidget.cpp
 * @brief  系统监控小部件的实现：图标位图缓存 + 行几何 + 1 Hz 采样驱动的绘制。
 *
 * @details
 * 纯函数（字面量格式化、占位符、显示条件与位掩码）都在 `SysMonWidget.hpp` 里，
 * 本文件只负责三件事：
 * 1. **图标位图**：按行载入 内置图标并按文字色着色，按设备像素缓存成 QPixmap；
 * 2. **行几何**：按内容区、行数与文本预算算好图标/文本/进度条的矩形；
 * 3. **采样驱动**：1 Hz 定时器里采一次样、重建文本与几何缓存，绘制路径只贴缓存。
 *
 * @note
 * - 采样在 GUI 线程按 1 Hz 同步进行：`SystemStatsSampler` 的查询都是只读的
 *   `GetSystemTimes` / `GlobalMemoryStatusEx` / `GetDiskFreeSpaceExW` / `GetIfTable2`，
 *   单次在百微秒量级（见 SystemStats.hpp），不需要另起线程。
 * - 图标与字体只在设置变化、换肤、尺寸变化与首次显示时重建：绘制路径里没有 SVG 解码，
 *   也没有 `QIcon::paint` 与 `QFontMetrics`（本仓库有过 10 图标每帧 10 ms 的教训）。
 * - 若运行环境缺少 SVG 解码插件或图标资源，
 *   `QIcon(":/icons/ui/*.svg")` 返回空图标；此时用 `paintFallbackGlyph()` 现场画一个
 *   同语义的线框图标，仍走同一份按尺寸缓存的 QPixmap。启用 Qt Svg 后会自动换成真实图标。
 *
 * @warning `paintContent()` 是本文件唯一的绘制入口：只允许 `drawPixmap` / `drawText` /
 *          `fillRect`，不得在这里格式化字符串或分配大对象。
 */
#include <QFont>
#include <QIcon>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSize>
#include <QString>
#include <QtGlobal>
#include <QtMath>
#include <utility>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/items/SysMonWidget.hpp"
#include "widgets/items/WidgetItemStyle.hpp"

namespace my_dock::widgets
{
namespace
{
/// 进度条长度占内容区宽度的百分比。
constexpr qint32 kBarWidthPercent = 38;

/// 进度条最小宽度（逻辑像素）：再窄就看不出比例了，宁可整行不画进度条。
constexpr qint32 kMinBarWidthPx = 18;

/// 图标边长下限与上限（逻辑像素）：受行高约束，行高很小时图标不能再小。
constexpr qint32 kMinIconSizePx = 10;
constexpr qint32 kMaxIconSizePx = 22;

/// 皮肤没有配文字色时的兜底文字色（深色皮肤上的浅灰）。
inline QColor fallbackTextColor()
{
    return QColor(0xE0, 0xE0, 0xE0);
}

/**
 * @brief 字号自适应用的样本串：比任何实际标签都宽。
 * @return 样本文本；`fitTextToBox()` 用它选出「最宽的行也放得下」的字号。
 * @note 网络行是全部件最宽的标签（`↓888.8 MB/s ↑888.8 MB/s`），用它做样本后
 *       其余行必然放得下，四行字号统一。
 */
inline QString widestSampleText()
{
    return QStringLiteral("↓888.8 MB/s ↑888.8 MB/s");
}

/**
 * @brief 把位图整体染成一个颜色，保留原有 Alpha 形状。
 * @param source 源位图（任意颜色，通常是黑色线条）。
 * @param tint 目标颜色。
 * @param devicePixelRatio 目标设备的像素比。
 * @return 已着色并设置 DPR 的位图；源位图为空或颜色无效时原样返回。
 * @note 用 `CompositionMode_SourceIn`：目标像素 = 源色 × 目标 Alpha，正好保留线条形状。
 *       只在缓存重建时调用，不要在绘制路径里调。
 */
QPixmap tintPixmap(const QPixmap& source, const QColor& tint, qreal devicePixelRatio)
{
    if (source.isNull() || !tint.isValid())
    {
        return source;
    }
    // 先转成图像再着色：QImage 与 QPixmap 的 DPR 语义不同，直接在 QPixmap 上 drawPixmap
    // 会按源的 DPR 缩放，得不到 1:1 的拷贝
    QImage image = source.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    {
        QPainter painter(&image);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(image.rect(), tint);
    }
    QPixmap tinted = QPixmap::fromImage(image);
    tinted.setDevicePixelRatio(devicePixelRatio);
    return tinted;
}

/**
 * @brief 画一个与 内置图标同语义的线框兜底图标。
 * @param painter 目标画笔（坐标系是位图设备像素）。
 * @param row 行标识，决定画哪一个。
 * @param size 位图边长。
 * @param tint 线条颜色。
 * @note 只在 SVG 不可用（当前构建没有 Qt Svg 模块）时走这条路：几何全部按边长比例给，
 *       因此任何尺寸下笔画粗细与留白都一致。
 */
void paintFallbackGlyph(QPainter& painter, SysMonRow row, qreal size, const QColor& tint)
{
    QPen pen(tint);
    pen.setWidthF(qMax(1.0, size * 0.09));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    switch (row)
    {
        case SysMonRow::Cpu:
            // 芯片：外框 + 内芯 + 四根引脚
            painter.drawRoundedRect(QRectF(size * 0.2, size * 0.2, size * 0.6, size * 0.6),
                                    size * 0.1, size * 0.1);
            painter.drawRect(QRectF(size * 0.38, size * 0.38, size * 0.24, size * 0.24));
            painter.drawLine(QPointF(size * 0.5, size * 0.06), QPointF(size * 0.5, size * 0.2));
            painter.drawLine(QPointF(size * 0.5, size * 0.8), QPointF(size * 0.5, size * 0.94));
            painter.drawLine(QPointF(size * 0.06, size * 0.5), QPointF(size * 0.2, size * 0.5));
            painter.drawLine(QPointF(size * 0.8, size * 0.5), QPointF(size * 0.94, size * 0.5));
            break;
        case SysMonRow::Memory:
            // 内存条：长条 + 芯片隔断 + 底部金手指
            painter.drawRoundedRect(QRectF(size * 0.1, size * 0.3, size * 0.8, size * 0.34),
                                    size * 0.06, size * 0.06);
            for (qint32 index = 1; index <= 3; ++index)
            {
                const qreal x = size * (0.1 + 0.2 * static_cast<qreal>(index));
                painter.drawLine(QPointF(x, size * 0.33), QPointF(x, size * 0.61));
            }
            for (qint32 index = 0; index < 4; ++index)
            {
                const qreal x = size * (0.24 + 0.18 * static_cast<qreal>(index));
                painter.drawLine(QPointF(x, size * 0.64), QPointF(x, size * 0.74));
            }
            break;
        case SysMonRow::Disk:
            // 硬盘：圆角长条 + 指示灯
            painter.drawRoundedRect(QRectF(size * 0.12, size * 0.32, size * 0.76, size * 0.36),
                                    size * 0.1, size * 0.1);
            painter.setBrush(tint);
            painter.drawEllipse(QPointF(size * 0.74, size * 0.5), size * 0.06, size * 0.06);
            painter.setBrush(Qt::NoBrush);
            break;
        case SysMonRow::Network:
            // 网络：球体 + 赤道 + 经线
            painter.drawEllipse(QPointF(size * 0.5, size * 0.5), size * 0.34, size * 0.34);
            painter.drawLine(QPointF(size * 0.16, size * 0.5), QPointF(size * 0.84, size * 0.5));
            painter.drawEllipse(QPointF(size * 0.5, size * 0.5), size * 0.15, size * 0.34);
            break;
    }
}
}  // namespace

QPixmap loadTintedIcon(const QString& path, qint32 logicalSize, qreal devicePixelRatio,
                       const QColor& tint)
{
    if (path.isEmpty() || logicalSize <= 0)
    {
        return QPixmap();
    }
    const QIcon icon(path);
    if (icon.isNull())
    {
        return QPixmap();
    }
    // 必须用 (QSize, qreal) 这个重载：Qt 自己按 DPR 换算设备像素并设置位图的 DPR。
    // 三参数的 pixmap(QSize, Mode, State) 会再乘一次应用 DPR，传放大后的尺寸就会乘两次。
    const QPixmap source = icon.pixmap(QSize(logicalSize, logicalSize), devicePixelRatio);
    if (source.isNull())
    {
        return QPixmap();
    }
    return tintPixmap(source, tint, devicePixelRatio);
}

SysMonWidget::SysMonWidget(WidgetContext* context) : WidgetWindow(nullptr)
{
    if (context != nullptr)
    {
        setContext(context);
    }
    setWidgetType(WidgetType::SysMon);
    // setContext() 期间用的是基类初值（Clock）的几何，这里按 SysMon 尺寸重建一次缓存
    rebuildGeometry();
    rebuildIcons();
}

SysMonWidget::~SysMonWidget()
{
    // 定时器由宿主托管，但回调捕获了 this：析构前必须注销，否则窗口销毁后仍可能被调用
    if (m_timerId != 0 && context() != nullptr)
    {
        context()->clearTimer(m_timerId);
    }
    m_timerId = 0;
}

WidgetWindow* SysMonWidget::create(WidgetContext* context)
{
    return new SysMonWidget(context);
}

#ifdef MYDOCK_TESTING
QList<SysMonLine> SysMonWidget::linesForTesting() const
{
    return m_lines;
}

bool SysMonWidget::timerActiveForTesting() const
{
    return m_timerId != 0;
}

qsizetype SysMonWidget::iconCountForTesting() const
{
    qsizetype count = 0;
    for (const QPixmap& icon : m_icons)
    {
        if (!icon.isNull())
        {
            count += 1;
        }
    }
    return count;
}

bool SysMonWidget::layoutReadyForTesting(SysMonRow row) const
{
    return !m_layouts[static_cast<qsizetype>(row)].textRect.isEmpty();
}

void SysMonWidget::refreshForTesting()
{
    refreshSample();
}
#endif

void SysMonWidget::applySettings(const QJsonObject& settings)
{
    m_settings = SysMonSettings::fromJson(settings);

    // 只换盘符，不重建采样器：差值基准要跨设置变化保留，否则 CPU 与速率会重新无效一次
    m_sampler.setDisk(m_settings.disk);

    if (m_timerId == 0 && !m_disposed && context() != nullptr)
    {
        m_timerId = context()->setInterval(kSysMonRefreshIntervalMs,
                                           [this]()
                                           {
                                               onTick();
                                           });
    }

    // 立刻采一次：内存与磁盘马上有真实数据，CPU 与网络按契约先显示占位符。
    // 几何只在「可见行集合变化」时由 refreshSample() 重建，避免重复算一遍字号与矩形
    refreshSample();
    rebuildIcons();
}

void SysMonWidget::onSkinChanged(const render::SkinSpec& skin)
{
    Q_UNUSED(skin)
    // 基类已经把皮肤透明度折算进 textColor()，这里只做「有效色兜底」与本部件内部缓存
    const QColor text = textColor();
    m_textColor = text.isValid() ? text : fallbackTextColor();
    m_barColor = m_textColor;
    // 进度条底色是更淡的同色：走 E1 的 dimmedColor()，与其它内置小部件同一套口径
    m_trackColor = dimmedColor(m_textColor, 0.25);
    rebuildIcons();
}

void SysMonWidget::onDispose()
{
    m_disposed = true;
    if (m_timerId != 0 && context() != nullptr)
    {
        context()->clearTimer(m_timerId);
    }
    m_timerId = 0;
}

void SysMonWidget::onTick()
{
    if (m_disposed)
    {
        return;
    }
    refreshSample();
    update();
}

void SysMonWidget::refreshSample()
{
    const win::SystemStatsSample sample = m_sampler.sample();
    m_lines = buildSysMonLines(m_settings, sample);

    // 按「可见行集合」而不是行数判断：行数不变但组合变了（隐藏 CPU 又显示磁盘）时，
    // 新出现的行还没有几何缓存，必须重建
    const quint32 mask = sysMonRowMask(m_settings);
    if (mask != m_visibleRowMask)
    {
        m_visibleRowMask = mask;
        rebuildGeometry();
    }
}

void SysMonWidget::rebuildGeometry()
{
    const QRect content = contentRect();
    const qsizetype count = m_lines.size();
    m_font = font();

    if (count <= 0 || content.width() <= 0 || content.height() <= 0)
    {
        m_iconSize = 0;
        return;
    }

    const qint32 rowHeight = qMax<qint32>(1, content.height() / static_cast<qint32>(count));
    const qint32 gap = qMax<qint32>(2, rowHeight / 6);
    // 图标不超过行高：极端小的窗口里宁可图标变小，也不能让它压到相邻行上
    const qint32 iconSize =
        qMin(qBound(kMinIconSizePx, rowHeight * 2 / 3, kMaxIconSizePx), rowHeight);

    // 进度条只在「图标 + 两段间隙 + 最小条宽」都放得下时才画：
    // 否则 qBound 会出现 min > max（debug 断言、release 越界），窄窗口退化成只画文字
    const qint32 barRoom = content.width() - iconSize - 2 * gap;
    const bool barsFit = barRoom >= kMinBarWidthPx;
    const qint32 barWidth =
        barsFit ? qBound(kMinBarWidthPx, content.width() * kBarWidthPercent / 100, barRoom) : 0;

    // 文本预算：带进度条的行最窄，字号按它选，四行共用同一号字体
    const qreal textBudget = static_cast<qreal>(qMax<qint32>(0, content.width() - iconSize - gap)) -
                             static_cast<qreal>(barsFit ? (barWidth + gap) : 0);
    const FittedText fitted = fitTextToBox(
        font(), widestSampleText(), qMax<qint32>(kMinFittedPixelSize, qRound(rowHeight * 0.65)),
        textBudget, static_cast<qreal>(rowHeight));
    m_font = fitted.font;
    m_iconSize = iconSize;

    for (qsizetype index = 0; index < count; ++index)
    {
        const SysMonLine& line = m_lines.at(index);
        const auto row = static_cast<qsizetype>(line.row);

        // 行带：最后一行吃掉整除余数，四行始终铺满内容区
        const qint32 top = content.top() + static_cast<qint32>(index) * rowHeight;
        const qint32 bottom = (index + 1 == count) ? content.bottom() : top + rowHeight - 1;
        const QRect rowRect(content.left(), top, content.width(),
                            qMax<qint32>(1, bottom - top + 1));

        RowLayout layout;
        layout.iconTopLeft =
            QPoint(rowRect.left(), rowRect.top() + (rowRect.height() - iconSize) / 2);
        qint32 textRight = rowRect.right();
        if (line.progress >= 0.0 && barsFit)
        {
            const qint32 barHeight = qMax<qint32>(3, rowHeight / 8);
            const qint32 barTop = rowRect.center().y() - barHeight / 2;
            layout.barRect = QRect(rowRect.right() - barWidth + 1, barTop, barWidth, barHeight);
            textRight = layout.barRect.left() - gap;
        }
        const qint32 textLeft = rowRect.left() + iconSize + gap;
        layout.textRect = QRect(textLeft, rowRect.top(), qMax<qint32>(0, textRight - textLeft + 1),
                                rowRect.height());
        m_layouts[row] = layout;
    }
}

void SysMonWidget::rebuildIcons()
{
    if (m_iconSize <= 0)
    {
        return;
    }
    // 只在罕见时机调用（设置变化 / 换肤 / 尺寸变化 / 首次显示），因此不做命中判断：
    // 直接就着当前尺寸与文字色重建，绘制路径永远只贴这里的结果
    const qreal dpr = devicePixelRatioF();
    for (qint32 row = 0; row < kSysMonRowCount; ++row)
    {
        const auto rowValue = static_cast<SysMonRow>(row);
        QPixmap icon = loadTintedIcon(sysMonRowIconPath(rowValue), m_iconSize, dpr, m_textColor);
        if (icon.isNull())
        {
            // SVG 不可用（当前构建没有 Qt Svg 模块）：现场画同语义的线框图标
            const qint32 physical = qMax<qint32>(1, qRound(static_cast<qreal>(m_iconSize) * dpr));
            QPixmap painted(physical, physical);
            painted.setDevicePixelRatio(dpr);
            painted.fill(Qt::transparent);
            QPainter painter(&painted);
            painter.setRenderHint(QPainter::Antialiasing, true);
            paintFallbackGlyph(painter, rowValue, static_cast<qreal>(physical), m_textColor);
            painter.end();
            icon = painted;
        }
        m_icons[static_cast<qsizetype>(row)] = icon;
    }
}

void SysMonWidget::paintContent(QPainter& painter, const QRect& contentRect)
{
    // 几何与文本都在采样 / 尺寸变化时算好：这里只贴位图、画文本与进度条
    Q_UNUSED(contentRect)
    if (m_lines.isEmpty())
    {
        return;
    }

    painter.setFont(m_font);
    painter.setPen(m_textColor);
    for (const SysMonLine& line : std::as_const(m_lines))
    {
        const auto row = static_cast<qsizetype>(line.row);
        const RowLayout& layout = m_layouts[row];

        const QPixmap& icon = m_icons[row];
        if (!icon.isNull())
        {
            painter.drawPixmap(layout.iconTopLeft, icon);
        }

        if (line.progress >= 0.0 && layout.barRect.isValid())
        {
            painter.fillRect(layout.barRect, m_trackColor);
            const qint32 filled =
                qRound(line.progress * static_cast<qreal>(layout.barRect.width()));
            if (filled > 0)
            {
                painter.fillRect(QRect(layout.barRect.left(), layout.barRect.top(), filled,
                                       layout.barRect.height()),
                                 m_barColor);
            }
        }

        if (!layout.textRect.isEmpty())
        {
            painter.drawText(layout.textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                             line.text);
        }
    }
}

void SysMonWidget::resizeEvent(QResizeEvent* event)
{
    WidgetWindow::resizeEvent(event);
    // 缩放档位改变几何：行高、字号、图标尺寸与进度条宽度都要跟着重算
    rebuildGeometry();
    rebuildIcons();
}

void SysMonWidget::showEvent(QShowEvent* event)
{
    WidgetWindow::showEvent(event);
    // 首次显示后 DPR 才稳定：按真实像素比补一次图标位图
    rebuildGeometry();
    rebuildIcons();
}

namespace
{
/**
 * @brief 把本小部件登记进内置注册表（契约 §10.4）。
 * @note 注册发生在静态初始化期，只存描述与函数指针，不碰 QWidget 与文件系统。
 *       内置小部件都不联网，`requiresNetwork` 恒为 false。
 */
const ::my_dock::widgets::WidgetRegistrar s_registrar(
    ::my_dock::widgets::WidgetDescriptor{WidgetType::SysMon, false, QSize()},
    &SysMonWidget::create);
}  // namespace
}  // namespace my_dock::widgets
