#include "backend.hpp"
#if defined(MOCIDA_HAS_VULKAN_XLIB)
#define VK_USE_PLATFORM_XLIB_KHR
#endif
#if defined(MOCIDA_HAS_VULKAN_WAYLAND)
#define VK_USE_PLATFORM_WAYLAND_KHR
#endif
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace mocida3d {
namespace {
constexpr uint32_t vertexShader[] =
#include "mesh_vert.inc"
;
constexpr uint32_t fragmentShader[] =
#include "mesh_frag.inc"
;
constexpr VkFormat colorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
constexpr auto cpuMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr auto colorRaster = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr auto colorOutput = colorRaster | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto depthRaster = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
constexpr VkShaderStageFlags drawStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
// Vulkan 1.1 guarantees at least 128 bytes for push constants.
static_assert(sizeof(DrawUniforms) <= 128);

void check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string("Vulkan ") + operation + " failed (" +
                                 std::to_string(result) + ")");
}

template<typename T> T init(VkStructureType type) {
    T value{};
    value.sType = type;
    return value;
}

class Vulkan final : public Backend {
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceLimits limits{};
    VkPhysicalDeviceMemoryProperties memory{};
    uint32_t family{};
    VkDevice dev{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
    VkSurfaceKHR surface{};
    VkSwapchainKHR swapchain{};
    VkExtent2D presentExtent{};
    VkSemaphore acquired{};
    std::vector<VkImage> presentImages;
    std::vector<VkSemaphore> readyToPresent;
    bool recreateSwapchain = false;
#endif
    VkDescriptorPool descriptorPool{};
    VkDescriptorSetLayout setLayout{};
    VkDescriptorSet descriptors{};
    VkPipelineLayout layout{};
    struct Raster {
        VkRenderPass pass{};
        VkPipeline opaque{}, translucent{};
    };
    std::array<Raster,3> rasters{};
    uint32_t sampleCount = 1;
    VkSampleCountFlags sampleMask = VK_SAMPLE_COUNT_1_BIT;
    ReadbackReuse reuse;
    VkSampler sampler{};
    VkFramebuffer framebuffer{};
    VkExtent2D size{};
    uint32_t indexCount{};
    VkDeviceSize indexOffset{};

    // A resource can be partially constructed on any failing create/bind/map.
    struct Buffer {
        VkDevice dev{};
        VkBuffer handle{};
        VkDeviceMemory memory{};
        void* mapped{};
        bool needsInvalidate = false;
        Buffer() = default;
        Buffer(const Buffer&) = delete;
        Buffer& operator=(const Buffer&) = delete;
        void reset() {
            if (mapped) vkUnmapMemory(dev, memory);
            if (handle) vkDestroyBuffer(dev, handle, nullptr);
            if (memory) vkFreeMemory(dev, memory, nullptr);
            mapped = nullptr;
            needsInvalidate = false;
            handle = VK_NULL_HANDLE;
            memory = VK_NULL_HANDLE;
        }
        ~Buffer() { reset(); }
    } geometry, readback;

    struct Image {
        VkImage handle{};
        VkImageView view{};
        VkDeviceMemory memory{};
        void reset(VkDevice dev) {
            if (view) vkDestroyImageView(dev, view, nullptr);
            if (handle) vkDestroyImage(dev, handle, nullptr);
            if (memory) vkFreeMemory(dev, memory, nullptr);
            *this = {};
        }
    } texture, color, depth, multisampled;

    Raster& raster() { return rasters[sampleSlot(sampleCount)]; }
    VkSampleCountFlagBits rasterSamples() const { return static_cast<VkSampleCountFlagBits>(sampleCount); }

    void findSampleCounts() {
        VkImageFormatProperties rgb{}, z{};
        if (vkGetPhysicalDeviceImageFormatProperties(gpu, colorFormat, VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL, colorRaster, 0, &rgb) == VK_SUCCESS &&
            vkGetPhysicalDeviceImageFormatProperties(gpu, depthFormat, VK_IMAGE_TYPE_2D,
                VK_IMAGE_TILING_OPTIMAL, depthRaster, 0, &z) == VK_SUCCESS) {
            sampleMask = rgb.sampleCounts & z.sampleCounts &
                limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts;
        }
    }

    void openDevice([[maybe_unused]] UINative3DWindowKind kind, [[maybe_unused]] const void* native) {
        auto application = init<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        application.pApplicationName = "Mocida native mesh";
        application.apiVersion = VK_API_VERSION_1_1;
        auto setup = init<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        setup.pApplicationInfo = &application;
        const char* platformExt = nullptr;
#if defined(MOCIDA_HAS_VULKAN_XLIB)
        if (kind == UI_NATIVE_3D_WINDOW_XLIB) platformExt = VK_KHR_XLIB_SURFACE_EXTENSION_NAME;
#endif
#if defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (kind == UI_NATIVE_3D_WINDOW_WAYLAND) platformExt = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
#endif
        const char* instanceExt[] = {VK_KHR_SURFACE_EXTENSION_NAME, platformExt};
        if (platformExt) {
            setup.enabledExtensionCount = 2;
            setup.ppEnabledExtensionNames = instanceExt;
        }
        check(vkCreateInstance(&setup, nullptr, &instance), "create instance");
#if defined(MOCIDA_HAS_VULKAN_XLIB)
        if (kind == UI_NATIVE_3D_WINDOW_XLIB) {
            const auto& host = *static_cast<const UINative3DXlibWindow*>(native);
            auto window = init<VkXlibSurfaceCreateInfoKHR>(VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR);
            window.dpy = static_cast<Display*>(host.display);
            window.window = static_cast<Window>(host.window);
            check(vkCreateXlibSurfaceKHR(instance, &window, nullptr, &surface), "create Xlib surface");
        }
#endif
#if defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (kind == UI_NATIVE_3D_WINDOW_WAYLAND) {
            const auto& host = *static_cast<const UINative3DWaylandWindow*>(native);
            auto window = init<VkWaylandSurfaceCreateInfoKHR>(VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR);
            window.display = host.display;
            window.surface = host.surface;
            check(vkCreateWaylandSurfaceKHR(instance, &window, nullptr, &surface), "create Wayland surface");
        }
#endif
        uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "count adapters");
        if (!count) throw std::runtime_error("No Vulkan adapters");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "enumerate adapters");
        devices.resize(count);
        int rank = -1;
        for (VkPhysicalDevice candidate : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(candidate, &props);
            if (props.apiVersion < VK_API_VERSION_1_1) continue;
            VkFormatProperties rgba{}, z{};
            vkGetPhysicalDeviceFormatProperties(candidate, colorFormat, &rgba);
            vkGetPhysicalDeviceFormatProperties(candidate, depthFormat, &z);
            constexpr VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
                VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            if ((rgba.optimalTilingFeatures & needed) != needed ||
                !(z.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) continue;
            uint32_t n = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, nullptr);
            std::vector<VkQueueFamilyProperties> families(n);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, families.data());
            const int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 :
                              props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
            for (uint32_t i = 0; score > rank && i < n; ++i) {
                if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !families[i].queueCount) continue;
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
                if (surface) {
                    VkBool32 supported = VK_FALSE;
                    if (!(rgba.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
                        vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &supported) != VK_SUCCESS ||
                        !supported || !supportsSwapchain(candidate)) continue;
                }
#endif
                adapter = props.deviceName;
                gpu = candidate;
                limits = props.limits;
                family = i;
                rank = score;
            }
        }
        if (!gpu) throw std::runtime_error("No suitable Vulkan 1.1 graphics adapter");
        findSampleCounts();
        vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
        const float priority = 1;
        auto q = init<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        auto device = init<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        device.queueCreateInfoCount = 1;
        device.pQueueCreateInfos = &q;
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
        const char* deviceExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        if (surface) {
            device.enabledExtensionCount = 1;
            device.ppEnabledExtensionNames = &deviceExt;
        }
#endif
        check(vkCreateDevice(gpu, &device, nullptr, &dev), "create device");
        vkGetDeviceQueue(dev, family, 0, &queue);
        auto commands = init<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        commands.queueFamilyIndex = family;
        check(vkCreateCommandPool(dev, &commands, nullptr, &pool), "create command pool");
        auto alloc = init<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        alloc.commandBufferCount = 1;
        alloc.commandPool = pool;
        check(vkAllocateCommandBuffers(dev, &alloc, &cmd), "allocate commands");
        auto sync = init<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        check(vkCreateFence(dev, &sync, nullptr, &fence), "create fence");
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (surface) {
            const auto semaphore = init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            check(vkCreateSemaphore(dev, &semaphore, nullptr, &acquired), "window acquire semaphore");
        }
#endif
    }

    void createPass(VkRenderPass& pass) {
        const bool resolve = sampleCount > 1;
        VkAttachmentDescription attachments[3]{};
        for (int i = 0; i < 2; ++i) {
            auto& a = attachments[i];
            a.format = i ? depthFormat : colorFormat;
            a.samples = rasterSamples();
            a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.storeOp = (i || resolve) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
            a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            a.finalLayout = i ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
                (resolve ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        }
        if (resolve) {
            auto& out = attachments[2];
            out = attachments[0];
            out.samples = VK_SAMPLE_COUNT_1_BIT;
            out.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            out.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            out.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        }
        const VkAttachmentReference rgb{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference z{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        const VkAttachmentReference resolved{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &rgb;
        subpass.pResolveAttachments = resolve ? &resolved : nullptr;
        subpass.pDepthStencilAttachment = &z;
        // Submission is synchronous: no previous frame owns either image.
        VkSubpassDependency toCopy{};
        toCopy.srcSubpass = 0;
        toCopy.dstSubpass = VK_SUBPASS_EXTERNAL;
        toCopy.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        toCopy.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toCopy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        auto info = init<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        info.attachmentCount = resolve ? 3 : 2;
        info.pAttachments = attachments;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        info.dependencyCount = 1;
        info.pDependencies = &toCopy;
        check(vkCreateRenderPass(dev, &info, nullptr, &pass), "create render pass");
    }

    void createDescriptors() {
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}
        };
        auto set = init<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        set.bindingCount = 2;
        set.pBindings = bindings;
        check(vkCreateDescriptorSetLayout(dev, &set, nullptr, &setLayout), "descriptor layout");
        const VkDescriptorPoolSize sizes[] = {{bindings[0].descriptorType, 1}, {bindings[1].descriptorType, 1}};
        auto cfg = init<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        cfg.maxSets = 1;
        cfg.poolSizeCount = 2;
        cfg.pPoolSizes = sizes;
        check(vkCreateDescriptorPool(dev, &cfg, nullptr, &descriptorPool), "descriptor pool");
        auto alloc = init<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        alloc.descriptorPool = descriptorPool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &setLayout;
        check(vkAllocateDescriptorSets(dev, &alloc, &descriptors), "descriptor set");
        auto sample = init<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        sample.magFilter = sample.minFilter = VK_FILTER_LINEAR;
        sample.addressModeU = sample.addressModeV = sample.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        check(vkCreateSampler(dev, &sample, nullptr, &sampler), "sampler");
        const VkPushConstantRange constants{drawStages, 0, sizeof(DrawUniforms)};
        auto desc = init<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        desc.pushConstantRangeCount = 1;
        desc.pPushConstantRanges = &constants;
        desc.setLayoutCount = 1;
        desc.pSetLayouts = &setLayout;
        check(vkCreatePipelineLayout(dev, &desc, nullptr, &layout), "pipeline layout");
    }

    void createPipeline(Raster& objects, bool translucent) {
        struct Modules {
            VkDevice device;
            VkShaderModule handles[2]{};
            ~Modules() {
                for (auto m : handles) if (m) vkDestroyShaderModule(device, m, nullptr);
            }
        } modules{dev};
        VkPipelineShaderStageCreateInfo shaders[2]{};
        for (int i = 0; i < 2; ++i) {
            auto module = init<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
            module.pCode = i ? fragmentShader : vertexShader;
            module.codeSize = i ? sizeof(fragmentShader) : sizeof(vertexShader);
            check(vkCreateShaderModule(dev, &module, nullptr, &modules.handles[i]), "shader module");
            shaders[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            shaders[i].module = modules.handles[i];
            shaders[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            shaders[i].pName = i ? "fragMain" : "vertMain";
        }
        const VkVertexInputBindingDescription binding{0, sizeof(UINative3DVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[] = {
            {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
            {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12},
            {2, 0, VK_FORMAT_R32G32_SFLOAT, 24}
        };
        auto vertices = init<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        vertices.vertexBindingDescriptionCount = 1;
        vertices.pVertexBindingDescriptions = &binding;
        vertices.vertexAttributeDescriptionCount = 3;
        vertices.pVertexAttributeDescriptions = attributes;
        auto input = init<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        input.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        auto port = init<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        port.viewportCount = port.scissorCount = 1;
        auto raster = init<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.lineWidth = 1.f;
        auto ms = init<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        ms.rasterizationSamples = rasterSamples();
        auto depthTest = init<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
        depthTest.depthTestEnable = VK_TRUE;
        depthTest.depthWriteEnable = translucent ? VK_FALSE : VK_TRUE;
        depthTest.depthCompareOp = VK_COMPARE_OP_LESS;
        VkPipelineColorBlendAttachmentState rgba{};
        rgba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (translucent) {
            rgba.blendEnable = VK_TRUE;
            rgba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            rgba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            rgba.colorBlendOp = VK_BLEND_OP_ADD;
            rgba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            rgba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            rgba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        auto blend = init<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blend.attachmentCount = 1;
        blend.pAttachments = &rgba;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        auto dynamic = init<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;
        auto cfg = init<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        cfg.stageCount = 2;
        cfg.pStages = shaders;
        cfg.pVertexInputState = &vertices;
        cfg.pInputAssemblyState = &input;
        cfg.pViewportState = &port;
        cfg.pRasterizationState = &raster;
        cfg.pMultisampleState = &ms;
        cfg.pDepthStencilState = &depthTest;
        cfg.pColorBlendState = &blend;
        cfg.pDynamicState = &dynamic;
        cfg.layout = layout;
        cfg.renderPass = objects.pass;
        auto& pipeline = translucent ? objects.translucent : objects.opaque;
        check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &cfg, nullptr, &pipeline),
              translucent ? "translucent graphics pipeline" : "opaque graphics pipeline");
    }

    void prepareRaster(const Frame* frame = nullptr) {
        auto& objects = raster();
        if (!objects.pass) createPass(objects.pass);
        if (!objects.opaque) createPipeline(objects, false);
        if (frame && !objects.translucent) {
            for (uint32_t i = 0; i < frame->drawCount; ++i) {
                if (frame->draws[i].alphaMode == UI_NATIVE_3D_ALPHA_BLEND) {
                    createPipeline(objects, true);
                    break;
                }
            }
        }
    }

    VkMemoryPropertyFlags allocate(const VkMemoryRequirements& needs, VkMemoryPropertyFlags flags,
                                   VkDeviceMemory& dst, VkMemoryPropertyFlags preferred = 0) {
        uint32_t index = VK_MAX_MEMORY_TYPES;
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            const auto available = memory.memoryTypes[i].propertyFlags;
            if (!(needs.memoryTypeBits & (1u << i)) || (available & flags) != flags) continue;
            if ((available & preferred) == preferred) {
                index = i;
                break;
            }
            if (index == VK_MAX_MEMORY_TYPES) index = i;
        }
        if (index == VK_MAX_MEMORY_TYPES)
            throw std::runtime_error("Vulkan adapter has no suitable memory heap");
        auto alloc = init<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        alloc.allocationSize = needs.size;
        alloc.memoryTypeIndex = index;
        check(vkAllocateMemory(dev, &alloc, nullptr, &dst), "device allocation");
        return memory.memoryTypes[index].propertyFlags;
    }

    void makeBuffer(Buffer& b, VkDeviceSize bytes, VkBufferUsageFlags usage, bool cpu) {
        b.reset();
        b.dev = dev;
        auto info = init<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        info.size = bytes;
        info.usage = usage;
        check(vkCreateBuffer(dev, &info, nullptr, &b.handle), "create buffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(dev, b.handle, &req);
        const bool download = cpu && usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        // Upload heaps are often write-combined: reads can be very slow.
        // Prefer a CPU-cached readback heap; host-coherency isn't required if
        // we explicitly invalidate the mapped range after the fence.
        const auto flags = download ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT :
            (cpu ? cpuMemory : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        const auto actual = allocate(req, flags, b.memory,
                                     download ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
        b.needsInvalidate = download && !(actual & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        check(vkBindBufferMemory(dev, b.handle, b.memory, 0), "bind buffer memory");
        if (cpu) check(vkMapMemory(dev, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "map host buffer");
    }

    void makeImage(Image& image, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage,
                   VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
        // A valid CPU-side extent can exceed a smaller device's format/usage limits.
        VkImageFormatProperties support{};
        check(vkGetPhysicalDeviceImageFormatProperties(gpu, format, VK_IMAGE_TYPE_2D,
              VK_IMAGE_TILING_OPTIMAL, usage, 0, &support), "query image limits");
        if (extent.width > support.maxExtent.width || extent.height > support.maxExtent.height ||
            !(support.sampleCounts & samples))
            throw std::runtime_error("Vulkan image exceeds device format limits");
        image.reset(dev);
        auto info = init<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
        info.imageType = VK_IMAGE_TYPE_2D;
        info.extent = {extent.width, extent.height, 1};
        info.format = format;
        info.mipLevels = info.arrayLayers = 1;
        info.samples = samples;
        info.usage = usage;
        check(vkCreateImage(dev, &info, nullptr, &image.handle), "create image");
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(dev, image.handle, &req);
        allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, image.memory);
        check(vkBindImageMemory(dev, image.handle, image.memory, 0), "bind image memory");
        auto view = init<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = image.handle;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format;
        view.subresourceRange.aspectMask = format == depthFormat ? VK_IMAGE_ASPECT_DEPTH_BIT :
                                                                  VK_IMAGE_ASPECT_COLOR_BIT;
        view.subresourceRange.levelCount = view.subresourceRange.layerCount = 1;
        check(vkCreateImageView(dev, &view, nullptr, &image.view), "image view");
    }

    void resize(VkExtent2D target, bool hostReadback) {
        if (target.width > limits.maxFramebufferWidth || target.height > limits.maxFramebufferHeight ||
            target.width > limits.maxViewportDimensions[0] || target.height > limits.maxViewportDimensions[1])
            throw std::runtime_error("Vulkan target exceeds framebuffer or viewport limits");
        reuse.invalidate();
        if (framebuffer) vkDestroyFramebuffer(dev, framebuffer, nullptr);
        framebuffer = VK_NULL_HANDLE;
        size = target;
        makeImage(color, size, colorFormat, colorOutput);
        makeImage(depth, size, depthFormat, depthRaster, rasterSamples());
        if (sampleCount > 1) makeImage(multisampled, size, colorFormat, colorRaster, rasterSamples());
        else multisampled.reset(dev);
        const VkImageView attachments[] = {sampleCount > 1 ? multisampled.view : color.view, depth.view, color.view};
        auto desc = init<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        desc.renderPass = raster().pass;
        desc.attachmentCount = sampleCount > 1 ? 3 : 2;
        desc.pAttachments = attachments;
        desc.width = size.width;
        desc.height = size.height;
        desc.layers = 1;
        check(vkCreateFramebuffer(dev, &desc, nullptr, &framebuffer), "framebuffer");
        if (hostReadback)
            makeBuffer(readback, VkDeviceSize(size.width) * size.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
        else
            readback.reset();
    }

    void begin() {
        check(vkResetCommandPool(dev, pool, 0), "reset command pool");
        auto info = init<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd, &info), "begin commands");
    }

    void submit(VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE) {
        check(vkEndCommandBuffer(cmd), "end commands");
        auto work = init<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        work.commandBufferCount = 1;
        work.pCommandBuffers = &cmd;
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        if (wait) {
            work.waitSemaphoreCount = 1;
            work.pWaitSemaphores = &wait;
            work.pWaitDstStageMask = &stage;
            work.signalSemaphoreCount = 1;
            work.pSignalSemaphores = &signal;
        }
        check(vkResetFences(dev, 1, &fence), "reset fence");
        check(vkQueueSubmit(queue, 1, &work, fence), "submit");
        check(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX), "wait for GPU");
    }


#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
    static bool supportsSwapchain(VkPhysicalDevice device) {
        uint32_t count = 0;
        if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS)
            return false;
        std::vector<VkExtensionProperties> extensions(count);
        if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) != VK_SUCCESS)
            return false;
        for (const auto& ext : extensions)
            if (std::strcmp(ext.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) return true;
        return false;
    }

    void dropSwapchain() {
        for (VkSemaphore signal : readyToPresent)
            if (signal) vkDestroySemaphore(dev, signal, nullptr);
        readyToPresent.clear();
        presentImages.clear();
        if (swapchain) vkDestroySwapchainKHR(dev, swapchain, nullptr);
        swapchain = VK_NULL_HANDLE;
    }

    bool ensureSwapchain(VkExtent2D requested) {
        if (swapchain && !recreateSwapchain && requested.width == presentExtent.width &&
            requested.height == presentExtent.height) return true;
        VkSurfaceCapabilitiesKHR caps{};
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps), "window surface capabilities");
        const VkExtent2D extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : VkExtent2D{
            std::clamp(requested.width, caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(requested.height, caps.minImageExtent.height, caps.maxImageExtent.height)
        };
        if (!extent.width || !extent.height || requested.width != extent.width || requested.height != extent.height)
            return false; // Await the host's updated drawable size.
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
            throw std::runtime_error("Window surface does not support GPU transfer presentation");
        uint32_t count = 0;
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr), "count window surface formats");
        std::vector<VkSurfaceFormatKHR> formats(count);
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()), "window surface formats");
        VkSurfaceFormatKHR selected{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
        // Keep the same UNORM byte convention as offscreen Scene3D.
        for (const auto& format : formats) {
            const VkFormat candidate = format.format == VK_FORMAT_UNDEFINED ? colorFormat : format.format;
            if (format.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
                (candidate != VK_FORMAT_B8G8R8A8_UNORM && candidate != colorFormat)) continue;
            VkFormatProperties features{};
            vkGetPhysicalDeviceFormatProperties(gpu, candidate, &features);
            if (!(features.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) continue;
            selected = {candidate, format.colorSpace};
            if (candidate == colorFormat) break;
        }
        if (selected.format == VK_FORMAT_UNDEFINED)
            throw std::runtime_error("No UNORM Vulkan presentation format with blit support");
        auto config = init<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
        config.surface = surface;
        config.minImageCount = caps.minImageCount + 1;
        if (caps.maxImageCount) config.minImageCount = std::min(config.minImageCount, caps.maxImageCount);
        config.imageFormat = selected.format;
        config.imageColorSpace = selected.colorSpace;
        config.imageExtent = extent;
        config.imageArrayLayers = 1;
        config.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        config.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        config.preTransform = caps.currentTransform;
        for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                           VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & alpha) { config.compositeAlpha = alpha; break; }
        }
        config.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        config.clipped = VK_TRUE;
        if (swapchain) {
            // Only resize/retire requires an idle drain, never a normal frame.
            check(vkDeviceWaitIdle(dev), "retire window swapchain");
            dropSwapchain();
        }
        try {
            check(vkCreateSwapchainKHR(dev, &config, nullptr, &swapchain), "create window swapchain");
            check(vkGetSwapchainImagesKHR(dev, swapchain, &count, nullptr), "count window swapchain images");
            presentImages.resize(count);
            check(vkGetSwapchainImagesKHR(dev, swapchain, &count, presentImages.data()), "window swapchain images");
            readyToPresent.resize(count);
            const auto semaphore = init<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
            for (auto& signal : readyToPresent)
                check(vkCreateSemaphore(dev, &semaphore, nullptr, &signal), "window image semaphore");
        } catch (...) {
            dropSwapchain();
            throw;
        }
        presentExtent = extent;
        recreateSwapchain = false;
        return true;
    }

    void recordPresentCopy(VkImage target) {
        auto change = init<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        change.srcQueueFamilyIndex = change.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        change.image = target;
        change.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        change.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        change.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        change.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &change);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = blit.dstOffsets[1] = {int32_t(size.width), int32_t(size.height), 1};
        vkCmdBlitImage(cmd, color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        change.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        change.dstAccessMask = 0;
        change.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        change.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &change);
    }
#endif

    void recordFrame(const Frame& frame) {
        VkClearValue clears[2]{};
        std::memcpy(clears[0].color.float32, frame.clear, sizeof frame.clear);
        clears[1].depthStencil.depth = 1.f;
        auto render = init<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        render.renderPass = raster().pass;
        render.framebuffer = framebuffer;
        render.renderArea.extent = size;
        render.clearValueCount = 2;
        render.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport port{0, 0, float(size.width), float(size.height), 0, 1};
        vkCmdSetViewport(cmd, 0, 1, &port);
        vkCmdSetScissor(cmd, 0, 1, &render.renderArea);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &descriptors, 0, nullptr);
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &geometry.handle, &offset);
        vkCmdBindIndexBuffer(cmd, geometry.handle, indexOffset, VK_INDEX_TYPE_UINT32);
        VkPipeline bound{};
        const auto recordDraw = [&](const UINative3DDraw* draw) {
            const auto& objects = raster();
            const auto pipeline = draw && draw->alphaMode == UI_NATIVE_3D_ALPHA_BLEND ?
                objects.translucent : objects.opaque;
            if (bound != pipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                bound = pipeline;
            }
            const auto constants = makeDrawUniforms(frame, draw);
            vkCmdPushConstants(cmd, layout, drawStages, 0, sizeof constants, &constants);
            vkCmdDrawIndexed(cmd, draw ? draw->indexCount : indexCount, 1,
                             draw ? draw->firstIndex : 0, 0, 0);
        };
        if (frame.drawCount) {
            for (uint32_t i = 0; i < frame.drawCount; ++i) recordDraw(&frame.draws[i]);
        } else {
            recordDraw(nullptr);
        }
        vkCmdEndRenderPass(cmd);
    }

public:
    void initialize(UINative3DWindowKind kind = static_cast<UINative3DWindowKind>(0),
                    const void* native = nullptr) {
        openDevice(kind, native);
        createDescriptors();
        prepareRaster();
    }

    ~Vulkan() override {
        if (dev) {
            vkDeviceWaitIdle(dev);
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
            dropSwapchain();
            if (acquired) vkDestroySemaphore(dev, acquired, nullptr);
#endif
            if (pool) vkDestroyCommandPool(dev, pool, nullptr);
            if (framebuffer) vkDestroyFramebuffer(dev, framebuffer, nullptr);
            if (descriptorPool) vkDestroyDescriptorPool(dev, descriptorPool, nullptr);
            geometry.reset();
            readback.reset();
            color.reset(dev);
            multisampled.reset(dev);
            depth.reset(dev);
            texture.reset(dev);
            if (sampler) vkDestroySampler(dev, sampler, nullptr);
            for (const auto& objects : rasters) {
                if (objects.translucent) vkDestroyPipeline(dev, objects.translucent, nullptr);
                if (objects.opaque) vkDestroyPipeline(dev, objects.opaque, nullptr);
                if (objects.pass) vkDestroyRenderPass(dev, objects.pass, nullptr);
            }
            if (layout) vkDestroyPipelineLayout(dev, layout, nullptr);
            if (setLayout) vkDestroyDescriptorSetLayout(dev, setLayout, nullptr);
            if (fence) vkDestroyFence(dev, fence, nullptr);
            vkDestroyDevice(dev, nullptr);
        }
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
        if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
#endif
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    bool supportsMaterials() const override { return true; }
    bool supportsPbr() const override { return true; }
    bool supportsSampleCount(uint32_t count) const override { return (sampleMask & count) != 0; }
    void setSampleCount(uint32_t count) override {
        if (sampleCount == count) return;
        sampleCount = count;
        size = {};
        reuse.invalidate();
    }

    void upload(const UINative3DMesh& mesh) override {
        reuse.uploaded();
        indexOffset = size_t(mesh.vertexCount) * sizeof(UINative3DVertex);
        indexCount = mesh.indexCount;
        const size_t ib = size_t(mesh.indexCount) * sizeof(uint32_t);
        const size_t bytes = size_t(indexOffset) + ib;
        const size_t texBytes = size_t(mesh.texWidth) * mesh.texHeight * 4;
        Buffer staging;
        makeBuffer(staging, bytes + texBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
        auto* data = static_cast<uint8_t*>(staging.mapped);
        std::memcpy(data, mesh.vertices, size_t(indexOffset));
        std::memcpy(data + indexOffset, mesh.indices, ib);
        std::memcpy(data + bytes, mesh.rgba, texBytes);
        makeBuffer(geometry, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, false);
        makeImage(texture, {mesh.texWidth, mesh.texHeight}, colorFormat,
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        begin();
        VkBufferCopy geometryCopy{0, 0, bytes};
        vkCmdCopyBuffer(cmd, staging.handle, geometry.handle, 1, &geometryCopy);
        auto transition = init<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
        transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        transition.image = texture.handle;
        transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &transition);
        VkBufferImageCopy copy{};
        copy.bufferOffset = bytes;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {mesh.texWidth, mesh.texHeight, 1};
        vkCmdCopyBufferToImage(cmd, staging.handle, texture.handle, transition.newLayout, 1, &copy);
        transition.oldLayout = transition.newLayout;
        transition.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        transition.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        auto ready = init<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ready.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &ready, 0, nullptr, 1, &transition);
        submit();
        VkDescriptorImageInfo imageInfo{sampler, texture.view, transition.newLayout};
        VkWriteDescriptorSet writes[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = descriptors;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            writes[i].pImageInfo = &imageInfo;
        }
        vkUpdateDescriptorSets(dev, 2, writes, 0, nullptr);
    }

#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
    bool present(const Frame& frame) override {
        if (!surface) throw std::runtime_error("Vulkan scene is not bound to a native window");
        if (!ensureSwapchain({frame.width, frame.height})) return false;
        prepareRaster(&frame);
        if (!framebuffer || presentExtent.width != size.width || presentExtent.height != size.height)
            resize(presentExtent, false);
        reuse.invalidate();
        uint32_t image = 0;
        // A compositor that is not making progress must not block the UI indefinitely.
        const VkResult receipt = vkAcquireNextImageKHR(dev, swapchain, 0, acquired, VK_NULL_HANDLE, &image);
        if (receipt == VK_ERROR_OUT_OF_DATE_KHR) { recreateSwapchain = true; return false; }
        if (receipt == VK_TIMEOUT || receipt == VK_NOT_READY) return false;
        if (receipt != VK_SUBOPTIMAL_KHR) check(receipt, "acquire window image");
        begin();
        recordFrame(frame);
        recordPresentCopy(presentImages.at(image));
        // One render-finished semaphore per image, not per frame. Acquire of
        // this image orders reuse after the previous compositor wait.
        submit(acquired, readyToPresent.at(image));
        auto info = init<VkPresentInfoKHR>(VK_STRUCTURE_TYPE_PRESENT_INFO_KHR);
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &readyToPresent[image];
        info.swapchainCount = 1;
        info.pSwapchains = &swapchain;
        info.pImageIndices = &image;
        const VkResult queued = vkQueuePresentKHR(queue, &info);
        recreateSwapchain = queued == VK_ERROR_OUT_OF_DATE_KHR || queued == VK_SUBOPTIMAL_KHR ||
                            receipt == VK_SUBOPTIMAL_KHR;
        if (queued == VK_ERROR_OUT_OF_DATE_KHR) return false;
        if (queued != VK_SUBOPTIMAL_KHR) check(queued, "present window image");
        return true;
    }
#endif

    void draw(const Frame& frame, uint8_t* out) override {
        if (reuse.matches(frame, sampleCount)) {
            std::memcpy(out, readback.mapped, size_t(size.width) * size.height * 4);
            return;
        }
        prepareRaster(&frame);
        if (!framebuffer || frame.width != size.width || frame.height != size.height || !readback.mapped)
            resize({frame.width, frame.height}, true);
        begin();
        recordFrame(frame);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {size.width, size.height, 1};
        vkCmdCopyImageToBuffer(cmd, color.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.handle, 1, &copy);
        auto ready = init<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        ready.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                             0, 1, &ready, 0, nullptr, 0, nullptr);
        submit();
        if (readback.needsInvalidate) {
            auto range = init<VkMappedMemoryRange>(VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE);
            range.memory = readback.memory;
            range.size = VK_WHOLE_SIZE;
            check(vkInvalidateMappedMemoryRanges(dev, 1, &range), "invalidate readback");
        }
        reuse.remember(frame, sampleCount);
        std::memcpy(out, readback.mapped, size_t(size.width) * size.height * 4);
    }
};
} // namespace

std::unique_ptr<Backend> createVulkan() {
    auto backend = std::make_unique<Vulkan>();
    backend->initialize();
    return backend;
}
#if defined(MOCIDA_HAS_VULKAN_XLIB) || defined(MOCIDA_HAS_VULKAN_WAYLAND)
std::unique_ptr<Backend> createVulkanForWindow(UINative3DWindowKind kind, void* native) {
    if (!native) throw std::runtime_error("Missing Vulkan presentation target");
    switch (kind) {
#if defined(MOCIDA_HAS_VULKAN_XLIB)
    case UI_NATIVE_3D_WINDOW_XLIB: {
        const auto& host = *static_cast<const UINative3DXlibWindow*>(native);
        if (!host.display || !host.window) throw std::runtime_error("Invalid Xlib display/window");
        break;
    }
#endif
#if defined(MOCIDA_HAS_VULKAN_WAYLAND)
    case UI_NATIVE_3D_WINDOW_WAYLAND: {
        const auto& host = *static_cast<const UINative3DWaylandWindow*>(native);
        if (!host.display || !host.surface) throw std::runtime_error("Invalid Wayland display/surface");
        break;
    }
#endif
    default: throw std::runtime_error("Requested Vulkan window system not compiled in");
    }
    auto backend = std::make_unique<Vulkan>();
    backend->initialize(kind, native);
    return backend;
}
#endif
} // namespace mocida3d
