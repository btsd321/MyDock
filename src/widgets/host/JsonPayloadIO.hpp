/**
 * @file   JsonPayloadIO.hpp
 * @brief  小部件持久化共用的一段「原子写字节」：按需建目录 + QSaveFile 替换。
 *
 * @details
 * `widgets.json`、`widget-data/<id>.json` 与宿主状态文件都走同一条写入路径：先确保父目录
 * 存在，再用 `QSaveFile` 写临时文件并提交，断电或崩溃不会留下半个 JSON。错误文案由调用方
 * 用自己的措辞给出，这里只填文案本身（路径已经过 `core::toUserPath()`）。
 *
 * @note 只依赖 QtCore 与 core 的路径展示；不碰网络与 GUI。
 */
#pragma once

#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QString>

#include "core/PathText.hpp"

namespace my_dock::widgets
{
/**
 * @brief 原子写一段字节到指定路径（按需创建父目录）。
 * @param path 目标文件绝对路径。
 * @param payload 已序列化的内容。
 * @param error 可选错误输出；失败时写入中文原因。
 * @return 成功返回 true。
 */
inline bool writeJsonPayload(const QString& path, const QByteArray& payload, QString* error)
{
    const QFileInfo info(path);
    if (!info.dir().exists() && !QDir().mkpath(info.absolutePath()))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("无法创建目录：%1").arg(core::toUserPath(info.absolutePath()));
        }
        return false;
    }

    // QSaveFile：写临时文件后原子替换，断电或崩溃不会留下半个 JSON
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("无法写入文件：%1").arg(core::toUserPath(path));
        }
        return false;
    }
    if (file.write(payload) != payload.size())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("写入不完整：%1").arg(core::toUserPath(path));
        }
        file.cancelWriting();
        return false;
    }
    if (!file.commit())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("文件提交失败：%1").arg(core::toUserPath(path));
        }
        return false;
    }
    return true;
}
}  // namespace my_dock::widgets
