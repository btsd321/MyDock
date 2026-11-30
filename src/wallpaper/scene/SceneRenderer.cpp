/**
 * @file   SceneRenderer.cpp
 * @brief  场景渲染器的最小实现：不含渲染后端，`open()` 一律返回 false。
 *
 * @details
 * 本实现让依赖 `SceneRenderer` 的目标（壁纸辅助进程）能够链接：
 * - `open()` 返回 false，失败原因为「场景渲染器不可用」；
 * - 其余成员按「未打开」处理（`isOpen()` 为 false、`render()` 返回 `nullopt`）。
 * 辅助进程据此对没有内嵌视频的场景上报 `backend_unavailable`，dock 回退到下一级来源。
 */
#include "wallpaper/scene/SceneRenderer.hpp"

namespace my_dock::wallpaper::scene
{
namespace
{
/**
 * @brief 写失败原因。
 * @param error 输出位置，可为 nullptr。
 */
void writeUnavailable(QString* error)
{
    if (error != nullptr)
    {
        *error = QStringLiteral("场景渲染器不可用");
    }
}
}  // namespace

/// 渲染器状态：本实现没有任何资源。
struct SceneRenderer::Impl
{
};

SceneRenderer::SceneRenderer() = default;

SceneRenderer::~SceneRenderer() = default;

SceneRenderer::SceneRenderer(SceneRenderer&& other) noexcept = default;

SceneRenderer& SceneRenderer::operator=(SceneRenderer&& other) noexcept = default;

bool SceneRenderer::open(const SceneSource& source, RenderBackendPreference preference,
                         QString* error)
{
    Q_UNUSED(source)
    Q_UNUSED(preference)
    close();
    writeUnavailable(error);
    return false;
}

void SceneRenderer::close()
{
    m_impl.reset();
}

bool SceneRenderer::isOpen() const
{
    return false;
}

std::optional<RenderBackendKind> SceneRenderer::backend() const
{
    return std::nullopt;
}

bool SceneRenderer::isAnimated() const
{
    return false;
}

QSize SceneRenderer::sceneSize() const
{
    return {};
}

std::optional<QImage> SceneRenderer::render(const QSize& targetSize, qint64 timeMs, QString* error)
{
    Q_UNUSED(targetSize)
    Q_UNUSED(timeMs)
    writeUnavailable(error);
    return std::nullopt;
}
}  // namespace my_dock::wallpaper::scene
