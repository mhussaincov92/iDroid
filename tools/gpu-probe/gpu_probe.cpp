// SPDX-License-Identifier: GPL-3.0-or-later
// Isolates Android's system Vulkan driver. This does not load iDroid's guest or metal2vulkan.
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace {
constexpr const char* TAG = "iDroidGpuProbe";
constexpr int kFrames = 40;
constexpr int kRecreateEvery = 8;

struct Report {
    std::string text;
    void line(const std::string& value) {
        text += value + "\n";
        __android_log_print(ANDROID_LOG_INFO, TAG, "%s", value.c_str());
    }
    bool fail(const std::string& stage, VkResult result) {
        std::ostringstream out;
        out << "RESULT FAIL stage=" << stage << " VkResult=" << static_cast<int>(result);
        line(out.str());
        return false;
    }
    bool failText(const std::string& stage, const std::string& detail) {
        line("RESULT FAIL stage=" + stage + " detail=" + detail);
        return false;
    }
};

bool hasExtension(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& item : list) if (std::strcmp(item.extensionName, name) == 0) return true;
    return false;
}
std::string versionString(uint32_t v) {
    std::ostringstream out;
    out << VK_VERSION_MAJOR(v) << "." << VK_VERSION_MINOR(v) << "." << VK_VERSION_PATCH(v);
    return out.str();
}

class Probe {
public:
    Probe(Report& report, ANativeWindow* window, AAssetManager* assets)
        : report_(report), window_(window), assets_(assets) {}
    ~Probe() { cleanup(); }

    bool run(const std::string& deviceInfo) {
        report_.line("iDroid GPU probe: starting");
        report_.line(deviceInfo);
        if (!createInstance() || !createSurface() || !selectDevice() || !createDevice()
                || !loadShaders() || !createPipelineLayout() || !createCommandPool()
                || !createSurfaceResources()) return false;
        for (int frame = 0; frame < kFrames; ++frame) {
            if (frame > 0 && frame % kRecreateEvery == 0 && !recreateSurface()) return false;
            if (!drawFrame(frame)) return false;
            ++frames_;
        }
        std::ostringstream out;
        out << "RESULT PASS device=" << properties_.deviceName
            << " vendorId=0x" << std::hex << properties_.vendorID
            << " deviceId=0x" << properties_.deviceID
            << " driverVersion=0x" << properties_.driverVersion << std::dec
            << " vulkan=" << versionString(properties_.apiVersion)
            << " frames=" << frames_ << " queueSubmits=" << submits_
            << " presents=" << presents_ << " graphicsPipelines=" << pipelines_
            << " surfaceRecreations=" << recreations_;
        report_.line(out.str());
        report_.line("RESULT COMPLETE");
        return true;
    }

private:
    Report& report_;
    ANativeWindow* window_;
    AAssetManager* assets_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VkPhysicalDeviceProperties properties_{};
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkShaderModule vertexShader_ = VK_NULL_HANDLE;
    VkShaderModule fragmentShader_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer_ = VK_NULL_HANDLE;
    uint32_t frames_ = 0, submits_ = 0, presents_ = 0, pipelines_ = 0, recreations_ = 0;

    bool createInstance() {
        uint32_t count = 0;
        VkResult r = vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
        if (r != VK_SUCCESS) return report_.fail("enumerate_instance_extensions", r);
        std::vector<VkExtensionProperties> exts(count);
        r = vkEnumerateInstanceExtensionProperties(nullptr, &count, exts.data());
        if (r != VK_SUCCESS) return report_.fail("read_instance_extensions", r);
        if (!hasExtension(exts, VK_KHR_SURFACE_EXTENSION_NAME)
                || !hasExtension(exts, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME))
            return report_.failText("instance_extensions", "Android surface extensions missing");

        const char* enabled[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "iDroid GPU Probe";
        app.applicationVersion = 1;
        app.pEngineName = "iDroid GPU diagnostic";
        app.engineVersion = 1;
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = 2;
        ci.ppEnabledExtensionNames = enabled;
        r = vkCreateInstance(&ci, nullptr, &instance_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateInstance", r);
        report_.line("Vulkan instance created");
        return true;
    }

    bool createSurface() {
        VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
        ci.window = window_;
        VkResult r = vkCreateAndroidSurfaceKHR(instance_, &ci, nullptr, &surface_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateAndroidSurfaceKHR", r);
        return true;
    }

    bool selectDevice() {
        uint32_t count = 0;
        VkResult r = vkEnumeratePhysicalDevices(instance_, &count, nullptr);
        if (r != VK_SUCCESS) return report_.fail("enumerate_physical_devices", r);
        if (!count) return report_.failText("enumerate_physical_devices", "no Vulkan devices");
        std::vector<VkPhysicalDevice> devices(count);
        r = vkEnumeratePhysicalDevices(instance_, &count, devices.data());
        if (r != VK_SUCCESS) return report_.fail("read_physical_devices", r);

        for (VkPhysicalDevice candidate : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(candidate, &props);
            uint32_t ec = 0;
            r = vkEnumerateDeviceExtensionProperties(candidate, nullptr, &ec, nullptr);
            if (r != VK_SUCCESS) continue;
            std::vector<VkExtensionProperties> exts(ec);
            r = vkEnumerateDeviceExtensionProperties(candidate, nullptr, &ec, exts.data());
            if (r != VK_SUCCESS || !hasExtension(exts, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;

            uint32_t fc = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &fc, nullptr);
            std::vector<VkQueueFamilyProperties> families(fc);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &fc, families.data());

            std::ostringstream info;
            info << "Vulkan device: name=" << props.deviceName
                 << " vendorId=0x" << std::hex << props.vendorID
                 << " deviceId=0x" << props.deviceID
                 << " driverVersion=0x" << props.driverVersion << std::dec
                 << " api=" << versionString(props.apiVersion) << " queueFamilies=" << fc;
            report_.line(info.str());

            for (uint32_t i = 0; i < fc; ++i) {
                VkBool32 present = VK_FALSE;
                r = vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface_, &present);
                if (r != VK_SUCCESS) continue;
                std::ostringstream qi;
                qi << "Queue family " << i << ": flags=0x" << std::hex
                   << families[i].queueFlags << std::dec << " queues=" << families[i].queueCount
                   << " present=" << (present ? "yes" : "no");
                report_.line(qi.str());
                if (present && families[i].queueCount
                        && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                    physical_ = candidate;
                    queueFamily_ = i;
                    properties_ = props;
                    break;
                }
            }
            if (physical_ != VK_NULL_HANDLE) break;
        }
        if (physical_ == VK_NULL_HANDLE)
            return report_.failText("select_physical_device", "no graphics queue supports presentation");
        std::ostringstream selected;
        selected << "Selected device: " << properties_.deviceName
                 << " vendorId=0x" << std::hex << properties_.vendorID
                 << " deviceId=0x" << properties_.deviceID
                 << " driverVersion=0x" << properties_.driverVersion << std::dec
                 << " api=" << versionString(properties_.apiVersion)
                 << " graphicsPresentQueueFamily=" << queueFamily_;
        report_.line(selected.str());
        return true;
    }

    bool createDevice() {
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex = queueFamily_;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        const char* enabled[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        ci.queueCreateInfoCount = 1;
        ci.pQueueCreateInfos = &q;
        ci.enabledExtensionCount = 1;
        ci.ppEnabledExtensionNames = enabled;
        VkResult r = vkCreateDevice(physical_, &ci, nullptr, &device_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateDevice", r);
        vkGetDeviceQueue(device_, queueFamily_, 0, &queue_);
        if (!queue_) return report_.failText("vkGetDeviceQueue", "null queue");
        return true;
    }

    bool loadShader(const char* name, VkShaderModule* module) {
        AAsset* asset = AAssetManager_open(assets_, name, AASSET_MODE_BUFFER);
        if (!asset) return report_.failText("open_shader", name);
        const off_t length = AAsset_getLength(asset);
        if (length <= 0 || length % 4) {
            AAsset_close(asset);
            return report_.failText("read_shader", std::string(name) + " has invalid SPIR-V size");
        }
        std::vector<uint32_t> words(static_cast<size_t>(length) / 4);
        const int read = AAsset_read(asset, words.data(), static_cast<size_t>(length));
        AAsset_close(asset);
        if (read < 0 || static_cast<off_t>(read) != length)
            return report_.failText("read_shader", name);
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = static_cast<size_t>(length);
        ci.pCode = words.data();
        VkResult r = vkCreateShaderModule(device_, &ci, nullptr, module);
        if (r != VK_SUCCESS) return report_.fail("vkCreateShaderModule", r);
        return true;
    }

    bool loadShaders() {
        return loadShader("probe.vert.spv", &vertexShader_)
                && loadShader("probe.frag.spv", &fragmentShader_);
    }

    bool createPipelineLayout() {
        VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        VkResult r = vkCreatePipelineLayout(device_, &ci, nullptr, &pipelineLayout_);
        if (r != VK_SUCCESS) return report_.fail("vkCreatePipelineLayout", r);
        return true;
    }

    bool createCommandPool() {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool.queueFamilyIndex = queueFamily_;
        VkResult r = vkCreateCommandPool(device_, &pool, nullptr, &commandPool_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateCommandPool", r);
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool = commandPool_;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 1;
        r = vkAllocateCommandBuffers(device_, &alloc, &commandBuffer_);
        if (r != VK_SUCCESS) return report_.fail("vkAllocateCommandBuffers", r);
        return true;
    }

    bool createSurfaceResources() {
        VkSurfaceCapabilitiesKHR caps{};
        VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps);
        if (r != VK_SUCCESS) return report_.fail("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
            return report_.failText("surface_capabilities", "color attachment usage unavailable");
        uint32_t count = 0;
        r = vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, nullptr);
        if (r != VK_SUCCESS || !count) return report_.fail("vkGetPhysicalDeviceSurfaceFormatsKHR", r);
        std::vector<VkSurfaceFormatKHR> formats(count);
        r = vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &count, formats.data());
        if (r != VK_SUCCESS) return report_.fail("read_surface_formats", r);
        VkSurfaceFormatKHR chosen = formats.front();
        if (formats.size() == 1 && chosen.format == VK_FORMAT_UNDEFINED) {
            chosen.format = VK_FORMAT_B8G8R8A8_UNORM;
        } else {
            for (const auto& f : formats) {
                if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
                    chosen = f;
                    break;
                }
            }
        }
        format_ = chosen.format;
        if (caps.currentExtent.width != UINT32_MAX) {
            extent_ = caps.currentExtent;
        } else {
            uint32_t w = static_cast<uint32_t>(std::max(1, ANativeWindow_getWidth(window_)));
            uint32_t h = static_cast<uint32_t>(std::max(1, ANativeWindow_getHeight(window_)));
            extent_.width = std::max(caps.minImageExtent.width, std::min(w, caps.maxImageExtent.width));
            extent_.height = std::max(caps.minImageExtent.height, std::min(h, caps.maxImageExtent.height));
        }
        if (!extent_.width || !extent_.height)
            return report_.failText("swapchain_extent", "zero width or height");

        uint32_t imageCount = caps.minImageCount + 1;
        if (caps.maxImageCount && imageCount > caps.maxImageCount) imageCount = caps.maxImageCount;
        VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        if (!(caps.supportedCompositeAlpha & alpha)) {
            const VkCompositeAlphaFlagBitsKHR options[] = {
                VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR
            };
            bool found = false;
            for (auto candidate : options) if (caps.supportedCompositeAlpha & candidate) {
                alpha = candidate; found = true; break;
            }
            if (!found) return report_.failText("composite_alpha", "no supported alpha mode");
        }

        VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sc.surface = surface_;
        sc.minImageCount = imageCount;
        sc.imageFormat = chosen.format;
        sc.imageColorSpace = chosen.colorSpace;
        sc.imageExtent = extent_;
        sc.imageArrayLayers = 1;
        sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sc.preTransform = caps.currentTransform;
        sc.compositeAlpha = alpha;
        sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        sc.clipped = VK_TRUE;
        r = vkCreateSwapchainKHR(device_, &sc, nullptr, &swapchain_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateSwapchainKHR", r);

        count = 0;
        r = vkGetSwapchainImagesKHR(device_, swapchain_, &count, nullptr);
        if (r != VK_SUCCESS || !count) return report_.fail("vkGetSwapchainImagesKHR", r);
        images_.resize(count);
        r = vkGetSwapchainImagesKHR(device_, swapchain_, &count, images_.data());
        if (r != VK_SUCCESS) return report_.fail("read_swapchain_images", r);

        for (VkImage image : images_) {
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image = image;
            vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vi.format = format_;
            vi.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                    VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
            vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            vi.subresourceRange.levelCount = 1;
            vi.subresourceRange.layerCount = 1;
            VkImageView handle = VK_NULL_HANDLE;
            r = vkCreateImageView(device_, &vi, nullptr, &handle);
            if (r != VK_SUCCESS) return report_.fail("vkCreateImageView", r);
            views_.push_back(handle);
        }

        VkAttachmentDescription attachment{};
        attachment.format = format_;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color;
        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = 1;
        rp.pAttachments = &attachment;
        rp.subpassCount = 1;
        rp.pSubpasses = &subpass;
        rp.dependencyCount = 1;
        rp.pDependencies = &dep;
        r = vkCreateRenderPass(device_, &rp, nullptr, &renderPass_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateRenderPass", r);

        for (VkImageView view : views_) {
            VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            fb.renderPass = renderPass_;
            fb.attachmentCount = 1;
            fb.pAttachments = &view;
            fb.width = extent_.width;
            fb.height = extent_.height;
            fb.layers = 1;
            VkFramebuffer handle = VK_NULL_HANDLE;
            r = vkCreateFramebuffer(device_, &fb, nullptr, &handle);
            if (r != VK_SUCCESS) return report_.fail("vkCreateFramebuffer", r);
            framebuffers_.push_back(handle);
        }
        if (!createGraphicsPipeline()) return false;
        std::ostringstream ready;
        ready << "Swapchain ready: " << extent_.width << "x" << extent_.height
              << " format=" << static_cast<int>(format_) << " images=" << images_.size();
        report_.line(ready.str());
        return true;
    }

    bool createGraphicsPipeline() {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertexShader_;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragmentShader_;
        stages[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &ba;
        const VkDynamicState ds[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = ds;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vp;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &ms;
        ci.pColorBlendState = &blend;
        ci.pDynamicState = &dyn;
        ci.layout = pipelineLayout_;
        ci.renderPass = renderPass_;
        ci.basePipelineIndex = -1;
        VkResult r = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline_);
        if (r != VK_SUCCESS) return report_.fail("vkCreateGraphicsPipelines", r);
        ++pipelines_;
        report_.line("Graphics pipeline created: " + std::to_string(pipelines_));
        return true;
    }

    bool recreateSurface() {
        VkResult r = vkDeviceWaitIdle(device_);
        if (r != VK_SUCCESS) return report_.fail("vkDeviceWaitIdle_before_recreate", r);
        destroySurfaceResources();
        if (surface_) {
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (!createSurface() || !createSurfaceResources()) return false;
        ++recreations_;
        report_.line("Surface and swapchain recreated: " + std::to_string(recreations_));
        return true;
    }

    bool drawFrame(int frame) {
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
        VkResult r = vkCreateSemaphore(device_, &sci, nullptr, &acquired);
        if (r != VK_SUCCESS) return report_.fail("vkCreateSemaphore_acquire", r);
        r = vkCreateSemaphore(device_, &sci, nullptr, &rendered);
        if (r != VK_SUCCESS) {
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkCreateSemaphore_render", r);
        }
        uint32_t index = 0;
        r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkAcquireNextImageKHR", r);
        }
        if (index >= framebuffers_.size()) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.failText("vkAcquireNextImageKHR", "invalid image index");
        }
        r = vkResetCommandBuffer(commandBuffer_, 0);
        if (r != VK_SUCCESS) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkResetCommandBuffer", r);
        }
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = vkBeginCommandBuffer(commandBuffer_, &begin);
        if (r != VK_SUCCESS) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkBeginCommandBuffer", r);
        }
        VkClearValue clear{};
        clear.color.float32[0] = 0.04f;
        clear.color.float32[1] = 0.08f;
        clear.color.float32[2] = 0.16f;
        clear.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = renderPass_;
        pass.framebuffer = framebuffers_[index];
        pass.renderArea.extent = extent_;
        pass.clearValueCount = 1;
        pass.pClearValues = &clear;
        vkCmdBeginRenderPass(commandBuffer_, &pass, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport{};
        viewport.width = static_cast<float>(extent_.width);
        viewport.height = static_cast<float>(extent_.height);
        viewport.maxDepth = 1.0f;
        VkRect2D scissor{};
        scissor.extent = extent_;
        vkCmdSetViewport(commandBuffer_, 0, 1, &viewport);
        vkCmdSetScissor(commandBuffer_, 0, 1, &scissor);
        vkCmdBindPipeline(commandBuffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
        vkCmdDraw(commandBuffer_, 3, 1, 0, 0);
        vkCmdEndRenderPass(commandBuffer_);
        r = vkEndCommandBuffer(commandBuffer_);
        if (r != VK_SUCCESS) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkEndCommandBuffer", r);
        }

        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &waitStage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commandBuffer_;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &rendered;
        r = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
        if (r != VK_SUCCESS) {
            vkDestroySemaphore(device_, rendered, nullptr);
            vkDestroySemaphore(device_, acquired, nullptr);
            return report_.fail("vkQueueSubmit", r);
        }
        ++submits_;
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &rendered;
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &index;
        VkResult presented = vkQueuePresentKHR(queue_, &pi);
        VkResult idle = vkQueueWaitIdle(queue_);
        vkDestroySemaphore(device_, rendered, nullptr);
        vkDestroySemaphore(device_, acquired, nullptr);
        if (idle != VK_SUCCESS) return report_.fail("vkQueueWaitIdle", idle);
        if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
            return report_.fail("vkQueuePresentKHR", presented);
        ++presents_;
        if ((frame + 1) % 8 == 0)
            report_.line("Progress: " + std::to_string(frame + 1) + " frames presented");
        return true;
    }

    void destroySurfaceResources() {
        if (device_ == VK_NULL_HANDLE) return;
        if (pipeline_) { vkDestroyPipeline(device_, pipeline_, nullptr); pipeline_ = VK_NULL_HANDLE; }
        for (auto f : framebuffers_) vkDestroyFramebuffer(device_, f, nullptr);
        framebuffers_.clear();
        if (renderPass_) { vkDestroyRenderPass(device_, renderPass_, nullptr); renderPass_ = VK_NULL_HANDLE; }
        for (auto v : views_) vkDestroyImageView(device_, v, nullptr);
        views_.clear();
        images_.clear();
        if (swapchain_) { vkDestroySwapchainKHR(device_, swapchain_, nullptr); swapchain_ = VK_NULL_HANDLE; }
    }

    void cleanup() {
        if (device_) {
            vkDeviceWaitIdle(device_);
            destroySurfaceResources();
            if (commandPool_) vkDestroyCommandPool(device_, commandPool_, nullptr);
            if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
            if (vertexShader_) vkDestroyShaderModule(device_, vertexShader_, nullptr);
            if (fragmentShader_) vkDestroyShaderModule(device_, fragmentShader_, nullptr);
            vkDestroyDevice(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (surface_ && instance_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
        if (instance_) vkDestroyInstance(instance_, nullptr);
    }
};
} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_dev_idroid_gpuprobe_GpuProbeActivity_nativeRun(
        JNIEnv* env, jclass, jobject javaSurface, jobject javaAssets, jstring javaDeviceInfo) {
    Report report;
    ANativeWindow* window = ANativeWindow_fromSurface(env, javaSurface);
    AAssetManager* assets = AAssetManager_fromJava(env, javaAssets);
    if (!window || !assets) {
        report.failText("Android_bridge", "could not obtain Surface or AssetManager");
        if (window) ANativeWindow_release(window);
        return env->NewStringUTF(report.text.c_str());
    }
    const char* raw = javaDeviceInfo ? env->GetStringUTFChars(javaDeviceInfo, nullptr) : nullptr;
    const std::string deviceInfo = raw ? raw : "Android device details unavailable";
    if (raw) env->ReleaseStringUTFChars(javaDeviceInfo, raw);
    {
        Probe probe(report, window, assets);
        probe.run(deviceInfo);
    }
    ANativeWindow_release(window);
    return env->NewStringUTF(report.text.c_str());
}
