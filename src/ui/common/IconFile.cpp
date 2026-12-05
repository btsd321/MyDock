/**
 * @file   IconFile.cpp
 * @brief  图标文件判定的实现：后缀表、解码校验与文件选择框。
 */
#include <QCoreApplication>
#include <QFileDialog>
#include <QFileInfo>
#include <QImageReader>
#include <QMessageBox>
#include <QSize>
#include <QStandardPaths>

#include "ui/common/IconFile.hpp"

namespace my_dock::ui
{
namespace
{
/// 校验图片时解码到的尺寸：图标最终只有几十像素，没必要整图解码。
constexpr qint32 kIconValidationSize = 64;

/// 允许的图片单边上限：更大的图在 GUI 线程整图解码会卡顿，按不可用处理。
constexpr qint32 kMaxIconDimension = 8192;

/**
 * @brief 把文件框过滤器用的后缀拼成 `*.a *.b` 形式。
 * @param suffixes 后缀列表（不含点号）。
 * @return 过滤器片段。
 */
QString wildcardList(const QStringList& suffixes)
{
    return QStringLiteral("*.%1").arg(suffixes.join(QStringLiteral(" *.")));
}
}  // namespace

QStringList imageSuffixes()
{
    return {QStringLiteral("png"), QStringLiteral("ico"), QStringLiteral("bmp"),
            QStringLiteral("jpg"), QStringLiteral("jpeg")};
}

QStringList shellIconSuffixes()
{
    // 常见文档 / 压缩包 / 脚本也有各自的 shell 图标；不在这里列出的类型（如 .txt）
    // 只会拿到通用文件图标，仍然拒绝
    return {QStringLiteral("exe"),       QStringLiteral("dll"),  QStringLiteral("lnk"),
            QStringLiteral("url"),       QStringLiteral("msc"),  QStringLiteral("cpl"),
            QStringLiteral("appref-ms"), QStringLiteral("pdf"),  QStringLiteral("zip"),
            QStringLiteral("7z"),        QStringLiteral("rar"),  QStringLiteral("msi"),
            QStringLiteral("bat"),       QStringLiteral("cmd"),  QStringLiteral("ps1"),
            QStringLiteral("doc"),       QStringLiteral("docx"), QStringLiteral("xls"),
            QStringLiteral("xlsx"),      QStringLiteral("ppt"),  QStringLiteral("pptx"),
            QStringLiteral("mp3"),       QStringLiteral("mp4")};
}

IconFileKind classifyIconFile(const QString& path)
{
    const QFileInfo info(path);
    if (path.isEmpty() || !info.exists() || !info.isFile())
    {
        return IconFileKind::Rejected;
    }
    // 图片：必须真能解码（canRead() 只看文件头，截断 / 损坏的 png 会漏过）。
    // 按图标尺寸缩放解码：整图解码在大图 / 解压炸弹上会卡顿甚至触发 Qt 的分配上限，
    // 那种情况下合法的大图会被误判成「无法解码」
    QImageReader reader(path);
    if (reader.canRead())
    {
        const QSize source = reader.size();
        const bool knownSize = source.isValid() && !source.isEmpty();
        // 尺寸过大直接拒绝：PNG/BMP 的 setScaledSize() 只是解码后缩放，
        // 真正的大图（或解压炸弹）会在 GUI 线程里整图解码
        if (knownSize &&
            (source.width() > kMaxIconDimension || source.height() > kMaxIconDimension))
        {
            return IconFileKind::Rejected;
        }
        // 只往小里缩：小图放大解码没有意义，还会多一次重采样
        if (knownSize &&
            (source.width() > kIconValidationSize || source.height() > kIconValidationSize))
        {
            // KeepAspectRatio 对超长图会算出 0（1x2000 → 0x64），空尺寸会让 read() 返回空图
            QSize scaled =
                source.scaled(QSize(kIconValidationSize, kIconValidationSize), Qt::KeepAspectRatio);
            scaled = QSize(qMax<qint32>(1, scaled.width()), qMax<qint32>(1, scaled.height()));
            reader.setScaledSize(scaled);
        }
        if (!reader.read().isNull())
        {
            return IconFileKind::Image;
        }
        // 解码失败一律拒绝：超大图（PNG 会在缩放前整图解码）在 IconLoader 侧同样解不出来，
        // 存下路径只会让 dock 渲染成空白图标，不如让用户换一张图
    }
    // 非图片：只有这些类型能由 shell 提取出有意义的图标；其余文件（txt 等）
    // 只会得到通用文档图标，接受它等于把用户的图标换成一张废图
    return shellIconSuffixes().contains(info.suffix().toLower()) ? IconFileKind::ShellIcon
                                                                 : IconFileKind::Rejected;
}

QString pickIconFile(QWidget* parent, const QString& title)
{
    const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    const QString path = QFileDialog::getOpenFileName(
        parent, title, startDir,
        QCoreApplication::translate("my_dock::ui::IconFile",
                                    "图标与图片 (%1);;可提取图标的文件 (%2);;所有文件 (*.*)")
            .arg(wildcardList(imageSuffixes()), wildcardList(shellIconSuffixes())));
    if (path.isEmpty())
    {
        return {};
    }
    const QString absolute = QFileInfo(path).absoluteFilePath();
    if (classifyIconFile(absolute) != IconFileKind::Rejected)
    {
        return absolute;
    }
    // 不传父窗口：面板样式表会沿 parentWidget 链继承给子对话框，消息框没有
    // QFrame#panel 背景，会变成「浅色文字 + 系统默认底色」的不可读组合
    QMessageBox box(QMessageBox::Warning,
                    QCoreApplication::translate("my_dock::ui::IconFile", "选择图标"),
                    QCoreApplication::translate("my_dock::ui::IconFile",
                                                "请选择能解码的图片（%1）或可提取图标的文件"
                                                "（%2）：%3")
                        .arg(imageSuffixes().join(QStringLiteral(" / ")),
                             shellIconSuffixes().join(QStringLiteral(" / ")), absolute),
                    QMessageBox::Ok, nullptr);
    box.exec();
    return {};
}
}  // namespace my_dock::ui
