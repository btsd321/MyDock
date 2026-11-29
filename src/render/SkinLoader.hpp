/**
 * @file   SkinLoader.hpp
 * @brief  皮肤数据层：扫描皮肤目录、读取 skin.json、按契约校验并降级。
 *
 * @details
 * 一套皮肤 = 一个目录 + 一个 skin.json + 若干 PNG，目录名即 SkinSpec::id。
 * 本类是纯静态工具类，不持有状态、不依赖 QWidget 与 Win32，可以在无 GUI 的
 * 单元测试里直接调用。字段的 JSON 键名、取值范围、默认值与回退规则见
 * [docs/skin-format.md]，两者必须同步修改。
 *
 * @note
 * - 解析顺序「用户目录 → 内置资源 → 代码内置 Default」：用户皮肤解析失败时直接退回
 *   Default，**不会**回退到同名的内置皮肤，避免用户误以为改的是内置皮肤。
 * - `error` 只在**整体失败**时非空：skin.json 缺失 / 超过大小上限 / 打开失败 / JSON
 *   解析失败 / 顶层不是对象。其余问题（未知键、类型不符、数值越界、颜色非法、图片
 *   不可用、某方向分段不全）只降级对应字段或方向，并写 `mydock.skin` 的 qCWarning，
 *   `error` 保持空串，因此调用方不能拿 error 是否为空判断「有没有告警」。
 * - 图片路径在这里解析成 `:/skins/<id>/...` 资源路径或绝对文件路径（见 Skin.hpp 的
 *   约定），绘制层不再判断路径合法性。
 * - 内置资源 `:/skins/` 由 qrc 提供，缺失时静默跳过（自定义构建可能裁掉）。
 *
 * @warning 本类无内部状态、自身可重入，但 error 输出参数由调用方持有，不要跨线程共享。
 */

#pragma once

#include <QList>
#include <QString>
#include <QStringView>

#include "render/Skin.hpp"

namespace my_dock::render
{
/**
 * @brief 皮肤列表项：右键菜单展示所需的最小信息。
 */
struct SkinInfo
{
    QString id;           ///< 皮肤标识（目录名），用于 load() 与持久化
    QString displayName;  ///< 显示名；skin.json 里没有 name 时等于 id
};

/**
 * @brief 皮肤加载器：读 skin.json、校验降级、枚举可用皮肤。
 */
class SkinLoader
{
public:
    SkinLoader() = delete;  ///< 纯静态工具类，禁止实例化

    /**
     * @brief 取代码内置的 Default 皮肤。
     * @return 与 docs/skin-format.md §9 默认值一致的皮肤；四个方向的背景全空，
     *         由绘制层退回「圆角 + 颜色」。
     */
    static SkinSpec defaultSpec();

    /**
     * @brief 枚举可用皮肤：先扫用户目录，再扫内置资源，同名时用户皮肤覆盖内置。
     * @return 按 id 升序的皮肤列表；内置资源不存在时只返回用户皮肤，不算错误。
     */
    static QList<SkinInfo> availableSkins();

    /**
     * @brief 按标识加载皮肤。
     * @param id 皮肤标识（目录名）：1–64 字符，不含 `\` `/` `:` 与 `..`。
     * @param error 可选输出参数；失败时写入中文原因，成功时清空。
     * @return 加载成功时为该皮肤；标识非法、找不到或解析失败时为 defaultSpec()。
     */
    static SkinSpec load(QStringView id, QString* error = nullptr);

    /**
     * @brief 从指定目录加载皮肤（不参与「用户目录 / 内置资源」查找）。
     * @param directory 皮肤目录的绝对路径，或以 `:` 开头的资源路径。
     * @param error 可选输出参数；整体失败时写入中文原因，成功时清空。
     * @return 解析结果；文件缺失、配置过大、JSON 损坏或顶层不是对象时为 defaultSpec()。
     * @note 本函数**信任调用方**：不校验目录名能否当 id（load() 与 availableSkins() 已经在
     *       入口处过 validateSkinId()），`SkinSpec::id` 直接取目录名。这样 QTemporaryDir
     *       之类的随机目录名也能正常加载，便于单测与调试。
     */
    static SkinSpec loadFromDirectory(const QString& directory, QString* error = nullptr);

    /**
     * @brief 取用户皮肤根目录。
     * @return `<本地数据目录>/my_dock/skins` 的绝对路径（正斜杠、无尾部分隔符）。
     * @note 本地数据目录取自
     *       `QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)`：
     *       Windows 上是 `%LOCALAPPDATA%`，并跟随平台与 QStandardPaths 测试模式重定向
     *       （单测打开测试模式后只会落到临时目录）。取不到时退回
     *       `QDir::homePath()/my_dock/skins` 并记 warning，保证返回值始终是绝对路径。
     * @note 目录不存在时也返回路径，由调用方决定是否创建。
     */
    static QString userSkinDirectory();
};
}  // namespace my_dock::render
