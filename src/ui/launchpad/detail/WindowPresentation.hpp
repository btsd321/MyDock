/**
 * @file   WindowPresentation.hpp
 * @brief  启动台窗口的呈现方式判定（窗口内 GPU 合成 / 像素路径）。
 */
#pragma once

#include <QGuiApplication>
#include <QString>
#include <QtGlobal>

namespace my_dock::ui::detail
{
/**
 * @brief 是否走「窗口内 GPU 合成」的呈现方式。
 * @return 显式设置为 window、或平台插件是 windowsdcomp 时返回 true。
 * @note 测试目标跑在 minimal/offscreen 平台上，因此这里自然走像素路径。
 */
inline bool windowPresentationEnabled()
{
    // 显式设置优先（window / pixels 都可用于 A/B）；没设置时看平台插件：
    // 自编译的 windowsdcomp 下走窗口内 DComp 合成，真透明只在它之下成立
    const QString mode = qEnvironmentVariable("MYDOCK_PRESENT_MODE");
    if (!mode.isEmpty())
    {
        return mode.compare(QStringLiteral("window"), Qt::CaseInsensitive) == 0;
    }
    return QGuiApplication::platformName() == QLatin1String("windowsdcomp");
}
}  // namespace my_dock::ui::detail
