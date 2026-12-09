/**
 * @file   VkContext.cpp
 * @brief  VkContext 实现：volk 加载、实例与设备创建、适配器选择、VMA 分配器与同步提交。
 *
 * @note volk 的实例级函数指针是进程全局量；创建与销毁过程用一把进程级递归锁串行化，
 *       创建失败时析构在同一把锁内发生，因此用递归锁。
 */
#include <QList>
#include <QLoggingCategory>
#include <QRecursiveMutex>
#include <cstring>
#include <utility>

// 只在本 TU 定义：外部内存扩展名与导入结构属于 Win32 平台，VMA 的另一 TU 不能看到它
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif

#include "wallpaper/common/render/vulkan/VkContext.hpp"

namespace my_dock::wallpaper::vulkan
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcVkContext, "mydock.wallpaper.scene.vulkan")

/// 同步提交的等待上限（纳秒）：超过即判定设备挂起，按设备丢失处理。
constexpr quint64 kSubmitTimeoutNs = quint64{10} * 1000 * 1000 * 1000;

/// 要求的最低 Vulkan 版本。
constexpr quint32 kRequiredApiVersion = VK_API_VERSION_1_1;

/// 枚举物理设备时允许的重试次数（列表在两次调用之间变长时用）。
constexpr qint32 kMaxDeviceEnumerateAttempts = 4;

/**
 * @brief 进程级锁：保护 volk 的全局实例函数指针。
 * @return 锁对象。
 */
QRecursiveMutex& volkMutex()
{
    static QRecursiveMutex mutex;
    return mutex;
}

/**
 * @brief 物理设备类型的优先级：独显 > 核显 > 虚拟 > CPU > 其他。
 * @param type 设备类型。
 * @return 数值越大越优先。
 */
qint32 deviceTypeRank(VkPhysicalDeviceType type)
{
    switch (type)
    {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return 2;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return 1;
        default:
            return 0;
    }
}

/**
 * @brief 找物理设备上第一个支持图形的队列族。
 * @param device 物理设备。
 * @return 队列族下标；没有返回 -1。
 */
qint32 findGraphicsQueueFamily(VkPhysicalDevice device)
{
    quint32 count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    QList<VkQueueFamilyProperties> families(static_cast<qsizetype>(count));
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
    for (quint32 index = 0; index < count; ++index)
    {
        if ((families.at(index).queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
        {
            return static_cast<qint32>(index);
        }
    }
    return -1;
}

/**
 * @brief 本后端会用到的纹理格式（创建时一次性查询特性）。
 * @return 格式列表。
 */
QList<VkFormat> queriedFormats()
{
    return {VK_FORMAT_R8G8B8A8_UNORM,       VK_FORMAT_R8_UNORM,        VK_FORMAT_R8G8_UNORM,
            VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC3_UNORM_BLOCK};
}

/**
 * @brief 判断物理设备是否提供某个设备扩展。
 * @param device 物理设备。
 * @param name 扩展名。
 * @return 提供返回 true。
 */
bool hasDeviceExtension(VkPhysicalDevice device, const char* name)
{
    quint32 count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS)
    {
        return false;
    }
    QList<VkExtensionProperties> properties(static_cast<qsizetype>(count));
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, properties.data()) !=
        VK_SUCCESS)
    {
        return false;
    }
    for (const VkExtensionProperties& property : std::as_const(properties))
    {
        if (std::strcmp(property.extensionName, name) == 0)
        {
            return true;
        }
    }
    return false;
}
}  // namespace

std::unique_ptr<VkContext> VkContext::create(QString* error)
{
    QMutexLocker locker(&volkMutex());
    // 构造函数是私有的，std::make_unique 无法调用；这里立即交给 unique_ptr 接管
    std::unique_ptr<VkContext> context(new VkContext());
    if (!context->createInstance(error) || !context->pickPhysicalDevice(error) ||
        !context->createDevice(error) || !context->createAllocatorAndPool(error))
    {
        return nullptr;
    }
    context->cacheFormatFeatures();
    qCInfo(lcVkContext).noquote() << "Vulkan 设备就绪：" << context->m_description << "BC 纹理"
                                  << context->m_bcEnabled;
    return context;
}

VkContext::~VkContext()
{
    QMutexLocker locker(&volkMutex());
    if (m_device != VK_NULL_HANDLE)
    {
        // 设备丢失时队列上可能还有未完成的提交，vkDeviceWaitIdle 会一直阻塞，跳过等待
        if (!m_lost)
        {
            m_vk.vkDeviceWaitIdle(m_device);
        }
        if (m_fence != VK_NULL_HANDLE)
        {
            m_vk.vkDestroyFence(m_device, m_fence, nullptr);
        }
        if (m_commandPool != VK_NULL_HANDLE)
        {
            m_vk.vkDestroyCommandPool(m_device, m_commandPool, nullptr);
        }
        if (m_allocator != VK_NULL_HANDLE)
        {
            vmaDestroyAllocator(m_allocator);
        }
        m_vk.vkDestroyDevice(m_device, nullptr);
    }
    if (m_instance != VK_NULL_HANDLE && m_destroyInstance != nullptr)
    {
        m_destroyInstance(m_instance, nullptr);
    }
}

bool VkContext::createInstance(QString* error)
{
    if (!checkResult(volkInitialize(), "volkInitialize（加载 vulkan-1.dll）", error))
    {
        return false;
    }
    const quint32 version = volkGetInstanceVersion();
    if (version < kRequiredApiVersion)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("Vulkan 运行时版本 %1.%2 低于 1.1")
                         .arg(VK_API_VERSION_MAJOR(version))
                         .arg(VK_API_VERSION_MINOR(version));
        }
        return false;
    }
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "my_dock_wallpaper";
    app.pEngineName = "my_dock";
    app.apiVersion = kRequiredApiVersion;

    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    if (!checkResult(vkCreateInstance(&info, nullptr, &m_instance), "vkCreateInstance", error))
    {
        m_instance = VK_NULL_HANDLE;
        return false;
    }
    volkLoadInstanceOnly(m_instance);
    m_destroyInstance = vkDestroyInstance;
    return true;
}

bool VkContext::pickPhysicalDevice(QString* error)
{
    quint32 count = 0;
    if (!checkResult(vkEnumeratePhysicalDevices(m_instance, &count, nullptr),
                     "vkEnumeratePhysicalDevices", error))
    {
        return false;
    }
    // 两次调用之间插入新设备（如热插拔独立显卡）时接口返回 VK_INCOMPLETE：重新查一次数量再
    // 枚举，而不是把这个暂时状态当成硬失败把整个后端关掉。VK_INCOMPLETE 返回的 count 是
    // 「实际写入的个数」，所以不能拿它直接重试，必须先回到数量查询。
    QList<VkPhysicalDevice> devices;
    bool enumerated = false;
    for (qint32 attempt = 0; attempt < kMaxDeviceEnumerateAttempts && !enumerated; ++attempt)
    {
        if (attempt > 0)
        {
            count = 0;
            if (!checkResult(vkEnumeratePhysicalDevices(m_instance, &count, nullptr),
                             "vkEnumeratePhysicalDevices", error))
            {
                return false;
            }
        }
        devices.resize(static_cast<qsizetype>(count));
        const VkResult result = vkEnumeratePhysicalDevices(m_instance, &count, devices.data());
        if (result == VK_SUCCESS)
        {
            devices.resize(static_cast<qsizetype>(count));
            enumerated = true;
            continue;
        }
        if (result != VK_INCOMPLETE)
        {
            checkResult(result, "vkEnumeratePhysicalDevices", error);
            return false;
        }
    }
    if (!enumerated)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("枚举 Vulkan 适配器时设备列表持续变化（重试 %1 次后放弃）")
                         .arg(kMaxDeviceEnumerateAttempts);
        }
        return false;
    }
    qint32 bestRank = -1;
    VkPhysicalDeviceProperties bestProps{};
    for (VkPhysicalDevice device : std::as_const(devices))
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(device, &props);
        const qint32 family = findGraphicsQueueFamily(device);
        if (props.apiVersion < kRequiredApiVersion || family < 0)
        {
            continue;
        }
        const qint32 rank = deviceTypeRank(props.deviceType);
        if (rank > bestRank)
        {
            bestRank = rank;
            bestProps = props;
            m_physical = device;
            m_queueFamily = static_cast<quint32>(family);
        }
    }
    if (m_physical == VK_NULL_HANDLE)
    {
        if (error != nullptr)
        {
            *error =
                QStringLiteral("没有支持 Vulkan 1.1 且带图形队列的适配器（共 %1 个）").arg(count);
        }
        return false;
    }
    m_limits = bestProps.limits;
    m_description = QStringLiteral("vulkan %1.%2 / %3")
                        .arg(VK_API_VERSION_MAJOR(bestProps.apiVersion))
                        .arg(VK_API_VERSION_MINOR(bestProps.apiVersion))
                        .arg(QString::fromUtf8(bestProps.deviceName));
    VkPhysicalDeviceFeatures features{};
    vkGetPhysicalDeviceFeatures(m_physical, &features);
    m_bcEnabled = features.textureCompressionBC == VK_TRUE;
    // 记录 LUID：导入 D3D11 共享纹理时必须和 D3D11 适配器落在同一块 GPU 上
    VkPhysicalDeviceIDProperties idProperties{};
    idProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties2.pNext = &idProperties;
    vkGetPhysicalDeviceProperties2(m_physical, &properties2);
    std::memcpy(&m_luid, idProperties.deviceLUID, sizeof(quint64));
    return true;
}

bool VkContext::createDevice(QString* error)
{
    // Vulkan 接口要求队列优先级为 float
    const float priority = 1.0F;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = m_queueFamily;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;

    VkPhysicalDeviceFeatures enabled{};
    enabled.textureCompressionBC = m_bcEnabled ? VK_TRUE : VK_FALSE;

    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queueInfo;
    info.pEnabledFeatures = &enabled;
    // 导入 D3D11 共享纹理需要 Win32 外部内存；驱动没有该扩展时照常工作，只是不能直出
    QList<const char*> deviceExtensions;
    if (hasDeviceExtension(m_physical, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME))
    {
        deviceExtensions.append(VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);
        m_externalMemory = true;
    }
    info.enabledExtensionCount = static_cast<quint32>(deviceExtensions.size());
    info.ppEnabledExtensionNames = deviceExtensions.constData();
    if (!checkResult(vkCreateDevice(m_physical, &info, nullptr, &m_device), "vkCreateDevice",
                     error))
    {
        m_device = VK_NULL_HANDLE;
        return false;
    }
    volkLoadDeviceTable(&m_vk, m_device);
    m_vk.vkGetDeviceQueue(m_device, m_queueFamily, 0, &m_queue);
    return true;
}

bool VkContext::createAllocatorAndPool(QString* error)
{
    VmaAllocatorCreateInfo info{};
    info.physicalDevice = m_physical;
    info.device = m_device;
    info.instance = m_instance;
    info.vulkanApiVersion = kRequiredApiVersion;
    VmaVulkanFunctions functions{};
    if (!checkResult(vmaImportVulkanFunctionsFromVolk(&info, &functions),
                     "vmaImportVulkanFunctionsFromVolk", error))
    {
        return false;
    }
    info.pVulkanFunctions = &functions;
    if (!checkResult(vmaCreateAllocator(&info, &m_allocator), "vmaCreateAllocator", error))
    {
        m_allocator = VK_NULL_HANDLE;
        return false;
    }

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = m_queueFamily;
    if (!checkResult(m_vk.vkCreateCommandPool(m_device, &poolInfo, nullptr, &m_commandPool),
                     "vkCreateCommandPool", error))
    {
        m_commandPool = VK_NULL_HANDLE;
        return false;
    }

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (!checkResult(m_vk.vkCreateFence(m_device, &fenceInfo, nullptr, &m_fence), "vkCreateFence",
                     error))
    {
        m_fence = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void VkContext::cacheFormatFeatures()
{
    for (const VkFormat format : queriedFormats())
    {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(m_physical, format, &props);
        m_formatFeatures.insert(static_cast<qint32>(format), props.optimalTilingFeatures);
    }
}

VkFormatFeatureFlags VkContext::formatFeatures(VkFormat format) const
{
    return m_formatFeatures.value(static_cast<qint32>(format), 0U);
}

VkCommandBuffer VkContext::beginOneShot(QString* error)
{
    if (m_lost)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("Vulkan 设备已丢失");
        }
        return VK_NULL_HANDLE;
    }
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!checkResult(m_vk.vkAllocateCommandBuffers(m_device, &allocInfo, &cmd),
                     "vkAllocateCommandBuffers", error))
    {
        return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!checkResult(m_vk.vkBeginCommandBuffer(cmd, &beginInfo), "vkBeginCommandBuffer", error))
    {
        m_vk.vkFreeCommandBuffers(m_device, m_commandPool, 1, &cmd);
        return VK_NULL_HANDLE;
    }
    return cmd;
}

bool VkContext::endOneShot(VkCommandBuffer cmd, QString* error)
{
    bool ok = checkResult(m_vk.vkEndCommandBuffer(cmd), "vkEndCommandBuffer", error);
    if (ok)
    {
        ok = submitAndWait(cmd, error);
    }
    if (ok)
    {
        m_vk.vkFreeCommandBuffers(m_device, m_commandPool, 1, &cmd);
    }
    // 提交失败（超时或设备丢失）时命令缓冲可能仍在队列上，释放它是非法用法；
    // 留给命令池在上下文销毁时统一回收。
    return ok;
}

bool VkContext::submitAndWait(VkCommandBuffer cmd, QString* error)
{
    if (m_lost)
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("Vulkan 设备已丢失");
        }
        return false;
    }
    if (!checkResult(m_vk.vkResetFences(m_device, 1, &m_fence), "vkResetFences", error))
    {
        m_lost = true;
        return false;
    }
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    if (!checkResult(m_vk.vkQueueSubmit(m_queue, 1, &submit, m_fence), "vkQueueSubmit", error))
    {
        m_lost = true;
        return false;
    }
    const VkResult waited = m_vk.vkWaitForFences(m_device, 1, &m_fence, VK_TRUE, kSubmitTimeoutNs);
    if (!checkResult(waited, "vkWaitForFences", error))
    {
        // 超时与设备丢失都无法恢复：之后所有提交直接失败，调用方重建设备
        m_lost = true;
        qCWarning(lcVkContext).noquote()
            << "Vulkan 提交失败，设备按丢失处理：" << resultText(waited);
        return false;
    }
    return true;
}
}  // namespace my_dock::wallpaper::vulkan
