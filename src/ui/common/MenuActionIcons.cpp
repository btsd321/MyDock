/**
 * @file   MenuActionIcons.cpp
 * @brief  菜单动作图标的映射、染色、解码缓存与失效告警（实现见头文件说明）。
 */
#include <QGuiApplication>
#include <QHash>
#include <QLoggingCategory>
#include <QPainter>
#include <QPixmap>
#include <QScreen>
#include <QSize>
#include <QString>
#include <array>
#include <utility>

#include "ui/common/MenuActionIcons.hpp"
#include "ui/common/MenuTheme.hpp"

Q_LOGGING_CATEGORY(lcMenuIcons, "mydock.menuicons")

namespace my_dock::ui
{
namespace
{
/**
 * @brief 动作对应的资源路径。
 * @param action 菜单动作。
 * @return `:/icons/ui/<name>.svg`；`Count` 或未覆盖的动作返回空串。
 */
QString iconResource(MenuAction action)
{
    switch (action)
    {
        case MenuAction::Open:
            return QStringLiteral(":/icons/ui/folder-open.svg");
        case MenuAction::AddIcon:
            return QStringLiteral(":/icons/ui/plus.svg");
        case MenuAction::AddCustomFile:
            return QStringLiteral(":/icons/ui/file-plus.svg");
        case MenuAction::AppCenter:
            return QStringLiteral(":/icons/ui/apps.svg");
        case MenuAction::AddFolder:
        case MenuAction::AddFolderMenu:
            return QStringLiteral(":/icons/ui/folder-plus.svg");
        case MenuAction::DeleteIcon:
            return QStringLiteral(":/icons/ui/trash.svg");
        case MenuAction::IconSettings:
            return QStringLiteral(":/icons/ui/adjustments.svg");
        case MenuAction::DockSettings:
            return QStringLiteral(":/icons/ui/settings.svg");
        case MenuAction::HideDock:
            return QStringLiteral(":/icons/ui/eye-off.svg");
        case MenuAction::QuitDock:
            return QStringLiteral(":/icons/ui/door-exit.svg");
        case MenuAction::LaunchPad:
            return QStringLiteral(":/icons/ui/rocket.svg");
        case MenuAction::Widgets:
            return QStringLiteral(":/icons/ui/layout-dashboard.svg");
        case MenuAction::Hotkey:
            return QStringLiteral(":/icons/ui/keyboard.svg");
        case MenuAction::Lock:
            return QStringLiteral(":/icons/ui/lock.svg");
        case MenuAction::Sleep:
            return QStringLiteral(":/icons/ui/moon-stars.svg");
        case MenuAction::SignOut:
            return QStringLiteral(":/icons/ui/logout.svg");
        case MenuAction::Restart:
            return QStringLiteral(":/icons/ui/refresh.svg");
        case MenuAction::Shutdown:
            return QStringLiteral(":/icons/ui/power.svg");
        case MenuAction::Count:
            break;
    }
    return {};
}

/**
 * @brief 把图标位图按给定颜色染色。
 * @param source 已解码的原始位图（黑色描边、透明背景）。
 * @param tint 目标颜色；无效色时原样返回。
 * @return 染色后的位图。
 * @note 用 `CompositionMode_SourceIn`：只保留源像素的 alpha，用 tint 填充颜色，
 *       与 `WeatherWidget` / `SysMonWidget` 的 内置图标染色方式一致。
 */
QPixmap tinted(const QPixmap& source, const QColor& tint)
{
    if (!tint.isValid() || source.isNull())
    {
        return source;
    }
    QPixmap result(source.size());
    result.setDevicePixelRatio(source.devicePixelRatio());
    result.fill(Qt::transparent);
    QPainter painter(&result);
    painter.drawPixmap(0, 0, source);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(result.rect(), tint);
    painter.end();
    return result;
}

/// 实际执行过的解码次数（含失败探测），用例据此验证缓存命中。
qsizetype gDecodeCount = 0;

/// 动作清单：顺序必须与枚举一致（下面两条 static_assert 分别钉住长度与逐项顺序）。
constexpr std::array<MenuAction, 19> kMenuActions = {
    MenuAction::Open,          MenuAction::AddIcon,    MenuAction::AddCustomFile,
    MenuAction::AddFolder,     MenuAction::DeleteIcon, MenuAction::IconSettings,
    MenuAction::DockSettings,  MenuAction::HideDock,   MenuAction::QuitDock,
    MenuAction::LaunchPad,     MenuAction::Widgets,    MenuAction::Hotkey,
    MenuAction::AddFolderMenu, MenuAction::AppCenter,  MenuAction::Lock,
    MenuAction::Sleep,         MenuAction::SignOut,    MenuAction::Restart,
    MenuAction::Shutdown,
};

/// 列表长度必须等于枚举里的动作个数（Count 哨兵本身不占一项）。
static_assert(kMenuActions.size() == static_cast<size_t>(MenuAction::Count),
              "MenuAction 与 kMenuActions 长度不一致：新增动作时两处都要改");

/**
 * @brief 校验清单第 index 项就是枚举值 index。
 * @param index 待校验下标。
 * @return 一致返回 true。
 * @note 在编译期展开，连「顺序写错」一起拦住。
 */
constexpr bool actionOrderMatches(qsizetype index)
{
    return index >= static_cast<qsizetype>(kMenuActions.size()) ||
           static_cast<qsizetype>(kMenuActions[static_cast<size_t>(index)]) == index;
}

/**
 * @brief 校验清单每一项都等于自己的下标。
 * @param indices 由 `std::make_index_sequence<kMenuActions.size()>` 展开的下标序列。
 * @return 全部一致返回 true。
 * @note 用折叠表达式遍历，增删动作时不需要手工对齐一长串 `actionOrderMatches(n)`。
 */
template <std::size_t... Indices>
constexpr bool actionOrderMatchesAll(std::index_sequence<Indices...> indices)
{
    static_cast<void>(indices);
    return (actionOrderMatches(static_cast<qsizetype>(Indices)) && ...);
}

static_assert(actionOrderMatchesAll(std::make_index_sequence<kMenuActions.size()>{}),
              "kMenuActions 的顺序必须与 MenuAction 的枚举值一致");
}  // namespace

QList<MenuAction> allMenuActions()
{
    return {kMenuActions.begin(), kMenuActions.end()};
}

#ifdef MYDOCK_TESTING
namespace detail
{
qsizetype menuIconDecodeCount()
{
    return gDecodeCount;
}
}  // namespace detail
#endif

QIcon menuIcon(MenuAction action, const QColor& tint, qreal dpr)
{
    // 动作 + 染色 组成缓存键：换肤换了文字色会命中不同项，不会沿用上次的染色。
    // 缓存里存空 QIcon 表示「已确认解码不出来」，避免每次弹菜单都重试并重复告警。
    static QHash<QPair<QPair<qsizetype, QRgb>, qint32>, QIcon> cache;
    // DPR 也进键：QIcon 里的位图带生成时的像素比，跨屏换缩放后会变糊
    // 调用方给的 dpr 优先（菜单显示在哪块屏就用哪块屏的像素比）；
    // 没给时退回主屏，最后退回 1.0
    qreal effectiveDpr = dpr;
    if (effectiveDpr <= 0.0)
    {
        const QScreen* screen = QGuiApplication::primaryScreen();
        effectiveDpr = (screen != nullptr) ? screen->devicePixelRatio() : 1.0;
    }
    const qint32 dprKey = qRound(effectiveDpr * 100.0);
    const QPair<qsizetype, QRgb> actionKey(static_cast<qsizetype>(action), tint.rgba());
    const QPair<QPair<qsizetype, QRgb>, qint32> key(actionKey, dprKey);
    const auto cached = cache.constFind(key);
    if (cached != cache.constEnd())
    {
        return cached.value();
    }

    const QString path = iconResource(action);
    QIcon icon;
    if (!path.isEmpty())
    {
        // 解码计数只用于用例：证明缓存命中时不重建 QIcon
        ++gDecodeCount;
        icon = QIcon(path);
        // 缺 SVG 插件时 QIcon 构造不会失败，但 pixmap() 为空：必须解码探测，
        // 否则 QMenu 会给每一项留出等宽的空白图标位
        const qint32 size = menuIconSize();
        // 显式传 dpr：3 参数 pixmap() 会按应用级 DPR 缩放，混合 DPI 下会拿到错误档位
        const QPixmap probe = icon.pixmap(QSize(size, size), effectiveDpr);
        if (probe.isNull())
        {
            qCWarning(lcMenuIcons) << "menu icon is not decodable:" << path;
            icon = QIcon();
        }
        else if (tint.isValid())
        {
            // 用染色后的位图重建 QIcon。QIcon(QPixmap) 只保存这一张位图，
            // 因此必须按目标 DPR 光栅化，缓存键里也带同一个 DPR
            icon = QIcon(tinted(probe, tint));
        }
    }
    cache.insert(key, icon);
    return icon;
}
}  // namespace my_dock::ui
