/**
 * @file   MenuTheme.cpp
 * @brief  右键菜单与弹出面板的样式表生成、菜单窗口外壳设置（实现见头文件说明）。
 *
 * @details 样式表里的数值与 `MenuTheme.hpp` 里的尺寸常量一一对应；
 *          改这里的同时要改文档，否则「文档说的」与「界面上看到的」会漂移。
 *          `applyMenuChrome()` 是本文件里唯一直接操作窗口属性的入口。
 */
#include <QColor>
#include <QMenu>

#include "render/Skin.hpp"
#include "ui/common/MenuTheme.hpp"

namespace my_dock::ui
{
namespace
{
/// 皮肤色缺失时的中性深色兜底：面板 / 边框 / 文字 / 次要文字 / 强调色。
QColor fallbackPanel()
{
    return QColor(32, 32, 36, 236);
}

QColor fallbackBorder()
{
    return QColor(255, 255, 255, 26);
}

QColor fallbackText()
{
    return QColor(236, 236, 236);
}

QColor fallbackTextDim()
{
    return QColor(154, 154, 154);
}

QColor fallbackAccent()
{
    return QColor(74, 144, 255, 235);
}

/// 滚动条粗细：样式表里的 `width` / `height` 与外部的 `panelScrollBarExtent()` 共用这一个值，
/// 用例断言的也是它，避免「代码写 8、用例断言别的数」两处漂移。
constexpr qint32 kScrollBarExtent = 8;

/**
 * @brief 取皮肤色，无效时用兜底色替换。
 * @param color 皮肤里配置的颜色。
 * @param fallback 兜底色。
 * @return 一定会返回有效色。
 */
QColor orElse(const QColor& color, const QColor& fallback)
{
    return color.isValid() ? color : fallback;
}

/**
 * @brief 由皮肤派生的一组颜色：菜单与对话框共用同一套取色与折算规则。
 *
 * @details 菜单和对话框必须「同一口径」，否则透明度档位一变，菜单变淡而对话框不变。
 *          因此这里把取色、兜底与 Alpha 折算集中到一处，两个样式表函数只负责排版。
 */
struct DerivedColors
{
    QColor panel;           ///< 面板背景
    QColor border;          ///< 面板边框
    QColor text;            ///< 主文字
    QColor textDim;         ///< 次要文字 / 禁用文字
    QColor hover;           ///< 菜单项悬停高亮
    QColor separator;       ///< 分隔线
    QColor surface;         ///< 控件底色（输入框 / 普通按钮）
    QColor surfaceHover;    ///< 控件悬停底色（明显强于 surface）
    QColor surfacePressed;  ///< 控件按下底色（强于悬停）
    QColor surfaceActive;   ///< 控件持续按下 / 拖拽中底色（强于 surfacePressed）
    QColor accent;          ///< 主按钮 / 滑杆已选段
    QColor onAccent;        ///< 主按钮文字（按强调色亮度选黑或白）
};

/**
 * @brief 用皮肤透明度的口径折算颜色。
 * @param color 已确保有效的颜色。
 * @param skin 当前皮肤。
 * @return 折算后的颜色。
 */
QColor faded(const QColor& color, const render::SkinSpec& skin)
{
    return render::blendedOpacity(color, skin.opacity);
}

/**
 * @brief 按皮肤派生颜色，所有字段都套用 `blendedOpacity`（与 SkinPainter 同一口径）。
 * @param skin 当前皮肤。
 * @return 派生结果；任何无效色都已替换为兜底色。
 */
DerivedColors derive(const render::SkinSpec& skin)
{
    DerivedColors colors;
    colors.panel = faded(orElse(skin.colors.panelBackground, fallbackPanel()), skin);
    colors.border = faded(
        orElse(skin.colors.panelBorder.isValid() ? skin.colors.panelBorder : skin.colors.border,
               fallbackBorder()),
        skin);
    colors.text = faded(orElse(skin.colors.text, fallbackText()), skin);
    colors.textDim = faded(orElse(skin.colors.textDim, fallbackTextDim()), skin);
    colors.hover = faded(orElse(skin.colors.hover, fallbackBorder()), skin);
    colors.separator = faded(orElse(skin.colors.separator, fallbackBorder()), skin);

    // 控件底色：皮肤里的 hover 通常只有 15% 左右透明度，直接当底色太淡。
    // 下限加在**折算前**的原始 hover 上，再统一按皮肤透明度折算：
    // 若加在折算后，opacity=0 时面板全透明、控件却仍有底色，破坏同一口径
    QColor base = orElse(skin.colors.hover, fallbackBorder());
    base.setAlpha(qMax(base.alpha(), 26));
    colors.surface = faded(base, skin);
    QColor hover = base;
    hover.setAlpha(qMin(255, base.alpha() + 34));
    colors.surfaceHover = faded(hover, skin);
    QColor pressed = base;
    pressed.setAlpha(qMin(255, base.alpha() + 60));
    colors.surfacePressed = faded(pressed, skin);
    // 「按住不放」比 hover / pressed 再强一档：数字框按钮与滚动条滑块的按下态用它。
    // 按下态只能用 surface 角色递进，不能拿 textDim 这类文字色当填充——
    // 箭头/滑块的对比度会掉到约 2:1（玻璃皮肤下按钮几乎变白）
    QColor active = base;
    active.setAlpha(qMin(255, base.alpha() + 96));
    colors.surfaceActive = faded(active, skin);

    // 强调色：皮肤里的 `selection` 是「淡淡的选中高亮」，饱和度低（如 #34FFFFFF），
    // 直接拿它当按钮底色会得到一块几乎透明的方块。这里只借用它的色相，
    // 饱和度不够时退回中性蓝，并把 Alpha 提到不透明档
    QColor accent = skin.colors.selection;
    if (!accent.isValid() || accent.hsvSaturation() < 60)
    {
        accent = fallbackAccent();
    }
    accent.setAlpha(235);
    colors.accent = faded(accent, skin);
    // 按钮文字按强调色亮度选黑/白，避免浅色强调色上出现白字白底的不可读组合
    colors.onAccent = colors.accent.lightnessF() > 0.6 ? QColor(32, 32, 32) : QColor(255, 255, 255);
    return colors;
}
}  // namespace

qint32 menuIconSize()
{
    return 16;
}

qint32 menuMinimumWidth()
{
    return 208;
}

qint32 panelScrollBarExtent()
{
    return kScrollBarExtent;
}

QColor menuTextColor(const render::SkinSpec& skin)
{
    // 与样式表同一口径：文字色也要乘皮肤透明度，否则菜单图标（用这个颜色染色）是满 Alpha、
    // 文字却是折算后的淡色，透明度一档两者就对不上
    return render::blendedOpacity(orElse(skin.colors.text, fallbackText()), skin.opacity);
}

QColor panelAccentColor(const render::SkinSpec& skin)
{
    return derive(skin).accent;
}

QColor panelSurfaceColor(const render::SkinSpec& skin)
{
    return derive(skin).surface;
}

QColor panelSurfaceHoverColor(const render::SkinSpec& skin)
{
    return derive(skin).surfaceHover;
}

QColor panelTextDimColor(const render::SkinSpec& skin)
{
    return derive(skin).textDim;
}

QString menuStyleSheet(const render::SkinSpec& skin)
{
    const DerivedColors colors = derive(skin);
    const qint32 iconSize = menuIconSize();

    // 行高 30 = 上下内边距 7 + 内容 16；左内边距 36 给图标留位，右内边距 28 给
    // 「快捷键提示 + 子菜单箭头」留位。图标尺寸从 menuIconSize() 插值，
    // 避免「解码尺寸」与「绘制尺寸」两处各写一个 16。
    return QStringLiteral(
               "QMenu{"
               "background-color:%1;"
               "border:1px solid %2;"
               "border-radius:10px;"
               "padding:6px;"
               "color:%3;"
               "}"
               "QMenu::item{"
               "background:transparent;"
               "padding:7px 28px 7px %7px;"
               "border-radius:8px;"
               "min-height:%8px;"
               "font-size:13px;"
               "}"
               "QMenu::item:selected{background-color:%4;}"
               "QMenu::item:disabled{color:%5;}"
               "QMenu::separator{height:1px;background:%6;margin:4px 10px;}"
               "QMenu::icon{left:12px;width:%8px;height:%8px;}")
        .arg(render::cssColor(colors.panel), render::cssColor(colors.border),
             render::cssColor(colors.text), render::cssColor(colors.hover),
             render::cssColor(colors.textDim), render::cssColor(colors.separator))
        .arg(iconSize + 20)
        .arg(iconSize);
}

QString panelStyleSheet(const render::SkinSpec& skin)
{
    const DerivedColors colors = derive(skin);

    return QStringLiteral(
               "QDialog#mydockPanelDialog{background:transparent;}"
               "QFrame#panel{"
               "background-color:%1;"
               "border:1px solid %2;"
               "border-radius:10px;"
               "}"
               "QFrame#panel QLabel{color:%3;background:transparent;font-size:13px;}"
               "QFrame#panel QLabel#title{font-size:20px;font-weight:600;}"
               "QFrame#panel QLabel#subtitle{font-size:12px;color:%7;}"
               "QFrame#panel QLabel#itemName{font-size:16px;font-weight:600;}"
               "QFrame#panel QLineEdit{"
               "background-color:%4;"
               "border:1px solid %2;"
               "border-radius:8px;"
               "padding:6px 8px;"
               "color:%3;"
               "font-size:12px;"
               "}"
               "QFrame#panel QPushButton{"
               "background-color:%4;"
               "border:none;"
               "border-radius:8px;"
               "color:%3;"
               "padding:7px 18px;"
               "font-size:13px;"
               "}"
               "QFrame#panel QPushButton#compact{padding:0px;}"
               "QFrame#panel QPushButton:hover{background-color:%5;}"
               "QFrame#panel QPushButton:pressed{background-color:%6;}"
               "QFrame#panel QPushButton:disabled{color:%7;}"
               "QFrame#panel QPushButton#primary{background-color:%8;color:%9;}"
               "QFrame#panel QPushButton#primary:hover{background-color:%10;}"
               "QFrame#panel QPushButton#primary:disabled{background-color:%4;color:%7;}"
               "QFrame#row{background-color:%4;border-radius:10px;}"
               "QFrame#panel QComboBox{"
               "background-color:%4;"
               "border:1px solid %2;"
               "border-radius:8px;"
               "padding:5px 10px;"
               "color:%3;"
               "font-size:13px;"
               "}"
               "QFrame#panel QToolButton{"
               "background:transparent;border:none;border-radius:8px;"
               "padding:6px 14px;color:%3;font-size:13px;"
               "}"
               "QFrame#panel QToolButton:hover{background-color:%5;}"
               "QFrame#panel QToolButton:checked{background-color:%4;}"
               "QScrollArea{background:transparent;border:none;}"
               "QScrollArea > QWidget > QWidget{background:transparent;}"
               // 滚动条：不写这段就退回系统默认样式，深色面板上会插进一条浅色控件。
               // 轨道透明、滑块是 surfaceHover 圆角色条（圆角 = 粗细的一半，
               // 改 kScrollBarExtent 时这里要跟着改成新粗细的一半）；
               // 上下箭头不显示（add-line / sub-line 宽高 0），两侧空白区
               // （add-page / sub-page）透明，剩下的整条轨道都能拖动。
               "QFrame#panel QScrollBar:vertical{"
               "background:transparent;"
               "width:%11px;"
               "margin:0px;"
               "border:none;"
               "}"
               "QFrame#panel QScrollBar:horizontal{"
               "background:transparent;"
               "height:%11px;"
               "margin:0px;"
               "border:none;"
               "}"
               "QFrame#panel QScrollBar::handle:vertical{"
               "background-color:%5;"
               "min-height:28px;"
               "border-radius:4px;"
               "}"
               "QFrame#panel QScrollBar::handle:horizontal{"
               "background-color:%5;"
               "min-width:28px;"
               "border-radius:4px;"
               "}"
               // 三档底色全部来自 surface 系列（默认 → hover → 按住），不用文字色当填充：
               // 文字色接近白，滑块与 handle/箭头的对比度会掉到约 2:1
               "QFrame#panel QScrollBar::handle:vertical:hover,"
               "QFrame#panel QScrollBar::handle:horizontal:hover{background-color:%6;}"
               "QFrame#panel QScrollBar::handle:vertical:pressed,"
               "QFrame#panel QScrollBar::handle:horizontal:pressed{background-color:%12;}"
               "QFrame#panel QScrollBar::add-line:vertical,"
               "QFrame#panel QScrollBar::sub-line:vertical,"
               "QFrame#panel QScrollBar::add-line:horizontal,"
               "QFrame#panel QScrollBar::sub-line:horizontal{"
               "width:0px;height:0px;background:transparent;border:none;"
               "}"
               "QFrame#panel QScrollBar::add-page:vertical,"
               "QFrame#panel QScrollBar::sub-page:vertical,"
               "QFrame#panel QScrollBar::add-page:horizontal,"
               "QFrame#panel QScrollBar::sub-page:horizontal{background:transparent;}"
               "QFrame#panel QScrollBar::up-arrow:vertical,"
               "QFrame#panel QScrollBar::down-arrow:vertical,"
               "QFrame#panel QScrollBar::left-arrow:horizontal,"
               "QFrame#panel QScrollBar::right-arrow:horizontal{"
               "width:0px;height:0px;background:transparent;"
               "}"
               "QFrame#panel QCheckBox{color:%3;font-size:13px;spacing:8px;}"
               "QComboBox QAbstractItemView{"
               "background-color:%1;"
               "color:%3;"
               "selection-background-color:%5;"
               "}"
               "QFrame#panel QSpinBox{"
               "background-color:%4;"
               "border:1px solid %2;"
               "border-radius:8px;"
               // 右内边距只留 2px：右侧那条 16px 宽的按钮带由 ::up-button 自己占位，
               // 文本区（SC_SpinBoxEditField）会自动让开按钮宽度，不必再留白
               "padding:4px 2px 4px 7px;"
               "color:%3;"
               "font-size:13px;"
               "}"
               // 数字框内部的 QLineEdit 会命中通用 QLineEdit 规则（自带边框、底色与 6px 内边距），
               // 在数字框里叠成「框中框」并把显示区挤小；这里抹平成纯文字区
               "QFrame#panel QSpinBox QLineEdit{"
               "background:transparent;"
               "border:none;"
               "padding:0px;"
               "color:%3;"
               "font-size:13px;"
               "}"
               // 上下按钮必须显式给几何：只设 padding 时 Qt 按原生样式推算按钮矩形，
               // 上调按钮会落到编辑区之外（实测「点上调没反应、点下调正常」）。
               // subcontrol-origin:border 让按钮贴住外框内侧，高度不写 = 各占一半。
               "QFrame#panel QSpinBox::up-button{"
               "subcontrol-origin:border;"
               "subcontrol-position:top right;"
               "width:16px;"
               "background-color:%5;"
               "border:none;"
               "border-left:1px solid %2;"
               "border-bottom:1px solid %2;"
               "border-top-right-radius:7px;"
               "}"
               "QFrame#panel QSpinBox::down-button{"
               "subcontrol-origin:border;"
               "subcontrol-position:bottom right;"
               "width:16px;"
               "background-color:%5;"
               "border:none;"
               "border-left:1px solid %2;"
               "border-bottom-right-radius:7px;"
               "}"
               "QFrame#panel QSpinBox::up-button:hover,"
               "QFrame#panel QSpinBox::down-button:hover{background-color:%6;}"
               // 按下态用 surface 角色再递进一档（surfaceActive），不要用 textDim：
               // 文字色当填充会让箭头（同为文字色）与按钮的对比度掉到约 2:1
               "QFrame#panel QSpinBox::up-button:pressed,"
               "QFrame#panel QSpinBox::down-button:pressed{background-color:%12;}"
               // 禁用态：按钮带退回控件底色（与输入区一致＝看不出可点），箭头用次要文字色
               "QFrame#panel QSpinBox::up-button:disabled,"
               "QFrame#panel QSpinBox::down-button:disabled{background-color:%4;}"
               // 箭头用 QSS 的「边框三角」画，不引入图片素材：左右边框给 4px 全透明，
               // 上/下边框给 5px 文字色，合成一个 8×5 的等腰三角。
               // 注意透明度必须写成 rgba(...,0) 而不是关键字 transparent：
               // 关键字等价于 Qt::transparent，Qt 会判定「相邻边不上色」而按矩形铺满上/下边框，
               // 画出来是一根横条而不是三角（见 qDrawBorder()/paintsOver() 的实现）。
               "QFrame#panel QSpinBox::up-arrow{"
               "width:0px;height:0px;"
               "border-left:4px solid rgba(255,255,255,0);"
               "border-right:4px solid rgba(255,255,255,0);"
               "border-bottom:5px solid %3;"
               "}"
               "QFrame#panel QSpinBox::down-arrow{"
               "width:0px;height:0px;"
               "border-left:4px solid rgba(255,255,255,0);"
               "border-right:4px solid rgba(255,255,255,0);"
               "border-top:5px solid %3;"
               "}"
               // 禁用箭头用次要文字色，与禁用按钮的底色拉开一点点层次但仍明显弱于可用态
               "QFrame#panel QSpinBox::up-arrow:disabled{"
               "width:0px;height:0px;"
               "border-left:4px solid rgba(255,255,255,0);"
               "border-right:4px solid rgba(255,255,255,0);"
               "border-bottom:5px solid %7;"
               "}"
               "QFrame#panel QSpinBox::down-arrow:disabled{"
               "width:0px;height:0px;"
               "border-left:4px solid rgba(255,255,255,0);"
               "border-right:4px solid rgba(255,255,255,0);"
               "border-top:5px solid %7;"
               "}"
               "QFrame#panel "
               "QSlider::groove:horizontal{height:4px;background:%4;border-radius:2px;}"
               "QFrame#panel QSlider::sub-page:horizontal{background:%8;border-radius:2px;}"
               "QFrame#panel QSlider::handle:horizontal{"
               "width:12px;margin:-5px 0;border-radius:6px;background:%3;"
               "}")
        .arg(render::cssColor(colors.panel), render::cssColor(colors.border),
             render::cssColor(colors.text), render::cssColor(colors.surface),
             render::cssColor(colors.surfaceHover), render::cssColor(colors.surfacePressed),
             render::cssColor(colors.textDim), render::cssColor(colors.accent),
             render::cssColor(colors.onAccent))
        .arg(render::cssColor(colors.accent.lighter(112)))
        .arg(kScrollBarExtent)
        .arg(render::cssColor(colors.surfaceActive));
}

/**
 * @brief 给弹出菜单套上「无边框 + 分层窗口」外壳（实现见头文件说明）。
 * @param menu 目标菜单。
 */
void applyMenuChrome(QMenu& menu)
{
    menu.setWindowFlags(menu.windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    menu.setAttribute(Qt::WA_TranslucentBackground);
}
}  // namespace my_dock::ui
