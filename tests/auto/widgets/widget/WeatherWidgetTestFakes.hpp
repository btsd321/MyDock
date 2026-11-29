/**
 * @file   WeatherWidgetTestFakes.hpp
 * @brief  天气小部件用例的共享夹具：假上下文、假 IP 定位、假系统定位与可观测窗口。
 *
 * @details
 * 单文件 600 行上限（见 docs/cpp-typle.md），用例主体只保留断言，夹具集中在这里：
 * - `FakeContext`：设置与皮肤 + 真实的宿主托管定时器（激活与提示节流都靠事件循环）；
 * - `FakeIpLocator` / `FakeSystemLocation`：结果在下一个事件循环轮次里异步发出，与真实实现
 *   的排队语义一致，用例既不访问外网也不申请真实 Windows 定位权限；
 * - `TestWeatherWidget`：覆写「说明用途」的对话框与打开链接的动作，避免弹真实对话框、
 *   不去启动浏览器。
 *
 * @note 本文件只被 `WeatherWidget_test.cpp` 包含，没有 `Q_OBJECT`，不参与 moc。
 */
#pragma once

#include <QApplication>
#include <QEvent>
#include <QHash>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtGlobal>
#include <functional>
#include <utility>

#include <QtTest/QtTest>

#include "render/SkinLoader.hpp"
#include "widgets/host/IpLocator.hpp"
#include "widgets/host/WeatherClient.hpp"
#include "widgets/host/WidgetContext.hpp"
#include "widgets/host/WidgetTypes.hpp"
#include "widgets/items/WeatherWidget.hpp"
#include "win/system/SystemLocation.hpp"

class QNetworkAccessManager;

using my_dock::render::SkinSpec;
using my_dock::widgets::IpLocateError;
using my_dock::widgets::IpLocation;
using my_dock::widgets::IpLocator;
using my_dock::widgets::SystemLocationSource;
using my_dock::widgets::WeatherEndpoints;
using my_dock::widgets::WeatherSnapshot;
using my_dock::widgets::WeatherWidget;
using my_dock::widgets::WidgetContext;
using my_dock::widgets::WidgetLogLevel;
using my_dock::widgets::WidgetStorage;
using my_dock::widgets::WidgetTimerId;
using my_dock::widgets::WidgetType;
using my_dock::win::LocationAccess;
using my_dock::win::SystemPosition;

namespace
{
/**
 * @brief 最小的假上下文：设置、皮肤 + 真实的宿主托管定时器（激活与提示节流都靠它）。
 *
 * @note 继承 `QObject` 只是为了给托管定时器提供父子树（与 `WidgetContextImpl` 一致）。
 */
class FakeContext final : public QObject, public WidgetContext
{
public:
    explicit FakeContext(QJsonObject settings = QJsonObject())
        : m_settings(std::move(settings)), m_skin(my_dock::render::SkinLoader::defaultSpec())
    {
    }

    QString instanceId() const override
    {
        return QStringLiteral("w-weather");
    }

    WidgetType type() const override
    {
        return WidgetType::Weather;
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
        return nullptr;  // 天气不落小部件数据文件（定位缓存由天气模块自己管）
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
        return nullptr;  // 天气客户端自建网络管理器（W 的实现细节）
    }

    QStringList logs() const
    {
        return m_logs;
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

    QJsonObject m_settings;                                     ///< 设置
    SkinSpec m_skin;                                            ///< 皮肤
    std::function<void(const QJsonObject&)> m_settingsHandler;  ///< 设置订阅者
    std::function<void(const SkinSpec&)> m_skinHandler;         ///< 皮肤订阅者
    QHash<WidgetTimerId, QTimer*> m_timers;                     ///< 托管定时器
    WidgetTimerId m_nextTimerId{1};                             ///< 自增句柄
    QStringList m_logs;                                         ///< 收到的日志
};

/**
 * @brief 假 IP 定位：结果在下一个事件循环轮次里异步发出（与真实实现的排队语义一致）。
 */
class FakeIpLocator final : public IpLocator
{
public:
    explicit FakeIpLocator(QObject* parent = nullptr) : IpLocator(parent)
    {
    }

    void locate() override
    {
        m_locateCount += 1;
        if (m_busy)
        {
            return;
        }
        m_busy = true;
        QTimer::singleShot(0, this,
                           [this]()
                           {
                               m_busy = false;
                               if (m_succeed)
                               {
                                   emit locationResolved(m_result);
                               }
                               else
                               {
                                   emit locateFailed(m_error, m_detail);
                               }
                           });
    }

    void cancel() override
    {
        m_busy = false;
    }

    bool isBusy() const override
    {
        return m_busy;
    }

    /// @brief 设定成功结果。
    void setResult(const IpLocation& result)
    {
        m_succeed = true;
        m_result = result;
    }

    /// @brief 设定失败结果。
    void setFailure(IpLocateError error, const QString& detail)
    {
        m_succeed = false;
        m_error = error;
        m_detail = detail;
    }

    qint32 locateCount() const
    {
        return m_locateCount;
    }

private:
    bool m_busy{false};                             ///< 是否有在途请求
    bool m_succeed{false};                          ///< 下一次请求是否成功
    IpLocation m_result;                            ///< 成功结果
    IpLocateError m_error{IpLocateError::Network};  ///< 失败分类
    QString m_detail;                               ///< 失败细节
    qint32 m_locateCount{0};                        ///< locate() 调用次数
};

/**
 * @brief 假系统定位：记录申请次数，按配置成功或失败。
 */
class FakeSystemLocation final : public SystemLocationSource
{
public:
    explicit FakeSystemLocation(QObject* parent = nullptr) : SystemLocationSource(parent)
    {
    }

    bool isDenied() const override
    {
        return m_denied;
    }

    bool isBusy() const override
    {
        return m_busy;
    }

    void requestLocation() override
    {
        m_requestCount += 1;
        if (m_denied)
        {
            const LocationAccess access = LocationAccess::Denied;
            QTimer::singleShot(0, this,
                               [this, access]()
                               {
                                   emit locationFailed(access, QStringLiteral("定位已关闭"));
                               });
            return;
        }
        m_busy = true;
        QTimer::singleShot(0, this,
                           [this]()
                           {
                               m_busy = false;
                               if (m_succeed)
                               {
                                   emit locationResolved(m_position);
                               }
                               else
                               {
                                   emit locationFailed(m_access, m_message);
                               }
                           });
    }

    void cancel() override
    {
        m_busy = false;
    }

    void forgetConsent() override
    {
        m_denied = false;
        m_forgetCount += 1;
    }

    bool rememberDenied() override
    {
        m_denied = true;
        return true;
    }

    /// @brief 设定成功坐标。
    void setPosition(const SystemPosition& position)
    {
        m_succeed = true;
        m_position = position;
    }

    /// @brief 设定失败。
    void setFailure(LocationAccess access, const QString& message)
    {
        m_succeed = false;
        m_access = access;
        m_message = message;
    }

    void setDenied(bool denied)
    {
        m_denied = denied;
    }

    qint32 requestCount() const
    {
        return m_requestCount;
    }

    qint32 forgetCount() const
    {
        return m_forgetCount;
    }

private:
    bool m_busy{false};                                 ///< 是否有在途请求
    bool m_succeed{false};                              ///< 下一次请求是否成功
    bool m_denied{false};                               ///< 是否已记住拒绝
    SystemPosition m_position;                          ///< 成功坐标
    LocationAccess m_access{LocationAccess::Disabled};  ///< 失败时的许可状态
    QString m_message;                                  ///< 失败原因
    qint32 m_requestCount{0};                           ///< requestLocation() 调用次数
    qint32 m_forgetCount{0};                            ///< forgetConsent() 调用次数
};

/**
 * @brief 可观测的天气窗口：覆写弹窗与开链接，避免用例弹真实对话框 / 打开浏览器。
 */
class TestWeatherWidget final : public WeatherWidget
{
public:
    explicit TestWeatherWidget(WidgetContext* context) : WeatherWidget(context)
    {
    }

    bool consentAnswer{true};  ///< 对话框的回答
    qint32 promptCount{0};     ///< 弹窗次数
    qint32 openUrlCount{0};    ///< 打开链接次数
    QUrl lastOpenedUrl;        ///< 最后一次打开的地址

protected:
    bool confirmLocationConsent() override
    {
        promptCount += 1;
        return consentAnswer;
    }

    void openExternalUrl(const QUrl& url) override
    {
        openUrlCount += 1;
        lastOpenedUrl = url;
    }
};

/// @brief 一份结构完整的预报响应（白天晴、3 天预报）。
QByteArray forecastBody()
{
    return QByteArrayLiteral(R"({
        "current": {
            "time": "2026-11-20T10:00",
            "temperature_2m": 21.5,
            "weather_code": 1,
            "relative_humidity_2m": 62,
            "wind_speed_10m": 11.3,
            "is_day": 1
        },
        "daily": {
            "time": ["2026-11-20", "2026-11-21", "2026-11-22"],
            "weather_code": [61, 71, 95],
            "temperature_2m_max": [23.4, 21.0, 19.5],
            "temperature_2m_min": [13.2, 12.0, 11.5]
        }
    })");
}

/// @brief 地理编码命中：南京。
QByteArray geocodeBody()
{
    return QByteArrayLiteral(R"({
        "results": [
            {"id": 1799962, "name": "南京", "latitude": 32.06, "longitude": 118.79,
             "country": "中国", "admin1": "江苏"}
        ]
    })");
}

/**
 * @brief 向窗口投递一次左键单击（按下 + 原位松开 = `WidgetWindow::onClicked`）。
 * @param window 目标窗口。
 * @param windowPos 窗口坐标（布局函数返回的矩形与它同一坐标系）。
 */
void clickAt(QWidget* window, const QPoint& windowPos)
{
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(windowPos), QPointF(windowPos),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(window, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(windowPos), QPointF(windowPos),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(window, &release);
}
}  // namespace
