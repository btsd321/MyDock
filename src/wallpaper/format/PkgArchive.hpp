/**
 * @file   PkgArchive.hpp
 * @brief  Wallpaper Engine `scene.pkg` 容器：解析 PKGV 索引，按路径读取条目。
 *
 * @details
 * 格式（交叉参考 RePKG 与 dsh-wallpaper-engine 的 `lib/pkg-read.js`，均为 MIT）：
 * - 头：int32 长度前缀的 magic（`PKGVxxxx`）+ int32 条目数；
 * - 每个条目：int32 长度前缀的路径 + uint32 偏移 + uint32 长度；偏移相对索引结束处；
 * - 条目数据通常原样存放；少数打包器写成 LZ4 链（int64 原始大小，随后重复
 *   [int32 解压大小][int32 压缩大小][LZ4 块]），`readEntry()` 自动识别并解压。
 *
 * @note
 * - 路径按大小写不敏感匹配（WE 的材质引用大小写不统一）。
 * - 打开时只读索引；条目数据按需读取，文件句柄由本对象持有直到析构。
 * - 所有偏移与长度都核对文件大小与 `FormatLimits.hpp` 的上限。
 */
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <memory>
#include <optional>

namespace my_dock::wallpaper::format
{
/**
 * @brief PKG 索引里的一个条目。
 */
struct PkgEntry
{
    QString path;        ///< 包内路径（原样大小写，`/` 分隔）
    qint64 offset{0};    ///< 数据在文件内的绝对偏移
    qint64 length{0};    ///< 存储长度（压缩时为压缩后长度）
};

/**
 * @brief 打开的 PKG 容器。
 */
class PkgArchive final
{
public:
    /**
     * @brief 打开并解析索引。
     * @param path scene.pkg 路径。
     * @param error 失败原因，可为 nullptr。
     * @return 容器；文件不可读、magic 不对或索引越界返回空指针。
     */
    static std::unique_ptr<PkgArchive> open(const QString& path, QString* error);

    /**
     * @brief 从内存解析（单测与已整块读入的场合）。
     * @param bytes 整个 pkg 的字节，按值保存。
     * @param error 失败原因，可为 nullptr。
     * @return 容器；格式错误返回空指针。
     */
    static std::unique_ptr<PkgArchive> fromBytes(QByteArray bytes, QString* error);

    ~PkgArchive();

    PkgArchive(const PkgArchive&) = delete;
    PkgArchive& operator=(const PkgArchive&) = delete;

    /// @brief 版本 magic（如 `PKGV0022`）。
    QString version() const;

    /// @brief 全部条目（索引顺序）。
    const QList<PkgEntry>& entries() const;

    /**
     * @brief 按路径查找条目（大小写不敏感）。
     * @param path 包内路径。
     * @return 条目；不存在返回 `nullopt`。
     */
    std::optional<PkgEntry> find(const QString& path) const;

    /**
     * @brief 读一个条目的数据（LZ4 链自动解压）。
     * @param entry 由 `entries()` / `find()` 得到的条目。
     * @param error 失败原因，可为 nullptr。
     * @return 数据；读失败、解压失败或超过上限返回 `nullopt`。
     */
    std::optional<QByteArray> readEntry(const PkgEntry& entry, QString* error) const;

    /**
     * @brief 按路径读条目（`find()` + `readEntry()` 的便捷组合）。
     * @param path 包内路径。
     * @param error 失败原因，可为 nullptr。
     * @return 数据；不存在或读失败返回 `nullopt`。
     */
    std::optional<QByteArray> read(const QString& path, QString* error) const;

private:
    struct Impl;
    explicit PkgArchive(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;  ///< 文件句柄或内存数据 + 索引
};
}  // namespace my_dock::wallpaper::format
