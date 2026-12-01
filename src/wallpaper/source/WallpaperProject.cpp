/**
 * @file   WallpaperProject.cpp
 * @brief  创意工坊 `project.json` 的解析与项目类型推断。
 *
 * @details
 * - `type` 是字符串且认识（大小写不敏感）时直接采用；
 * - `type` 缺失、不是字符串或为空时按 `file` 的扩展名推断：
 *   `mp4/webm/mkv/avi/mov` → video，`html/htm` → web，其余 → scene；
 * - `type` 是不认识的非空字符串（如 `preset`）时按 scene 处理，与 dsh-wallpaper-engine 一致。
 *
 * @note `file` 必须是非空字符串，否则返回 `nullopt`：没有主文件就无从定位壁纸内容。
 */
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QStringList>

#include "wallpaper/format/FormatLimits.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper::source
{
namespace
{
/**
 * @brief 写失败原因（指针为空时什么也不做）。
 * @param error 输出位置，可为 nullptr。
 * @param message 失败原因。
 */
void writeError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 把 `type` 字段解析成项目类型。
 * @param declared `type` 字段的字符串值。
 * @return 认识的值返回对应类型；不认识返回 `nullopt`。
 */
std::optional<ProjectType> projectTypeFromKey(const QString& declared)
{
    if (declared.compare(QStringLiteral("scene"), Qt::CaseInsensitive) == 0)
    {
        return ProjectType::Scene;
    }
    if (declared.compare(QStringLiteral("video"), Qt::CaseInsensitive) == 0)
    {
        return ProjectType::Video;
    }
    if (declared.compare(QStringLiteral("web"), Qt::CaseInsensitive) == 0)
    {
        return ProjectType::Web;
    }
    if (declared.compare(QStringLiteral("application"), Qt::CaseInsensitive) == 0)
    {
        return ProjectType::Application;
    }
    return std::nullopt;
}

/**
 * @brief 按主文件扩展名推断项目类型。
 * @param file 主文件名。
 * @return 视频扩展名 → Video，网页扩展名 → Web，其余 → Scene。
 */
ProjectType inferProjectType(const QString& file)
{
    const QString suffix = QFileInfo(file).suffix().toLower();
    static const QStringList kVideoSuffixes = {QStringLiteral("mp4"), QStringLiteral("webm"),
                                               QStringLiteral("mkv"), QStringLiteral("avi"),
                                               QStringLiteral("mov")};
    static const QStringList kWebSuffixes = {QStringLiteral("html"), QStringLiteral("htm")};
    if (kVideoSuffixes.contains(suffix))
    {
        return ProjectType::Video;
    }
    if (kWebSuffixes.contains(suffix))
    {
        return ProjectType::Web;
    }
    return ProjectType::Scene;
}

/**
 * @brief 取对象里的字符串字段。
 * @param object JSON 对象。
 * @param key 字段名。
 * @return 字段是字符串时返回其值，否则返回空串。
 */
QString stringField(const QJsonObject& object, const QString& key)
{
    const QJsonValue value = object.value(key);
    return value.isString() ? value.toString() : QString();
}
}  // namespace

std::optional<WallpaperProject> parseWallpaperProject(const QByteArray& json, QString* error)
{
    if (json.size() > format::kMaxJsonDocumentBytes)
    {
        writeError(error, QStringLiteral("project.json 超过 %1 字节上限（实际 %2 字节）")
                              .arg(format::kMaxJsonDocumentBytes)
                              .arg(json.size()));
        return std::nullopt;
    }

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        writeError(error, QStringLiteral("project.json 不是有效的 JSON：%1（偏移 %2）")
                              .arg(parseError.errorString())
                              .arg(parseError.offset));
        return std::nullopt;
    }
    if (!document.isObject())
    {
        writeError(error, QStringLiteral("project.json 的根节点不是对象"));
        return std::nullopt;
    }
    const QJsonObject root = document.object();

    WallpaperProject project;
    project.file = stringField(root, QStringLiteral("file"));
    if (project.file.isEmpty())
    {
        writeError(error, QStringLiteral("project.json 的 file 字段缺失、不是字符串或为空"));
        return std::nullopt;
    }
    project.title = stringField(root, QStringLiteral("title"));
    project.preview = stringField(root, QStringLiteral("preview"));

    const QString declared = stringField(root, QStringLiteral("type"));
    if (declared.isEmpty())
    {
        project.type = inferProjectType(project.file);
    }
    else
    {
        project.type = projectTypeFromKey(declared).value_or(ProjectType::Scene);
    }
    return project;
}
}  // namespace my_dock::wallpaper::source
