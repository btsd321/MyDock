/**
 * @file   JsonFile.hpp
 * @brief  读写 JSON 对象文件：限额、解析与原子写入。
 *
 * @details
 * `readJsonObjectFile()` 负责「打开 → 限额 → 读取 → 解析 → 要求根是对象」，
 * `writeJsonObjectFile()` 负责「QSaveFile 写入 → 提交」。两者都只返回状态与必要的
 * 细节（文件错误描述、解析器描述、字节偏移、字节数），错误文案由调用方按自己的措辞组装。
 *
 * @note 只依赖 QtCore，不碰 UI：可在无 GUI 的单测里用临时目录跑。
 */
#pragma once

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QString>

namespace my_dock::core
{
/**
 * @brief 读 JSON 对象文件的结果种类。
 */
enum class JsonFileStatus
{
    Ok,           ///< 读取并解析成功，根节点是对象
    Missing,      ///< 文件不存在
    OpenFailed,   ///< 打不开（权限、被占用等；不含「不存在」）
    TooLarge,     ///< 超过调用方给的上限
    ReadFailed,   ///< 打开成功但读取中途失败（磁盘错误等）
    ParseFailed,  ///< JSON 语法错误，细节见 `detail` / `offset`
    NotObject,    ///< 语法正确但根节点不是对象
};

/**
 * @brief 读 JSON 对象文件的结果。
 */
struct JsonFileResult
{
    JsonFileStatus status{JsonFileStatus::Ok};  ///< 结果种类
    QJsonObject object;                         ///< `Ok` 时有效
    QString detail;                             ///< `OpenFailed` / `ReadFailed` 时的文件错误描述，
                                                ///< `ParseFailed` 时的解析器描述
    qint64 offset{0};                           ///< `ParseFailed` 时的字节偏移
    qint64 size{0};                             ///< 实际文件大小（未能打开时为 0）
};

/**
 * @brief 读一个 JSON 对象文件。
 * @param path 文件绝对路径。
 * @param maxBytes 允许的最大字节数；超过即 `TooLarge`。
 * @return 结果对象；调用方据 `status` 组装自己的错误文案。
 * @note 读取量被限制在 `maxBytes + 1` 字节：既保证「超限不读进内存」，也能识别
 *       「判长之后文件又变大」的竞态。
 * @note 读完立即关闭文件：调用方随后可能用 `QSaveFile` 覆盖同一路径，Windows 上留着
 *       读句柄会让替换失败。
 */
inline JsonFileResult readJsonObjectFile(const QString& path, qint64 maxBytes)
{
    JsonFileResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        result.detail = file.errorString();
        // QFileDevice::FileError 没有「文件不存在」这一类（打开失败一律 OpenError），
        // 所以只在失败路径上补一次 stat 来区分「没有这个文件」与「有文件但打不开」；
        // stat 本身失败（父目录不可搜索）也按不存在处理，与调用方的「按无配置启动」一致
        result.status =
            QFileInfo(path).exists() ? JsonFileStatus::OpenFailed : JsonFileStatus::Missing;
        return result;
    }

    result.size = file.size();
    if (result.size > maxBytes)
    {
        file.close();
        result.status = JsonFileStatus::TooLarge;
        return result;
    }

    const QByteArray payload = file.read(maxBytes + 1);
    if (payload.size() > maxBytes)
    {
        file.close();
        result.status = JsonFileStatus::TooLarge;
        return result;
    }
    // 读到的字节数必须和 stat 出来的大小一致：启动期间文件被改写 / 截断时，
    // 只读回半个 JSON 会被当成语法错误，这里按读取失败上报更诚实
    if (file.error() != QFileDevice::NoError || payload.size() < result.size)
    {
        // 先取文案再 close()：close() 成功时会 unsetError()，之后 errorString() 就成了空串
        const QString readError = file.errorString();
        const bool ioFailed = file.error() != QFileDevice::NoError;
        file.close();
        result.status = JsonFileStatus::ReadFailed;
        result.detail = ioFailed ? readError
                                 : QStringLiteral("文件在读取期间变短（%1 / %2 字节）")
                                       .arg(payload.size())
                                       .arg(result.size);
        return result;
    }
    file.close();

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError)
    {
        result.status = JsonFileStatus::ParseFailed;
        result.detail = parseError.errorString();
        result.offset = parseError.offset;
        return result;
    }
    if (!document.isObject())
    {
        result.status = JsonFileStatus::NotObject;
        return result;
    }

    result.object = document.object();
    result.status = JsonFileStatus::Ok;
    return result;
}

/**
 * @brief 原子写 JSON 对象文件的结果种类。
 */
enum class JsonWriteStatus
{
    Ok,               ///< 写入并提交成功
    OpenFailed,       ///< 打不开目标文件（权限、目录不存在等）
    WriteIncomplete,  ///< 写入字节数不足（随后已取消临时文件）
    CommitFailed,     ///< 提交（原子替换）失败
};

/**
 * @brief 写 JSON 对象文件的结果。
 */
struct JsonWriteResult
{
    JsonWriteStatus status{JsonWriteStatus::Ok};  ///< 结果种类
    qint64 written{0};                            ///< 实际写入字节数（`WriteIncomplete` 时用）
    qint64 expected{0};                           ///< 期望写入字节数（`WriteIncomplete` 时用）
};

/**
 * @brief 原子写一个 JSON 对象文件（`QSaveFile`：写临时文件后替换）。
 * @param path 目标文件绝对路径。
 * @param object 要写入的对象。
 * @return 结果对象；调用方据 `status` 组装自己的错误文案。
 * @note 调用方负责保证父目录存在：这里不建目录，避免「路径打错」被静默创建。
 * @note 写入不完整时已调用 `cancelWriting()`，不会留下半截 JSON。
 */
inline JsonWriteResult writeJsonObjectFile(const QString& path, const QJsonObject& object)
{
    JsonWriteResult result;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        result.status = JsonWriteStatus::OpenFailed;
        return result;
    }

    const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Indented);
    result.written = file.write(payload);
    result.expected = payload.size();
    if (result.written != result.expected)
    {
        file.cancelWriting();
        result.status = JsonWriteStatus::WriteIncomplete;
        return result;
    }
    if (!file.commit())
    {
        result.status = JsonWriteStatus::CommitFailed;
        return result;
    }
    result.status = JsonWriteStatus::Ok;
    return result;
}
}  // namespace my_dock::core
