/**
 * @file   RecycleBin.hpp
 * @brief  回收站：空/满状态查询、清空、系统双帧图标与变化监听。
 *
 * @details
 * RECYCLE 条目：图标随回收站空/满切换两帧，右键可清空。
 * - 状态查询走 SHQueryRecycleBinW（合计所有驱动器），在线程池中执行，不阻塞 GUI 线程；
 * - 变化监听走 SHChangeNotifyRegister，挂在一个仅收消息的隐藏窗口上；
 * - 外壳通知对回收站这种虚拟文件夹并不保证送达，因此另有低频兜底轮询，
 *   调用方也可以在 dock 被唤出时主动 refresh()。
 *
 * @note
 * - 所有函数只能在 GUI 线程调用（消息窗口与 QPixmap 都有线程亲和性）。
 * - 窗口句柄以 WId 传入，头文件不暴露 windows.h。
 *
 * @warning emptyRecycleBin(confirm=false) 会不经确认直接删除，只用于测试。
 */
#pragma once

#include <qwindowdefs.h>

#include <QFutureWatcher>
#include <QIcon>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtGlobal>

namespace my_dock::win
{
/**
 * @brief 一次回收站查询的结果。
 */
struct RecycleBinState
{
    bool valid{false};    ///< 查询是否成功；失败时其余字段无意义
    qint64 itemCount{0};  ///< 条目数（所有驱动器合计）
    qint64 sizeBytes{0};  ///< 占用字节数
};

/**
 * @brief 同步查询回收站状态。
 * @return 查询结果；失败时 valid 为 false。
 * @warning 可能涉及多块磁盘，耗时不确定；GUI 线程请使用 RecycleBinMonitor。
 */
RecycleBinState queryRecycleBin();

/**
 * @brief 清空回收站。
 * @param owner 确认框与进度框的父窗口句柄（QWidget::winId()），可为 0。
 * @param confirm true 时由系统弹出确认框；false 时直接删除（仅测试使用）。
 * @param error 可选错误输出。
 * @return 已清空返回 true；用户取消、回收站本来为空或删除失败返回 false。
 */
bool emptyRecycleBin(WId owner, bool confirm, QString* error = nullptr);

/**
 * @brief 取系统回收站图标（空 / 满两帧）。
 * @param full true 取满的图标。
 * @return 256px 系统图标；提取失败时返回空 QIcon，由调用方兜底。
 */
QIcon recycleBinStockIcon(bool full);

/**
 * @brief 回收站状态监听器：外壳通知 + 兜底轮询，状态变化时发出信号。
 */
class RecycleBinMonitor : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造未启动的监听器。
     * @param parent 父对象。
     */
    explicit RecycleBinMonitor(QObject* parent = nullptr);

    /**
     * @brief 析构时注销外壳通知并销毁消息窗口。
     */
    ~RecycleBinMonitor() override;

    Q_DISABLE_COPY(RecycleBinMonitor)

    /**
     * @brief 创建消息窗口、注册外壳通知并发起首次查询。
     * @param error 可选错误输出。
     * @return 启动成功返回 true；外壳通知注册失败时仍返回 true，只靠轮询工作。
     */
    bool start(QString* error = nullptr);

    /**
     * @brief 停止监听并释放系统资源。
     */
    void stop();

    /**
     * @brief 是否已启动。
     * @return 已创建消息窗口返回 true。
     */
    bool isActive() const;

    /**
     * @brief 请求重新查询；300ms 内的多次请求合并为一次。
     */
    void refresh();

    /**
     * @brief 是否已拿到过一次有效查询结果。
     * @return 拿到过返回 true。
     */
    bool isKnown() const;

    /**
     * @brief 回收站是否非空。
     * @return 最近一次有效查询非空返回 true；未知时返回 false。
     */
    bool isFull() const;

signals:
    /**
     * @brief 空 / 满状态变化（含首次拿到结果）。
     * @param full 新状态。
     */
    void fullChanged(bool full);

private:
    /**
     * @brief 在线程池中发起查询；已有查询在跑时只记一个待办。
     */
    void startQuery();

    /**
     * @brief 查询结束：更新状态并按需补跑待办查询。
     */
    void onQueryFinished();

    quintptr m_window{0};                       ///< 仅收消息的隐藏窗口（HWND）
    quint32 m_registration{0};                  ///< SHChangeNotifyRegister 注册号，0 表示未注册
    QTimer m_debounce;                          ///< 合并密集通知的去抖定时器
    QTimer m_fallback;                          ///< 外壳通知丢失时的兜底轮询
    QFutureWatcher<RecycleBinState> m_watcher;  ///< 后台查询结果
    bool m_queryPending{false};                 ///< 查询进行中又收到了新请求
    bool m_known{false};                        ///< 是否拿到过有效结果
    bool m_full{false};                         ///< 回收站是否非空
};
}  // namespace my_dock::win
