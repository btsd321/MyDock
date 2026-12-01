/**
 * @file   IconSettingsDialog.hpp
 * @brief  「图标设置」对话框：预览、改目标路径、修正/选择图标。
 *
 * @details
 * 形态：大图标预览 + 只读目标路径（「修改…」）+「修正图标 / 选择图标 / 保存」。
 * 按本项目数据模型收敛的差异点：
 * - 显示名只读：名字来自目标文件，`DockItem` 没有独立的名称覆盖字段；
 * - 保存只改 `target` 与 `iconPath` 两个字段，由调用方写回 `dock.json`；
 * - 取消与右上角关闭都不落盘。
 *
 * @note 对话框自身不做图标缓存：预览调用 `win::IconLoader::pixmap()`，与 dock 主界面
 *       使用同一套「目标 + 自定义图标 + 类型」解析规则，避免出现「预览一个图、dock 另一个图」。
 * @note 窗口没有系统标题栏，拖动区是对话框自身（标题行与空白处）；按钮等控件自己消费
 *       鼠标事件，不会误触发拖动。
 */
#pragma once

#include <QDialog>
#include <QPoint>
#include <QString>
#include <QStringList>

#include "core/DockItem.hpp"
#include "render/Skin.hpp"

class QLabel;
class QLineEdit;
class QMouseEvent;
class QShowEvent;

namespace my_dock::win
{
class IconLoader;
}  // namespace my_dock::win

namespace my_dock::ui
{
/**
 * @brief 候选图标文件的分类结果。
 */
enum class IconFileKind
{
    Image,      ///< 能被 Qt 解码的图片（png / ico / bmp / jpg / svg / webp …）
    ShellIcon,  ///< 非图片，但能由 shell 提取图标（exe / dll / lnk / url / msc / cpl …）
    Rejected,   ///< 既解不出像素、也不是 shell 图标源：接受它只会得到通用文件图标
};

/**
 * @brief 图片类候选图标的后缀（不带点，小写）。
 * @return 后缀列表；文件选择框的过滤器、校验提示与 `classifyIconFile()` 共用这一份。
 * @note 供其它需要「选图标」的对话框复用，避免各自维护一份会漂移的后缀表。
 */
QStringList imageSuffixes();

/**
 * @brief 非图片、但 shell 能提取专属图标的后缀（不带点，小写）。
 * @return 后缀列表；过滤器、白名单与提示文案都从这一份派生。
 */
QStringList shellIconSuffixes();

/**
 * @brief 判定候选图标文件属于哪一类。
 * @param path 候选文件路径。
 * @return 分类结果；文件不存在或为空时返回 Rejected。
 * @note 判定顺序：先要求图片真能解码（QImageReader 读一帧），再按扩展名认 shell 图标源
 *       （IconLoader 对非图片走 QFileIconProvider，哪些类型有专属图标由 shell 决定，
 *       这里的白名单是「已知有独立图标」的类型，不是从 loader 复制的规则）。
 *       抽成自由函数是为了能在用例里覆盖三类分支。
 */
IconFileKind classifyIconFile(const QString& path);

/**
 * @brief 图标设置对话框。
 */
class IconSettingsDialog : public QDialog
{
    Q_OBJECT

public:
    /**
     * @brief 构造对话框。
     * @param item 待编辑的条目副本（对话框内部修改，不直接改模型）。
     * @param loader 图标解析器，用于刷新预览；调用方保证生命周期长于对话框。
     * @param skin 当前皮肤，决定面板配色。
     * @param parent 父窗口。
     */
    IconSettingsDialog(const core::DockItem& item, win::IconLoader& loader,
                       const render::SkinSpec& skin, QWidget* parent);

    /**
     * @brief 编辑后的启动目标。
     * @return 绝对路径或 URI；未修改时等于传入值。
     */
    QString editedTarget() const;

    /**
     * @brief 编辑后的自定义图标路径。
     * @return 空串表示使用系统图标（「修正图标」会清空它）。
     */
    QString editedIconPath() const;

    /**
     * @brief 编辑后的显示名（换目标后会跟随新目标的文件名）。
     * @return 未改目标时等于入参的 name。
     */
    QString editedName() const;

    /**
     * @brief 编辑后的条目类型。
     * @return 换过目标时是 `ItemClass::App`（文件选择框只返回文件，不产生目录目标），
     *         否则等于传入条目的类型。
     */
    core::ItemClass editedItemClass() const;

protected:
    /**
     * @brief 显示后按窗口真实像素比重新解析一次预览图。
     * @param event 显示事件。
     */
    void showEvent(QShowEvent* event) override;

    /**
     * @brief 按下左键时记录拖动偏移。
     * @param event 鼠标事件。
     */
    void mousePressEvent(QMouseEvent* event) override;

    /**
     * @brief 按住左键移动时整体平移窗口。
     * @param event 鼠标事件。
     */
    void mouseMoveEvent(QMouseEvent* event) override;

    /**
     * @brief 松开左键时结束拖动。
     * @param event 鼠标事件。
     * @note 不实现它会让 `m_dragging` 一直为真，之后任何移动都会拖动窗口。
     */
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    /**
     * @brief 重新解析并刷新 128px 预览图。
     */
    void refreshPreview();

    /**
     * @brief 弹文件选择框更换启动目标，成功后刷新预览。
     */
    void chooseTarget();

    /**
     * @brief 弹文件选择框选择自定义图标文件（只接受能解码的图片）。
     */
    void chooseIconFile();

    /**
     * @brief 清空自定义图标，回到系统图标。
     */
    void resetIcon();

    render::SkinSpec m_skin;     ///< 当前皮肤（预览图标的描边色与 dock 一致）
    win::IconLoader& m_loader;   ///< 图标解析器（不拥有）
    core::DockItem m_item;       ///< 编辑中的条目副本
    QLabel* m_preview{nullptr};  ///< 128px 图标预览
    QLabel* m_name{nullptr};     ///< 只读显示名
    QLineEdit* m_path{nullptr};  ///< 只读目标路径
    QPoint m_dragOffset;         ///< 拖动时「光标 - 窗口左上角」的偏移
    bool m_dragging{false};      ///< 是否正在拖动窗口
};
}  // namespace my_dock::ui
