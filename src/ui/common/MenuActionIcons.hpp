/**
 * @file   MenuActionIcons.hpp
 * @brief  右键菜单动作到图标的唯一映射表。
 *
 * @details
 * 菜单项的图标路径集中在这里，避免同一个动作在 DockWindow、FolderMenu 等几个调用点
 * 各写一份 `:/icons/ui/*.svg` 字符串。图标全部来自 内置Icons v3.52.0（MIT），
 * 登记见 [THIRD_PARTY_NOTICES.md]；**不使用第三方 Dock 的任何素材**，只按语义挑同义图标。
 *
 * 内置图标是 `stroke="currentColor"` 的黑色描边，Qt 的 SVG 渲染器不会解析
 * `currentColor`，直接用会得到「深色面板上的黑色图标」= 看不见。因此这里按调用方给的
 * 文字色把图标**染色**后再交给 QMenu（与 `WeatherWidget` / `SysMonWidget` 用
 * `CompositionMode_SourceIn` 染色的做法一致）。
 *
 * @note 当前 vcpkg 的 Qt 已启用 `qtsvg`，SVG 能正常解码；一旦运行环境缺 SVG 插件，
 *       本文件返回**空 QIcon**，调用方据此退回纯文字菜单项（与菜单的纯文字兜底一致），
 *       这样不会给每一项留出同样宽的空白图标位。解码失败只记一条 `qCWarning`。
 * @note 本类的静态缓存**只允许在 GUI 线程使用**（与 QIcon / QPixmap 的线程约束一致）。
 */
#pragma once

#include <QColor>
#include <QIcon>
#include <QList>

namespace my_dock::ui
{
/**
 * @brief 菜单动作，决定取哪张图标。
 *
 * @note 末尾的 `Count` 是哨兵，不参与映射；新增动作时把它插在 `Count` 之前，
 *       `allMenuActions()` 里的一致性断言会在编译期发现漏改。
 */
enum class MenuAction
{
    Open,           ///< 打开
    AddIcon,        ///< 添加图标（子菜单父项）
    AddCustomFile,  ///< 自定义添加
    AddFolder,      ///< 添加文件夹
    DeleteIcon,     ///< 删除图标
    IconSettings,   ///< 图标设置
    DockSettings,   ///< Dock 设置
    HideDock,       ///< 隐藏 Dock
    QuitDock,       ///< 退出 Dock
    LaunchPad,      ///< 打开启动台
    Widgets,        ///< 小部件
    Hotkey,         ///< 快捷键设置
    AddFolderMenu,  ///< 新建文件夹菜单
    AppCenter,      ///< 应用中心
    Lock,           ///< 锁定
    Sleep,          ///< 睡眠
    SignOut,        ///< 注销
    Restart,        ///< 重启
    Shutdown,       ///< 关机
    Count,          ///< 哨兵：动作个数（不是真实动作，不要映射图标）
};

/**
 * @brief 按枚举顺序列出全部动作。
 * @return 与 `MenuAction` 取值一一对应的动作列表（不含 `Count`）。
 * @note 供用例遍历「每个动作都必须有可解码图标」；实现里有 `static_assert`
 *       校验列表长度与枚举个数一致，新增枚举值漏改这里会直接编译失败。
 */
QList<MenuAction> allMenuActions();

/**
 * @brief 取某个菜单动作的图标。
 * @param action 菜单动作。
 * @param tint 图标描边颜色（一般传皮肤的主文字色）；无效色表示不染色。
 * @param dpr 目标像素比；<= 0 时取主屏像素比。位图按它显式光栅化并写进缓存键，
 *            跨屏换缩放时不会复用旧档位。
 * @return 能真正解码出位图的图标；解不出来时返回空图标（调用方按无图标处理）。
 * @note 结果按「动作 + 染色」缓存（QMenu 会反复取 16px 位图，QIcon 自身也按 DPR 缓存）；
 *       换肤换了文字色时会命中不同的缓存项，不会沿用上一次的染色。
 */
QIcon menuIcon(MenuAction action, const QColor& tint = QColor(), qreal dpr = 0.0);

#ifdef MYDOCK_TESTING
namespace detail
{
/**
 * @brief 实际执行过解码（未命中缓存）的次数。
 * @return 累计解码次数。
 * @note 仅供 `tests/support/ui/common/MenuActionIconsTestApi.hpp` 转发；用例通过
 *       `MenuActionIconsTestApi::decodeCount()` 访问，生产代码不要调用。
 */
qsizetype menuIconDecodeCount();
}  // namespace detail
#endif
}  // namespace my_dock::ui
