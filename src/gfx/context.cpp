#include "gfx/context.hpp"

#include <array>
#include <cstdlib>
#include <fstream>
#include <string_view>
#include <vector>

#include "core/log.hpp"
#include "sys/config.hpp"

namespace lyren::gfx {

    void check(VkResult r, std::source_location origin) {
        if (r < 0) {
            log::error("Vulkan call failed: VkResult {} at {}:{} ({})", static_cast<int>(r), origin.file_name(), origin.line(), origin.function_name());
            std::abort();
        }
    }

    static std::string read_line(const std::string &path) {
        std::ifstream f(path);
        std::string s;
        std::getline(f, s);
        return s;
    }

    static std::atomic<GpuChoice> chosen_gpu{GpuChoice::integrated};

    void select_driver(GpuChoice gpu) {
        chosen_gpu.store(gpu, std::memory_order_relaxed);
        // The integrated GPU is the one the firmware used for the boot display.
        std::string vendor;
        for (int i = 0; i < 8 && vendor.empty(); ++i) {
            std::string dev = "/sys/class/drm/card" + std::to_string(i) + "/device/";
            bool boot = read_line(dev + "boot_vga") == "1";
            if (boot == (gpu == GpuChoice::integrated)) {
                vendor = read_line(dev + "vendor");
            }
        }
        const char *glob = vendor == "0x8086" ? "*intel_icd*" : vendor == "0x1002" ? "*radeon_icd*" : vendor == "0x10de" ? "*nvidia*" : nullptr;
        if (glob) {
            setenv("VK_LOADER_DRIVERS_SELECT", glob, 0);
        }
        setenv("VK_LOADER_LAYERS_DISABLE", "~implicit~", 0);
    }

    static VKAPI_ATTR VkBool32 VKAPI_CALL on_validation(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                                                        const VkDebugUtilsMessengerCallbackDataEXT *data, void *errors) {
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
            static_cast<std::atomic<unsigned> *>(errors)->fetch_add(1, std::memory_order_relaxed);
            log::error("vulkan: {}", data->pMessage);
        } else {
            log::warn("vulkan: {}", data->pMessage);
        }
        return VK_FALSE;
    }

    Context::Context(wl_display *display) {
#ifdef NDEBUG
        bool want_validation = std::getenv("LYREN_VALIDATION") != nullptr;
#else
        bool want_validation = true;
#endif
        if (want_validation) {
            uint32_t n = 0;
            vkEnumerateInstanceLayerProperties(&n, nullptr);
            std::vector<VkLayerProperties> layers(n);
            vkEnumerateInstanceLayerProperties(&n, layers.data());
            for (auto &l : layers) {
                validation |= std::string_view(l.layerName) == "VK_LAYER_KHRONOS_validation";
            }
            if (!validation) {
                log::info("validation layer not installed (pacman -S vulkan-validation-layers)");
            }
        }

        VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "Lyren", .apiVersion = VK_API_VERSION_1_3};
        std::vector<const char *> exts{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
        const char *layer = "VK_LAYER_KHRONOS_validation";
        if (validation) {
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        VkInstanceCreateInfo ici{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                 .pApplicationInfo = &app,
                                 .enabledLayerCount = validation ? 1u : 0u,
                                 .ppEnabledLayerNames = &layer,
                                 .enabledExtensionCount = static_cast<uint32_t>(exts.size()),
                                 .ppEnabledExtensionNames = exts.data()};
        check(vkCreateInstance(&ici, nullptr, &instance));
        if (validation) {
            VkDebugUtilsMessengerCreateInfoEXT mci{.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                                                   .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                                                   .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                                                  VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
                                                   .pfnUserCallback = on_validation,
                                                   .pUserData = &validation_errors_};
            auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            create(instance, &mci, nullptr, &messenger_);
        }

        uint32_t n = 0;
        vkEnumeratePhysicalDevices(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> devices(n);
        vkEnumeratePhysicalDevices(instance, &n, devices.data());
        const bool prefer_discrete = chosen_gpu.load(std::memory_order_relaxed) == GpuChoice::discrete;
        auto device_rank = [prefer_discrete](VkPhysicalDeviceType type) {
            switch (type) {
                case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
                    return prefer_discrete ? 4 : 3;
                case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
                    return prefer_discrete ? 3 : 4;
                case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
                    return 2;
                case VK_PHYSICAL_DEVICE_TYPE_CPU:
                    return 1;
                default:
                    return 0;
            }
        };
        int best_rank = -1;
        std::string device_name, driver_name;
        for (auto pd : devices) {
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> families(qn);
            vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, families.data());
            std::optional<uint32_t> qfam;
            for (uint32_t i = 0; i < qn; ++i) {
                if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && vkGetPhysicalDeviceWaylandPresentationSupportKHR(pd, i, display)) {
                    qfam = i;
                    break;
                }
            }
            if (!qfam) {
                continue;
            }
            VkPhysicalDeviceDriverProperties driver{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
            VkPhysicalDeviceProperties2 props{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
            vkGetPhysicalDeviceProperties2(pd, &props);
            VkPhysicalDeviceVulkan12Features have12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
            VkPhysicalDeviceVulkan13Features have13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &have12};
            VkPhysicalDeviceFeatures2 have{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &have13};
            vkGetPhysicalDeviceFeatures2(pd, &have);
            if (props.properties.apiVersion < VK_API_VERSION_1_3 || !have13.dynamicRendering || !have13.synchronization2 || !have13.shaderDemoteToHelperInvocation ||
                !have12.bufferDeviceAddress || !have12.runtimeDescriptorArray || !have12.descriptorBindingPartiallyBound || !have12.descriptorBindingSampledImageUpdateAfterBind ||
                !have12.descriptorBindingUpdateUnusedWhilePending || !have12.shaderSampledImageArrayNonUniformIndexing) {
                log::warn("skipping {}: lacks required Vulkan 1.3 features", props.properties.deviceName);
                continue;
            }
            const int rank = device_rank(props.properties.deviceType);
            if (rank > best_rank) {
                best_rank = rank;
                physical = pd;
                queue_family = *qfam;
                device_name = props.properties.deviceName;
                driver_name = driver.driverName;
            }
        }
        if (!physical) {
            log::error("no Vulkan 1.3 device can present to this Wayland display with dynamic rendering, shader demote, buffer device address and descriptor indexing");
            std::exit(1);
        }
        vkGetPhysicalDeviceMemoryProperties(physical, &mem_props_);

        std::array device_exts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

        VkPhysicalDeviceVulkan12Features f12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                             .shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
                                             .descriptorBindingSampledImageUpdateAfterBind = VK_TRUE,
                                             .descriptorBindingUpdateUnusedWhilePending = VK_TRUE,
                                             .descriptorBindingPartiallyBound = VK_TRUE,
                                             .runtimeDescriptorArray = VK_TRUE,
                                             .bufferDeviceAddress = VK_TRUE};
        VkPhysicalDeviceVulkan13Features f13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                             .pNext = &f12,
                                             .shaderDemoteToHelperInvocation = VK_TRUE,
                                             .synchronization2 = VK_TRUE,
                                             .dynamicRendering = VK_TRUE};
        float priority = 1;
        VkDeviceQueueCreateInfo qci{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = queue_family, .queueCount = 1, .pQueuePriorities = &priority};
        VkDeviceCreateInfo dci{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                               .pNext = &f13,
                               .queueCreateInfoCount = 1,
                               .pQueueCreateInfos = &qci,
                               .enabledExtensionCount = static_cast<uint32_t>(std::size(device_exts)),
                               .ppEnabledExtensionNames = device_exts.data()};
        check(vkCreateDevice(physical, &dci, nullptr, &device));
        vkGetDeviceQueue(device, queue_family, 0, &queue);
        log::info("GPU: {} ({}){}", device_name, driver_name, validation ? ", validation on" : "");
    }

    Context::~Context() {
        vkDestroyDevice(device, nullptr);
        if (messenger_) {
            auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
            destroy(instance, messenger_, nullptr);
        }
        vkDestroyInstance(instance, nullptr);
    }

    std::optional<uint32_t> Context::try_memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (mem_props_.memoryTypes[i].propertyFlags & want) == want) {
                return i;
            }
        }
        return std::nullopt;
    }

    uint32_t Context::memory_type(uint32_t bits, VkMemoryPropertyFlags want) const {
        if (auto idx = try_memory_type(bits, want)) {
            return *idx;
        }
        log::error("no Vulkan memory type with flags {:#x}", want);
        std::abort();
    }

    VkDeviceMemory Context::allocate(const VkMemoryRequirements &req, VkMemoryPropertyFlags flags, bool device_address) const {
        VkMemoryAllocateFlagsInfo fi{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
        VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .pNext = device_address ? &fi : nullptr,
                                .allocationSize = req.size,
                                .memoryTypeIndex = memory_type(req.memoryTypeBits, flags)};
        VkDeviceMemory mem;
        check(vkAllocateMemory(device, &ai, nullptr, &mem));
        return mem;
    }

} // namespace lyren::gfx
