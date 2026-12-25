#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "gfx/context.hpp"
#include "gfx/image.hpp"

namespace lyren::gfx {

    enum class Kind : uint32_t {
        rect = 0,
        shadow = 1,
        glyph = 2,
        image = 3,
        arc = 4,
        wave = 5
    };
    enum Flag : uint32_t {
        flag_gradient = 1,
        flag_cutout = 2,
        flag_hgradient = 4,
        flag_shimmer = 8,
        flag_outline = 16
    };

    // One instanced quad; layout matches shaders/prim.glsl. Coordinates are buffer pixels, colours premultiplied.
    // Vertex-stage fields (rect, clip, uv, info) sit in the first 64-byte cache line.
    struct alignas(16) Prim {
        std::array<float, 4> rect;
        std::array<float, 4> clip;
        std::array<float, 4> uv;      // texture coordinates; wave: x played width, optional yz [from, to) sub-span
        std::array<uint32_t, 4> info; // kind, texture, flags, clip feather (bytes: e3m5 ft, unorm8 ot/ft, e3m5 fb, unorm8 ob/fb)
        std::array<float, 4> color;
        std::array<float, 4> color2;
        std::array<float, 4> radii; // wave: the pluck, as its position from the left, its height and its width
        // rect: border width (or with flag_shimmer: xy axis / half-width, z centre / half-width), w angle;
        // shadow: _, sigma, _, angle; image: _, _, _, angle (clockwise radians about centre);
        // arc: thickness, start, sweep (radians, clockwise from 12 o'clock);
        // wave: thickness, amplitude, wavelength, phase; glyph: wipe x and half its width with flag_gradient, outline width with flag_outline
        std::array<float, 4> params;
    };
    static_assert(sizeof(Prim) == 128);
    static_assert(alignof(Prim) == 16);

    using TextureId = uint32_t;

    // An offscreen RGBA8 transfer buffer. Its mapping can move to an encoder once the GPU fence has signalled.
    struct Readback {
        struct Release {
            VkDevice device;
            VkBuffer buffer;
            VkDeviceMemory memory;
            void operator()(uint8_t *) const;
        };
        uint32_t w = 0, h = 0;
        std::unique_ptr<uint8_t[], Release> data;

        std::span<uint8_t> pixels() const {
            return {data.get(), data ? static_cast<size_t>(w) * h * 4 : 0};
        }
    };

    // Swapchain for one wl_surface plus its per-frame resources.
    struct Target {
        struct Slot {
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            VkSemaphore acquired = VK_NULL_HANDLE;
            VkBuffer prims = VK_NULL_HANDLE;
            VkDeviceMemory prims_mem = VK_NULL_HANDLE;
            void *prims_map = nullptr;
            VkDeviceAddress prims_addr = 0;
            size_t capacity = 0;
            uint64_t serial = 0;
        };
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        uint32_t width = 0, height = 0;
        uint32_t want_width = 0, want_height = 0;
        std::vector<VkImage> images;
        std::vector<VkImageView> views;
        std::vector<VkSemaphore> rendered;
        std::array<Slot, 2> slots;
        int slot = 0;
        bool stale = true;
    };

    class Renderer {
    public:
        explicit Renderer(Context &ctx);
        ~Renderer();
        Renderer(const Renderer &) = delete;
        Renderer &operator=(const Renderer &) = delete;

        Target *create_target(wl_display *display, wl_surface *surface);
        void destroy_target(Target *t);
        // Takes effect at the next draw.
        void resize(Target &t, uint32_t width, uint32_t height);
        // Renders and presents. before_present runs between submit and present (the present commits the surface).
        void draw(Target &t, std::span<const Prim> prims, const std::array<float, 4> &clear, std::function_ref<void()> before_present);
        // Renders primitives into an offscreen premultiplied RGBA8 image.
        Readback render_offscreen(uint32_t width, uint32_t height, std::span<const Prim> prims, const std::array<float, 4> &clear = {});

        // Bindless textures. Uploads and offscreen sub-passes are queued now and run at the start of the next draw.
        TextureId create_texture(uint32_t width, uint32_t height, VkFormat format, bool smooth);
        TextureId create_render_texture(uint32_t width, uint32_t height, VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT);
        void upload(TextureId tex, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void *pixels, uint32_t pitch);
        // The queue owns the primitives through submission. Reuse each render texture's storage on later frames.
        std::vector<Prim> &render_texture(TextureId tex);
        // Drops pending staged uploads for tex before a draw (used when resetting an atlas sheet mid-frame).
        void discard_uploads(TextureId tex);
        void destroy_texture(TextureId tex);
        uint64_t texture_version() const {
            return texture_version_;
        }

        void wait_idle();
        // Releases idle pooled host staging buffers (called when UI is idle or hidden to tray).
        void trim();

        // The next draw of t also reads the image back and hands fn premultiplied BGRA rows, tightly packed.
        void capture_next(const Target &t, std::move_only_function<void(uint8_t *bgra, uint32_t width, uint32_t height)> fn) {
            capture_target_ = &t;
            capture_ = std::move(fn);
        }

    private:
        struct DeviceAlloc {
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkDeviceSize offset = 0;
            VkDeviceSize size = 0;
            uint32_t block = UINT32_MAX; // UINT32_MAX = dedicated allocation
        };
        struct MemBlock {
            struct Range {
                VkDeviceSize offset = 0, size = 0;
            };
            VkDeviceMemory memory = VK_NULL_HANDLE;
            uint32_t type = 0;
            VkDeviceSize size = 0;
            std::vector<Range> free;
        };
        struct Texture {
            VkImage image = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            DeviceAlloc alloc;
            VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkFormat format = VK_FORMAT_UNDEFINED;
            uint16_t width = 0, height = 0;
            uint8_t texel = 1;
        };
        static_assert(sizeof(Texture) == 64);
        struct Render {
            TextureId tex;
            std::vector<Prim> prims;
        };
        struct Copy {
            TextureId tex;
            uint32_t chunk;
            VkBufferImageCopy region;
        };
        struct Staging {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            uint8_t *map = nullptr;
            size_t size = 0, used = 0;
        };
        enum class BufferMem : uint8_t {
            host_write,
            device_host_write,
            host_read
        };
        struct RetiredStaging {
            uint64_t serial;
            Staging staging;
        };
        struct RetiredTexture {
            uint64_t serial;
            Texture texture;
            TextureId id;
        };

        void recreate(Target &t);
        void release_swapchain(Target &t);
        void init_slot(Target::Slot &s, VkFenceCreateFlags flags);
        void release_slot(const Target::Slot &s);
        VkResult write_prims(Target::Slot &s, std::span<const Prim> prims);
        DeviceAlloc alloc_device(const VkMemoryRequirements &req);
        void free_device(const DeviceAlloc &a);
        Texture create_image(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage);
        void release_image(const Texture &t);
        std::pair<VkBuffer, VkDeviceMemory> copy_to_host(VkCommandBuffer cmd, VkImage image, uint32_t width, uint32_t height);
        std::pair<VkBuffer, VkDeviceMemory> create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, BufferMem mem = BufferMem::host_write);
        TextureId allocate_texture(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, bool smooth);
        void draw_pass(VkCommandBuffer cmd, VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, VkDeviceAddress prims_addr, size_t prim_count,
                       const std::array<float, 4> &clear, VkImageLayout old_layout = VK_IMAGE_LAYOUT_UNDEFINED,
                       VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
        void record_pass(VkCommandBuffer cmd, VkImage image, VkImageView view, VkFormat format, uint32_t width, uint32_t height, VkDeviceAddress prims_addr, size_t prim_count,
                         const std::array<float, 4> &clear);
        void record_renders(VkCommandBuffer cmd, VkDeviceAddress prims_addr, size_t prim_offset);
        void record_uploads(VkCommandBuffer cmd);
        Staging acquire_staging(size_t want_bytes);
        void destroy_staging(const Staging &st);
        void recycle_staging(Staging st);
        void release_staging_chunks();
        void mark_all_completed();
        void poll_completed();
        VkPipeline pipeline_for(VkFormat format);

        Context &ctx_;
        VkCommandPool pool_ = VK_NULL_HANDLE;
        VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
        VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
        VkDescriptorSet set_ = VK_NULL_HANDLE;
        VkPipelineLayout layout_ = VK_NULL_HANDLE;
        VkSampler nearest_ = VK_NULL_HANDLE, linear_ = VK_NULL_HANDLE;
        std::vector<std::pair<VkFormat, VkPipeline>> pipelines_;
        std::vector<std::unique_ptr<Target>> targets_;

        std::vector<MemBlock> mem_blocks_;
        std::vector<Texture> textures_;
        std::vector<TextureId> free_slots_;
        uint64_t texture_version_ = 0;
        std::vector<Copy> copies_;
        std::vector<Render> renders_;
        std::vector<VkBufferImageCopy> upload_regions_;
        std::vector<VkImageMemoryBarrier2> upload_barriers_;
        std::vector<Staging> staging_chunks_;
        std::vector<Staging> staging_pool_;
        std::vector<RetiredStaging> retired_staging_;
        std::vector<RetiredTexture> retired_textures_;
        uint64_t submitted_ = 0, completed_ = 0;
        std::move_only_function<void(uint8_t *, uint32_t, uint32_t)> capture_;
        const Target *capture_target_ = nullptr;
    };

} // namespace lyren::gfx
