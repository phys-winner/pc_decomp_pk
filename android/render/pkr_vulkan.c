/* Vulkan 1.0 backend of the native renderer (1.0 core plus the surface and swapchain extensions;
 * SPIR-V 1.0; the instance asks for 1.1 only where it exists). It mirrors pkr_gles.c: the same
 * programs (the build-time shader library: the game's shaders and the
 * fixed-function shaders as SPIR-V, variants as specialization constants;
 * a mod's shaders, translated on the device, compiled by glslang once),
 * the same top-down storage (vpFlip = -1),
 * D3D9 half-pixel offset and component swizzles, so both backends draw the
 * same picture. Vulkan's depth range and framebuffer origin already match
 * Direct3D's: shaders keep z, and the present pass needs no flip.
 *
 * Recording runs on the game's render thread. Each frame records two command
 * buffers: `pre` (uploads and layout changes of resources the frame has not
 * touched yet; it executes first) and `main` (render passes in draw order).
 * Render passes begin lazily; a full clear as the first operation becomes the
 * pass's CLEAR load, which tilers resolve without reading memory. Streaming
 * data (uniforms, staging) lives in persistently mapped rings whose chunks
 * remember the submission serial that used them last. */
#define VK_USE_PLATFORM_ANDROID_KHR 1
#define VK_NO_PROTOTYPES 1
#include "pkr_internal.h"
#include "pkr_shaderlib.h"
#include "pkr_spec.h"
#include "pkr_vk_swapchain.h"
#include "../host/host.h"
#include <vulkan/vulkan.h>
#include "pkr_vkdriver.h"
#include "../launcher/native/replacements/vulkan_driver.h"
#include <android/native_window.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

extern void *void_android_window_acquire(uint32_t *serial, int wait);
extern void void_android_window_release(void *snapshot);
extern void *void_android_window_current(uint32_t *serial, int wait);
extern void void_android_window_ack(uint32_t serial);
extern int pkr_trace_frame;

#define LOGVK(...) void_log("[pkr-vk] " __VA_ARGS__)

/* Every Vulkan function the backend calls, resolved from the selected driver (pkr_vkdriver.c:
 * the system loader, Turnip, PanVK or the player's own): the library does not link libvulkan.so.
 * The pointers carry the functions' own names, so the call sites read as plain Vulkan. All of
 * them are Vulkan 1.0 core, VK_KHR_surface, VK_KHR_android_surface or VK_KHR_swapchain. */
#define PKR_VK_GLOBAL(X) X(vkCreateInstance)
#define PKR_VK_INSTANCE(X)     X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)     X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceQueueFamilyProperties)     X(vkGetPhysicalDeviceFormatProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice)     X(vkGetDeviceProcAddr) X(vkCreateAndroidSurfaceKHR) X(vkDestroySurfaceKHR)     X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR)     X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR)
#define PKR_VK_DEVICE(X)     X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueSubmit) X(vkQueuePresentKHR)     X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory)     X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory)     X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory)     X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateSampler) X(vkDestroySampler)     X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineCache) X(vkGetPipelineCacheData)     X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout)     X(vkCreateDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets)     X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer)     X(vkCreateCommandPool) X(vkResetCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)     X(vkCreateFence) X(vkResetFences) X(vkGetFenceStatus) X(vkWaitForFences) X(vkCreateSemaphore) X(vkDestroySemaphore)     X(vkCreateQueryPool) X(vkGetQueryPoolResults)     X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR)     X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets)     X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed)     X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdSetBlendConstants) X(vkCmdSetStencilReference)     X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdPushConstants) X(vkCmdClearAttachments)     X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) X(vkCmdBlitImage)     X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkCmdResetQueryPool) X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage)
#define PKR_VK_DECLARE(name) static PFN_##name name;
PKR_VK_GLOBAL(PKR_VK_DECLARE)
PKR_VK_INSTANCE(PKR_VK_DECLARE)
PKR_VK_DEVICE(PKR_VK_DECLARE)
#undef PKR_VK_DECLARE
#define FRAMES 2
/* One slot's occlusion queries. A new pool leaves every index unavailable. */
enum { PKR_QUERY_SLICE = 1024 };

/* ---------------------------------------------------------------- memory */
typedef struct vk_mem { VkDeviceMemory mem; VkDeviceSize offset, size; int block; uint8_t *map; } vk_mem;

typedef struct vk_block {
    VkDeviceMemory mem;
    VkDeviceSize size;
    uint32_t type;
    int linear, dedicated, live;
    uint8_t *map;
    VkDeviceSize *free_off, *free_size;
    uint32_t free_count, free_cap;
} vk_block;

/* ---------------------------------------------------------------- objects */
typedef struct vk_tex {
    VkImage image;
    vk_mem mem;
    VkImageView view;             /* sampled: all levels/layers, with the format's swizzle */
    VkImageView att[6];           /* attachment views: level 0, one per face */
    VkFormat format;
    int kind, depth, compressed, render_target, is_bb;
    uint32_t width, height, layers, levels, depth3d, samples;
    VkImageLayout layout;         /* all subresources at pass boundaries (the pass restores it) */
    uint32_t used;                /* serial of the main command buffer that last used it */
} vk_tex;

typedef struct vk_buf_version { VkBuffer buf; vk_mem mem; uint32_t used; } vk_buf_version;
typedef struct vk_buf {
    vk_buf_version v[16];
    int count, cur;
    uint32_t size;
    VkBufferUsageFlags usage;
} vk_buf;

/* A stage variant: a library program (shared module) with its constants. */
typedef struct vk_module {
    int pixel;
    uint32_t shader_id, ff_hash;
    uint64_t variant;             /* the constants of a game shader (decoding, alpha test, fog) */
    uint8_t ff[96];
    VkShaderModule module;        /* owned by the library cache, not by the variant */
    uint32_t uid;
    uint32_t inputs;              /* vertex input locations the stage declares */
    uint32_t samplers;            /* descriptor bindings (4..23) of samplers it declares */
    uint64_t sampler_types;       /* 2 bits per binding: 0 2D, 1 cube, 2 3D */
    pkr_shader *shader;
    uint32_t spec_count;          /* specialization constants */
    VkSpecializationMapEntry spec_map[112];
    int32_t spec_data[112];
    struct vk_module *next;
} vk_module;

typedef struct vk_pipe_key {
    uint32_t vs_uid, ps_uid;
    uint32_t cfmt, dfmt, samples;
    uint8_t topology, cull, ztest, zwrite, zfunc, stencil, sfail, szfail, spass, sfunc;
    uint8_t blend, src, dst, op, wmask, nattr, has_color, has_depth;
    struct { uint8_t loc, binding, format; uint8_t pad; uint16_t offset; uint16_t pad2; } attr[16];
    uint16_t stride[9];
    uint16_t bindings;            /* bit per used binding */
} vk_pipe_key;

typedef struct vk_pipe { vk_pipe_key key; uint32_t hash; VkPipeline pipe; struct vk_pipe *next; } vk_pipe;

/* Failure records are separate from the successful object caches. */
typedef struct vk_retry {
    int kind;
    uint32_t size, frame, attempts;
    uint8_t key[sizeof(vk_pipe_key)];
    struct vk_retry *next;
} vk_retry;

enum { RETRY_LIBRARY, RETRY_BUILTIN, RETRY_FF, RETRY_PIPE };
enum { FF_PIXEL_MODULES = 6561 }; /* 3^8: one dimension for each sampler. */

typedef struct vk_rp_key {
    VkFormat cfmt, dfmt;
    uint32_t samples;
    uint8_t cload, dload;         /* VkAttachmentLoadOp */
    VkImageLayout cinit, cfinal, dinit, dfinal;
} vk_rp_key;

typedef struct vk_query { uint32_t index, serial; int active, split; } vk_query;

typedef struct vk_deferred {
    uint32_t serial;
    int kind;                     /* 0 image+views, 1 buffer, 2 memory range, 3 framebuffer */
    VkImage image; VkImageView views[7]; VkBuffer buffer; VkFramebuffer fb;
    vk_mem mem;
} vk_deferred;

typedef struct vk_ring {
    VkBuffer buf;
    vk_mem mem;
    uint32_t size, chunk, chunks, used, cur;
    uint32_t chunk_serial[64];
} vk_ring;

typedef struct vk_descriptor_pool {
    VkDescriptorPool handle;
    uint32_t sets_left, samplers_left;
} vk_descriptor_pool;

typedef struct vk_slot {
    VkCommandPool pool;
    VkCommandBuffer pre, main;
    VkFence fence;
    VkSemaphore acquire;
    vk_descriptor_pool *dpools;
    int dpool_count, dpool_cur, dpool_capacity;
    uint32_t serial;              /* the serial its fence signals */
    int submitted;
    vk_tex gamma_lut;
    uint32_t gamma_generation;
} vk_slot;

typedef struct vk_target {
    vk_tex *color, *depth;
    uint32_t face;
    uint32_t w, h;
} vk_target;

typedef struct vk_state {
    int ready;
    VkInstance instance;
    VkPhysicalDevice phys;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties memprops;
    VkDevice dev;
    VkQueue queue;
    uint32_t queue_family;
    VkFormat depth_format;
    int has_aniso, has_bc, has_etc2, has_astc;
    int driver;                   /* PKR_VK_*: the driver this device belongs to */
    uint32_t instance_version;
    char driver_text[520];
    float max_aniso;
    uint32_t ubo_align;
    /* memory */
    vk_block *blocks; int block_count, block_cap;
    /* window */
    ANativeWindow *window;
    uint32_t window_serial;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkResult sc_result;           /* the last surface/swapchain creation's failure (VK_SUCCESS: none) */
    const char *sc_failed;        /* which call */
    VkFormat sc_format;
    VkExtent2D sc_extent;
    VkSurfaceTransformFlagBitsKHR sc_transform;
    uint32_t sc_count;
    VkImage sc_images[PKR_VK_MAX_IMAGES];
    VkImageView sc_views[PKR_VK_MAX_IMAGES];
    VkFramebuffer sc_fbs[PKR_VK_MAX_IMAGES];
    VkSemaphore sc_done[PKR_VK_MAX_IMAGES];
    int sc_dirty, sc_present_mode_fifo, sc_present_unlimited;
    uint32_t win_w, win_h;
    /* frames */
    vk_slot slots[FRAMES];
    int cur;
    uint32_t serial, completed;
    /* rings */
    vk_ring uniforms, staging;
    /* back buffer */
    vk_tex bb, bb_depth;
    uint32_t bb_w, bb_h;
    vk_tex ui, ui_depth;          /* the interface buffer at the logical size (render scale < 100%) */
    vk_tex fsr_mid[2], fsr_out;   /* EASU outputs (world, interface hop) and the interface hop's result */
    VkPipeline fsr_pipe[2];
    VkPipelineLayout fsr_layout;
    int fsr_state;                /* 0 untried, 1 ready, -1 failed */
    vk_tex hit_history[2][2];     /* scene/interface, then ping-pong slot */
    VkDescriptorSetLayout hit_dsl;
    VkPipelineLayout hit_layout;
    VkPipeline hit_reduce, hit_blend[2];  /* blend pass without/with depth */
    VkSampler hit_sampler;
    int hit_state;
    int depth_blit;               /* the depth format supports scaled blits */
    /* pass state */
    int pass_active;
    vk_target pass;               /* the attachments of the active pass */
    VkRenderPass pass_rp;
    VkFramebuffer pass_fb;
    float target_scale;
    /* caches */
    struct { vk_rp_key key; VkRenderPass rp; } rps[64];
    int rp_count;
    struct { VkImageView color, depth; uint32_t w, h; VkRenderPass rp; VkFramebuffer fb; } fbs[128];
    int fb_count;
    vk_module *modules[256];
    uint32_t next_uid;
    vk_pipe *pipes[1024];
    vk_retry *failures;
    VkShaderModule ff_pixel_modules[FF_PIXEL_MODULES];
    int pipe_count, pipes_new;
    VkPipelineCache pcache;
    struct { uint64_t key; VkSampler s; } samplers[256];
    int sampler_count;
    VkDescriptorSetLayout dsl, present_dsl;
    VkPipelineLayout layout, present_layout;
    VkPipeline present_pipe;
    VkDescriptorSetLayout gamma_dsl;
    VkPipelineLayout gamma_layout;
    VkPipeline gamma_pipe;
    VkRenderPass present_rp;
    VkFormat present_format;
    VkSampler present_sampler, gamma_sampler;
    vk_tex dummy[3];              /* black 2D, cube, 3D */
    VkBuffer default_vb; vk_mem default_vb_mem;
    VkQueryPool qpool;
    uint32_t qnext[FRAMES];
    /* per command buffer bound state */
    VkPipeline cur_pipe;
    VkDescriptorSet cur_set;
    uint64_t cur_set_sig;
    VkBuffer cur_vb[9]; VkDeviceSize cur_vb_off[9];
    VkBuffer cur_ib; VkIndexType cur_ib_type;
    VkViewport cur_vp; VkRect2D cur_sc; uint32_t cur_ref, cur_cmask, cur_wmask, cur_blend;
    int dyn_valid;
    /* deferred destruction */
    vk_deferred *deferred; int deferred_count, deferred_cap;
    /* readback */
    VkBuffer rb_buf; vk_mem rb_mem; uint32_t rb_size;
    char cache_dir[1024];
    int turnip_draw_order;
    unsigned turnip_scene_draws;
    int log_draw_errors;
    uint32_t vtype_float;         /* D3DDECLTYPEs with a vertex format (integers via UNORM/SNORM) */
    VkShaderModule builtin_modules[PKR_BUILTIN_COUNT];
} vk_state;

static vk_state V;

static void check(VkResult r, const char *what)
{
    if (r == VK_ERROR_DEVICE_LOST) {
        /* the device cannot be used again: the launcher's renderer failure, the game ends (renderer_failure.h) */
        char reason[160];
        snprintf(reason, sizeof reason, "%s: VK_ERROR_DEVICE_LOST (-4)", what);
        pkr_renderer_lost(reason);
    }
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 60) LOGVK("%s failed: %d", what, (int)r);
    }
}

/* =============================================================== memory */
static int find_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < V.memprops.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (V.memprops.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static void block_free_insert(vk_block *b, VkDeviceSize off, VkDeviceSize size)
{
    if (!size) return;
    uint32_t i = 0;
    while (i < b->free_count && b->free_off[i] < off) ++i;
    /* merge with the previous and the next range */
    int merged_prev = i > 0 && b->free_off[i - 1] + b->free_size[i - 1] == off;
    int merged_next = i < b->free_count && off + size == b->free_off[i];
    if (merged_prev && merged_next) {
        b->free_size[i - 1] += size + b->free_size[i];
        memmove(b->free_off + i, b->free_off + i + 1, (b->free_count - i - 1) * sizeof *b->free_off);
        memmove(b->free_size + i, b->free_size + i + 1, (b->free_count - i - 1) * sizeof *b->free_size);
        --b->free_count;
    } else if (merged_prev) b->free_size[i - 1] += size;
    else if (merged_next) { b->free_off[i] = off; b->free_size[i] += size; }
    else {
        if (b->free_count == b->free_cap) {
            b->free_cap = b->free_cap ? b->free_cap * 2 : 16;
            b->free_off = (VkDeviceSize *)realloc(b->free_off, b->free_cap * sizeof *b->free_off);
            b->free_size = (VkDeviceSize *)realloc(b->free_size, b->free_cap * sizeof *b->free_size);
        }
        memmove(b->free_off + i + 1, b->free_off + i, (b->free_count - i) * sizeof *b->free_off);
        memmove(b->free_size + i + 1, b->free_size + i, (b->free_count - i) * sizeof *b->free_size);
        b->free_off[i] = off; b->free_size[i] = size;
        ++b->free_count;
    }
}

static int block_take(vk_block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
    for (uint32_t i = 0; i < b->free_count; ++i) {
        VkDeviceSize off = b->free_off[i], fsize = b->free_size[i];
        VkDeviceSize at = (off + align - 1) / align * align;
        if (at + size > off + fsize) continue;
        VkDeviceSize tail = off + fsize - (at + size);
        /* the range becomes [off, at) and [at + size, end) */
        if (at > off) {
            b->free_size[i] = at - off;
            if (tail) block_free_insert(b, at + size, tail);
        } else if (tail) { b->free_off[i] = at + size; b->free_size[i] = tail; }
        else {
            memmove(b->free_off + i, b->free_off + i + 1, (b->free_count - i - 1) * sizeof *b->free_off);
            memmove(b->free_size + i, b->free_size + i + 1, (b->free_count - i - 1) * sizeof *b->free_size);
            --b->free_count;
        }
        *out = at;
        return 1;
    }
    return 0;
}

static int mem_alloc(const VkMemoryRequirements *req, VkMemoryPropertyFlags want, int linear, vk_mem *out)
{
    memset(out, 0, sizeof *out);
    int type = find_type(req->memoryTypeBits, want);
    if (type < 0 && (want & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        type = find_type(req->memoryTypeBits, want & ~VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) { LOGVK("no memory type for bits %X flags %X", req->memoryTypeBits, want); return 0; }
    int host = (V.memprops.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    VkDeviceSize block_size = linear ? (16u << 20) : (64u << 20);
    int dedicated = req->size > block_size / 2;
    if (!dedicated) {
        for (int i = 0; i < V.block_count; ++i) {
            vk_block *b = &V.blocks[i];
            if (!b->live || b->dedicated || b->type != (uint32_t)type || b->linear != linear) continue;
            VkDeviceSize at;
            if (block_take(b, req->size, req->alignment ? req->alignment : 1, &at)) {
                out->mem = b->mem; out->offset = at; out->size = req->size; out->block = i;
                out->map = b->map ? b->map + at : NULL;
                return 1;
            }
        }
    }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = dedicated ? req->size : block_size;
    ai.memoryTypeIndex = (uint32_t)type;
    VkDeviceMemory mem;
    VkResult r = vkAllocateMemory(V.dev, &ai, NULL, &mem);
    if (r != VK_SUCCESS) { LOGVK("vkAllocateMemory %llu bytes type %d failed: %d", (unsigned long long)ai.allocationSize, type, (int)r); return 0; }
    int index = -1;
    for (int i = 0; i < V.block_count; ++i) if (!V.blocks[i].live) { index = i; break; }
    if (index < 0) {
        if (V.block_count == V.block_cap) {
            V.block_cap = V.block_cap ? V.block_cap * 2 : 64;
            V.blocks = (vk_block *)realloc(V.blocks, (size_t)V.block_cap * sizeof *V.blocks);
        }
        index = V.block_count++;
    }
    vk_block *b = &V.blocks[index];
    memset(b, 0, sizeof *b);
    b->mem = mem; b->size = ai.allocationSize; b->type = (uint32_t)type; b->linear = linear;
    b->dedicated = dedicated; b->live = 1;
    if (host) {
        void *p = NULL;
        check(vkMapMemory(V.dev, mem, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory");
        b->map = (uint8_t *)p;
    }
    if (dedicated) {
        out->mem = mem; out->offset = 0; out->size = req->size; out->block = index; out->map = b->map;
        return 1;
    }
    block_free_insert(b, 0, b->size);
    VkDeviceSize at;
    block_take(b, req->size, req->alignment ? req->alignment : 1, &at);
    out->mem = mem; out->offset = at; out->size = req->size; out->block = index;
    out->map = b->map ? b->map + at : NULL;
    return 1;
}

static void mem_free_now(vk_mem *m)
{
    if (!m->mem) return;
    vk_block *b = &V.blocks[m->block];
    if (b->dedicated) {
        vkFreeMemory(V.dev, b->mem, NULL);
        free(b->free_off); free(b->free_size);
        memset(b, 0, sizeof *b);
    } else block_free_insert(b, m->offset, m->size);
    memset(m, 0, sizeof *m);
}

/* ============================================================ deferred */
static vk_deferred *defer_new(void)
{
    if (V.deferred_count == V.deferred_cap) {
        V.deferred_cap = V.deferred_cap ? V.deferred_cap * 2 : 256;
        V.deferred = (vk_deferred *)realloc(V.deferred, (size_t)V.deferred_cap * sizeof *V.deferred);
    }
    vk_deferred *e = &V.deferred[V.deferred_count++];
    memset(e, 0, sizeof *e);
    e->serial = V.serial;
    return e;
}

static void deferred_destroy(vk_deferred *e)
{
    for (int k = 0; k < 7; ++k) if (e->views[k]) vkDestroyImageView(V.dev, e->views[k], NULL);
    if (e->fb) vkDestroyFramebuffer(V.dev, e->fb, NULL);
    if (e->image) vkDestroyImage(V.dev, e->image, NULL);
    if (e->buffer) vkDestroyBuffer(V.dev, e->buffer, NULL);
    mem_free_now(&e->mem);
}

static void deferred_run(int all)
{
    int w = 0;
    for (int i = 0; i < V.deferred_count; ++i) {
        vk_deferred *e = &V.deferred[i];
        if (!all && e->serial > V.completed) { V.deferred[w++] = *e; continue; }
        deferred_destroy(e);
    }
    V.deferred_count = w;
}

/* ============================================================== frames */
static void reset_bound_state(void)
{
    V.cur_pipe = VK_NULL_HANDLE;
    V.cur_set = VK_NULL_HANDLE;
    V.cur_set_sig = 0;
    memset(V.cur_vb, 0, sizeof V.cur_vb);
    V.cur_ib = VK_NULL_HANDLE;
    V.dyn_valid = 0;
}

static VkCommandBuffer pre_cb(void) { return V.slots[V.cur].pre; }
static VkCommandBuffer main_cb(void) { return V.slots[V.cur].main; }

/* PKR_QUERY_SPAN_BEGIN */
/* `used[slot]` is how many of that slot's queries the next begin must reset:
   the whole slice after the pool is created or replaced, then only the
   indices that slot began. No pool clears the counts. A zero count must not
   become a vkCmdResetQueryPool (queryCount 0 is invalid). */
static void query_pool_arm(uint32_t *used, int slots, int have_pool)
{
    uint32_t count = have_pool ? (uint32_t)PKR_QUERY_SLICE : 0u;
    for (int i = 0; i < slots; ++i) used[i] = count;
}

static uint32_t query_slot_reset(uint32_t *used, int slot, uint32_t *first)
{
    uint32_t count = used[slot];
    *first = (uint32_t)slot * (uint32_t)PKR_QUERY_SLICE;
    used[slot] = 0;
    return count;
}

/* A failed vkCreateQueryPool leaves a null handle. Begin must not record
   against it, and a serial left by an older pool must not wait on completed. */
static int query_begin_ok(int have_pool, uint32_t used)
{
    return have_pool && used < (uint32_t)PKR_QUERY_SLICE;
}

static void query_clear_stale(uint32_t *serial, int *active)
{
    *serial = 0u;
    *active = 0;
}

static int query_result_no_pool(uint32_t *serial, int *active, int *visible)
{
    query_clear_stale(serial, active);
    *visible = 1;
    return 1;
}
/* PKR_QUERY_SPAN_END */

static void slot_begin(void)
{
    vk_slot *s = &V.slots[V.cur];
    check(vkResetCommandPool(V.dev, s->pool, 0), "vkResetCommandPool");
    for (int i = 0; i < s->dpool_count; ++i) {
        check(vkResetDescriptorPool(V.dev, s->dpools[i].handle, 0), "vkResetDescriptorPool");
        s->dpools[i].sets_left = 1024; s->dpools[i].samplers_left = 8192;
    }
    s->dpool_cur = 0;
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(s->pre, &bi);
    vkBeginCommandBuffer(s->main, &bi);
    /* This slot's fence has already been waited. Reset only queries it began.
       The rest of the slice is still reset from the pool's first full reset. */
    uint32_t qfirst = 0;
    uint32_t qcount = query_slot_reset(V.qnext, V.cur, &qfirst);
    if (qcount && V.qpool) vkCmdResetQueryPool(s->pre, V.qpool, qfirst, qcount);
    reset_bound_state();
}

static void slot_wait(int slot)
{
    vk_slot *s = &V.slots[slot];
    if (!s->submitted) return;
    VkResult r = vkGetFenceStatus(V.dev, s->fence);
    if (r == VK_NOT_READY) {
        void_blocking_begin();
        r = vkWaitForFences(V.dev, 1, &s->fence, VK_TRUE, UINT64_MAX);
        void_blocking_end();
    }
    check(r, "vkWaitForFences");
    vkResetFences(V.dev, 1, &s->fence);
    s->submitted = 0;
    if (s->serial > V.completed) V.completed = s->serial;
    deferred_run(0);
}

static void pass_end(void);

/* Ends recording of the current slot and submits it. */
static void slot_submit(VkSemaphore wait, VkSemaphore signal)
{
    pass_end();
    vk_slot *s = &V.slots[V.cur];
    vkEndCommandBuffer(s->pre);
    vkEndCommandBuffer(s->main);
    VkCommandBuffer cbs[2] = { s->pre, s->main };
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = wait ? 1 : 0; si.pWaitSemaphores = &wait; si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 2; si.pCommandBuffers = cbs;
    si.signalSemaphoreCount = signal ? 1 : 0; si.pSignalSemaphores = &signal;
    check(vkQueueSubmit(V.queue, 1, &si, s->fence), "vkQueueSubmit");
    s->serial = V.serial;
    s->submitted = 1;
    ++V.serial;
}

/* Mid-frame: everything recorded so far reaches the GPU and completes. */
static void flush_wait(void)
{
    slot_submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
    slot_wait(V.cur);
    slot_begin();
}

static void wait_serial(uint32_t serial)
{
    if (serial <= V.completed) return;
    if (serial >= V.serial) { flush_wait(); return; }
    for (int i = 0; i < FRAMES; ++i) if (V.slots[i].submitted && V.slots[i].serial <= serial) slot_wait(i);
    for (int i = 0; i < FRAMES && serial > V.completed; ++i) if (V.slots[i].submitted) slot_wait(i);
}

/* =============================================================== rings */
static int ring_create(vk_ring *r, uint32_t size, uint32_t chunk, VkBufferUsageFlags usage, uint32_t slack)
{
    memset(r, 0, sizeof *r);
    r->size = size; r->chunk = chunk; r->chunks = size / chunk;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size + slack; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(V.dev, &bi, NULL, &r->buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, r->buf, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &r->mem)) return 0;
    vkBindBufferMemory(V.dev, r->buf, r->mem.mem, r->mem.offset);
    return r->mem.map != NULL;
}

/* PKR_RING_SPAN_BEGIN */
/* Space for `size` bytes aligned to `align`; returns the offset.
 * Each reservation fits a chunk; every operation that can flush happens here,
 * before the caller copies any bytes or records references to the reservation. */
static uint32_t ring_alloc(vk_ring *r, uint32_t size, uint32_t align)
{
    if (size > r->chunk) { LOGVK("ring reservation exceeds a chunk: %u > %u", size, r->chunk); abort(); }
    uint32_t at = (r->used + align - 1) / align * align;
    if (at + size > (r->cur + 1) * r->chunk) {
        r->chunk_serial[r->cur] = V.serial;
        uint32_t next = (r->cur + 1) % r->chunks;
        wait_serial(r->chunk_serial[next]);
        r->cur = next;
        at = next * r->chunk;
    }
    r->used = at + size;
    r->chunk_serial[r->cur] = V.serial;
    return at;
}

/* A draw's blocks share ONE reservation: no later block can flush away the
 * lifetime of an earlier block. Empty bindings may share an aligned offset. */
static uint32_t ring_alloc_blocks(vk_ring *r, const uint32_t *sizes, uint32_t count,
                                 uint32_t align, uint32_t *offsets)
{
    uint32_t size = 0;
    for (uint32_t i = 0; i < count; ++i) {
        size = (size + align - 1) / align * align;
        offsets[i] = size;
        size += sizes[i];
    }
    uint32_t base = ring_alloc(r, size, align);
    for (uint32_t i = 0; i < count; ++i) offsets[i] += base;
    return base;
}

/* Stamp at command recording too: this is the serial that actually references
 * these bytes, which may differ from a serial observed before reservation. */
static void ring_reference(vk_ring *r, uint32_t offset, uint32_t size)
{
    if (!size) return;
    uint32_t last = (offset + size - 1) / r->chunk;
    for (uint32_t c = offset / r->chunk; c <= last; ++c) r->chunk_serial[c] = V.serial;
}
/* PKR_RING_SPAN_END */

/* ============================================================= formats */
static VkFormat vk_format(uint8_t gpu)
{
    switch (gpu) {
    case PKR_GPU_RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
    case PKR_GPU_RG8: return VK_FORMAT_R8G8_UNORM;
    case PKR_GPU_R8: return VK_FORMAT_R8_UNORM;
    case PKR_GPU_RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
    case PKR_GPU_RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case PKR_GPU_RGB565: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case PKR_GPU_BC1: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case PKR_GPU_BC2: return VK_FORMAT_BC2_UNORM_BLOCK;
    case PKR_GPU_BC3: return VK_FORMAT_BC3_UNORM_BLOCK;
    case PKR_GPU_ETC2_RGB: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
    case PKR_GPU_ETC2_RGBA: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
    case PKR_GPU_ASTC_4x4: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    case PKR_GPU_R16F: return VK_FORMAT_R16_SFLOAT;
    case PKR_GPU_RG16F: return VK_FORMAT_R16G16_SFLOAT;
    case PKR_GPU_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case PKR_GPU_R32F: return VK_FORMAT_R32_SFLOAT;
    case PKR_GPU_RGBA32F: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case PKR_GPU_D24S8: return V.depth_format;
    /* No working stand-in: an unlisted format would sample another format's bytes (tex_init refuses it). */
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkComponentSwizzle vk_swizzle(uint8_t s)
{
    static const VkComponentSwizzle map[6] = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
        VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE };
    return s < 6 ? map[s] : VK_COMPONENT_SWIZZLE_ZERO;
}

static int has_stencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }

static VkImageAspectFlags aspect_of(const vk_tex *t)
{
    if (!t->depth) return VK_IMAGE_ASPECT_COLOR_BIT;
    return VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil(t->format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

/* ============================================================ barriers */
static void layout_info(VkImageLayout l, VkPipelineStageFlags *stage, VkAccessFlags *access)
{
    switch (l) {
    case VK_IMAGE_LAYOUT_UNDEFINED: *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT; *access = 0; break;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; *access = VK_ACCESS_TRANSFER_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: *stage = VK_PIPELINE_STAGE_TRANSFER_BIT; *access = VK_ACCESS_TRANSFER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT; *access = VK_ACCESS_SHADER_READ_BIT; break;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT; break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT; break;
    default: *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT; *access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; break;
    }
}

static void barrier(VkCommandBuffer cb, vk_tex *t, VkImageLayout to, uint32_t level, uint32_t levels)
{
    VkImageLayout from = t->layout;
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    VkPipelineStageFlags ss, ds;
    layout_info(from, &ss, &b.srcAccessMask);
    layout_info(to, &ds, &b.dstAccessMask);
    b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t->image;
    b.subresourceRange.aspectMask = aspect_of(t);
    b.subresourceRange.baseMipLevel = level;
    b.subresourceRange.levelCount = levels;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = t->layers;
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, NULL, 0, NULL, 1, &b);
    if (level == 0 && levels == t->levels) t->layout = to;
}

static void transition(VkCommandBuffer cb, vk_tex *t, VkImageLayout to)
{
    if (t->layout == to) return;
    barrier(cb, t, to, 0, t->levels);
}

/* PKR_ATTACHMENT_SPAN_BEGIN */
/* Every subresource enters the render pass's FINAL layout together. The pass
 * may temporarily transition one face/mip, but returns it to that same layout;
 * the whole-image tracker is then true again at every pass boundary. Initialize
 * fresh layered/mipped targets together too, so another face's first LOAD does
 * not read undefined contents after its layout was made valid. */
static void attachment_prepare(vk_tex *t, VkImageLayout final)
{
    if (t->layout == VK_IMAGE_LAYOUT_UNDEFINED && (t->layers > 1 || t->levels > 1)) {
        transition(main_cb(), t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageSubresourceRange range = { aspect_of(t), 0, t->levels, 0, t->layers };
        if (t->depth) {
            VkClearDepthStencilValue clear = { 1.0f, 0 };
            vkCmdClearDepthStencilImage(main_cb(), t->image, t->layout, &clear, 1, &range);
        } else {
            VkClearColorValue clear = { .float32 = { 0, 0, 0, 0 } };
            vkCmdClearColorImage(main_cb(), t->image, t->layout, &clear, 1, &range);
        }
    }
    transition(main_cb(), t, final);
}
/* PKR_ATTACHMENT_SPAN_END */

/* The command buffer for work on `t`: `pre` while the frame has not used it,
 * else `main` outside a render pass. */
static VkCommandBuffer cb_for(vk_tex *t)
{
    if (t->used != V.serial) return pre_cb();
    pass_end();
    return main_cb();
}

/* ============================================================ textures */
static int tex_init(vk_tex *t, int kind, VkFormat format, uint32_t w, uint32_t h, uint32_t d3, uint32_t levels,
    const uint8_t sw[4], int render_target, int depth, uint32_t samples, int compressed)
{
    memset(t, 0, sizeof *t);
    if (format == VK_FORMAT_UNDEFINED) { LOGVK("an image of %ux%u has no Vulkan format", w, h); return 0; }
    t->kind = kind; t->format = format; t->width = w; t->height = h; t->levels = levels ? levels : 1;
    t->layers = kind == PKR_TEX_CUBE ? 6 : 1; t->depth3d = kind == PKR_TEX_3D ? (d3 ? d3 : 1) : 1;
    t->render_target = render_target; t->depth = depth; t->samples = samples > 1 ? samples : 1;
    t->compressed = compressed;
    t->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = kind == PKR_TEX_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent.width = w; ci.extent.height = h; ci.extent.depth = t->depth3d;
    ci.mipLevels = t->levels; ci.arrayLayers = t->layers;
    ci.samples = (VkSampleCountFlagBits)t->samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    if (depth) ci.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    else {
        /* The converted cache's ETC2 and ASTC images are only uploaded and sampled: their check at
         * start asks the driver for no more (DXT images also feed volume slices, a transfer source). */
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (format < VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK || format > VK_FORMAT_ASTC_12x12_SRGB_BLOCK) ci.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (render_target) ci.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    ci.flags = kind == PKR_TEX_CUBE ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = vkCreateImage(V.dev, &ci, NULL, &t->image);
    if (r != VK_SUCCESS) { LOGVK("vkCreateImage %ux%u format %d usage %X failed: %d", w, h, (int)format, ci.usage, (int)r); return 0; }
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(V.dev, t->image, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, &t->mem)) {
        vkDestroyImage(V.dev, t->image, NULL); t->image = VK_NULL_HANDLE; return 0;
    }
    vkBindImageMemory(V.dev, t->image, t->mem.mem, t->mem.offset);
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = t->image;
    vi.format = format;
    vi.subresourceRange.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = t->levels;
    vi.subresourceRange.layerCount = t->layers;
    if (!depth && samples <= 1) {
        vi.viewType = kind == PKR_TEX_CUBE ? VK_IMAGE_VIEW_TYPE_CUBE : kind == PKR_TEX_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
        vi.components.r = vk_swizzle(sw[0]); vi.components.g = vk_swizzle(sw[1]);
        vi.components.b = vk_swizzle(sw[2]); vi.components.a = vk_swizzle(sw[3]);
        check(vkCreateImageView(V.dev, &vi, NULL, &t->view), "vkCreateImageView");
    }
    if (render_target || depth) {
        VkImageViewCreateInfo ai = vi;
        ai.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ai.components = (VkComponentMapping){ 0 };
        ai.subresourceRange.aspectMask = aspect_of(t);
        ai.subresourceRange.levelCount = 1;
        ai.subresourceRange.layerCount = 1;
        for (uint32_t f = 0; f < t->layers; ++f) {
            ai.subresourceRange.baseArrayLayer = f;
            check(vkCreateImageView(V.dev, &ai, NULL, &t->att[f]), "vkCreateImageView (attachment)");
        }
    }
    return 1;
}

static void forget_framebuffers(const vk_tex *t);

static void tex_release(vk_tex *t)
{
    if (!t->image) return;
    forget_framebuffers(t);
    vk_deferred *e = defer_new();
    e->kind = 0;
    e->image = t->image;
    e->views[0] = t->view;
    for (int f = 0; f < 6; ++f) e->views[1 + f] = t->att[f];
    e->mem = t->mem;
    memset(t, 0, sizeof *t);
}

static void *vk_tex_create(pkr_device *d, const pkr_tex_desc *desc)
{
    (void)d;
    vk_tex *t = (vk_tex *)calloc(1, sizeof *t);
    uint8_t gpu = desc->depth ? PKR_GPU_D24S8 : desc->fmt->gpu;
    int bc = gpu == PKR_GPU_BC1 || gpu == PKR_GPU_BC2 || gpu == PKR_GPU_BC3;
    int etc2 = gpu == PKR_GPU_ETC2_RGB || gpu == PKR_GPU_ETC2_RGBA, astc = gpu == PKR_GPU_ASTC_4x4;
    int compressed = bc || etc2 || astc;
    int bc_bit = gpu == PKR_GPU_BC1 ? PKR_BC1 : gpu == PKR_GPU_BC2 ? PKR_BC2 : PKR_BC3;
    if ((bc && !(V.has_bc & bc_bit)) || (etc2 && !V.has_etc2) || (astc && !V.has_astc)) { free(t); return NULL; }
    if (!tex_init(t, desc->kind, vk_format(gpu), desc->width, desc->height, desc->depth_or_layers, desc->depth ? 1 : desc->levels,
            desc->swizzle, desc->render_target, desc->depth, 1, compressed)) {
        free(t);
        return NULL;
    }
    return t;
}

static uint32_t texel_bytes(const pkr_texture *pt) { return pt->fmt && pt->fmt->bytes ? pt->fmt->bytes : 4; }

static void vk_tex_upload(pkr_device *d, pkr_texture *pt, uint32_t face, uint32_t level, uint32_t x, uint32_t y,
    uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t pitch, uint32_t slice)
{
    (void)d;
    vk_tex *t = (vk_tex *)pt->backend;
    if (!t || !t->image || t->depth) return;
    uint32_t row, rows;
    if (t->compressed) { row = pkr_format_pitch(pt->fmt, w); rows = pkr_format_rows(pt->fmt, h); }
    else { row = w * texel_bytes(pt); rows = h; }
    uint32_t slices = t->kind == PKR_TEX_3D ? (depth ? depth : 1) : 1;
    /* outside the level the clamped extent below would wrap to a huge copy, which the GPU faults on */
    uint32_t level_w = t->width >> level ? t->width >> level : 1, level_h = t->height >> level ? t->height >> level : 1;
    if (level >= t->levels || !w || !h || x >= level_w || y >= level_h) {
        static int logged;
        if (logged++ < 8) LOGVK("texture upload outside its level skipped: %ux%u level %u at %u,%u size %ux%u", t->width, t->height, level, x, y, w, h);
        return;
    }
    uint32_t total = row * rows * slices;
    if (!pitch) pitch = row;
    if (!slice) slice = pitch * rows;
    VkBuffer src_buf;
    uint32_t src_off;
    uint8_t *dst;
    vk_deferred *temp = NULL;
    if (total <= V.staging.chunk) {
        src_off = ring_alloc(&V.staging, total, 16);
        src_buf = V.staging.buf;
        dst = V.staging.mem.map + src_off;
    } else {
        /* larger than a staging chunk: a buffer of its own, destroyed when the frame completes */
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = total; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        temp = defer_new();
        temp->kind = 1;
        if (vkCreateBuffer(V.dev, &bi, NULL, &temp->buffer) != VK_SUCCESS) return;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(V.dev, temp->buffer, &req);
        if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &temp->mem)) return;
        vkBindBufferMemory(V.dev, temp->buffer, temp->mem.mem, temp->mem.offset);
        src_buf = temp->buffer; src_off = 0; dst = temp->mem.map;
    }
    const uint8_t *src = (const uint8_t *)data;
    for (uint32_t s = 0; s < slices; ++s)
        for (uint32_t r = 0; r < rows; ++r)
            memcpy(dst + ((size_t)s * rows + r) * row, src + (size_t)s * slice + (size_t)r * pitch, row);
    VkCommandBuffer cb = cb_for(t);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy c = { 0 };
    c.bufferOffset = src_off;
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.mipLevel = level;
    c.imageSubresource.baseArrayLayer = t->kind == PKR_TEX_CUBE ? face : 0;
    c.imageSubresource.layerCount = 1;
    c.imageOffset.x = (int32_t)x; c.imageOffset.y = (int32_t)y; c.imageOffset.z = (int32_t)z;
    /* block formats copy whole blocks: clamp to the level (the staging rows keep the requested width) */
    if (!t->compressed) { c.bufferRowLength = w; c.bufferImageHeight = h; }
    else { c.bufferRowLength = (w + 3) & ~3u; c.bufferImageHeight = (h + 3) & ~3u; }
    c.imageExtent.width = w > level_w - x ? level_w - x : w;
    c.imageExtent.height = h > level_h - y ? level_h - y : h;
    c.imageExtent.depth = slices;
    if (!temp) ring_reference(&V.staging, src_off, total);
    vkCmdCopyBufferToImage(cb, src_buf, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    transition(cb, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void vk_tex_mips(pkr_device *d, pkr_texture *pt)
{
    (void)d;
    vk_tex *t = (vk_tex *)pt->backend;
    if (!t || !t->image || t->compressed || t->depth || t->levels < 2 || t->kind == PKR_TEX_3D) return;
    VkCommandBuffer cb = cb_for(t);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t l = 1; l < t->levels; ++l) {
        /* level l-1 becomes the source */
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = t->image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.baseMipLevel = l - 1; b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = t->layers;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkImageBlit blit = { 0 };
        blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.mipLevel = l - 1; blit.dstSubresource.mipLevel = l;
        blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = t->layers;
        uint32_t sw = t->width >> (l - 1), sh = t->height >> (l - 1), dw = t->width >> l, dh = t->height >> l;
        blit.srcOffsets[1].x = (int32_t)(sw ? sw : 1); blit.srcOffsets[1].y = (int32_t)(sh ? sh : 1); blit.srcOffsets[1].z = 1;
        blit.dstOffsets[1].x = (int32_t)(dw ? dw : 1); blit.dstOffsets[1].y = (int32_t)(dh ? dh : 1); blit.dstOffsets[1].z = 1;
        vkCmdBlitImage(cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_LINEAR);
    }
    /* levels 0..n-2 are TRANSFER_SRC, the last one TRANSFER_DST: all become shader-readable */
    VkImageMemoryBarrier b[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER }, { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER } };
    for (int i = 0; i < 2; ++i) {
        b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].image = t->image;
        b[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b[i].subresourceRange.layerCount = t->layers;
        b[i].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    }
    b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b[0].subresourceRange.baseMipLevel = 0; b[0].subresourceRange.levelCount = t->levels - 1;
    b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].subresourceRange.baseMipLevel = t->levels - 1; b[1].subresourceRange.levelCount = 1;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
        0, 0, NULL, 0, NULL, 2, b);
    t->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* A copy of level 0 of an image into a host-visible buffer, waited for. */
static uint8_t *readback(vk_tex *t, uint32_t *size_out)
{
    uint32_t size = t->width * t->height * 4u;
    if (V.rb_size < size) {
        if (V.rb_buf) { vkDestroyBuffer(V.dev, V.rb_buf, NULL); mem_free_now(&V.rb_mem); V.rb_buf = VK_NULL_HANDLE; }
        VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(V.dev, &bi, NULL, &V.rb_buf) != VK_SUCCESS) return NULL;
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(V.dev, V.rb_buf, &req);
        if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &V.rb_mem)) return NULL;
        vkBindBufferMemory(V.dev, V.rb_buf, V.rb_mem.mem, V.rb_mem.offset);
        V.rb_size = size;
    }
    pass_end();
    VkCommandBuffer cb = main_cb();
    VkImageLayout back = t->layout;
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = { 0 };
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.imageSubresource.layerCount = 1;
    c.imageExtent.width = t->width; c.imageExtent.height = t->height; c.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cb, t->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.rb_buf, 1, &c);
    transition(cb, t, back == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : back);
    t->used = V.serial;
    flush_wait();
    *size_out = size;
    return V.rb_mem.map;
}

static int vk_tex_read(pkr_device *d, pkr_texture *pt, void *out, uint32_t pitch)
{
    (void)d;
    vk_tex *t = (vk_tex *)pt->backend;
    if (!t || !t->image || t->compressed || t->depth || t->kind != PKR_TEX_2D || t->format != VK_FORMAT_R8G8B8A8_UNORM) return 0;
    if (!pt->fmt || pt->fmt->bytes != 4 || pt->fmt->block != 1 || pitch < pt->width * 4u) return 0;
    uint32_t size;
    uint8_t *px = readback(t, &size);
    if (!px) return 0;
    for (uint32_t y = 0; y < t->height; ++y) memcpy((uint8_t *)out + (size_t)y * pitch, px + (size_t)y * t->width * 4u, t->width * 4u);
    return 1;
}

static int vk_copy_slice(pkr_device *d, pkr_texture *src, pkr_texture *dst, uint32_t z)
{
    (void)d;
    vk_tex *s = (vk_tex *)src->backend, *t = (vk_tex *)dst->backend;
    if (!s || !t || !s->image || !t->image || s->format != t->format) return 0;
    pass_end();
    VkCommandBuffer cb = main_cb();
    transition(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy c = { 0 };
    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
    c.dstOffset.z = (int32_t)z;
    c.extent.width = s->width < t->width ? s->width : t->width;
    c.extent.height = s->height < t->height ? s->height : t->height;
    c.extent.depth = 1;
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    transition(cb, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    s->used = t->used = V.serial;
    return 1;
}

static void vk_tex_destroy(pkr_device *d, pkr_texture *pt)
{
    (void)d;
    vk_tex *t = (vk_tex *)pt->backend;
    if (!t) return;
    if (V.pass_active && (V.pass.color == t || V.pass.depth == t)) pass_end();
    tex_release(t);
    free(t);
    pt->backend = NULL;
}

/* ============================================================= buffers */
static int buf_version_new(vk_buf *b)
{
    if (b->count == 16) return -1;
    vk_buf_version *v = &b->v[b->count];
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = b->size ? b->size : 4; bi.usage = b->usage;
    if (vkCreateBuffer(V.dev, &bi, NULL, &v->buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, v->buf, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 1, &v->mem)) {
        vkDestroyBuffer(V.dev, v->buf, NULL);
        return -1;
    }
    vkBindBufferMemory(V.dev, v->buf, v->mem.mem, v->mem.offset);
    v->used = 0;
    return b->count++;
}

static void *vk_buf_create(pkr_device *d, pkr_buffer *pb, const void *data)
{
    (void)d;
    vk_buf *b = (vk_buf *)calloc(1, sizeof *b);
    b->size = pb->size;
    b->usage = pb->type == PKR_BUF_INDEX ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT : VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (buf_version_new(b) < 0) { free(b); return NULL; }
    if (data) memcpy(b->v[0].mem.map, data, pb->size);
    return b;
}

static void vk_buf_update(pkr_device *d, pkr_buffer *pb, uint32_t offset, uint32_t size, const void *data, int discard)
{
    (void)d;
    vk_buf *b = (vk_buf *)pb->backend;
    if (!b || offset >= b->size) return;
    if (offset + size > b->size) size = b->size - offset;
    vk_buf_version *c = &b->v[b->cur];
    /* The GPU may still read the current version: a discard (or any write to a
     * static buffer) moves to a version it no longer reads. A no-overwrite
     * write of a dynamic buffer goes in place, as Direct3D allows. */
    if (c->used > V.completed && (discard || !pb->dynamic)) {
        int pick = -1;
        for (int i = 0; i < b->count; ++i) if (i != b->cur && b->v[i].used <= V.completed) { pick = i; break; }
        if (pick < 0) pick = buf_version_new(b);
        if (pick < 0) {
            uint32_t oldest = UINT32_MAX;
            for (int i = 0; i < b->count; ++i) if (i != b->cur && b->v[i].used < oldest) { oldest = b->v[i].used; pick = i; }
            wait_serial(oldest);
        }
        if (!discard) memcpy(b->v[pick].mem.map, c->mem.map, b->size);
        b->cur = pick;
        c = &b->v[pick];
    }
    memcpy(c->mem.map + offset, data, size);
}

static void vk_buf_destroy(pkr_device *d, pkr_buffer *pb)
{
    (void)d;
    vk_buf *b = (vk_buf *)pb->backend;
    if (!b) return;
    for (int i = 0; i < b->count; ++i) {
        vk_deferred *e = defer_new();
        e->kind = 1;
        e->buffer = b->v[i].buf;
        e->mem = b->v[i].mem;
        for (int k = 0; k < 9; ++k) if (V.cur_vb[k] == b->v[i].buf) V.cur_vb[k] = VK_NULL_HANDLE;
        if (V.cur_ib == b->v[i].buf) V.cur_ib = VK_NULL_HANDLE;
    }
    free(b);
    pb->backend = NULL;
}

/* ======================================================== render passes */
static VkRenderPass render_pass(const vk_rp_key *k)
{
    for (int i = 0; i < V.rp_count; ++i) if (!memcmp(&V.rps[i].key, k, sizeof *k)) return V.rps[i].rp;
    VkAttachmentDescription at[2];
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    uint32_t n = 0;
    memset(at, 0, sizeof at);
    if (k->cfmt) {
        at[n].format = k->cfmt; at[n].samples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
        at[n].loadOp = (VkAttachmentLoadOp)k->cload; at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = k->cinit; at[n].finalLayout = k->cfinal;
        cref.attachment = n++;
    }
    if (k->dfmt) {
        at[n].format = k->dfmt; at[n].samples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
        at[n].loadOp = (VkAttachmentLoadOp)k->dload; at[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[n].stencilLoadOp = has_stencil(k->dfmt) ? (VkAttachmentLoadOp)k->dload : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        at[n].stencilStoreOp = has_stencil(k->dfmt) ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
        at[n].initialLayout = k->dinit; at[n].finalLayout = k->dfinal;
        dref.attachment = n++;
    }
    VkSubpassDescription sp = { 0 };
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sp.colorAttachmentCount = k->cfmt ? 1 : 0;
    sp.pColorAttachments = k->cfmt ? &cref : NULL;
    sp.pDepthStencilAttachment = k->dfmt ? &dref : NULL;
    /* Conservative external dependencies order the pass after earlier
     * rendering, uploads and copies, and later sampling and copies after it. */
    VkSubpassDependency dep[3];
    memset(dep, 0, sizeof dep);
    dep[0].srcSubpass = VK_SUBPASS_EXTERNAL; dep[0].dstSubpass = 0;
    dep[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
    dep[1].srcSubpass = 0; dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dep[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT |
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo ci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    ci.attachmentCount = n; ci.pAttachments = at;
    ci.subpassCount = 1; ci.pSubpasses = &sp;
    if (V.turnip_draw_order) {
        dep[2].srcSubpass = dep[2].dstSubpass = 0;
        dep[2].srcStageMask = dep[2].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        dep[2].srcAccessMask = 0;
        dep[2].dstAccessMask = 0;
        dep[2].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    }
    ci.dependencyCount = V.turnip_draw_order ? 3 : 2; ci.pDependencies = dep;
    VkRenderPass rp = VK_NULL_HANDLE;
    check(vkCreateRenderPass(V.dev, &ci, NULL, &rp), "vkCreateRenderPass");
    if (V.rp_count < 64) { V.rps[V.rp_count].key = *k; V.rps[V.rp_count].rp = rp; ++V.rp_count; }
    return rp;
}

/* The render pass every pipeline of these attachments is compatible with. */
static VkRenderPass compat_pass(VkFormat cfmt, VkFormat dfmt, uint32_t samples)
{
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    k.cfmt = cfmt; k.dfmt = dfmt; k.samples = samples;
    k.cload = VK_ATTACHMENT_LOAD_OP_LOAD; k.dload = VK_ATTACHMENT_LOAD_OP_LOAD;
    k.cinit = k.cfinal = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    k.dinit = k.dfinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    return render_pass(&k);
}

static VkFramebuffer framebuffer(VkImageView color, VkImageView depth, uint32_t w, uint32_t h, VkRenderPass rp)
{
    for (int i = 0; i < V.fb_count; ++i)
        if (V.fbs[i].color == color && V.fbs[i].depth == depth && V.fbs[i].w == w && V.fbs[i].h == h) return V.fbs[i].fb;
    if (V.fb_count == 128) {
        vk_deferred *e = defer_new();
        e->kind = 3; e->fb = V.fbs[0].fb;
        V.fbs[0] = V.fbs[--V.fb_count];
    }
    VkImageView views[2];
    uint32_t n = 0;
    if (color) views[n++] = color;
    if (depth) views[n++] = depth;
    VkFramebufferCreateInfo ci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
    ci.renderPass = rp; ci.attachmentCount = n; ci.pAttachments = views;
    ci.width = w; ci.height = h; ci.layers = 1;
    VkFramebuffer fb = VK_NULL_HANDLE;
    check(vkCreateFramebuffer(V.dev, &ci, NULL, &fb), "vkCreateFramebuffer");
    V.fbs[V.fb_count].color = color; V.fbs[V.fb_count].depth = depth;
    V.fbs[V.fb_count].w = w; V.fbs[V.fb_count].h = h; V.fbs[V.fb_count].rp = rp; V.fbs[V.fb_count].fb = fb;
    ++V.fb_count;
    return fb;
}

static void forget_framebuffers(const vk_tex *t)
{
    for (int i = 0; i < V.fb_count; ++i) {
        int hit = 0;
        for (int f = 0; f < 6; ++f) if (t->att[f] && (V.fbs[i].color == t->att[f] || V.fbs[i].depth == t->att[f])) hit = 1;
        if (!hit) continue;
        vk_deferred *e = defer_new();
        e->kind = 3; e->fb = V.fbs[i].fb;
        V.fbs[i] = V.fbs[--V.fb_count];
        --i;
    }
}

/* The back buffer the frame draws into: the scene, or the interface buffer once promoted. */
static vk_tex *bb_color(const pkr_device *d) { return d->ui_promoted && V.ui.image ? &V.ui : &V.bb; }
static vk_tex *bb_depth_of(const pkr_device *d) { return d->ui_promoted && V.ui_depth.image ? &V.ui_depth : &V.bb_depth; }

/* The attachments the state asks for. */
static void wanted_target(const pkr_device *d, vk_target *t)
{
    const pkr_state *s = &d->st;
    memset(t, 0, sizeof *t);
    if (s->color.tex) {
        vk_tex *c = (vk_tex *)s->color.tex->backend;
        if (c && c->att[0]) { t->color = c; t->face = s->color.face < c->layers ? s->color.face : 0; }
    } else if (!s->color.none) t->color = bb_color(d);
    if (s->depth.tex) {
        vk_tex *z = (vk_tex *)s->depth.tex->backend;
        if (z && z->att[0]) t->depth = z;
    } else if (!s->depth.none) t->depth = bb_depth_of(d);
    if (!t->color && !t->depth) t->color = bb_color(d);
    uint32_t w = UINT32_MAX, h = UINT32_MAX;
    if (t->color) { w = t->color->width; h = t->color->height; }
    if (t->depth) {
        /* a depth surface smaller than the colour target bounds the pass */
        if (t->color && (t->depth->width < w || t->depth->height < h)) {
            if (t->depth->width < w) w = t->depth->width;
            if (t->depth->height < h) h = t->depth->height;
        } else if (!t->color) { w = t->depth->width; h = t->depth->height; }
    }
    t->w = w; t->h = h;
}

static int same_target(const vk_target *a, const vk_target *b)
{
    return a->color == b->color && a->depth == b->depth && a->face == b->face && a->w == b->w && a->h == b->h;
}

static vk_query *open_query;

static void pass_end(void)
{
    if (!V.pass_active) return;
    if (open_query) {
        if (V.qpool) {
            vkCmdEndQuery(main_cb(), V.qpool, open_query->index);
            open_query->split = 1;
        } else query_clear_stale(&open_query->serial, &open_query->active);
        open_query->active = 0;
        open_query = NULL;
    }
    vkCmdEndRenderPass(main_cb());
    /* the render pass's final layouts */
    if (V.pass.color) V.pass.color->layout = V.pass.color->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (V.pass.depth) V.pass.depth->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    V.pass_active = 0;
    V.dyn_valid = 0;
}

/* A650 Turnip can sample the wrong immutable texture in overlapping draws.
 * A fragment execution dependency cures the observed defect without flushing
 * attachments or ending the render pass. Covered by the BY_REGION self-dependency. */
static void turnip_draw_barrier(void)
{
    if (!V.pass_active) return;
    vkCmdPipelineBarrier(main_cb(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT,
        0, NULL, 0, NULL, 0, NULL);
}

/* Begins the pass of `t`; `clear` (1 colour, 2 depth, 4 stencil) loads those
 * attachments cleared to the values given. */
static void pass_begin(const vk_target *t, uint32_t clear, const VkClearValue *cc, const VkClearValue *dc)
{
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    /* The first pass on a new target finds it UNDEFINED, and LOAD from UNDEFINED is invalid
     * (VUID-VkAttachmentDescription-format-06699) and reads whatever the memory held: such a pass
     * clears instead, colour to 0 and depth/stencil to 1/0 unless the caller clears them itself. */
    int fresh_c = 0, fresh_d = 0;
    VkClearValue dval = { .depthStencil = { 1.0f, 0 } };
    if (t->color) {
        k.cfmt = t->color->format; k.samples = t->color->samples;
        k.cload = (clear & 1) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if (k.cload == VK_ATTACHMENT_LOAD_OP_LOAD && t->color->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            k.cload = VK_ATTACHMENT_LOAD_OP_CLEAR;
            fresh_c = 1;
        }
        k.cfinal = t->color->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        attachment_prepare(t->color, k.cfinal);
        k.cinit = k.cfinal;
    }
    if (t->depth) {
        k.dfmt = t->depth->format; if (!k.samples) k.samples = t->depth->samples;
        k.dload = (clear & 6) == 6 || ((clear & 2) && !has_stencil(k.dfmt)) ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if (k.dload == VK_ATTACHMENT_LOAD_OP_LOAD && t->depth->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
            /* the aspects this call clears keep their values; the in-pass clear below is skipped */
            if (dc && (clear & 2)) dval.depthStencil.depth = dc->depthStencil.depth;
            if (dc && (clear & 4)) dval.depthStencil.stencil = dc->depthStencil.stencil;
            k.dload = VK_ATTACHMENT_LOAD_OP_CLEAR;
            fresh_d = 1;
        }
        k.dfinal = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        attachment_prepare(t->depth, k.dfinal);
        k.dinit = k.dfinal;
    }
    VkRenderPass rp = render_pass(&k);
    VkRenderPass compat = compat_pass(k.cfmt, k.dfmt, k.samples);
    VkFramebuffer fb = framebuffer(t->color ? t->color->att[t->face] : VK_NULL_HANDLE, t->depth ? t->depth->att[0] : VK_NULL_HANDLE,
        t->w, t->h, compat);
    VkClearValue values[2];
    uint32_t n = 0;
    if (t->color) values[n++] = cc && !fresh_c ? *cc : (VkClearValue){ 0 };
    if (t->depth) values[n++] = fresh_d ? dval : dc ? *dc : (VkClearValue){ 0 };
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = rp; bi.framebuffer = fb;
    bi.renderArea.extent.width = t->w; bi.renderArea.extent.height = t->h;
    bi.clearValueCount = n; bi.pClearValues = values;
    vkCmdBeginRenderPass(main_cb(), &bi, VK_SUBPASS_CONTENTS_INLINE);
    V.pass = *t;
    V.pass_active = 1;
    V.pass_rp = compat;
    V.pass_fb = fb;
    if (t->color) t->color->used = V.serial;
    if (t->depth) t->depth->used = V.serial;
    V.dyn_valid = 0;
    /* a clear of only depth or only stencil of a combined format runs inside the pass */
    if (t->depth && (clear & 6) && k.dload != VK_ATTACHMENT_LOAD_OP_CLEAR) {
        VkClearAttachment ca = { 0 };
        ca.aspectMask = ((clear & 2) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | ((clear & 4) && has_stencil(k.dfmt) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        ca.clearValue = *dc;
        VkClearRect r = { { { 0, 0 }, { t->w, t->h } }, 0, 1 };
        if (ca.aspectMask) vkCmdClearAttachments(main_cb(), 1, &ca, 1, &r);
    }
}

static void target_select(pkr_device *d, vk_target *t)
{
    wanted_target(d, t);
    if (V.pass_active && !same_target(t, &V.pass)) pass_end();
    V.target_scale = t->color == &V.bb ? (float)V.bb_w / (float)(d->view_w ? d->view_w : d->bb_width ? d->bb_width : 1) : 1.0f;
}

static void vk_clear(pkr_device *d, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    if (!V.ready) return;
    vk_target t;
    target_select(d, &t);
    if (!t.color) flags &= ~1u;
    if (!t.depth) flags &= ~6u;
    if (!flags) return;
    float k = V.target_scale;
    int32_t x0 = d->st.viewport.x, y0 = d->st.viewport.y, x1 = x0 + d->st.viewport.w, y1 = y0 + d->st.viewport.h;
    if (d->st.rs[174]) {
        if (d->st.scissor.l > x0) x0 = d->st.scissor.l;
        if (d->st.scissor.t > y0) y0 = d->st.scissor.t;
        if (d->st.scissor.r < x1) x1 = d->st.scissor.r;
        if (d->st.scissor.b < y1) y1 = d->st.scissor.b;
    }
    int32_t px0 = (int32_t)((float)x0 * k), py0 = (int32_t)((float)y0 * k), px1 = (int32_t)((float)x1 * k), py1 = (int32_t)((float)y1 * k);
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px1 > (int32_t)t.w) px1 = (int32_t)t.w;
    if (py1 > (int32_t)t.h) py1 = (int32_t)t.h;
    if (px1 <= px0 || py1 <= py0) return;
    VkClearValue cc, dc;
    cc.color.float32[0] = (float)((color >> 16) & 255) / 255.0f;
    cc.color.float32[1] = (float)((color >> 8) & 255) / 255.0f;
    cc.color.float32[2] = (float)(color & 255) / 255.0f;
    cc.color.float32[3] = (float)(color >> 24) / 255.0f;
    dc.depthStencil.depth = z;
    dc.depthStencil.stencil = stencil;
    int full = px0 == 0 && py0 == 0 && px1 == (int32_t)t.w && py1 == (int32_t)t.h;
    if (!V.pass_active && full) { pass_begin(&t, flags, &cc, &dc); return; }
    if (!V.pass_active) pass_begin(&t, 0, NULL, NULL);
    VkClearAttachment ca[2];
    uint32_t n = 0;
    if (flags & 1) { ca[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; ca[n].colorAttachment = 0; ca[n].clearValue = cc; ++n; }
    if (flags & 6) {
        VkImageAspectFlags a = ((flags & 2) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
            ((flags & 4) && has_stencil(t.depth->format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        if (a) { ca[n].aspectMask = a; ca[n].colorAttachment = 0; ca[n].clearValue = dc; ++n; }
    }
    VkClearRect r = { { { px0, py0 }, { (uint32_t)(px1 - px0), (uint32_t)(py1 - py0) } }, 0, 1 };
    if (n) vkCmdClearAttachments(main_cb(), n, ca, 1, &r);
}

/* ============================================================== modules */
static uint64_t fnv64(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

/* Five attempts, at least 60 game frames apart, shared by every draw using
 * the same underlying object. A slot flush is not a new game frame. */
static vk_retry **retry_link(int kind, const void *key, uint32_t size)
{
    vk_retry **link = &V.failures;
    while (*link) {
        vk_retry *r = *link;
        if (r->kind == kind && r->size == size && !memcmp(r->key, key, size)) break;
        link = &r->next;
    }
    return link;
}

static int retry_blocked(int kind, const void *key, uint32_t size)
{
    vk_retry *r = *retry_link(kind, key, size);
    uint32_t frame = pkr_dev ? pkr_dev->frame : 0;
    return r && (r->attempts >= 5 || (uint32_t)(frame - r->frame) < 60);
}

static void retry_result(int kind, const void *key, uint32_t size, int success)
{
    vk_retry **link = retry_link(kind, key, size);
    if (success) {
        if (*link) { vk_retry *r = *link; *link = r->next; free(r); }
        return;
    }
    if (!*link) {
        *link = (vk_retry *)calloc(1, sizeof **link);
        if (!*link) {
            pkr_renderer_lost("out of memory tracking Vulkan creation failures");
            return;
        }
        (*link)->kind = kind; (*link)->size = size;
        memcpy((*link)->key, key, size);
    }
    (*link)->frame = pkr_dev ? pkr_dev->frame : 0;
    ++(*link)->attempts;
}

static VkShaderModule words_module(const uint32_t *words, uint32_t count)
{
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = (size_t)count * 4; ci.pCode = words;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult r = vkCreateShaderModule(V.dev, &ci, NULL, &module);
    if (r != VK_SUCCESS) {
        if (r == VK_ERROR_DEVICE_LOST) check(r, "vkCreateShaderModule");
        LOGVK("vkCreateShaderModule failed: %d", (int)r);
        return VK_NULL_HANDLE;
    }
    return module;
}

/* PKR_RENDERFIX1: SPIR-V of a shader translated on the device (a mod): glslang,
 * cached in userdata/ShaderCache/vulkan-position-v2 by the text hash. */
extern int pkr_glslang_compile(int pixel, const char *source, uint32_t **words, uint32_t *count, char *log, size_t log_cap);

static VkShaderModule runtime_module(const pkr_lib_shader *lib)
{
    size_t n = strlen(lib->text) + 32;
    char *src = (char *)malloc(n);
    if (!src) { LOGVK("%s: source allocation failed", lib->name); return VK_NULL_HANDLE; }
    snprintf(src, n, "#version 450\n%s", lib->text);
    uint64_t hash = fnv64(src, strlen(src)) ^ (lib->pixel ? 0x9E3779B97F4A7C15ull : 0);
    char path[1200];
    uint32_t *words = NULL, count = 0;
    int cached = 0;
    if (V.cache_dir[0]) {
        snprintf(path, sizeof path, "%s/%016llx.spv", V.cache_dir, (unsigned long long)hash);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size > 20 && size % 4 == 0) {
                words = (uint32_t *)malloc((size_t)size);
                if (words && fread(words, 1, (size_t)size, f) == (size_t)size && words[0] == 0x07230203u) { count = (uint32_t)(size / 4); cached = 1; }
                else { free(words); words = NULL; }
            }
            fclose(f);
        }
    }
    if (!words) {
        char log[4096];
        uint64_t start = pkr_now_ns();
        void_blocking_begin();
        int ok = pkr_glslang_compile(lib->pixel, src, &words, &count, log, sizeof log);
        void_blocking_end();
        if (!ok) {
            LOGVK("%s: GLSL -> SPIR-V failed: %s", lib->name, log);
            free(src);
            return VK_NULL_HANDLE;
        }
        LOGVK("%s: SPIR-V compiled on the device in %.1f ms", lib->name, (double)(pkr_now_ns() - start) / 1e6);
        if (V.cache_dir[0]) {
            char tmp[1210];
            snprintf(tmp, sizeof tmp, "%s.tmp", path);
            FILE *f = fopen(tmp, "wb");
            if (f) {
                int ok_write = fwrite(words, 4, count, f) == count;
                if (fclose(f) == 0 && ok_write) rename(tmp, path); else unlink(tmp);
            }
        }
    }
    if (cached) LOGVK("%s: SPIR-V from the device cache", lib->name);
    free(src);
    VkShaderModule module = words_module(words, count);
    free(words);
    return module;
}

/* One module per program, shared by all its variants: the library's SPIR-V,
 * or (a shader translated on the device) compiled here once. */
static VkShaderModule library_module(const pkr_lib_shader *lib)
{
    pkr_lib_shader *entry = (pkr_lib_shader *)lib;     /* entries are ours: the module is cached on them */
    if (!entry->backend_module) {
        if (retry_blocked(RETRY_LIBRARY, &lib, sizeof lib)) return VK_NULL_HANDLE;
        VkShaderModule m = lib->spirv ? words_module(lib->spirv, lib->spv_words) : runtime_module(lib);
        retry_result(RETRY_LIBRARY, &lib, sizeof lib, m != VK_NULL_HANDLE);
        if (m) entry->backend_module = (uint64_t)(uintptr_t)m;
    }
    return (VkShaderModule)(uintptr_t)entry->backend_module;
}

static VkShaderModule builtin_module(int which)
{
    if (!V.builtin_modules[which]) {
        if (retry_blocked(RETRY_BUILTIN, &which, sizeof which)) return VK_NULL_HANDLE;
        const pkr_lib_builtin *b = &pkr_shader_library.builtins[which];
        VkShaderModule m = words_module(pkr_shader_library.spv + b->spv, b->spv_words);
        retry_result(RETRY_BUILTIN, &which, sizeof which, m != VK_NULL_HANDLE);
        if (m) V.builtin_modules[which] = m;
    }
    return V.builtin_modules[which];
}

/* Replace the generic sampler block with eight typed declarations. All FF
 * state (including texture presence) remains specialization constants. The
 * absent-texture case uses a 2D dummy, so only 3^8 modules can ever exist.
 * Prebuilding all variants is far above the 200 KB budget; compile lazily and
 * retain the existing on-disk SPIR-V cache and compilation-time log. */
static VkShaderModule ff_pixel_module(const pkr_ff_key *key)
{
    uint32_t ids[128], kinds[8] = { 0 }, has[8] = { 0 };
    int32_t values[128];
    int n = pkr_ff_spec(key, 1, ids, values, 128);
    for (int i = 0; i < n; ++i) {
        if (ids[i] < 40 || ids[i] >= 120) continue;
        uint32_t stage = (ids[i] - 40) / 10, field = (ids[i] - 40) % 10;
        if (field == 6) kinds[stage] = (uint32_t)values[i];
        if (field == 8) has[stage] = (uint32_t)values[i];
    }
    uint32_t index = 0, power = 1;
    for (int stage = 0; stage < 8; ++stage) {
        if (!has[stage]) kinds[stage] = 0;
        if (kinds[stage] > 2) return VK_NULL_HANDLE;
        index += kinds[stage] * power; power *= 3;
    }
    if (V.ff_pixel_modules[index]) return V.ff_pixel_modules[index];
    if (retry_blocked(RETRY_FF, &index, sizeof index)) return VK_NULL_HANDLE;
    const pkr_lib_builtin *b = &pkr_shader_library.builtins[PKR_BUILTIN_FF_PS];
    const char *body = pkr_shader_library.text + b->gles;
    const char *samplers = strstr(body, "#ifdef VULKAN");
    const char *rest = samplers ? strstr(samplers, "vec4 ff_project(") : NULL;
    VkShaderModule module = VK_NULL_HANDLE;
    if (!rest) {
        LOGVK("typed fixed-function fragment: sampler template missing");
    } else {
        size_t size = strlen(body) + 16384;
        char *text = (char *)malloc(size);
        if (!text) {
            LOGVK("typed fixed-function fragment: source allocation failed");
        } else {
            size_t used = (size_t)snprintf(text, size, "#undef VULKAN\n");
#define FF_DECLARE(id, name) used += (size_t)snprintf(text + used, size - used, \
                "layout(constant_id = %u) const int " #name " = 0;\n", (unsigned)(id));
            PKR_SPEC_FF_PS(FF_DECLARE)
#undef FF_DECLARE
            used += (size_t)snprintf(text + used, size - used, "%.*s", (int)(samplers - body), body);
            for (int stage = 0; stage < 8; ++stage) {
                const char *type = kinds[stage] == 1 ? "Cube" : kinds[stage] == 2 ? "3D" : "2D";
                const char *coord = kinds[stage] ? "xyz" : "xy";
                used += (size_t)snprintf(text + used, size - used,
                    "layout(binding = %d) uniform highp sampler%s ff_sampler%d;\n"
                    "vec4 ff_tex%d(vec4 tc) { return texture(ff_sampler%d, tc.%s); }\n",
                    4 + stage, type, stage, stage, stage, coord);
            }
            snprintf(text + used, size - used, "%s", rest);
            pkr_lib_shader shader = { 0 };
            shader.pixel = 1; shader.text = text; shader.name = "typed fixed-function fragment";
            uint64_t start = pkr_now_ns();
            module = runtime_module(&shader);
            if (module) LOGVK("FF sampler module %u: ready in %.1f ms", index, (double)(pkr_now_ns() - start) / 1e6);
            free(text);
        }
    }
    retry_result(RETRY_FF, &index, sizeof index, module != VK_NULL_HANDLE);
    if (module) V.ff_pixel_modules[index] = module;
    return module;
}

static void spec_add(vk_module *m, uint32_t id, int32_t value)
{
    if (m->spec_count >= sizeof m->spec_data / sizeof m->spec_data[0]) return;
    uint32_t n = m->spec_count++;
    m->spec_map[n].constantID = id;
    m->spec_map[n].offset = 4 * n;
    m->spec_map[n].size = 4;
    m->spec_data[n] = value;
}

static void sampler_binding(vk_module *m, uint32_t binding, uint32_t type)
{
    if (binding < 4 || binding > 23) return;
    m->samplers |= 1u << binding;
    m->sampler_types |= (uint64_t)type << (2 * binding);
}

/* The variant of a stage for this draw: the program and its constants.
 * `variant` identifies the constants of a game shader; the fixed-function
 * halves are told apart by their state key (and the vertex half's decoding). */
static vk_module *module_get(int pixel, const pkr_draw *draw, uint64_t variant, const uint8_t modes[16])
{
    pkr_shader *shader = pixel ? draw->ps : draw->vs;
    uint32_t id = shader ? shader->id : 0;
    const uint8_t *ff = pixel ? draw->ff.ps : draw->ff.vs;
    size_t ff_size = pixel ? sizeof draw->ff.ps : sizeof draw->ff.vs;
    uint32_t ff_hash = shader ? 0 : (pixel ? draw->ff.ps_hash : draw->ff.vs_hash);
    unsigned bucket = (id * 2654435761u ^ (uint32_t)variant * 40503u ^ (uint32_t)(variant >> 32) ^ ff_hash ^
                       (uint32_t)pixel) & 255u;
    for (vk_module *m = V.modules[bucket]; m; m = m->next) {
        if (m->pixel != pixel || m->shader_id != id || m->variant != variant || m->ff_hash != ff_hash) continue;
        if (!id && memcmp(m->ff, ff, ff_size)) continue;
        return m->module ? m : NULL;
    }
    vk_module *m = (vk_module *)calloc(1, sizeof *m);
    if (!m) { pkr_renderer_lost("out of memory allocating Vulkan shader variant"); return NULL; }
    m->pixel = pixel; m->shader_id = id; m->variant = variant; m->ff_hash = ff_hash; m->shader = shader;
    if (!id) memcpy(m->ff, ff, ff_size);
    if (shader) {
        const pkr_lib_shader *lib = shader->lib;
        m->module = library_module(lib);
        for (uint32_t reg = 0; reg < 16; ++reg)
            if (lib->samplers & (1u << reg)) sampler_binding(m, (pixel ? 4u : 20u) + reg, (lib->sampler_types >> (2 * reg)) & 3u);
        if (pixel) {
            spec_add(m, 20, draw->alpha_func);
            spec_add(m, 21, draw->fog);
        } else {
            m->inputs = lib->input_mask;
            for (uint32_t loc = 0; loc < 16; ++loc)
                if (lib->input_mask & (1u << loc)) spec_add(m, loc, modes[loc]);
        }
    } else if (pkr_ff_valid(&draw->ff, pixel)) {
        m->module = pixel ? ff_pixel_module(&draw->ff) : builtin_module(PKR_BUILTIN_FF_VS);
        uint32_t ids[128];
        int32_t values[128];
        int n = pkr_ff_spec(&draw->ff, pixel, ids, values, 128);
        for (int i = 0; i < n; ++i) spec_add(m, ids[i], values[i]);
        if (pixel) {
            /* the stage's sampler kind on binding 4 + s (the kinds share it) */
            int32_t kind[8] = { 0 }, has[8] = { 0 };
            for (int i = 0; i < n; ++i) {
                if (ids[i] < 40 || ids[i] >= 120) continue;
                uint32_t s = (ids[i] - 40) / 10, k = (ids[i] - 40) % 10;
                if (k == 6) kind[s] = values[i];
                if (k == 8) has[s] = values[i];
            }
            for (uint32_t s = 0; s < 8; ++s) sampler_binding(m, 4 + s, has[s] ? (uint32_t)kind[s] : 0u);
        } else {
            m->inputs = PKR_FF_INPUTS;
            for (uint32_t loc = 0; loc < 16; ++loc)
                if (PKR_FF_INPUTS & (1u << loc)) spec_add(m, loc, modes[loc]);
        }
    }
    if (!m->module) { free(m); return NULL; }
    m->uid = ++V.next_uid;
    m->next = V.modules[bucket];
    V.modules[bucket] = m;
    return m->module ? m : NULL;
}

static void vk_shader_destroy(pkr_device *d, pkr_shader *s)
{
    (void)d;
    /* pipelines keep their own copy of the code; the variants go, the library module stays */
    for (int b = 0; b < 256; ++b) {
        vk_module **link = &V.modules[b];
        while (*link) {
            vk_module *m = *link;
            if (m->shader_id == s->id && m->shader_id) {
                *link = m->next;
                free(m);
            } else link = &m->next;
        }
    }
}

/* ============================================================ pipelines */
static VkFormat vertex_format(uint8_t type)
{
    switch (type) {
    case 0: return VK_FORMAT_R32_SFLOAT;
    case 1: return VK_FORMAT_R32G32_SFLOAT;
    case 2: return VK_FORMAT_R32G32B32_SFLOAT;
    case 3: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 4: return VK_FORMAT_R8G8B8A8_UNORM;          /* D3DCOLOR: shaders swizzle from BGRA */
    /* Integer types through normalized formats, scaled back exactly in the
     * shader (PKR_DECODE_*): USCALED/SSCALED vertex formats are optional. */
    case 5: return VK_FORMAT_R8G8B8A8_UNORM;
    case 6: return VK_FORMAT_R16G16_SNORM;
    case 7: return VK_FORMAT_R16G16B16A16_SNORM;
    case 8: return VK_FORMAT_R8G8B8A8_UNORM;
    case 9: return VK_FORMAT_R16G16_SNORM;
    case 10: return VK_FORMAT_R16G16B16A16_SNORM;
    case 11: return VK_FORMAT_R16G16_UNORM;
    case 12: return VK_FORMAT_R16G16B16A16_UNORM;
    case 13: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 14: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 15: return VK_FORMAT_R16G16_SFLOAT;
    case 16: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkBlendFactor blend_factor(uint32_t b)
{
    switch (b) {
    case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR; case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA; case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA; case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR; case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 14: return VK_BLEND_FACTOR_CONSTANT_COLOR; case 15: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

static VkPrimitiveTopology topology(uint32_t type)
{
    switch (type) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static VkPipeline pipeline_get(const vk_pipe_key *k, const vk_module *vs, const vk_module *ps)
{
    uint32_t h = (uint32_t)fnv64(k, sizeof *k);
    unsigned slot = h & 1023u;
    for (vk_pipe *p = V.pipes[slot]; p; p = p->next)
        if (p->hash == h && !memcmp(&p->key, k, sizeof *k)) return p->pipe;
    if (retry_blocked(RETRY_PIPE, k, sizeof *k)) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                  { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT; stages[0].module = vs->module; stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module = ps->module; stages[1].pName = "main";
    VkSpecializationInfo spec[2] = {
        { vs->spec_count, vs->spec_map, 4u * vs->spec_count, vs->spec_data },
        { ps->spec_count, ps->spec_map, 4u * ps->spec_count, ps->spec_data } };
    if (vs->spec_count) stages[0].pSpecializationInfo = &spec[0];
    if (ps->spec_count) stages[1].pSpecializationInfo = &spec[1];
    VkVertexInputBindingDescription binds[9];
    VkVertexInputAttributeDescription attrs[16];
    uint32_t nb = 0;
    for (uint32_t b = 0; b < 9; ++b) {
        if (!(k->bindings & (1u << b))) continue;
        binds[nb].binding = b; binds[nb].stride = k->stride[b]; binds[nb].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        ++nb;
    }
    for (uint32_t i = 0; i < k->nattr; ++i) {
        attrs[i].location = k->attr[i].loc; attrs[i].binding = k->attr[i].binding;
        uint8_t f = k->attr[i].format;
        attrs[i].format = f == 255 ? VK_FORMAT_R32G32B32A32_SFLOAT : vertex_format(f);
        attrs[i].offset = k->attr[i].offset;
    }
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    vi.vertexBindingDescriptionCount = nb; vi.pVertexBindingDescriptions = binds;
    vi.vertexAttributeDescriptionCount = k->nattr; vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = (VkPrimitiveTopology)k->topology;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    /* Direct3D's clockwise front stays clockwise in Vulkan's y-down framebuffer. */
    rs.cullMode = k->cull == 2 ? VK_CULL_MODE_FRONT_BIT : k->cull == 3 ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = (VkSampleCountFlagBits)(k->samples ? k->samples : 1);
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = k->ztest; ds.depthWriteEnable = k->zwrite;
    ds.depthCompareOp = (VkCompareOp)k->zfunc;
    ds.stencilTestEnable = k->stencil;
    ds.front.failOp = (VkStencilOp)k->sfail; ds.front.depthFailOp = (VkStencilOp)k->szfail; ds.front.passOp = (VkStencilOp)k->spass;
    ds.front.compareOp = (VkCompareOp)k->sfunc;
    ds.back = ds.front;
    VkPipelineColorBlendAttachmentState cb = { 0 };
    cb.blendEnable = k->blend;
    cb.srcColorBlendFactor = cb.srcAlphaBlendFactor = (VkBlendFactor)k->src;
    cb.dstColorBlendFactor = cb.dstAlphaBlendFactor = (VkBlendFactor)k->dst;
    cb.colorBlendOp = cb.alphaBlendOp = (VkBlendOp)k->op;
    cb.colorWriteMask = k->wmask;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = k->has_color ? 1 : 0; bs.pAttachments = &cb;
    VkDynamicState dyn[6] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 6; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = stages;
    ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia; ci.pViewportState = &vp;
    ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &bs; ci.pDynamicState = &dy;
    ci.layout = V.layout;
    ci.renderPass = compat_pass((VkFormat)k->cfmt, (VkFormat)k->dfmt, k->samples);
    VkPipeline pipe = VK_NULL_HANDLE;
    void_blocking_begin();
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe);
    void_blocking_end();
    retry_result(RETRY_PIPE, k, sizeof *k, r == VK_SUCCESS && pipe != VK_NULL_HANDLE);
    if (r != VK_SUCCESS || !pipe) {
        if (r == VK_ERROR_DEVICE_LOST) check(r, "vkCreateGraphicsPipelines");
        LOGVK("vkCreateGraphicsPipelines failed: %d (vs %u ps %u)", (int)r, vs->shader_id, ps->shader_id);
        if (pipe) vkDestroyPipeline(V.dev, pipe, NULL);
        return VK_NULL_HANDLE;
    }
    vk_pipe *p = (vk_pipe *)calloc(1, sizeof *p);
    if (!p) {
        vkDestroyPipeline(V.dev, pipe, NULL);
        pkr_renderer_lost("out of memory caching Vulkan pipeline");
        return VK_NULL_HANDLE;
    }
    p->key = *k; p->hash = h; p->pipe = pipe;
    p->next = V.pipes[slot];
    V.pipes[slot] = p;
    ++V.pipe_count; ++V.pipes_new;
    return pipe;
}

/* One file a driver: another driver's cache is at best ignored. */
static const char *pipeline_cache_name(void)
{
    return V.driver == PKR_VK_TURNIP ? "pipelines-turnip.bin" : V.driver == PKR_VK_PANVK ? "pipelines-panvk.bin" : "pipelines.bin";
}

static void pipeline_cache_save(void)
{
    if (!V.pcache || !V.cache_dir[0] || !V.pipes_new) return;
    size_t size = 0;
    if (vkGetPipelineCacheData(V.dev, V.pcache, &size, NULL) != VK_SUCCESS || !size) return;
    void *data = malloc(size);
    if (vkGetPipelineCacheData(V.dev, V.pcache, &size, data) == VK_SUCCESS) {
        char path[1200], tmp[1210];
        snprintf(path, sizeof path, "%s/%s", V.cache_dir, pipeline_cache_name());
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE *f = fopen(tmp, "wb");
        if (f) {
            int ok = fwrite(data, 1, size, f) == size;
            if (fclose(f) == 0 && ok) rename(tmp, path); else unlink(tmp);
        }
        V.pipes_new = 0;
    }
    free(data);
}

/* ============================================================= samplers */
static VkSampler sampler_for(const uint32_t *ss, int has_mips)
{
    uint32_t mag = ss[5], min = ss[6], mip = has_mips ? ss[7] : 0;
    uint32_t au = ss[1], av = ss[2], aw = ss[3];
    uint32_t aniso = min == 3 ? (ss[10] ? ss[10] : 1) : 1;
    uint64_t key = (uint64_t)mag | (uint64_t)min << 4 | (uint64_t)mip << 8 | (uint64_t)au << 12 | (uint64_t)av << 16 |
                   (uint64_t)aw << 20 | (uint64_t)aniso << 24;
    for (int i = 0; i < V.sampler_count; ++i) if (V.samplers[i].key == key) return V.samplers[i].s;
    /* the same mapping as the GLES backend: border and mirror-once fall back to clamp and mirror */
    static const VkSamplerAddressMode wraps[6] = { VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT };
    VkSamplerCreateInfo ci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    ci.magFilter = mag == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.minFilter = min == 1 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    ci.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = wraps[au < 6 ? au : 1];
    ci.addressModeV = wraps[av < 6 ? av : 1];
    ci.addressModeW = wraps[aw < 6 ? aw : 1];
    ci.minLod = 0.0f;
    ci.maxLod = mip ? 1000.0f : 0.0f;
    if (V.has_aniso && aniso > 1) {
        ci.anisotropyEnable = VK_TRUE;
        ci.maxAnisotropy = (float)aniso < V.max_aniso ? (float)aniso : V.max_aniso;
    }
    VkSampler s = VK_NULL_HANDLE;
    check(vkCreateSampler(V.dev, &ci, NULL, &s), "vkCreateSampler");
    if (V.sampler_count < 256) { V.samplers[V.sampler_count].key = key; V.samplers[V.sampler_count].s = s; ++V.sampler_count; }
    return s;
}

/* ========================================================== descriptors */
static VkDescriptorSet descriptor_alloc(VkDescriptorSetLayout layout)
{
    vk_slot *s = &V.slots[V.cur];
    uint32_t samplers = layout == V.dsl ? 20u : (layout == V.present_dsl ? 1u : 2u);
    for (;;) {
        if (s->dpool_cur == s->dpool_count) {
            if (s->dpool_count == s->dpool_capacity) {
                int capacity = s->dpool_capacity ? s->dpool_capacity * 2 : 16;
                vk_descriptor_pool *pools = realloc(s->dpools, (size_t)capacity * sizeof *pools);
                if (!pools) { pkr_renderer_lost("descriptor pool tracking allocation failed"); abort(); }
                s->dpools = pools; s->dpool_capacity = capacity;
            }
            VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4 * 1024 },
                                              { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * 1024 } };
            VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            ci.maxSets = 1024; ci.poolSizeCount = 2; ci.pPoolSizes = sizes;
            vk_descriptor_pool *pool = &s->dpools[s->dpool_count];
            VkResult r = vkCreateDescriptorPool(V.dev, &ci, NULL, &pool->handle);
            if (r != VK_SUCCESS) { check(r, "vkCreateDescriptorPool"); pkr_renderer_lost("descriptor pool allocation failed"); abort(); }
            pool->sets_left = 1024; pool->samplers_left = 8192;
            ++s->dpool_count;
        }
        vk_descriptor_pool *pool = &s->dpools[s->dpool_cur];
        /* Vulkan 1.0: never even attempt an allocation beyond the declared capacity. */
        if (!pool->sets_left || pool->samplers_left < samplers) { ++s->dpool_cur; continue; }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = pool->handle; ai.descriptorSetCount = 1; ai.pSetLayouts = &layout;
        VkDescriptorSet set;
        VkResult r = vkAllocateDescriptorSets(V.dev, &ai, &set);
        if (r != VK_SUCCESS) { check(r, "vkAllocateDescriptorSets"); pkr_renderer_lost("descriptor set allocation failed"); abort(); }
        --pool->sets_left; pool->samplers_left -= samplers;
        return set;
    }
}

/* Uniform data lands in the uniform ring; the descriptor ranges are fixed,
 * the offsets go with each bind. */
enum { UBO_CONST = 256 * 16 + 64 * 16, UBO_FF = sizeof(pkr_ff_uniforms), UBO_PORT = 64 };

/* ================================================================ draw */
static void vk_begin_frame(pkr_device *d);

static void vk_draw(pkr_device *d, const pkr_draw *draw)
{
    if (!V.ready) return;
    if (V.turnip_draw_order) {
        /* This game's screen-space quads use XYZ as well as POSITIONT. */
        int interface = !draw->vs && !d->st.rs[7] && !d->st.color.tex && !d->st.color.none;
        for (int i = 0; i < d->st.decl.count; ++i)
            if (d->st.decl.el[i].usage == 9 && !d->st.decl.el[i].usage_index) interface = 1;
        if (interface || V.turnip_scene_draws++ % 256u == 0) turnip_draw_barrier();
    }
    vk_target t;
    target_select(d, &t);
    uint8_t modes[16];
    uint64_t decode = pkr_decode_modes(&d->st.decl, draw->vs, 1, modes);
    vk_module *vs = module_get(0, draw, decode, modes);
    vk_module *ps = module_get(1, draw, draw->ps ? (uint64_t)draw->alpha_func | ((uint64_t)draw->fog << 4) : 0, NULL);
    if (!vs || !ps) return;
    const uint32_t *rs = d->st.rs;
    /* Pack on the CPU first, then reserve ALL blocks before copying any of
     * them. A reservation can submit the current serial; vertex/index buffer
     * versions below are stamped only afterwards, in the actual draw serial. */
    static uint8_t constants[2][UBO_CONST];
    static pkr_ff_uniforms ffu;
    uint32_t sizes[4] = { 0, 0, 0, UBO_PORT };
    uint32_t offs[4] = { 0, 0, 0, 0 };
    if (draw->vs) sizes[0] = pkr_shader_pack_constants(draw->vs, &d->st, constants[0], sizeof constants[0]);
    if (draw->ps) sizes[1] = pkr_shader_pack_constants(draw->ps, &d->st, constants[1], sizeof constants[1]);
    if (!draw->vs || !draw->ps) {
        pkr_ff_uniforms_fill(d, &ffu);
        sizes[2] = sizeof ffu;
    }
    float port[16] = { 0 };
    float vw = (float)(d->st.viewport.w ? d->st.viewport.w : 1) * V.target_scale;
    float vh = (float)(d->st.viewport.h ? d->st.viewport.h : 1) * V.target_scale;
    /* D3D9 pixel centres sit on integer coordinates: half a pixel right and down. */
    port[0] = -1.0f; port[1] = 1.0f / vw; port[2] = 1.0f / vh;
    port[3] = draw->clip_scale;
    port[4] = draw->alpha_ref;
    port[5] = pkr_ps1_projection(&d->st, draw);
    uint32_t fc = rs[34];
    port[8] = (float)((fc >> 16) & 255) / 255.0f; port[9] = (float)((fc >> 8) & 255) / 255.0f;
    port[10] = (float)(fc & 255) / 255.0f; port[11] = 1.0f;
    port[12] = 1.0f; port[13] = 0.0f;
    ring_alloc_blocks(&V.uniforms, sizes, 4, V.ubo_align, offs);
    const void *blocks[4] = { constants[0], constants[1], &ffu, port };
    for (uint32_t b = 0; b < 4; ++b)
        if (sizes[b]) memcpy(V.uniforms.mem.map + offs[b], blocks[b], sizes[b]);
    /* ---- pipeline key */
    vk_pipe_key k;
    memset(&k, 0, sizeof k);
    k.vs_uid = vs->uid; k.ps_uid = ps->uid;
    k.has_color = t.color != NULL; k.has_depth = t.depth != NULL;
    k.cfmt = t.color ? (uint32_t)t.color->format : 0;
    k.dfmt = t.depth ? (uint32_t)t.depth->format : 0;
    k.samples = t.color ? t.color->samples : t.depth ? t.depth->samples : 1;
    k.topology = (uint8_t)topology(draw->primitive);
    k.cull = rs[22] == 2 ? 2 : rs[22] == 3 ? 3 : 1;
    int depth_ok = t.depth != NULL;
    k.ztest = depth_ok && rs[7] != 0;
    k.zwrite = k.ztest && rs[14] != 0;
    k.zfunc = (uint8_t)(rs[23] >= 1 && rs[23] <= 8 ? rs[23] - 1 : 7);
    if (depth_ok && rs[52] && has_stencil(t.depth->format)) {
        k.stencil = 1;
        k.sfail = (uint8_t)(rs[53] >= 1 && rs[53] <= 8 ? rs[53] - 1 : 0);
        k.szfail = (uint8_t)(rs[54] >= 1 && rs[54] <= 8 ? rs[54] - 1 : 0);
        k.spass = (uint8_t)(rs[55] >= 1 && rs[55] <= 8 ? rs[55] - 1 : 0);
        k.sfunc = (uint8_t)(rs[56] >= 1 && rs[56] <= 8 ? rs[56] - 1 : 7);
    }
    if (rs[27]) {
        k.blend = 1;
        k.src = (uint8_t)blend_factor(rs[19]);
        k.dst = (uint8_t)blend_factor(rs[20]);
        static const uint8_t ops[6] = { VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
            VK_BLEND_OP_MIN, VK_BLEND_OP_MAX };
        k.op = ops[rs[171] < 6 ? rs[171] : 1];
    }
    k.wmask = (uint8_t)(rs[168] & 15u);
    /* ---- vertex input: each declared input from its element, or a constant (0,0,0,1) */
    const pkr_decl *decl = &d->st.decl;
    VkBuffer vbs[9] = { 0 };
    VkDeviceSize vb_offsets[9] = { 0 };
    for (uint32_t loc = 0; loc < 16; ++loc) {
        if (!(vs->inputs & (1u << loc))) continue;
        const pkr_element *e = pkr_input_element(decl, draw->vs, loc);
        uint32_t i = k.nattr++;
        k.attr[i].loc = (uint8_t)loc;
        const pkr_buffer *b = e && e->stream < 8 ? d->st.streams[e->stream].buf : NULL;
        vk_buf *vb = b ? (vk_buf *)b->backend : NULL;
        uint32_t tbit = e && e->type < 32 ? 1u << e->type : 0;
        if (!vb || !(tbit & V.vtype_float)) {
            if (vb) {
                static uint32_t logged;
                if (!(logged & tbit)) { logged |= tbit; LOGVK("vertex element type %u has no vertex format here: constant input", e->type); }
            }
            k.attr[i].binding = 8; k.attr[i].format = 255; k.attr[i].offset = 0;
            k.bindings |= 1u << 8; k.stride[8] = 0;
            vbs[8] = V.default_vb;
            continue;
        }
        k.attr[i].binding = (uint8_t)e->stream; k.attr[i].offset = e->offset;
        k.attr[i].format = e->type;
        k.bindings |= (uint16_t)(1u << e->stream);
        k.stride[e->stream] = (uint16_t)d->st.streams[e->stream].stride;
        vb->v[vb->cur].used = V.serial;
        vbs[e->stream] = vb->v[vb->cur].buf;
        vb_offsets[e->stream] = d->st.streams[e->stream].offset;
    }
    VkPipeline pipe = pipeline_get(&k, vs, ps);
    if (!pipe) return;
    /* ---- index buffer */
    VkBuffer ib = VK_NULL_HANDLE;
    VkIndexType ib_type = VK_INDEX_TYPE_UINT16;
    if (draw->indexed) {
        const pkr_buffer *pb = d->st.indices;
        vk_buf *b = pb ? (vk_buf *)pb->backend : NULL;
        if (!b) return;
        b->v[b->cur].used = V.serial;
        ib = b->v[b->cur].buf;
        ib_type = pb->index32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    }
    /* ---- textures: shader-readable before the pass begins */
    vk_tex *views[24] = { 0 };
    VkSampler samplers[24] = { 0 };
    uint32_t used = vs->samplers | ps->samplers;
    uint64_t types = vs->sampler_types | ps->sampler_types;
    uint64_t sig = 1469598103934665603ull;
    for (uint32_t b = 4; b < 24; ++b) {
        if (!(used & (1u << b))) continue;
        uint32_t want = (uint32_t)((types >> (2 * b)) & 3u);
        const pkr_texture *pt = b < 20 ? d->st.textures[b - 4] : NULL;
        vk_tex *tx = pt ? (vk_tex *)pt->backend : NULL;
        if (!tx || !tx->view || (uint32_t)tx->kind != want || tx == t.color || tx == t.depth) {
            views[b] = &V.dummy[want < 3 ? want : 0];
            samplers[b] = sampler_for(d->st.ss[b < 20 ? b - 4 : 0], 0);
        } else {
            if (tx->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
                VkCommandBuffer cb = cb_for(tx);
                transition(cb, tx, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            tx->used = V.serial;
            views[b] = tx;
            samplers[b] = sampler_for(d->st.ss[b - 4], pt->levels > 1);
        }
        uint64_t pair[2] = { (uint64_t)(uintptr_t)views[b]->view, (uint64_t)(uintptr_t)samplers[b] };
        sig = (sig ^ fnv64(pair, sizeof pair)) * 1099511628211ull ^ b;
    }
    /* ---- the pass */
    if (!V.pass_active) pass_begin(&t, 0, NULL, NULL);
    VkCommandBuffer cb = main_cb();
    if (V.cur_pipe != pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); V.cur_pipe = pipe; }
    /* ---- descriptor set: textures change it, uniform offsets ride along */
    if (!V.cur_set || V.cur_set_sig != sig) {
        VkDescriptorSet set = descriptor_alloc(V.dsl);
        if (!set) return;
        VkDescriptorBufferInfo bufs[4] = {
            { V.uniforms.buf, 0, UBO_CONST }, { V.uniforms.buf, 0, UBO_CONST }, { V.uniforms.buf, 0, UBO_FF }, { V.uniforms.buf, 0, UBO_PORT } };
        VkDescriptorImageInfo imgs[24];
        VkWriteDescriptorSet w[25];
        uint32_t n = 0;
        /* Bindings 0..3 have different stageFlags: a write cannot span them. */
        for (uint32_t b = 0; b < 4; ++b) {
            w[n] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[n].dstSet = set; w[n].dstBinding = b; w[n].descriptorCount = 1;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; w[n].pBufferInfo = &bufs[b];
            ++n;
        }
        for (uint32_t b = 4; b < 24; ++b) {
            if (!views[b]) continue;
            imgs[b].sampler = samplers[b]; imgs[b].imageView = views[b]->view;
            imgs[b].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            w[n] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[n].dstSet = set; w[n].dstBinding = b; w[n].descriptorCount = 1;
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[n].pImageInfo = &imgs[b];
            ++n;
        }
        vkUpdateDescriptorSets(V.dev, n, w, 0, NULL);
        V.cur_set = set;
        V.cur_set_sig = sig;
    }
    for (uint32_t b = 0; b < 4; ++b) ring_reference(&V.uniforms, offs[b], sizes[b]);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.layout, 0, 1, &V.cur_set, 4, offs);
    /* ---- vertex and index buffers */
    for (uint32_t b = 0; b < 9; ++b) {
        if (!(k.bindings & (1u << b))) continue;
        if (V.cur_vb[b] != vbs[b] || V.cur_vb_off[b] != vb_offsets[b]) {
            vkCmdBindVertexBuffers(cb, b, 1, &vbs[b], &vb_offsets[b]);
            V.cur_vb[b] = vbs[b]; V.cur_vb_off[b] = vb_offsets[b];
        }
    }
    if (draw->indexed && (V.cur_ib != ib || V.cur_ib_type != ib_type)) {
        vkCmdBindIndexBuffer(cb, ib, 0, ib_type);
        V.cur_ib = ib; V.cur_ib_type = ib_type;
    }
    /* ---- dynamic state: viewport and scissor scaled to the physical target */
    float sk = V.target_scale;
    VkViewport vp = { (float)d->st.viewport.x * sk, (float)d->st.viewport.y * sk, (float)d->st.viewport.w * sk,
        (float)d->st.viewport.h * sk, d->st.viewport.minz, d->st.viewport.maxz };
    if (vp.width <= 0) vp.width = 1;
    if (vp.height <= 0) vp.height = 1;
    if (vp.minDepth < 0) vp.minDepth = 0;
    if (vp.maxDepth > 1) vp.maxDepth = 1;
    VkRect2D sc = { { 0, 0 }, { t.w, t.h } };
    if (rs[174]) {
        int32_t l = (int32_t)((float)d->st.scissor.l * sk), tp = (int32_t)((float)d->st.scissor.t * sk);
        int32_t r = (int32_t)((float)d->st.scissor.r * sk), bt = (int32_t)((float)d->st.scissor.b * sk);
        if (l < 0) l = 0;
        if (tp < 0) tp = 0;
        if (r < l) r = l;
        if (bt < tp) bt = tp;
        sc.offset.x = l; sc.offset.y = tp; sc.extent.width = (uint32_t)(r - l); sc.extent.height = (uint32_t)(bt - tp);
    }
    if (!V.dyn_valid || memcmp(&vp, &V.cur_vp, sizeof vp)) { vkCmdSetViewport(cb, 0, 1, &vp); V.cur_vp = vp; }
    if (!V.dyn_valid || memcmp(&sc, &V.cur_sc, sizeof sc)) { vkCmdSetScissor(cb, 0, 1, &sc); V.cur_sc = sc; }
    uint32_t bf = rs[193];
    if (!V.dyn_valid || bf != V.cur_blend) {
        float c[4] = { (float)((bf >> 16) & 255) / 255.0f, (float)((bf >> 8) & 255) / 255.0f, (float)(bf & 255) / 255.0f, (float)(bf >> 24) / 255.0f };
        vkCmdSetBlendConstants(cb, c);
        V.cur_blend = bf;
    }
    uint32_t ref = rs[57] & 0xFFu, cmask = rs[58] & 0xFFu, wmask = rs[59] & 0xFFu;
    if (!V.dyn_valid || ref != V.cur_ref) { vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, ref); V.cur_ref = ref; }
    if (!V.dyn_valid || cmask != V.cur_cmask) { vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, cmask); V.cur_cmask = cmask; }
    if (!V.dyn_valid || wmask != V.cur_wmask) { vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, wmask); V.cur_wmask = wmask; }
    V.dyn_valid = 1;
    if (draw->indexed) vkCmdDrawIndexed(cb, draw->count, 1, draw->start, draw->base_vertex, 0);
    else vkCmdDraw(cb, draw->count, 1, draw->start, 0);
}

/* ============================================================== copies */
static int vk_copy_backbuffer(pkr_device *d, pkr_texture *dst)
{
    (void)d;
    vk_tex *t = (vk_tex *)dst->backend;
    if (!V.ready || !t || !t->image || t->kind != PKR_TEX_2D || t->depth) return 0;
    vk_tex *bb = bb_color(d);
    pass_end();
    VkCommandBuffer cb = main_cb();
    transition(cb, bb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit = { 0 };
    blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
    blit.srcOffsets[1].x = (int32_t)bb->width; blit.srcOffsets[1].y = (int32_t)bb->height; blit.srcOffsets[1].z = 1;
    blit.dstOffsets[1].x = (int32_t)t->width; blit.dstOffsets[1].y = (int32_t)t->height; blit.dstOffsets[1].z = 1;
    /* Unfiltered like the original's StretchRect(..., D3DTEXF_NONE), as on GLES (gl_copy_backbuffer). */
    vkCmdBlitImage(cb, bb->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
        VK_FILTER_NEAREST);
    transition(cb, t, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cb, bb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    bb->used = V.serial;
    t->used = V.serial;
    return 1;
}

static int vk_copy_depth(pkr_device *d, pkr_texture *dst)
{
    vk_tex *t = (vk_tex *)dst->backend;
    vk_tex *s = d->st.depth.tex ? (vk_tex *)d->st.depth.tex->backend : bb_depth_of(d);
    if (!V.ready || !t || !t->depth || !s || !s->image || s->format != t->format || s->width != t->width || s->height != t->height) return 0;
    pass_end();
    VkCommandBuffer cb = main_cb();
    transition(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy c = { 0 };
    c.srcSubresource.aspectMask = c.dstSubresource.aspectMask = aspect_of(t);
    c.srcSubresource.layerCount = c.dstSubresource.layerCount = 1;
    c.extent.width = t->width; c.extent.height = t->height; c.extent.depth = 1;
    vkCmdCopyImage(cb, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    transition(cb, s, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    transition(cb, t, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    s->used = t->used = V.serial;
    return 1;
}

/* ============================================================ swapchain */
static void swapchain_destroy(void)
{
    for (uint32_t i = 0; i < V.sc_count; ++i) {
        if (V.sc_fbs[i]) vkDestroyFramebuffer(V.dev, V.sc_fbs[i], NULL);
        if (V.sc_views[i]) vkDestroyImageView(V.dev, V.sc_views[i], NULL);
        if (V.sc_done[i]) vkDestroySemaphore(V.dev, V.sc_done[i], NULL);
        V.sc_fbs[i] = VK_NULL_HANDLE; V.sc_views[i] = VK_NULL_HANDLE; V.sc_done[i] = VK_NULL_HANDLE;
    }
    V.sc_count = 0;
}

static int present_init(VkFormat format);

static int swapchain_create(void)
{
    if (!V.surface) return 0;
    VkSurfaceCapabilitiesKHR caps;
    VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.phys, V.surface, &caps);
    if (cr != VK_SUCCESS) { V.sc_result = cr; V.sc_failed = "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"; return 0; }
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surface, &n, NULL);
    VkSurfaceFormatKHR formats[32];
    if (n > 32) n = 32;
    vkGetPhysicalDeviceSurfaceFormatsKHR(V.phys, V.surface, &n, formats);
    VkSurfaceFormatKHR fmt = formats[0];
    for (uint32_t i = 0; i < n; ++i)
        if (formats[i].format == VK_FORMAT_R8G8B8A8_UNORM || formats[i].format == VK_FORMAT_B8G8R8A8_UNORM) { fmt = formats[i]; break; }
    /* Pre-rotation: the swapchain keeps the display's own orientation and the
     * present pass rotates the picture, so the compositor need not. */
    VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
    VkExtent2D extent = caps.currentExtent;
    LOGVK("surface caps: current %ux%u transform %X supported %X, window %ux%u", caps.currentExtent.width,
        caps.currentExtent.height, (unsigned)caps.currentTransform, (unsigned)caps.supportedTransforms, V.win_w, V.win_h);
    if (extent.width == UINT32_MAX) { extent.width = V.win_w; extent.height = V.win_h; }
    if (transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
        uint32_t w = extent.width; extent.width = extent.height; extent.height = w;
    }
    if (!(transform & (VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
                       VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)))
        transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    uint32_t pm_count = 0;
    VkPresentModeKHR modes[8];
    vkGetPhysicalDeviceSurfacePresentModesKHR(V.phys, V.surface, &pm_count, NULL);
    if (pm_count > 8) pm_count = 8;
    vkGetPhysicalDeviceSurfacePresentModesKHR(V.phys, V.surface, &pm_count, modes);
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    if (!V.sc_present_mode_fifo) {
        /* Without a limit, IMMEDIATE stands in when MAILBOX is missing (Adreno
         * reports only FIFO and IMMEDIATE): FIFO would pace at the panel. */
        int mailbox = 0, immediate = 0;
        for (uint32_t i = 0; i < pm_count; ++i) {
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) mailbox = 1;
            if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) immediate = 1;
        }
        if (mailbox) mode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (immediate && V.sc_present_unlimited) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    uint32_t count = pkr_vk_swapchain_request(caps.minImageCount, caps.maxImageCount, PKR_VK_MAX_IMAGES);
    VkCompositeAlphaFlagBitsKHR alpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ?
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = V.surface;
    ci.minImageCount = count;
    ci.imageFormat = fmt.format; ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = transform;
    ci.compositeAlpha = alpha;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = V.swapchain;
    VkSwapchainKHR sc;
    VkResult r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &sc);
    if (V.swapchain) { swapchain_destroy(); vkDestroySwapchainKHR(V.dev, V.swapchain, NULL); V.swapchain = VK_NULL_HANDLE; }
    if (r != VK_SUCCESS) {
        LOGVK("vkCreateSwapchainKHR failed: %d", (int)r);
        V.sc_result = r; V.sc_failed = "vkCreateSwapchainKHR";
        return 0;
    }
    V.swapchain = sc;
    V.sc_format = fmt.format; V.sc_extent = extent; V.sc_transform = transform;
    if (!V.present_pipe || !V.gamma_pipe || V.present_format != fmt.format) {
        if (!present_init(fmt.format)) {
            LOGVK("present pass failed");
            V.sc_result = VK_ERROR_INITIALIZATION_FAILED; V.sc_failed = "the present pass (render pass, pipeline)";
            return 0;
        }
    }
    uint32_t images = 0;
    VkResult ir = vkGetSwapchainImagesKHR(V.dev, sc, &images, NULL);
    if (!pkr_vk_swapchain_accept(ir == VK_SUCCESS, images, PKR_VK_MAX_IMAGES)) {
        /* fewer slots than images would let an acquired index run past sc_fbs/sc_done */
        LOGVK("swapchain has %u images (requested %u; result %d), more than %d: refused", images, count, (int)ir, PKR_VK_MAX_IMAGES);
        vkDestroySwapchainKHR(V.dev, sc, NULL);
        V.swapchain = VK_NULL_HANDLE;
        V.sc_result = ir != VK_SUCCESS ? ir : VK_ERROR_INITIALIZATION_FAILED; V.sc_failed = "vkGetSwapchainImagesKHR";
        return 0;
    }
    V.sc_count = images;
    ir = vkGetSwapchainImagesKHR(V.dev, sc, &V.sc_count, V.sc_images);
    if (!pkr_vk_swapchain_list_complete(ir == VK_SUCCESS, V.sc_count, images)) {
        LOGVK("vkGetSwapchainImagesKHR: %d, %u of %u images", (int)ir, V.sc_count, images);
        V.sc_count = 0;
        vkDestroySwapchainKHR(V.dev, sc, NULL);
        V.swapchain = VK_NULL_HANDLE;
        V.sc_result = ir != VK_SUCCESS ? ir : VK_ERROR_INITIALIZATION_FAILED; V.sc_failed = "vkGetSwapchainImagesKHR";
        return 0;
    }
    V.sc_result = VK_SUCCESS; V.sc_failed = NULL;
    for (uint32_t i = 0; i < V.sc_count; ++i) {
        VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        vi.image = V.sc_images[i]; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt.format;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
        check(vkCreateImageView(V.dev, &vi, NULL, &V.sc_views[i]), "vkCreateImageView (swapchain)");
        VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fi.renderPass = V.present_rp; fi.attachmentCount = 1; fi.pAttachments = &V.sc_views[i];
        fi.width = extent.width; fi.height = extent.height; fi.layers = 1;
        check(vkCreateFramebuffer(V.dev, &fi, NULL, &V.sc_fbs[i]), "vkCreateFramebuffer (swapchain)");
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(V.dev, &si, NULL, &V.sc_done[i]);
    }
    V.sc_dirty = 0;
    LOGVK("swapchain %ux%u format %d, %u images (requested %u, surface min %u max %u), transform %X, %s", extent.width,
        extent.height, (int)fmt.format, V.sc_count, count, caps.minImageCount, caps.maxImageCount, (unsigned)transform, mode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX" : "IMMEDIATE");
    return 1;
}

/* Before the first presented frame, a surface or swapchain the driver refuses for the activity's current window
 * is the launcher's renderer failure (renderer_failure.h). A window gone or replaced meanwhile, or a surface
 * reported lost / out of date, is not: the next window is taken up. */
static void swapchain_failure_check(void)
{
    VkResult r = V.sc_result;
    if (r == VK_SUCCESS || r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR || pkr_renderer_has_presented()) return;
    uint32_t serial = 0;
    void *current = void_android_window_current(&serial, 0);
    if (!current || !V.window || serial != V.window_serial) return;
    char reason[220];
    snprintf(reason, sizeof reason, "Vulkan (%s, %s driver): %s failed (VkResult %d) before the first frame", V.props.deviceName,
        pkr_vk_driver_name(V.driver), V.sc_failed ? V.sc_failed : "the swapchain", (int)r);
    if (r == VK_ERROR_DEVICE_LOST) pkr_renderer_lost(reason);
    pkr_renderer_failed(reason, 0);
}

/* The window the activity shows now; a new one replaces surface and swapchain. */
static void follow_window(void)
{
    uint32_t serial = 0;
    (void)void_android_window_current(&serial, 0);
    if (serial == V.window_serial && V.window_serial) return;
    vkDeviceWaitIdle(V.dev);
    if (V.swapchain) { swapchain_destroy(); vkDestroySwapchainKHR(V.dev, V.swapchain, NULL); V.swapchain = VK_NULL_HANDLE; }
    if (V.surface) { vkDestroySurfaceKHR(V.instance, V.surface, NULL); V.surface = VK_NULL_HANDLE; }
    if (V.window) { void_android_window_release(V.window); V.window = NULL; }
    ANativeWindow *window = (ANativeWindow *)void_android_window_current(&serial, 0);
    V.window_serial = serial;
    if (window) {
        ANativeWindow_acquire(window);
        V.window = window;
        V.win_w = (uint32_t)ANativeWindow_getWidth(window);
        V.win_h = (uint32_t)ANativeWindow_getHeight(window);
        VkAndroidSurfaceCreateInfoKHR si = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR };
        si.window = window;
        VkResult sr = vkCreateAndroidSurfaceKHR(V.instance, &si, NULL, &V.surface);
        if (sr == VK_SUCCESS) swapchain_create();
        else { LOGVK("vkCreateAndroidSurfaceKHR failed"); V.sc_result = sr; V.sc_failed = "vkCreateAndroidSurfaceKHR"; }
        LOGVK("presenting into window %ux%u (serial %u)", V.win_w, V.win_h, serial);
    }
    void_android_window_ack(serial);
    swapchain_failure_check();
}

/* =============================================================== present */
static void present_corners(uint32_t sw, uint32_t sh, float pos[8])
{
    int32_t x, y, w, h;
    pkr_fit(sw, sh, V.win_w, V.win_h, &x, &y, &w, &h);
    /* corners top-left, top-right, bottom-left, bottom-right in the window's NDC (y down) */
    float l = 2.0f * (float)x / (float)V.win_w - 1.0f, r = 2.0f * (float)(x + w) / (float)V.win_w - 1.0f;
    float t = 2.0f * (float)y / (float)V.win_h - 1.0f, b = 2.0f * (float)(y + h) / (float)V.win_h - 1.0f;
    float c[8] = { l, t, r, t, l, b, r, b };
    for (int i = 0; i < 4; ++i) {
        float px = c[2 * i], py = c[2 * i + 1], ox = px, oy = py;
        switch (V.sc_transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: ox = -py; oy = px; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: ox = -px; oy = -py; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: ox = py; oy = -px; break;
        default: break;
        }
        pos[2 * i] = ox; pos[2 * i + 1] = oy;
    }
}

static void slot_next(void)
{
    V.cur = (V.cur + 1) % FRAMES;
    slot_wait(V.cur);
    slot_begin();
}

static void vk_ui_promote(pkr_device *d);
static int vk_fsr(vk_tex *src, vk_tex *dst, vk_tex *mid);

static int vk_gamma_prepare(const pkr_device *d, vk_slot *s)
{
    if (s->gamma_generation == d->gamma_generation) return 1;
    vk_tex *lut = &s->gamma_lut;
    static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
    if (!lut->image && !tex_init(lut, PKR_TEX_2D, VK_FORMAT_R8G8_UNORM,
        PKR_GAMMA_ENTRIES, 1, 1, 1, identity, 0, 0, 1, 0)) return 0;
    if (!lut->view) return 0;
    /* This slot's fence has signaled. The staging ring tracks the new upload's serial. */
    uint32_t offset = ring_alloc(&V.staging, 2 * PKR_GAMMA_ENTRIES, 16);
    pkr_gamma_pack(d->gamma_ramp, V.staging.mem.map + offset);
    VkCommandBuffer cb = pre_cb();
    transition(cb, lut, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy = { 0 };
    copy.bufferOffset = offset;
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = (VkExtent3D){ PKR_GAMMA_ENTRIES, 1, 1 };
    ring_reference(&V.staging, offset, 2 * PKR_GAMMA_ENTRIES);
    vkCmdCopyBufferToImage(cb, V.staging.buf, lut->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    transition(cb, lut, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    s->gamma_generation = d->gamma_generation;
    return 1;
}

static void vk_present(pkr_device *d)
{
    if (!V.ready) return;
    follow_window();
    /* the shown buffer: the interface one when the frame is split */
    vk_tex *show = &V.bb;
    if (d->ui_split && V.ui.image) {
        if (!d->ui_promoted) { vk_ui_promote(d); d->ui_promoted = 1; }
        show = &V.ui;
    }
    pass_end();
    if (pkr_fsr_ui() && V.win_w && V.win_h) {
        int32_t fx, fy, fw, fh;
        pkr_fit(show->width, show->height, V.win_w, V.win_h, &fx, &fy, &fw, &fh);
        if ((uint32_t)fw > show->width || (uint32_t)fh > show->height) {
            if (!V.fsr_out.image || V.fsr_out.width != (uint32_t)fw || V.fsr_out.height != (uint32_t)fh) {
                static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
                if (V.fsr_out.image) tex_release(&V.fsr_out);
                tex_init(&V.fsr_out, PKR_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM, (uint32_t)fw, (uint32_t)fh, 1, 1, identity, 1, 0, 1, 0);
            }
            if (V.fsr_out.image && vk_fsr(show, &V.fsr_out, &V.fsr_mid[1])) show = &V.fsr_out;
        }
    }
    int fifo = pkr_pace_swap_interval() != 0;
    if (fifo != V.sc_present_mode_fifo) { V.sc_present_mode_fifo = fifo; V.sc_dirty = 1; }
    int unlimited = pkr_pace_unlimited();
    if (unlimited != V.sc_present_unlimited) { V.sc_present_unlimited = unlimited; V.sc_dirty = 1; }
    if (V.swapchain && V.sc_dirty) { vkDeviceWaitIdle(V.dev); swapchain_create(); swapchain_failure_check(); }
    vk_slot *s = &V.slots[V.cur];
    uint32_t image = UINT32_MAX;
    VkResult r = VK_ERROR_OUT_OF_DATE_KHR;
    if (V.swapchain) {
        void_blocking_begin();
        r = vkAcquireNextImageKHR(V.dev, V.swapchain, UINT64_MAX, s->acquire, VK_NULL_HANDLE, &image);
        void_blocking_end();
        if (r == VK_ERROR_OUT_OF_DATE_KHR) { V.sc_dirty = 1; image = UINT32_MAX; }
        if (r == VK_ERROR_DEVICE_LOST) check(r, "vkAcquireNextImageKHR");
    }
    if (image == UINT32_MAX || (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)) {
        /* no window: the frame still completes, paced like a display */
        slot_submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
        slot_next();
        pipeline_cache_save();
        void_blocking_begin();
        usleep(16000);
        void_blocking_end();
        return;
    }
    if (r == VK_SUBOPTIMAL_KHR) V.sc_dirty = 1;
    if (!pkr_vk_acquired_index_ok(image, V.sc_count)) {
        /* cannot happen with the real image count above; never index past the arrays */
        static int logged;
        if (!logged++) LOGVK("vkAcquireNextImageKHR returned image %u of %u: swapchain recreated", image, V.sc_count);
        slot_submit(s->acquire, VK_NULL_HANDLE);
        slot_next();
        V.sc_dirty = 1;
        return;
    }
    VkCommandBuffer cb = main_cb();
    transition(cb, show, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    show->used = V.serial;
    int gamma = !d->gamma_identity && vk_gamma_prepare(d, s);
    VkPipelineLayout layout = gamma ? V.gamma_layout : V.present_layout;
    VkClearValue black = { 0 };
    black.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = V.present_rp; bi.framebuffer = V.sc_fbs[image];
    bi.renderArea.extent = V.sc_extent;
    bi.clearValueCount = 1; bi.pClearValues = &black;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    VkDescriptorSet set = descriptor_alloc(gamma ? V.gamma_dsl : V.present_dsl);
    if (set) {
        VkDescriptorImageInfo ii[2];
        VkWriteDescriptorSet writes[2];
        int count = gamma ? 2 : 1;
        for (int i = 0; i < count; ++i) {
            ii[i] = (VkDescriptorImageInfo){ i ? V.gamma_sampler : V.present_sampler, i ? s->gamma_lut.view : show->view,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            writes[i] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            writes[i].dstSet = set; writes[i].dstBinding = (uint32_t)i; writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[i].pImageInfo = &ii[i];
        }
        vkUpdateDescriptorSets(V.dev, count, writes, 0, NULL);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, gamma ? V.gamma_pipe : V.present_pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
        VkViewport vp = { 0, 0, (float)V.sc_extent.width, (float)V.sc_extent.height, 0, 1 };
        VkRect2D sc = { { 0, 0 }, V.sc_extent };
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        float pos[8];
        present_corners(show->width, show->height, pos);
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pos, pos);
        vkCmdDraw(cb, 4, 1, 0, 0);
    }
    vkCmdEndRenderPass(cb);
    if (show->is_bb) transition(cb, show, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    V.cur_pipe = VK_NULL_HANDLE;
    V.cur_set = VK_NULL_HANDLE;
    slot_submit(s->acquire, V.sc_done[image]);
    pkr_pace_frame();
    VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
    pi.waitSemaphoreCount = 1; pi.pWaitSemaphores = &V.sc_done[image];
    pi.swapchainCount = 1; pi.pSwapchains = &V.swapchain; pi.pImageIndices = &image;
    void_blocking_begin();
    r = vkQueuePresentKHR(V.queue, &pi);
    void_blocking_end();
    if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) pkr_record_present();
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) V.sc_dirty = 1;
    else check(r, "vkQueuePresentKHR");
    slot_next();
    if (V.pipes_new && (d->frame % 600) == 0) pipeline_cache_save();
}

/* ============================================================== queries */
static void *vk_query_create(pkr_device *d) { (void)d; return calloc(1, sizeof(vk_query)); }

static void vk_query_begin(pkr_device *d, pkr_query *q)
{
    vk_query *vq = (vk_query *)q->backend;
    if (!V.ready || !vq || !query_begin_ok(V.qpool != VK_NULL_HANDLE, V.qnext[V.cur])) {
        /* Drop a serial from a pool that no longer exists. Do not Begin/End. */
        if (!V.qpool) {
            if (vq) query_clear_stale(&vq->serial, &vq->active);
            if (open_query && open_query != vq) query_clear_stale(&open_query->serial, &open_query->active);
            open_query = NULL;
        }
        return;
    }
    vk_target t;
    target_select(d, &t);
    if (!V.pass_active) pass_begin(&t, 0, NULL, NULL);
    if (open_query) { vkCmdEndQuery(main_cb(), V.qpool, open_query->index); open_query->active = 0; }
    vq->index = (uint32_t)V.cur * (uint32_t)PKR_QUERY_SLICE + V.qnext[V.cur]++;
    vq->serial = V.serial;
    vq->active = 1; vq->split = 0;
    vkCmdBeginQuery(main_cb(), V.qpool, vq->index, 0);
    open_query = vq;
}

static void vk_query_end(pkr_device *d, pkr_query *q)
{
    (void)d;
    vk_query *vq = (vk_query *)q->backend;
    if (!vq) return;
    if (!V.qpool) {
        query_clear_stale(&vq->serial, &vq->active);
        if (open_query == vq) open_query = NULL;
        return;
    }
    if (!vq->active) return;
    if (open_query == vq && V.pass_active) vkCmdEndQuery(main_cb(), V.qpool, vq->index);
    if (open_query == vq) open_query = NULL;
    vq->active = 0;
}

static int vk_query_result(pkr_device *d, pkr_query *q, int *visible)
{
    (void)d;
    vk_query *vq = (vk_query *)q->backend;
    if (!vq) { *visible = 1; return 1; }
    if (!V.qpool) {
        vq->split = 0;
        return query_result_no_pool(&vq->serial, &vq->active, visible);
    }
    if (!vq->serial) { *visible = 1; return 1; }
    if (vq->serial > V.completed) return 0;
    uint32_t value = 0;
    VkResult r = vkGetQueryPoolResults(V.dev, V.qpool, vq->index, 1, sizeof value, &value, sizeof value, 0);
    if (r == VK_NOT_READY) return 0;
    *visible = r != VK_SUCCESS || vq->split || value != 0;
    return 1;
}

static void vk_query_destroy(pkr_device *d, pkr_query *q)
{
    (void)d;
    if (open_query == q->backend) {
        /* the pass still has it open: an unpaired vkCmdBeginQuery makes the command buffer invalid */
        if (V.qpool && V.pass_active) vkCmdEndQuery(main_cb(), V.qpool, open_query->index);
        open_query = NULL;
    }
    free(q->backend);
    q->backend = NULL;
}

static uint8_t *vk_read_backbuffer(pkr_device *d, uint32_t *w, uint32_t *h)
{
    vk_tex *bb = bb_color(d);
    if (!V.ready || !bb->image) return NULL;
    uint32_t size;
    uint8_t *px = readback(bb, &size);
    if (!px) return NULL;
    uint8_t *copy = (uint8_t *)malloc(size);
    memcpy(copy, px, size);
    *w = bb->width; *h = bb->height;
    return copy;
}

/* ======================================================== back buffer */
static void hit_release_history(void)
{
    for (int layer = 0; layer < 2; ++layer)
        for (int slot = 0; slot < 2; ++slot) tex_release(&V.hit_history[layer][slot]);
}

static int vk_set_mode(pkr_device *d)
{
    if (!V.ready) return 0;
    pass_end();
    hit_release_history();
    if (V.bb.image) { tex_release(&V.bb); tex_release(&V.bb_depth); }
    if (V.ui.image) { tex_release(&V.ui); tex_release(&V.ui_depth); }
    pkr_scene_dimensions(d, &V.bb_w, &V.bb_h);
    if (V.bb_w < 8) V.bb_w = 8;
    if (V.bb_h < 8) V.bb_h = 8;
    if (d->samples > 1) {
        static int logged;
        if (!logged++) LOGVK("multisampling is not implemented in the Vulkan backend yet: %u samples off", d->samples);
        d->samples = 0;
    }
    static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
    if (!tex_init(&V.bb, PKR_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM, V.bb_w, V.bb_h, 1, 1, identity, 1, 0, 1, 0)) return 0;
    if (!tex_init(&V.bb_depth, PKR_TEX_2D, V.depth_format, V.bb_w, V.bb_h, 1, 1, identity, 0, 1, 1, 0)) return 0;
    V.bb.is_bb = 1;
    V.bb_depth.is_bb = 1;
    d->ui_split = V.bb_w < d->bb_width && V.bb_h < d->bb_height;
    if (d->ui_split) {
        if (!tex_init(&V.ui, PKR_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM, d->bb_width, d->bb_height, 1, 1, identity, 1, 0, 1, 0) ||
            !tex_init(&V.ui_depth, PKR_TEX_2D, V.depth_format, d->bb_width, d->bb_height, 1, 1, identity, 0, 1, 1, 0)) {
            d->ui_split = 0;
        } else { V.ui.is_bb = 1; V.ui_depth.is_bb = 1; }
    }
    LOGVK("back buffer %ux%u (interface %ux%u%s)", V.bb_w, V.bb_h, d->bb_width, d->bb_height, d->ui_split ? ", separate" : "");
    return 1;
}

/* ================================================================ init */
/* The present pass: shaders/present.vert, present.frag (built into the library). */
static VkShaderModule raw_module(int which)
{
    const pkr_lib_builtin *b = &pkr_shader_library.builtins[which];
    return words_module(pkr_shader_library.spv + b->spv, b->spv_words);
}

static int present_init(VkFormat format)
{
    if (V.present_pipe) { vkDestroyPipeline(V.dev, V.present_pipe, NULL); V.present_pipe = VK_NULL_HANDLE; }
    if (V.gamma_pipe) { vkDestroyPipeline(V.dev, V.gamma_pipe, NULL); V.gamma_pipe = VK_NULL_HANDLE; }
    if (V.present_rp) { vkDestroyRenderPass(V.dev, V.present_rp, NULL); V.present_rp = VK_NULL_HANDLE; }
    V.present_format = format;
    VkAttachmentDescription at = { 0 };
    at.format = format;
    at.samples = VK_SAMPLE_COUNT_1_BIT;
    at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    at.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; at.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0 };
    sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &ref;
    VkSubpassDependency dep = { 0 };
    dep.srcSubpass = VK_SUBPASS_EXTERNAL; dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; dep.srcAccessMask = 0;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rci.attachmentCount = 1; rci.pAttachments = &at; rci.subpassCount = 1; rci.pSubpasses = &sp;
    rci.dependencyCount = 1; rci.pDependencies = &dep;
    if (vkCreateRenderPass(V.dev, &rci, NULL, &V.present_rp) != VK_SUCCESS) return 0;
    VkDescriptorSetLayoutBinding b[] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 1; dci.pBindings = b;
    if (!V.present_dsl && vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.present_dsl) != VK_SUCCESS) return 0;
    dci.bindingCount = 2;
    if (!V.gamma_dsl && vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.gamma_dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 32 };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.present_dsl; lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &pr;
    if (!V.present_layout && vkCreatePipelineLayout(V.dev, &lci, NULL, &V.present_layout) != VK_SUCCESS) return 0;
    lci.pSetLayouts = &V.gamma_dsl;
    if (!V.gamma_layout && vkCreatePipelineLayout(V.dev, &lci, NULL, &V.gamma_layout) != VK_SUCCESS) return 0;
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (!V.present_sampler && vkCreateSampler(V.dev, &sci, NULL, &V.present_sampler) != VK_SUCCESS) return 0;
    sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
    if (!V.gamma_sampler && vkCreateSampler(V.dev, &sci, NULL, &V.gamma_sampler) != VK_SUCCESS) return 0;
    VkShaderModule vs = raw_module(PKR_BUILTIN_PRESENT_VS), fs = raw_module(PKR_BUILTIN_PRESENT_PS);
    VkShaderModule gamma_fs = raw_module(PKR_BUILTIN_PRESENT_GAMMA_PS);
    if (!vs || !fs || !gamma_fs) {
        vkDestroyShaderModule(V.dev, gamma_fs, NULL);
        vkDestroyShaderModule(V.dev, fs, NULL);
        vkDestroyShaderModule(V.dev, vs, NULL);
        return 0;
    }
    VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                              { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp; ci.pRasterizationState = &rs; ci.pMultisampleState = &ms; ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy; ci.layout = V.present_layout; ci.renderPass = V.present_rp;
    /* Same constant for both variants. Identity uses present_pipe and must
       decode on an sRGB target too, or the store encodes the sample twice. */
    VkBool32 srgb = format == VK_FORMAT_R8G8B8_SRGB || format == VK_FORMAT_B8G8R8_SRGB ||
        format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB ||
        format == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
    VkSpecializationMapEntry entry = { 0, 0, sizeof srgb };
    VkSpecializationInfo spec = { 1, &entry, sizeof srgb, &srgb };
    st[1].pSpecializationInfo = &spec;
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &V.present_pipe);
    if (r == VK_SUCCESS) {
        st[1].module = gamma_fs;
        ci.layout = V.gamma_layout;
        r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &V.gamma_pipe);
    }
    vkDestroyShaderModule(V.dev, gamma_fs, NULL);
    vkDestroyShaderModule(V.dev, vs, NULL);
    vkDestroyShaderModule(V.dev, fs, NULL);
    return r == VK_SUCCESS;
}

/* Full-screen post-processing pipelines have no vertex bindings or depth writes. */
static VkPipeline fullscreen_pipeline(VkShaderModule vs, VkShaderModule fs, VkPrimitiveTopology topology,
    VkPipelineLayout layout, VkRenderPass pass, int blend)
{
    if (!pass) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                              { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
    st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
    st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = topology;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    if (blend) {
        cba.blendEnable = VK_TRUE;
        cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    } else cba.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    ci.stageCount = 2; ci.pStages = st; ci.pVertexInputState = &vi; ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp; ci.pRasterizationState = &rs; ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds; ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy; ci.layout = layout; ci.renderPass = pass;
    VkPipeline pipe = VK_NULL_HANDLE;
    check(vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &pipe), "vkCreateGraphicsPipelines (fullscreen)");
    return pipe;
}

/* ================================================================ FSR1 */
static int vk_fsr_init(void)
{
    if (V.fsr_state) return V.fsr_state > 0;
    V.fsr_state = -1;
    if (!V.present_dsl) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64 };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.present_dsl; lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(V.dev, &lci, NULL, &V.fsr_layout) != VK_SUCCESS) return 0;
    VkShaderModule vs = raw_module(PKR_BUILTIN_FSR_VS);
    if (!vs) return 0;
    for (int i = 0; i < 2; ++i) {
        VkShaderModule fs = raw_module(i ? PKR_BUILTIN_FSR_RCAS : PKR_BUILTIN_FSR_EASU);
        if (!fs) { vkDestroyShaderModule(V.dev, vs, NULL); return 0; }
        V.fsr_pipe[i] = fullscreen_pipeline(vs, fs, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, V.fsr_layout,
            compat_pass(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, 1), 0);
        vkDestroyShaderModule(V.dev, fs, NULL);
        if (!V.fsr_pipe[i]) { vkDestroyShaderModule(V.dev, vs, NULL); return 0; }
    }
    vkDestroyShaderModule(V.dev, vs, NULL);
    V.fsr_state = 1;
    pkr_fsr_note(1);
    LOGVK("FSR1 EASU + RCAS ready, world %s, interface %s", pkr_fsr_world() ? "on" : "off", pkr_fsr_ui() ? "on" : "off");
    return 1;
}

/* One FSR1 pass: `src` sampled, `dst` written whole (its old contents are not loaded). */
static void vk_fsr_pass(int rcas, vk_tex *src, vk_tex *dst, const uint32_t *con, uint32_t bytes)
{
    VkCommandBuffer cb = main_cb();
    transition(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vk_rp_key k;
    memset(&k, 0, sizeof k);
    k.cfmt = dst->format; k.samples = 1;
    k.cload = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    k.cinit = VK_IMAGE_LAYOUT_UNDEFINED;
    k.cfinal = dst->is_bb ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkRenderPass rp = render_pass(&k);
    VkFramebuffer fb = framebuffer(dst->att[0], VK_NULL_HANDLE, dst->width, dst->height, compat_pass(dst->format, VK_FORMAT_UNDEFINED, 1));
    VkDescriptorSet set = descriptor_alloc(V.present_dsl);
    if (!set) return;
    VkDescriptorImageInfo ii = { V.present_sampler, src->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstSet = set; w.dstBinding = 0; w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.dev, 1, &w, 0, NULL);
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = rp; bi.framebuffer = fb;
    bi.renderArea.extent.width = dst->width; bi.renderArea.extent.height = dst->height;
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.fsr_pipe[rcas]);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.fsr_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, V.fsr_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, bytes, con);
    VkViewport vp = { 0, 0, (float)dst->width, (float)dst->height, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { dst->width, dst->height } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdDraw(cb, 4, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    dst->layout = k.cfinal;
    src->used = dst->used = V.serial;
    V.cur_pipe = VK_NULL_HANDLE; V.cur_set = VK_NULL_HANDLE; V.dyn_valid = 0;
}

/* EASU from `src` into `mid` (the output size), RCAS into `dst`. */
static int vk_fsr(vk_tex *src, vk_tex *dst, vk_tex *mid)
{
    if (!vk_fsr_init()) return 0;
    if (!mid->image || mid->width != dst->width || mid->height != dst->height) {
        static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
        if (mid->image) tex_release(mid);
        if (!tex_init(mid, PKR_TEX_2D, VK_FORMAT_R8G8B8A8_UNORM, dst->width, dst->height, 1, 1, identity, 1, 0, 1, 0)) return 0;
    }
    uint32_t easu[16], rcas[4];
    pkr_fsr_constants(src->width, src->height, dst->width, dst->height, easu, rcas);
    pass_end();
    vk_fsr_pass(0, src, mid, easu, 64);
    vk_fsr_pass(1, mid, dst, rcas, 16);
    return 1;
}

/* ============================================================= hit blur */
static VkPipeline hit_pipeline(VkShaderModule vs, int shader, VkFormat depth, int blend)
{
    VkShaderModule fs = raw_module(shader);
    if (!fs) return VK_NULL_HANDLE;
    VkPipeline pipe = fullscreen_pipeline(vs, fs, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, V.hit_layout,
        compat_pass(VK_FORMAT_R8G8B8A8_UNORM, depth, 1), blend);
    vkDestroyShaderModule(V.dev, fs, NULL);
    return pipe;
}

static int vk_hit_init(void)
{
    if (V.hit_state) return V.hit_state > 0;
    V.hit_state = -1;
    VkDescriptorSetLayoutBinding binds[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 2; dci.pBindings = binds;
    if (vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.hit_dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(float) };
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.hit_dsl; lci.pushConstantRangeCount = 1; lci.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(V.dev, &lci, NULL, &V.hit_layout) != VK_SUCCESS) return 0;
    const uint32_t linear_clamp[14] = { [1] = 3, [2] = 3, [3] = 3, [5] = 2, [6] = 2 };
    V.hit_sampler = sampler_for(linear_clamp, 0);
    if (!V.hit_sampler) return 0;
    VkShaderModule vs = raw_module(PKR_BUILTIN_HIT_VS);
    if (!vs) return 0;
    V.hit_reduce = hit_pipeline(vs, PKR_BUILTIN_HIT_REDUCE_PS, VK_FORMAT_UNDEFINED, 0);
    V.hit_blend[0] = hit_pipeline(vs, PKR_BUILTIN_HIT_BLEND_PS, VK_FORMAT_UNDEFINED, 1);
    V.hit_blend[1] = hit_pipeline(vs, PKR_BUILTIN_HIT_BLEND_PS, V.depth_format, 1);
    vkDestroyShaderModule(V.dev, vs, NULL);
    if (!V.hit_reduce || !V.hit_blend[0] || !V.hit_blend[1]) return 0;
    V.hit_state = 1;
    ++V.pipes_new;
    return 1;
}

static VkDescriptorSet hit_descriptor(const vk_tex *src, const vk_tex *second)
{
    VkDescriptorSet set = descriptor_alloc(V.hit_dsl);
    if (!set) return VK_NULL_HANDLE;
    VkDescriptorImageInfo images[2] = {
        { V.hit_sampler, src->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { V.hit_sampler, second->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet writes[2];
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[i].dstSet = set; writes[i].dstBinding = i; writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(V.dev, 2, writes, 0, NULL);
    return set;
}

static void hit_draw(VkCommandBuffer cb, VkPipeline pipe, VkDescriptorSet set, const float params[4], uint32_t w, uint32_t h)
{
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, V.hit_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, V.hit_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(float), params);
    VkViewport vp = { 0, 0, (float)w, (float)h, 0, 1 };
    VkRect2D sc = { { 0, 0 }, { w, h } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdDraw(cb, 3, 1, 0, 0);
}

static int vk_hit_blur(pkr_device *d, unsigned slot, float history_weight, float strength)
{
    if (!V.ready) return 0;
    vk_tex *src = bb_color(d);
    if (!src->view || (src->layout == VK_IMAGE_LAYOUT_UNDEFINED && (!V.pass_active || V.pass.color != src))) return 0;
    if (!vk_hit_init()) return 0;
    vk_tex *history = V.hit_history[src == &V.ui];
    vk_tex *dst = &history[slot];
    vk_tex *prev = &history[slot ^ 1u];
    if (!dst->image) {
        static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
        uint32_t width, height;
        pkr_hit_blur_size(src->width, src->height, &width, &height);
        if (!tex_init(dst, PKR_TEX_2D, src->format, width, height, 1, 1, identity, 1, 0, 1, 0) || !dst->view || !dst->att[0]) {
            tex_release(dst);
            V.hit_state = -1;
            return 0;
        }
    }
    if (prev->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) history_weight = 0.0f;

    vk_rp_key key = { 0 };
    key.cfmt = dst->format; key.samples = 1;
    key.cload = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    key.cinit = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    key.cfinal = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkRenderPass reduced_pass = render_pass(&key);
    VkFramebuffer reduced_fb = framebuffer(dst->att[0], VK_NULL_HANDLE, dst->width, dst->height,
        compat_pass(dst->format, VK_FORMAT_UNDEFINED, 1));
    if (!reduced_pass || !reduced_fb) return 0;

    VkDescriptorSet reduce = hit_descriptor(src, history_weight > 0.0f ? prev : src);
    VkDescriptorSet blend = hit_descriptor(dst, dst);
    if (!reduce || !blend) return 0;

    pass_end();
    VkCommandBuffer cb = main_cb();
    transition(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    transition(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderPassBeginInfo bi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    bi.renderPass = reduced_pass; bi.framebuffer = reduced_fb;
    bi.renderArea.extent = (VkExtent2D){ dst->width, dst->height };
    vkCmdBeginRenderPass(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    const float params[4] = { 0.25f / (float)dst->width, 0.25f / (float)dst->height, history_weight, strength };
    hit_draw(cb, V.hit_reduce, reduce, params, dst->width, dst->height);
    vkCmdEndRenderPass(cb);
    dst->layout = key.cfinal;
    src->used = dst->used = V.serial;
    if (history_weight > 0.0f) prev->used = V.serial;

    /* Resume the scene/interface pass so that following draws share its colour and depth tiles. */
    vk_target target;
    wanted_target(d, &target);
    if (target.color != src || target.w != src->width || target.h != src->height)
        target = (vk_target){ .color = src, .w = src->width, .h = src->height };
    transition(cb, src, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    pass_begin(&target, 0, NULL, NULL);
    hit_draw(cb, V.hit_blend[target.depth != NULL], blend, params, target.w, target.h);
    V.cur_pipe = VK_NULL_HANDLE;
    V.cur_set = VK_NULL_HANDLE;
    V.dyn_valid = 0;
    return 1;
}

/* The first pre-transformed draw of a frame: the scene goes up into the interface buffer. */
static void vk_ui_promote(pkr_device *d)
{
    (void)d;
    if (!V.ready || !V.ui.image) return;
    pass_end();
    VkCommandBuffer cb = main_cb();
    if (!(pkr_fsr_world() && vk_fsr(&V.bb, &V.ui, &V.fsr_mid[0]))) {
        transition(cb, &V.bb, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(cb, &V.ui, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit = { 0 };
        blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
        blit.srcOffsets[1].x = (int32_t)V.bb.width; blit.srcOffsets[1].y = (int32_t)V.bb.height; blit.srcOffsets[1].z = 1;
        blit.dstOffsets[1].x = (int32_t)V.ui.width; blit.dstOffsets[1].y = (int32_t)V.ui.height; blit.dstOffsets[1].z = 1;
        vkCmdBlitImage(cb, V.bb.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.ui.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_LINEAR);
        transition(cb, &V.ui, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        transition(cb, &V.bb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    /* the HUD may still test against the scene's depth */
    if (V.depth_blit && V.ui_depth.image) {
        transition(cb, &V.bb_depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        transition(cb, &V.ui_depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit = { 0 };
        blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = aspect_of(&V.bb_depth);
        blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
        blit.srcOffsets[1].x = (int32_t)V.bb_depth.width; blit.srcOffsets[1].y = (int32_t)V.bb_depth.height; blit.srcOffsets[1].z = 1;
        blit.dstOffsets[1].x = (int32_t)V.ui_depth.width; blit.dstOffsets[1].y = (int32_t)V.ui_depth.height; blit.dstOffsets[1].z = 1;
        vkCmdBlitImage(cb, V.bb_depth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, V.ui_depth.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        transition(cb, &V.ui_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        transition(cb, &V.bb_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    }
    V.bb.used = V.ui.used = V.bb_depth.used = V.ui_depth.used = V.serial;
}

static int dummies_init(void)
{
    static const uint8_t identity[4] = { PKR_SW_R, PKR_SW_G, PKR_SW_B, PKR_SW_A };
    static const uint8_t black[4 * 6] = { 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255 };
    for (int k = 0; k < 3; ++k) {
        if (!tex_init(&V.dummy[k], k, VK_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, identity, 0, 0, 1, 0)) return 0;
        uint32_t at = ring_alloc(&V.staging, sizeof black, 16);
        memcpy(V.staging.mem.map + at, black, sizeof black);
        transition(pre_cb(), &V.dummy[k], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy c = { 0 };
        c.bufferOffset = at;
        c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        c.imageSubresource.layerCount = V.dummy[k].layers;
        c.imageExtent.width = 1; c.imageExtent.height = 1; c.imageExtent.depth = 1;
        vkCmdCopyBufferToImage(pre_cb(), V.staging.buf, V.dummy[k].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        transition(pre_cb(), &V.dummy[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    /* the constant vertex attribute (0,0,0,1) of inputs the declaration lacks */
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = 16; bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (vkCreateBuffer(V.dev, &bi, NULL, &V.default_vb) != VK_SUCCESS) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(V.dev, V.default_vb, &req);
    if (!mem_alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1, &V.default_vb_mem)) return 0;
    vkBindBufferMemory(V.dev, V.default_vb, V.default_vb_mem.mem, V.default_vb_mem.offset);
    static const float one[4] = { 0, 0, 0, 1 };
    memcpy(V.default_vb_mem.map, one, sizeof one);
    return 1;
}

/* A block format the backend may upload and sample with filtering (optimal tiling). */
static int format_sampled(VkFormat format)
{
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    vkGetPhysicalDeviceFormatProperties(V.phys, format, &fp);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    return (fp.optimalTilingFeatures & need) == need;
}

static void vk_close_instance(void)
{
    if (V.dev && vkDestroyDevice) vkDestroyDevice(V.dev, NULL);
    for (int i = 0; i < FRAMES; ++i) {
        free(V.slots[i].dpools); V.slots[i].dpools = NULL;
        V.slots[i].dpool_count = V.slots[i].dpool_cur = V.slots[i].dpool_capacity = 0;
    }
    if (V.instance && vkDestroyInstance) vkDestroyInstance(V.instance, NULL);
    V.dev = VK_NULL_HANDLE; V.instance = VK_NULL_HANDLE; V.phys = VK_NULL_HANDLE;
}

/* The instance, the physical device and the logical device of one driver. 0 with a log line when
 * the driver cannot run the backend or is not the driver that was asked for. */
static int vk_open_device(int kind, VkPhysicalDeviceFeatures *have_out)
{
    char error[700];
    PFN_vkGetInstanceProcAddr gipa = pkr_vk_open(kind, error, sizeof error);
    if (!gipa) { LOGVK("%s", error); pkr_fail_note("%s", error); return 0; }
#define PKR_VK_LOAD(name) name = (PFN_##name)gipa(NULL, #name);
    PKR_VK_GLOBAL(PKR_VK_LOAD)
#undef PKR_VK_LOAD
    if (!vkCreateInstance) {
        LOGVK("%s driver: no vkCreateInstance", pkr_vk_driver_name(kind));
        pkr_fail_note("%s Vulkan driver: no vkCreateInstance", pkr_vk_driver_name(kind));
        return 0;
    }
    /* Vulkan 1.0 has no vkEnumerateInstanceVersion, and a 1.0 instance refuses a newer apiVersion.
     * The backend uses Vulkan 1.0 only (its SPIR-V is 1.0), so 1.1 is asked for merely where it exists. */
    PFN_vkEnumerateInstanceVersion instance_version = (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion");
    V.instance_version = VK_API_VERSION_1_0;
    if (instance_version) instance_version(&V.instance_version);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "Painkiller"; app.pEngineName = "PainEngine native renderer";
    app.apiVersion = V.instance_version >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    const char *iext[2] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME };
    VkInstanceCreateInfo ii = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ii.pApplicationInfo = &app; ii.enabledExtensionCount = 2; ii.ppEnabledExtensionNames = iext;
    VkResult r = vkCreateInstance(&ii, NULL, &V.instance);
    if (r != VK_SUCCESS) {
        LOGVK("%s driver: vkCreateInstance failed: %d", pkr_vk_driver_name(kind), (int)r);
        pkr_fail_note("%s Vulkan driver: vkCreateInstance failed (VkResult %d)", pkr_vk_driver_name(kind), (int)r);
        V.instance = VK_NULL_HANDLE;
        return 0;
    }
#define PKR_VK_LOAD(name) name = (PFN_##name)gipa(V.instance, #name);
    PKR_VK_INSTANCE(PKR_VK_LOAD)
#undef PKR_VK_LOAD
#define PKR_VK_CHECK(name) if (!name) { LOGVK("%s driver lacks %s", pkr_vk_driver_name(kind), #name); \
        pkr_fail_note("%s Vulkan driver lacks %s", pkr_vk_driver_name(kind), #name); vk_close_instance(); return 0; }
    PKR_VK_INSTANCE(PKR_VK_CHECK)
    V.phys = port_vulkan_physical_device(V.instance, vkEnumeratePhysicalDevices, vkGetPhysicalDeviceProperties, &V.props);
    if (!V.phys) {
        LOGVK("%s driver: no Vulkan device", pkr_vk_driver_name(kind));
        pkr_fail_note("%s Vulkan driver: no GPU (vkEnumeratePhysicalDevices)", pkr_vk_driver_name(kind));
        vk_close_instance();
        return 0;
    }
    vkGetPhysicalDeviceMemoryProperties(V.phys, &V.memprops);
    /* The driver's identity (Vulkan 1.2 driver properties where the device has them). */
    VkDriverId driver_id = (VkDriverId)0;
    char driver_text[520] = "";
    PFN_vkGetPhysicalDeviceProperties2 properties2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(V.instance, "vkGetPhysicalDeviceProperties2");
    if (properties2 && app.apiVersion >= VK_API_VERSION_1_1 && V.props.apiVersion >= VK_API_VERSION_1_2) {
        VkPhysicalDeviceDriverProperties dp;
        memset(&dp, 0, sizeof dp);
        dp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        VkPhysicalDeviceProperties2 p2;
        memset(&p2, 0, sizeof p2);
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &dp;
        properties2(V.phys, &p2);
        driver_id = dp.driverID;
        snprintf(driver_text, sizeof driver_text, "%.255s %.255s", dp.driverName, dp.driverInfo);
    }
    snprintf(V.driver_text, sizeof V.driver_text, "%s", driver_text);
    /* The device must be the driver the launcher's probe measured and the player chose: the bundled
     * Turnip by Qualcomm's vendor and Turnip's id or name, PanVK by ARM's vendor and PanVK's id, and
     * either with its library mapped in this process. A player's own package may be another driver
     * for the same GPU family (Qualcomm's for Adreno): there the vendor and the mapping decide. */
    if (kind != PKR_VK_SYSTEM) {
        int mapped = pkr_vk_driver_mapped(kind), custom = pkr_vk_custom(), right;
        if (kind == PKR_VK_TURNIP) right = custom ? V.props.vendorID == 0x5143 : port_vulkan_is_turnip(&V.props, driver_id);
        else right = V.props.vendorID == 0x13B5 && (custom || driver_id == VK_DRIVER_ID_MESA_PANVK);
        if (!right || !mapped) {
            LOGVK("%s was selected, but the device is %s (vendor %04X, driver id %d, %s; its library is %s)",
                pkr_vk_driver_name(kind), V.props.deviceName, V.props.vendorID, (int)driver_id, driver_text[0] ? driver_text : "no driver properties",
                mapped ? "mapped" : "not mapped");
            pkr_fail_note("%s was selected, but the device is %s (vendor %04X, driver id %d%s)", pkr_vk_driver_name(kind),
                V.props.deviceName, V.props.vendorID, (int)driver_id, mapped ? "" : "; its library is not the one in use");
            vk_close_instance();
            return 0;
        }
    }
    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(V.phys, NULL, &ext_count, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)calloc(ext_count ? ext_count : 1, sizeof *exts);
    if (ext_count) vkEnumerateDeviceExtensionProperties(V.phys, NULL, &ext_count, exts);
    int has_swapchain = 0;
    for (uint32_t i = 0; i < ext_count; ++i) if (!strcmp(exts[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) has_swapchain = 1;
    free(exts);
    if (!has_swapchain) {
        LOGVK("%s has no VK_KHR_swapchain", V.props.deviceName);
        pkr_fail_note("%s Vulkan driver (%s) has no VK_KHR_swapchain", pkr_vk_driver_name(kind), V.props.deviceName);
        vk_close_instance();
        return 0;
    }
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(V.phys, &have);
    V.queue_family = port_vulkan_graphics_queue(V.phys, vkGetPhysicalDeviceQueueFamilyProperties, NULL);
    if (V.queue_family == UINT32_MAX) {
        LOGVK("no graphics queue");
        pkr_fail_note("%s Vulkan driver (%s): no graphics queue", pkr_vk_driver_name(kind), V.props.deviceName);
        vk_close_instance();
        return 0;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = V.queue_family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
    VkPhysicalDeviceFeatures want = { 0 };
    want.samplerAnisotropy = have.samplerAnisotropy;
    want.textureCompressionBC = have.textureCompressionBC;
    want.textureCompressionETC2 = have.textureCompressionETC2;
    want.textureCompressionASTC_LDR = have.textureCompressionASTC_LDR;
    const char *dext[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = dext;
    di.pEnabledFeatures = &want;
    r = vkCreateDevice(V.phys, &di, NULL, &V.dev);
    if (r != VK_SUCCESS) {
        LOGVK("%s driver: vkCreateDevice failed: %d", pkr_vk_driver_name(kind), (int)r);
        pkr_fail_note("%s Vulkan driver (%s): vkCreateDevice failed (VkResult %d)", pkr_vk_driver_name(kind), V.props.deviceName, (int)r);
        V.dev = VK_NULL_HANDLE;
        vk_close_instance();
        return 0;
    }
#define PKR_VK_LOAD(name) name = (PFN_##name)vkGetDeviceProcAddr(V.dev, #name);
    PKR_VK_DEVICE(PKR_VK_LOAD)
#undef PKR_VK_LOAD
    PKR_VK_DEVICE(PKR_VK_CHECK)
#undef PKR_VK_CHECK
    V.driver = kind;
    *have_out = have;
    return 1;
}

static int vk_init(pkr_device *d)
{
    memset(&V, 0, sizeof V);
    V.serial = 1;
    VkPhysicalDeviceFeatures have;
    /* The selected driver only: an app-local driver is never tried through the system's first, and a
     * driver that cannot start is replaced by nothing: the launcher's renderer failure (pkr_device.c). */
    if (!vk_open_device(pkr_vk_driver(), &have)) return 0;
    V.turnip_draw_order = V.driver == PKR_VK_TURNIP && strstr(V.props.deviceName, "Turnip") &&
        getenv("PKR_TURNIP_DRAW_ORDER") != NULL;
    if (V.turnip_draw_order)
        LOGVK("Adreno 650 Turnip cache workaround active: execution every 256 scene draws and before interface draws");

    vkGetDeviceQueue(V.dev, V.queue_family, 0, &V.queue);
    V.has_aniso = have.samplerAnisotropy;
    V.max_aniso = V.has_aniso ? V.props.limits.maxSamplerAnisotropy : 1.0f;
    /* Each format's own answer (sampled + linear filter, optimal tiling) of the driver in use, not the
     * aggregate textureCompressionBC: a driver may list the feature and sample a format in part, or
     * report a format without the feature. Only the UNORM views exist in this game (D3D9, no sRGB). */
    V.has_bc = (format_sampled(VK_FORMAT_BC1_RGBA_UNORM_BLOCK) ? PKR_BC1 : 0) |
        (format_sampled(VK_FORMAT_BC2_UNORM_BLOCK) ? PKR_BC2 : 0) | (format_sampled(VK_FORMAT_BC3_UNORM_BLOCK) ? PKR_BC3 : 0);
    if (!have.textureCompressionBC && V.has_bc)
        LOGVK("textureCompressionBC is off, but the driver samples DXT formats %d: they are used (no feature to enable)", V.has_bc);
    V.has_etc2 = have.textureCompressionETC2 && format_sampled(VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK) &&
        format_sampled(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK);
    V.has_astc = have.textureCompressionASTC_LDR && format_sampled(VK_FORMAT_ASTC_4x4_UNORM_BLOCK);
    d->bc_formats = V.has_bc;
    d->cache_etc2 = V.has_etc2;
    d->cache_astc = V.has_astc;
    d->max_anisotropy = V.max_aniso >= 16 ? 16 : (uint32_t)V.max_aniso;
    V.ubo_align = (uint32_t)V.props.limits.minUniformBufferOffsetAlignment;
    if (V.ubo_align < 16) V.ubo_align = 16;
    /* depth: D24S8 as Direct3D's, else a 32-bit float depth with stencil */
    static const VkFormat depths[3] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM };
    for (int i = 0; i < 3; ++i) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(V.phys, depths[i], &fp);
        if (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            V.depth_format = depths[i];
            V.depth_blit = (fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) ==
                (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT);
            break;
        }
    }
    /* vertex formats of every D3DDECLTYPE: float-converting, else integer, else none */
    for (uint8_t type = 0; type <= 16; ++type) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(V.phys, vertex_format(type), &fp);
        if (fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) { V.vtype_float |= 1u << type; continue; }
        LOGVK("D3DDECLTYPE %u has no vertex format on this device", type);
    }
    /* frames */
    for (int i = 0; i < FRAMES; ++i) {
        vk_slot *s = &V.slots[i];
        VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pci.queueFamilyIndex = V.queue_family;
        vkCreateCommandPool(V.dev, &pci, NULL, &s->pool);
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s->pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 2;
        VkCommandBuffer cbs[2];
        vkAllocateCommandBuffers(V.dev, &ai, cbs);
        s->pre = cbs[0]; s->main = cbs[1];
        VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        vkCreateFence(V.dev, &fi, NULL, &s->fence);
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        vkCreateSemaphore(V.dev, &si, NULL, &s->acquire);
    }
    VkQueryPoolCreateInfo qpi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
    qpi.queryType = VK_QUERY_TYPE_OCCLUSION; qpi.queryCount = (uint32_t)PKR_QUERY_SLICE * FRAMES;
    /* Queries are optional. A null pool stays unused; init itself continues. */
    open_query = NULL;
    if (vkCreateQueryPool(V.dev, &qpi, NULL, &V.qpool) != VK_SUCCESS) V.qpool = VK_NULL_HANDLE;
    /* Overwrites any previous counts, including after vk_init's memset or a
       replaced pool: every slot's first begin resets the whole slice. */
    query_pool_arm(V.qnext, FRAMES, V.qpool != VK_NULL_HANDLE);
    if (!ring_create(&V.uniforms, 16u << 20, 1u << 20, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 64u << 10) ||
        !ring_create(&V.staging, 64u << 20, 8u << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0)) {
        LOGVK("ring buffers failed");
        pkr_fail_note("Vulkan (%s): the uniform and staging buffers could not be created", V.props.deviceName);
        return 0;
    }
    /* descriptor set: four dynamic uniform blocks, 16 pixel and 4 vertex samplers */
    VkDescriptorSetLayoutBinding binds[24];
    for (uint32_t b = 0; b < 24; ++b) {
        binds[b].binding = b;
        binds[b].descriptorCount = 1;
        binds[b].pImmutableSamplers = NULL;
        if (b < 4) {
            binds[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            binds[b].stageFlags = b == 0 ? VK_SHADER_STAGE_VERTEX_BIT : b == 1 ? VK_SHADER_STAGE_FRAGMENT_BIT :
                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        } else {
            binds[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            binds[b].stageFlags = b < 20 ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        }
    }
    VkDescriptorSetLayoutCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dci.bindingCount = 24; dci.pBindings = binds;
    vkCreateDescriptorSetLayout(V.dev, &dci, NULL, &V.dsl);
    VkPipelineLayoutCreateInfo lci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    lci.setLayoutCount = 1; lci.pSetLayouts = &V.dsl;
    vkCreatePipelineLayout(V.dev, &lci, NULL, &V.layout);
    /* caches: SPIR-V files and the driver's pipeline cache */
    const char *cache = void_cache_dir();
    if (cache) {
        /* PKR_RENDERFIX1: drop stale SPIR-V and pipelines without deleting files. */
        snprintf(V.cache_dir, sizeof V.cache_dir, "%s/vulkan-position-v2", cache);
        if (mkdir(V.cache_dir, 0775) != 0 && errno != EEXIST) V.cache_dir[0] = 0;
    }
    void *pdata = NULL;
    size_t psize = 0;
    if (V.cache_dir[0]) {
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", V.cache_dir, pipeline_cache_name());
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (size > 0) { pdata = malloc((size_t)size); psize = fread(pdata, 1, (size_t)size, f); }
            fclose(f);
        }
    }
    VkPipelineCacheCreateInfo pci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    pci.initialDataSize = psize; pci.pInitialData = pdata;
    if (vkCreatePipelineCache(V.dev, &pci, NULL, &V.pcache) != VK_SUCCESS) {
        pci.initialDataSize = 0; pci.pInitialData = NULL;
        vkCreatePipelineCache(V.dev, &pci, NULL, &V.pcache);
    }
    free(pdata);
    V.cur = 0;
    slot_begin();
    if (!dummies_init()) {
        LOGVK("dummy resources failed");
        pkr_fail_note("Vulkan (%s): the placeholder textures could not be created", V.props.deviceName);
        return 0;
    }
    /* the window: waits for the first one, like the GLES backend */
    uint32_t serial = 0;
    void *w = void_android_window_acquire(&serial, 1);
    void_android_window_release(w);
    V.window_serial = 0;
    follow_window();
    V.ready = 1;
    LOGVK("%s driver%s: %s, Vulkan %u.%u.%u (instance %u.%u), driver %08X %s; DXT1 %d DXT3 %d DXT5 %d (a missing one: "
        "converted cache or decoded), ETC2 %d, ASTC %d, anisotropy %.0f, depth format %d, UBO align %u, pipeline cache %zu bytes",
        pkr_vk_driver_name(V.driver), pkr_vk_custom() ? " (the player's)" : "",
        V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion), VK_API_VERSION_MINOR(V.props.apiVersion),
        VK_API_VERSION_PATCH(V.props.apiVersion), VK_API_VERSION_MAJOR(V.instance_version), VK_API_VERSION_MINOR(V.instance_version),
        V.props.driverVersion, V.driver_text, !!(V.has_bc & PKR_BC1), !!(V.has_bc & PKR_BC2), !!(V.has_bc & PKR_BC3), V.has_etc2, V.has_astc, V.max_aniso,
        (int)V.depth_format, V.ubo_align, psize);
    return 1;
}

static void vk_shutdown(pkr_device *d)
{
    (void)d;
    if (!V.dev) return;
    pass_end();
    vkDeviceWaitIdle(V.dev);
    while (V.failures) {
        vk_retry *next = V.failures->next;
        free(V.failures); V.failures = next;
    }
    for (int i = 0; i < FF_PIXEL_MODULES; ++i) {
        if (V.ff_pixel_modules[i]) vkDestroyShaderModule(V.dev, V.ff_pixel_modules[i], NULL);
        V.ff_pixel_modules[i] = VK_NULL_HANDLE;
    }
    for (int bucket = 0; bucket < 256; ++bucket) {
        vk_module *module = V.modules[bucket];
        while (module) {
            vk_module *next = module->next;
            free(module); module = next;
        }
        V.modules[bucket] = NULL;
    }
    int pending = V.deferred_count;
    hit_release_history();
    for (int i = 0; i < FRAMES; ++i) tex_release(&V.slots[i].gamma_lut);
    for (int i = pending; i < V.deferred_count; ++i) deferred_destroy(&V.deferred[i]);
    V.deferred_count = pending;
    vkDestroyPipeline(V.dev, V.hit_reduce, NULL);
    vkDestroyPipeline(V.dev, V.hit_blend[0], NULL);
    vkDestroyPipeline(V.dev, V.hit_blend[1], NULL);
    vkDestroyPipelineLayout(V.dev, V.hit_layout, NULL);
    vkDestroyDescriptorSetLayout(V.dev, V.hit_dsl, NULL);
    V.hit_reduce = V.hit_blend[0] = V.hit_blend[1] = VK_NULL_HANDLE;
    V.hit_layout = VK_NULL_HANDLE;
    V.hit_dsl = VK_NULL_HANDLE;
    vkDestroyPipeline(V.dev, V.gamma_pipe, NULL);
    vkDestroyPipelineLayout(V.dev, V.gamma_layout, NULL);
    vkDestroyDescriptorSetLayout(V.dev, V.gamma_dsl, NULL);
    vkDestroySampler(V.dev, V.gamma_sampler, NULL);
    V.gamma_pipe = VK_NULL_HANDLE;
    V.gamma_layout = VK_NULL_HANDLE;
    V.gamma_dsl = VK_NULL_HANDLE;
    V.gamma_sampler = VK_NULL_HANDLE;
    pkr_lib_forget_modules();          /* the programs' modules belong to this VkDevice */
    pipeline_cache_save();
    V.ready = 0;
}

static void vk_begin_frame(pkr_device *d)
{
    (void)d;
    V.turnip_scene_draws = 0;
    if (!V.ready) return;
    follow_window();
}

const pkr_backend pkr_vulkan_backend = {
    "vulkan", vk_init, vk_shutdown, vk_set_mode, vk_tex_create, vk_tex_upload, vk_tex_mips, vk_tex_read, vk_copy_slice,
    vk_tex_destroy, vk_buf_create, vk_buf_update, vk_buf_destroy, vk_begin_frame, vk_clear, vk_draw, vk_copy_backbuffer,
    vk_copy_depth, vk_present, vk_query_create, vk_query_begin, vk_query_end, vk_query_result, vk_query_destroy,
    vk_read_backbuffer, vk_shader_destroy, vk_ui_promote, vk_hit_blur,
};
