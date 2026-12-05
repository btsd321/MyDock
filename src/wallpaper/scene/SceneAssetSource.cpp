/**
 * @file   SceneAssetSource.cpp
 * @brief  场景资源定位与读取实现。
 */
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/scene/SceneAssetSource.hpp"

namespace my_dock::wallpaper::scene::detail
{
namespace
{
Q_LOGGING_CATEGORY(lcSceneAssets, "mydock.wallpaper.scene.assets")

/**
 * @brief 写入失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}
/**
 * @brief 在根目录内解析一个相对路径。
 * @param root 根目录（绝对路径）；空串表示没有该根。
 * @param relative 资源引用的相对路径（来自不可信的场景文件）。
 * @return 绝对路径；根为空、引用为绝对路径或规范化后越出根目录时返回空串。
 * @note 包含检查按大小写敏感比较：规范化后 `joined` 的前缀就是 `base` 本身，与文件系统是否
 *       大小写敏感无关；大小写不敏感的比较会把 `/tmp/root` 之外的 `/tmp/ROOT/secret` 也放过。
 */
QString resolveInside(const QString& root, const QString& relative)
{
    if (root.isEmpty() || relative.isEmpty() || QDir::isAbsolutePath(relative) ||
        relative.contains(QLatin1Char(':')))
    {
        return {};
    }
    const QString base = QDir::cleanPath(QDir(root).absolutePath());
    const QString joined = QDir::cleanPath(base + QLatin1Char('/') + relative);
    if (!joined.startsWith(base + QLatin1Char('/')))
    {
        return {};
    }
    return joined;
}
/**
 * @brief 读一个文件（带大小上限）。
 * @param path 绝对路径。
 * @return 内容；不存在、不是普通文件、超过 `kMaxPkgEntryBytes` 或读失败返回 nullopt。
 */
std::optional<QByteArray> readLimitedFile(const QString& path)
{
    const QFileInfo info(path);
    if (path.isEmpty() || !info.isFile() || info.size() > format::kMaxPkgEntryBytes)
    {
        return std::nullopt;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::nullopt;
    }
    QByteArray bytes = file.readAll();
    if (bytes.size() != info.size())
    {
        return std::nullopt;
    }
    return bytes;
}

}  // namespace

SceneAssetSource::SceneAssetSource() = default;

SceneAssetSource::~SceneAssetSource() = default;

bool SceneAssetSource::open(const SceneSource& source, QString* error)
{
    close();
    if (!source.pkgPath.isEmpty())
    {
        m_archive = format::PkgArchive::open(source.pkgPath, error);
        if (!m_archive)
        {
            return false;
        }
    }
    else if (source.projectDir.isEmpty())
    {
        setError(error, QStringLiteral("场景来源为空"));
        return false;
    }
    // 校验通过后才记来源：失败时 isOpen() 必须仍为 false
    m_source = source;
    return true;
}

void SceneAssetSource::close()
{
    m_archive.reset();
    m_source = SceneSource();
}

bool SceneAssetSource::isOpen() const
{
    return m_archive != nullptr || !m_source.projectDir.isEmpty();
}

std::optional<QByteArray> SceneAssetSource::readProjectFile(const QString& path) const
{
    return readLimitedFile(resolveInside(m_source.projectDir, path));
}

std::optional<QByteArray> SceneAssetSource::read(const QString& path) const
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    if (m_archive)
    {
        if (m_archive->find(path).has_value())
        {
            QString error;
            std::optional<QByteArray> bytes = m_archive->read(path, &error);
            if (bytes.has_value())
            {
                return bytes;
            }
            qCWarning(lcSceneAssets).noquote() << "读包内资源失败" << path << error;
        }
    }
    if (std::optional<QByteArray> bytes = readLimitedFile(resolveInside(m_source.projectDir, path)))
    {
        return bytes;
    }
    return readLimitedFile(resolveInside(m_source.weAssetsDir, path));
}
}  // namespace my_dock::wallpaper::scene::detail