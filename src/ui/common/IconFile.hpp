/**
 * @file   IconFile.hpp
 * @brief  图标文件的后缀表、可用性判定与文件选择框：图标设置与文件夹编辑共用。
 *
 * @details
 * 两处对话框都要「让用户挑一个图标文件」：后缀清单决定文件框过滤器，`classifyIconFile()`
 * 决定选中后是否可用（图片必须真能解码，非图片只接受 shell 能提取图标的类型），
 * `pickIconFile()` 把这三步串成一次调用。放在 `ui/common` 是因为它同时被
 * `ui/dialogs/IconSettingsDialog` 与 `ui/dialogs/FolderEditDialog` 使用，
 * 而这两个对话框的公共依赖不该由其中一个的头文件提供。
 *
 * @note 判定与选择框都在 GUI 线程执行，只读文件头 / 解码一帧小图，不做网络访问。
 */
#pragma once

#include <QString>
#include <QStringList>
#include <QtGlobal>

class QWidget;

namespace my_dock::ui
{
/**
 * @brief 选中文件的类别。
 */
enum class IconFileKind
{
    Rejected,  ///< 既不是能解码的图片，也不是能提取 shell 图标的类型
    Image,     ///< 能解码的图片（png / ico / bmp / jpg / jpeg）
    ShellIcon  ///< 可由 shell 提取图标的文件（exe / lnk / pdf / zip 等）
};

/**
 * @brief 可以作为图标的图片后缀（不含点号）。
 * @return 后缀列表；文件框过滤器、校验提示与 `classifyIconFile()` 共用这一份。
 */
QStringList imageSuffixes();

/**
 * @brief 可由 shell 提取图标的文件后缀（不含点号）。
 * @return 后缀列表；不在列表里的类型（如 .txt）只会拿到通用文件图标，因此拒绝。
 */
QStringList shellIconSuffixes();

/**
 * @brief 判断一个文件能否作为图标使用。
 * @param path 文件绝对路径；空串或不存在时返回 Rejected。
 * @return 文件类别。
 * @note 图片必须真能解码一帧：`QImageReader::canRead()` 只看文件头，截断 / 损坏的 png
 *       会漏过；超大图（>8192）直接拒绝，避免在 GUI 线程整图解码。
 */
IconFileKind classifyIconFile(const QString& path);

/**
 * @brief 弹出「选择图标文件」对话框，选中并校验后返回绝对路径。
 * @param parent 父窗口；为空时对话框不依附任何窗口。
 * @param title 对话框标题（各调用方文案不同，因此由调用方传入）。
 * @return 可用的图标文件绝对路径；用户取消或文件被判定为不可用时返回空串。
 * @note 被拒绝时会弹一次说明框（不传父窗口：面板样式表会沿 parentWidget 链继承，
 *       消息框因此会变成「浅色文字 + 系统默认底色」）。
 */
QString pickIconFile(QWidget* parent, const QString& title);
}  // namespace my_dock::ui
