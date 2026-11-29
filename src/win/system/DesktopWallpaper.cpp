/**
 * @file   DesktopWallpaper.cpp
 * @brief  桌面壁纸读取、背景位图生成与窗口模糊的实现。
 *
 * @details
 * 壁纸路径走 `SPI_GETDESKWALLPAPER`；背景位图先在物理像素空间按
 * `KeepAspectRatioByExpanding` 缩放，再多出的部分居中裁切，得到「铺满不留边」的效果。
 * 模糊用降采样（平滑缩放）再放大回目标尺寸来近似高斯模糊：
 * 代价与模糊半径无关，一张 4K 壁纸的预处理好坏都在几十毫秒量级，
 * 且只在打开启动台或窗口尺寸变化时发生一次。
 *
 * @note
 * - `SetWindowCompositionAttribute` 未在 SDK 头文件中导出，这里按 Windows 内部结构声明
 *   并在运行时从 user32.dll 取地址；取不到就返回 false，由调用方静默降级。
 * - 所有函数都在 GUI 线程调用；`QPixmap` 构造必须在 QGuiApplication 之后。
 *
 * @warning 不要在绘制路径里调用 renderWallpaper：解码 + 缩放会明显掉帧。
 */
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QOperatingSystemVersion>
#include <QPixmap>
#include <QtMath>
#include <array>

#include "win/system/DesktopWallpaper.hpp"

// clang-format off
// windows.h 只能按此顺序单独引入，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// clang-format on

namespace my_dock::win
{
namespace
{
/// 壁纸路径缓冲区字符数：取值覆盖长路径（> MAX_PATH），API 返回 0 表示没有壁纸。
constexpr qint32 kWallpaperPathChars = 4096;
/// 模糊的最大降采样倍数：强度 100 时把壁纸缩到 1/16 再放大，接近强高斯模糊。
constexpr qreal kMaxBlurFactor = 16.0;
/// 模糊强度上限，与 LaunchPadSettings::backgroundBlur 的契约一致。
constexpr qint32 kMaxBlurStrength = 100;
/// 亚克力策略的渐变底色（AABBGGRR）：深灰 + alpha 0x99。
/// 亚克力路径必须给非零 alpha：GradientColor 保持全透明时，Win10 1803+ / Win11
/// 会「既不明显模糊、也不叠色」，调用却返回成功，看起来就是完全没效果。
constexpr DWORD kAcrylicGradientColor = 0x99101010;

/**
 * @brief `SetWindowCompositionAttribute` 使用的窗口属性编号。
 * @note 该枚举未在 SDK 中导出，取值来自 Windows 内部实现（AccentPolicy = 19）。
 */
enum class WindowCompositionAttribute : DWORD
{
    AccentPolicy = 19,  ///< 强调 / 模糊策略
};

/**
 * @brief 强调策略状态。
 */
enum class AccentState : DWORD
{
    Disabled = 0,                   ///< 关闭
    EnableGradient = 1,             ///< 渐变
    EnableTransparentGradient = 2,  ///< 透明渐变
    EnableBlurBehind = 3,           ///< 模糊（Win10）
    EnableAcrylicBlurBehind = 4,    ///< 亚克力（Win10 1803+）
};

/**
 * @brief 强调策略参数，字段布局必须与系统实现一致。
 */
struct AccentPolicy
{
    AccentState state{AccentState::Disabled};  ///< 策略状态
    DWORD flags{0};                            ///< 策略标志位
    DWORD gradientColor{0};                    ///< 渐变 / 亚克力底色（ABGR）
    DWORD animationId{0};                      ///< 动画标识，未使用
};

/**
 * @brief `SetWindowCompositionAttribute` 的参数结构。
 */
struct WindowCompositionAttributeData
{
    WindowCompositionAttribute attribute{WindowCompositionAttribute::AccentPolicy};  ///< 属性编号
    void* data{nullptr};                                                             ///< 属性数据
    SIZE_T sizeOfData{0};                                                            ///< 数据字节数
};

/**
 * @brief `SetWindowCompositionAttribute` 的函数原型。
 */
using SetWindowCompositionAttributeFn = BOOL(WINAPI*)(HWND, WindowCompositionAttributeData*);

/**
 * @brief 解析 `SetWindowCompositionAttribute`，失败返回 nullptr。
 * @return 函数指针；系统不提供该 API 时返回 nullptr。
 * @note 结果缓存在函数内静态变量里，只查一次 user32.dll 导出表。
 */
SetWindowCompositionAttributeFn resolveSetWindowCompositionAttribute()
{
    static const SetWindowCompositionAttributeFn cached = []() -> SetWindowCompositionAttributeFn
    {
        const HMODULE module = ::GetModuleHandleW(L"user32.dll");
        if (module == nullptr)
        {
            return nullptr;
        }
        const FARPROC procedure = ::GetProcAddress(module, "SetWindowCompositionAttribute");
        if (procedure == nullptr)
        {
            return nullptr;
        }
        // 两步转换：FARPROC 直接转函数指针会触发 MSVC C4191，/W4 + /WX 下视为错误
        return reinterpret_cast<SetWindowCompositionAttributeFn>(
            reinterpret_cast<void*>(procedure));
    }();
    return cached;
}
/**
 * @brief 按统一配置解码一张图片：EXIF 方向自动转正 + 可选缩放解码。
 * @param path 图片路径。
 * @param scaledSize 期望的解码尺寸；为空表示整图解码。
 * @return 解码结果；失败返回空图。
 * @note 所有解码路径都走这里，`setAutoTransform(true)` 等公共配置只写一份——
 *       之前主路径与兜底路径各写一遍，结果兜底路径漏了自动旋转。
 */
QImage readImageFile(const QString& path, const QSize& scaledSize)
{
    QImageReader reader(path);
    // autoTransform：让解码器按 EXIF 方向把图转正，手机竖拍照片不转就会横躺
    reader.setAutoTransform(true);
    if (!scaledSize.isEmpty())
    {
        reader.setScaledSize(scaledSize);
    }
    return reader.read();
}

/**
 * @brief 判断 EXIF 变换里是否包含 90 / 270 度的四分之一转。
 * @param transformation 解码器报告的变换组合。
 * @return 需要旋转四分之一圈时返回 true。
 * @note Rotate270 在 Qt 的定义里就包含 Rotate90 位（270 = 90 + Flip + Mirror），
 *       因此只查 Rotate90 这一位即可覆盖 90 与 270。
 */
bool hasQuarterTurn(QImageIOHandler::Transformations transformation)
{
    return transformation.testFlag(QImageIOHandler::TransformationRotate90);
}
}  // namespace

QString systemWallpaperPath()
{
    // 系统壁纸路径由 SPI_GETDESKWALLPAPER 写入调用方提供的缓冲区，uiParam 是字符数；
    // 返回值是成功标志（非字符数），失败时缓冲区内容不可信
    std::array<wchar_t, static_cast<std::size_t>(kWallpaperPathChars)> buffer{};
    const UINT succeeded = ::SystemParametersInfoW(
        SPI_GETDESKWALLPAPER, static_cast<UINT>(buffer.size()), buffer.data(), 0);
    if (succeeded == 0)
    {
        return {};
    }

    const QString path = QString::fromWCharArray(buffer.data());
    if (path.isEmpty())
    {
        return {};
    }

    // 系统可能返回已被删除或指向不存在文件的历史路径（isFile() 已隐含存在性），
    // 交给调用方降级到深色背景
    const QFileInfo info(path);
    if (!info.isFile())
    {
        return {};
    }
    return info.absoluteFilePath();
}

QPixmap renderWallpaper(const QString& path, const QSize& logicalSize, qreal devicePixelRatio,
                        qint32 blurStrength)
{
    if (path.isEmpty() || logicalSize.isEmpty() || devicePixelRatio <= 0.0)
    {
        return {};
    }

    // 目标尺寸取物理像素：位图自带 devicePixelRatio，绘制侧按逻辑尺寸贴图即可。
    // qCeil 保证位图不小于逻辑区域，分数像素比（125% / 150%）下右/下不会留一条暗边
    const QSize physical(
        qMax<qint32>(1, qCeil(static_cast<qreal>(logicalSize.width()) * devicePixelRatio)),
        qMax<qint32>(1, qCeil(static_cast<qreal>(logicalSize.height()) * devicePixelRatio)));

    // 有界解码：先按目标区域算出 cover 尺寸再交给 QImageReader 缩放解码。
    // 4K / 8K 壁纸不必按原分辨率进内存，一次解码的峰值从「数倍目标位图」降到约「一倍」。
    QImage decoded;
    {
        // 探测用：只读元数据，不解码。autoTransform 打开后 size() 报的是**旋转后**的
        // 宽高，而 setScaledSize() 作用在原始像素网格上：90 / 270 度的竖拍图按旋转后的
        // 宽高算缩放会把画面非等比压扁，所以这类图直接跳过缩放解码、走整图
        QImageReader probe(path);
        const QSize sourceSize = probe.size();
        QSize scaledSize;
        if (!hasQuarterTurn(probe.transformation()) && sourceSize.isValid() &&
            !sourceSize.isEmpty())
        {
            const qreal scale = qMax(
                static_cast<qreal>(physical.width()) / static_cast<qreal>(sourceSize.width()),
                static_cast<qreal>(physical.height()) / static_cast<qreal>(sourceSize.height()));
            scaledSize =
                QSize(qMax<qint32>(1, qCeil(static_cast<qreal>(sourceSize.width()) * scale)),
                      qMax<qint32>(1, qCeil(static_cast<qreal>(sourceSize.height()) * scale)));
        }
        decoded = readImageFile(path, scaledSize);
    }
    if (decoded.isNull())
    {
        // 少数格式读不到尺寸信息，或该格式不支持缩放解码：退回整图解码一次；
        // 仍然失败就判定壁纸不可用，由调用方降级到深色背景
        decoded = readImageFile(path, QSize());
    }
    if (decoded.isNull())
    {
        return {};
    }

    // 等比缩放铺满：放大到「至少覆盖」后再居中裁掉多余部分，不拉伸变形。
    // decoded 已经是 cover 量级，这一遍的额外内存约等于一张目标位图
    const QImage scaled =
        decoded.scaled(physical, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const qint32 cropX = (scaled.width() - physical.width()) / 2;
    const qint32 cropY = (scaled.height() - physical.height()) / 2;
    QImage covered = scaled.copy(QRect(cropX, cropY, physical.width(), physical.height()));

    const qint32 strength = qBound<qint32>(0, blurStrength, kMaxBlurStrength);
    if (strength > 0)
    {
        // 模糊：先平滑降到 1/factor，再平滑放大回来。降采样时像素被平均，
        // 放大后得到近似高斯的结果；强度只改变降采样倍数，不改变耗时量级
        const qreal factor =
            1.0 + (static_cast<qreal>(strength) / static_cast<qreal>(kMaxBlurStrength)) *
                      (kMaxBlurFactor - 1.0);
        const QSize reduced(
            qMax<qint32>(1, qRound(static_cast<qreal>(physical.width()) / factor)),
            qMax<qint32>(1, qRound(static_cast<qreal>(physical.height()) / factor)));
        covered = covered.scaled(reduced, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                      .scaled(physical, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    QPixmap pixmap = QPixmap::fromImage(covered);
    if (pixmap.isNull())
    {
        return {};
    }
    pixmap.setDevicePixelRatio(devicePixelRatio);
    return pixmap;
}

bool setWindowBlurBehind(quintptr windowHandle, bool enabled)
{
    // 无头平台（minimal / offscreen）没有真实窗口与 DWM 合成，直接视为不支持
    const QString platform = QGuiApplication::platformName();
    if (platform == QLatin1String("minimal") || platform == QLatin1String("offscreen"))
    {
        return false;
    }
    if (windowHandle == 0)
    {
        return false;
    }

    const SetWindowCompositionAttributeFn setAttribute = resolveSetWindowCompositionAttribute();
    if (setAttribute == nullptr)
    {
        return false;
    }

    AccentPolicy policy;
    if (!enabled)
    {
        policy.state = AccentState::Disabled;
    }
    else if (QOperatingSystemVersion::current() >= QOperatingSystemVersion::Windows11)
    {
        // Win11 上 ACCENT_ENABLE_BLURBEHIND 被系统忽略：调用返回成功但没有任何模糊，
        // 亚克力策略仍然生效，所以按系统版本二选一
        policy.state = AccentState::EnableAcrylicBlurBehind;
        policy.gradientColor = kAcrylicGradientColor;
    }
    else
    {
        policy.state = AccentState::EnableBlurBehind;
    }

    WindowCompositionAttributeData data;
    data.attribute = WindowCompositionAttribute::AccentPolicy;
    data.data = &policy;
    data.sizeOfData = sizeof(policy);

    const HWND hwnd = reinterpret_cast<HWND>(static_cast<quintptr>(windowHandle));
    return setAttribute(hwnd, &data) != FALSE;
}
}  // namespace my_dock::win
