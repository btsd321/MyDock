/**
 * @file   UrlDropHandler.cpp
 * @brief  外部文件拖放事件过滤的实现。
 *
 * @details
 * 状态机只有两态：目标窗口上有没有一个「带本地文件」的拖拽。DragEnter / DragMove 在
 * 有本地路径且源允许 Copy 时置真，DragLeave / Drop / 变成不可接受时置假；
 * `setDragActive()` 只在状态真的变化时发信号，所以 DragMove 每次移动不会重复刷高亮。
 *
 * 检查强度按频率分级：DragEnter 做一次完整判定（`localPaths()` 含存在性 stat）并记下
 * 「本批次可接受」；DragMove 只做轻量检查（`hasUrls()` + 至少一个 `isLocalFile()`），
 * 不 stat、不建路径列表——它随鼠标移动高频触发，网络盘上逐个 stat 会卡住 UI；
 * Drop 重新做一次完整判定，因为文件可能在拖动过程中被删除。
 *
 * 位置单独走 `dragMoved` / `pathsDropped` 的屏幕坐标参数：DragMove 每次都发（下游要
 * 每帧更新插入位），Drop 只发一次并附带松手位置。窗口自己的 dropEvent 会被过滤器拦掉，
 * 这两个信号是下游判断落点的唯一入口。
 *
 * @warning 只接受 `Qt::CopyAction`：资源管理器把同盘拖拽的提议动作设成 MoveAction，
 * 接受 Move 会让源窗口删掉原文件。源不提供 Copy 时整次拖放都不接受（ignore），
 * 不靠 `setDropAction()` 兜底——它在动作不在 possibleActions 里时会静默回退。
 */
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QList>
#include <QMimeData>
#include <QSet>
#include <QUrl>
#include <QWidget>

#include "ui/common/UrlDropHandler.hpp"

namespace my_dock::ui
{
namespace
{
/**
 * @brief 轻量检查：MIME 里至少有一条本地文件 URL。
 * @param mime 拖放携带的 MIME 数据，可为空。
 * @return 有本地文件 URL 返回 true。
 * @note 刻意不调 `QFileInfo::exists()`、不构造路径列表：DragMove 高频触发，
 *       这里只回答「这批拖拽值不值得继续处理」，完整判定留给 DragEnter / Drop。
 */
bool hasLocalFileUrl(const QMimeData* mime)
{
    if (mime == nullptr || !mime->hasUrls())
    {
        return false;
    }
    const QList<QUrl> urls = mime->urls();
    for (const QUrl& url : urls)
    {
        if (url.isLocalFile())
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 把拖放事件协商成 Copy 并接受；源不允许 Copy 时拒绝。
 * @param event 拖放事件（DragEnter / DragMove / Drop 都适用）。
 * @return 已按 `Qt::CopyAction` 接受返回 true；否则事件已被 ignore。
 * @warning `QDropEvent::setDropAction()` 对不在 `possibleActions()` 里的动作会静默回退成
 *          默认动作，所以必须先查 `possibleActions()`，再复查 `dropAction()`，
 *          两次都成立才 accept——否则会接受一次「Move」，源窗口随后删掉原文件。
 */
bool acceptAsCopy(QDropEvent* event)
{
    if (event == nullptr)
    {
        return false;
    }
    if (!(event->possibleActions() & Qt::CopyAction))
    {
        event->ignore();
        return false;
    }
    event->setDropAction(Qt::CopyAction);
    if (event->dropAction() != Qt::CopyAction)
    {
        event->ignore();
        return false;
    }
    event->accept();
    return true;
}
}  // namespace
UrlDropHandler::UrlDropHandler(QWidget* target, QObject* parent) : QObject(parent), m_target(target)
{
    if (m_target == nullptr)
    {
        return;
    }
    m_target->setAcceptDrops(true);
    m_target->installEventFilter(this);
}

UrlDropHandler::~UrlDropHandler()
{
    // target 先于本对象销毁时 QPointer 已置空，此时没有过滤器可移除
    if (m_target == nullptr)
    {
        return;
    }
    m_target->removeEventFilter(this);
}

QStringList UrlDropHandler::localPaths(const QMimeData* mime)
{
    if (mime == nullptr || !mime->hasUrls())
    {
        return {};
    }

    QStringList paths;
    QSet<QString> seen;
    for (const QUrl& url : mime->urls())
    {
        if (!url.isLocalFile())
        {
            // http:// 网址、文本片段都由各自的目标处理，这里只接本地文件系统对象
            continue;
        }
        const QString path = url.toLocalFile();
        // 拖拽期间源文件可能已被删除：不存在的路径建不出可用的条目，直接跳过
        if (path.isEmpty() || !QFileInfo::exists(path) || seen.contains(path))
        {
            continue;
        }
        seen.insert(path);
        paths.append(path);
    }
    return paths;
}

bool UrlDropHandler::eventFilter(QObject* watched, QEvent* event)
{
    if (event == nullptr || m_target == nullptr || watched != m_target.data())
    {
        return QObject::eventFilter(watched, event);
    }

    switch (event->type())
    {
        case QEvent::DragEnter:
        {
            auto* dragEnter = static_cast<QDragEnterEvent*>(event);
            // 唯一一次完整判定（含存在性 stat）：DragMove 不再重复做
            const bool hasPaths = !localPaths(dragEnter->mimeData()).isEmpty();
            m_batchAccepted = hasPaths && acceptAsCopy(dragEnter);
            if (!m_batchAccepted)
            {
                dragEnter->ignore();
                setDragActive(false);
                return true;
            }
            setDragActive(true);
            return true;
        }
        case QEvent::DragMove:
        {
            auto* dragMove = static_cast<QDragMoveEvent*>(event);
            // 轻量检查：不 stat、不建路径列表，只确认这批拖拽在 Enter 时已判定可接受
            if (!m_batchAccepted || !hasLocalFileUrl(dragMove->mimeData()) ||
                !acceptAsCopy(dragMove))
            {
                // 变成不可接受：必须复位状态并发 false，否则上游会以为拖拽还压着
                m_batchAccepted = false;
                setDragActive(false);
                dragMove->ignore();
                return true;
            }
            // 状态只在「无 → 有」时发一次；位置则每次 DragMove 都要发：
            // 下游靠它每帧更新插入位与让位动画，做去重会让光标在图标之间移动时卡住
            setDragActive(true);
            emit dragMoved(m_target->mapToGlobal(dragMove->position().toPoint()));
            return true;
        }
        case QEvent::DragLeave:
            m_batchAccepted = false;
            setDragActive(false);
            return true;
        case QEvent::Drop:
        {
            auto* drop = static_cast<QDropEvent*>(event);
            // 位置必须在改事件状态之前算好：落点判断要靠这个屏幕坐标
            // （窗口自己的 dropEvent 已被过滤器拦掉，拿不到事件里的局部坐标）
            const QPoint globalPosition = m_target->mapToGlobal(drop->position().toPoint());
            // Drop 重新做一次完整判定：文件可能在拖动过程中被删除
            const QStringList paths = localPaths(drop->mimeData());
            m_batchAccepted = false;
            // 顺序固定：先复位「拖入中」，再通知落点。下游在 pathsDropped 里按落点
            // 决定命中 Folder 子项还是新建条目；先拿到 false 才能收掉拖入高亮
            setDragActive(false);
            if (paths.isEmpty() || !acceptAsCopy(drop))
            {
                drop->ignore();
                return true;
            }
            emit pathsDropped(paths, globalPosition);
            return true;
        }
        default:
            break;
    }
    return QObject::eventFilter(watched, event);
}

void UrlDropHandler::setDragActive(bool active)
{
    if (m_dragActive == active)
    {
        return;
    }
    m_dragActive = active;
    emit dragActiveChanged(active);
}
}  // namespace my_dock::ui
