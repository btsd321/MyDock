/**
 * @file   DockModel.hpp
 * @brief  dock 配置模型：条目列表的加载、落盘与默认值。
 *
 * @details
 * 配置为单个 JSON 文件，默认位于 QStandardPaths::AppConfigLocation 下，
 * 结构如下：
 * @code
 * {
 *   "version": 1,
 *   "items": [
 *     {"id": "...", "name": "...", "class": "app", "target": "...", "icon": "", "note": ""}
 *   ]
 * }
 * @endcode
 * 这里只保留 dock 布局需要的字段，行为开关后续按模块拆分为独立小节。
 *
 * @note
 * - 落盘使用 QSaveFile 原子写，避免异常退出留下半个文件。
 * - 文件不存在时自动写入默认条目，保证首次启动即可用。
 */
#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

#include "core/DockItem.hpp"
#include "core/DockSettings.hpp"

namespace my_dock::core
{
/**
 * @brief dock 条目集合与持久化入口。
 *
 * 该类刻意不继承 QObject：它只做数据读写，UI 通过返回值刷新。
 * 等到需要实时同步（多窗口、拖拽重排）再引入信号，避免过早耦合。
 */
class DockModel
{
public:
    /**
     * @brief 构造模型。
     * @param filePath 配置文件路径；默认使用 defaultFilePath()。
     */
    explicit DockModel(QString filePath = defaultFilePath());

    /**
     * @brief 从配置文件加载条目。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功返回 true；文件损坏或不可读返回 false。
     * @note 文件不存在视为首次运行：写入默认条目并返回 true。
     */
    bool load(QString* error = nullptr);

    /**
     * @brief 原子写回配置文件。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功返回 true。
     */
    bool save(QString* error = nullptr) const;

    /**
     * @brief 获取当前条目列表。
     * @return 只读引用，生命周期与模型一致。
     */
    const QList<DockItem>& items() const;

    /**
     * @brief 整体替换条目列表。
     * @param items 新条目列表。
     * @note 只修改内存，落盘需显式调用 save()。
     */
    void setItems(const QList<DockItem>& items);

    /**
     * @brief 获取行为开关。
     * @return 当前设置的只读引用。
     */
    const DockSettings& settings() const;

    /**
     * @brief 替换行为开关。
     * @param settings 新设置。
     * @note 只修改内存，落盘需显式调用 save()。
     */
    void setSettings(const DockSettings& settings);

    /**
     * @brief 获取配置文件路径。
     * @return 构造时确定的绝对路径。
     */
    QString filePath() const;

    /**
     * @brief 上一次 load() 是否因为「读」失败而不可信。
     * @return 文件损坏 / 不可读 / 没有可用条目时返回 true；文件不存在（首次运行）返回 false。
     * @note 读失败后内存里是默认设置，并不代表用户的真实配置；调用方据此避免按默认值
     *       去覆盖外部状态（例如自启动注册表项），`save()` 也会拒绝写盘。
     * @note 首次运行时写默认配置失败也会让 load() 返回 false，但本标志保持 false：
     *       那种情况下内存里的默认设置就是「要用的设置」，之后重试写盘是合理的。
     */
    bool loadFailed() const;

    /**
     * @brief 计算默认配置文件路径。
     * @return 形如 <AppConfigLocation>/dock.json 的路径。
     */
    static QString defaultFilePath();

    /**
     * @brief 生成首次启动使用的默认条目。
     * @return 指向系统自带工具的一组条目，便于验证启动链路。
     */
    static QList<DockItem> defaultItems();

    /**
     * @brief 删除后若条目清空，则恢复默认图标集。
     * @param items 删除后的条目列表。
     * @return items 非空时原样返回；为空时返回 defaultItems()。
     * @note 首次加载（配置损坏回退）与删除到空都走这条规则，二者共用同一实现；
     *       放在这里而不是窗口里，是为了能无 GUI 单测。
     */
    static QList<DockItem> withDefaultsIfEmpty(QList<DockItem> items);

    /**
     * @brief 把条目序列化为 JSON 对象。
     * @param item 待序列化的条目。
     * @return 用于写入 items 数组的对象。
     */
    static QJsonObject toJson(const DockItem& item);

    /**
     * @brief 从 JSON 对象还原条目。
     * @param object items 数组中的单个对象。
     * @return 还原后的条目；缺少必填字段时返回空 id 的条目，由调用方过滤。
     */
    static DockItem fromJson(const QJsonObject& object);

private:
    QString m_filePath;       ///< 配置文件绝对路径
    QList<DockItem> m_items;  ///< 当前条目列表
    DockSettings m_settings;  ///< 自动隐藏 / 工作区预留等行为开关
    /// 本次 load() 是否执行过配置迁移（v1→v2 的默认边 / 默认条目，v2→v3 的放大默认值，
    /// v3→v4 的列表菜单图标）；迁移成功后立刻写回文件，避免每次启动重跑
    bool m_migratedConfig{false};
    /// 本次实例是否经历过「加载失败」：置位后拒绝写盘，避免用内存里的空列表覆盖用户配置
    bool m_loadFailed{false};
};
}  // namespace my_dock::core
