/**
 * @file   SkinManager.hpp
 * @brief  当前皮肤的持有者：加载、用户覆盖、热加载与变更通知。
 *
 * @details
 * 窗口层不直接调用 SkinLoader：它只拿 SkinManager::skin() 返回的那一份
 * `const SkinSpec&` 来取颜色、图片与尺寸，并在 skinChanged() 后重绘。
 * 这样「当前用哪套皮肤」「用户的圆角与透明度覆盖」「皮肤文件被改后自动重载」
 * 三件事只有一处实现，四个窗口不必各自再算一遍。
 *
 * 生效结果 = 皮肤自带值 + 用户覆盖（覆盖优先，见 docs/skin-format.md §2）。
 * 加载失败（含标识为空、找不到、skin.json 损坏）一律退回代码内置的 Default，
 * 并把原因留在 lastError() 里，绝不抛异常，也不阻塞 dock 启动。
 *
 * @note
 * - 只依赖 QtCore + QtGui，不引入 QWidget：本类可以在无 GUI 的单测里直接构造。
 * - 热加载监视用户皮肤根目录、每套用户皮肤目录及其 skin.json；收到任一变化后启动
 *   300 ms 单次去抖定时器，到点才真正重载，避免编辑器一次保存触发多轮绘制。
 * - 皮肤目录增删后监视点会整组重算（QFileSystemWatcher 不跟踪新建/删除的路径）。
 * - 用户皮肤目录不存在属于首次运行的正常情况，不记 warning。
 *
 * @warning skinChanged() 只在**结果真的变化**时发；把本类当成「每次 apply 都刷屏」
 *          来用会导致窗口无谓重绘，不要为了强制刷新去改这里的判断。
 */

#pragma once

#include <QFileSystemWatcher>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#include "render/Skin.hpp"
#include "render/SkinLoader.hpp"

namespace my_dock::render
{
/**
 * @brief 当前皮肤的持有者：加载、用户覆盖、热加载与变更通知。
 */
class SkinManager : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造管理器：用内置 Default 起步，并挂上用户皮肤目录的监视点。
     * @param parent Qt 父子树中的父对象，可为 nullptr。
     * @note 构造函数不做磁盘重活，也不发 skinChanged()；真正加载由 apply() 触发。
     */
    explicit SkinManager(QObject* parent = nullptr);

    /**
     * @brief 析构：停止去抖定时器并撤掉文件监视点。
     */
    ~SkinManager() override;

    /**
     * @brief 应用皮肤与用户覆盖（设置变化或启动时调用一次即可）。
     * @param id 皮肤标识；空串或加载失败时退回 Default，并写 lastError()。
     * @param cornerRadius 圆角覆盖，<0 表示跟随皮肤。
     * @param opacity 透明度覆盖（0–100），<0 表示跟随皮肤。
     * @note 生效结果 = 皮肤自身值 + 覆盖（覆盖优先）；只在结果真的变化时发 skinChanged()。
     */
    void apply(const QString& id, qint32 cornerRadius, qint32 opacity);

    /// 当前生效的皮肤（已叠加用户覆盖）。
    const SkinSpec& skin() const;

    /// 当前生效的皮肤标识。
    QString currentId() const;

    /// 可用皮肤列表（用户目录优先，含内置），供右键菜单使用；内部缓存。
    QList<SkinInfo> availableSkins() const;

    /// 最近一次整体失败的原因；空串表示没有问题。
    QString lastError() const;

signals:
    /// 生效皮肤发生变化（换肤、覆盖调整、热加载成功都发）。
    void skinChanged();

private:
    /**
     * @brief 按标识与覆盖值重新加载，并按「结果是否变化」决定是否发 skinChanged()。
     * @param id 皮肤标识，可为空（按加载失败处理）。
     * @param cornerRadius 圆角覆盖，<0 表示跟随皮肤。
     * @param opacity 透明度覆盖，<0 表示跟随皮肤。
     */
    void applyInternal(const QString& id, qint32 cornerRadius, qint32 opacity);

    /**
     * @brief 重算监视点：用户皮肤根目录 + 每套用户皮肤目录（一层）及其 skin.json。
     * @note 差集更新：撤掉已经不需要的路径，补上新增的路径；目录不存在时只监视
     *       最近一个存在的上级目录，不记 warning。
     * @note 除了目录，还必须把每个皮肤目录里的 skin.json 单独加进监视：Windows 上
     *       监视目录只跟踪子项增删，改已有文件的内容收不到通知。
     */
    void refreshWatchedPaths();

    /// 收到任一被监视路径的变化：标脏皮肤列表并启动去抖定时器。
    void onWatchedPathChanged();

    /// 去抖定时器到点：重挂监视点后按当前标识与覆盖值重新加载。
    void onReloadTimeout();

    SkinSpec m_skin;      ///< 当前生效的皮肤（已叠加覆盖）
    QString m_currentId;  ///< 当前生效的皮肤标识（加载失败时是 default）
    /// 用户最近一次请求的皮肤标识：热加载按它重试，修好坏的 skin.json 后能自动回到原皮肤
    QString m_requestedId;
    qint32 m_userOverrideRadius{-1};           ///< 圆角覆盖，-1 表示跟随皮肤
    qint32 m_userOverrideOpacity{-1};          ///< 透明度覆盖，-1 表示跟随皮肤
    QString m_lastError;                       ///< 最近一次整体失败的原因，空串表示正常
    mutable QList<SkinInfo> m_availableSkins;  ///< 皮肤列表缓存，供 availableSkins() 复用
    mutable bool m_availableSkinsDirty{true};  ///< 缓存是否失效（皮肤目录增删时置位）
    QFileSystemWatcher m_watcher;              ///< 用户皮肤目录与各皮肤目录的变化监视
    QTimer m_reloadTimer;                      ///< 热加载去抖定时器（单次、300 ms）
};
}  // namespace my_dock::render
