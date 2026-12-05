/**
 * @file   DockWorkAreaController.hpp
 * @brief  dock 的工作区预留（AppBar）：注册、预留、释放与释放后的几何重算通知。
 *
 * @details
 * 从 `DockWindow` 抽出来的协作者：只关心「要不要把 dock 的厚度从桌面工作区里让出来」，
 * 不读设置、不管可见性——需要预留时由窗口调 `apply()`，原因是设置 / 自动隐藏 / 免打扰
 * 的组合判断属于窗口自己的状态机。
 *
 * @note 释放与几何重算走同一个信号出口：隐藏路径与设置路径都调 `release()`，
 *       窗口收到 `released()` 后统一重算屏幕几何，两处逻辑不会漂移。
 */
#pragma once

#include <QObject>
#include <QRect>
#include <Qt>
#include <QtGlobal>

#include "win/system/AppBar.hpp"

namespace my_dock::ui
{
/**
 * @brief dock 的工作区预留控制器。
 */
class DockWorkAreaController final : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief 构造控制器。
     * @param parent 父对象。
     */
    explicit DockWorkAreaController(QObject* parent = nullptr);

    /**
     * @brief 申请（或维持）工作区预留。
     * @param hwnd 宿主窗口句柄；0 表示窗口还没显示，跳过 attach（winId() 未创建的替代）。
     * @param dockRect 需要预留的屏幕矩形。
     * @param edge dock 停靠边。
     * @return 预留成功返回 true；未 attach 或失败返回 false。
     */
    bool apply(quintptr hwnd, const QRect& dockRect, Qt::Edge edge);

    /**
     * @brief 释放预留。
     * @note 真的从「已注册」变为「未注册」时发出 released()。
     */
    void release();

    /// @brief 是否已向系统注册为 AppBar。
    bool isAttached() const;

    /// @brief 系统回调消息号；未注册时为 0。
    quint32 callbackMessage() const;

signals:
    /// @brief 预留已释放：窗口需要重算屏幕几何。
    void released();

private:
    win::AppBar m_appBar;  ///< AppBar 注册与预留
};
}  // namespace my_dock::ui
