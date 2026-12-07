/**
 * @file   LaunchPadController.cpp
 * @brief  启动台协调者实现：用户条目、窗口生命周期与落盘。
 *
 * @details 日志类别 `mydock.launchpad`，与启动台窗口的日志分开，方便按模块过滤。
 */
#include <QLoggingCategory>
#include <QMessageBox>
#include <QSet>
#include <QTimer>

#include "core/DroppedPath.hpp"
#include "launcher/LaunchPadDrop.hpp"
#include "ui/launchpad/LaunchPadController.hpp"
#include "ui/launchpad/LaunchPadIconSettingsDialog.hpp"
#include "ui/launchpad/LaunchPadSettingsDialog.hpp"
#include "ui/launchpad/LaunchPadWindow.hpp"
#include "wallpaper/client/BackdropPlayerFactory.hpp"
#include "win/shell/Shortcut.hpp"

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcLaunchPadController, "mydock.launchpad")

/// 设置面板拖动滑杆时把多次改动合并成一次落盘的延迟（毫秒）
constexpr qint32 kSettingsSaveDelayMs = 300;
}  // namespace

LaunchPadController::LaunchPadController(QObject* parent) : QObject(parent)
{
}

LaunchPadController::~LaunchPadController()
{
    // 面板先销毁：它是独立窗口（无 Qt 父对象），不能留在屏幕上比启动台更久
    if (m_settingsDialog != nullptr)
    {
        m_settingsDialog->hide();
        m_settingsDialog.reset();
    }
    // 窗口由本类独占：先 hide() 避免析构过程中它还留在屏幕上
    if (m_window != nullptr)
    {
        m_window->hide();
        m_window.reset();
    }
    // 退出前再落盘一次条目（幂等）：增删改都即时保存，这次只兜住「保存失败后又被改过」的情况
    save();
}

void LaunchPadController::ensureItems()
{
    if (m_items != nullptr)
    {
        return;
    }
    // 模型只建一次：窗口持有它的指针，换新对象会让窗口里的缓存失效
    m_items = std::make_unique<launcher::LaunchPadItems>();
    QList<launcher::LaunchPadItem> items;
    launcher::LaunchPadSettings settings;
    QString error;
    // 只有读取成功（含「文件不存在」的首次运行）才认为配置可用；
    // 读失败时保持 false，save() 会跳过写回，避免用空集合覆盖用户文件
    m_loaded = m_store.load(items, &settings, &error);
    if (!m_loaded)
    {
        qCWarning(lcLaunchPadController) << "load launchpad items failed:" << error;
    }
    m_items->setItems(std::move(items));
    // 设置与条目同一个文件：读的时候一起拿到，窗口按它算放置区域与图标尺寸
    m_items->setSettings(settings);
    qCInfo(lcLaunchPadController) << "launchpad items loaded:" << m_items->items().size();
}

void LaunchPadController::ensureWindow()
{
    if (m_window != nullptr)
    {
        return;
    }
    m_window = std::make_unique<LaunchPadWindow>();
    connectWindow();
    // 数据源指针全程不变：窗口只认接口，条目变化由 refresh() 驱动
    m_window->setSource(m_items.get());
    // 新建的窗口还没有配色：把当前皮肤补给它，否则首帧会画内置 Default
    m_window->setSkin(m_skin);
    m_window->setDockEdge(m_dockEdge);
    // 帧率在建窗时下发：窗口自己建定时器，晚于构造设置才能覆盖默认 16ms
    m_window->setRenderFps(m_renderFps);
    // 动态背景（视频 / 场景）的播放器：辅助进程在第一次需要时才创建并懒启动，
    // 静态图片不经过这里（窗口内的 LaunchPadBackdrop 直接解码）
    m_window->setBackdropPlayerFactory(
        [this](const wallpaper::WallpaperDescriptor& descriptor) -> wallpaper::BackdropPlayerPtr
        {
            if (m_wallpaperHost == nullptr)
            {
                m_wallpaperHost = std::make_unique<wallpaper::WallpaperHostSupervisor>();
            }
            return wallpaper::createBackdropPlayer(descriptor, m_wallpaperHost.get());
        });
}

void LaunchPadController::connectWindow()
{
    connectWindowLifecycle();
    connectWindowEntryActions();
    connectWindowSettings();
}

void LaunchPadController::connectWindowLifecycle()
{
    connect(m_window.get(), &LaunchPadWindow::closed, this,
            [this]()
            {
                // 关闭时先收起设置面板、落盘，再把 closed 转发给 dock 恢复自动隐藏
                if (m_settingsDialog != nullptr)
                {
                    m_settingsDialog->hide();
                }
                save();
                emit closed();
            });
    // entryLaunched 不需要处理：窗口已经调过 model->recordLaunch()
}

void LaunchPadController::connectWindowEntryActions()
{
    // 窗口只发「用户想做什么」，条目怎么改由控制器决定
    connect(m_window.get(), &LaunchPadWindow::entryDeleteRequested, this,
            [this](const launcher::LaunchEntry& entry)
            {
                if (m_items == nullptr)
                {
                    return;
                }
                const QMessageBox::StandardButton answer =
                    QMessageBox::question(m_window.get(), tr("删除图标"),
                                          tr("确定要从启动台删除「%1」吗？").arg(entry.name),
                                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                if (answer != QMessageBox::Yes)
                {
                    return;
                }
                if (!m_items->removeItem(entry.id))
                {
                    qCWarning(lcLaunchPadController) << "remove launchpad item failed:" << entry.id;
                    return;
                }
                save();
                refresh();
                emit entriesChanged();
            });
    connect(m_window.get(), &LaunchPadWindow::entryMoveRequested, this,
            [this](qsizetype from, qint32 slot)
            {
                if (m_items == nullptr || !m_items->moveItemToSlot(from, slot))
                {
                    return;
                }
                save();
                refresh();
                emit entriesChanged();
            });
    // 外部拖入：窗口只负责落点与发出信号，建条目 / 去重 / 落盘在这里完成。
    // 全部路径重复 / 不可用时 addFromPaths() 返回 false，这里记一条 info：
    // 用户看到的现象是「拖了没反应」，日志要能对上，不能把失败吞掉
    connect(m_window.get(), &LaunchPadWindow::entriesDropped, this,
            [this](const QStringList& paths, qint32 insertionIndex)
            {
                if (!addFromPaths(paths, insertionIndex))
                {
                    qCInfo(lcLaunchPadController)
                        << "drop produced no launchpad item (duplicate or unusable):"
                        << paths.size();
                }
            });
    connect(m_window.get(), &LaunchPadWindow::iconSettingsRequested, this,
            [this](const launcher::LaunchEntry& entry)
            {
                if (m_items == nullptr)
                {
                    return;
                }
                LaunchPadIconSettingsDialog dialog(toItem(entry), m_skin, m_window.get());
                connect(&dialog, &LaunchPadIconSettingsDialog::itemAccepted, this,
                        [this](const launcher::LaunchPadItem& updated)
                        {
                            if (!m_items->updateItem(updated))
                            {
                                qCWarning(lcLaunchPadController)
                                    << "update launchpad item failed:" << updated.id;
                                return;
                            }
                            save();
                            refresh();
                            emit entriesChanged();
                        });
                dialog.exec();
            });
    connect(m_window.get(), &LaunchPadWindow::addIconRequested, this,
            &LaunchPadController::addIconRequested);
}

void LaunchPadController::connectWindowSettings()
{
    connect(m_window.get(), &LaunchPadWindow::settingsRequested, this,
            [this]()
            {
                if (m_items == nullptr || m_window == nullptr)
                {
                    return;
                }
                // 面板是非模态的：贴在启动台左侧，第一次打开时创建并接线，之后复用同一个实例。
                // 不用 exec()：启动台要继续可交互，用户才能边看网格边调放置区域
                if (m_settingsDialog == nullptr)
                {
                    // 不设 Qt 父对象：面板由 unique_ptr 独占所有权。挂父对象会形成「Qt 父对象
                    // + unique_ptr」双重所有权，析构时同一地址被 delete 两次
                    m_settingsDialog = std::make_unique<LaunchPadSettingsDialog>(
                        m_items->settings(), m_skin, nullptr);
                    // 窗口标志（Tool + 置顶）由对话框构造时设好：这里不再改，避免重建窗口
                    // 非模态：面板显示期间启动台仍要可以点选与导航
                    m_settingsDialog->setModal(false);
                    // 滑杆拖动会连续发信号：界面即时跟随，落盘合并成一次延迟写
                    auto* saveTimer = new QTimer(m_settingsDialog.get());
                    saveTimer->setSingleShot(true);
                    saveTimer->setInterval(kSettingsSaveDelayMs);
                    connect(saveTimer, &QTimer::timeout, this,
                            [this]()
                            {
                                save();
                            });
                    connect(m_settingsDialog.get(), &LaunchPadSettingsDialog::settingsEdited, this,
                            [this, saveTimer](const launcher::LaunchPadSettings& settings)
                            {
                                m_items->setSettings(settings);
                                refresh();
                                emit entriesChanged();
                                saveTimer->start();
                            });
                    connect(m_settingsDialog.get(), &LaunchPadSettingsDialog::closeRequested, this,
                            [this]()
                            {
                                // 收起前先把最后一次改动落盘，再播左移动画
                                save();
                                m_settingsDialog->slideBackAndHide();
                            });
                }
                else
                {
                    // 面板复用同一个实例：运行中换过皮肤就重新套一遍样式，否则会停在旧配色
                    m_settingsDialog->setSkin(m_skin);
                }
                m_settingsDialog->slideOutFromLeft(m_window->frameGeometry());
            });
}

void LaunchPadController::open()
{
    ensureItems();
    ensureWindow();
    // 每次打开都按当前条目重建视图：批量编辑/图标设置留下的改动都要立刻反映
    m_window->refresh();
    m_window->showOnCursorScreen();
    qCInfo(lcLaunchPadController) << "launchpad opened, items" << m_items->items().size();
}

void LaunchPadController::prewarm()
{
    ensureItems();
    ensureWindow();
    if (m_window != nullptr)
    {
        m_window->prewarm();
    }
}

void LaunchPadController::close()
{
    if (m_window != nullptr && m_window->isVisible())
    {
        // close() 内部发 closed()：dock 靠它恢复自动隐藏，不要在这里自行补发
        m_window->close();
    }
}

void LaunchPadController::refresh()
{
    if (m_window == nullptr)
    {
        return;
    }
    m_window->refresh();
}

bool LaunchPadController::isActive() const
{
    return m_window != nullptr && m_window->isVisible();
}

void LaunchPadController::setDockEdge(Qt::Edge edge)
{
    m_dockEdge = edge;
    if (m_window != nullptr)
    {
        m_window->setDockEdge(edge);
    }
}

void LaunchPadController::setRenderFps(qint32 fps)
{
    // 与 setDockEdge 同样的策略：窗口没建时先存字段，建窗时补下发
    m_renderFps = fps;
    if (m_window != nullptr)
    {
        m_window->setRenderFps(fps);
    }
}

void LaunchPadController::shutdownWallpaperHost()
{
    if (m_wallpaperHost != nullptr)
    {
        m_wallpaperHost->shutdown();
    }
}

void LaunchPadController::setSkin(const render::SkinSpec& skin)
{
    // 先存下来：窗口还没建时（还没打开过启动台）只能靠这份副本，建窗时补下发
    m_skin = skin;
    if (m_window == nullptr)
    {
        return;
    }
    // 窗口隐藏时也下发：LaunchPadWindow::setSkin() 内部已 update()，
    // 不可见窗口只标脏，下次打开直接就是当前皮肤
    m_window->setSkin(m_skin);
}

void LaunchPadController::save()
{
    if (m_items == nullptr || !m_loaded)
    {
        // 还没有模型或配置未成功读取：写回只会写出空集合，覆盖用户手改的 launchpad-items.json
        return;
    }
    QString error;
    if (!m_store.save(m_items->items(), m_items->settings(), &error))
    {
        qCWarning(lcLaunchPadController) << "save launchpad items failed:" << error;
    }
}

bool LaunchPadController::addFromDockItem(const core::DockItem& item)
{
    ensureItems();
    // 没有目标的条目（分隔符、内建功能等）加到启动台也点不开，直接拒绝并让调用方提示
    if (item.target.trimmed().isEmpty())
    {
        qCInfo(lcLaunchPadController) << "skip launchpad item without target:" << item.name;
        return false;
    }
    // 电源动作键（lock/sleep/signout/restart/shutdown）不是可打开的路径，启动台无法执行
    if (item.itemClass == core::ItemClass::Power)
    {
        qCInfo(lcLaunchPadController) << "skip power action in launchpad:" << item.name;
        return false;
    }
    launcher::LaunchPadItem next;
    next.name = item.name;
    next.target = item.target;
    next.iconPath = item.iconPath;
    if (!m_items->addItem(std::move(next)))
    {
        qCWarning(lcLaunchPadController)
            << "add launchpad item failed:" << item.name << item.target;
        return false;
    }
    save();
    refresh();
    emit entriesChanged();
    qCInfo(lcLaunchPadController) << "launchpad item added from app center:" << item.name;
    return true;
}

bool LaunchPadController::addFromPaths(const QStringList& paths, qint32 insertionIndex)
{
    return addPaths(paths, insertionIndex, Placement::AtInsertionIndex);
}

bool LaunchPadController::addFromPathsAtFirstFreeSlot(const QStringList& paths)
{
    // 落位固定为「最小空白网格」：不传插入下标，也不看当前过滤结果
    return addPaths(paths, -1, Placement::FirstFreeSlot);
}

bool LaunchPadController::addPaths(const QStringList& paths, qint32 insertionIndex,
                                   Placement placement)
{
    // ensureItems() 保证模型存在（它自己就是唯一的创建入口），这里不再判空
    ensureItems();

    // 去重集合先装「库里已有的」目标，每加一条再同步插入：同一批里的重复路径与
    // 已经存在的条目都只算一次（比较口径与运行指示一致，大小写 / 分隔符都归一）
    QSet<QString> knownKeys;
    const QList<launcher::LaunchPadItem> existing = m_items->items();
    for (const launcher::LaunchPadItem& item : existing)
    {
        const QString key = core::droppedTargetKey(item.target);
        if (!key.isEmpty())
        {
            knownKeys.insert(key);
        }
    }

    qint32 insertAt = insertionIndex;
    qint32 inserted = 0;
    for (const QString& path : paths)
    {
        // 类别判定与展示名只有一处（win 层）：目录 / .lnk / .url / 普通文件走同一套规则
        core::DroppedPath dropped;
        if (path.trimmed().isEmpty() || !win::describeDroppedPath(path, &dropped))
        {
            qCInfo(lcLaunchPadController) << "skip unusable dropped path:" << path;
            continue;
        }
        const QString key = core::droppedTargetKey(dropped.target);
        if (key.isEmpty() || knownKeys.contains(key))
        {
            qCInfo(lcLaunchPadController) << "skip duplicate launchpad target:" << dropped.target;
            continue;
        }

        // 插入位置必须在 addItem 之前定下来：addItem 只会把新条目排到末尾，
        // 之后用 moveItemToSlot 挪到「插入下标处那个条目」的槽位，
        // 目标格到原格之间的条目各前移一格，新条目因此落在第 insertAt 个
        const qsizetype countBefore = m_items->items().size();
        const qint32 bounded = insertAt < 0 ? -1 : qMin(insertAt, static_cast<qint32>(countBefore));
        qint32 targetSlot = -1;
        if (placement == Placement::AtInsertionIndex && bounded >= 0 &&
            bounded < static_cast<qint32>(countBefore))
        {
            targetSlot = m_items->items().at(bounded).order;
        }

        const launcher::LaunchPadItem item = launcher::makeLaunchPadItemFromDropped(dropped);
        // 两种落位：拖进启动台窗口按「第几个」插入，从 dock 图标拖入填最小空白网格
        const bool added = (placement == Placement::FirstFreeSlot)
                               ? m_items->addItemAtFirstFreeSlot(item)
                               : m_items->addItem(item);
        if (!added)
        {
            qCWarning(lcLaunchPadController) << "add launchpad item failed:" << dropped.target;
            continue;
        }
        if (targetSlot >= 0)
        {
            const qsizetype newIndex = m_items->items().size() - 1;
            if (!m_items->moveItemToSlot(newIndex, targetSlot))
            {
                qCWarning(lcLaunchPadController)
                    << "move dropped launchpad item failed:" << dropped.target << targetSlot;
            }
        }
        knownKeys.insert(key);
        ++inserted;
        if (placement == Placement::AtInsertionIndex && insertAt >= 0)
        {
            // 下一条接在刚插入的位置之后：一次拖入多个文件时保持拖拽里的顺序
            insertAt = bounded + 1;
        }
    }

    if (inserted <= 0)
    {
        // 全部不可用或全是重复：不落盘、不发信号（调用方会记一条日志说明「拖了没加进去」）
        return false;
    }
    save();
    refresh();
    emit entriesChanged();
    qCInfo(lcLaunchPadController) << "launchpad items added from drop:" << inserted << "/"
                                  << paths.size();
    return true;
}

qsizetype LaunchPadController::itemCount() const
{
    return m_items != nullptr ? m_items->items().size() : 0;
}

launcher::LaunchPadItem LaunchPadController::toItem(const launcher::LaunchEntry& entry) const
{
    launcher::LaunchPadItem item;
    item.id = entry.id;
    item.name = entry.name;
    item.target = entry.target;
    item.iconPath = entry.iconPath;
    item.iconIndex = entry.iconIndex;
    // order 沿用条目现有值：改图标不该改变它在网格里的位置；找不到时保持 0，由归一化压实
    if (m_items != nullptr)
    {
        for (const launcher::LaunchPadItem& existing : m_items->items())
        {
            if (existing.id == entry.id)
            {
                item.order = existing.order;
                break;
            }
        }
    }
    return item;
}
}  // namespace my_dock::ui
