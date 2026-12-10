#include "../host/port_adpf.h"
/* The engine's RenderDevice, answered natively (research/native-renderer.md).
 *
 * Engine.dll calls D3Dev.dll's CreateDevice through GetProcAddress, so the
 * dispatcher entry of that export is replaced. The device object stays a guest
 * object of the original size: the original constructor (0x19008340) still
 * fills the base-class fields the engine reads, then the vtable pointer is
 * replaced with 54 host thunks. Slot 39 (CreateEffect) wraps a native effect
 * (pkr_effect.c): no D3DX code runs, and the Direct3D 9 device pointer at
 * +0x5E4 stays 0.
 *
 * Every slot is thiscall: `this` in ECX, arguments on the stack, the callee
 * pops them. Argument counts come from the `retn N` of the original bodies. */
#include "pkr_internal.h"
#include "../host/port_policy.h"
#include "pkr_shaderlib.h"
#include "../host/host.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/system_properties.h>

pkr_device *pkr_dev;

#define D3DEV_CREATE_DEVICE 0x19008A10u
#define D3DEV_CTOR          0x19008340u
#define DEVICE_SIZE         0x31F0u

/* Base-class fields of RenderDevice (D3Dev ctor 0x19001830 and Init). */
#define F_HWCLASS      0x004u
#define F_STAT_PRIMS   0x008u
#define F_STAT_DRAWS   0x00Cu
#define F_TEX_MB       0x010u   /* float[12] by texture category (sub_19008AA0) */
#define F_VB_MB        0x040u
#define F_IB_MB        0x044u
#define F_LOD_SKIP     0x048u   /* int[4] by LOD category, written by the engine */
#define F_CAPS_FLAGS   0x058u
#define F_MODES        0x05Cu   /* 32 x {w, h, rate[8], count} */
#define F_MODE_COUNT   0x5DCu
#define F_D3D          0x5E0u
#define F_D3DDEVICE    0x5E4u

uint64_t pkr_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

int pkr_env_int(const char *name, int fallback, int lo, int hi)
{
    const char *text = getenv(name);
    if (!text || !*text) return fallback;
    char *end;
    long v = strtol(text, &end, 10);
    if (*end || v < lo || v > hi) return fallback;
    return (int)v;
}

/* --------------------------------------------------------- selection */
#include "pkr_vkdriver.h"
static int selected = -1;
static char requested[32];          /* the renderer id that was asked for */
#define PORT_FAIL_REASON_MAX 480    /* renderer_failure.h PORT_RENDERER_FAILURE_REASON_MAX */

const char *pkr_backend_name(int backend)
{
    return backend == PKR_BACKEND_VULKAN ? "vulkan" : "gles";
}

/* debug.pk.renderer, then PK_RENDERER (tools), then PORT_RENDERER (the launcher's choice).
 * The Direct3D 9 -> GLES layer is gone: any other value is OpenGL ES. */
int pkr_selected_backend(void)
{
    if (selected >= 0) return selected;
    char prop[92] = "";
    __system_property_get("debug.pk.renderer", prop);
    const char *choice = prop[0] ? prop : getenv("PK_RENDERER");
    if (!choice || !*choice) choice = getenv("PORT_RENDERER");
    if (!choice || !*choice) choice = "gles";
    snprintf(requested, sizeof requested, "%s", choice);
    /* vulkan (the system driver), vulkan-turnip, vulkan-panvk; the older ids turnip and panvk too. */
    int driver = pkr_vk_driver_from_choice(choice);
    if (driver >= 0) { selected = PKR_BACKEND_VULKAN; pkr_vk_set_driver(driver); }
    else {
        if (strcmp(choice, "gles")) PKR_LOG("renderer '%s' is not available: OpenGL ES", choice);
        selected = PKR_BACKEND_GLES;
    }
    return selected;
}

/* ------------------------------------------------------------- ABI */
#define THIS (g_ecx)
#define RET(value, nargs) do { g_eax = (uint32_t)(value); g_esp += 4u + 4u * (nargs); return; } while (0)

static inline float argf(int i) { uint32_t bits = ARG(i); float f; memcpy(&f, &bits, 4); return f; }

static pkr_device *dev_of(uint32_t self)
{
    if (!pkr_dev || pkr_dev->guest != self) {
        void_log("[pkr] slot called on unknown device %08X (live %08X)", self, pkr_dev ? pkr_dev->guest : 0);
        void_lift_trap(g_cur_func, "native renderer: unknown device");
    }
    return pkr_dev;
}

/* Census (debug.pk.census / PK_CENSUS=1): calls per slot, logged every 600 frames. */
static int census;
int pkr_pass_trace;                     /* render/pkr_gles.c: the render passes of a frame, with the census */
static uint64_t slot_calls[64];
extern void pkr_watchdog_tick(void);
extern void pkr_watchdog_start(void);
#define COUNT(slot) do { pkr_watchdog_tick(); if (census) ++slot_calls[slot]; } while (0)

static void census_log(uint32_t frames)
{
    static uint64_t last[64];
    char line[1024];
    int n = 0;
    for (int i = 0; i < 54; ++i) {
        uint64_t delta = slot_calls[i] - last[i];
        last[i] = slot_calls[i];
        if (delta && n < (int)sizeof line - 32) n += snprintf(line + n, sizeof line - (size_t)n, " %d:%.1f", i, (double)delta / frames);
    }
    if (n) void_log("[pkr] census per frame:%s", line);
}

/* --------------------------------------------------------- modes */
static const uint32_t modes[][2] = {
    {640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 768}, {1280, 800}, {1280, 960},
    {1280, 1024}, {1360, 768}, {1366, 768}, {1440, 900}, {1560, 720}, {1600, 900}, {1600, 1200}, {1680, 1050},
    {1920, 1080}, {2340, 1080},
};
extern uint32_t void_android_refresh_count(void) __attribute__((weak));
extern uint32_t void_android_refresh_rate(int index) __attribute__((weak));
extern int void_android_display_size(int *w, int *h) __attribute__((weak));

void pkr_scene_dimensions(const pkr_device *d, uint32_t *w, uint32_t *h)
{
    int width = 0, height = 0;
    if (!void_android_display_size || !void_android_display_size(&width, &height) || width < 8 || height < 8) {
        width = (int)d->bb_width;
        height = (int)d->bb_height;
    }
    pk_render_size((uint32_t)width, (uint32_t)height, d->render_percent ? d->render_percent : 100, w, h);
}
extern void void_input_screen_size(int *w, int *h);
extern void void_input_set_screen_size(int w, int h);

static uint32_t configured(const char *name)
{
    int v = pkr_env_int(name, 0, 8, 8192);
    return (uint32_t)v;
}

/* The list the former Direct3D 9 layer enumerated: the PC's modes
 * and the configured logical display. */
static void fill_modes(uint32_t self)
{
    uint32_t list[40][2];
    uint32_t count = 0;
    for (unsigned i = 0; i < sizeof modes / sizeof modes[0]; ++i) { list[count][0] = modes[i][0]; list[count][1] = modes[i][1]; ++count; }
    uint32_t w = configured("CRASHDAY_RENDER_WIDTH"), h = configured("CRASHDAY_RENDER_HEIGHT");
    if (!w || !h || w < h) {
        int dw = 0, dh = 0;
        if (!void_android_display_size || !void_android_display_size(&dw, &dh)) void_input_screen_size(&dw, &dh);
        w = dw > 0 ? (uint32_t)dw : 0; h = dh > 0 ? (uint32_t)dh : 0;
    }
    int known = 0;
    for (uint32_t i = 0; i < count; ++i) if (list[i][0] == w && list[i][1] == h) known = 1;
    if (!known && w && h) { list[count][0] = w; list[count][1] = h; ++count; }
    uint32_t rates = void_android_refresh_count ? void_android_refresh_count() : 1;
    if (!rates || rates > 8) rates = rates ? 8 : 1;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count && n < 32; ++i, ++n) {
        uint32_t e = self + F_MODES + 44u * n;
        MEM32(e) = list[i][0];
        MEM32(e + 4) = list[i][1];
        for (uint32_t r = 0; r < 8; ++r) MEM32(e + 8 + 4 * r) = 0;
        for (uint32_t r = 0; r < rates; ++r)
            MEM32(e + 8 + 4 * r) = void_android_refresh_rate ? void_android_refresh_rate((int)r) : 60;
        MEM32(e + 40) = rates;
    }
    MEM32(self + F_MODE_COUNT) = n;
}

static int mode_known(uint32_t self, uint32_t w, uint32_t h)
{
    uint32_t n = MEM32(self + F_MODE_COUNT);
    for (uint32_t i = 0; i < n && i < 32; ++i)
        if (MEM32(self + F_MODES + 44u * i) == w && MEM32(self + F_MODES + 44u * i + 4) == h) return 1;
    return 0;
}

/* ------------------------------------------------------------- slots */
static void destroy_device(pkr_device *d);

/* 0: scalar deleting destructor(flags) */
static void slot_dtor(void)
{
    COUNT(0);
    uint32_t self = THIS, flags = ARG(0);
    pkr_device *d = dev_of(self);
    destroy_device(d);
    if (flags & 1u) void_gfree(self);
    RET(self, 1);
}

/* 1: Init(hwnd). The original opens Direct3D 9, reads the caps and the mode list
 * and derives the hardware class. The caps here are the PC's (RTX 4060, the
 * Direct3D 9 path reports the same), so the engine takes the same paths. */
static void slot_init(void)
{
    COUNT(1);
    uint32_t self = THIS;
    pkr_device *d = dev_of(self);
    d->hwnd = ARG(0);
    /* vs_3_0 / ps_3_0 -> HWClass 6 (NV40), always: the engine's lower classes
     * (Direct3D 8 and 7-class cards, which a command line could force through
     * GEngine+0x164) have no paths in this renderer. */
    d->hwclass = 6;
    MEM32(self + F_HWCLASS) = d->hwclass;
    /* Caps flags the original derives from TextureCaps: volume maps need no
     * power of two (4), cube maps either (8). */
    MEM32(self + F_CAPS_FLAGS) |= 4u | 8u;
    d->max_stages = 8;
    d->max_textures = 8;
    d->max_anisotropy = 16;
    fill_modes(self);
    PKR_LOG("Init: %s renderer, HWClass %u, %u modes, thread %d", pkr_backend_name(d->backend_kind), d->hwclass,
        MEM32(self + F_MODE_COUNT), (int)gettid());
    RET(1, 1);
}

/* 2: Close */
static void slot_close(void) { COUNT(2); RET(0, 0); }

/* 3: SetMode(w, h, fullscreen, antialias) */
static void slot_set_mode(void)
{
    COUNT(3);
    uint32_t self = THIS;
    pkr_device *d = dev_of(self);
    uint32_t w = ARG(0), h = ARG(1), fullscreen = ARG(2);
    int32_t aa = (int32_t)ARG(3);
    if (fullscreen) {
        if (!w || !h) { PKR_LOG("SetMode(): invalid W,H passed (%u,%u) for fullscreen", w, h); RET(0, 4); }
        if (!mode_known(self, w, h)) {
            PKR_LOG("WARNING: fullscreen mode (%u,%u) INVALID, falling back to safe mode", w, h);
            w = 640; h = 480;
        }
    } else {
        int cw = 0, ch = 0;
        void_window_client_size(d->hwnd, &cw, &ch);
        if (cw > 0 && ch > 0) { w = (uint32_t)cw; h = (uint32_t)ch; }
    }
    /* D3DMULTISAMPLE_TYPE from the option index; the GPU keeps 4 at most. */
    uint32_t samples = aa <= 0 ? 0 : aa >= 16 ? 16 : (uint32_t)aa;
    if (samples == 1) samples = 0;
    if (samples > 4) samples = 4;
    if (samples == 3) samples = 2;
    d->bb_width = w;
    d->bb_height = h;
    d->samples = samples;
    d->fullscreen = fullscreen != 0;
    d->render_percent = (uint32_t)pkr_env_int("CRASHDAY_RENDER_SCALE", 100, 25, 200);
    void_input_set_screen_size((int)w, (int)h);
    d->hit_blur.view = 0;
    int ok = d->be->set_mode(d);
    PKR_LOG("SetMode: %ux%u %s samples %u render %u%%: %s", w, h, fullscreen ? "fullscreen" : "windowed", samples,
        d->render_percent, ok ? "ok" : "FAILED");
    if (ok) {
        pkr_state_reset(d);
        d->frame_vp.full_w = (int32_t)w;
        d->frame_vp.full_h = (int32_t)h;
        d->view_w = w; d->view_h = h;
    }
    RET(ok ? 1 : 0, 4);
}

/* 4: SetGamma(contrast, gamma, brightness). */
static void slot_set_gamma(void)
{
    COUNT(4);
    pkr_device *d = dev_of(THIS);
    uint16_t ramp[PKR_GAMMA_ENTRIES];
    int identity = pkr_gamma_build(argf(0), argf(1), argf(2), ramp);
    if (memcmp(ramp, d->gamma_ramp, sizeof ramp) != 0) {
        memcpy(d->gamma_ramp, ramp, sizeof ramp);
        d->gamma_identity = identity;
        ++d->gamma_generation;
    }
    RET(1, 3);
}

/* Viewport object fields the original reads after copying it (BeginFrame). */
#define VP_CLEAR_FLAGS 0
#define VP_CLEAR_COLOR 4
#define VP_W           16
#define VP_H           20
#define VP_FULL_W      24
#define VP_FULL_H      28
#define VP_MINZ        32
#define VP_MAXZ        36
#define VP_X           40
#define VP_Y           44
#define VP_VIEW        56
#define VP_PROJ        120

static void apply_viewport(pkr_device *d, int32_t x, int32_t y, int32_t w, int32_t h, float minz, float maxz)
{
    d->st.viewport.x = x; d->st.viewport.y = y; d->st.viewport.w = w; d->st.viewport.h = h;
    d->st.viewport.minz = minz; d->st.viewport.maxz = maxz;
    ++d->st.generation;
}

/* The frame's layout size. Normally the back buffer. After a mode change the guest's viewport
 * object can keep the previous, larger mode (a skipped intro movie leaves 1616x720 while SetMode
 * made the back buffer 1024x768). D3D9 rejects such a viewport; scaling by the back buffer would
 * overflow the target and show only its upper-left part zoomed. Fit the guest's layout instead. */
void pkr_frame_layout(pkr_device *d)
{
    uint32_t w = d->bb_width, h = d->bb_height;
    int32_t fw = d->frame_vp.full_w, fh = d->frame_vp.full_h;
    if (fw > 0 && fh > 0 && fw <= 16384 && fh <= 16384 && ((uint32_t)fw > w || (uint32_t)fh > h)) {
        if (d->view_w != (uint32_t)fw || d->view_h != (uint32_t)fh)
            PKR_LOG("frame layout %dx%d exceeds the back buffer %ux%u: fitted", fw, fh, w, h);
        w = (uint32_t)fw; h = (uint32_t)fh;
    }
    /* Taps follow the layout the menu is drawn in (SetMode set the back buffer size). */
    if (d->view_w && (d->view_w != w || d->view_h != h)) void_input_set_screen_size((int)w, (int)h);
    d->view_w = w; d->view_h = h;
}

/* 5: BeginFrame(Viewport *) */
static void slot_begin_frame(void)
{
    COUNT(5);
    uint32_t self = THIS, vp = ARG(0);
    pkr_device *d = dev_of(self);
    d->frame_vp.x = (int32_t)MEM32(vp + VP_X);
    d->frame_vp.y = (int32_t)MEM32(vp + VP_Y);
    d->frame_vp.w = (int32_t)MEM32(vp + VP_W);
    d->frame_vp.h = (int32_t)MEM32(vp + VP_H);
    d->frame_vp.full_w = (int32_t)MEM32(vp + VP_FULL_W);
    d->frame_vp.full_h = (int32_t)MEM32(vp + VP_FULL_H);
    memcpy(&d->frame_vp.minz, GPTR(vp + VP_MINZ), 4);
    memcpy(&d->frame_vp.maxz, GPTR(vp + VP_MAXZ), 4);
    pkr_frame_layout(d);
    extern void pkr_trace_poll(pkr_device *d);
    pkr_trace_poll(d);
    d->be->begin_frame(d);
    d->in_frame = 1;
    apply_viewport(d, d->frame_vp.x, d->frame_vp.y, d->frame_vp.w, d->frame_vp.h, d->frame_vp.minz, d->frame_vp.maxz);
    uint32_t flags = MEM32(vp + VP_CLEAR_FLAGS), clear = 0;
    if (flags == 7) clear = 7;
    else if (flags & 1) clear = 1;
    else if (flags & 2) clear = 2;
    else if (flags & 4) clear = 4;
    if (clear) d->be->clear(d, clear, MEM32(vp + VP_CLEAR_COLOR), 1.0f, 0);
    pkr_set_transform(d, 2, (const float *)GPTR(vp + VP_VIEW));
    pkr_set_transform(d, 3, (const float *)GPTR(vp + VP_PROJ));
    RET(1, 1);
}

/* 6: EndFrame: statistics reach the engine when the frame ends on the back buffer. */
static void slot_end_frame(void)
{
    COUNT(6);
    uint32_t self = THIS;
    pkr_device *d = dev_of(self);
    if (!d->st.color.tex && !d->st.depth.tex && !d->st.color.none) {
        MEM32(self + F_STAT_PRIMS) = d->frame_prims;
        MEM32(self + F_STAT_DRAWS) = d->frame_draws;
        d->frame_prims = d->frame_draws = 0;
    }
    d->in_frame = 0;
    RET(0, 0);
}

/* 7: Present(hwnd) */
void pk_lua_gc_drain(void);
static void slot_present(void)
{
    port_adpf_end();
    COUNT(7);
    pkr_device *d = dev_of(THIS);
    uint64_t start = pkr_now_ns();
    d->be->present(d);
    d->ui_promoted = 0;
    ++d->frame;
    if (census && d->frame % 600 == 0) census_log(600);
    pkr_frame_presented(d, d->be->name, (double)(pkr_now_ns() - start) / 1e6);
    pk_lua_gc_drain();                  /* host/pk_native.c: a slice of the Lua collector's dead objects */
    port_adpf_begin(pkr_pace_limit());
    RET(0, 1);
}

/* 8: ReleaseAll: every vertex/index buffer and texture */
static void slot_release_all(void)
{
    COUNT(8);
    pkr_device *d = dev_of(THIS);
    pkr_buffer_release_all(d);
    for (int i = 0; i < PKR_SAMPLERS; ++i) pkr_set_texture(d, (uint32_t)i, NULL);
    pkr_texture_release_all(d);
    PKR_LOG("All vertex buffers and textures released");
    RET(0, 0);
}

/* 9: Screenshot(wide path): D3DXSaveSurfaceToFileW with D3DXIFF_BMP of the front buffer. */
static void slot_screenshot(void)
{
    COUNT(9);
    pkr_device *d = dev_of(THIS);
    uint32_t path_va = ARG(0);
    uint32_t w = 0, h = 0;
    uint8_t *rgba = d->be->read_backbuffer ? d->be->read_backbuffer(d, &w, &h) : NULL;
    int ok = 0;
    if (rgba && w && h) {
        char *wpath = void_wstr_utf8(path_va);
        char *host = wpath ? void_path_to_host(wpath) : NULL;
        FILE *f = host ? fopen(host, "wb") : NULL;
        if (f) {
            uint32_t row = w * 3u, padded = (row + 3u) & ~3u, image = padded * h;
            uint8_t header[54] = {'B', 'M'};
            uint32_t v;
            v = 54u + image; memcpy(header + 2, &v, 4);
            v = 54u; memcpy(header + 10, &v, 4);
            v = 40u; memcpy(header + 14, &v, 4);
            memcpy(header + 18, &w, 4); memcpy(header + 22, &h, 4);
            header[26] = 1; header[28] = 24;
            memcpy(header + 34, &image, 4);
            fwrite(header, 1, 54, f);
            uint8_t *line = (uint8_t *)calloc(1, padded);
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t *src = rgba + (size_t)(h - 1 - y) * w * 4u;
                for (uint32_t x = 0; x < w; ++x) { line[3 * x] = src[4 * x + 2]; line[3 * x + 1] = src[4 * x + 1]; line[3 * x + 2] = src[4 * x]; }
                fwrite(line, 1, padded, f);
            }
            free(line);
            ok = fclose(f) == 0;
        }
        PKR_LOG("screenshot %s: %s", host ? host : "?", ok ? "written" : "failed");
        free(host);
        free(wpath);
    }
    free(rgba);
    RET(ok ? 0 : 0x80004005u, 1);
}

/* 10: SetViewport(x, y, w, h, minz, maxz) */
static void slot_set_viewport(void)
{
    COUNT(10);
    pkr_device *d = dev_of(THIS);
    apply_viewport(d, (int32_t)ARG(0), (int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), argf(4), argf(5));
    RET(1, 6);
}

/* 11: SetScissor(left, top, right, bottom) */
static void slot_set_scissor(void)
{
    COUNT(11);
    pkr_device *d = dev_of(THIS);
    d->st.scissor.l = (int32_t)ARG(0); d->st.scissor.t = (int32_t)ARG(1);
    d->st.scissor.r = (int32_t)ARG(2); d->st.scissor.b = (int32_t)ARG(3);
    ++d->st.generation;
    RET(1, 4);
}

/* 12: Clear depth and stencil (Z, stencil 0) */
static void slot_clear_depth(void)
{
    COUNT(12);
    pkr_device *d = dev_of(THIS);
    d->be->clear(d, 6, 0, argf(0), 0);
    RET(1, 1);
}

/* 13: Clear colour */
static void slot_clear_color(void)
{
    COUNT(13);
    pkr_device *d = dev_of(THIS);
    d->be->clear(d, 1, ARG(0), 0.0f, 0);
    RET(1, 1);
}

/* 14..17: occlusion queries */
static void slot_query_create(void)
{
    COUNT(14);
    pkr_device *d = dev_of(THIS);
    if (ARG(0) != 1) RET(0xFFFFFFFFu, 1);
    if (d->query_count == d->query_cap) {
        d->query_cap = d->query_cap ? d->query_cap * 2 : 16;
        d->queries = (pkr_query *)realloc(d->queries, d->query_cap * sizeof *d->queries);
    }
    pkr_query *q = &d->queries[d->query_count];
    memset(q, 0, sizeof *q);
    q->live = 1;
    q->backend = d->be->query_create ? d->be->query_create(d) : NULL;
    RET(d->query_count++, 1);
}

static pkr_query *query_of(pkr_device *d, uint32_t index)
{
    return index < d->query_count && d->queries[index].live ? &d->queries[index] : NULL;
}

static void slot_query_begin(void)
{
    COUNT(15);
    pkr_device *d = dev_of(THIS);
    pkr_query *q = query_of(d, ARG(0));
    if (q && d->be->query_begin) { d->be->query_begin(d, q); q->issued = 1; }
    RET(q ? 1 : 0, 1);
}

static void slot_query_end(void)
{
    COUNT(16);
    pkr_device *d = dev_of(THIS);
    pkr_query *q = query_of(d, ARG(0));
    if (q && q->issued && d->be->query_end) { d->be->query_end(d, q); q->issued = 0; q->pending = 1; }
    RET(0, 1);
}

/* GetData answers like the Direct3D 9 path: a visible query covers the
 * viewport, a hidden one 0; a pending one leaves the data and still returns
 * TRUE, because the original's `>= 0` treats S_FALSE as success. */
static void slot_query_data(void)
{
    COUNT(17);
    pkr_device *d = dev_of(THIS);
    pkr_query *q = query_of(d, ARG(0));
    uint32_t out = ARG(1), size = ARG(2);
    if (!q) RET(0, 3);
    if (q->pending) {
        int visible = 1;
        if (!d->be->query_result || d->be->query_result(d, q, &visible)) {
            q->pending = 0;
            q->visible_pixels = visible ? (uint32_t)(d->st.viewport.w * d->st.viewport.h) : 0;
        } else RET(1, 3);
    }
    if (out && size >= 4) MEM32(out) = q->visible_pixels;
    RET(1, 3);
}

/* 18: CreateTexture(Texture *) */
static void slot_create_texture(void)
{
    COUNT(18);
    pkr_device *d = dev_of(THIS);
    RET(pkr_texture_create_from_desc(d, ARG(0)), 1);
}

#define TD_TYPE   0
#define TD_HANDLE 28
static pkr_texture *texture_of_desc(pkr_device *d, uint32_t desc)
{
    if (!desc) return NULL;
    int32_t handle = (int32_t)MEM32(desc + TD_HANDLE);
    return handle >= 0 ? pkr_texture_get(d, handle) : NULL;
}

static void restore_viewport_full(pkr_device *d)
{
    apply_viewport(d, 0, 0, d->frame_vp.full_w ? d->frame_vp.full_w : (int32_t)d->bb_width,
        d->frame_vp.full_h ? d->frame_vp.full_h : (int32_t)d->bb_height, d->frame_vp.minz, d->frame_vp.maxz);
}

/* Direct3D 9's SetRenderTarget(0, ...) sets the viewport and the scissor
 * rectangle to the full new target. */
static void target_changed(pkr_device *d)
{
    ++d->st.generation;
    uint32_t w = d->bb_width, h = d->bb_height;
    if (d->st.color.tex) {
        w = d->st.color.tex->width;
        h = d->st.color.tex->height;
    }
    apply_viewport(d, 0, 0, (int32_t)w, (int32_t)h, 0.0f, 1.0f);
    d->st.scissor.l = 0; d->st.scissor.t = 0; d->st.scissor.r = (int32_t)w; d->st.scissor.b = (int32_t)h;
}

/* 19: SetRenderTarget(index, Texture *, face). Index 0 with no texture is the
 * back buffer and restores the frame's full viewport. */
static void slot_set_render_target(void)
{
    COUNT(19);
    pkr_device *d = dev_of(THIS);
    uint32_t index = ARG(0), desc = ARG(1), face = ARG(2);
    if (index != 0) {
        static int logged;
        if (!logged++) PKR_LOG("SetRenderTarget index %u ignored (one colour target)", index);
        RET(1, 3);
    }
    if (!desc) {
        d->st.color.tex = NULL; d->st.color.none = 0; d->st.color.face = 0;
        target_changed(d);
        restore_viewport_full(d);
        RET(1, 3);
    }
    uint8_t type = MEM8(desc + TD_TYPE);
    pkr_texture *t = texture_of_desc(d, desc);
    if ((type == 20 || type == 19) && t) {
        d->st.color.tex = t; d->st.color.none = 0; d->st.color.face = type == 19 ? face : 0;
        target_changed(d);
    }
    RET(1, 3);
}

/* 20: SetRenderTargets(colour Texture *, depth Texture *, face). Without a
 * colour texture the original's SetRenderTarget(0, NULL) fails and the colour
 * target stays; the depth surface is replaced either way. */
static void slot_set_render_targets(void)
{
    COUNT(20);
    pkr_device *d = dev_of(THIS);
    uint32_t color = ARG(0), depth = ARG(1), face = ARG(2);
    pkr_texture *ct = NULL, *dt = NULL;
    if (color) {
        uint8_t type = MEM8(color + TD_TYPE);
        if (type == 20 || type == 19) ct = texture_of_desc(d, color);
    }
    if (depth && MEM8(depth + TD_TYPE) == 21) dt = texture_of_desc(d, depth);
    if (ct) {
        d->st.color.tex = ct; d->st.color.none = 0; d->st.color.face = MEM8(color + TD_TYPE) == 19 ? face : 0;
        target_changed(d);
    }
    /* The original unbinds every texture in between (slot 43). */
    for (uint32_t i = 0; i < d->max_textures; ++i) { pkr_set_texture(d, i, NULL); d->stage_texture[i] = -1; }
    d->st.depth.tex = dt; d->st.depth.none = !dt; d->st.depth.face = 0;
    ++d->st.generation;
    if (!color) restore_viewport_full(d);
    RET(0, 3);
}

/* 21: SetDepth(Texture *) */
static void slot_set_depth(void)
{
    COUNT(21);
    pkr_device *d = dev_of(THIS);
    uint32_t desc = ARG(0);
    pkr_texture *t = desc && MEM8(desc + TD_TYPE) == 21 ? texture_of_desc(d, desc) : NULL;
    d->st.depth.tex = t; d->st.depth.none = !t; d->st.depth.face = 0;
    ++d->st.generation;
    RET(1, 1);
}

/* 22: RestoreBackBuffer: back buffer colour and depth, full viewport */
static void slot_restore_backbuffer(void)
{
    COUNT(22);
    pkr_device *d = dev_of(THIS);
    d->st.color.tex = NULL; d->st.color.none = 0; d->st.color.face = 0;
    d->st.depth.tex = NULL; d->st.depth.none = 0;
    target_changed(d);
    restore_viewport_full(d);
    RET(1, 0);
}

/* 23: CopyBackBuffer(Texture *, hwnd): StretchRect of the back buffer into level 0 */
static void slot_copy_backbuffer(void)
{
    COUNT(23);
    pkr_device *d = dev_of(THIS);
    pkr_texture *t = texture_of_desc(d, ARG(0));
    int ok = t && d->be->copy_backbuffer(d, t);
    RET(ok ? 1 : 0, 2);
}

/* 24: CopyDepth(Texture *): StretchRect of the current depth surface */
static void slot_copy_depth(void)
{
    COUNT(24);
    pkr_device *d = dev_of(THIS);
    pkr_texture *t = texture_of_desc(d, ARG(0));
    int ok = t && d->be->copy_depth(d, t);
    RET(ok ? 1 : 0, 1);
}

/* 25: GetBackBufferSize(int *w, int *h) */
static void slot_backbuffer_size(void)
{
    COUNT(25);
    pkr_device *d = dev_of(THIS);
    MEM32(ARG(0)) = d->bb_width;
    MEM32(ARG(1)) = d->bb_height;
    RET(d->bb_height, 2);
}

/* 26: LockTexture(Texture *, int *pitch) -> bits; 27: UnlockTexture */
static void slot_lock_texture(void)
{
    COUNT(26);
    pkr_device *d = dev_of(THIS);
    RET(pkr_texture_lock(d, ARG(0), ARG(1)), 2);
}

static void slot_unlock_texture(void)
{
    COUNT(27);
    pkr_device *d = dev_of(THIS);
    pkr_texture_unlock(d, ARG(0));
    RET(0, 1);
}

/* 28: SetPriority, 29: PreLoad. Residency is the GPU driver's business here. */
static void slot_texture_priority(void) { COUNT(28); RET(0, 2); }
static void slot_texture_preload(void) { COUNT(29); RET(0, 1); }

/* 30..32: buffers */
static void slot_buffer_create(void)
{
    COUNT(30);
    pkr_device *d = dev_of(THIS);
    RET(pkr_buffer_create(d, ARG(0), ARG(1), ARG(2), ARG(3)), 4);
}

static void slot_buffer_lock(void)
{
    COUNT(31);
    pkr_device *d = dev_of(THIS);
    RET(pkr_buffer_lock(d, (int32_t)ARG(0), ARG(1), ARG(2)), 3);
}

static void slot_buffer_unlock(void)
{
    COUNT(32);
    pkr_device *d = dev_of(THIS);
    pkr_buffer_unlock(d, (int32_t)ARG(0));
    RET(0, 1);
}

/* ------------------------------------------------------- shaders */
static int32_t shader_entry_new(pkr_device *d)
{
    if (d->shader_count == d->shader_cap) {
        d->shader_cap = d->shader_cap ? d->shader_cap * 2 : 64;
        d->shaders = (pkr_shader_entry *)realloc(d->shaders, d->shader_cap * sizeof *d->shaders);
    }
    memset(&d->shaders[d->shader_count], 0, sizeof d->shaders[0]);
    return (int32_t)d->shader_count++;
}

/* sub_19002DE0: the engine's element type codes -> D3DDECLTYPE */
static uint8_t decl_type_of_code(uint8_t code)
{
    static const uint8_t map[16] = {0, 0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 8, 13, 14};
    return code < 16 ? map[code] : 0;
}

/* 33: CreateShaderWithElements(bytecode, element records) */
static void slot_shader_decl(void)
{
    COUNT(33);
    pkr_device *d = dev_of(THIS);
    uint32_t bytecode = ARG(0), records = ARG(1);
    pkr_decl decl;
    memset(&decl, 0, sizeof decl);
    for (uint32_t r = records; MEM8(r + 2) && decl.count < PKR_MAX_ELEMENTS - 1; r += 4) {
        pkr_element *e = &decl.el[decl.count++];
        e->stream = MEM8(r);
        e->offset = MEM8(r + 1);
        e->type = decl_type_of_code(MEM8(r + 2));
        e->method = 0;
        uint8_t usage = MEM8(r + 3);
        e->usage_index = 0;
        if (usage >= 4) { e->usage = 5; e->usage_index = (uint8_t)(11 - usage); }
        else if (usage == 0) e->usage = 0;
        else if (usage == 1) e->usage = 3;
        else if (usage == 3) e->usage = 10;
        else e->usage = 0;
    }
    pkr_decl_hash(&decl);
    uint32_t size = pkr_bytecode_size(bytecode);
    pkr_shader *s = size ? pkr_shader_create(d, 0, (const uint8_t *)GPTR(bytecode), size) : NULL;
    if (!s) { PKR_LOG("FAILED to create vertex shader (slot 33)"); RET(0xFFFFFFFFu, 2); }
    int32_t h = shader_entry_new(d);
    pkr_shader_entry *e = &d->shaders[h];
    e->type = 1;
    e->shader = s;
    e->decl = decl;
    RET(h, 2);
}

/* sub_19001FF0 (from its disassembly: the result is the whole EAX): one
 * stream's format code -> FVF of a fixed-function entry. */
static uint32_t fvf_of_code(uint32_t code)
{
    if (code == 0) return 0;
    if (code == 0x206) return 0x242;    /* XYZ | DIFFUSE | TEX2 */
    if (code == 0x10A) return 0x112;    /* XYZ | NORMAL | TEX1 */
    if (code == 0x106) return 0x142;    /* XYZ | DIFFUSE | TEX1 */
    uint32_t fvf = 0;
    if (code & 2) fvf = 2;
    if (code & 4) fvf |= 0x40;
    if (code & 8) fvf |= 0x10;
    if (code & 0x100) fvf |= 0x100;
    return fvf;
}

static const uint8_t code_decl_type[16] = {0, 0, 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 8, 13, 14};
static const uint8_t code_decl_size[16] = {0, 4, 8, 12, 16, 4, 4, 4, 8, 4, 8, 4, 8, 4, 4, 4};

static void add_el(pkr_decl *decl, uint16_t stream, uint16_t offset, uint8_t type, uint8_t usage, uint8_t index)
{
    if (decl->count >= PKR_MAX_ELEMENTS - 1) return;
    pkr_element *e = &decl->el[decl->count++];
    e->stream = stream; e->offset = offset; e->type = type; e->method = 0; e->usage = usage; e->usage_index = index;
}

/* The vertex declaration CreateShader builds from the streams' format codes. */
static void decl_of_codes(const uint32_t *codes, int streams, pkr_decl *decl)
{
    memset(decl, 0, sizeof *decl);
    for (int i = 0; i < streams; ++i) {
        uint32_t code = codes[i];
        uint16_t s = (uint16_t)i;
        switch (code) {
        case 0x233: add_el(decl, s, 0, 2, 0, 0); add_el(decl, s, 12, 2, 3, 0); add_el(decl, s, 24, 1, 5, 0); continue;
        case 3: add_el(decl, s, 0, 2, 3, 0); continue;
        case 0x224: add_el(decl, s, 0, 2, 0, 0); add_el(decl, s, 16, 1, 5, 0); add_el(decl, s, 24, 1, 5, 1); continue;
        case 0x53: add_el(decl, s, 0, 2, 1, 0); add_el(decl, s, 12, 4, 2, 0); continue;
        case 0x253: add_el(decl, s, 0, 2, 0, 0); add_el(decl, s, 12, 4, 10, 0); add_el(decl, s, 16, 1, 5, 0); continue;
        default: break;
        }
        uint16_t offset = 0;
        uint8_t texcoord = 0;
        for (int j = 0; j < 8; ++j) {
            uint32_t nibble = (code >> (4 * j)) & 15u;
            if (!nibble) break;
            uint8_t type = code_decl_type[nibble], usage;
            int float3or4 = type == 2 || type == 3;
            if (j == 0 && float3or4) usage = 0;
            else if ((j == 1 || j == 2) && float3or4) usage = 3;
            else if (type == 4) usage = 10;
            else usage = 5;
            add_el(decl, s, offset, type, usage, usage == 5 ? texcoord++ : 0);
            offset = (uint16_t)(offset + code_decl_size[nibble]);
        }
    }
    pkr_decl_hash(decl);
}

static int decl_equal(const pkr_decl *a, const pkr_decl *b)
{
    return a->count == b->count && !memcmp(a->el, b->el, sizeof a->el[0] * (size_t)a->count);
}

/* Shader tokens up to and including the end token, for the dedupe. */
static uint32_t token_count(uint32_t va)
{
    uint32_t n = 0;
    while (n < (1u << 18) && MEM32(va + 4u * n) != 0xFFFFu) ++n;
    return n + 1;
}

/* 34: CreateShader(type, bytecode, stream codes, stream count) -> handle */
static void slot_create_shader(void)
{
    COUNT(34);
    pkr_device *d = dev_of(THIS);
    uint32_t type = ARG(0), bytecode = ARG(1), codes_va = ARG(2);
    int32_t streams = (int32_t)ARG(3);
    uint32_t codes[16] = {0};
    for (int i = 0; i < streams && i < 16; ++i) codes[i] = MEM32(codes_va + 4u * (uint32_t)i);
    if (type == 1 && !bytecode) {
        if (streams != 1) RET(0xFFFFFFFFu, 4);   /* the original's CreateVertexShader(NULL) fails */
        uint32_t fvf = fvf_of_code(codes[0]);
        if (!fvf) RET(0xFFFFFFFFu, 4);
        int32_t h = shader_entry_new(d);
        d->shaders[h].type = 1;
        d->shaders[h].fvf = fvf;
        RET(h, 4);
    }
    pkr_decl decl;
    memset(&decl, 0, sizeof decl);
    if (type == 1) decl_of_codes(codes, streams, &decl);
    uint32_t tokens = bytecode ? token_count(bytecode) : 0;
    for (uint32_t i = 0; i < d->shader_count; ++i) {
        pkr_shader_entry *e = &d->shaders[i];
        if (e->type != (int)type || !e->tokens || e->token_count != tokens) continue;
        if (type == 1 && !decl_equal(&e->decl, &decl)) continue;
        if (memcmp(e->tokens, GPTR(bytecode), 4u * tokens)) continue;
        RET(i, 4);
    }
    uint32_t size = pkr_bytecode_size(bytecode);
    pkr_shader *s = size ? pkr_shader_create(d, type == 2, (const uint8_t *)GPTR(bytecode), size) : NULL;
    if (!s) { PKR_LOG("FAILED to create %s shader", type == 2 ? "pixel" : "vertex"); RET(0xFFFFFFFFu, 4); }
    int32_t h = shader_entry_new(d);
    pkr_shader_entry *e = &d->shaders[h];
    e->type = (int)type;
    e->shader = s;
    e->decl = decl;
    e->token_count = tokens;
    e->tokens = (uint32_t *)malloc(4u * tokens);
    memcpy(e->tokens, GPTR(bytecode), 4u * tokens);
    RET(h, 4);
}

/* 35..37: constants */
static void slot_vs_const_f(void)
{
    COUNT(35);
    pkr_device *d = dev_of(THIS);
    pkr_set_vs_f(d, ARG(0), (const float *)GPTR(ARG(1)), ARG(2));
    RET(0, 3);
}

static void slot_ps_const_f(void)
{
    COUNT(36);
    pkr_device *d = dev_of(THIS);
    pkr_set_ps_f(d, ARG(0), (const float *)GPTR(ARG(1)), ARG(2));
    RET(0, 3);
}

static void slot_ps_const_b(void)
{
    COUNT(37);
    pkr_device *d = dev_of(THIS);
    pkr_set_ps_b(d, ARG(0), (const int32_t *)GPTR(ARG(1)), ARG(2));
    RET(0, 3);
}

/* 38: SetShader(handle, type). A vertex entry without a shader is fixed
 * function with its FVF; otherwise the entry's declaration. */
static void slot_set_shader(void)
{
    COUNT(38);
    pkr_device *d = dev_of(THIS);
    int32_t h = (int32_t)ARG(0);
    uint32_t type = ARG(1);
    pkr_shader_entry *e = h >= 0 && (uint32_t)h < d->shader_count ? &d->shaders[h] : NULL;
    if (type == 1) {
        pkr_set_vs(d, e ? e->shader : NULL);
        if (e && e->shader) pkr_set_decl(d, &e->decl);
        else pkr_set_fvf(d, e ? e->fvf : 0);
    } else if (type == 2) {
        pkr_set_ps(d, e ? e->shader : NULL);
    }
    RET(0, 2);
}

/* 40: material state block */
static const uint32_t cmp_map[10] = {1, 2, 3, 4, 5, 6, 7, 8, 0, 0};
static const uint32_t fill_map[3] = {3, 2, 1};
static const uint32_t cull_map[3] = {1, 3, 2};

/* The original keeps the last engine bytes and applies only what changed; the
 * cache starts as sub_190053F0 leaves it after a reset (pkr_state_reset). */
static void slot_material_state(void)
{
    COUNT(40);
    pkr_device *d = dev_of(THIS);
    const uint8_t *m = (const uint8_t *)GPTR(ARG(0));
    uint8_t *c = d->mat_cache;
    if (c[2] != m[2]) { pkr_set_rs(d, 23, cmp_map[m[2] % 10]); c[2] = m[2]; }
    if ((m[0] ^ c[0]) & 1) pkr_set_rs(d, 7, m[0] & 1);
    if ((m[0] ^ c[0]) & 2) pkr_set_rs(d, 14, (m[0] & 2) != 0);
    if ((m[0] ^ c[0]) & 0x0C) pkr_set_rs(d, 168, (m[0] & 8) | ((m[0] & 4) ? 7u : 0u));
    if ((m[0] ^ c[0]) & 0x10) pkr_set_rs(d, 52, (m[0] & 0x10) != 0);
    if (c[6] != m[6]) { pkr_set_rs(d, 57, m[6]); c[6] = m[6]; }
    if (c[7] != m[7]) { pkr_set_rs(d, 58, m[7]); c[7] = m[7]; }
    if (c[5] != m[5]) { pkr_set_rs(d, 56, cmp_map[m[5] % 10]); c[5] = m[5]; }
    if (c[8] != m[8]) { pkr_set_rs(d, 53, cmp_map[m[8] % 10]); c[8] = m[8]; }
    if (c[9] != m[9]) { pkr_set_rs(d, 54, cmp_map[m[9] % 10]); c[9] = m[9]; }
    if (c[10] != m[10]) { pkr_set_rs(d, 55, cmp_map[m[10] % 10]); c[10] = m[10]; }
    if ((m[0] ^ c[0]) & 0x20) pkr_set_rs(d, 15, (m[0] & 0x20) != 0);
    if (c[3] != m[3]) { pkr_set_rs(d, 25, cmp_map[m[3] % 10]); c[3] = m[3]; }
    if (c[4] != m[4]) { pkr_set_rs(d, 24, m[4]); c[4] = m[4]; }
    if ((m[0] ^ c[0]) & 0x40) pkr_set_rs(d, 174, (m[0] & 0x40) != 0);
    /* Fog colour follows the blend mode: the scene's colour, black, or white. */
    uint32_t fog = d->mat_fog_color;
    switch (m[11]) {
    case 0: case 5: case 9: fog = d->fog_color_saved; break;
    case 1: case 2: case 6: case 7: case 8: case 10: fog = 0; break;
    case 3: case 4: case 11: fog = 0xFFFFFFFFu; break;
    default: break;
    }
    if (d->mat_fog_color != fog) { pkr_set_rs(d, 34, fog); d->mat_fog_color = fog; }
    if (c[11] != m[11]) {
        /* {BLENDOP, SRCBLEND, DESTBLEND} of each engine blend mode (0x19002380). */
        static const uint8_t blend[12][3] = {
            {0, 0, 0}, {1, 5, 2}, {1, 2, 2}, {1, 9, 1}, {1, 1, 3}, {1, 5, 6},
            {1, 1, 4}, {2, 2, 2}, {3, 2, 2}, {1, 7, 8}, {1, 7, 2}, {1, 9, 3},
        };
        if (m[11] == 0) pkr_set_rs(d, 27, 0);
        else if (m[11] < 12) {
            pkr_set_rs(d, 27, 1);
            pkr_set_rs(d, 171, blend[m[11]][0]);
            pkr_set_rs(d, 19, blend[m[11]][1]);
            pkr_set_rs(d, 20, blend[m[11]][2]);
        }
        c[11] = m[11];
    }
    if ((m[0] ^ c[0]) & 0x80) pkr_set_rs(d, 137, m[0] >> 7);
    c[0] = m[0];
    uint32_t ambient, tfactor;
    memcpy(&ambient, m + 20, 4);
    memcpy(&tfactor, m + 16, 4);
    if (d->mat_ambient != ambient) { pkr_set_rs(d, 139, ambient); d->mat_ambient = ambient; }
    if ((m[1] ^ c[1]) & 1) pkr_set_rs(d, 143, m[1] & 1);
    if ((m[1] ^ c[1]) & 2) pkr_set_rs(d, 29, (m[1] & 2) != 0);
    c[1] = m[1];
    if (c[13] != m[13]) { pkr_set_rs(d, 8, fill_map[m[13] % 3]); c[13] = m[13]; }
    if (c[12] != m[12]) {
        uint32_t cull = m[12] % 3;
        if (d->cull_flip && cull) cull = cull == 1 ? 2 : 1;
        pkr_set_rs(d, 22, cull_map[cull]);
        c[12] = m[12];
    }
    if (d->mat_tfactor != tfactor) { pkr_set_rs(d, 60, tfactor); d->mat_tfactor = tfactor; }
    RET(0, 1);
}

/* 41: SetStreams(handles *, count, index buffer, offset) */
static void slot_set_streams(void)
{
    COUNT(41);
    pkr_device *d = dev_of(THIS);
    uint32_t handles = ARG(0), count = ARG(1), offset = ARG(3);
    int32_t ib = (int32_t)ARG(2);
    for (uint32_t i = 0; i < count && i < 8; ++i) {
        pkr_buffer *b = pkr_buffer_get(d, (int32_t)MEM32(handles + 4u * i));
        d->st.streams[i].buf = b;
        d->st.streams[i].offset = offset;
        d->st.streams[i].stride = b ? b->stride : 0;
    }
    if (ib == -1) {
        d->indexed = 0;
    } else {
        d->st.indices = pkr_buffer_get(d, ib);
        d->indexed = 1;
        pkr_buffer *first = pkr_buffer_get(d, (int32_t)MEM32(handles));
        d->vertex_count_stream0 = first ? first->count : 0;
    }
    ++d->st.generation;
    RET(0, 4);
}

/* 42: SetTextureStages(stage descriptors[176], count) — the original's
 * translation of the engine's stage bytes into D3D9 texture/sampler states. */
static void slot_texture_stages(void)
{
    COUNT(42);
    pkr_device *d = dev_of(THIS);
    uint32_t base = ARG(0), count = ARG(1);
    if (!base) RET(0, 2);
    for (uint32_t n = 0; n < count; ++n) {
        uint32_t s = base + 176u * n;
        uint32_t stage = MEM32(s + 8);
        if ((int32_t)stage < 0 || stage >= d->max_stages) continue;
        if (stage < d->max_textures) {
            int32_t tex = (int32_t)MEM32(s + 12);
            if (tex != 0 && d->stage_texture[stage] != tex) {
                pkr_set_texture(d, stage, tex > 0 ? pkr_texture_get(d, tex) : NULL);
                d->stage_texture[stage] = tex;
            }
        }
        uint8_t *c = d->stage_cache[stage];
        const uint8_t b0 = MEM8(s), b1 = MEM8(s + 1), b2 = MEM8(s + 2), b3 = MEM8(s + 3);
        const uint8_t b4 = MEM8(s + 4), b5 = MEM8(s + 5), b6 = MEM8(s + 6), b7 = MEM8(s + 7);
        if (b0 && b0 != c[0]) {
            static const uint8_t arg1[16] = {0, 0, 2, 0, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1};
            static const uint8_t op[16] = {0, 1, 2, 2, 2, 4, 5, 7, 8, 9, 12, 13, 14, 16, 18, 4};
            if (b0 <= 15) {
                if (b0 > 1) pkr_set_tss(d, stage, 2, arg1[b0]);
                pkr_set_tss(d, stage, 1, op[b0]);
            }
            c[0] = b0;
        }
        if (b1 && b1 != c[1]) {
            static const uint8_t arg2[6] = {0, 1, 0, 3, 2, 0x21};
            if (b1 <= 5) pkr_set_tss(d, stage, 3, arg2[b1]);
            c[1] = b1;
        }
        if (b2 && b2 != c[2]) {
            static const uint8_t arg1[10] = {0, 0, 2, 0, 3, 2, 0, 2, 2, 2};
            static const uint8_t op[10] = {0, 1, 2, 2, 2, 4, 0, 7, 8, 9};
            if (b2 <= 9 && b2 != 6) {
                if (b2 > 1) pkr_set_tss(d, stage, 5, arg1[b2]);
                pkr_set_tss(d, stage, 4, op[b2]);
            }
            c[2] = b2;
        }
        if (b3 && b3 != c[3]) {
            static const uint8_t arg2[5] = {0, 1, 0, 3, 2};
            if (b3 <= 4) pkr_set_tss(d, stage, 6, arg2[b3]);
            c[3] = b3;
        }
        if (b4 && b4 != c[4]) {
            switch (b4) {
            case 1: pkr_set_ss(d, stage, 5, 1); pkr_set_ss(d, stage, 6, 1); pkr_set_ss(d, stage, 7, 0); break;
            case 2: pkr_set_ss(d, stage, 5, 2); pkr_set_ss(d, stage, 6, 2); pkr_set_ss(d, stage, 7, 0); break;
            case 3: pkr_set_ss(d, stage, 5, 2); pkr_set_ss(d, stage, 6, 2); pkr_set_ss(d, stage, 7, 1); break;
            case 4: pkr_set_ss(d, stage, 5, 2); pkr_set_ss(d, stage, 6, 2); pkr_set_ss(d, stage, 7, 2); break;
            case 5:
                pkr_set_ss(d, stage, 5, 2); pkr_set_ss(d, stage, 6, 3); pkr_set_ss(d, stage, 7, 2);
                pkr_set_ss(d, stage, 10, d->max_anisotropy > 8 ? 8 : d->max_anisotropy);
                break;
            default: break;
            }
            c[4] = b4;
        }
        if (b5 && b5 != c[5]) {
            uint32_t mode = b5 == 1 ? 1 : b5 == 2 ? 3 : b5 == 3 ? 2 : 0;
            if (mode) { pkr_set_ss(d, stage, 1, mode); pkr_set_ss(d, stage, 2, mode); pkr_set_ss(d, stage, 3, mode); }
            c[5] = b5;
        }
        if (b6 != c[6]) {
            uint32_t flags = 0;
            if (b6 & 0x20) flags |= 0x100;
            pkr_set_tss(d, stage, 24, flags);
            c[6] = b6;
        }
        if (b7 && b7 != c[7]) {
            uint32_t index = (uint32_t)(b7 - 1) & 7u;
            if (b7 >= 0x10) {
                switch (b7 & 0xE0) { case 0x20: index |= 0x10000; break; case 0x40: index |= 0x20000; break; case 0x80: index |= 0x30000; break; default: break; }
            }
            pkr_set_tss(d, stage, 11, index);
            c[7] = b7;
        }
        uint32_t bump = MEM32(s + 16);
        if (bump) {
            pkr_set_tss(d, stage, 7, MEM32(bump));
            pkr_set_tss(d, stage, 8, MEM32(bump + 4));
            pkr_set_tss(d, stage, 9, MEM32(bump + 16));
            pkr_set_tss(d, stage, 10, MEM32(bump + 20));
        }
    }
    RET(0, 2);
}

/* 43: unbind every texture */
static void slot_reset_textures(void)
{
    COUNT(43);
    pkr_device *d = dev_of(THIS);
    for (uint32_t i = 0; i < d->max_textures; ++i) { d->stage_texture[i] = -1; pkr_set_texture(d, i, NULL); }
    RET(0, 0);
}

/* 44: fog parameters {mode, start, end, density, colour} */
static void slot_fog_params(void)
{
    COUNT(44);
    pkr_device *d = dev_of(THIS);
    uint32_t p = ARG(0);
    uint8_t mode = MEM8(p);
    if (mode <= 3) {
        pkr_set_rs(d, 140, mode);
        pkr_set_rs(d, 36, MEM32(p + 4));
        pkr_set_rs(d, 37, MEM32(p + 8));
        pkr_set_rs(d, 38, MEM32(p + 12));
        pkr_set_rs(d, 34, MEM32(p + 16));
        d->mat_fog_color = MEM32(p + 16);
        d->fog_color_saved = MEM32(p + 16);
    }
    RET(mode, 1);
}

/* 45: fog enable */
static void slot_fog_enable(void)
{
    COUNT(45);
    pkr_device *d = dev_of(THIS);
    pkr_set_rs(d, 28, ARG(0) & 0xFF);
    RET(0, 1);
}

/* 46: SetLight(index, engine light). Type 1 point (range r, quadratic falloff),
 * 2 directional; 0 disables. */
static void slot_set_light(void)
{
    COUNT(46);
    pkr_device *d = dev_of(THIS);
    uint32_t index = ARG(0), p = ARG(1);
    if (index >= 8) RET(0, 2);
    uint8_t type = MEM8(p);
    if (!type) { d->st.light_enable[index] = 0; ++d->st.generation; RET(0, 2); }
    float *f = (float *)GPTR(p);
    pkr_light *l = &d->st.lights[index];
    memset(l, 0, sizeof *l);
    float range = f[16];
    float near = 0.2f * range;
    float inv_near = 1.0f / near;
    float slope = (1.0f / (0.0625f * range) - inv_near) / (range - near);
    if (type == 1) {
        /* 1 at a fifth of the range, 1/16 at the range: Att0 0, Att1 + Att2 d (0x19002AD0) */
        l->type = 1;
        l->position[0] = f[1]; l->position[1] = f[2]; l->position[2] = f[3];
        l->range = range;
        l->att0 = 0.0f;
        l->att1 = inv_near - near * slope;
        l->att2 = slope;
    } else if (type == 2) {
        l->type = 3;
        l->direction[0] = f[4]; l->direction[1] = f[5]; l->direction[2] = f[6];
    } else RET(0, 2);
    /* D3DLIGHT9 Specular = f[7..9], Diffuse = f[10..12], Ambient = f[13..15]; alphas 0 */
    l->specular[0] = f[7]; l->specular[1] = f[8]; l->specular[2] = f[9]; l->specular[3] = 0.0f;
    l->diffuse[0] = f[10]; l->diffuse[1] = f[11]; l->diffuse[2] = f[12]; l->diffuse[3] = 0.0f;
    l->ambient[0] = f[13]; l->ambient[1] = f[14]; l->ambient[2] = f[15]; l->ambient[3] = 0.0f;
    d->st.light_enable[index] = 1;
    ++d->st.generation;
    RET(0, 2);
}

/* 47: Draw(primitive, start, count, min index, vertices, base vertex) */
static const uint32_t prim_map[6] = {1, 4, 5, 6, 2, 3};

static void slot_draw(void)
{
    COUNT(47);
    pkr_device *d = dev_of(THIS);
    uint32_t prim = ARG(0), start = ARG(1), count = ARG(2);
    int32_t min_index = (int32_t)ARG(3), vertices = (int32_t)ARG(4), base = (int32_t)ARG(5);
    d->frame_prims += count;
    ++d->frame_draws;
    ++d->total_draws;
    /* QA (debug.pk.census): the state the world's shadow receiving pass (WorldMesh::RenderShadows,
     * the "ShadowMaps" pixel shaders) draws with, once */
    if (census && d->st.ps && d->st.ps->lib && d->st.ps->lib->name && strstr(d->st.ps->lib->name, "hadow")) {
        static int shadow_logged;
        if (shadow_logged++ < 2) {
            const uint32_t *rs = d->st.rs;
            PKR_LOG("shadow pass %s: %u triangles; blend %u src %u dst %u op %u alpha-sep %u (%u %u), color write %x, "
                "z func %u write %u, alpha test %u", d->st.ps->lib->name, count, rs[27], rs[19], rs[20], rs[171], rs[206],
                rs[207], rs[208], rs[168], rs[23], rs[14], rs[15]);
            for (int s = 0; s < 8; ++s)
                PKR_LOG("  sampler %d: address %u %u border %08x filter mag %u min %u mip %u", s, d->st.ss[s][1],
                    d->st.ss[s][2], d->st.ss[s][4], d->st.ss[s][5], d->st.ss[s][6], d->st.ss[s][7]);
        }
    }
    uint32_t type = prim < 6 ? prim_map[prim] : 4;
    /* QA experiment (debug.pk.shadowexp): 1 skips the world's shadow receiving passes, 2 the draws into
     * the 128x128 shadow maps, 3 both - what each costs */
    static int shadowexp = -1;
    if (shadowexp < 0) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.shadowexp", v);
        shadowexp = v[0] >= '0' && v[0] <= '3' ? v[0] - '0' : 0;
        if (shadowexp) PKR_LOG("QA: debug.pk.shadowexp=%d", shadowexp);
    }
    if (shadowexp) {
        int receiver = d->st.ps && d->st.ps->lib && d->st.ps->lib->name && strstr(d->st.ps->lib->name, "fx_shadow_pass");
        int map = d->st.color.tex && d->st.color.tex->width == 128 && d->st.color.tex->height == 128;
        if (((shadowexp & 1) && receiver) || ((shadowexp & 2) && map)) RET(0, 6);
    }
    if (!d->indexed) pkr_draw_primitive(d, type, start, count, 0, 0, 0, 0);
    else if (min_index == -1) pkr_draw_primitive(d, type, start, count, 1, base, 0, d->vertex_count_stream0);
    else pkr_draw_primitive(d, type, start, count, 1, base, (uint32_t)min_index, (uint32_t)vertices);
    RET(0, 6);
}

/* 48: Release(type 1 textures / 2 buffers, handles *, count) */
static void slot_release(void)
{
    COUNT(48);
    pkr_device *d = dev_of(THIS);
    uint32_t type = ARG(0), handles = ARG(1), count = ARG(2);
    if (type == 1) pkr_texture_release_handles(d, handles, count);
    else if (type == 2) pkr_buffer_release_handles(d, handles, count);
    RET(0, 3);
}

/* 49..51: matrices */
static void slot_world(void) { COUNT(49); pkr_device *d = dev_of(THIS); pkr_set_transform(d, 256, (const float *)GPTR(ARG(0))); RET(0, 1); }
static void slot_view(void) { COUNT(50); pkr_device *d = dev_of(THIS); pkr_set_transform(d, 2, (const float *)GPTR(ARG(0))); RET(0, 1); }
static void slot_projection(void) { COUNT(51); pkr_device *d = dev_of(THIS); pkr_set_transform(d, 3, (const float *)GPTR(ARG(0))); RET(0, 1); }

/* 52: colour write (rgb, alpha) */
static void slot_color_write(void)
{
    COUNT(52);
    pkr_device *d = dev_of(THIS);
    uint32_t rgb = ARG(0), alpha = ARG(1);
    pkr_set_rs(d, 168, (alpha ? 8u : 0u) | (rgb ? 7u : 0u));
    d->mat_cache[0] = (uint8_t)((d->mat_cache[0] & 0xF3u) | (((rgb & 1u) | ((alpha & 1u) << 1)) << 2));
    RET(0, 2);
}

/* 53: mirrored culling (reflections) */
static void slot_cull_flip(void)
{
    COUNT(53);
    pkr_device *d = dev_of(THIS);
    d->cull_flip = ARG(0) != 0;
    d->mat_cache[12] = 0xFF;   /* the next material state applies the cull mode again */
    RET(ARG(0), 1);
}

static const void_fn slot_fns[54] = {
    slot_dtor, slot_init, slot_close, slot_set_mode, slot_set_gamma, slot_begin_frame, slot_end_frame,
    slot_present, slot_release_all, slot_screenshot, slot_set_viewport, slot_set_scissor, slot_clear_depth,
    slot_clear_color, slot_query_create, slot_query_begin, slot_query_end, slot_query_data, slot_create_texture,
    slot_set_render_target, slot_set_render_targets, slot_set_depth, slot_restore_backbuffer, slot_copy_backbuffer,
    slot_copy_depth, slot_backbuffer_size, slot_lock_texture, slot_unlock_texture, slot_texture_priority,
    slot_texture_preload, slot_buffer_create, slot_buffer_lock, slot_buffer_unlock, slot_shader_decl,
    slot_create_shader, slot_vs_const_f, slot_ps_const_f, slot_ps_const_b, slot_set_shader, pkr_slot_create_effect,
    slot_material_state, slot_set_streams, slot_texture_stages, slot_reset_textures, slot_fog_params,
    slot_fog_enable, slot_set_light, slot_draw, slot_release, slot_world, slot_view, slot_projection,
    slot_color_write, slot_cull_flip,
};
static const char *const slot_names[54] = {
    "pkr dtor", "pkr Init", "pkr Close", "pkr SetMode", "pkr SetGamma", "pkr BeginFrame", "pkr EndFrame",
    "pkr Present", "pkr ReleaseAll", "pkr Screenshot", "pkr SetViewport", "pkr SetScissor", "pkr ClearDepth",
    "pkr ClearColor", "pkr QueryCreate", "pkr QueryBegin", "pkr QueryEnd", "pkr QueryData", "pkr CreateTexture",
    "pkr SetRenderTarget", "pkr SetRenderTargets", "pkr SetDepth", "pkr RestoreBackBuffer", "pkr CopyBackBuffer",
    "pkr CopyDepth", "pkr BackBufferSize", "pkr LockTexture", "pkr UnlockTexture", "pkr TexturePriority",
    "pkr TexturePreload", "pkr BufferCreate", "pkr BufferLock", "pkr BufferUnlock", "pkr ShaderDecl",
    "pkr CreateShader", "pkr VSConstF", "pkr PSConstF", "pkr PSConstB", "pkr SetShader", "D3Dev CreateEffect",
    "pkr MaterialState", "pkr SetStreams", "pkr TextureStages", "pkr ResetTextures", "pkr FogParams",
    "pkr FogEnable", "pkr SetLight", "pkr Draw", "pkr Release", "pkr World", "pkr View", "pkr Projection",
    "pkr ColorWrite", "pkr CullFlip",
};

static uint32_t vtable_va;

static void destroy_device(pkr_device *d)
{
    pkr_buffer_release_all(d);
    pkr_texture_release_all(d);
    for (uint32_t i = 0; i < d->query_count; ++i)
        if (d->queries[i].live && d->be->query_destroy) d->be->query_destroy(d, &d->queries[i]);
    free(d->queries);
    for (uint32_t i = 0; i < d->shader_count; ++i) {
        if (d->shaders[i].shader) pkr_shader_release(d, d->shaders[i].shader);
        free(d->shaders[i].tokens);
    }
    free(d->shaders);
    pkr_texcache_report();
    d->be->shutdown(d);
    free(d->textures);
    free(d->buffers);
    if (pkr_dev == d) pkr_dev = NULL;
    free(d);
    PKR_LOG("device destroyed");
}

/* The input queue holds short presses for two presents of this counter
 * (input.c), as it did with the Direct3D 9 device's frame count. */
int pkr_frame_live(void) { return pkr_dev != NULL; }
uint32_t pkr_frame_now(void) { return pkr_dev ? pkr_dev->frame : 0; }

/* CreateDevice (cdecl, no arguments) */
static void native_create_device(void)
{
    int kind = pkr_selected_backend();
    if (pkr_dev) {
        PKR_LOG("CreateDevice while a device is live");
        g_eax = 0; g_esp += 4; return;
    }
    /* The shaders come only from the APK's library file (pkr_shaderlib.c). */
    if (!pkr_lib_load()) void_fatal("native renderer: the shader library assets/shaders/pkr_shaderlib.bin is missing or damaged");
    const pkr_backend *be = kind == PKR_BACKEND_VULKAN ? &pkr_vulkan_backend : &pkr_gles_backend;
    pkr_device *d = (pkr_device *)calloc(1, sizeof *d);
    d->backend_kind = kind;
    d->be = be;
    d->gamma_identity = pkr_gamma_build(0.5f, 1.0f, 0.5f, d->gamma_ramp);
    d->gamma_generation = 1;
    census = pkr_env_int("PK_CENSUS", 0, 0, 1);
    if (!census) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get("debug.pk.census", v);
        census = v[0] == '1';
    }
    pkr_pass_trace = census;
    pkr_watchdog_start();
    pkr_renderer_qa_start();            /* debug.pk.renderer_fail (QA only) may fail this start here */
    if (!be->init(d)) {
        /* The launcher's renderer failure policy: no other renderer or driver takes over (the Vulkan ->
           OpenGL ES fallback is gone); the game stops and the launcher offers its next renderer. */
        char reason[PORT_FAIL_REASON_MAX];
        const char *why = pkr_fail_reason();
        snprintf(reason, sizeof reason, "%s", why[0] ? why : kind == PKR_BACKEND_VULKAN
            ? "Vulkan: the renderer could not start (painkiller.log says why)" : "OpenGL ES: the renderer could not start (painkiller.log says why)");
        PKR_LOG("%s backend failed to start ('%s'): %s", be->name, requested, reason);
        pkr_renderer_failed(reason, 0);
    }
    uint32_t self = void_galloc(DEVICE_SIZE);
    memset(GPTR(self), 0, DEVICE_SIZE);
    void_call_guest_this(D3DEV_CTOR, self, 0, NULL);
    if (!vtable_va) {
        vtable_va = void_galloc(54 * 4);
        for (int i = 0; i < 54; ++i)
            MEM32(vtable_va + 4u * (uint32_t)i) = void_thunk(slot_fns[i], slot_names[i]);
    }
    MEM32(self) = vtable_va;
    MEM32(self + F_D3D) = 0;
    d->guest = self;
    pkr_dev = d;
    MEM32(self + F_D3DDEVICE) = 0;     /* no Direct3D 9 device: effects are native */
    /* Handle 0 is never a texture (the original's vector starts with an empty pair). */
    d->texture_count = 1;
    d->texture_cap = 1024;
    d->textures = (pkr_texture **)calloc(d->texture_cap, sizeof *d->textures);
    d->buffer_cap = 256;
    d->buffers = (pkr_buffer **)calloc(d->buffer_cap, sizeof *d->buffers);
    for (int i = 0; i < PKR_STAGES; ++i) d->stage_texture[i] = -1;
    PKR_LOG("Creating native %s renderer (device %08X)", be->name, self);
    g_eax = self;
    g_esp += 4;
}

void pkr_install(void)
{
    int kind = pkr_selected_backend();
    if (!void_dispatch_find(D3DEV_CREATE_DEVICE)) void_fatal("D3Dev CreateDevice is not lifted");
    void_dispatch_add(D3DEV_CREATE_DEVICE, native_create_device);
    PKR_LOG("renderer: native %s (D3Dev CreateDevice replaced)", pkr_backend_name(kind));
}

