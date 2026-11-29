/**
 * @file   Skin.hpp
 * @brief  皮肤数据契约：SkinSpec 与配套枚举。
 *
 * @details
 * 本文件只有类型定义，不含业务逻辑，也不依赖 QWidget 与 Win32：数据层
 * （render/SkinLoader）、绘制层（render/SkinPainter）、集成层（render/SkinManager）
 * 与四个窗口共用同一份结构，避免各自再定义一份字段导致 JSON 语义漂移。
 * 字段的 JSON 键名、取值范围、默认值与回退规则见 [docs/skin-format.md]，
 * 两者必须同步修改。
 *
 * 依赖方向：`render` 只依赖 `core` 与 Qt Gui，由 CMake 目标链接关系强制，
 * 因此这里不出现 HWND、QWidget 等更高层或更底层的类型；颜色与路径用 Qt Gui 类型。
 *
 * @note
 * - 图片路径字段存放的是**已解析**的路径：内置皮肤为 `:/skins/<id>/...` 资源路径，
 *   用户皮肤为绝对文件路径。路径解析与越界校验由 SkinLoader 负责，绘制层不碰路径规则。
 * - 三段式背景的字段名用「左 / 中 / 右」：水平 dock 时对应屏幕上的左、
 *   中、右；竖直 dock 时 left 表示主轴起始端（上端），right 表示结束端（下端）。
 * - 颜色一律带 Alpha，QT 的 `#AARRGGBB` 书写顺序与 QColor::name(QColor::HexArgb) 一致。
 */

#pragma once

#include <QColor>
#include <QString>
#include <Qt>

namespace my_dock::render
{
/**
 * @brief 三段式背景中段的填充方式。
 */
enum class SegmentFill : qint32
{
    Stretch = 0,  ///< 把中段图片拉伸到目标长度，适合渐变与纯色条
    Tile = 1      ///< 按图片原始尺寸平铺，适合纹理与噪点
};

/**
 * @brief 窗口背景的模糊方式（亚克力由 win::WindowBackdrop 落地）。
 */
enum class BackdropKind : qint32
{
    None = 0,    ///< 不模糊，只用皮肤颜色与图片
    Acrylic = 1  ///< 系统亚克力模糊；系统不支持时由调用方退回纯色半透明
};

/**
 * @brief 运行指示（运行点）的样式。
 */
enum class RunDotKind : qint32
{
    Dot = 0,   ///< 用 runDot.color 画实心圆点
    Image = 1  ///< 贴 runDot.image 指定的图片（按 runDot.size 缩放）
};

/**
 * @brief 单个停靠方向的三段式背景图片。
 *
 * @details
 * 三段齐全时按「两端固定、中段平铺或拉伸」绘制；三段全空表示该方向没有图片，
 * 由绘制层退回圆角加颜色。皮肤可以只给部分方向配图，缺图方向由 SkinPainter
 * 按 docs/skin-format.md 的回退规则从底边推导。
 */
struct SkinBackground
{
    QString left;                            ///< 起始端图片路径（已解析）
    QString middle;                          ///< 中段图片路径（已解析）
    QString right;                           ///< 结束端图片路径（已解析）
    SegmentFill fill{SegmentFill::Stretch};  ///< 中段填充方式

    /**
     * @brief 判断该方向是否没有配置任何背景图片。
     * @return 三段路径都为空时返回 true。
     */
    bool isEmpty() const
    {
        return left.isEmpty() && middle.isEmpty() && right.isEmpty();
    }

    /**
     * @brief 判断该方向是否配齐了三段背景图片。
     * @return 三段路径都非空时返回 true。
     * @note 只配了一两段属于无效配置，SkinLoader 会整段丢弃并记录日志。
     */
    bool isComplete() const
    {
        return !left.isEmpty() && !middle.isEmpty() && !right.isEmpty();
    }
};

/**
 * @brief 四个停靠方向的三段式背景集合。
 */
struct SkinBackgrounds
{
    SkinBackground bottom;  ///< 底边（基准方向）
    SkinBackground top;     ///< 顶边
    SkinBackground left;    ///< 左边（三段沿竖直方向排列）
    SkinBackground right;   ///< 右边（三段沿竖直方向排列）
};

/**
 * @brief 按停靠边取三段式背景。
 * @param backgrounds 四个方向的背景集合。
 * @param edge 停靠边；非法组合值按底边处理，与 DockLayout / AutoHide 的兜底一致。
 * @return 该方向的背景配置引用，生命周期同 backgrounds。
 */
inline const SkinBackground& backgroundFor(const SkinBackgrounds& backgrounds, Qt::Edge edge)
{
    switch (edge)
    {
        case Qt::TopEdge:
            return backgrounds.top;
        case Qt::LeftEdge:
            return backgrounds.left;
        case Qt::RightEdge:
            return backgrounds.right;
        case Qt::BottomEdge:
        default:
            return backgrounds.bottom;
    }
}

/**
 * @brief 皮肤的尺寸与间距参数（逻辑像素）。
 *
 * @note 主轴 = 图标排列方向（水平 dock 的 x / 竖直 dock 的 y），
 *       交叉轴 = dock 条厚度方向。mainAxisPadding 与 crossAxisPadding 直接对应
 *       dock::DockLayout::Metrics 的 horizontalPadding 与 verticalPadding。
 */
struct SkinMetrics
{
    qint32 mainAxisPadding{16};   ///< 主轴两端内边距
    qint32 crossAxisPadding{12};  ///< 交叉轴两端内边距
    qint32 iconSpacing{12};       ///< 相邻图标间距
    qint32 cornerRadius{18};      ///< 背景圆角半径（颜色绘制与图片圆角一致）
    qint32 borderWidth{1};        ///< 颜色绘制时的边框宽度，0 表示不画边框
    qint32 hoverInset{4};         ///< 悬停高亮相对图标矩形的外扩量
    qint32 hoverRadius{10};       ///< 悬停高亮圆角半径
    qint32 separatorInset{8};     ///< 间隔符两端相对图标矩形的内缩量
    /// 分隔线线宽的合法区间：读取（SkinJson）与绘制（SkinPainter）共用同一对边界
    static constexpr qint32 kMinSeparatorThickness = 1;
    static constexpr qint32 kMaxSeparatorThickness = 8;
    qint32 separatorThickness{3};  ///< 分隔线线宽（逻辑像素，见上面两个边界）
};

/**
 * @brief 皮肤的各状态颜色（全部带 Alpha）。
 *
 * @note dock 相关字段用于主 dock 与文件夹子 dock；panel 字段用于弹出面板
 *       （FolderMenu、ThumbnailView）；launchpad 字段用于启动台。
 */
struct SkinColors
{
    QColor background;               ///< dock 背景填充（无背景图片时使用）
    QColor border;                   ///< dock 边框
    QColor hover;                    ///< 悬停 / 选中高亮底色
    QColor separator;                ///< 间隔符线条
    QColor text;                     ///< 主文字（图标名、菜单项）
    QColor textDim;                  ///< 次要文字（禁用项、占位提示）
    QColor panelBackground;          ///< 弹出面板背景（文件夹菜单、窗口预览条）
    QColor panelBorder;              ///< 弹出面板边框
    QColor selection;                ///< 启动台选中项底色
    QColor placeholder;              ///< 启动台图标未预热时的占位块
    QColor label;                    ///< 启动台图标名文字
    QColor labelShadow;              ///< 启动台图标名阴影
    QColor emptyText;                ///< 启动台空结果的提示文字
    QColor pageDot;                  ///< 启动台分页点（未选中）
    QColor pageDotActive;            ///< 启动台分页点（当前页）
    QColor wallpaperFallbackTop;     ///< 壁纸不可用时渐变底色（上）
    QColor wallpaperFallbackBottom;  ///< 壁纸不可用时渐变底色（下）
};

/**
 * @brief 运行指示样式。
 */
struct SkinRunDot
{
    RunDotKind kind{RunDotKind::Dot};  ///< 圆点或图片
    QColor color;                      ///< 圆点颜色（Image 模式忽略）
    QString image;                     ///< 图片路径（已解析；Dot 模式为空）
    qint32 size{4};                    ///< 直径或图片边长
    /// 图标（含悬停放大后的实际绘制矩形）外缘到运行点中心的距离，沿屏幕外侧方向
    qint32 offset{6};
};

/**
 * @brief 按皮肤透明度折算颜色的 Alpha。
 * @param color 皮肤里配置的颜色。
 * @param opacityPercent 透明度百分比 0–100。
 * @return Alpha 折算后的颜色；无效色原样返回。
 * @note 颜色绘制的实际 Alpha = round(color.alpha() * opacityPercent / 100)
 *       （见 docs/skin-format.md §5）。SkinPainter 画背景 / 悬停 / 间隔符 / 运行点时用它，
 *       文件夹菜单、窗口预览条与启动台这些直接用 QPainter 画颜色的窗口也用它，
 *       保证「透明度」档位对所有窗口的效果一致。
 */
inline QColor blendedOpacity(const QColor& color, qint32 opacityPercent)
{
    if (!color.isValid())
    {
        return color;
    }
    const qint32 percent = qBound(0, opacityPercent, 100);
    if (percent >= 100)
    {
        return color;
    }
    QColor result = color;
    result.setAlpha(
        qRound(static_cast<qreal>(color.alpha()) * static_cast<qreal>(percent) / 100.0));
    return result;
}

/**
 * @brief 把颜色转成样式表里的 `#AARRGGBB` 字符串。
 * @param color 待转换颜色。
 * @return 颜色串；无效色返回空串（QSS 会忽略该声明）。
 * @note 菜单、面板与各对话框的样式表共用这一个实现，避免同一份取色规则出现多份副本。
 */
inline QString cssColor(const QColor& color)
{
    return color.isValid() ? color.name(QColor::HexArgb) : QString();
}

/**
 * @brief 一套皮肤的完整描述。
 *
 * @note
 * - 值语义：换肤时整体替换，用户调整的透明度与圆角由 SkinManager 叠加到
 *   这份结构上再交给绘制层，绘制层不读设置。
 * - 字段默认值分两类：`opacity` / `metrics` / `backdrop` / `runDot` 的数值在结构体里
 *   给出了默认值；**颜色没有结构体级默认值**（默认构造是无效色），一份完整可用的皮肤
 *   必须来自 `SkinLoader::defaultSpec()` 或从 skin.json 加载，否则绘制层会跳过无效色。
 */
struct SkinSpec
{
    QString id;           ///< 皮肤标识：目录名，用于持久化与日志
    QString displayName;  ///< 右键菜单显示名；缺省时等于 id
    qint32 opacity{100};  ///< 背景不透明度百分比 0–100，叠加在颜色 Alpha 与图片上
    BackdropKind backdrop{BackdropKind::None};  ///< 背景模糊方式
    SkinMetrics metrics;                        ///< 尺寸与间距
    SkinBackgrounds backgrounds;                ///< 四个方向的三段式背景
    SkinColors colors;                          ///< 各状态颜色
    SkinRunDot runDot;                          ///< 运行指示样式
};
}  // namespace my_dock::render
