/**
 * @file   TodoWidgetTestFakes.hpp
 * @brief  待办小部件用例的共享夹具：内存存储、假上下文与鼠标 / 键盘事件辅助。
 *
 * @details
 * 单文件 600 行上限（见 docs/cpp-typle.md），用例主体只保留断言，夹具集中在这里。
 * 假上下文实现了真实的宿主托管定时器：防抖用例要靠事件循环验证「1 秒后才写盘」，
 * 所以它继承 `QObject`（与 `WidgetContextImpl` 一致）并持有真正的 `QTimer`。
 *
 * @note 本文件只被 `TodoWidget_test.cpp` 包含，没有 `Q_OBJECT`，不参与 moc。
 */
#pragma once

#include <QApplication>
#include <QEvent>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QtGlobal>
#include <functional>
#include <utility>

#include <QtTest/QtTest>

#include "render/SkinLoader.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/TodoWidget.hpp"

class QNetworkAccessManager;

using my_dock::render::SkinSpec;
using my_dock::widgets::TodoModel;
using my_dock::widgets::TodoWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;

namespace
{
/**
 * @brief 内存版存储：可以拒绝写入（模拟内容超过 `kWidgetStorageMaxBytes`）。
 */
class FakeStorage final : public WidgetStorage
{
public:
    QJsonObject read() override
    {
        return m_data;
    }

    bool write(const QJsonObject& data) override
    {
        m_writeCount += 1;
        if (m_rejectWrites)
        {
            return false;
        }
        m_data = data;
        return true;
    }

    bool flush(QString* error = nullptr) override
    {
        Q_UNUSED(error)
        m_flushCount += 1;
        return true;
    }

    /// @brief 预置读到的内容。
    void setData(const QJsonObject& data)
    {
        m_data = data;
    }

    /// @brief 是否拒绝写入。
    void setRejectWrites(bool reject)
    {
        m_rejectWrites = reject;
    }

    /// @brief 写入次数。
    qint32 writeCount() const
    {
        return m_writeCount;
    }

    /// @brief flush 次数。
    qint32 flushCount() const
    {
        return m_flushCount;
    }

private:
    QJsonObject m_data;          ///< 内存里的内容
    bool m_rejectWrites{false};  ///< 是否拒绝写入
    qint32 m_writeCount{0};      ///< write() 调用次数
    qint32 m_flushCount{0};      ///< flush() 调用次数
};

/**
 * @brief 最小的假上下文：设置、皮肤、存储 + 真实的宿主托管定时器。
 *
 * @note 定时器必须真的走事件循环：防抖用例要靠它验证「1 秒后才写盘」。
 *       继承 `QObject` 只是为了给托管定时器提供父子树（与 `WidgetContextImpl` 一致）。
 */
class FakeContext final : public QObject, public WidgetContext
{
public:
    FakeContext() : m_skin(my_dock::render::SkinLoader::defaultSpec())
    {
    }

    QString instanceId() const override
    {
        return QStringLiteral("w-todo");
    }

    WidgetType type() const override
    {
        return WidgetType::Todo;
    }

    QJsonObject settings() const override
    {
        return m_settings;
    }

    void setSettingsChangedHandler(std::function<void(const QJsonObject&)> handler) override
    {
        m_settingsHandler = std::move(handler);
    }

    const SkinSpec& skin() const override
    {
        return m_skin;
    }

    void setSkinChangedHandler(std::function<void(const SkinSpec&)> handler) override
    {
        m_skinHandler = std::move(handler);
    }

    WidgetStorage* storage() override
    {
        return &m_storage;
    }

    WidgetTimerId setInterval(qint32 intervalMs, std::function<void()> callback) override
    {
        return createTimer(intervalMs, std::move(callback), false);
    }

    WidgetTimerId setTimeout(qint32 timeoutMs, std::function<void()> callback) override
    {
        return createTimer(timeoutMs, std::move(callback), true);
    }

    void clearTimer(WidgetTimerId id) override
    {
        auto found = m_timers.find(id);
        if (found == m_timers.end())
        {
            return;
        }
        QTimer* timer = found.value();
        m_timers.erase(found);
        timer->stop();
        timer->deleteLater();
    }

    void log(WidgetLogLevel level, QStringView message) override
    {
        Q_UNUSED(level)
        m_logs.append(message.toString());
    }

    QNetworkAccessManager* network() override
    {
        return nullptr;  // 待办不联网
    }

    /// @brief 预置存储里的内容。
    void setStorageData(const QJsonObject& data)
    {
        m_storage.setData(data);
    }

    /// @brief 存储写入次数（防抖断言用）。
    qint32 storageWriteCount() const
    {
        return m_storage.writeCount();
    }

    /// @brief 存储 flush 次数（卸载断言用）。
    qint32 storageFlushCount() const
    {
        return m_storage.flushCount();
    }

private:
    /**
     * @brief 建一个真实定时器并挂在本对象上。
     * @param intervalMs 间隔或延时（毫秒）。
     * @param callback 到期回调。
     * @param singleShot 是否一次性。
     * @return 自增句柄。
     */
    WidgetTimerId createTimer(qint32 intervalMs, std::function<void()> callback, bool singleShot)
    {
        if (intervalMs <= 0 || !callback)
        {
            return 0;
        }
        auto* timer = new QTimer(this);
        timer->setSingleShot(singleShot);
        const WidgetTimerId id = m_nextTimerId++;
        m_timers.insert(id, timer);
        connect(timer, &QTimer::timeout, this,
                [this, id, callback = std::move(callback)]()
                {
                    auto found = m_timers.find(id);
                    if (found != m_timers.end())
                    {
                        QTimer* fired = found.value();
                        m_timers.erase(found);
                        fired->stop();
                        fired->deleteLater();
                    }
                    callback();
                });
        timer->start(intervalMs);
        return id;
    }

    QJsonObject m_settings;                                     ///< 设置（待办为空）
    SkinSpec m_skin;                                            ///< 皮肤
    FakeStorage m_storage;                                      ///< 内存存储
    std::function<void(const QJsonObject&)> m_settingsHandler;  ///< 设置订阅者
    std::function<void(const SkinSpec&)> m_skinHandler;         ///< 皮肤订阅者
    QHash<WidgetTimerId, QTimer*> m_timers;                     ///< 托管定时器
    WidgetTimerId m_nextTimerId{1};                             ///< 自增句柄
    QStringList m_logs;                                         ///< 收到的日志
};

/**
 * @brief 构造一份「两条待办」的数据文件内容。
 * @return JSON 对象。
 */
QJsonObject twoItemsData()
{
    QJsonArray items;
    QJsonObject first;
    first.insert(QStringLiteral("text"), QStringLiteral("写周报"));
    first.insert(QStringLiteral("done"), false);
    first.insert(QStringLiteral("createdAt"), QStringLiteral("2026-11-20T10:00:00Z"));
    items.append(first);
    QJsonObject second;
    second.insert(QStringLiteral("text"), QStringLiteral("买咖啡"));
    second.insert(QStringLiteral("done"), true);
    items.append(second);

    QJsonObject data;
    data.insert(QStringLiteral("version"), 1);
    data.insert(QStringLiteral("items"), items);
    return data;
}

/**
 * @brief 向窗口投递一次左键单击（按下 + 原位松开 = `WidgetWindow::onClicked`）。
 * @param window 目标窗口。
 * @param windowPos 窗口坐标（布局函数返回的矩形与它同一坐标系）。
 */
void clickAt(TodoWidget* window, const QPoint& windowPos)
{
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(windowPos), QPointF(windowPos),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(window, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(windowPos), QPointF(windowPos),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(window, &release);
}

/**
 * @brief 向输入框投递一次回车（不依赖焦点，无头平台也能跑）。
 * @param editor 输入框。
 */
void pressReturn(QLineEdit* editor)
{
    QKeyEvent event(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(editor, &event);
}
}  // namespace
