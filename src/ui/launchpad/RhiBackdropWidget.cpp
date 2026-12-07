/**
 * @file   RhiBackdropWidget.cpp
 * @brief  RhiBackdropWidget 的实现。
 */
#include <QDir>
#include <QFile>
#include <QImage>
#include <QLoggingCategory>
#include <QPalette>

#include <QVector4D>
#include <rhi/qrhi.h>
#include <rhi/qshader.h>

#include "ui/launchpad/RhiBackdropWidget.hpp"

namespace my_dock::ui
{
namespace
{
Q_LOGGING_CATEGORY(lcRhiBackdrop, "mydock.launchpad.rhibackdrop")

/// @brief 从 Qt 资源读取 .qsb 字节并解析成 QShader。
QShader loadShader(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        qCWarning(lcRhiBackdrop) << "cannot open shader" << path;
        return QShader();
    }
    return QShader::fromSerialized(file.readAll());
}
}  // namespace

/// @brief 构造：交给 QRhiWidget 在首次显示时初始化后端。
RhiBackdropWidget::RhiBackdropWidget(QWidget* parent) : QRhiWidget(parent)
{
    // 背景控件不需要焦点，也不接收鼠标：事件继续由父窗口处理
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
}

void RhiBackdropWidget::setClearColor(const QColor& color)
{
    m_clear = color;
    update();
}

void RhiBackdropWidget::initialize(QRhiCommandBuffer* cb)
{
    Q_UNUSED(cb)
    // 诊断：dock 没有控制台，把初始化结果落到 %TEMP%\my_dock-perf\dock-dcomp.log
    if (qEnvironmentVariableIntValue("MYDOCK_DOCK_LOG") == 1)
    {
        const QString dir = QDir(QDir::tempPath()).filePath(QStringLiteral("my_dock-perf"));
        QDir().mkpath(dir);
        QFile file(QDir(dir).filePath(QStringLiteral("dock-dcomp.log")));
        if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        {
            file.write("rhi backdrop initialized\n");
            file.flush();
        }
    }
}

void RhiBackdropWidget::render(QRhiCommandBuffer* cb)
{
    QRhiRenderTarget* target = renderTarget();
    if (target == nullptr || cb == nullptr)
    {
        return;
    }
    cb->beginPass(target, m_clear, {1.0f, 0});
    cb->endPass();
}
}  // namespace my_dock::ui
