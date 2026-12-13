#include "gfx/renderer.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <experimental/scope>
#include <utility>

#include "core/log.hpp"

namespace lyren::gfx {

    alignas(4) static const unsigned char vert_spv[] = {
#embed "ui.vert.spv"
    };
    alignas(4) static const unsigned char frag_spv[] = {
#embed "ui.frag.spv"
    };

    constexpr uint32_t max_textures = 1024;

    struct PushConstants {
        VkDeviceAddress prims;
        std::array<float, 2> screen;
    };

    static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                              VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
        VkImageMemoryBarrier2 b{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                .srcStageMask = src_stage,
                                .srcAccessMask = src_access,
                                .dstStageMask = dst_stage,
                                .dstAccessMask = dst_access,
                                .oldLayout = from,
                                .newLayout = to,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = image,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkDependencyInfo dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b};
        vkCmdPipelineBarrier2(cmd, &dep);
    }

    static uint32_t texel_size(VkFormat f) {
        return f == VK_FORMAT_R8_UNORM ? 1 : f == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    }

    Renderer::Renderer(Context &ctx)
    : ctx_(ctx) {
        VkDevice dev = ctx_.device;
        VkCommandPoolCreateInfo pci{
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = ctx_.queue_family};
        check(vkCreateCommandPool(dev, &pci, nullptr, &pool_));

        VkSamplerCreateInfo sci{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                .magFilter = VK_FILTER_NEAREST,
                                .minFilter = VK_FILTER_NEAREST,
                                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        check(vkCreateSampler(dev, &sci, nullptr, &nearest_));
        sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
        check(vkCreateSampler(dev, &sci, nullptr, &linear_));

        VkDescriptorBindingFlags bflags =
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo bfi{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, .bindingCount = 1, .pBindingFlags = &bflags};
        VkDescriptorSetLayoutBinding binding{
            .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = max_textures, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo dli{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .pNext = &bfi,
                                            .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                                            .bindingCount = 1,
                                            .pBindings = &binding};
        check(vkCreateDescriptorSetLayout(dev, &dli, nullptr, &set_layout_));
        VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_textures};
        VkDescriptorPoolCreateInfo dpi{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                       .maxSets = 1,
                                       .poolSizeCount = 1,
                                       .pPoolSizes = &size};
        check(vkCreateDescriptorPool(dev, &dpi, nullptr, &desc_pool_));
        VkDescriptorSetAllocateInfo dai{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = desc_pool_, .descriptorSetCount = 1, .pSetLayouts = &set_layout_};
        check(vkAllocateDescriptorSets(dev, &dai, &set_));

        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
        VkPipelineLayoutCreateInfo pli{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout_, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr};
        check(vkCreatePipelineLayout(dev, &pli, nullptr, &layout_));
    }

    Renderer::~Renderer() {
        wait_idle();
        VkDevice dev = ctx_.device;
        while (!targets_.empty()) {
            destroy_target(targets_.back().get());
        }
        completed_ = submitted_;
        for (const auto &r : retired_staging_) {
            recycle_staging(r.staging);
        }
        retired_staging_.clear();
        for (const auto &r : retired_textures_) {
            release_image(r.texture);
            free_slots_.push_back(r.id);
        }
        retired_textures_.clear();
        for (const auto &t : textures_) {
            release_image(t);
        }
        for (const auto &st : staging_chunks_) {
            destroy_staging(st);
        }
        staging_chunks_.clear();
        for (const auto &st : staging_pool_) {
            destroy_staging(st);
        }
        staging_pool_.clear();
        for (auto &b : mem_blocks_) {
            if (b.memory) {
                vkFreeMemory(dev, b.memory, nullptr);
                b.memory = VK_NULL_HANDLE;
            }
        }
        mem_blocks_.clear();
        for (auto &[f, p] : pipelines_) {
            vkDestroyPipeline(dev, p, nullptr);
        }
        vkDestroyPipelineLayout(dev, layout_, nullptr);
        vkDestroyDescriptorPool(dev, desc_pool_, nullptr);
        vkDestroyDescriptorSetLayout(dev, set_layout_, nullptr);
        vkDestroySampler(dev, nearest_, nullptr);
        vkDestroySampler(dev, linear_, nullptr);
        vkDestroyCommandPool(dev, pool_, nullptr);
    }

    VkPipeline Renderer::pipeline_for(VkFormat format) {
        for (auto &[f, p] : pipelines_) {
            if (f == format) {
                return p;
            }
        }
        VkDevice dev = ctx_.device;
        auto module = [&](const unsigned char *code, size_t size) {
            VkShaderModuleCreateInfo ci{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = reinterpret_cast<const uint32_t *>(code)};
            VkShaderModule m;
            check(vkCreateShaderModule(dev, &ci, nullptr, &m));
            return m;
        };
        VkShaderModule vs = module(vert_spv, sizeof vert_spv), fs = module(frag_spv, sizeof frag_spv);
        // Float targets hold full precision and skip 8-bit UNORM dithering so upscaled low-res layers stay smooth.
        const VkBool32 dither = format != VK_FORMAT_R16G16B16A16_SFLOAT ? VK_TRUE : VK_FALSE;
        const VkSpecializationMapEntry spec_entry{.constantID = 0, .offset = 0, .size = sizeof dither};
        const VkSpecializationInfo spec{.mapEntryCount = 1, .pMapEntries = &spec_entry, .dataSize = sizeof dither, .pData = &dither};
        auto stages = std::to_array<VkPipelineShaderStageCreateInfo>({
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main", .pSpecializationInfo = &spec},
        });
        VkPipelineVertexInputStateCreateInfo vi{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
        VkPipelineViewportStateCreateInfo vp{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState blend{.blendEnable = VK_TRUE,
                                                  .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                  .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                                  .colorBlendOp = VK_BLEND_OP_ADD,
                                                  .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                  .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                                  .alphaBlendOp = VK_BLEND_OP_ADD,
                                                  .colorWriteMask = 0xf};
        VkPipelineColorBlendStateCreateInfo cb{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &blend};
        std::array dyn = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = static_cast<uint32_t>(dyn.size()), .pDynamicStates = dyn.data()};
        VkPipelineRenderingCreateInfo ri{.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
        VkGraphicsPipelineCreateInfo gp{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &ri,
                                        .stageCount = static_cast<uint32_t>(stages.size()),
                                        .pStages = stages.data(),
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vp,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &cb,
                                        .pDynamicState = &ds,
                                        .layout = layout_};
        VkPipeline p;
        check(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &p));
        vkDestroyShaderModule(dev, vs, nullptr);
        vkDestroyShaderModule(dev, fs, nullptr);
        pipelines_.emplace_back(format, p);
        return p;
    }

    Target *Renderer::create_target(wl_display *display, wl_surface *surface) {
        auto t = std::make_unique<Target>();
        VkWaylandSurfaceCreateInfoKHR ci{.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, .display = display, .surface = surface};
        check(vkCreateWaylandSurfaceKHR(ctx_.instance, &ci, nullptr, &t->surface));
        for (auto &s : t->slots) {
            init_slot(s, VK_FENCE_CREATE_SIGNALED_BIT);
            VkSemaphoreCreateInfo sci{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            check(vkCreateSemaphore(ctx_.device, &sci, nullptr, &s.acquired));
        }
        Target *raw = t.get();
        targets_.push_back(std::move(t));
        return raw;
    }

    void Renderer::init_slot(Target::Slot &s, VkFenceCreateFlags flags) {
        VkCommandBufferAllocateInfo ai{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool_, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check(vkAllocateCommandBuffers(ctx_.device, &ai, &s.cmd));
        VkFenceCreateInfo fci{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = flags};
        check(vkCreateFence(ctx_.device, &fci, nullptr, &s.fence));
    }

    void Renderer::release_slot(const Target::Slot &s) {
        VkDevice dev = ctx_.device;
        vkFreeCommandBuffers(dev, pool_, 1, &s.cmd);
        vkDestroyFence(dev, s.fence, nullptr);
        vkDestroySemaphore(dev, s.acquired, nullptr);
        vkDestroyBuffer(dev, s.prims, nullptr);
        vkFreeMemory(dev, s.prims_mem, nullptr);
    }

    void Renderer::release_swapchain(Target &t) {
        for (auto v : t.views) {
            vkDestroyImageView(ctx_.device, v, nullptr);
        }
        for (auto s : t.rendered) {
            vkDestroySemaphore(ctx_.device, s, nullptr);
        }
        t.views.clear();
        t.rendered.clear();
        t.images.clear();
    }

    void Renderer::destroy_target(Target *t) {
        wait_idle();
        VkDevice dev = ctx_.device;
        release_swapchain(*t);
        if (t->swapchain) {
            vkDestroySwapchainKHR(dev, t->swapchain, nullptr);
        }
        vkDestroySurfaceKHR(ctx_.instance, t->surface, nullptr);
        for (auto &s : t->slots) {
            release_slot(s);
        }
        std::erase_if(targets_, [t](const std::unique_ptr<Target> &p) {
            return p.get() == t;
        });
    }

    void Renderer::resize(Target &t, uint32_t width, uint32_t height) {
        if (width == t.want_width && height == t.want_height) {
            return;
        }
        t.want_width = width, t.want_height = height;
        t.stale = true;
    }

    void Renderer::wait_idle() {
        vkDeviceWaitIdle(ctx_.device);
        mark_all_completed();
    }

    void Renderer::mark_all_completed() {
        for (const auto &t : targets_) {
            for (auto &s : t->slots) {
                s.serial = 0;
            }
        }
        completed_ = submitted_;
        poll_completed();
    }

    void Renderer::recreate(Target &t) {
        VkDevice dev = ctx_.device;
        vkQueueWaitIdle(ctx_.queue);
        mark_all_completed();

        VkSurfaceCapabilitiesKHR caps;
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.physical, t.surface, &caps);
        if (t.format == VK_FORMAT_UNDEFINED) {
            uint32_t n = 0;
            vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical, t.surface, &n, nullptr);
            std::vector<VkSurfaceFormatKHR> formats(n);
            vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical, t.surface, &n, formats.data());
            t.format = formats[0].format;
            for (auto &f : formats) {
                if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                    t.format = f.format;
                    break;
                }
            }
        }
        VkExtent2D extent = caps.currentExtent;
        if (extent.width == UINT32_MAX) {
            extent = {t.want_width, t.want_height};
        }
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);

        VkSwapchainCreateInfoKHR ci{
            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .surface = t.surface,
            .minImageCount = std::max(caps.minImageCount, 3u),
            .imageFormat = t.format,
            .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = extent,
            .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .preTransform = caps.currentTransform,
            .compositeAlpha =
                (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = VK_PRESENT_MODE_FIFO_KHR,
            .clipped = VK_TRUE,
            .oldSwapchain = t.swapchain,
        };
        if (caps.maxImageCount) {
            ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
        }
        VkSwapchainKHR swapchain;
        check(vkCreateSwapchainKHR(dev, &ci, nullptr, &swapchain));
        release_swapchain(t);
        if (t.swapchain) {
            vkDestroySwapchainKHR(dev, t.swapchain, nullptr);
        }
        t.swapchain = swapchain;
        t.width = extent.width, t.height = extent.height;

        uint32_t n = 0;
        vkGetSwapchainImagesKHR(dev, swapchain, &n, nullptr);
        t.images.resize(n);
        vkGetSwapchainImagesKHR(dev, swapchain, &n, t.images.data());
        for (VkImage img : t.images) {
            VkImageViewCreateInfo vci{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                      .image = img,
                                      .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                      .format = t.format,
                                      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            check(vkCreateImageView(dev, &vci, nullptr, &t.views.emplace_back()));
            VkSemaphoreCreateInfo sci{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            check(vkCreateSemaphore(dev, &sci, nullptr, &t.rendered.emplace_back()));
        }
        t.stale = false;
    }

    std::pair<VkBuffer, VkDeviceMemory> Renderer::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, BufferMem mem_kind) {
        VkDevice dev = ctx_.device;
        VkBuffer buf = VK_NULL_HANDLE;
        VkBufferCreateInfo bci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
        check(vkCreateBuffer(dev, &bci, nullptr, &buf));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, buf, &req);
        constexpr VkMemoryPropertyFlags host_flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VkMemoryPropertyFlags flags = host_flags;
        if (mem_kind == BufferMem::device_host_write && ctx_.try_memory_type(req.memoryTypeBits, host_flags | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            flags = host_flags | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        } else if (mem_kind == BufferMem::host_read && ctx_.try_memory_type(req.memoryTypeBits, host_flags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            flags = host_flags | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        }
        VkDeviceMemory mem = ctx_.allocate(req, flags, usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT);
        check(vkBindBufferMemory(dev, buf, mem, 0));
        return {buf, mem};
    }

    void Renderer::draw_pass(VkCommandBuffer cmd, VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, VkDeviceAddress prims_addr, size_t prim_count,
                             const std::array<float, 4> &clear, VkImageLayout old_layout, VkPipelineStageFlags2 src_stage) {
        image_barrier(cmd, image, old_layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, src_stage, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
        VkRenderingAttachmentInfo att{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                      .imageView = view,
                                      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                      .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        std::ranges::copy(clear, att.clearValue.color.float32);
        VkRenderingInfo ri{
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {width, height}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &att};
        vkCmdBeginRendering(cmd, &ri);
        if (prim_count > 0) {
            VkViewport viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
            VkRect2D scissor{{0, 0}, {width, height}};
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_for(format));
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 0, nullptr);
            PushConstants pc{prims_addr, {static_cast<float>(width), static_cast<float>(height)}};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
            vkCmdDraw(cmd, 4, static_cast<uint32_t>(prim_count), 0, 0);
        }
        vkCmdEndRendering(cmd);
    }

    void Renderer::record_renders(VkCommandBuffer cmd, VkDeviceAddress prims_addr, size_t prim_offset) {
        for (auto &r : renders_) {
            if (r.prims.empty()) {
                continue;
            }
            Texture &t = textures_[r.tex];
            const bool fresh = t.layout == VK_IMAGE_LAYOUT_UNDEFINED;
            draw_pass(cmd, t.image, t.view, t.format, t.width, t.height, prims_addr + prim_offset * sizeof(Prim), r.prims.size(), {}, VK_IMAGE_LAYOUT_UNDEFINED,
                      fresh ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT);
            image_barrier(cmd, t.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
            t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            prim_offset += r.prims.size();
            r.prims.clear();
        }
    }

    void Renderer::record_pass(VkCommandBuffer cmd, VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, VkDeviceAddress prims_addr,
                               size_t prim_count, const std::array<float, 4> &clear) {
        record_uploads(cmd);
        record_renders(cmd, prims_addr, prim_count);
        draw_pass(cmd, image, view, format, width, height, prims_addr, prim_count, clear);
    }

    VkResult Renderer::write_prims(Target::Slot &s, std::span<const Prim> prims) {
        size_t total = prims.size();
        for (const auto &r : renders_) {
            total += r.prims.size();
        }
        if (total == 0) {
            return VK_SUCCESS;
        }
        if (total > s.capacity) {
            VkDevice dev = ctx_.device;
            vkDestroyBuffer(dev, s.prims, nullptr);
            vkFreeMemory(dev, s.prims_mem, nullptr);
            s.capacity = std::max<size_t>(256, std::bit_ceil(total));
            std::tie(s.prims, s.prims_mem) =
                create_buffer(s.capacity * sizeof(Prim), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, BufferMem::device_host_write);
            if (auto r = vkMapMemory(dev, s.prims_mem, 0, VK_WHOLE_SIZE, 0, &s.prims_map); r != VK_SUCCESS) {
                return r;
            }
            VkBufferDeviceAddressInfo bai{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s.prims};
            s.prims_addr = vkGetBufferDeviceAddress(dev, &bai);
        }
        auto *dst = static_cast<Prim *>(s.prims_map);
        if (!prims.empty()) {
            std::memcpy(dst, prims.data(), prims.size_bytes());
            dst += prims.size();
        }
        for (const auto &r : renders_) {
            if (!r.prims.empty()) {
                std::memcpy(dst, r.prims.data(), r.prims.size() * sizeof(Prim));
                dst += r.prims.size();
            }
        }
        return VK_SUCCESS;
    }

    void Renderer::draw(Target &t, std::span<const Prim> prims, const std::array<float, 4> &clear, std::function_ref<void()> before_present) {
        VkDevice dev = ctx_.device;
        auto &s = t.slots[t.slot];
        t.slot ^= 1;
        check(vkWaitForFences(dev, 1, &s.fence, VK_TRUE, UINT64_MAX));
        s.serial = 0;
        poll_completed();

        uint32_t index = 0;
        for (int attempt = 0;; ++attempt) {
            if (t.stale) {
                recreate(t);
            }
            VkResult r = vkAcquireNextImageKHR(dev, t.swapchain, UINT64_MAX, s.acquired, VK_NULL_HANDLE, &index);
            if (r == VK_ERROR_OUT_OF_DATE_KHR && attempt < 4) {
                t.stale = true;
                continue;
            }
            check(r);
            if (r == VK_SUBOPTIMAL_KHR) {
                t.stale = true;
            }
            break;
        }
        check(vkResetFences(dev, 1, &s.fence));

        check(write_prims(s, prims));

        VkCommandBuffer cmd = s.cmd;
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(cmd, &bi);
        bool uploaded = !copies_.empty();
        record_pass(cmd, t.images[index], t.views[index], t.format, t.width, t.height, s.prims_addr, prims.size(), clear);
        VkBuffer readback = VK_NULL_HANDLE;
        VkDeviceMemory readback_mem = VK_NULL_HANDLE;
        if (capture_ && capture_target_ == &t) {
            std::tie(readback, readback_mem) = copy_to_host(cmd, t.images[index], t.width, t.height);
            image_barrier(cmd, t.images[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                          VK_PIPELINE_STAGE_2_NONE, 0);
        } else {
            image_barrier(cmd, t.images[index], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
        }
        vkEndCommandBuffer(cmd);

        VkSemaphoreSubmitInfo wait{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = s.acquired, .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT};
        VkSemaphoreSubmitInfo signal{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = t.rendered[index], .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        VkCommandBufferSubmitInfo cbi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
        VkSubmitInfo2 si{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                         .waitSemaphoreInfoCount = 1,
                         .pWaitSemaphoreInfos = &wait,
                         .commandBufferInfoCount = 1,
                         .pCommandBufferInfos = &cbi,
                         .signalSemaphoreInfoCount = 1,
                         .pSignalSemaphoreInfos = &signal};
        check(vkQueueSubmit2(ctx_.queue, 1, &si, s.fence));
        s.serial = ++submitted_;
        if (uploaded) {
            // The staging chunks now belong to this submission; recycle moderately sized chunks once the GPU finishes.
            if (submitted_ == completed_) {
                release_staging_chunks();
            } else {
                for (const auto &st : staging_chunks_) {
                    retired_staging_.push_back({submitted_, st});
                }
                staging_chunks_.clear();
            }
        } else if (!staging_chunks_.empty()) {
            // Every staged texture was destroyed or discarded before draw(); reclaim the unused host buffers now.
            release_staging_chunks();
        }

        before_present();
        VkPresentInfoKHR pi{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                            .waitSemaphoreCount = 1,
                            .pWaitSemaphores = &t.rendered[index],
                            .swapchainCount = 1,
                            .pSwapchains = &t.swapchain,
                            .pImageIndices = &index};
        VkResult r = vkQueuePresentKHR(ctx_.queue, &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
            t.stale = true;
        } else {
            check(r);
        }
        if (readback) {
            check(vkWaitForFences(dev, 1, &s.fence, VK_TRUE, UINT64_MAX));
            void *map;
            check(vkMapMemory(dev, readback_mem, 0, VK_WHOLE_SIZE, 0, &map));
            auto *pixels = static_cast<uint8_t *>(map);
            if (t.format == VK_FORMAT_R8G8B8A8_UNORM) {
                for (size_t i = 0; i < static_cast<size_t>(t.width) * t.height * 4; i += 4) {
                    std::swap(pixels[i], pixels[i + 2]);
                }
            }
            std::exchange(capture_, nullptr)(pixels, t.width, t.height);
            vkUnmapMemory(dev, readback_mem);
            vkDestroyBuffer(dev, readback, nullptr);
            vkFreeMemory(dev, readback_mem, nullptr);
        }
    }

    std::pair<VkBuffer, VkDeviceMemory> Renderer::copy_to_host(VkCommandBuffer cmd, VkImage image, uint32_t width, uint32_t height) {
        auto [readback, memory] = create_buffer(static_cast<VkDeviceSize>(width) * height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BufferMem::host_read);
        image_barrier(cmd, image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy region{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {width, height, 1}};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
        VkMemoryBarrier2 host_mb{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                 .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                 .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                 .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo host_dep{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &host_mb};
        vkCmdPipelineBarrier2(cmd, &host_dep);
        return {readback, memory};
    }

    void Readback::Release::operator()(uint8_t *) const {
        vkUnmapMemory(device, memory);
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }

    Readback Renderer::render_offscreen(uint32_t width, uint32_t height, std::span<const Prim> prims, const std::array<float, 4> &clear) {
        if (!width || !height) {
            return {};
        }
        constexpr VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
        VkDevice dev = ctx_.device;
        Target::Slot slot;
        init_slot(slot, 0);
        std::experimental::scope_exit release_frame([&] {
            release_slot(slot);
        });
        if (write_prims(slot, prims) != VK_SUCCESS) {
            return {};
        }
        const auto target = create_image(width, height, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        std::experimental::scope_exit release_target([&] {
            release_image(target);
        });
        auto cmd = slot.cmd;
        VkCommandBufferBeginInfo bi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        check(vkBeginCommandBuffer(cmd, &bi));
        record_pass(cmd, target.image, target.view, format, width, height, slot.prims_addr, prims.size(), clear);
        auto [readback, memory] = copy_to_host(cmd, target.image, width, height);
        std::experimental::scope_exit release_readback([&] {
            vkDestroyBuffer(dev, readback, nullptr);
            vkFreeMemory(dev, memory, nullptr);
        });
        check(vkEndCommandBuffer(cmd));
        VkCommandBufferSubmitInfo cbi{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
        VkSubmitInfo2 si{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cbi};
        check(vkQueueSubmit2(ctx_.queue, 1, &si, slot.fence));
        check(vkWaitForFences(dev, 1, &slot.fence, VK_TRUE, UINT64_MAX));
        release_staging_chunks();
        poll_completed();
        void *map;
        if (vkMapMemory(dev, memory, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS) {
            return {};
        }
        release_readback.release();
        return {width, height, {static_cast<uint8_t *>(map), {dev, readback, memory}}};
    }

    Renderer::DeviceAlloc Renderer::alloc_device(const VkMemoryRequirements &req) {
        constexpr VkDeviceSize max_block = 8u << 20;
        if (req.size > max_block / 2) {
            return {ctx_.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0, req.size, UINT32_MAX};
        }
        const uint32_t type = ctx_.memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        const VkDeviceSize align = std::max<VkDeviceSize>(req.alignment, 1);
        auto take_from = [&](uint32_t bi) -> std::optional<DeviceAlloc> {
            auto &b = mem_blocks_[bi];
            if (!b.memory || b.type != type) {
                return std::nullopt;
            }
            for (size_t i = 0; i < b.free.size(); ++i) {
                const auto r = b.free[i];
                const VkDeviceSize aligned = (r.offset + align - 1) & ~(align - 1);
                if (aligned < r.offset || aligned + req.size > r.offset + r.size) {
                    continue;
                }
                const VkDeviceSize tail_off = aligned + req.size;
                const VkDeviceSize tail_sz = (r.offset + r.size) - tail_off;
                const VkDeviceSize head_sz = aligned - r.offset;
                if (head_sz > 0 && tail_sz > 0) {
                    b.free[i] = {r.offset, head_sz};
                    b.free.insert(b.free.begin() + static_cast<ptrdiff_t>(i + 1), {tail_off, tail_sz});
                } else if (head_sz > 0) {
                    b.free[i] = {r.offset, head_sz};
                } else if (tail_sz > 0) {
                    b.free[i] = {tail_off, tail_sz};
                } else {
                    b.free.erase(b.free.begin() + static_cast<ptrdiff_t>(i));
                }
                return DeviceAlloc{b.memory, aligned, req.size, bi};
            }
            return std::nullopt;
        };
        for (uint32_t bi = 0; bi < mem_blocks_.size(); ++bi) {
            if (auto a = take_from(bi)) {
                return *a;
            }
        }
        // Start with 2 MiB -> 4 MiB -> 8 MiB blocks so minimal/startup windows don't commit 8 MiB for the 1 MiB atlas.
        size_t active_blocks = 0;
        for (const auto &b : mem_blocks_) {
            if (b.memory) {
                ++active_blocks;
            }
        }
        const VkDeviceSize want_block = active_blocks == 0 ? (2u << 20) : active_blocks == 1 ? (4u << 20) : max_block;
        const VkDeviceSize block_size = std::max(want_block, std::bit_ceil(req.size));
        VkMemoryAllocateInfo ai{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = block_size, .memoryTypeIndex = type};
        VkDeviceMemory mem = VK_NULL_HANDLE;
        check(vkAllocateMemory(ctx_.device, &ai, nullptr, &mem));
        uint32_t slot = UINT32_MAX;
        for (uint32_t bi = 0; bi < mem_blocks_.size(); ++bi) {
            if (!mem_blocks_[bi].memory) {
                slot = bi;
                break;
            }
        }
        if (slot == UINT32_MAX) {
            slot = static_cast<uint32_t>(mem_blocks_.size());
            mem_blocks_.emplace_back();
        }
        mem_blocks_[slot] = {.memory = mem, .type = type, .size = block_size, .free = {{0, block_size}}};
        return *take_from(slot);
    }

    void Renderer::free_device(const DeviceAlloc &a) {
        if (!a.memory) {
            return;
        }
        if (a.block == UINT32_MAX) {
            vkFreeMemory(ctx_.device, a.memory, nullptr);
            return;
        }
        auto &b = mem_blocks_[a.block];
        if (!b.memory) {
            return;
        }
        auto it = std::ranges::lower_bound(b.free, a.offset, {}, &MemBlock::Range::offset);
        it = b.free.insert(it, {a.offset, a.size});
        if (it + 1 != b.free.end() && it->offset + it->size == (it + 1)->offset) {
            it->size += (it + 1)->size;
            b.free.erase(it + 1);
        }
        if (it != b.free.begin() && (it - 1)->offset + (it - 1)->size == it->offset) {
            (it - 1)->size += it->size;
            b.free.erase(it);
        }
        // Release completely empty blocks when another block of the same memory type is still live.
        if (b.free.size() == 1 && b.free[0].offset == 0 && b.free[0].size == b.size) {
            const size_t live_same = static_cast<size_t>(std::ranges::count_if(mem_blocks_, [&](const MemBlock &o) {
                return o.memory && o.type == b.type;
            }));
            if (live_same > 1) {
                vkFreeMemory(ctx_.device, b.memory, nullptr);
                b.memory = VK_NULL_HANDLE;
                b.free.clear();
            }
        }
    }

    Renderer::Texture Renderer::create_image(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage) {
        VkDevice dev = ctx_.device;
        Texture t{.format = format, .width = static_cast<uint16_t>(width), .height = static_cast<uint16_t>(height), .texel = static_cast<uint8_t>(texel_size(format))};
        VkImageCreateInfo ici{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                              .imageType = VK_IMAGE_TYPE_2D,
                              .format = format,
                              .extent = {width, height, 1},
                              .mipLevels = 1,
                              .arrayLayers = 1,
                              .samples = VK_SAMPLE_COUNT_1_BIT,
                              .tiling = VK_IMAGE_TILING_OPTIMAL,
                              .usage = usage};
        check(vkCreateImage(dev, &ici, nullptr, &t.image));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, t.image, &req);
        t.alloc = alloc_device(req);
        check(vkBindImageMemory(dev, t.image, t.alloc.memory, t.alloc.offset));
        VkImageViewCreateInfo vci{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                  .image = t.image,
                                  .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                  .format = format,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        check(vkCreateImageView(dev, &vci, nullptr, &t.view));
        return t;
    }

    void Renderer::release_image(const Texture &t) {
        vkDestroyImageView(ctx_.device, t.view, nullptr);
        vkDestroyImage(ctx_.device, t.image, nullptr);
        free_device(t.alloc);
    }

    TextureId Renderer::allocate_texture(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, bool smooth) {
        VkDevice dev = ctx_.device;
        if (free_slots_.empty()) {
            poll_completed();
        }
        if (free_slots_.empty() && textures_.size() >= max_textures) {
            wait_idle();
        }
        TextureId id;
        if (!free_slots_.empty()) {
            id = free_slots_.back();
            free_slots_.pop_back();
        } else {
            if (textures_.size() >= max_textures) {
                log::error("renderer texture limit ({}) exceeded", max_textures);
                std::abort();
            }
            id = TextureId(textures_.size());
            textures_.emplace_back();
        }
        Texture &t = textures_[id];
        t = create_image(width, height, format, usage);
        VkDescriptorImageInfo dii{smooth ? linear_ : nearest_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet w{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = set_,
                               .dstArrayElement = id,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &dii};
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        return id;
    }

    TextureId Renderer::create_texture(uint32_t width, uint32_t height, VkFormat format, bool smooth) {
        return allocate_texture(width, height, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, smooth);
    }

    TextureId Renderer::create_render_texture(uint32_t width, uint32_t height, VkFormat format) {
        return allocate_texture(width, height, format, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, true);
    }

    std::vector<Prim> &Renderer::render_texture(TextureId tex) {
        ++texture_version_;
        auto it = std::ranges::find(renders_, tex, &Render::tex);
        if (it == renders_.end()) {
            return renders_.emplace_back(tex).prims;
        }
        it->prims.clear();
        return it->prims;
    }

    void Renderer::destroy_staging(const Staging &st) {
        if (st.buffer) {
            vkDestroyBuffer(ctx_.device, st.buffer, nullptr);
            vkFreeMemory(ctx_.device, st.memory, nullptr);
        }
    }

    void Renderer::recycle_staging(Staging st) {
        if (!st.buffer) {
            return;
        }
        if (staging_pool_.size() < 4 && st.size <= (2u << 20)) {
            st.used = 0;
            staging_pool_.push_back(st);
        } else {
            destroy_staging(st);
        }
    }

    void Renderer::release_staging_chunks() {
        for (const auto &st : staging_chunks_) {
            recycle_staging(st);
        }
        staging_chunks_.clear();
    }

    void Renderer::trim() {
        poll_completed();
        for (const auto &st : staging_pool_) {
            destroy_staging(st);
        }
        staging_pool_.clear();
    }

    Renderer::Staging Renderer::acquire_staging(size_t want_bytes) {
        const size_t size = std::max<size_t>(512u << 10, std::bit_ceil(want_bytes));
        for (auto it = staging_pool_.begin(); it != staging_pool_.end(); ++it) {
            if (it->size >= want_bytes && it->size <= size * 2) {
                Staging st = *it;
                staging_pool_.erase(it);
                st.used = 0;
                return st;
            }
        }
        Staging next;
        std::tie(next.buffer, next.memory) = create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        void *map = nullptr;
        check(vkMapMemory(ctx_.device, next.memory, 0, VK_WHOLE_SIZE, 0, &map));
        next.map = static_cast<uint8_t *>(map);
        next.size = size;
        return next;
    }

    void Renderer::upload(TextureId tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void *pixels, uint32_t pitch) {
        if (w == 0 || h == 0) {
            return;
        }
        const Texture &t = textures_[tex];
        const size_t row = static_cast<size_t>(w) * t.texel, bytes = row * h;
        size_t offset = staging_chunks_.empty() ? 0 : ((staging_chunks_.back().used + 15) & ~static_cast<size_t>(15));
        if (staging_chunks_.empty() || offset + bytes > staging_chunks_.back().size) {
            staging_chunks_.push_back(acquire_staging(bytes));
            offset = 0;
        }
        Staging &chunk = staging_chunks_.back();
        const auto *src = static_cast<const uint8_t *>(pixels);
        if (pitch == row) {
            std::memcpy(chunk.map + offset, src, bytes);
        } else {
            for (uint32_t r = 0; r < h; ++r) {
                std::memcpy(chunk.map + offset + r * row, src + static_cast<size_t>(r) * pitch, row);
            }
        }
        chunk.used = offset + bytes;
        copies_.push_back({tex,
                           static_cast<uint32_t>(staging_chunks_.size() - 1),
                           {.bufferOffset = offset,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                            .imageOffset = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0},
                            .imageExtent = {w, h, 1}}});
        ++texture_version_;
    }

    void Renderer::discard_uploads(TextureId tex) {
        const auto removed = std::erase_if(copies_, [tex](const Copy &c) {
            return c.tex == tex;
        });
        if (!removed) {
            return;
        }
        // Until submission, copies are in chunk order. A hidden window may not submit again for hours:
        // one surviving upload must not pin the buffers of all the covers evicted in the meantime.
        uint32_t kept = 0, last = UINT32_MAX;
        for (auto &copy : copies_) {
            if (copy.chunk != last) {
                last = copy.chunk;
                std::swap(staging_chunks_[kept++], staging_chunks_[last]);
            }
            copy.chunk = kept - 1;
        }
        while (staging_chunks_.size() > kept) {
            recycle_staging(staging_chunks_.back());
            staging_chunks_.pop_back();
        }
    }

    void Renderer::record_uploads(VkCommandBuffer cmd) {
        if (copies_.empty()) {
            return;
        }
        if (!std::ranges::is_sorted(copies_, {}, &Copy::tex)) {
            std::ranges::stable_sort(copies_, {}, &Copy::tex);
        }

        // Batch all pre-copy layout transitions into a single pipeline barrier.
        upload_barriers_.clear();
        for (size_t i = 0; i < copies_.size();) {
            const TextureId id = copies_[i].tex;
            while (i < copies_.size() && copies_[i].tex == id) {
                ++i;
            }
            const Texture &t = textures_[id];
            const bool fresh = t.layout == VK_IMAGE_LAYOUT_UNDEFINED;
            upload_barriers_.push_back({.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                        .srcStageMask = fresh ? VK_PIPELINE_STAGE_2_NONE : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                        .srcAccessMask = 0,
                                        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                        .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        .oldLayout = t.layout,
                                        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                        .image = t.image,
                                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}});
        }
        VkDependencyInfo pre_dep{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = static_cast<uint32_t>(upload_barriers_.size()), .pImageMemoryBarriers = upload_barriers_.data()};
        vkCmdPipelineBarrier2(cmd, &pre_dep);

        for (size_t i = 0; i < copies_.size();) {
            const TextureId id = copies_[i].tex;
            const uint32_t chunk = copies_[i].chunk;
            upload_regions_.clear();
            while (i < copies_.size() && copies_[i].tex == id && copies_[i].chunk == chunk) {
                upload_regions_.push_back(copies_[i++].region);
            }
            Texture &t = textures_[id];
            vkCmdCopyBufferToImage(cmd, staging_chunks_[chunk].buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(upload_regions_.size()),
                                   upload_regions_.data());
            t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }

        // Batch all post-copy transitions to SHADER_READ_ONLY_OPTIMAL into a second barrier.
        for (auto &b : upload_barriers_) {
            b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
            b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        }
        VkDependencyInfo post_dep{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = static_cast<uint32_t>(upload_barriers_.size()), .pImageMemoryBarriers = upload_barriers_.data()};
        vkCmdPipelineBarrier2(cmd, &post_dep);
        copies_.clear();
    }

    void Renderer::destroy_texture(TextureId id) {
        Texture t = textures_[id];
        discard_uploads(id);
        std::erase_if(renders_, [id](const Render &r) {
            return r.tex == id;
        });
        textures_[id] = {};
        if (submitted_ == completed_) {
            release_image(t);
            free_slots_.push_back(id);
        } else {
            retired_textures_.push_back({submitted_, t, id});
        }
    }

    void Renderer::poll_completed() {
        uint64_t min_pending = UINT64_MAX;
        for (const auto &t : targets_) {
            for (auto &s : t->slots) {
                if (s.serial == 0) {
                    continue;
                }
                if (vkGetFenceStatus(ctx_.device, s.fence) == VK_SUCCESS) {
                    s.serial = 0;
                } else {
                    min_pending = std::min(min_pending, s.serial);
                }
            }
        }
        completed_ = min_pending == UINT64_MAX ? submitted_ : std::max(completed_, min_pending - 1);
        std::erase_if(retired_staging_, [this](const RetiredStaging &r) {
            if (r.serial > completed_) {
                return false;
            }
            recycle_staging(r.staging);
            return true;
        });
        std::erase_if(retired_textures_, [this](const RetiredTexture &r) {
            if (r.serial > completed_) {
                return false;
            }
            release_image(r.texture);
            free_slots_.push_back(r.id);
            return true;
        });
    }

} // namespace lyren::gfx
