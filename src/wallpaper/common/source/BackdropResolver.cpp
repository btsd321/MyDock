/**
 * @file   BackdropResolver.cpp
 * @brief  启动台背景来源的优先级判定实现。
 *
 * @details
 * 按 `BackdropRequest::preference` 的显式偏好逐级尝试：
 * - 系统壁纸：只解析系统壁纸；
 * - Wallpaper Engine：WE 当前壁纸 → 系统壁纸；
 * - 自定义图片：自定义路径 → WE 当前壁纸 → 系统壁纸。
 * 每一级失败都在 diagnostics 里追加一行原因；外部事实全部来自 `BackdropProbes`，
 * 缺失的函数对象按「不可用」处理。
 *
 * Wallpaper Engine 这一级的步骤：
 * 1. 安装目录非空且壁纸进程在运行；
 * 2. 读 `<安装目录>/config.json`，按当前用户名取选中项，再按显示器序号取 `MonitorN`；
 * 3. 选中项的 `file` 是图片 → `ImageSource`；否则读同目录的 `project.json` 判定类型：
 *    video → `VideoSource`，scene → `SceneSource`（两者的主文件都必须存在；
 *    `scene.pkg` 存在才填 pkgPath），web / application → 跳过。
 *
 * @note
 * - 读文件前不判断大小：`readFile` 返回的字节交给解析器，解析器按 `kMaxJsonDocumentBytes` 拒绝。
 * - diagnostics 只用于日志，内容是中文说明，不作为程序判断依据。
 */
#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QStringView>

#include "wallpaper/common/source/BackdropResolver.hpp"
#include "wallpaper/source/WallpaperEngineConfig.hpp"
#include "wallpaper/source/WallpaperProject.hpp"

namespace my_dock::wallpaper
{
namespace
{
/// config.json 相对 WE 安装目录的文件名。
constexpr QStringView kConfigFileName = u"config.json";

/// project.json 相对项目目录的文件名。
constexpr QStringView kProjectFileName = u"project.json";

/// 打包场景文件名。
constexpr QStringView kScenePkgFileName = u"scene.pkg";

/// WE 内置资源目录名（相对安装目录）。
constexpr QStringView kAssetsDirName = u"assets";

/**
 * @brief 逐级判定的说明收集器。
 */
class DiagnosticLog
{
public:
    /**
     * @brief 绑定输出位置。
     * @param output 最终写入的字符串，可为 nullptr（此时只丢弃）。
     */
    explicit DiagnosticLog(QString* output) : m_output(output)
    {
    }

    /**
     * @brief 追加一行说明。
     * @param line 说明文字。
     */
    void add(const QString& line)
    {
        if (m_output != nullptr)
        {
            m_lines.append(line);
        }
    }

    /**
     * @brief 把收集到的说明写到输出位置（每行一条）。
     */
    void flush() const
    {
        if (m_output != nullptr)
        {
            *m_output = m_lines.join(QLatin1Char('\n'));
        }
    }

private:
    QString* m_output{nullptr};  ///< 输出位置
    QStringList m_lines;         ///< 已收集的说明
};

/**
 * @brief 判断文件是否存在（缺少探测函数时按不存在处理）。
 * @param probes 外部事实。
 * @param path 文件路径。
 * @return 是普通文件返回 true。
 */
bool probeIsFile(const BackdropProbes& probes, const QString& path)
{
    return !path.isEmpty() && probes.isFile && probes.isFile(path);
}

/**
 * @brief 读文件（缺少探测函数时按读不到处理）。
 * @param probes 外部事实。
 * @param path 文件路径。
 * @return 文件字节；读不到返回 `nullopt`。
 */
std::optional<QByteArray> probeReadFile(const BackdropProbes& probes, const QString& path)
{
    if (!probes.readFile)
    {
        return std::nullopt;
    }
    return probes.readFile(path);
}

/**
 * @brief 判断主文件是不是静态图片（WE 的图片型壁纸直接选中图片文件）。
 * @param path 主文件路径。
 * @return 扩展名是常见图片格式返回 true（大小写不敏感）。
 */
bool isImageFile(const QString& path)
{
    static const QStringList kImageSuffixes = {QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                               QStringLiteral("png"), QStringLiteral("bmp"),
                                               QStringLiteral("gif"), QStringLiteral("webp")};
    return kImageSuffixes.contains(QFileInfo(path).suffix().toLower());
}

/**
 * @brief 拼接目录与文件名，统一成正斜杠形式。
 * @param dir 目录。
 * @param name 文件或子目录名。
 * @return 规范化后的路径。
 */
QString joinPath(const QString& dir, QStringView name)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(dir) + QLatin1Char('/') + name);
}

/**
 * @brief `CustomImage` 偏好的第一级：自定义背景路径。
 * @param request 判定输入。
 * @param probes 外部事实。
 * @param log 说明收集器。
 * @return 文件存在时返回描述，否则 `nullopt`。
 */
std::optional<WallpaperDescriptor> resolveCustom(const BackdropRequest& request,
                                                 const BackdropProbes& probes, DiagnosticLog* log)
{
    if (request.customPath.isEmpty())
    {
        log->add(QStringLiteral("自定义背景：未设置"));
        return std::nullopt;
    }
    if (!probeIsFile(probes, request.customPath))
    {
        log->add(QStringLiteral("自定义背景：文件不存在，跳过"));
        return std::nullopt;
    }
    log->add(QStringLiteral("自定义背景：使用"));
    WallpaperDescriptor descriptor;
    descriptor.source = ImageSource{request.customPath};
    descriptor.origin = WallpaperOrigin::Custom;
    return descriptor;
}

/**
 * @brief 读 config.json 并取当前显示器的选中项。
 * @param installDir WE 安装目录。
 * @param request 判定输入。
 * @param probes 外部事实。
 * @param log 说明收集器。
 * @return 选中项；读不到返回 `nullopt`。
 */
std::optional<source::SelectedWallpaper> readSelection(const QString& installDir,
                                                       const BackdropRequest& request,
                                                       const BackdropProbes& probes,
                                                       DiagnosticLog* log)
{
    const std::optional<QByteArray> config =
        probeReadFile(probes, joinPath(installDir, kConfigFileName));
    if (!config)
    {
        log->add(QStringLiteral("Wallpaper Engine：读不到 config.json，跳过"));
        return std::nullopt;
    }
    const QString user = probes.currentUserName ? probes.currentUserName() : QString();
    QString error;
    const QList<source::SelectedWallpaper> selections =
        source::parseSelectedWallpapers(*config, user, &error);
    if (selections.isEmpty())
    {
        log->add(QStringLiteral("Wallpaper Engine：%1，跳过").arg(error));
        return std::nullopt;
    }
    const std::optional<source::SelectedWallpaper> selection =
        source::selectionForMonitor(selections, request.monitorIndex);
    if (!selection)
    {
        log->add(QStringLiteral("Wallpaper Engine：显示器 %1 与 Monitor0 都没有选中项，跳过")
                     .arg(request.monitorIndex));
    }
    return selection;
}

/**
 * @brief 按 project.json 把选中项换成来源。
 * @param selection 选中项。
 * @param installDir WE 安装目录。
 * @param probes 外部事实。
 * @param log 说明收集器。
 * @return 受支持的来源；不支持或读不到返回 `nullopt`。
 */
std::optional<WallpaperSource> sourceOfSelection(const source::SelectedWallpaper& selection,
                                                 const QString& installDir,
                                                 const BackdropProbes& probes, DiagnosticLog* log)
{
    const QString file = QDir::cleanPath(QDir::fromNativeSeparators(selection.file));
    if (isImageFile(file))
    {
        if (!probeIsFile(probes, file))
        {
            log->add(QStringLiteral("Wallpaper Engine：选中的图片不存在，跳过"));
            return std::nullopt;
        }
        return WallpaperSource{ImageSource{file}};
    }

    const QString projectDir = QFileInfo(file).path();
    const std::optional<QByteArray> projectBytes =
        probeReadFile(probes, joinPath(projectDir, kProjectFileName));
    if (!projectBytes)
    {
        log->add(QStringLiteral("Wallpaper Engine：读不到 project.json，跳过"));
        return std::nullopt;
    }
    QString error;
    const std::optional<source::WallpaperProject> project =
        source::parseWallpaperProject(*projectBytes, &error);
    if (!project)
    {
        log->add(QStringLiteral("Wallpaper Engine：%1，跳过").arg(error));
        return std::nullopt;
    }

    switch (project->type)
    {
        case source::ProjectType::Video:
        {
            if (!probeIsFile(probes, file))
            {
                log->add(QStringLiteral("Wallpaper Engine：视频文件不存在，跳过"));
                return std::nullopt;
            }
            return WallpaperSource{VideoSource{file}};
        }
        case source::ProjectType::Scene:
        {
            // 与 video 一致：选中的主文件必须存在，否则把「项目已被删除 /
            // 目录被移走」的判断留给宿主
            if (!probeIsFile(probes, file))
            {
                log->add(QStringLiteral("Wallpaper Engine：场景主文件不存在，跳过"));
                return std::nullopt;
            }
            SceneSource scene;
            scene.projectDir = projectDir;
            const QString pkgPath = joinPath(projectDir, kScenePkgFileName);
            if (probeIsFile(probes, pkgPath))
            {
                scene.pkgPath = pkgPath;
            }
            scene.weAssetsDir = joinPath(installDir, kAssetsDirName);
            return WallpaperSource{scene};
        }
        case source::ProjectType::Web:
            log->add(QStringLiteral("Wallpaper Engine：网页壁纸不支持，跳过"));
            return std::nullopt;
        case source::ProjectType::Application:
        default:
            log->add(QStringLiteral("Wallpaper Engine：程序壁纸不支持，跳过"));
            return std::nullopt;
    }
}

/**
 * @brief Wallpaper Engine 当前壁纸：`WallpaperEngine` 偏好的第一级、`CustomImage` 的二级回退。
 * @param request 判定输入。
 * @param probes 外部事实。
 * @param log 说明收集器。
 * @return 受支持的当前壁纸；否则 `nullopt`。
 */
std::optional<WallpaperDescriptor> resolveWallpaperEngine(const BackdropRequest& request,
                                                          const BackdropProbes& probes,
                                                          DiagnosticLog* log)
{
    const QString installDir =
        probes.wallpaperEngineInstallDir ? probes.wallpaperEngineInstallDir() : QString();
    if (installDir.isEmpty())
    {
        log->add(QStringLiteral("Wallpaper Engine：未安装，跳过"));
        return std::nullopt;
    }
    if (!probes.wallpaperEngineRunning || !probes.wallpaperEngineRunning())
    {
        log->add(QStringLiteral("Wallpaper Engine：未运行，跳过"));
        return std::nullopt;
    }
    const std::optional<source::SelectedWallpaper> selection =
        readSelection(installDir, request, probes, log);
    if (!selection)
    {
        return std::nullopt;
    }
    std::optional<WallpaperSource> wallpaperSource =
        sourceOfSelection(*selection, installDir, probes, log);
    if (!wallpaperSource)
    {
        return std::nullopt;
    }
    log->add(QStringLiteral("Wallpaper Engine：使用 %1 的当前壁纸").arg(selection->monitorKey));
    WallpaperDescriptor descriptor;
    descriptor.source = *wallpaperSource;
    descriptor.origin = WallpaperOrigin::WallpaperEngine;
    descriptor.monitorKey = selection->monitorKey;
    return descriptor;
}

/**
 * @brief 系统桌面壁纸：所有偏好的最终回退级。
 * @param probes 外部事实。
 * @param log 说明收集器。
 * @return 系统壁纸存在时返回描述，否则 `nullopt`。
 */
std::optional<WallpaperDescriptor> resolveSystem(const BackdropProbes& probes, DiagnosticLog* log)
{
    const QString path = probes.systemWallpaperPath ? probes.systemWallpaperPath() : QString();
    if (path.isEmpty())
    {
        log->add(QStringLiteral("系统壁纸：没有"));
        return std::nullopt;
    }
    if (!probeIsFile(probes, path))
    {
        log->add(QStringLiteral("系统壁纸：文件不存在"));
        return std::nullopt;
    }
    log->add(QStringLiteral("系统壁纸：使用"));
    WallpaperDescriptor descriptor;
    descriptor.source = ImageSource{path};
    descriptor.origin = WallpaperOrigin::System;
    return descriptor;
}
}  // namespace

std::optional<WallpaperDescriptor> resolveBackdrop(const BackdropRequest& request,
                                                   const BackdropProbes& probes,
                                                   QString* diagnostics)
{
    DiagnosticLog log(diagnostics);
    std::optional<WallpaperDescriptor> result;

    switch (request.preference)
    {
        case BackdropPreference::SystemWallpaper:
            log.add(QStringLiteral("偏好：系统壁纸，只解析系统壁纸"));
            result = resolveSystem(probes, &log);
            break;
        case BackdropPreference::WallpaperEngine:
            log.add(QStringLiteral("偏好：Wallpaper Engine 当前壁纸"));
            result = resolveWallpaperEngine(request, probes, &log);
            if (!result)
            {
                log.add(QStringLiteral("Wallpaper Engine 未提供可用壁纸，回退系统壁纸"));
                result = resolveSystem(probes, &log);
            }
            break;
        case BackdropPreference::CustomImage:
            log.add(QStringLiteral("偏好：指定图片"));
            result = resolveCustom(request, probes, &log);
            if (!result)
            {
                log.add(QStringLiteral("指定图片不可用，回退 Wallpaper Engine"));
                result = resolveWallpaperEngine(request, probes, &log);
            }
            if (!result)
            {
                log.add(QStringLiteral("Wallpaper Engine 未提供可用壁纸，回退系统壁纸"));
                result = resolveSystem(probes, &log);
            }
            break;
        default:
            log.add(QStringLiteral("偏好值无效，回退系统壁纸"));
            result = resolveSystem(probes, &log);
            break;
    }

    if (!result)
    {
        log.add(QStringLiteral("全部不可用：使用深色渐变"));
    }
    log.flush();
    return result;
}
}  // namespace my_dock::wallpaper
