/**
 * @file   WidgetDataStorage.hpp
 * @brief  单实例数据文件（`widget-data/<instanceId>.json`）的读写与防抖落盘。
 *
 * @details
 * 小部件每次 `WidgetStorage::write()` 都写盘会很吵：这里用「内存副本 + 防抖定时器」把同一
 * 秒内的连续改动合并成一次原子写。读取约定是「读当前内容」——防抖窗口内也返回内存里的
 * 最新副本，因此调用方不会读到过时的磁盘内容。
 *
 * @note 依赖 `WidgetStorage` 接口（它带 `render::SkinSpec`，因此本头文件并非只依赖 QtCore）；
 *       实现只做文件读写，可在无 GUI 用例里用临时目录驱动。
 * @note **只能在 GUI 线程使用**：防抖靠内部 `QTimer`，它带线程亲和性且需要事件循环——
 *       在没有事件循环的线程上 `write()` 永远不会自动落盘（只能显式 `flush()`）。
 * @note 单次写入上限 `kWidgetStorageMaxBytes`（512 KiB）。超限时 `write()` 返回 false 并记
 *       warning，**不截断内容、不改写旧文件**；调用方必须据此提示用户。
 * @note `read()` 读不到、超过上限或 JSON 损坏时返回空对象并记录原因，绝不抛异常。
 */
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QTimer>

#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"

namespace my_dock::widgets
{
/**
 * @brief 单个小部件实例的数据存储（1 秒防抖 + 原子写）。
 */
class WidgetDataStorage final : public WidgetStorage
{
public:
    /**
     * @brief 构造单实例存储。
     * @param filePath 数据文件绝对路径；父目录不存在时在首次落盘前创建。
     * @param debounceMs 防抖时长（毫秒），0 表示每次 write() 都立即启动一次到期写入。
     * @note 构造不做 IO：`read()` 才读盘，`write()` 才记录改动。
     */
    explicit WidgetDataStorage(QString filePath, qint32 debounceMs = kWidgetStorageDebounceMs);

    /**
     * @brief 析构：还有未落盘的改动时尝试 flush 一次，失败只记日志。
     * @note 正常卸载应显式调 `flush()`；析构里的兜底只是为了不让改动静默丢失。
     */
    ~WidgetDataStorage() override;

    /**
     * @brief 读取当前内容。
     * @return 当前内容：有待落盘的改动时返回内存里的最新副本，否则读磁盘；
     *         文件不存在、超限或损坏时返回空对象。
     * @note 与「读取当前内容」的约定一致：1 秒防抖窗口内 `read()` 也能拿到刚 `write()`
     *       的值，调用方不会读到一份过时的磁盘内容。
     */
    QJsonObject read() override;

    /**
     * @brief 请求写回内容（1 秒防抖）。
     * @param data 待写入内容。
     * @return 接受写入返回 true；序列化后超过 `kWidgetStorageMaxBytes` 时返回 false。
     * @note 拒绝时既不更新内存副本也不改动磁盘上的旧文件，定时器状态保持不变。
     */
    bool write(const QJsonObject& data) override;

    /**
     * @brief 立即落盘并取消防抖定时器。
     * @param error 可选错误输出，失败时写入中文原因。
     * @return 成功或没有待写内容返回 true。
     */
    bool flush(QString* error = nullptr) override;

    /// @brief 数据文件路径（绝对路径）。
    QString filePath() const;

    /// @brief 是否还有未落盘的改动。
    bool hasPendingWrite() const;

    /// @brief 丢弃未落盘的改动并停止定时器（实例被移除、或宿主决定不回写时用）。
    void discardPendingWrite();

private:
    QString m_filePath;     ///< 数据文件绝对路径
    QTimer m_timer;         ///< 防抖定时器；值成员，随存储对象一起析构
    QJsonObject m_pending;  ///< 待写入内容的内存副本，供防抖窗口内的 read() 使用
    QByteArray m_payload;   ///< 待写入的紧凑 JSON 字节，避免 flush 时重复序列化
    bool m_dirty{false};    ///< 是否有待落盘的改动
};
}  // namespace my_dock::widgets
