/**
 * @file   LaunchPadItemsStore.hpp
 * @brief  启动台用户条目的持久化：launchpad-items.json 的原子读写与归一化。
 *
 * @details
 * 配置文件位于 `QStandardPaths::AppConfigLocation` 下的 `launchpad-items.json`，结构：
 * @code
 * {
 *   "version": 1,
 *   "items": [
 *     {"id": "1a2b3c4d", "name": "记事本", "target": "C:/Windows/notepad.exe",
 *      "iconPath": "", "iconIndex": -1, "order": 0}
 *   ],
 *   "settings": {
 *     "iconSize": 72, "cellSizePercent": 200, "areaPercent": 80, "showNames": true,
 *     "backgroundSource": "system", "backgroundColor": "#12141a",
 *     "backgroundPath": "", "backgroundBlur": 0, "backgroundOpacity": 100,
 *
 * "backgroundAudioEnabled": false, "backgroundAudioVolume": 70
 *   }
 * }
 * @endcode
 * 归一化规则（加载与写盘共用一份实现，避免两边漂移）：
 * - `id` 为空补一个 8 位 UUID 片段；与已收录条目重复时重新生成（记日志）。
 * - `name` 为空时用 `QFileInfo(target).completeBaseName()` 兜底；仍为空（例如 URL 没有
 *   文件段）再退到文件名，最后退到 target 本身，保证界面上不会出现无名条目。
 * - `target` 必须是 URL 或存在的绝对路径；加载时不可用的条目丢弃并记日志。
 * - `order` 按记录值稳定排序后压实成连续的 0..n-1。
 * - 最多收录 `kMaxLaunchPadItems`（500）条，超出的尾部条目截断并记日志。
 * - `backgroundSource` 缺失时按旧语义推断：`backgroundPath` 非空 → `image`，空 → `system`；
 *   `backgroundColor` 非法（不是 `#rrggbb`）时回退默认色。
 *
 * 与加载路径的一处有意差异：**写盘不丢弃 target 不可用的条目**。用户条目可能指向
 * U 盘或网络位置，写盘时文件短暂不可达不应把条目从配置里静默删掉；这类条目留在
 * 文件里，由下次加载时的可达性校验决定去留。
 *
 * @note
 * - 只用 QSaveFile 原子写；损坏、版本不支持的配置整体拒绝加载并保留原文件，
 *   不在失败时覆盖用户数据。
 * - 本文件只依赖 QtCore，可无 GUI 单测。
 */
#pragma once

#include <QList>
#include <QLoggingCategory>
#include <QString>
#include <optional>

#include "launcher/LaunchPadItem.hpp"
#include "launcher/LaunchPadModel.hpp"

/// 用户条目存储层的日志分类（字符串见 LaunchPadItemsStore.cpp）。
Q_DECLARE_LOGGING_CATEGORY(lcLaunchPadStore)

namespace my_dock::launcher
{
/**
 * @brief 用户条目配置文件读写器。
 *
 * @details 无状态（除文件路径外），可反复构造；读写都是同步调用，调用方负责放到
 *          后台线程（读写都是同步调用）。
 */
class LaunchPadItemsStore final
{
public:
    /**
     * @brief 构造读写器。
     * @param filePath 配置文件路径；默认使用 defaultFilePath()。
     */
    explicit LaunchPadItemsStore(QString filePath = defaultFilePath());

    /**
     * @brief 计算默认配置文件路径。
     * @return 形如 `<AppConfigLocation>/launchpad-items.json` 的路径。
     */
    static QString defaultFilePath();

    /**
     * @brief 获取当前配置文件路径。
     * @return 构造时传入（或默认计算）的绝对路径。
     */
    QString filePath() const;

    /**
     * @brief 从配置文件加载并归一化条目。
     * @param items 输出参数：成功时写入归一化后的条目；失败时保持原值不动。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功（含文件不存在，按空集合处理）返回 true；
     *         文件不可读、超过 8 MiB 上限、读取中途失败、JSON 损坏、根节点不是对象、
     *         版本不支持或 items 不是数组返回 false。
     * @note 单条条目字段有问题只丢弃该条并记日志，不影响整体加载。
     */
    bool load(QList<LaunchPadItem>& items, QString* error = nullptr) const;

    /**
     * @brief 连同观感设置一起加载。
     * @param items 输出参数：归一化后的条目。
     * @param settings 输出参数：设置段；缺失时写入默认值，非空时一定被赋值。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 成功（含文件不存在）返回 true；失败时 items 与 settings 都保持原值。
     * @note 设置段里越界的数值会被夹到合法区间，非法类型逐字段回退默认值；
     *       旧配置里残留的 `rows` / `columns` 键直接忽略（启动台已是单页流式布局）。
     */
    bool load(QList<LaunchPadItem>& items, LaunchPadSettings* settings,
              QString* error = nullptr) const;

    /**
     * @brief 归一化后原子写回配置文件。
     * @param items 待写入条目。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 写入并提交成功返回 true。
     * @note 写入前跑一遍归一化（id / 名称 / order / 条数上限），
     *       但保留 target 暂时不可达的条目，见文件头说明。
     * @note 这个重载**不修改设置段**：它会先读回文件里已有的 settings 再写回
     *       （read-modify-write），因此「只改条目」的调用方不会把用户的背景 / 图标设置抹掉。
     */
    bool save(const QList<LaunchPadItem>& items, QString* error = nullptr) const;

    /**
     * @brief 连同观感设置一起写回。
     * @param items 待写入条目。
     * @param settings 待写入设置（图标、槽位、放置区域、背景等）。
     * @param error 可选输出参数，失败时写入可读的中文错误描述。
     * @return 写入并提交成功返回 true。
     * @note 设置与条目同一个文件、同一次原子写。
     */
    bool save(const QList<LaunchPadItem>& items, const LaunchPadSettings& settings,
              QString* error = nullptr) const;

private:
    /**
     * @brief 内部实现：设置段可选，nullopt 表示这次写盘不带设置段。
     * @param items 待写入条目。
     * @param settings 可选设置。
     * @param error 可选错误输出。
     * @return 写入并提交成功返回 true。
     */
    bool save(const QList<LaunchPadItem>& items, const std::optional<LaunchPadSettings>& settings,
              QString* error) const;

    QString m_filePath;  ///< 配置文件绝对路径
};
}  // namespace my_dock::launcher
