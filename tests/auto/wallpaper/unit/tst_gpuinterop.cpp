/**
 * @file   tst_gpuinterop.cpp
 * @brief  阶段 0 验证实验：D3D11 共享纹理能否被 Vulkan 导入并渲染（GPU 直出方案 A 的前提）。
 *
 * @details
 * 实验步骤：
 * 1. 建 D3D11 设备与 `SHARED_NTHANDLE｜SHARED_KEYEDMUTEX` 的 BGRA8 共享纹理，导出 NT 句柄；
 * 2. 用 `VK_KHR_external_memory_win32` 把该纹理导入为 `VkImage`（import-only）；
 * 3. Vulkan 清屏为纯红并等待提交完成；
 * 4. D3D11 用 keyed mutex 取得所有权后拷进 staging 纹理读回，校验中心像素是红色。
 *
 * 同时打印驱动能力（是否支持 `D3D11_TEXTURE_BIT` 导入、`VK_KHR_win32_keyed_mutex`、
 * 适配器 LUID 是否匹配）与各阶段耗时，作为「Vulkan 场景直接渲染进共享纹理环」的选型依据。
 *
 * @note 这是实验用例：没有 Vulkan loader、没有 D3D11 设备或驱动不支持导入时 QSKIP，
 *       不会让开发机上的常规测试失败。
 */
#include <QElapsedTimer>
#include <QTest>
#include <QtGlobal>

// clang-format off
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
// Win32 平台的 Vulkan 外部内存结构（VkImportMemoryWin32HandleInfoKHR 等）只在定义该宏时可见
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <volk.h>
// clang-format on

#include <array>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
/// 实验用帧尺寸（4K 启动台背景的典型尺寸）。
constexpr qint32 kFrameWidth = 2560;
constexpr qint32 kFrameHeight = 1440;

/**
 * @brief 把 VkResult 转成可读文本（失败信息用）。
 * @param result 结果码。
 * @return 名字。
 */
QString vkResultText(VkResult result)
{
    switch (result)
    {
        case VK_SUCCESS:
            return QStringLiteral("VK_SUCCESS");
        case VK_ERROR_OUT_OF_HOST_MEMORY:
            return QStringLiteral("VK_ERROR_OUT_OF_HOST_MEMORY");
        case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return QStringLiteral("VK_ERROR_OUT_OF_DEVICE_MEMORY");
        case VK_ERROR_INITIALIZATION_FAILED:
            return QStringLiteral("VK_ERROR_INITIALIZATION_FAILED");
        case VK_ERROR_EXTENSION_NOT_PRESENT:
            return QStringLiteral("VK_ERROR_EXTENSION_NOT_PRESENT");
        case VK_ERROR_FEATURE_NOT_PRESENT:
            return QStringLiteral("VK_ERROR_FEATURE_NOT_PRESENT");
        default:
            return QStringLiteral("VkResult(%1)").arg(static_cast<qint32>(result));
    }
}

/**
 * @brief 查询实例扩展是否存在。
 * @param name 扩展名。
 * @return 存在返回 true。
 */
bool hasInstanceExtension(const char* name)
{
    quint32 count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS)
    {
        return false;
    }
    std::vector<VkExtensionProperties> properties(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, properties.data()) != VK_SUCCESS)
    {
        return false;
    }
    for (const VkExtensionProperties& property : properties)
    {
        if (std::strcmp(property.extensionName, name) == 0)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 查询设备扩展是否存在。
 * @param physical 物理设备。
 * @param name 扩展名。
 * @return 存在返回 true。
 */
bool hasDeviceExtension(VkPhysicalDevice physical, const char* name)
{
    quint32 count = 0;
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) != VK_SUCCESS)
    {
        return false;
    }
    std::vector<VkExtensionProperties> properties(count);
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, properties.data()) !=
        VK_SUCCESS)
    {
        return false;
    }
    for (const VkExtensionProperties& property : properties)
    {
        if (std::strcmp(property.extensionName, name) == 0)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief 把 LUID 拼成 64 位整数，用于和 Vulkan 的 deviceLUID 比较。
 * @param luid DXGI 的 LUID。
 * @return 拼接结果。
 */
quint64 luidToUint64(const LUID& luid)
{
    return (static_cast<quint64>(static_cast<quint32>(luid.HighPart)) << 32U) |
           static_cast<quint64>(luid.LowPart);
}
}  // namespace

/**
 * @brief 阶段 0 实验用例：D3D11 共享纹理 → Vulkan 导入 → 渲染 → D3D11 读回。
 */
class GpuInteropTest : public QObject
{
    Q_OBJECT

private slots:
    /// @brief 初始化 D3D11 与 Vulkan，检查驱动能力；缺依赖时 QSKIP。
    void initTestCase();
    /// @brief 共享纹理导入 Vulkan 后清屏，D3D11 读回校验颜色。
    void d3d11SharedTexture_importsIntoVulkan();

private:
    ComPtr<ID3D11Device> m_d3dDevice;             ///< D3D11 设备
    ComPtr<ID3D11DeviceContext> m_d3dContext;     ///< D3D11 上下文
    ComPtr<IDXGIAdapter1> m_adapter;              ///< 选中的适配器
    VkInstance m_instance{VK_NULL_HANDLE};        ///< Vulkan 实例
    VkPhysicalDevice m_physical{VK_NULL_HANDLE};  ///< 匹配同一个 GPU 的物理设备
    VkDevice m_device{VK_NULL_HANDLE};            ///< Vulkan 逻辑设备
    quint64 m_adapterLuid{0};                     ///< 适配器 LUID
    quint32 m_queueFamilyIndex{0};                ///< 选中的队列族
    bool m_hasExternalMemoryWin32{false};         ///< 设备是否支持外部内存（Win32）
    bool m_hasKeyedMutex{false};                  ///< 设备是否支持 keyed mutex 扩展
    bool m_canImportD3D11{false};                 ///< D3D11_TEXTURE_BIT 是否可导入
};

void GpuInteropTest::initTestCase()
{
    if (volkInitialize() != VK_SUCCESS)
    {
        QSKIP("没有 Vulkan loader（vulkan-1.dll）");
    }
    if (!hasInstanceExtension(VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME))
    {
        QSKIP("实例不支持 VK_KHR_external_memory_capabilities");
    }
    // 注意：VK_KHR_external_memory_win32 是**设备**扩展，实例层只查 capabilities

    // 先建 D3D11 设备：后面要用它的适配器 LUID 选同一个 GPU 的物理设备
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const HRESULT createResult = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
        ARRAYSIZE(levels), D3D11_SDK_VERSION, &m_d3dDevice, nullptr, &m_d3dContext);
    QVERIFY2(
        SUCCEEDED(createResult),
        qPrintable(
            QStringLiteral("D3D11CreateDevice 失败：%1").arg(static_cast<quint32>(createResult))));
    ComPtr<IDXGIDevice> dxgiDevice;
    QVERIFY2(SUCCEEDED(m_d3dDevice.As(&dxgiDevice)), "ID3D11Device 不能转 IDXGIDevice");
    ComPtr<IDXGIAdapter> adapter;
    QVERIFY2(SUCCEEDED(dxgiDevice->GetAdapter(&adapter)), "取不到 DXGI 适配器");
    QVERIFY2(SUCCEEDED(adapter.As(&m_adapter)), "适配器不能转 IDXGIAdapter1");
    DXGI_ADAPTER_DESC1 adapterDesc{};
    QVERIFY(SUCCEEDED(m_adapter->GetDesc1(&adapterDesc)));
    m_adapterLuid = luidToUint64(adapterDesc.AdapterLuid);
    qInfo().noquote() << "D3D11 适配器：" << QString::fromWCharArray(adapterDesc.Description)
                      << QStringLiteral("LUID=0x%1").arg(m_adapterLuid, 16, 16, QLatin1Char('0'));

    const char* const instanceExtensions[] = {VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME};
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "my_dock-gpuinterop";
    appInfo.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instanceInfo{};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &appInfo;
    instanceInfo.enabledExtensionCount = 1;
    instanceInfo.ppEnabledExtensionNames = instanceExtensions;
    const VkResult instanceResult = vkCreateInstance(&instanceInfo, nullptr, &m_instance);
    QVERIFY2(
        instanceResult == VK_SUCCESS,
        qPrintable(QStringLiteral("vkCreateInstance 失败：%1").arg(vkResultText(instanceResult))));
    volkLoadInstance(m_instance);

    // 选与 D3D11 同一个 GPU 的物理设备（LUID 匹配），否则跨设备导入必然失败
    quint32 deviceCount = 0;
    QVERIFY(vkEnumeratePhysicalDevices(m_instance, &deviceCount, nullptr) == VK_SUCCESS);
    std::vector<VkPhysicalDevice> devices(deviceCount);
    QVERIFY(vkEnumeratePhysicalDevices(m_instance, &deviceCount, devices.data()) == VK_SUCCESS);
    QStringList reported;
    for (VkPhysicalDevice candidate : devices)
    {
        VkPhysicalDeviceIDProperties idProperties{};
        idProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &idProperties;
        vkGetPhysicalDeviceProperties2(candidate, &properties);
        // 两侧 LUID 的结构相同，直接按字节拷成 LUID 比较（避免单独拼字节序出错）
        LUID vulkanLuid{};
        std::memcpy(&vulkanLuid, idProperties.deviceLUID, sizeof(LUID));
        const quint64 candidateLuid = luidToUint64(vulkanLuid);
        reported.append(QStringLiteral("%1 (LUID=0x%2)")
                            .arg(QString::fromUtf8(properties.properties.deviceName))
                            .arg(candidateLuid, 16, 16, QLatin1Char('0')));
        if (candidateLuid == m_adapterLuid && m_physical == VK_NULL_HANDLE)
        {
            m_physical = candidate;
        }
    }
    qInfo().noquote() << "Vulkan 设备：" << reported.join(QStringLiteral("; "));
    if (m_physical == VK_NULL_HANDLE)
    {
        QSKIP("Vulkan 物理设备里没有与 D3D11 适配器 LUID 匹配的项");
    }

    m_hasExternalMemoryWin32 =
        hasDeviceExtension(m_physical, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    m_hasKeyedMutex = hasDeviceExtension(m_physical, VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME);
    qInfo() << "设备扩展：external_memory_win32 =" << m_hasExternalMemoryWin32
            << "win32_keyed_mutex =" << m_hasKeyedMutex;

    // 查询 D3D11 纹理句柄能否作为可导入的图像格式
    VkPhysicalDeviceExternalImageFormatInfo externalFormat{};
    externalFormat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
    externalFormat.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkPhysicalDeviceImageFormatInfo2 formatInfo{};
    formatInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    formatInfo.pNext = &externalFormat;
    formatInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
    formatInfo.type = VK_IMAGE_TYPE_2D;
    formatInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    formatInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkExternalImageFormatProperties externalProperties{};
    externalProperties.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
    VkImageFormatProperties2 imageFormatProperties{};
    imageFormatProperties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    imageFormatProperties.pNext = &externalProperties;
    const VkResult formatResult =
        vkGetPhysicalDeviceImageFormatProperties2(m_physical, &formatInfo, &imageFormatProperties);
    if (formatResult == VK_SUCCESS)
    {
        m_canImportD3D11 = (externalProperties.externalMemoryProperties.compatibleHandleTypes &
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT) != 0U &&
                           (externalProperties.externalMemoryProperties.externalMemoryFeatures &
                            VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0U;
        qInfo() << "D3D11_TEXTURE_BIT 导入：compatibleHandleTypes ="
                << QString::number(
                       externalProperties.externalMemoryProperties.compatibleHandleTypes, 16)
                << "features ="
                << QString::number(
                       externalProperties.externalMemoryProperties.externalMemoryFeatures, 16)
                << "可导入 =" << m_canImportD3D11;
    }
    else
    {
        qInfo() << "查询 D3D11_TEXTURE_BIT 的图像格式失败：" << vkResultText(formatResult);
    }

    std::vector<const char*> deviceExtensions;
    if (m_hasExternalMemoryWin32)
    {
        deviceExtensions.push_back(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
    }
    if (m_hasKeyedMutex)
    {
        deviceExtensions.push_back(VK_KHR_WIN32_KEYED_MUTEX_EXTENSION_NAME);
    }
    if (deviceExtensions.empty())
    {
        QSKIP("设备不支持 VK_KHR_external_memory_win32");
    }
    const float priority = 1.0F;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    // 找有图形能力的队列族
    quint32 familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(m_physical, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(m_physical, &familyCount, families.data());
    for (quint32 index = 0; index < familyCount; ++index)
    {
        if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
        {
            m_queueFamilyIndex = index;
            break;
        }
    }
    queueInfo.queueFamilyIndex = m_queueFamilyIndex;
    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.enabledExtensionCount = static_cast<quint32>(deviceExtensions.size());
    deviceInfo.ppEnabledExtensionNames = deviceExtensions.data();
    const VkResult deviceResult = vkCreateDevice(m_physical, &deviceInfo, nullptr, &m_device);
    QVERIFY2(deviceResult == VK_SUCCESS,
             qPrintable(QStringLiteral("vkCreateDevice 失败：%1").arg(vkResultText(deviceResult))));
    volkLoadDevice(m_device);
}

void GpuInteropTest::d3d11SharedTexture_importsIntoVulkan()
{
    if (!m_canImportD3D11)
    {
        QSKIP("驱动不支持把 D3D11 纹理导入 Vulkan（方案 A 不可行）");
    }

    // 1) D3D11 共享纹理（与 BackdropTextureRing 相同的配置）
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(kFrameWidth);
    desc.Height = static_cast<UINT>(kFrameHeight);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<ID3D11Texture2D> sharedTexture;
    QVERIFY2(SUCCEEDED(m_d3dDevice->CreateTexture2D(&desc, nullptr, &sharedTexture)),
             "D3D11 共享纹理创建失败");
    ComPtr<IDXGIResource1> resource;
    QVERIFY(SUCCEEDED(sharedTexture.As(&resource)));
    HANDLE sharedHandle = nullptr;
    QVERIFY2(SUCCEEDED(resource->CreateSharedHandle(
                 nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr,
                 &sharedHandle)),
             "CreateSharedHandle 失败");
    ComPtr<IDXGIKeyedMutex> d3dMutex;
    QVERIFY(SUCCEEDED(sharedTexture.As(&d3dMutex)));
    // 创建后 keyed mutex 一般由本进程初始持有（key 0）；实测 RTX 4090 上这里返回
    // DXGI_ERROR_INVALID_CALL，说明该纹理初始就是可取的，不影响后续 AcquireSync。
    const HRESULT releaseResult = d3dMutex->ReleaseSync(0);
    qInfo() << "初始 ReleaseSync(0) HRESULT ="
            << QString::number(static_cast<quint32>(releaseResult), 16);

    QElapsedTimer timer;
    timer.start();

    // 2) Vulkan 导入为 VkImage
    VkExternalMemoryImageCreateInfo externalImage{};
    externalImage.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
    externalImage.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    VkImageCreateInfo imageInfo{};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.pNext = &externalImage;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VK_FORMAT_B8G8R8A8_UNORM;
    imageInfo.extent = {static_cast<quint32>(kFrameWidth), static_cast<quint32>(kFrameHeight), 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    const VkResult imageResult = vkCreateImage(m_device, &imageInfo, nullptr, &image);
    QVERIFY2(imageResult == VK_SUCCESS,
             qPrintable(QStringLiteral("vkCreateImage 失败：%1").arg(vkResultText(imageResult))));

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(m_device, image, &requirements);
    VkImportMemoryWin32HandleInfoKHR importInfo{};
    importInfo.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR;
    importInfo.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    importInfo.handle = sharedHandle;
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.pNext = &importInfo;
    dedicated.image = image;
    VkMemoryAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocateInfo.pNext = &dedicated;
    allocateInfo.allocationSize = requirements.size;
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    vkGetPhysicalDeviceMemoryProperties(m_physical, &memoryProperties);
    allocateInfo.memoryTypeIndex = 0;
    for (quint32 index = 0; index < memoryProperties.memoryTypeCount; ++index)
    {
        if ((requirements.memoryTypeBits & (1U << index)) != 0U)
        {
            allocateInfo.memoryTypeIndex = index;
            break;
        }
    }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const VkResult allocResult = vkAllocateMemory(m_device, &allocateInfo, nullptr, &memory);
    QVERIFY2(
        allocResult == VK_SUCCESS,
        qPrintable(QStringLiteral("vkAllocateMemory 导入失败：%1").arg(vkResultText(allocResult))));
    QVERIFY(vkBindImageMemory(m_device, image, memory, 0) == VK_SUCCESS);
    qInfo() << "导入与分配耗时" << timer.elapsed() << "ms，内存大小" << requirements.size;

    // 3) 清屏为纯红
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = m_queueFamilyIndex;
    VkCommandPool pool = VK_NULL_HANDLE;
    QVERIFY(vkCreateCommandPool(m_device, &poolInfo, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo commandInfo{};
    commandInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    commandInfo.commandPool = pool;
    commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    commandInfo.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    QVERIFY(vkAllocateCommandBuffers(m_device, &commandInfo, &command) == VK_SUCCESS);
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    QVERIFY(vkBeginCommandBuffer(command, &beginInfo) == VK_SUCCESS);

    VkImageMemoryBarrier toTransfer{};
    toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    toTransfer.srcAccessMask = 0;
    toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toTransfer.image = image;
    toTransfer.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toTransfer);
    VkClearColorValue red{};
    red.float32[0] = 1.0F;
    red.float32[1] = 0.0F;
    red.float32[2] = 0.0F;
    red.float32[3] = 1.0F;
    vkCmdClearColorImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &red, 1,
                         &toTransfer.subresourceRange);
    VkImageMemoryBarrier toGeneral = toTransfer;
    toGeneral.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    toGeneral.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toGeneral.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &toGeneral);
    QVERIFY(vkEndCommandBuffer(command) == VK_SUCCESS);

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(m_device, m_queueFamilyIndex, 0, &queue);
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &command;
    QVERIFY(vkQueueSubmit(queue, 1, &submitInfo, VK_NULL_HANDLE) == VK_SUCCESS);
    QVERIFY(vkQueueWaitIdle(queue) == VK_SUCCESS);
    qInfo() << "Vulkan 清屏完成，累计耗时" << timer.elapsed() << "ms";

    // 4) D3D11 侧用 keyed mutex 取得所有权后拷进 staging 读回
    const HRESULT acquire = d3dMutex->AcquireSync(0, 2000);
    QVERIFY2(SUCCEEDED(acquire),
             qPrintable(QStringLiteral("AcquireSync 失败：%1").arg(static_cast<quint32>(acquire))));
    D3D11_TEXTURE2D_DESC stagingDesc = desc;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.BindFlags = 0;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    stagingDesc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    QVERIFY(SUCCEEDED(m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &staging)));
    m_d3dContext->CopyResource(staging.Get(), sharedTexture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    QVERIFY(SUCCEEDED(m_d3dContext->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* row = static_cast<const quint8*>(mapped.pData) +
                      static_cast<qsizetype>(mapped.RowPitch) * (kFrameHeight / 2);
    const quint8 blue = row[(kFrameWidth / 2) * 4 + 0];
    const quint8 green = row[(kFrameWidth / 2) * 4 + 1];
    const quint8 redChannel = row[(kFrameWidth / 2) * 4 + 2];
    const quint8 alpha = row[(kFrameWidth / 2) * 4 + 3];
    m_d3dContext->Unmap(staging.Get(), 0);
    d3dMutex->ReleaseSync(0);
    qInfo() << "D3D11 读回中心像素 BGRA =" << blue << green << redChannel << alpha;

    QVERIFY2(redChannel > 240 && green < 16 && blue < 16 && alpha > 240,
             "Vulkan 写入的颜色没有出现在 D3D11 纹理里");

    vkDestroyCommandPool(m_device, pool, nullptr);
    vkDestroyImage(m_device, image, nullptr);
    vkFreeMemory(m_device, memory, nullptr);
    CloseHandle(sharedHandle);
    qInfo() << "实验完成，总耗时" << timer.elapsed() << "ms";
}

QTEST_GUILESS_MAIN(GpuInteropTest)
#include "tst_gpuinterop.moc"
