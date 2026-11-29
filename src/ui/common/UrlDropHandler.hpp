/**
 * @file   UrlDropHandler.hpp
 * @brief  窗口级「外部文件拖入」处理器：统一 accept/ignore、路径去重与拖入状态通知。
 *
 * @details
 * dock 主体、dock 的 Folder 列表菜单、启动台三处都要接受「从资源管理器 / 桌面拖进来的
 * 文件或文件夹」，判定与通知方式完全一致：只接本地文件、同一批里的重复路径只算一次、
 * 拖入与拖离要让窗口切换高亮。三处各写一份 dropEvent 很容易漂移（某处漏判
 * `isLocalFile` 就会收下一条 `http://` 网址，某处忘了判存在就会为已删除的文件建条目），
 * 所以抽成这个事件过滤器：目标窗口只要 `UrlDropHandler handler(this)` 并接两个信号。
 *
 * @warning Drop 一律按 `Qt::CopyAction` 接受，**不要**改成 `acceptProposedAction()`：
 * 资源管理器（OLE 源）对同盘拖拽提议的动作是 `MoveAction`，目标一旦接受 Move，
 * 源窗口就会把文件真移走——用户以为只是往 dock 加个图标，桌面上的文件却没了。
 * 本处理器只读取数据、不搬文件，因此必须把 dropAction 覆盖成 Copy。
 *
 * @warning 覆盖 Copy 时必须先确认 `possibleActions() & Qt::CopyAction`：
 * `QDropEvent::setDropAction()` 在动作不属于 `possibleActions()` 时会**静默回退**，
 * `dropAction()` 仍是 Move，随后 `accept()` 就接受了一次移动。所以源只提供 Move 时
 * 我们**拒绝这次拖放**（ignore），而不是接受后靠 setDropAction 兜底。
 *
 * @note
 * - 三个阶段的检查强度不同：DragEnter 做一次完整判定（含路径存在性），并记下「本批次
 *   可接受」；DragMove 只做轻量检查（`hasUrls()` 且至少一个 `isLocalFile()`），**不做
 *   stat、不建路径列表**——它在鼠标移动时高频触发，网络盘上逐个 stat 会卡住 UI；
 *   Drop 重新做一次完整判定，因为文件可能在拖动过程中被删除。
 * - 对 DragEnter / DragMove / DragLeave / Drop 一律返回 true（拦截），目标窗口自己的
 *   dragEnterEvent / dropEvent 不会再被调用。**外部拖放的落点判断只能靠 dragMoved /
 *   pathsDropped 带出的屏幕坐标**：`QDropEvent::position()` 是过滤器内部才拿得到的
 *   局部坐标，窗口侧没有任何别的入口能读到它。
 * - 构造时给目标打开 `setAcceptDrops(true)`；析构时移除事件过滤器。目标可能先于本对象
 *   销毁，内部用 QPointer 判断，且只处理 watched == target 的事件。
 */

#pragma once

#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QStringList>

class QEvent;
class QMimeData;
class QWidget;

namespace my_dock::ui
{
/**
 * @brief 把「带本地文件的拖放」翻译成三条信号的公共处理器。
 *
 * @details 内部只有两态：目标窗口上是否压着一个可接受的拖拽。状态信号在状态真的变化时
 * 才发，因此 DragMove 每次移动不会重复刷 `dragActiveChanged(true)`；位置信号 `dragMoved`
 * 相反，**每次被接受的 DragMove 都发**，供下游每帧更新插入位与让位动画。
 *
 * 接受条件是「本地路径可用」且「源允许 Copy」；两者任一不满足都 ignore，并把状态复位
 * （头文件承诺「变成不可接受也发 false」，不能让上游一直以为拖拽还在）。
 */
class UrlDropHandler final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 在目标窗口上安装处理器。
     * @param target 接收拖放的窗口；为空时处理器什么都不做（便于窗口用 QPointer 传进来）。
     * @param parent Qt 父对象，默认空。
     * @note 构造即对 target 调 `setAcceptDrops(true)` 并 installEventFilter。
     */
    explicit UrlDropHandler(QWidget* target, QObject* parent = nullptr);

    /**
     * @brief 移除事件过滤器。
     * @note 不删除 target；target 已销毁时 QPointer 为空，直接跳过。
     */
    ~UrlDropHandler() override;

    /**
     * @brief 从 MIME 数据里取出可接受的本地路径。
     * @param mime 拖放携带的 MIME 数据，可为空。
     * @return 本地文件 / 目录的路径列表：去重保序，排除非本地 URL 与已不存在的路径。
     *
     * @note 不按扩展名过滤：目录、任意文件要不要建条目由上层决定（`.lnk` / `.url` / 目录
     *       的类别判定在 `win::describeDroppedPath()`）。去重按路径字符串精确比对，
     *       够用于「一次拖拽里同一个文件被列两次」；跨条目的重复判定请用
     *       `core::droppedTargetKey()`（大小写不敏感）。
     */
    static QStringList localPaths(const QMimeData* mime);

signals:
    /**
     * @brief 拖入状态变化：进入可接受状态发 true，拖离 / 释放 / 变成不可接受发 false。
     * @param active 当前是否压着一个会被接受的拖拽。
     * @note 只在状态真的变化时发一次；拖动过程中的位置更新看 `dragMoved`。
     */
    void dragActiveChanged(bool active);

    /**
     * @brief 拖动过程中光标位置（每次被接受的 DragMove 都发，不去重）。
     * @param globalPosition 光标在屏幕坐标系中的位置，单位像素。
     * @note 下游据此每帧更新插入位 / 让位动画；不要在这里做重活，拖动中会高频触发。
     */
    void dragMoved(const QPoint& globalPosition);

    /**
     * @brief 用户松手，且确实有本地路径需要处理。
     * @param paths 去重后的本地路径，保持拖拽里的顺序。
     * @param globalPosition 松手时光标在屏幕坐标系中的位置，单位像素。
     *
     * @note 发送顺序固定：先 `dragActiveChanged(false)`，再本信号。下游在槽里按
     *       `globalPosition` 判断落点（命中 Folder 图标 / dock 空白 / 启动台格子），
     *       因为窗口自己的 `dropEvent` 已被过滤器拦截，拿不到事件里的局部坐标。
     */
    void pathsDropped(const QStringList& paths, const QPoint& globalPosition);

protected:
    /**
     * @brief 目标窗口的拖放事件入口。
     * @param watched 事件所属对象；只有等于目标窗口时才处理。
     * @param event 事件对象。
     * @return 拖放事件一律返回 true（已拦截）；其它事件交给基类。
     */
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /**
     * @brief 更新拖入状态，仅在状态真的变化时发信号。
     * @param active 新的状态。
     */
    void setDragActive(bool active);

    QPointer<QWidget> m_target;   ///< 接收拖放的目标窗口；弱引用，目标销毁后自动置空
    bool m_dragActive{false};     ///< 当前是否有可接受的拖拽压在上面
    bool m_batchAccepted{false};  ///< DragEnter 的完整判定是否通过（Drop / 拖离后复位）
};
}  // namespace my_dock::ui
