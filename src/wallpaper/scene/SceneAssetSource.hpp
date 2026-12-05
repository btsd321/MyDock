/**
 * @file   SceneAssetSource.hpp
 * @brief  场景资源读取：按「scene.pkg → 项目目录 → WE assets」顺序解析并读取资源。
 *
 * @details
 * 从 `SceneRenderer.cpp` 抽出来的资源定位协作者：只做「相对路径 → 内容」的解析，
 * 不碰纹理、管线与渲染设备。所有文件系统路径一律在根目录内解析，含 `..` 或绝对路径
 * 的引用被拒绝；单文件大小受 `format::kMaxPkgEntryBytes` 限制。
 *
 * @note 内部头：只给 wallpaper/scene/ 下的实现文件用。
 */
#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

#include "wallpaper/WallpaperTypes.hpp"

namespace my_dock::wallpaper::format
{
class PkgArchive;
}

namespace my_dock::wallpaper::scene::detail
{
/**
 * @brief 场景资源读取器。
 */
class SceneAssetSource final
{
public:
    /// @brief 构造一个未打开的资源读取器。
    SceneAssetSource();

    /// @brief 析构（PkgArchive 不完整类型，定义放 cpp）。
    ~SceneAssetSource();

    SceneAssetSource(const SceneAssetSource&) = delete;
    SceneAssetSource& operator=(const SceneAssetSource&) = delete;

    /**
     * @brief 打开资源来源（可选的 scene.pkg + 项目目录 + WE assets）。
     * @param source 场景来源。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true；pkg 打不开或三种来源都为空时返回 false。
     */
    bool open(const SceneSource& source, QString* error);

    /// @brief 释放已打开的资源。
    void close();

    /// @brief 是否已打开。
    bool isOpen() const;

    /**
     * @brief 按「pkg → 项目目录 → WE assets」读一个资源。
     * @param path 资源相对路径。
     * @return 内容；都找不到返回 nullopt。
     */
    std::optional<QByteArray> read(const QString& path) const;

    /**
     * @brief 只从项目目录读一个文件（不查 scene.pkg 与 WE assets）。
     * @param path 相对路径。
     * @return 内容；项目目录缺失或文件不可读时返回 nullopt。
     * @note 项目描述文件（project.json）必须来自松散目录：包内的同名文件不应改写
     *       场景主文件的选择。
     */
    std::optional<QByteArray> readProjectFile(const QString& path) const;

private:
    std::unique_ptr<format::PkgArchive> m_archive;  ///< scene.pkg；松散目录为空
    SceneSource m_source;                           ///< 场景来源
};
}  // namespace my_dock::wallpaper::scene::detail