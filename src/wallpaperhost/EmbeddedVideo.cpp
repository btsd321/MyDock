/**
 * @file   EmbeddedVideo.cpp
 * @brief  场景内嵌 MP4 的查找、解析与缓存写入实现。
 *
 * @details
 * 候选按存储长度降序排列后只取前 `kMaxEmbeddedVideoCandidates` 个；每个候选整条读入后交给
 * `format::parseTexFile()`，只有 `isVideoMp4` 且 `embeddedVideo` 非空才采用。
 * 缓存文件名是 MP4 内容的 SHA-256（十六进制）加 `.mp4`，写入用 `QSaveFile` 原子落盘。
 *
 * @note 扫描与读取都有上限，避免场景内容拖慢首帧：
 * - 松散目录的递归查找每遍历到一个文件就计数（不只看通过 `*.tex` 过滤的那些），
 *   计到 `kMaxLooseFilesScanned` 就停止遍历；
 * - 候选的整条读取按累计字节记账，超过 `kMaxEmbeddedVideoBytesRead` 就停止尝试：
 *   单个候选最大 `format::kMaxPkgEntryBytes`，不限总量时最坏会读满 8 个候选。
 */
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSaveFile>
#include <QStringList>
#include <algorithm>
#include <memory>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/format/PkgArchive.hpp"
#include "wallpaper/format/TexFile.hpp"
#include "wallpaperhost/EmbeddedVideo.hpp"

namespace my_dock::wallpaperhost
{
namespace
{
namespace format = wallpaper::format;

/// 松散目录里最多检查的文件数：遍历到的每个文件都计数，不只是 `.tex`。
constexpr qint32 kMaxLooseFilesScanned = 20000;

/// 探测内嵌视频时允许累计读取的字节数：单个候选最大 `format::kMaxPkgEntryBytes`，
/// 不限总量时最坏会读满 `kMaxEmbeddedVideoCandidates` 个（约 4 GiB）。
constexpr qint64 kMaxEmbeddedVideoBytesRead = 1024LL * 1024 * 1024;

/**
 * @brief 一个 `.tex` 候选。
 */
struct TexCandidate
{
    QString path;      ///< 包内路径或磁盘绝对路径
    qint64 length{0};  ///< 存储长度（用于排序）
};

/**
 * @brief 判断路径是不是 `.tex`。
 * @param path 路径。
 * @return 扩展名为 tex（大小写不敏感）返回 true。
 */
bool isTexPath(const QString& path)
{
    return path.endsWith(QStringLiteral(".tex"), Qt::CaseInsensitive);
}

/**
 * @brief 追加一行说明。
 * @param diagnostics 输出位置，可为 nullptr。
 * @param line 说明文字。
 */
void note(QString* diagnostics, const QString& line)
{
    if (diagnostics == nullptr)
    {
        return;
    }
    if (!diagnostics->isEmpty())
    {
        diagnostics->append(QLatin1Char('\n'));
    }
    diagnostics->append(line);
}

/**
 * @brief 只保留体积最大的若干候选。
 * @param candidates 全部候选。
 * @return 按长度降序截断后的列表。
 */
QList<TexCandidate> largestCandidates(QList<TexCandidate> candidates)
{
    std::sort(candidates.begin(), candidates.end(),
              [](const TexCandidate& left, const TexCandidate& right)
              {
                  return left.length > right.length;
              });
    if (candidates.size() > kMaxEmbeddedVideoCandidates)
    {
        candidates.resize(kMaxEmbeddedVideoCandidates);
    }
    return candidates;
}

/**
 * @brief 从纹理字节里取内嵌 MP4。
 * @param bytes `.tex` 文件字节。
 * @return MP4 字节；不是视频纹理或解析失败返回 `nullopt`。
 */
std::optional<QByteArray> videoFromTex(const QByteArray& bytes)
{
    const std::optional<format::TexFile> tex = format::parseTexFile(bytes, nullptr);
    if (!tex.has_value() || !tex->isVideoMp4 || tex->embeddedVideo.isEmpty())
    {
        return std::nullopt;
    }
    return tex->embeddedVideo;
}

/**
 * @brief 在 scene.pkg 里找内嵌视频。
 * @param pkgPath scene.pkg 路径。
 * @param diagnostics 说明输出。
 * @return MP4 字节；没有返回 `nullopt`。
 */
std::optional<QByteArray> findInPackage(const QString& pkgPath, QString* diagnostics)
{
    QString error;
    const std::unique_ptr<format::PkgArchive> archive = format::PkgArchive::open(pkgPath, &error);
    if (archive == nullptr)
    {
        note(diagnostics, QStringLiteral("scene.pkg 打不开：%1").arg(error));
        return std::nullopt;
    }
    QList<TexCandidate> candidates;
    for (const format::PkgEntry& entry : archive->entries())
    {
        if (isTexPath(entry.path))
        {
            candidates.append(TexCandidate{entry.path, entry.length});
        }
    }
    qint64 readBytes = 0;
    for (const TexCandidate& candidate : largestCandidates(candidates))
    {
        if (readBytes + candidate.length > kMaxEmbeddedVideoBytesRead)
        {
            // 提前结束：后面的候选只会更大，继续读就成了无上限的内存与首帧开销
            note(diagnostics, QStringLiteral("候选累计超过读取上限，停止查找"));
            return std::nullopt;
        }
        const std::optional<format::PkgEntry> entry = archive->find(candidate.path);
        if (!entry.has_value())
        {
            continue;
        }
        const std::optional<QByteArray> bytes = archive->readEntry(*entry, nullptr);
        if (!bytes.has_value())
        {
            continue;
        }
        readBytes += bytes->size();
        std::optional<QByteArray> video = videoFromTex(*bytes);
        if (video.has_value())
        {
            note(diagnostics, QStringLiteral("内嵌视频：%1").arg(candidate.path));
            return video;
        }
    }
    note(diagnostics, QStringLiteral("scene.pkg 里没有内嵌视频"));
    return std::nullopt;
}

/**
 * @brief 在松散目录里找内嵌视频。
 * @param projectDir 项目目录。
 * @param diagnostics 说明输出。
 * @return MP4 字节；没有返回 `nullopt`。
 */
std::optional<QByteArray> findInDirectory(const QString& projectDir, QString* diagnostics)
{
    QList<TexCandidate> candidates;
    // 不用 QDirIterator 的名字过滤器：那样只有通过 *.tex 过滤的条目会被计数，
    // 非 tex 文件照样被遍历。这里遍历全部文件、自己判断扩展名，计数才等于实际遍历量
    QDirIterator iterator(projectDir, QDir::Files, QDirIterator::Subdirectories);
    qint32 scanned = 0;
    while (iterator.hasNext() && scanned < kMaxLooseFilesScanned)
    {
        iterator.next();
        ++scanned;
        const QFileInfo info = iterator.fileInfo();
        if (!isTexPath(info.fileName()))
        {
            continue;
        }
        if (info.size() > format::kMaxPkgEntryBytes)
        {
            continue;
        }
        candidates.append(TexCandidate{info.absoluteFilePath(), info.size()});
    }
    if (scanned >= kMaxLooseFilesScanned && iterator.hasNext())
    {
        note(diagnostics, QStringLiteral("项目目录文件过多，只扫描了前 %1 个").arg(scanned));
    }
    qint64 readBytes = 0;
    for (const TexCandidate& candidate : largestCandidates(candidates))
    {
        if (readBytes + candidate.length > kMaxEmbeddedVideoBytesRead)
        {
            // 提前结束：后面的候选只会更大，继续读就成了无上限的内存与首帧开销
            note(diagnostics, QStringLiteral("候选累计超过读取上限，停止查找"));
            return std::nullopt;
        }
        QFile file(candidate.path);
        if (!file.open(QIODevice::ReadOnly))
        {
            continue;
        }
        const QByteArray bytes = file.readAll();
        readBytes += bytes.size();
        std::optional<QByteArray> video = videoFromTex(bytes);
        if (video.has_value())
        {
            note(diagnostics, QStringLiteral("内嵌视频：%1").arg(candidate.path));
            return video;
        }
    }
    note(diagnostics, QStringLiteral("项目目录里没有内嵌视频"));
    return std::nullopt;
}

/**
 * @brief 删掉缓存目录里最久未使用的多余文件。
 * @param dir 缓存目录。
 * @param keep 本次正在使用的文件名（不删）。
 */
void pruneCache(const QDir& dir, const QString& keep)
{
    QFileInfoList files =
        dir.entryInfoList({QStringLiteral("*.mp4")}, QDir::Files, QDir::Time | QDir::Reversed);
    // Reversed：最旧的在前
    qsizetype excess = files.size() - kMaxCachedVideos;
    for (const QFileInfo& info : files)
    {
        if (excess <= 0)
        {
            break;
        }
        if (info.fileName() == keep)
        {
            continue;
        }
        if (QFile::remove(info.absoluteFilePath()))
        {
            --excess;
        }
    }
}

/**
 * @brief 把视频写进缓存目录（内容哈希命名，已存在则复用）。
 * @param video MP4 字节。
 * @param cacheDir 缓存目录。
 * @param diagnostics 说明输出。
 * @return 文件绝对路径；写入失败返回 `nullopt`。
 */
std::optional<QString> writeCache(const QByteArray& video, const QString& cacheDir,
                                  QString* diagnostics)
{
    QDir dir(cacheDir);
    if (!dir.mkpath(QStringLiteral(".")))
    {
        note(diagnostics, QStringLiteral("无法创建缓存目录"));
        return std::nullopt;
    }
    const QString name =
        QString::fromLatin1(QCryptographicHash::hash(video, QCryptographicHash::Sha256).toHex()) +
        QStringLiteral(".mp4");
    const QString path = dir.absoluteFilePath(name);
    const QFileInfo existing(path);
    if (existing.isFile() && existing.size() == video.size())
    {
        // 复用：刷新修改时间，让清理按「最近使用」保留它
        QFile file(path);
        if (file.open(QIODevice::ReadWrite))
        {
            file.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        }
        pruneCache(dir, name);
        return path;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(video) != video.size() || !file.commit())
    {
        note(diagnostics, QStringLiteral("写缓存失败：%1").arg(file.errorString()));
        return std::nullopt;
    }
    pruneCache(dir, name);
    return path;
}
}  // namespace

std::optional<QString> extractEmbeddedVideo(const wallpaper::SceneSource& source,
                                            const QString& cacheDir, QString* diagnostics)
{
    std::optional<QByteArray> video;
    if (!source.pkgPath.isEmpty())
    {
        video = findInPackage(source.pkgPath, diagnostics);
    }
    else if (!source.projectDir.isEmpty() && QFileInfo(source.projectDir).isDir())
    {
        video = findInDirectory(source.projectDir, diagnostics);
    }
    else
    {
        note(diagnostics, QStringLiteral("场景没有可读的 pkg 或项目目录"));
    }
    if (!video.has_value())
    {
        return std::nullopt;
    }
    return writeCache(*video, cacheDir, diagnostics);
}
}  // namespace my_dock::wallpaperhost
