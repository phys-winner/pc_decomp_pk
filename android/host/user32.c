/* user32: window classes, one desktop of borderless top-level windows, the
 * per-thread message queues, PE string resources and the input state the
 * Android layer feeds (cursor position, key states). */
#define _GNU_SOURCE
#include "host.h"
#include "input.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#define U32 "user32.dll"

/* Registered names stay stable for the process. Real ids live in 0xC000..0xFFFF. */
#define CLIP_FORMATS 32
#define CLIP_NAME 128
static char clip_names[CLIP_FORMATS][CLIP_NAME];
static uint32_t clip_count;

WINAPI_EXPORT(U32, RegisterClipboardFormatA, 1)
{
    char *name = void_astr_utf8(ARG(0));
    if (!name || !name[0]) {
        free(name);
        return 0;
    }
    for (uint32_t i = 0; i < clip_count; i++) {
        if (!strcasecmp(clip_names[i], name)) {
            free(name);
            return 0xC000u + i;
        }
    }
    if (clip_count >= CLIP_FORMATS) {
        free(name);
        return 0;
    }
    strncpy(clip_names[clip_count], name, CLIP_NAME - 1);
    clip_names[clip_count][CLIP_NAME - 1] = 0;
    free(name);
    return 0xC000u + clip_count++;
}

#define WM_NULL 0x0000
#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_MOVE 0x0003
#define WM_SIZE 0x0005
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_KILLFOCUS 0x0008
#define WM_PAINT 0x000F
#define WM_CLOSE 0x0010
#define WM_QUIT 0x0012
#define WM_ERASEBKGND 0x0014
#define WM_SHOWWINDOW 0x0018
#define WM_ACTIVATEAPP 0x001C
#define WM_SETCURSOR 0x0020
#define WM_GETMINMAXINFO 0x0024
#define WM_WINDOWPOSCHANGING 0x0046
#define WM_WINDOWPOSCHANGED 0x0047
#define WM_NCCREATE 0x0081
#define WM_NCDESTROY 0x0082
#define WM_NCCALCSIZE 0x0083
#define WM_NCACTIVATE 0x0086
#define WM_KEYDOWN 0x0100
#define WM_KEYUP 0x0101
#define WM_CHAR 0x0102
#define WM_SYSKEYDOWN 0x0104
#define WM_SYSKEYUP 0x0105
#define WM_SYSCHAR 0x0106
#define WM_COMMAND 0x0111
#define WM_SYSCOMMAND 0x0112

/* ------------------------------------------------------------- classes */
typedef struct {
    char name[128];
    uint32_t atom, wndproc, style, cls_extra, extra, instance, icon, cursor, background, menu, icon_sm, guest_name;
    int unicode;
} wclass_t;
static wclass_t classes[64];
static int class_count;
static uint32_t next_atom = 0xC100;

typedef struct {
    uint32_t hwnd;
    wclass_t *cls;
    uint32_t wndproc, style, exstyle, instance, parent, id, userdata;
    int x, y, w, h;
    int normal_x, normal_y, normal_w, normal_h;
    int min_x, min_y, max_x, max_y;
    uint32_t show_state;
    int restore_maximized;
    int visible, unicode, alive;
    int is_dialog;
    uint32_t dialog_result, resource;
    uint32_t thread, menu;
    uint8_t extra[64];
    char title[256];
} window_t;
static window_t windows[32];
static int window_count;
static uint32_t main_window, focus_window;
static uint32_t capture_window;
static pthread_mutex_t user_lock = PTHREAD_MUTEX_INITIALIZER;

static wclass_t *find_class(const char *name, uint32_t atom)
{
    for (int i = 0; i < class_count; ++i) {
        if (atom && classes[i].atom == atom) return &classes[i];
        if (name && !strcasecmp(classes[i].name, name)) return &classes[i];
    }
    return NULL;
}

static window_t *find_window(uint32_t hwnd)
{
    for (int i = 0; i < window_count; ++i) if (windows[i].alive && windows[i].hwnd == hwnd) return &windows[i];
    return NULL;
}

typedef struct { uint32_t hwnd, atom, data; char *name; } window_property;
static window_property properties[128];

static int property_key(uint32_t va, uint32_t *atom, char **name)
{
    *atom = 0; *name = NULL;
    if (va < 0x10000u) { *atom = va; return va != 0; }
    *name = void_wstr_utf8(va);
    return *name != NULL;
}

static window_property *property_find(uint32_t hwnd, uint32_t atom, const char *name)
{
    for (int i = 0; i < 128; ++i) {
        window_property *p = &properties[i];
        if (p->hwnd != hwnd) continue;
        if (name ? p->name && !strcmp(p->name, name) : !p->name && p->atom == atom) return p;
    }
    return NULL;
}

static void properties_remove_window(uint32_t hwnd)
{
    for (int i = 0; i < 128; ++i) if (properties[i].hwnd == hwnd) {
        free(properties[i].name);
        memset(&properties[i], 0, sizeof properties[i]);
    }
}

WINAPI_EXPORT(U32, SetPropW, 3)
{
    if (!find_window(ARG(0))) { void_set_last_error(1400u); return 0; }
    uint32_t atom;
    char *name;
    if (!property_key(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    if (p) { p->data = ARG(2); free(name); return 1; }
    for (int i = 0; i < 128; ++i) if (!properties[i].hwnd) {
        p = &properties[i];
        p->name = name ? strdup(name) : NULL;
        if (name && !p->name) { free(name); return 0; }
        p->hwnd = ARG(0); p->atom = atom; p->data = ARG(2);
        free(name);
        return 1;
    }
    free(name);
    return 0;
}

WINAPI_EXPORT(U32, GetPropW, 2)
{
    uint32_t atom;
    char *name;
    if (!property_key(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    uint32_t result = p ? p->data : 0;
    free(name);
    return result;
}

WINAPI_EXPORT(U32, RemovePropW, 2)
{
    uint32_t atom;
    char *name;
    if (!property_key(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    if (!p) { free(name); return 0; }
    uint32_t result = p->data;
    free(p->name);
    memset(p, 0, sizeof *p);
    free(name);
    return result;
}

static int property_key_a(uint32_t va, uint32_t *atom, char **name)
{
    *atom = 0; *name = NULL;
    if (va < 0x10000u) { *atom = va; return va != 0; }
    *name = void_astr_utf8(va);
    return *name != NULL;
}

WINAPI_EXPORT(U32, SetPropA, 3)
{
    if (!find_window(ARG(0))) { void_set_last_error(1400u); return 0; }
    uint32_t atom;
    char *name;
    if (!property_key_a(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    if (p) { p->data = ARG(2); free(name); return 1; }
    for (int i = 0; i < 128; ++i) if (!properties[i].hwnd) {
        p = &properties[i];
        p->name = name ? strdup(name) : NULL;
        if (name && !p->name) { free(name); return 0; }
        p->hwnd = ARG(0); p->atom = atom; p->data = ARG(2);
        free(name);
        return 1;
    }
    free(name);
    return 0;
}

WINAPI_EXPORT(U32, GetPropA, 2)
{
    uint32_t atom;
    char *name;
    if (!property_key_a(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    uint32_t result = p ? p->data : 0;
    free(name);
    return result;
}

WINAPI_EXPORT(U32, RemovePropA, 2)
{
    uint32_t atom;
    char *name;
    if (!property_key_a(ARG(1), &atom, &name)) return 0;
    window_property *p = property_find(ARG(0), atom, name);
    if (!p) { free(name); return 0; }
    uint32_t result = p->data;
    free(p->name);
    memset(p, 0, sizeof *p);
    free(name);
    return result;
}

uint32_t void_window_main(void) { return main_window; }

uint32_t void_window_thread(uint32_t hwnd)
{
    window_t *win = find_window(hwnd);
    return win ? win->thread : 0;
}

void void_window_client_size(uint32_t hwnd, int *w, int *h)
{
    window_t *win = find_window(hwnd ? hwnd : main_window);
    *w = win && win->show_state != 2 ? win->w : 0;
    *h = win && win->show_state != 2 ? win->h : 0;
}

/* The guest string at va as UTF-8: a class atom (MAKEINTATOM) yields NULL. */
static char *class_name(uint32_t va, int wide, uint32_t *atom)
{
    *atom = 0;
    if (va < 0x10000u) { *atom = va; return NULL; }
    return wide ? void_wstr_utf8(va) : void_astr_utf8(va);
}

static uint32_t register_class(uint32_t wc, int ex, int wide)
{
    /* WNDCLASSA: style, lpfnWndProc, cbClsExtra, cbWndExtra, hInstance, hIcon,
     * hCursor, hbrBackground, lpszMenuName, lpszClassName. WNDCLASSEX has cbSize first. */
    uint32_t base = ex ? wc + 4 : wc;
    uint32_t atom;
    char *name = class_name(MEM32(base + 36), wide, &atom);
    pthread_mutex_lock(&user_lock);
    if (!name || find_class(name, 0) || class_count >= 64) {
        pthread_mutex_unlock(&user_lock);
        free(name);
        void_set_last_error(ERROR_CLASS_ALREADY_EXISTS_);
        return 0;
    }
    wclass_t *c = &classes[class_count++];
    snprintf(c->name, sizeof c->name, "%s", name);
    c->style = MEM32(base);
    c->wndproc = MEM32(base + 4);
    c->cls_extra = MEM32(base + 8);
    c->extra = MEM32(base + 12);
    c->instance = MEM32(base + 16);
    c->icon = MEM32(base + 20);
    c->cursor = MEM32(base + 24);
    c->background = MEM32(base + 28);
    c->menu = MEM32(base + 32);
    c->icon_sm = ex ? MEM32(wc + 44) : c->icon;
    c->unicode = wide;
    c->atom = next_atom++;
    pthread_mutex_unlock(&user_lock);
    VLOG("[void] RegisterClass %s wndproc=%08X atom=%04X", name, c->wndproc, c->atom);
    free(name);
    return c->atom;
}

WINAPI_EXPORT(U32, RegisterClassA, 1) { return register_class(ARG(0), 0, 0); }
WINAPI_EXPORT(U32, RegisterClassW, 1) { return register_class(ARG(0), 0, 1); }
WINAPI_EXPORT(U32, RegisterClassExA, 1) { return register_class(ARG(0), 1, 0); }
WINAPI_EXPORT(U32, RegisterClassExW, 1) { return register_class(ARG(0), 1, 1); }

static uint32_t get_class_info_ex(uint32_t instance, uint32_t name_va, uint32_t out, int wide)
{
    (void)instance;
    if (!void_vm_readable(out, 48) || !void_vm_writable(out, 48) || MEM32(out) != 48) {
        void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    uint32_t atom;
    char *name = class_name(name_va, wide, &atom);
    pthread_mutex_lock(&user_lock);
    wclass_t *c = find_class(name, atom);
    if (c) {
        memset(GPTR(out), 0, 48);
        MEM32(out) = 48;
        MEM32(out + 4) = c->style;
        MEM32(out + 8) = c->wndproc;
        MEM32(out + 12) = c->cls_extra;
        MEM32(out + 16) = c->extra;
        MEM32(out + 20) = c->instance;
        MEM32(out + 24) = c->icon;
        MEM32(out + 28) = c->cursor;
        MEM32(out + 32) = c->background;
        MEM32(out + 36) = c->menu;
        MEM32(out + 44) = c->icon_sm;
        if (!c->guest_name) {
            if (wide) {
                uint32_t units = void_utf8_to_gw(c->name, 0, 0);
                c->guest_name = void_galloc(units * 2u);
                if (c->guest_name) void_utf8_to_gw(c->name, c->guest_name, units);
            } else c->guest_name = void_gstrdup(c->name);
        }
        MEM32(out + 40) = c->guest_name;
    }
    pthread_mutex_unlock(&user_lock);
    free(name);
    return c != NULL;
}
WINAPI_EXPORT(U32, GetClassInfoExA, 3) { return get_class_info_ex(ARG(0), ARG(1), ARG(2), 0); }
WINAPI_EXPORT(U32, GetClassInfoExW, 3) { return get_class_info_ex(ARG(0), ARG(1), ARG(2), 1); }

static uint32_t get_class_long(uint32_t hwnd, int offset)
{
    window_t *w = find_window(hwnd);
    wclass_t *c = w ? w->cls : NULL;
    if (!c) { void_set_last_error(1400u); return 0; }
    switch (offset) {
    case -8: return c->menu;
    case -10: return c->background;
    case -12: return c->cursor;
    case -14: return c->icon;
    case -16: return c->instance;
    case -18: return c->extra;
    case -20: return c->cls_extra;
    case -24: return c->wndproc;
    case -26: return c->style;
    case -32: return c->atom;
    case -34: return c->icon_sm;
    default: void_set_last_error(ERROR_INVALID_PARAMETER_); return 0;
    }
}
WINAPI_EXPORT(U32, GetClassLongA, 2) { return get_class_long(ARG(0), (int)ARG(1)); }
WINAPI_EXPORT(U32, GetClassLongW, 2) { return get_class_long(ARG(0), (int)ARG(1)); }

static uint32_t unregister_class(uint32_t name_va, int wide)
{
    uint32_t atom;
    char *name = class_name(name_va, wide, &atom);
    pthread_mutex_lock(&user_lock);
    wclass_t *c = find_class(name, atom);
    if (c) c->name[0] = 0, c->atom = 0;
    pthread_mutex_unlock(&user_lock);
    free(name);
    return c != NULL;
}

WINAPI_EXPORT(U32, UnregisterClassA, 2) { return unregister_class(ARG(0), 0); }
WINAPI_EXPORT(U32, UnregisterClassW, 2) { return unregister_class(ARG(0), 1); }

static uint32_t register_device_notification(uint32_t recipient, uint32_t filter, uint32_t flags)
{
    if (!(flags & 1u) && !find_window(recipient)) {
        void_set_last_error(1400u);
        return 0;
    }
    void_object *object = void_object_new(VOID_OBJ_OTHER, 0);
    object->data = (void *)(uintptr_t)recipient;
    uint32_t handle = void_handle_new(object);
    VLOG("[void] RegisterDeviceNotification(recipient %08X, filter %08X, flags %u) = %08X", recipient, filter, flags, handle);
    return handle;
}

WINAPI_EXPORT(U32, RegisterDeviceNotificationA, 3) { return register_device_notification(ARG(0), ARG(1), ARG(2)); }
WINAPI_EXPORT(U32, RegisterDeviceNotificationW, 3) { return register_device_notification(ARG(0), ARG(1), ARG(2)); }
WINAPI_EXPORT(U32, UnregisterDeviceNotification, 1)
{
    void_object *object = void_handle_get(ARG(0), VOID_OBJ_OTHER);
    if (!object) {
        void_set_last_error(6u);
        return 0;
    }
    return (uint32_t)void_handle_close(ARG(0));
}

/* ------------------------------------------------------------ messages */
typedef struct { uint32_t hwnd, msg, wparam, lparam, time, x, y; } qmsg_t;
typedef struct queue {
    uint32_t thread;
    qmsg_t items[1024];
    int head, count;
    int quit;
    uint32_t quit_code, active, mouse_active;
} queue_t;
static queue_t queues[32];
static int queue_count;

static queue_t *queue_for(uint32_t thread)
{
    for (int i = 0; i < queue_count; ++i) if (queues[i].thread == thread) return &queues[i];
    if (queue_count >= 32) return NULL;
    queues[queue_count].thread = thread;
    return &queues[queue_count++];
}

static int queue_push(uint32_t thread, uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    int posted = 0;
    pthread_mutex_lock(&user_lock);
    queue_t *q = queue_for(thread);
    if (q && q->count < 1024) {
        qmsg_t *m = &q->items[(q->head + q->count++) % 1024];
        m->hwnd = hwnd; m->msg = msg; m->wparam = wparam; m->lparam = lparam;
        m->time = void_tick_ms();
        void_input_cursor(&m->x, &m->y);
        posted = 1;
    } else if (q) {
        void_log("[void] message queue of thread %u is full; dropped %04X", thread, msg);
    }
    pthread_mutex_unlock(&user_lock);
    void_wait_broadcast();
    return posted;
}

/* A second press of the same button within the double-click time (500 ms)
 * and rectangle (4x4, SM_CXDOUBLECLK) becomes WM_xBUTTONDBLCLK for a window
 * whose class has CS_DBLCLKS, as Windows posts it; the press after that
 * starts a new pair. The Load game list opens a save on a double click. */
static uint32_t dblclk_translate(window_t *w, uint32_t msg, uint32_t lparam)
{
    static uint32_t last_msg, last_lparam;
    static double last_time;
    if (msg != 0x0201u && msg != 0x0204u && msg != 0x0207u) return msg;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    int dx = (int16_t)(lparam & 0xFFFF) - (int16_t)(last_lparam & 0xFFFF);
    int dy = (int16_t)(lparam >> 16) - (int16_t)(last_lparam >> 16);
    int pair = w->cls && (w->cls->style & 0x0008u) && last_msg == msg && now - last_time <= 0.5 &&
               dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2;
    VLOG("[user32] button %04X at %d,%d: class style %08X%s", msg, (int16_t)(lparam & 0xFFFF),
         (int16_t)(lparam >> 16), w->cls ? w->cls->style : 0, pair ? " -> double click" : "");
    last_msg = pair ? 0 : msg;
    last_lparam = lparam;
    last_time = now;
    return pair ? msg + 2u : msg;
}

static uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam);
static uint32_t top_level_window(uint32_t hwnd);
static void activate(window_t *w);

void void_post_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    window_t *capture = find_window(capture_window);
    if (capture && msg >= 0x0200 && msg <= 0x020E) hwnd = capture->hwnd;
    window_t *w = find_window(hwnd ? hwnd : main_window);
    if (!hwnd && msg >= 0x0200 && msg <= 0x020E && focus_window) {
        w = find_window(focus_window);
        while (w && w->parent) w = find_window(w->parent);
    }
    if (!w) return;
    if (w->cls && !strcmp(w->cls->name, "#32770") && msg >= 0x0200 && msg <= 0x020E) {
        int x = (int16_t)(lparam & 0xFFFF), y = (int16_t)(lparam >> 16);
        for (int i = window_count - 1; i >= 0; --i) {
            window_t *child = &windows[i];
            if (child->alive && child->visible && child->parent == w->hwnd &&
                x >= w->x + child->x && y >= w->y + child->y &&
                x < w->x + child->x + child->w && y < w->y + child->y + child->h) {
                w = child;
                break;
            }
        }
    }
    if (msg >= 0x0200 && msg <= 0x020E && msg != 0x020A && msg != 0x020E) {
        uint32_t x = (uint32_t)(int32_t)(int16_t)lparam - (uint32_t)w->x;
        uint32_t y = (uint32_t)(int32_t)(int16_t)(lparam >> 16) - (uint32_t)w->y;
        lparam = (x & 0xFFFF) | ((y & 0xFFFF) << 16);
        if (msg == 0x0201u || msg == 0x0202u)
            VLOG("[input] post %04X hwnd=%08X window=%d,%d %dx%d show=%d -> %d,%d", msg, w->hwnd,
                w->x, w->y, w->w, w->h, w->show_state, (int)(int16_t)x, (int)(int16_t)y);
    }
    if (msg == 0x0201u) {
        queue_t *q = queue_for(w->thread);
        if (q && q->mouse_active != w->hwnd) {
            q->mouse_active = w->hwnd;
            send_message(w->hwnd, 0x0021u, top_level_window(w->hwnd), 0x02010001u);
            if (q->active != w->hwnd) activate(w);
        }
    }
    msg = dblclk_translate(w, msg, lparam);
    queue_push(w->thread, w->hwnd, msg, wparam, lparam);
}

static int matches(const qmsg_t *m, uint32_t hwnd, uint32_t lo, uint32_t hi)
{
    if (hwnd && hwnd != 0xFFFFFFFFu && m->hwnd != hwnd) return 0;
    if (hwnd == 0xFFFFFFFFu && m->hwnd) return 0;
    if (lo || hi) return m->msg >= lo && m->msg <= hi;
    return 1;
}

/* Remove the first matching message into out. Caller holds user_lock. */
static int queue_take(queue_t *q, uint32_t hwnd, uint32_t lo, uint32_t hi, int remove, qmsg_t *out)
{
    for (int i = 0; i < q->count; ++i) {
        qmsg_t *m = &q->items[(q->head + i) % 1024];
        if (!matches(m, hwnd, lo, hi)) continue;
        *out = *m;
        if (remove) {
            for (int k = i; k > 0; --k) q->items[(q->head + k) % 1024] = q->items[(q->head + k - 1) % 1024];
            q->head = (q->head + 1) % 1024;
            --q->count;
        }
        return 1;
    }
    if (q->quit && (!lo || (WM_QUIT >= lo && WM_QUIT <= hi))) {
        out->hwnd = 0; out->msg = WM_QUIT; out->wparam = q->quit_code; out->lparam = 0;
        out->time = void_tick_ms(); out->x = out->y = 0;
        if (remove) q->quit = 0;
        return 1;
    }
    return 0;
}

static uint32_t last_message_time, last_message_pos;

static void store_msg(uint32_t va, const qmsg_t *m)
{
    MEM32(va + 0) = m->hwnd; MEM32(va + 4) = m->msg; MEM32(va + 8) = m->wparam;
    MEM32(va + 12) = m->lparam; MEM32(va + 16) = m->time; MEM32(va + 20) = m->x; MEM32(va + 24) = m->y;
    last_message_time = m->time;
    last_message_pos = ((uint32_t)(m->y & 0xFFFF) << 16) | (uint32_t)(m->x & 0xFFFF);
}

typedef struct { uint32_t hwnd, id, elapse, proc, thread; uint32_t next_ms; int alive; } guest_timer;
static guest_timer guest_timers[32];
static int firing_timers;

static void fire_timers(void)
{
    if (firing_timers) return;
    firing_timers = 1;
    uint32_t now = void_tick_ms();
    for (int i = 0; i < 32; ++i) {
        guest_timer *t = &guest_timers[i];
        if (!t->alive || (int32_t)(now - t->next_ms) < 0) continue;
        t->next_ms = now + (t->elapse ? t->elapse : 1u);
        if (t->proc) {
            uint32_t args[4] = { t->hwnd, 0x0113u, t->id, now };
            void_call_guest(t->proc, 4, args, 1);
        } else if (t->hwnd) {
            queue_push(t->thread, t->hwnd, 0x0113u, t->id, now);
        }
    }
    firing_timers = 0;
}

/* The Android layer's input reaches the queue through this pump. */
static uint32_t track_window, track_flags, track_hover_ms;
static uint64_t track_moved_ns, track_since_ns;

static uint64_t host_monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint32_t)ts.tv_nsec;
}

static void pump_host_input(void)
{
    void_input_pump();
    extern void void_rawinput_pump(void);
    void_rawinput_pump();
    if (!track_window) return;
    uint32_t x, y;
    uint64_t moved;
    void_input_pointer(&x, &y, &moved);
    uint64_t now = host_monotonic_ns();
    if (moved != track_moved_ns) { track_moved_ns = moved; track_since_ns = now; }
    window_t *w = find_window(track_window);
    if (!w || x < (uint32_t)w->x || y < (uint32_t)w->y ||
        x >= (uint32_t)(w->x + w->w) || y >= (uint32_t)(w->y + w->h)) {
        if (track_flags & 2u) {
            uint32_t hwnd = track_window;
            track_window = track_flags = 0;
            void_post_message(hwnd, 0x02A3u, 0, 0);
        } else track_window = track_flags = 0;
    } else if ((track_flags & 1u) && now - track_since_ns >= (uint64_t)track_hover_ms * 1000000u) {
        track_flags &= ~1u;
        void_post_message(track_window, 0x02A1u, 0, 0);
    }
}

WINAPI_EXPORT(U32, TrackMouseEvent, 1)
{
    uint32_t p = ARG(0);
    if (!p || !void_vm_readable(p, 16) || MEM32(p) != 16) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    uint32_t flags = MEM32(p + 4);
    if (flags & 1u) { track_window = track_flags = 0; return 1; }
    if (flags & 0x40000000u) {
        if (!void_vm_writable(p, 16)) { void_set_last_error(998); return 0; }
        MEM32(p + 4) = track_flags;
        MEM32(p + 8) = track_window;
        MEM32(p + 12) = track_hover_ms;
        return 1;
    }
    window_t *w = find_window(MEM32(p + 8));
    if (!w) { void_set_last_error(1400u); return 0; }
    if (!(flags & 3u)) return 1;
    uint32_t x, y;
    void_input_pointer(&x, &y, &track_moved_ns);
    track_window = w->hwnd;
    track_flags = flags & 3u;
    track_hover_ms = MEM32(p + 12) ? MEM32(p + 12) : 400;
    track_since_ns = host_monotonic_ns();
    return 1;
}

/* Two Bink players leave only on WM_KEYUP / WM_SYSKEYUP and discard mouse
 * messages. sub_10050130 is the script player. sub_1009EFF0 is the intro and
 * the level cutscene. RECOMP_ICALL pushes 0xDEAD0000, so the guest return
 * address is not on g_esp. Those two players are the only PeekMessage calls
 * that pass PM_QS_INPUT|PM_REMOVE (0x70001). Neither presents often enough
 * for the two-frame key-up hold to release Escape.
 *
 * Returning the key still does not stop playback: the posted HWND is the main
 * window, DispatchMessage enters that window, and the loop's byte [obj+9]
 * stays set. A second key then reaches unimplemented TranslateAcceleratorA.
 * The loop itself is `cmp byte [obj+9], 0`. Clearing that byte and returning
 * no message sends the guest into its existing stop path (L_1009F640 /
 * L_10050941), which closes Bink and the sound buffer. */
static int movie_playing_flag(uint32_t obj)
{
    if (!obj || (obj & 3u) || !void_vm_readable(obj, 0x38u)) return -1;
    return (int)MEM8(obj + 9);
}

/* g_esp points at the dummy return, 24 bytes under the caller's frame.
 * Intro lpMsg is frame+0x5C (g_esp+0x74) and the object is edi.
 * Script lpMsg is frame+0xB0 (g_esp+0xC8) and the object is [frame+0x20]. */
static uint32_t movie_object(const char **kind)
{
    uint32_t msg = ARG(0);
    uint32_t slot = void_vm_readable(g_esp + 0x38u, 4) ? MEM32(g_esp + 0x38u) : 0;
    if (msg == g_esp + 0x74u) { *kind = "intro"; return g_edi; }
    if (msg == g_esp + 0xC8u) { *kind = "script"; return slot; }
    if (movie_playing_flag(g_edi) == 1) { *kind = "edi"; return g_edi; }
    if (movie_playing_flag(slot) == 1) { *kind = "slot"; return slot; }
    *kind = "?";
    return 0;
}

static int mouse_button_message(uint32_t msg)
{
    return msg >= 0x201u && msg <= 0x209u;
}

static void queue_drop_range(queue_t *q, uint32_t lo, uint32_t hi)
{
    int count = 0;
    for (int i = 0; i < q->count; ++i) {
        qmsg_t item = q->items[(q->head + i) % 1024];
        if (item.msg >= lo && item.msg <= hi) continue;
        q->items[(q->head + count) % 1024] = item;
        ++count;
    }
    q->count = count;
}

#ifdef __ANDROID__
/* Development only: adb shell setprop debug.pk.lua "Console:Cmd_BENCHMARK('C5L1')"
 * runs that Lua once through the engine's Script::DoString(GScript, "%s", text)
 * on the game thread, between frames. A new value runs again. */
static void debug_lua_poll(void)
{
    static uint64_t next_ns;
    static char last[92];
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    if (now < next_ns) return;
    next_ns = now + 250000000ull;
    char value[92] = "";
    if (__system_property_get("debug.pk.lua", value) <= 0 || !strcmp(value, last)) return;
    memcpy(last, value, sizeof last);
    if (value[0] == ' ') return;
    void_log("[pk] debug.pk.lua: %s", value);
    uint32_t args[3] = { 0x14FEBED0u /* GScript */, void_gstrdup("%s"), void_gstrdup(value) };
    uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    void_call_guest(0x10147270u /* Script::DoString */, 3, args, 0);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    void_gfree(args[1]);
    void_gfree(args[2]);
}
#endif

static uint32_t peek_message(uint32_t out, uint32_t hwnd, uint32_t lo, uint32_t hi, uint32_t flags)
{
#ifdef __ANDROID__
    debug_lua_poll();
#endif
    int movie = ARG(4) == 0x70001u;
#ifdef __ANDROID__
    extern void pk_port_movie_pump(void);
    extern void pk_port_tick(void);
    if (movie) pk_port_movie_pump();
    pk_port_tick();
#endif
    const char *kind = "?";
    uint32_t movie_obj = 0;
    int movie_flag = -1;
    if (movie) {
        /* fire_timers and the pump call back into the guest and clobber edi. */
        movie_obj = movie_object(&kind);
        movie_flag = movie_playing_flag(movie_obj);
        static int logged;
        if (!logged) {
            logged = 1;
            void_log("[pk] movie player kind=%s obj=%08X flag=%d", kind, movie_obj, movie_flag);
        }
    }
    fire_timers();
    if (movie) void_input_movie_peek();
    pump_host_input();
    qmsg_t m;
    pthread_mutex_lock(&user_lock);
    queue_t *q = queue_for(void_thread_id());
    int got = q && queue_take(q, hwnd, lo, hi, (flags & 1u) != 0, &m);
    int tap = movie && got && mouse_button_message(m.msg);
    int key = movie && got && m.msg >= 0x100u && m.msg <= 0x105u;
    if ((tap || key) && q) {
        if (tap) queue_drop_range(q, 0x201u, 0x209u);
        queue_drop_range(q, 0x100u, 0x108u);
    }
    pthread_mutex_unlock(&user_lock);
    if (tap) void_input_drop_pointer_edges();
    if (tap || key) {
        if (movie_flag == 1) MEM8(movie_obj + 9) = 0;
        void_log("[pk] movie skip %s obj=%08X flag %d->%d", tap ? "tap" : "key",
            movie_obj, movie_flag, movie_playing_flag(movie_obj));
        /* No MSG goes back. DispatchMessage would enter the main window and
         * the MFC pump calls TranslateAccelerator. The cleared byte makes the
         * player's next loop check take its stop path. */
        return 0;
    }
    if (got && out) store_msg(out, &m);
    return (uint32_t)got;
}
WINAPI_EXPORT(U32, PeekMessageA, 5) { return peek_message(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4)); }
WINAPI_EXPORT(U32, PeekMessageW, 5) { return peek_message(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4)); }

static int queue_nonempty(void *arg)
{
    queue_t *q = (queue_t *)arg;
    return q->count > 0 || q->quit;
}

static uint32_t get_message(uint32_t out, uint32_t hwnd, uint32_t lo, uint32_t hi)
{
    if (!out || !void_vm_writable(out, 28)) { void_set_last_error(998); return 0xFFFFFFFFu; }
    if (hwnd && hwnd != 0xFFFFFFFFu) {
        window_t *window = find_window(hwnd);
        if (!window || window->thread != void_thread_id()) { void_set_last_error(1400); return 0xFFFFFFFFu; }
    }
    for (;;) {
        fire_timers();
        pump_host_input();
        qmsg_t m;
        pthread_mutex_lock(&user_lock);
        queue_t *q = queue_for(void_thread_id());
        int got = q && queue_take(q, hwnd, lo, hi, 1, &m);
        pthread_mutex_unlock(&user_lock);
        if (!q) { void_set_last_error(ERROR_NOT_ENOUGH_MEMORY_); return 0xFFFFFFFFu; }
        if (got) { store_msg(out, &m); return m.msg != WM_QUIT; }
        void_wait_extra_cond(0, NULL, 50, queue_nonempty, q);
    }
}
WINAPI_EXPORT(U32, GetMessageA, 4) { return get_message(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, GetMessageW, 4) { return get_message(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, GetMessageExtraInfo, 0) { return 0; }

WINAPI_EXPORT(U32, GetQueueStatus, 1)
{
    pump_host_input();
    pthread_mutex_lock(&user_lock);
    queue_t *q = queue_for(void_thread_id());
    uint32_t bits = 0;
    if (q) for (int i = 0; i < q->count; ++i) {
        uint32_t msg = q->items[(q->head + i) % 1024].msg;
        if (msg >= 0x100 && msg <= 0x109) bits |= 0x0001;          /* QS_KEY */
        else if (msg >= 0x200 && msg <= 0x20E) bits |= 0x0006;     /* QS_MOUSE */
        else bits |= 0x0008;                                        /* QS_POSTMESSAGE */
    }
    pthread_mutex_unlock(&user_lock);
    return (bits << 16) | bits;
}

WINAPI_EXPORT(U32, MsgWaitForMultipleObjects, 5)
{
    uint32_t count = ARG(0), list = ARG(1), timeout = ARG(3);
    uint32_t handles[64];
    for (uint32_t i = 0; i < count && i < 63; ++i) handles[i] = MEM32(list + 4 * i);
    pump_host_input();
    pthread_mutex_lock(&user_lock);
    queue_t *q = queue_for(void_thread_id());
    pthread_mutex_unlock(&user_lock);
    return void_wait_extra_cond((int)count, handles, timeout, queue_nonempty, q);
}

static uint32_t post_thread_message(uint32_t thread, uint32_t message, uint32_t wparam, uint32_t lparam)
{
    /* Posting cannot create a target thread's USER queue. It is created by
     * Peek/GetMessage or a window operation on that thread, as on Windows. */
    int exists = 0;
    pthread_mutex_lock(&user_lock);
    for (int i = 0; i < queue_count; ++i) if (queues[i].thread == thread) { exists = 1; break; }
    pthread_mutex_unlock(&user_lock);
    if (!exists) { void_set_last_error(1444); return 0; } /* ERROR_INVALID_THREAD_ID */
    if (!queue_push(thread, 0, message, wparam, lparam)) {
        void_set_last_error(1816); /* ERROR_NOT_ENOUGH_QUOTA */
        return 0;
    }
    return 1;
}
WINAPI_EXPORT(U32, PostThreadMessageA, 4) { return post_thread_message(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, PostThreadMessageW, 4) { return post_thread_message(ARG(0), ARG(1), ARG(2), ARG(3)); }

static uint32_t post_message(uint32_t hwnd, uint32_t message, uint32_t wparam, uint32_t lparam)
{
    window_t *w = find_window(hwnd);
    if (!w && hwnd) { void_set_last_error(1400u); return 0; }
    if (!queue_push(w ? w->thread : void_thread_id(), hwnd, message, wparam, lparam)) {
        void_set_last_error(1816); return 0;
    }
    return 1;
}
WINAPI_EXPORT(U32, PostMessageA, 4) { return post_message(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, PostMessageW, 4) { return post_message(ARG(0), ARG(1), ARG(2), ARG(3)); }

WINAPI_EXPORT(U32, PostQuitMessage, 1)
{
    pthread_mutex_lock(&user_lock);
    queue_t *q = queue_for(void_thread_id());
    if (q) { q->quit = 1; q->quit_code = ARG(0); }
    pthread_mutex_unlock(&user_lock);
    void_log("[void] PostQuitMessage(%u) from %08X", ARG(0), g_cur_func);
    return 0;
}

static uint32_t send_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    window_t *w = find_window(hwnd);
    if (!w || !w->wndproc) return 0;
    if (msg == 0x0111u) void_log("[ui] command hwnd=%08X id=%u notify=%u lparam=%08X", hwnd,
        wparam & 0xFFFFu, wparam >> 16, lparam);
    uint32_t args[4] = { hwnd, msg, wparam, lparam };
    uint32_t result = void_call_guest(w->wndproc, 4, args, 1);
    return result;
}

uint32_t void_send_message(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    return send_message(hwnd ? hwnd : main_window, msg, wparam, lparam);
}

WINAPI_EXPORT(U32, SendMessageA, 4) { return send_message(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, SendMessageW, 4) { return send_message(ARG(0), ARG(1), ARG(2), ARG(3)); }

WINAPI_EXPORT(U32, DispatchMessageA, 1)
{
    uint32_t m = ARG(0);
    if (!MEM32(m)) return 0;
    return send_message(MEM32(m), MEM32(m + 4), MEM32(m + 8), MEM32(m + 12));
}
WINAPI_EXPORT(U32, DispatchMessageW, 1)
{
    uint32_t m = ARG(0);
    if (!MEM32(m)) return 0;
    VLOG("[dialog] DispatchMessageW target=%08X msg=%04X proc=%08X", MEM32(m), MEM32(m + 4),
         find_window(MEM32(m)) ? find_window(MEM32(m))->wndproc : 0);
    return send_message(MEM32(m), MEM32(m + 4), MEM32(m + 8), MEM32(m + 12));
}

/* MFC's pump calls this for every key. No accelerator table is installed, so
 * the message is not translated and the caller dispatches it normally. */
WINAPI_EXPORT(U32, TranslateAcceleratorA, 3) { return 0; }
WINAPI_EXPORT(U32, TranslateAcceleratorW, 3) { return 0; }
/* MFC asks this before every key. Painkiller has no MDI children, so the key
 * stays with the game window. Returning 0 is "not translated". */
WINAPI_EXPORT(U32, TranslateMDISysAccel, 2) { return 0; }

WINAPI_EXPORT(U32, TranslateMessage, 1)
{
    uint32_t m = ARG(0), msg = MEM32(m + 4), vk = MEM32(m + 8);
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return 0;
    uint32_t ch = void_input_vk_char(vk);
    if (!ch) return 0;
    window_t *w = find_window(MEM32(m));
    queue_push(w ? w->thread : void_thread_id(), MEM32(m), msg == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR, ch, MEM32(m + 12));
    return 1;
}

WINAPI_EXPORT(U32, RegisterWindowMessageA, 1)
{
    static char names[64][128];
    static int count;
    char *name = void_astr_utf8(ARG(0));
    uint32_t id = 0;
    pthread_mutex_lock(&user_lock);
    for (int i = 0; i < count; ++i) if (!strcasecmp(names[i], name)) id = 0xC000u + (uint32_t)i;
    if (!id && count < 64) { snprintf(names[count], 128, "%s", name); id = 0xC000u + (uint32_t)count++; }
    pthread_mutex_unlock(&user_lock);
    free(name);
    return id;
}

/* ------------------------------------------------------------- windows */
static uint32_t def_window_proc(uint32_t hwnd, uint32_t msg, uint32_t wparam, uint32_t lparam)
{
    (void)wparam; (void)lparam;
    switch (msg) {
    case WM_NCCREATE: return 1;
    case WM_CLOSE: {
        uint32_t arg = hwnd;
        (void)arg;
        window_t *w = find_window(hwnd);
        if (w) {
            send_message(hwnd, WM_DESTROY, 0, 0);
            send_message(hwnd, WM_NCDESTROY, 0, 0);
            w->alive = 0;
            if (capture_window == hwnd) capture_window = 0;
            queue_t *q = queue_for(w->thread);
            if (q && q->active == hwnd) q->active = 0;
            if (focus_window == hwnd) focus_window = 0;
            if (main_window == hwnd) main_window = 0;
        }
        return 0;
    }
    case WM_GETMINMAXINFO: {
        if (!lparam || !void_vm_writable(lparam, 40)) return 0;
        int sw, sh;
        void_input_screen_size(&sw, &sh);
        MEM32(lparam + 8) = (uint32_t)sw;
        MEM32(lparam + 12) = (uint32_t)sh;
        MEM32(lparam + 16) = 0;
        MEM32(lparam + 20) = 0;
        MEM32(lparam + 24) = 112;
        MEM32(lparam + 28) = 27;
        MEM32(lparam + 32) = (uint32_t)sw;
        MEM32(lparam + 36) = (uint32_t)sh;
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SETCURSOR: return 1;
    case WM_NCACTIVATE: return 1;
    case WM_SYSCOMMAND: return 0;
    default: return 0;
    }
}

/* MDI frame default. The client is still null while the frame is created, and
 * those messages (GETMINMAXINFO, NCCREATE, CREATE) belong to DefWindowProc. */
WINAPI_EXPORT(U32, DefFrameProcA, 5)
{
    return def_window_proc(ARG(0), ARG(2), ARG(3), ARG(4));
}
WINAPI_EXPORT(U32, DefFrameProcW, 5)
{
    return def_window_proc(ARG(0), ARG(2), ARG(3), ARG(4));
}

int void_frame_proc_selftest(void)
{
    const void_shim *shim = void_shim_find("user32.dll", "DefFrameProcA", 0);
    if (!shim) return 1;
    uint32_t va = void_thunk(shim->fn, shim->name);
    uint32_t info = void_galloc(40);
    if (!info) return 2;
    memset(GPTR(info), 0xA5, 40);
    uint32_t args[5] = { 0, 0, WM_NCCREATE, 0, 0 };
    if (void_call_guest(va, 5, args, 1) != 1) { void_gfree(info); return 3; }
    int sw, sh;
    void_input_screen_size(&sw, &sh);
    args[2] = WM_GETMINMAXINFO;
    args[4] = info;
    int bad = void_call_guest(va, 5, args, 1) != 0 ||
        MEM32(info + 8) != (uint32_t)sw || MEM32(info + 12) != (uint32_t)sh ||
        MEM32(info + 16) != 0 || MEM32(info + 24) != 112 || MEM32(info + 28) != 27 ||
        MEM32(info + 32) != (uint32_t)sw || MEM32(info + 36) != (uint32_t)sh;
    void_gfree(info);
    if (bad) return 4;
    void_log("[selftest] DefFrameProcA NCCREATE and GETMINMAXINFO PASS");
    return 0;
}

WINAPI_EXPORT(U32, DefWindowProcA, 4) { return def_window_proc(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, DefWindowProcW, 4) { return def_window_proc(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_EXPORT(U32, CallWindowProcW, 5)
{
    uint32_t args[4] = { ARG(1), ARG(2), ARG(3), ARG(4) };
    return void_call_guest(ARG(0), 4, args, 1);
}
WINAPI_EXPORT(U32, CallWindowProcA, 5)
{
    uint32_t args[4] = { ARG(1), ARG(2), ARG(3), ARG(4) };
    return void_call_guest(ARG(0), 4, args, 1);
}

static void notify_geometry(window_t *w)
{
    uint32_t pos = void_galloc(28);
    MEM32(pos) = w->hwnd; MEM32(pos + 8) = (uint32_t)w->x; MEM32(pos + 12) = (uint32_t)w->y;
    MEM32(pos + 16) = (uint32_t)w->w; MEM32(pos + 20) = (uint32_t)w->h;
    send_message(w->hwnd, WM_WINDOWPOSCHANGED, 0, pos);
    void_gfree(pos);
    send_message(w->hwnd, WM_SIZE, w->show_state == 2 ? 1 : w->show_state == 3 ? 2 : 0,
        w->show_state == 2 ? 0 : ((uint32_t)(w->h & 0xFFFF) << 16) | (uint32_t)(w->w & 0xFFFF));
    send_message(w->hwnd, WM_MOVE, 0, ((uint32_t)(w->y & 0xFFFF) << 16) | (uint32_t)(w->x & 0xFFFF));
}

static uint32_t top_level_window(uint32_t hwnd)
{
    window_t *w = find_window(hwnd);
    while (w && w->parent) w = find_window(w->parent);
    return w ? w->hwnd : 0;
}

/* A hidden or minimized window is not the one TickEngine compares against
 * the device popup. The menu still treats the focused MFC frame as foreground
 * after that frame is hidden, so only TickEngine's caller gets the popup. */
static int window_on_screen(window_t *w)
{
    return w && w->alive && w->visible && w->show_state != 2;
}

static uint32_t shown_top_level(void)
{
    uint32_t popup = 0, other = 0;
    for (int i = window_count - 1; i >= 0; --i) {
        window_t *w = &windows[i];
        if (!window_on_screen(w) || (w->style & 0x40000000u)) continue;
        if (w->style & 0x80000000u) { popup = w->hwnd; break; }
        if (!other) other = w->hwnd;
    }
    return popup ? popup : other;
}

static void activate(window_t *w)
{
    queue_t *q = queue_for(w->thread);
    if (q) q->active = w->hwnd;
    if (focus_window == w->hwnd) return;
    focus_window = w->hwnd;
    send_message(w->hwnd, WM_ACTIVATEAPP, 1, 0);
    send_message(w->hwnd, WM_NCACTIVATE, 1, 0);
    send_message(w->hwnd, WM_ACTIVATE, 1, 0);       /* WA_ACTIVE */
    send_message(w->hwnd, WM_SETFOCUS, 0, 0);
}

static void save_normal_position(window_t *w)
{
    if (w->show_state == 1) {
        w->normal_x = w->x; w->normal_y = w->y;
        w->normal_w = w->w; w->normal_h = w->h;
    }
}

static uint32_t last_minimized;   /* the window SW_MINIMIZE last applied to (message_box) */

static uint32_t show_window(window_t *w, uint32_t command)
{
    uint32_t previous_visible = w->visible;
    /* _ALERT minimizes the desktop window before its synchronous dialog.
     * Our recovery reporter returns Ignore immediately: avoid WM_SIZE(0,0),
     * activation callbacks and renderer resource churn for this pair. */
    extern __thread unsigned pk_script_reporting;
    if (command == 6 && pk_script_reporting) return previous_visible;
    if (command > 11) return previous_visible;
    if (command == 6) last_minimized = w->hwnd;
    uint32_t state = w->show_state;
    switch (command) {
    case 1: case 4: state = 1; w->restore_maximized = 0; break;
    case 2: case 6: case 7: case 11:
        if (state != 2) w->restore_maximized = state == 3;
        state = 2; break;
    case 3: state = 3; w->restore_maximized = 1; break;
    case 9: state = state == 2 && w->restore_maximized ? 3 : 1; break;
    default: break; /* HIDE/SHOW/SHOWNA/SHOWDEFAULT preserve placement mode. */
    }
    int changed = state != w->show_state;
    if (changed) {
        save_normal_position(w);
        if (state == 1) {
            w->x = w->normal_x; w->y = w->normal_y; w->w = w->normal_w; w->h = w->normal_h;
        } else if (state == 3) {
            void_input_screen_size(&w->w, &w->h);
            w->x = w->y = 0;
        } else {
            /* No taskbar icons on this borderless desktop: minimized windows
             * have an empty client, while normal geometry remains saved. */
            if (w->min_x != -1) w->x = w->min_x;
            if (w->min_y != -1) w->y = w->min_y;
            w->w = w->h = 0;
        }
        w->show_state = state;
    }
    w->style = (w->style & ~0x21000000u) | (state == 2 ? 0x20000000u : state == 3 ? 0x01000000u : 0);
    w->visible = command != 0;
    if (w->visible != (int)previous_visible) send_message(w->hwnd, WM_SHOWWINDOW, w->visible, 0);
    if (changed || (w->visible && !previous_visible)) notify_geometry(w);
    if (w->visible && state != 2 && command != 4 && command != 8) activate(w);
    else if (!w->visible && (focus_window == w->hwnd ||
             (focus_window && top_level_window(focus_window) == w->hwnd))) {
        uint32_t alt = shown_top_level();
        window_t *next = alt ? find_window(alt) : NULL;
        if (next) activate(next);
        else focus_window = 0;
    }
    return previous_visible;
}

/* PKRender3D uses the logical Android client size. The engine sizes its
 * offscreen views separately against their allocated render targets. */
static int pk_lw, pk_lh, pk_window_logged;

static int pk_logical_size(int *w, int *h)
{
    if (!pk_lw) {
        const char *sw = getenv("CRASHDAY_RENDER_WIDTH");
        const char *sh = getenv("CRASHDAY_RENDER_HEIGHT");
        if (!sw || !sh) return 0;
        int lw = atoi(sw), lh = atoi(sh);
        if (lw < 8 || lh < 8 || lw > 8192 || lh > 8192 || lw < lh) return 0;
        pk_lw = lw;
        pk_lh = lh;
    }
    *w = pk_lw;
    *h = pk_lh;
    return 1;
}

static int pk_render_window(const window_t *w)
{
    return w && w->cls && !strcasecmp(w->cls->name, "PKRender3D");
}

static void pk_apply_render_size(window_t *w)
{
    int lw, lh;
    if (!pk_render_window(w) || !pk_logical_size(&lw, &lh)) return;
    if (w->w == lw && w->h == lh && w->normal_w == lw && w->normal_h == lh) return;
    w->w = w->normal_w = lw;
    w->h = w->normal_h = lh;
    w->x = w->y = w->normal_x = w->normal_y = 0;
    if (!pk_window_logged) {
        pk_window_logged = 1;
        void_log("[pk] render window %dx%d", lw, lh);
    }
}

/* Windows registers MDICLIENT itself. MFC's frame OnCreate creates one by that
 * name, and a missing class makes the frame fail WM_CREATE. */
static uint32_t mdiclient_proc_va;

static void mdiclient_proc(void)
{
    g_eax = ARG(1) == WM_NCCREATE ? 1u : 0u;
    g_esp += 4u + 16u;
}

static uint32_t create_window(uint32_t exstyle, uint32_t class_va, uint32_t title_va, uint32_t style,
    int x, int y, int cx, int cy, uint32_t parent, uint32_t menu, uint32_t instance, uint32_t param, int wide)
{
    uint32_t atom;
    char *name = class_name(class_va, wide, &atom);
    char *title = wide ? void_wstr_utf8(title_va) : void_astr_utf8(title_va);
    pthread_mutex_lock(&user_lock);
    wclass_t *c = find_class(name, atom);
    if (!c && name && !strcasecmp(name, "mdiclient")) {
        pthread_mutex_unlock(&user_lock);
        if (!mdiclient_proc_va) mdiclient_proc_va = void_thunk(mdiclient_proc, "MDICLIENT");
        pthread_mutex_lock(&user_lock);
        c = find_class("MDICLIENT", 0);
        if (!c && class_count < 64 && mdiclient_proc_va) {
            c = &classes[class_count++];
            memset(c, 0, sizeof *c);
            snprintf(c->name, sizeof c->name, "MDICLIENT");
            c->wndproc = mdiclient_proc_va;
            c->style = 0x000Bu;
            c->atom = next_atom++;
            void_log("[void] registered builtin class MDICLIENT");
        }
    }
    if (!c || window_count >= 32) {
        pthread_mutex_unlock(&user_lock);
        void_log("[void] CreateWindowEx: unknown class %s", name ? name : "(atom)");
        free(name); free(title);
        void_set_last_error(1407u);    /* ERROR_CANNOT_FIND_WND_CLASS */
        return 0;
    }
    window_t *w = &windows[window_count];
    memset(w, 0, sizeof *w);
    w->hwnd = 0x00010010u + 0x10u * (uint32_t)window_count++;
    w->cls = c;
    w->wndproc = c->wndproc;
    w->style = style;
    w->exstyle = exstyle;
    w->instance = instance;
    w->parent = parent;
    w->id = menu;
    w->menu = menu;
    int sw, sh;
    void_input_screen_size(&sw, &sh);
    w->x = x == (int)0x80000000 ? 0 : x;
    w->y = y == (int)0x80000000 ? 0 : y;
    w->w = cx == (int)0x80000000 ? sw : cx;
    w->h = cy == (int)0x80000000 ? sh : cy;
    w->normal_x = w->x; w->normal_y = w->y; w->normal_w = w->w; w->normal_h = w->h;
    w->min_x = w->min_y = w->max_x = w->max_y = -1;
    w->show_state = style & 0x20000000u ? 2 : style & 0x01000000u ? 3 : 1;
    w->restore_maximized = w->show_state == 3;
    if (w->show_state == 3 || ((style & 0x80000000u) && w->w == sw && w->h == sh)) {
        w->x = w->y = 0;
        w->normal_x = w->normal_y = 0;
    }
    if (w->show_state == 3) { w->w = sw; w->h = sh; }
    else if (w->show_state == 2) w->w = w->h = 0;
    else pk_apply_render_size(w);
    w->unicode = wide;
    w->alive = 1;
    w->thread = void_thread_id();
    snprintf(w->title, sizeof w->title, "%s", title ? title : "");
    if (!parent && !main_window) main_window = w->hwnd;
    pthread_mutex_unlock(&user_lock);
    void_log("[void] CreateWindowEx class=%s title=\"%s\" style=%08X ex=%08X %dx%d at %d,%d -> %08X",
        c->name, w->title, style, exstyle, w->w, w->h, w->x, w->y, w->hwnd);
    free(name); free(title);
    /* CREATESTRUCT for WM_NCCREATE/WM_CREATE. */
    uint32_t cs = void_galloc(48);
    MEM32(cs + 0) = param; MEM32(cs + 4) = instance; MEM32(cs + 8) = menu; MEM32(cs + 12) = parent;
    MEM32(cs + 16) = (uint32_t)w->h; MEM32(cs + 20) = (uint32_t)w->w;
    MEM32(cs + 24) = (uint32_t)w->y; MEM32(cs + 28) = (uint32_t)w->x;
    MEM32(cs + 32) = style; MEM32(cs + 36) = title_va; MEM32(cs + 40) = class_va; MEM32(cs + 44) = exstyle;
    uint32_t hwnd = w->hwnd;
    uint32_t cbt = void_galloc(8);
    if (cbt) {
        extern int void_hook_notify(uint32_t id, uint32_t ncode, uint32_t wparam, uint32_t lparam);
        MEM32(cbt) = cs;
        MEM32(cbt + 4) = 0;
        int rejected = void_hook_notify(5, 3, hwnd, cbt);
        void_gfree(cbt);
        if (rejected) {
            void_log("[void] WH_CBT rejected window %08X", hwnd);
            void_gfree(cs);
            w->alive = 0;
            return 0;
        }
    }
    uint32_t minmax = void_galloc(40);
    send_message(hwnd, WM_GETMINMAXINFO, 0, minmax);
    void_gfree(minmax);
    if (!send_message(hwnd, WM_NCCREATE, 0, cs)) {
        void_log("[void] WM_NCCREATE rejected window %08X", hwnd);
        void_gfree(cs);
        w->alive = 0;
        return 0;
    }
    send_message(hwnd, WM_NCCALCSIZE, 0, 0);
    if (send_message(hwnd, WM_CREATE, 0, cs) == 0xFFFFFFFFu) {
        void_log("[void] WM_CREATE rejected window %08X", hwnd);
        void_gfree(cs);
        w->alive = 0;
        return 0;
    }
    void_gfree(cs);
    notify_geometry(w);
    if (style & 0x10000000u) {           /* WS_VISIBLE */
        w->visible = 1;
        send_message(hwnd, WM_SHOWWINDOW, 1, 0);
        activate(w);
    }
    return hwnd;
}

WINAPI_EXPORT(U32, CreateWindowExA, 12)
{
    return create_window(ARG(0), ARG(1), ARG(2), ARG(3), (int)ARG(4), (int)ARG(5), (int)ARG(6), (int)ARG(7),
        ARG(8), ARG(9), ARG(10), ARG(11), 0);
}

WINAPI_EXPORT(U32, CreateWindowExW, 12)
{
    return create_window(ARG(0), ARG(1), ARG(2), ARG(3), (int)ARG(4), (int)ARG(5), (int)ARG(6), (int)ARG(7),
        ARG(8), ARG(9), ARG(10), ARG(11), 1);
}

extern uint32_t void_resource_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *size);
extern uint32_t void_resource_find_a(uint32_t module, uint32_t type, uint32_t name, uint32_t *size);

static uint32_t dialog_field(uint32_t data, uint32_t size, uint32_t *offset)
{
    if (*offset + 2 > size) return 0;
    uint32_t value = MEM16(data + *offset);
    if (!value) { *offset += 2; return 0; }
    if (value == 0xFFFFu) {
        if (*offset + 4 > size) return 0;
        *offset += 4;
        return 0xFFFF0000u | MEM16(data + *offset - 2);
    }
    uint32_t start = *offset;
    while (*offset + 2 <= size) {
        if (!MEM16(data + *offset)) { *offset += 2; return data + start; }
        *offset += 2;
    }
    return 0;
}

static uint32_t dialog_text_va(const char *text)
{
    uint32_t length = (uint32_t)strlen(text) + 1, out = void_galloc(length * 2);
    if (out) void_utf8_to_gw(text, out, length);
    return out;
}

static wclass_t *dialog_class(const char *name, uint32_t proc)
{
    pthread_mutex_lock(&user_lock);
    wclass_t *c = find_class(name, 0);
    if (!c && class_count < 64) {
        c = &classes[class_count++];
        memset(c, 0, sizeof *c);
        snprintf(c->name, sizeof c->name, "%s", name);
        c->atom = next_atom++;
        c->wndproc = proc;
        c->unicode = 1;
    }
    pthread_mutex_unlock(&user_lock);
    return c;
}

WINAPI_EXPORT(U32, BuiltinControlProc, 4)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    if (ARG(1) == WM_NCCREATE) return 1;
    if ((ARG(1) == 0x0202u || (ARG(1) == WM_KEYDOWN && (ARG(2) == 0x20u || ARG(2) == 0x0Du))) && w->id) {
        VLOG("[dialog] control %08X command %u", w->hwnd, w->id);
        return send_message(w->parent, 0x0111u, w->id, w->hwnd);
    }
    return 0;
}

static uint32_t launcher_dialog, launcher_button;
extern void void_android_launcher_ready(void) __attribute__((weak));

int void_window_launcher_click(void)
{
    window_t *dialog = find_window(launcher_dialog), *button = find_window(launcher_button);
    if (!dialog || !button) return 0;
    void_input_mouse_warp(dialog->x + button->x + button->w / 2,
        dialog->y + button->y + button->h / 2);
    extern void void_input_mouse_button_immediate(int, int);
    void_input_mouse_button_immediate(0, 1);
    void_input_mouse_button_immediate(0, 0);
    return 1;
}

static uint32_t dialog_create(uint32_t instance, uint32_t resource, uint32_t parent, uint32_t proc, uint32_t param)
{
    uint32_t data, size;
    if (!proc || !(data = void_resource_find(instance, 5, resource, &size)) || size < 26 ||
        MEM16(data) != 1 || MEM16(data + 2) != 0xFFFFu) {
        void_log("[dialog] resource %08X is not a supported DLGTEMPLATEEX", resource);
        return 0;
    }
    uint32_t style = MEM32(data + 12), exstyle = MEM32(data + 8), count = MEM16(data + 16), offset = 26;
    if (count > 16) return 0;
    (void)dialog_field(data, size, &offset);
    uint32_t class_va = dialog_field(data, size, &offset), title = dialog_field(data, size, &offset);
    if (style & 0x40u) {
        if (offset + 6 > size) return 0;
        offset += 6;
        (void)dialog_field(data, size, &offset);
    }
    int allocated_class = !class_va;
    if (allocated_class) class_va = dialog_text_va("#32770");
    int16_t tx = (int16_t)MEM16(data + 18), ty = (int16_t)MEM16(data + 20);
    int width = 2 * (int16_t)MEM16(data + 22), height = 2 * (int16_t)MEM16(data + 24);
    int sw, sh;
    void_input_screen_size(&sw, &sh);
    int x = 2 * tx, y = 2 * ty;
    if (style & 0x800u) { x = (sw - width) / 2; y = (sh - height) / 2; }
    uint32_t control_proc = void_thunk(BuiltinControlProc_entry, "DialogControl");
    if (!dialog_class("#32770", control_proc)) return 0;
    uint32_t hwnd = create_window(exstyle, class_va, title, style, x, y, width, height, parent, 0, instance, param, 1);
    if (allocated_class) void_gfree(class_va);
    if (!hwnd) return 0;
    window_t *dialog = find_window(hwnd);
    dialog->is_dialog = 1;
    dialog->resource = resource;
    dialog->wndproc = proc;
    uint32_t first_button = 0;
    for (uint32_t i = 0; i < count; ++i) {
        offset = (offset + 3) & ~3u;
        if (offset + 24 > size) return 0;
        uint32_t item_style = MEM32(data + offset + 8), item_exstyle = MEM32(data + offset + 4);
        int16_t ix = (int16_t)MEM16(data + offset + 12), iy = (int16_t)MEM16(data + offset + 14);
        int16_t iw = (int16_t)MEM16(data + offset + 16), ih = (int16_t)MEM16(data + offset + 18);
        uint32_t id = MEM32(data + offset + 20);
        offset += 24;
        uint32_t item_class = dialog_field(data, size, &offset), item_title = dialog_field(data, size, &offset);
        if (offset + 2 > size) return 0;
        uint32_t extra = MEM16(data + offset);
        offset += 2;
        if (offset + extra > size) return 0;
        offset += extra;
        uint32_t icon = item_class == (0xFFFF0000u | 130u) && (item_title & 0xFFFF0000u) == 0xFFFF0000u ?
            item_title & 0xFFFFu : 0;
        const char *builtin = NULL;
        if (item_class == (0xFFFF0000u | 128u)) builtin = "Button";
        else if (item_class == (0xFFFF0000u | 130u)) builtin = "Static";
        if (builtin) {
            if (!control_proc) control_proc = void_thunk(BuiltinControlProc_entry, "DialogControl");
            if (!dialog_class(builtin, control_proc)) return 0;
            item_class = dialog_text_va(builtin);
        }
        if (icon) item_title = 0;
        uint32_t child = create_window(item_exstyle, item_class, item_title, item_style,
            2 * ix, 2 * iy, 2 * iw, 2 * ih, hwnd, id, instance, 0, 1);
        if (builtin) void_gfree(item_class);
        if (!child) return 0;
        find_window(child)->resource = icon;
        if (id && (item_style & 0x00010000u) && !first_button) first_button = child;
    }
    (void)send_message(hwnd, 0x0110u, first_button ? first_button : hwnd, param);
    launcher_dialog = hwnd;
    launcher_button = first_button;
    if (void_android_launcher_ready) void_android_launcher_ready();
    VLOG("[dialog] CreateDialogParamW(%08X) -> %08X", resource, hwnd);
    return hwnd;
}

WINAPI_EXPORT(U32, CreateDialogParamW, 5) { return dialog_create(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4)); }

WINAPI_EXPORT(U32, GetDlgItem, 2)
{
    for (int i = 0; i < window_count; ++i)
        if (windows[i].alive && windows[i].parent == ARG(0) && windows[i].id == ARG(1)) return windows[i].hwnd;
    return 0;
}

WINAPI_EXPORT(U32, SetDlgItemTextA, 3)
{
    window_t *w = find_window(ARG(0));
    char *text = void_astr_utf8(ARG(2));
    if (w && text) snprintf(w->title, sizeof w->title, "%s", text);
    free(text);
    return w && text;
}
WINAPI_EXPORT(U32, SetDlgItemTextW, 3)
{
    window_t *w = find_window(ARG(0));
    char *text = void_wstr_utf8(ARG(2));
    if (w && text) snprintf(w->title, sizeof w->title, "%s", text);
    free(text);
    return w && text;
}
WINAPI_EXPORT(U32, GetDlgItemTextA, 4)
{
    window_t *w = find_window(ARG(0));
    return w ? void_utf8_to_ga(w->title, ARG(2), ARG(3)) : 0;
}
WINAPI_EXPORT(U32, GetDlgItemTextW, 4)
{
    window_t *w = find_window(ARG(0));
    return w ? void_utf8_to_gw(w->title, ARG(2), ARG(3)) : 0;
}
WINAPI_EXPORT(U32, SendDlgItemMessageA, 5)
{
    for (int i = 0; i < window_count; ++i)
        if (windows[i].alive && windows[i].parent == ARG(0) && windows[i].id == ARG(1))
            return send_message(windows[i].hwnd, ARG(2), ARG(3), ARG(4));
    return 0;
}
WINAPI_EXPORT(U32, SendDlgItemMessageW, 5)
{
    for (int i = 0; i < window_count; ++i)
        if (windows[i].alive && windows[i].parent == ARG(0) && windows[i].id == ARG(1))
            return send_message(windows[i].hwnd, ARG(2), ARG(3), ARG(4));
    return 0;
}
WINAPI_EXPORT(U32, CheckDlgButton, 3)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    w->extra[0] = (uint8_t)ARG(2);
    return 1;
}
WINAPI_EXPORT(U32, IsDlgButtonChecked, 2)
{
    window_t *w = find_window(ARG(0));
    return w ? w->extra[0] : 0;
}
WINAPI_EXPORT(U32, GetDialogBaseUnits, 0) { return 0x00100008u; }
WINAPI_EXPORT(U32, EndDialog, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w || !w->is_dialog) return 0;
    w->dialog_result = ARG(1);
    w->alive = 0;
    if (capture_window == w->hwnd) capture_window = 0;
    if (focus_window == w->hwnd) focus_window = 0;
    if (main_window == w->hwnd) main_window = 0;
    return 1;
}

static uint32_t is_dialog_message(void);
WINAPI_EXPORT(U32, IsDialogMessageW, 2) { return is_dialog_message(); }
WINAPI_EXPORT(U32, IsDialogMessageA, 2) { return is_dialog_message(); }
static uint32_t is_dialog_message(void)
{
    window_t *dialog = find_window(ARG(0));
    VLOG("[dialog] IsDialogMessageW enter hwnd=%08X msg=%08X target=%08X dialog=%08X is_dialog=%d readable=%d",
         ARG(0), ARG(1), ARG(1) ? MEM32(ARG(1)) : 0, dialog ? dialog->hwnd : 0,
         dialog ? dialog->is_dialog : -1, ARG(1) ? void_vm_readable(ARG(1), 16) : 0);
    if (!dialog || !dialog->is_dialog || !ARG(1) || !void_vm_readable(ARG(1), 16)) return 0;
    uint32_t target_va = MEM32(ARG(1)), msg = MEM32(ARG(1) + 4);
    uint32_t wparam = MEM32(ARG(1) + 8), lparam = MEM32(ARG(1) + 12);
    window_t *target = find_window(target_va);
    VLOG("[dialog] IsDialogMessageW hwnd=%08X target=%08X msg=%04X dialog=%08X flags=%d parent=%08X",
         ARG(0), target_va, msg, dialog ? dialog->hwnd : 0, dialog ? dialog->is_dialog : -1,
         target ? target->parent : 0);
    if (!target || (target != dialog && target->parent != dialog->hwnd)) return 0;
    if (msg == WM_KEYDOWN) {
        if (wparam == 0x09u) {
            int start = -1, direction = void_input_key_state(0x10) < 0 ? -1 : 1;
            for (int i = 0; i < window_count; ++i) if (windows[i].hwnd == focus_window) { start = i; break; }
            for (int step = 1; step <= window_count; ++step) {
                int index = (start + direction * step) % window_count;
                if (index < 0) index += window_count;
                window_t *next = &windows[index];
                if (next->alive && next->parent == dialog->hwnd && (next->style & 0x00010000u)) {
                    activate(next);
                    break;
                }
            }
            return 1;
        }
        if (wparam == 0x1Bu) { (void)send_message(dialog->hwnd, 0x0111u, 2, 0); return 1; }
        if (wparam == 0x0Du || wparam == 0x20u) {
            window_t *focused = find_window(focus_window);
            if (focused && focused->parent == dialog->hwnd) target = focused;
            (void)send_message(target->hwnd, msg, wparam, lparam);
            return 1;
        }
    }
    if (msg >= 0x0200u && msg <= 0x020Eu) activate(target);
    if (msg >= 0x0200u && msg <= 0x020Eu || msg == WM_KEYDOWN || msg == WM_CHAR || msg == WM_COMMAND) {
        if (msg >= 0x0200u && msg <= 0x020Eu) VLOG("[dialog] dispatch %08X msg %04X", target->hwnd, msg);
        (void)send_message(target->hwnd, msg, wparam, lparam);
        return 1;
    }
    return 0;
}

WINAPI_EXPORT(U32, DestroyWindow, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    send_message(w->hwnd, WM_DESTROY, 0, 0);
    send_message(w->hwnd, WM_NCDESTROY, 0, 0);
    properties_remove_window(w->hwnd);
    w->alive = 0;
    if (capture_window == w->hwnd) capture_window = 0;
    queue_t *q = queue_for(w->thread);
    if (q && q->active == w->hwnd) q->active = 0;
    if (focus_window == w->hwnd) focus_window = 0;
    if (main_window == w->hwnd) main_window = 0;
    return 1;
}

WINAPI_EXPORT(U32, ShowWindow, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    return show_window(w, ARG(1));
}

static uint32_t flash_window, flash_count;
static uint64_t flash_deadline;
WINAPI_EXPORT(U32, FlashWindowEx, 1)
{
    uint32_t info = ARG(0);
    if (!info || !void_vm_readable(info, 20) || MEM32(info) != 20) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    window_t *w = find_window(MEM32(info + 4));
    uint32_t flags = MEM32(info + 8);
    if (!w || (flags & ~15u)) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    int active = focus_window == w->hwnd;
    if (!flags) {
        flash_window = flash_count = 0;
        flash_deadline = 0;
        return (uint32_t)active;
    }
    if ((flags & 0x0Cu) == 0x0Cu && active) return 1;
    flash_window = w->hwnd;
    flash_count = MEM32(info + 12);
    uint32_t timeout = MEM32(info + 16) ? MEM32(info + 16) : 500;
    flash_deadline = flash_count ? void_monotonic_ns() + (uint64_t)flash_count * timeout * 1000000u : 0;
    return (uint32_t)active;
}

WINAPI_EXPORT(U32, UpdateWindow, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    send_message(w->hwnd, WM_PAINT, 0, 0);
    return 1;
}

WINAPI_EXPORT(U32, SetWindowPos, 7)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    uint32_t flags = ARG(6);
    if (!(flags & 0x0002u)) { w->x = (int)ARG(2); w->y = (int)ARG(3); }   /* SWP_NOMOVE */
    if (!(flags & 0x0001u)) { w->w = (int)ARG(4); w->h = (int)ARG(5); }   /* SWP_NOSIZE */
    pk_apply_render_size(w);
    if (flags & 0x0040u) w->visible = 1;                                  /* SWP_SHOWWINDOW */
    if (flags & 0x0080u) w->visible = 0;                                  /* SWP_HIDEWINDOW */
    save_normal_position(w);
    VLOG("[void] SetWindowPos(%08X) -> %dx%d at %d,%d flags %X", w->hwnd, w->w, w->h, w->x, w->y, flags);
    notify_geometry(w);
    return 1;
}

WINAPI_EXPORT(U32, MoveWindow, 6)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    w->x = (int)ARG(1); w->y = (int)ARG(2); w->w = (int)ARG(3); w->h = (int)ARG(4);
    pk_apply_render_size(w);
    save_normal_position(w);
    notify_geometry(w);
    return 1;
}

WINAPI_EXPORT(U32, AdjustWindowRectEx, 4)
{
    /* Windows here are borderless: the client rectangle is the window. */
    return 1;
}
WINAPI_EXPORT(U32, AdjustWindowRect, 3) { return 1; }

static uint32_t store_rect(uint32_t out, int l, int t, int r, int b)
{
    MEM32(out) = (uint32_t)l; MEM32(out + 4) = (uint32_t)t; MEM32(out + 8) = (uint32_t)r; MEM32(out + 12) = (uint32_t)b;
    return 1;
}

WINAPI_EXPORT(U32, GetClientRect, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    if (w->show_state != 2) pk_apply_render_size(w);
    return store_rect(ARG(1), 0, 0, w->show_state == 2 ? 0 : w->w, w->show_state == 2 ? 0 : w->h);
}

WINAPI_EXPORT(U32, GetWindowRect, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    return store_rect(ARG(1), w->x, w->y, w->x + w->w, w->y + w->h);
}

WINAPI_EXPORT(U32, GetWindowPlacement, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400); return 0; }
    uint32_t out = ARG(1);
    if (!out || !void_vm_writable(out, 44)) { void_set_last_error(998); return 0; }
    /* Native Windows accepts legacy callers with any incoming length, then
     * writes exactly the Win32 44-byte layout and its canonical length. */
    MEM32(out) = 44;
    MEM32(out + 4) = w->show_state == 3 || (w->show_state == 2 && w->restore_maximized) ? 2 : 0;
    MEM32(out + 8) = w->show_state;
    MEM32(out + 12) = w->min_x; MEM32(out + 16) = w->min_y;
    MEM32(out + 20) = w->max_x; MEM32(out + 24) = w->max_y;
    MEM32(out + 28) = w->normal_x; MEM32(out + 32) = w->normal_y;
    MEM32(out + 36) = (uint32_t)w->normal_x + (uint32_t)w->normal_w;
    MEM32(out + 40) = (uint32_t)w->normal_y + (uint32_t)w->normal_h;
    return 1;
}

WINAPI_EXPORT(U32, SetWindowPlacement, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400); return 0; }
    uint32_t input = ARG(1), placement[11];
    if (!input || !void_vm_readable(input, 44)) { void_set_last_error(998); return 0; }
    memcpy(placement, GPTR(input), sizeof placement);
    if (placement[0] != 44 || placement[2] > 11) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    int64_t width = (int64_t)(int32_t)placement[9] - (int32_t)placement[7];
    int64_t height = (int64_t)(int32_t)placement[10] - (int32_t)placement[8];
    if (width < 0 || width > INT32_MAX || height < 0 || height > INT32_MAX) {
        void_set_last_error(ERROR_INVALID_PARAMETER_); return 0;
    }
    int x = (int32_t)placement[7], y = (int32_t)placement[8], sw, sh;
    void_input_screen_size(&sw, &sh);
    /* Keep a completely off-screen restored window visible, as documented. */
    if ((int64_t)x + width <= 0) x = 0;
    else if (x >= sw) x = width < sw ? sw - (int)width : 0;
    if ((int64_t)y + height <= 0) y = 0;
    else if (y >= sh) y = height < sh ? sh - (int)height : 0;
    if (w->show_state != 2 || (placement[1] & 1u)) {
        w->min_x = (int32_t)placement[3]; w->min_y = (int32_t)placement[4];
    }
    if (w->show_state == 2) w->restore_maximized = (placement[1] & 2u) != 0;
    w->normal_x = x; w->normal_y = y; w->normal_w = (int)width; w->normal_h = (int)height;
    if (w->show_state == 1) { w->x = x; w->y = y; w->w = width; w->h = height; }
    uint32_t old_state = w->show_state;
    int old_visible = w->visible;
    show_window(w, placement[2]);
    if (w->show_state == 2) w->restore_maximized = (placement[1] & 2u) != 0;
    if (w->show_state == 1 && old_state == 1 && (old_visible || !w->visible)) notify_geometry(w);
    return 1;
}

WINAPI_EXPORT(U32, ClientToScreen, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    MEM32(ARG(1)) += (uint32_t)w->x;
    MEM32(ARG(1) + 4) += (uint32_t)w->y;
    return 1;
}

WINAPI_EXPORT(U32, ScreenToClient, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    MEM32(ARG(1)) -= (uint32_t)w->x;
    MEM32(ARG(1) + 4) -= (uint32_t)w->y;
    VLOG("[input] ScreenToClient hwnd=%08X origin=%d,%d -> %d,%d", w->hwnd, w->x, w->y,
        (int)MEM32(ARG(1)), (int)MEM32(ARG(1) + 4));
    return 1;
}

WINAPI_EXPORT(U32, MapWindowPoints, 4)
{
    uint32_t from = ARG(0), to = ARG(1), points = ARG(2), count = ARG(3);
    window_t *source = from && from != 0x00010000u ? find_window(from) : NULL;
    window_t *target = to && to != 0x00010000u ? find_window(to) : NULL;
    if ((from && from != 0x00010000u && !source) || (to && to != 0x00010000u && !target)) {
        void_set_last_error(1400); return 0;
    }
    if ((source && (source->exstyle & 0x00400000u)) || (target && (target->exstyle & 0x00400000u))) {
        void_set_last_error(ERROR_NOT_SUPPORTED_); return 0; /* Mirrored RTL desktop is not implemented. */
    }
    uint64_t bytes = (uint64_t)count * 8;
    if (bytes > UINT32_MAX) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    if (count && (!points || !void_vm_readable(points, (uint32_t)bytes) || !void_vm_writable(points, (uint32_t)bytes))) {
        void_set_last_error(998); return 0;
    }
    uint32_t dx = (uint32_t)(source ? source->x : 0) - (uint32_t)(target ? target->x : 0);
    uint32_t dy = (uint32_t)(source ? source->y : 0) - (uint32_t)(target ? target->y : 0);
    for (uint32_t i = 0; i < count; ++i) { MEM32(points + i*8) += dx; MEM32(points + i*8 + 4) += dy; }
    return (dx & 0xFFFF) | ((dy & 0xFFFF) << 16);
}

WINAPI_EXPORT(U32, GetCapture, 0)
{
    window_t *w = find_window(capture_window);
    return w && w->thread == void_thread_id() ? w->hwnd : 0;
}
WINAPI_EXPORT(U32, SetCapture, 1)
{
    uint32_t hwnd = ARG(0);
    window_t *w = find_window(hwnd), *previous = find_window(capture_window);
    if (hwnd && (!w || w->thread != void_thread_id())) { void_set_last_error(1400); return 0; }
    uint32_t old = previous && previous->thread == void_thread_id() ? previous->hwnd : 0;
    if (hwnd || old) capture_window = hwnd;
    if (old && old != hwnd) send_message(old, 0x0215, 0, hwnd); /* WM_CAPTURECHANGED */
    return old;
}
WINAPI_EXPORT(U32, ReleaseCapture, 0)
{
    window_t *w = find_window(capture_window);
    if (w && w->thread == void_thread_id()) {
        uint32_t old = capture_window; capture_window = 0;
        send_message(old, 0x0215, 0, 0);
    }
    return 1;
}

static uint32_t get_window_long(void)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    int32_t index = (int32_t)ARG(1);
    switch (index) {
    case -4: return w->wndproc;
    case -6: return w->instance;
    case -8: return w->parent;
    case -12: return w->id;
    case -16: return (w->style & ~0x10000000u) | (w->visible ? 0x10000000u : 0);
    case -20: return w->exstyle;
    case -21: return w->userdata;
    default:
        if (index >= 0 && index + 4 <= 64) { uint32_t v; memcpy(&v, w->extra + index, 4); return v; }
        return 0;
    }
}
WINAPI_EXPORT(U32, GetWindowLongA, 2) { return get_window_long(); }
WINAPI_EXPORT(U32, GetWindowLongW, 2) { return get_window_long(); }

static uint32_t set_window_long(void)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    int32_t index = (int32_t)ARG(1);
    uint32_t value = ARG(2), old = 0;
    switch (index) {
    case -4: old = w->wndproc; w->wndproc = value; break;
    case -16: old = w->style; w->style = value; break;
    case -20: old = w->exstyle; w->exstyle = value; break;
    case -21: old = w->userdata; w->userdata = value; break;
    case -12: old = w->id; w->id = value; break;
    default:
        if (index >= 0 && index + 4 <= 64) { memcpy(&old, w->extra + index, 4); memcpy(w->extra + index, &value, 4); }
        break;
    }
    return old;
}

WINAPI_EXPORT(U32, SetWindowLongA, 3) { return set_window_long(); }
WINAPI_EXPORT(U32, SetWindowLongW, 3) { return set_window_long(); }

WINAPI_EXPORT(U32, SetWindowTextW, 2)
{
    char *t = void_wstr_utf8(ARG(1));
    pthread_mutex_lock(&user_lock);
    window_t *w = find_window(ARG(0));
    if (w && t) snprintf(w->title, sizeof w->title, "%s", t);
    pthread_mutex_unlock(&user_lock);
    VLOG("[void] SetWindowTextW: %s", t ? t : "");
    free(t);
    return w != NULL;
}

WINAPI_EXPORT(U32, SetWindowTextA, 2)
{
    char *t = void_astr_utf8(ARG(1));
    pthread_mutex_lock(&user_lock);
    window_t *w = find_window(ARG(0));
    if (w && t) snprintf(w->title, sizeof w->title, "%s", t);
    pthread_mutex_unlock(&user_lock);
    free(t);
    return w != NULL;
}

static uint32_t get_window_text(int wide)
{
    int32_t capacity = (int32_t)ARG(2);
    if (capacity <= 0) {
        if (capacity < 0) void_set_last_error(ERROR_INVALID_PARAMETER_);
        return 0;
    }
    char title[sizeof windows[0].title];
    pthread_mutex_lock(&user_lock);
    window_t *w = find_window(ARG(0));
    if (w) memcpy(title, w->title, sizeof title);
    else title[0] = 0;
    pthread_mutex_unlock(&user_lock);
    title[sizeof title - 1] = 0;
    if (!w) void_set_last_error(1400u);
    unsigned char *end = (unsigned char *)title;
    uint32_t units = 0, limit = (uint32_t)capacity - 1;
    uint16_t high = 0;
    while (*end && units < limit) {
        unsigned char *next = end + 1;
        while ((*next & 0xC0u) == 0x80u) ++next;
        uint32_t width = wide && *end >= 0xF0u && next - end == 4 ? 2u : 1u;
        if (width > limit - units) {
            /* Win32 truncates UTF-16 by code units, including a lone high surrogate. */
            uint32_t cp = ((uint32_t)(end[0] & 7u) << 18) | ((uint32_t)(end[1] & 63u) << 12) |
                          ((uint32_t)(end[2] & 63u) << 6) | (end[3] & 63u);
            high = (uint16_t)(0xD800u + ((cp - 0x10000u) >> 10));
            break;
        }
        units += width;
        end = next;
    }
    *end = 0;
    uint32_t out = ARG(1), bytes = (units + (high != 0) + 1u) * (wide ? 2u : 1u);
    if (!out || !void_vm_writable(out, bytes)) {
        void_set_last_error(ERROR_INVALID_ADDRESS_);
        return 0;
    }
    uint32_t written = wide ? void_utf8_to_gw(title, out, units + 1) : void_utf8_to_ga(title, out, units + 1);
    if (high) { MEM16(out + 2 * written++) = high; MEM16(out + 2 * written) = 0; }
    return written;
}

WINAPI_EXPORT(U32, GetWindowTextA, 3) { return get_window_text(0); }
WINAPI_EXPORT(U32, GetWindowTextW, 3) { return get_window_text(1); }
WINAPI_EXPORT(U32, GetWindowTextLengthA, 1)
{
    window_t *w = find_window(ARG(0));
    return w ? (uint32_t)strlen(w->title) : 0;
}
WINAPI_EXPORT(U32, GetWindowTextLengthW, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    uint32_t units = void_utf8_to_gw(w->title, 0, 0);
    return units ? units - 1 : 0;
}

/* MFC treats a click as "activate the main frame" when GetForegroundWindow
 * is the device popup, and that eats the menu button. Those callers must
 * still see the focused frame after it has been hidden. IsTopParentActive
 * (sub_00437F50) is the same check: a popup result posts WM_MOUSELEAVE and
 * drops the button. Thin LTO may inline that call into sub_00426D90 and
 * sub_00438250, which have no other GetForegroundWindow site. TickEngine
 * and the engine input path compare against the popup, so every other
 * caller keeps the on-screen window. Each pair is the function and the next
 * symbol in its translation unit; an inverted range is ignored if the link
 * order changes. */
extern char sub_00457794[], sub_004577C0[], sub_004577FD[];
extern char sub_00457ADB[], sub_00457B51[];
extern char sub_0041D970[], sub_0041DA10[];
extern char sub_00465603[], sub_00465690[];
extern char sub_00437F50[], sub_00437F90[];
extern char sub_00426D90[], sub_00426F60[];
extern char sub_00438250[], sub_00438320[];

static int caller_in(uintptr_t caller, const char *lo, const char *hi)
{
    uintptr_t start = (uintptr_t)lo, end = (uintptr_t)hi;
    return end > start && caller >= start && caller < end;
}

static uint32_t focused_top(void)
{
    return focus_window ? top_level_window(focus_window) : main_window;
}

static uint32_t GetForegroundWindow_from(uintptr_t caller)
{
    if (caller_in(caller, sub_00457794, sub_004577C0) ||
        caller_in(caller, sub_004577C0, sub_004577FD) ||
        caller_in(caller, sub_00457ADB, sub_00457B51) ||
        caller_in(caller, sub_0041D970, sub_0041DA10) ||
        caller_in(caller, sub_00465603, sub_00465690) ||
        caller_in(caller, sub_00437F50, sub_00437F90) ||
        caller_in(caller, sub_00426D90, sub_00426F60) ||
        caller_in(caller, sub_00438250, sub_00438320))
        return focused_top();
    uint32_t fg = focused_top();
    if (window_on_screen(find_window(fg))) return fg;
    uint32_t alt = shown_top_level();
    return alt ? alt : fg;
}

static void GetForegroundWindow_entry(void)
{
    uint32_t result = GetForegroundWindow_from((uintptr_t)__builtin_return_address(0));
    g_eax = result;
    g_esp += 4u;
}
static const void_shim GetForegroundWindow_shim VOID_SHIM_SECTION =
    { "user32.dll", "GetForegroundWindow", 0, GetForegroundWindow_entry };
WINAPI_EXPORT(U32, GetActiveWindow, 0) { queue_t *q = queue_for(void_thread_id()); return q && q->active ? top_level_window(q->active) : 0; }
WINAPI_EXPORT(U32, SetActiveWindow, 1)
{
    window_t *w = ARG(0) ? find_window(ARG(0)) : NULL;
    if (ARG(0) && !w) { void_set_last_error(1400u); return 0; }
    queue_t *q = queue_for(void_thread_id());
    uint32_t old = q ? q->active : 0;
    if (w && w->thread == void_thread_id()) {
        if (w->style & 0x40000000u) return 0;   /* WS_CHILD cannot be active. */
        activate(w);
        return old;
    }
    if (q) q->active = 0;
    if (old && focus_window == old) {
        focus_window = 0;
        send_message(old, WM_NCACTIVATE, 0, 0);
        send_message(old, WM_ACTIVATE, 0, 0);
        send_message(old, WM_KILLFOCUS, 0, 0);
    }
    return w ? 0 : old;   /* A foreign thread's window cannot become this queue's active window. */
}
WINAPI_EXPORT(U32, GetFocus, 0) { return focus_window; }
WINAPI_EXPORT(U32, SetForegroundWindow, 1)
{
    window_t *w = find_window(top_level_window(ARG(0)));
    if (!w || w->thread != void_thread_id()) { void_set_last_error(1400u); return 0; }
    activate(w);
    return 1;
}
WINAPI_EXPORT(U32, SetFocus, 1)
{
    uint32_t old = focus_window;
    if (old == ARG(0)) return old;
    window_t *next = ARG(0) ? find_window(ARG(0)) : NULL;
    if ((ARG(0) && !next) || (next && next->thread != void_thread_id())) { void_set_last_error(1400u); return 0; }
    focus_window = ARG(0);
    if (old) send_message(old, WM_KILLFOCUS, ARG(0), 0);
    if (next) send_message(next->hwnd, WM_SETFOCUS, old, 0);
    return old;
}
/* RT_MENU templates stay at their resource address. A popup inside one is a
 * separate handle, because its items have no MENUITEMTEMPLATEHEADER. */
#define MF_POPUP_ 0x0010u
#define MF_END_ 0x0080u
#define MENU_TEMPLATES 32
#define MENU_POPUPS 48
typedef struct { uint32_t base, size; } menu_template;
typedef struct { int live; uint32_t items, end; } menu_popup;
static menu_template menu_templates[MENU_TEMPLATES];
static int menu_template_count;
static menu_popup menu_popups[MENU_POPUPS];

static void remember_menu(uint32_t base, uint32_t size)
{
    if (!base || size < 4) return;
    for (int i = 0; i < menu_template_count; ++i) if (menu_templates[i].base == base) return;
    if (menu_template_count >= MENU_TEMPLATES) return;
    menu_templates[menu_template_count].base = base;
    menu_templates[menu_template_count].size = size;
    menu_template_count++;
}

static int menu_span(uint32_t handle, uint32_t *start, uint32_t *end)
{
    for (int i = 0; i < menu_template_count; ++i) {
        if (menu_templates[i].base != handle) continue;
        uint32_t off = MEM16(handle + 2);
        *start = handle + 4u + off;
        *end = handle + menu_templates[i].size;
        return *start < *end && void_vm_readable(*start, 2);
    }
    if ((handle & 0xFFFF0000u) == 0x00070000u) {
        uint32_t index = (handle & 0xFFFFu) - 1u;
        if (index < MENU_POPUPS && menu_popups[index].live) {
            *start = menu_popups[index].items;
            *end = menu_popups[index].end;
            return *start < *end && void_vm_readable(*start, 2);
        }
    }
    return 0;
}

static int menu_read16(uint32_t p, uint32_t end, uint16_t *out)
{
    if (p < end && end - p >= 2 && void_vm_readable(p, 2)) { *out = MEM16(p); return 1; }
    return 0;
}

/* One MENUITEMTEMPLATE, including the items of a popup. *child is the first
 * nested item when the item is a popup. */
static int menu_skip(uint32_t p, uint32_t end, uint32_t *next, uint16_t *opt, uint16_t *id, uint32_t *child)
{
    uint16_t flags, item_id = 0xFFFF;
    if (!menu_read16(p, end, &flags)) return 0;
    uint32_t q = p + 2;
    if (!(flags & MF_POPUP_)) {
        if (!menu_read16(q, end, &item_id)) return 0;
        q += 2;
    }
    for (;;) {
        uint16_t ch;
        if (!menu_read16(q, end, &ch)) return 0;
        q += 2;
        if (!ch) break;
    }
    uint32_t kids = 0;
    if (flags & MF_POPUP_) {
        kids = q;
        for (;;) {
            uint16_t nested;
            uint32_t after;
            if (!menu_skip(q, end, &after, &nested, NULL, NULL)) return 0;
            q = after;
            if (nested & MF_END_) break;
        }
    }
    if (opt) *opt = flags;
    if (id) *id = item_id;
    if (child) *child = kids;
    *next = q;
    return 1;
}

static int menu_nth(uint32_t handle, uint32_t index, uint16_t *opt, uint16_t *id, uint32_t *child, uint32_t *end_out)
{
    uint32_t start, end, p;
    if (!menu_span(handle, &start, &end)) return 0;
    p = start;
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t next, kids;
        uint16_t flags, item_id;
        if (!menu_skip(p, end, &next, &flags, &item_id, &kids)) return 0;
        if (i == index) {
            if (opt) *opt = flags;
            if (id) *id = item_id;
            if (child) *child = kids;
            if (end_out) *end_out = end;
            return 1;
        }
        if (flags & MF_END_) return 0;
        p = next;
    }
    return 0;
}

static int menu_count(uint32_t handle)
{
    uint32_t start, end, p;
    if (!menu_span(handle, &start, &end)) return -1;
    p = start;
    for (int n = 1; n <= 256; ++n) {
        uint32_t next;
        uint16_t flags;
        if (!menu_skip(p, end, &next, &flags, NULL, NULL)) return -1;
        if (flags & MF_END_) return n;
        p = next;
    }
    return -1;
}

static uint32_t menu_popup_handle(uint32_t items, uint32_t end)
{
    int free_slot = -1;
    for (int i = 0; i < MENU_POPUPS; ++i) {
        if (menu_popups[i].live && menu_popups[i].items == items) return 0x00070001u + (uint32_t)i;
        if (!menu_popups[i].live && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return 0;
    menu_popups[free_slot].live = 1;
    menu_popups[free_slot].items = items;
    menu_popups[free_slot].end = end;
    return 0x00070001u + (uint32_t)free_slot;
}

/* RT_MENU is 4. The returned handle is the loaded template; DestroyMenu does not free it. */
WINAPI_EXPORT(U32, LoadMenuA, 2)
{
    uint32_t size = 0, menu = void_resource_find_a(ARG(0), 4, ARG(1), &size);
    if (!menu || size < 4) return 0;
    remember_menu(menu, size);
    return menu;
}
WINAPI_EXPORT(U32, LoadMenuW, 2)
{
    uint32_t size = 0, menu = void_resource_find(ARG(0), 4, ARG(1), &size);
    if (!menu || size < 4) return 0;
    remember_menu(menu, size);
    VLOG("[user32] LoadMenuW(%08X) -> %08X", ARG(1), menu);
    return menu;
}
/* RT_ACCELERATOR is 9. Each resource entry is 8 bytes; the last flags word has 0x80 set. */
WINAPI_EXPORT(U32, LoadAcceleratorsA, 2)
{
    uint32_t size = 0, table = void_resource_find_a(ARG(0), 9, ARG(1), &size);
    if (!table || size < 8 || (size & 7u)) return 0;
    return table;
}
WINAPI_EXPORT(U32, LoadAcceleratorsW, 2)
{
    uint32_t size = 0, table = void_resource_find(ARG(0), 9, ARG(1), &size);
    if (!table || size < 8 || (size & 7u)) return 0;
    return table;
}
WINAPI_EXPORT(U32, GetMenuItemCount, 1)
{
    return (uint32_t)menu_count(ARG(0));
}
WINAPI_EXPORT(U32, GetSubMenu, 2)
{
    uint16_t opt;
    uint32_t child = 0, end = 0;
    if (!menu_nth(ARG(0), ARG(1), &opt, NULL, &child, &end) || !(opt & MF_POPUP_) || !child) return 0;
    return menu_popup_handle(child, end);
}
WINAPI_EXPORT(U32, GetMenuItemID, 2)
{
    uint16_t opt, id;
    if (!menu_nth(ARG(0), ARG(1), &opt, &id, NULL, NULL) || (opt & MF_POPUP_)) return 0xFFFFFFFFu;
    return id;
}

int void_menu_selftest(void)
{
    const void_shim *load_shim = void_shim_find("user32.dll", "LoadMenuA", 0);
    const void_shim *count_shim = void_shim_find("user32.dll", "GetMenuItemCount", 0);
    const void_shim *sub_shim = void_shim_find("user32.dll", "GetSubMenu", 0);
    const void_shim *id_shim = void_shim_find("user32.dll", "GetMenuItemID", 0);
    uint32_t exe = void_module_exe_base();
    if (!load_shim || !count_shim || !sub_shim || !id_shim || !exe) return 1;
    uint32_t load_va = void_thunk(load_shim->fn, load_shim->name);
    uint32_t count_va = void_thunk(count_shim->fn, count_shim->name);
    uint32_t sub_va = void_thunk(sub_shim->fn, sub_shim->name);
    uint32_t id_va = void_thunk(id_shim->fn, id_shim->name);
    uint32_t load_args[2] = { exe, 128 };
    uint32_t menu = void_call_guest(load_va, 2, load_args, 1);
    uint32_t count = menu ? void_call_guest(count_va, 1, &menu, 1) : 0;
    uint32_t sub_args[2] = { menu, 5 };
    uint32_t window_menu = count == 7 ? void_call_guest(sub_va, 2, sub_args, 1) : 0;
    uint32_t window_count = window_menu ? void_call_guest(count_va, 1, &window_menu, 1) : 0;
    uint32_t id_args[2] = { window_menu, 0 };
    uint32_t cascade = window_count == 3 ? void_call_guest(id_va, 2, id_args, 1) : 0;
    id_args[1] = 1;
    uint32_t tile = cascade == 57650u ? void_call_guest(id_va, 2, id_args, 1) : 0;
    id_args[1] = 2;
    uint32_t arrange = tile == 57651u ? void_call_guest(id_va, 2, id_args, 1) : 0;
    id_args[0] = menu;
    id_args[1] = 0;
    uint32_t file_id = arrange == 57649u ? void_call_guest(id_va, 2, id_args, 1) : 0;
    uint32_t bad = 0;
    int missing = void_call_guest(count_va, 1, &bad, 1) != 0xFFFFFFFFu;
    sub_args[1] = 99;
    int past = window_menu && void_call_guest(sub_va, 2, sub_args, 1) != 0;
    if (!menu || count != 7 || !window_menu || window_count != 3 || cascade != 57650u ||
        tile != 57651u || arrange != 57649u || file_id != 0xFFFFFFFFu || missing || past) {
        void_log("[selftest] menu count=%u window=%08X n=%u ids=%u,%u,%u file=%08X",
            count, window_menu, window_count, cascade, tile, arrange, file_id);
        return 2;
    }
    void_log("[selftest] menu 128 count 7, Window submenu Cascade/Tile/Arrange PASS");
    return 0;
}

int void_mdiclient_selftest(void)
{
    const void_shim *create_shim = void_shim_find("user32.dll", "CreateWindowExA", 0);
    const void_shim *destroy_shim = void_shim_find("user32.dll", "DestroyWindow", 0);
    if (!create_shim || !destroy_shim) return 1;
    uint32_t name = void_galloc(16);
    if (!name) return 2;
    memcpy(GPTR(name), "mdiclient", 10);
    uint32_t create_va = void_thunk(create_shim->fn, create_shim->name);
    uint32_t destroy_va = void_thunk(destroy_shim->fn, destroy_shim->name);
    uint32_t args[12] = { 0, name, 0, 0, 0, 0, 10, 10, 0, 0, 0, 0 };
    uint32_t hwnd = void_call_guest(create_va, 12, args, 1);
    uint32_t destroyed = hwnd ? void_call_guest(destroy_va, 1, &hwnd, 1) : 0;
    void_gfree(name);
    if (!hwnd || destroyed != 1 || find_window(hwnd)) {
        void_log("[selftest] MDICLIENT hwnd=%08X destroy=%u", hwnd, destroyed);
        return 3;
    }
    void_log("[selftest] MDICLIENT CreateWindowExA and DestroyWindow PASS");
    return 0;
}

int void_foreground_selftest(void)
{
    const void_shim *create_shim = void_shim_find("user32.dll", "CreateWindowExA", 0);
    const void_shim *show_shim = void_shim_find("user32.dll", "ShowWindow", 0);
    const void_shim *fg_shim = void_shim_find("user32.dll", "GetForegroundWindow", 0);
    const void_shim *destroy_shim = void_shim_find("user32.dll", "DestroyWindow", 0);
    if (!create_shim || !show_shim || !fg_shim || !destroy_shim) return 1;
    uint32_t name = void_galloc(16);
    if (!name) return 2;
    memcpy(GPTR(name), "mdiclient", 10);
    uint32_t create_va = void_thunk(create_shim->fn, create_shim->name);
    uint32_t show_va = void_thunk(show_shim->fn, show_shim->name);
    uint32_t fg_va = void_thunk(fg_shim->fn, fg_shim->name);
    uint32_t destroy_va = void_thunk(destroy_shim->fn, destroy_shim->name);
    uint32_t frame_args[12] = { 0, name, 0, 0x00CF0000u, 0, 0, 100, 100, 0, 0, 0, 0 };
    uint32_t popup_args[12] = { 0x00040008u, name, 0, 0x80000000u, 0, 0, 100, 100, 0, 0, 0, 0 };
    uint32_t frame = void_call_guest(create_va, 12, frame_args, 1);
    uint32_t popup = void_call_guest(create_va, 12, popup_args, 1);
    uint32_t show_frame[2] = { frame, 5 };
    uint32_t show_popup[2] = { popup, 5 };
    uint32_t hide_frame[2] = { frame, 0 };
    if (frame) void_call_guest(show_va, 2, show_frame, 1);
    if (popup) void_call_guest(show_va, 2, show_popup, 1);
    uint32_t fg_popup = void_call_guest(fg_va, 0, NULL, 1);
    if (frame) void_call_guest(show_va, 2, show_frame, 1);
    uint32_t fg_frame = void_call_guest(fg_va, 0, NULL, 1);
    if (frame) void_call_guest(show_va, 2, hide_frame, 1);
    uint32_t fg_hidden = void_call_guest(fg_va, 0, NULL, 1);
    if (frame) void_call_guest(destroy_va, 1, &frame, 1);
    if (popup) void_call_guest(destroy_va, 1, &popup, 1);
    void_gfree(name);
    if (!frame || !popup || fg_popup != popup || fg_frame != frame || fg_hidden != popup) {
        void_log("[selftest] foreground frame=%08X popup=%08X shown=%08X focused=%08X hidden=%08X",
            frame, popup, fg_popup, fg_frame, fg_hidden);
        return 3;
    }
    void_log("[selftest] hidden frame yields visible popup foreground PASS");
    return 0;
}

int void_accel_selftest(void)
{
    const void_shim *shim = void_shim_find("user32.dll", "LoadAcceleratorsA", 0);
    uint32_t exe = void_module_exe_base();
    if (!shim || !exe) return 1;
    uint32_t va = void_thunk(shim->fn, shim->name);
    uint32_t args[2] = { exe, 128 };
    uint32_t table = void_call_guest(va, 2, args, 1);
    args[1] = 99999;
    uint32_t missing = void_call_guest(va, 2, args, 1);
    int ok = table && !missing && void_vm_readable(table, 72) &&
        MEM16(table) == 0x000Bu && MEM16(table + 2) == 0x004Cu && MEM16(table + 4) == 185 &&
        (MEM16(table + 64) & 0x0080u) != 0;
    if (!ok) {
        void_log("[selftest] LoadAcceleratorsA table=%08X missing=%08X", table, missing);
        return 2;
    }
    void_log("[selftest] LoadAcceleratorsA table 128 Ctrl+L id 185 PASS");
    return 0;
}
WINAPI_EXPORT(U32, GetMenu, 1) { window_t *w = find_window(ARG(0)); return w ? w->menu : 0; }
WINAPI_EXPORT(U32, SetMenu, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    w->menu = ARG(1);
    return 1;
}
WINAPI_EXPORT(U32, DestroyMenu, 1) { return ARG(0) != 0; }
WINAPI_EXPORT(U32, DrawMenuBar, 1) { return find_window(ARG(0)) != NULL; }
WINAPI_EXPORT(U32, SetRect, 5)
{
    uint32_t rect = ARG(0);
    if (!rect || !void_vm_writable(rect, 16)) { void_set_last_error(998); return 0; }
    MEM32(rect) = ARG(1); MEM32(rect + 4) = ARG(2); MEM32(rect + 8) = ARG(3); MEM32(rect + 12) = ARG(4);
    return 1;
}
WINAPI_EXPORT(U32, IsRectEmpty, 1)
{
    uint32_t rect = ARG(0);
    if (!rect || !void_vm_readable(rect, 16)) return 1;
    return (int32_t)MEM32(rect + 8) <= (int32_t)MEM32(rect) ||
           (int32_t)MEM32(rect + 12) <= (int32_t)MEM32(rect + 4);
}
WINAPI_EXPORT(U32, IsWindow, 1) { return find_window(ARG(0)) != NULL; }

static int window_parent_is(const window_t *w, uint32_t parent)
{
    if (parent == 0 || parent == 0x00010000u) return w->parent == 0 || w->parent == 0x00010000u;
    return w->parent == parent;
}

static window_t *window_child(uint32_t parent, int last)
{
    window_t *found = NULL;
    for (int i = 0; i < window_count; ++i) {
        window_t *w = &windows[i];
        if (!w->alive || !window_parent_is(w, parent)) continue;
        if (!last) return w;
        found = w;
    }
    return found;
}

static window_t *window_sibling(window_t *self, int delta)
{
    window_t *prev = NULL, *next = NULL;
    int seen = 0;
    for (int i = 0; i < window_count; ++i) {
        window_t *w = &windows[i];
        if (!w->alive || !window_parent_is(w, self->parent)) continue;
        if (w == self) { seen = 1; continue; }
        if (!seen) prev = w;
        else if (!next) next = w;
    }
    return delta > 0 ? next : prev;
}

static int rect_ok(uint32_t rect, int write)
{
    return rect && (write ? void_vm_writable(rect, 16) : void_vm_readable(rect, 16));
}

WINAPI_EXPORT(U32, GetParent, 1)
{
    if (ARG(0) == 0x00010000u) return 0;
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    return w->parent;
}

WINAPI_EXPORT(U32, SetParent, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    uint32_t old = w->parent ? w->parent : 0x00010000u;
    w->parent = ARG(1) == 0x00010000u ? 0 : ARG(1);
    return old;
}

WINAPI_EXPORT(U32, GetWindow, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) { void_set_last_error(1400u); return 0; }
    window_t *out = NULL;
    switch (ARG(1)) {
    case 0: out = window_child(w->parent, 0); break;
    case 1: out = window_child(w->parent, 1); break;
    case 2: out = window_sibling(w, 1); break;
    case 3: out = window_sibling(w, -1); break;
    case 4: return (w->style & 0x40000000u) ? 0 : w->parent;
    case 5: out = window_child(w->hwnd, 0); break;
    case 6: return w->hwnd;
    default: void_set_last_error(87u); return 0;
    }
    return out ? out->hwnd : 0;
}

WINAPI_EXPORT(U32, GetTopWindow, 1)
{
    window_t *out = window_child(ARG(0) ? ARG(0) : 0x00010000u, 0);
    return out ? out->hwnd : 0;
}

WINAPI_EXPORT(U32, IsChild, 2)
{
    window_t *child = find_window(ARG(1));
    while (child && (child->style & 0x40000000u)) {
        if (child->parent == ARG(0)) return 1;
        child = find_window(child->parent);
    }
    return 0;
}

WINAPI_EXPORT(U32, GetDlgCtrlID, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w || !(w->style & 0x40000000u)) { void_set_last_error(1400u); return 0; }
    return w->id;
}

WINAPI_EXPORT(U32, IsWindowEnabled, 1)
{
    return find_window(ARG(0)) != NULL;
}

WINAPI_EXPORT(U32, GetClassNameA, 3)
{
    window_t *w = find_window(ARG(0));
    if (!w || !ARG(1) || !ARG(2) || !void_vm_writable(ARG(1), ARG(2))) { void_set_last_error(1400u); return 0; }
    uint32_t n = (uint32_t)strlen(w->cls->name);
    if (n >= ARG(2)) n = ARG(2) - 1;
    memcpy(GPTR(ARG(1)), w->cls->name, n);
    MEM8(ARG(1) + n) = 0;
    return n;
}

WINAPI_EXPORT(U32, GetClassInfoA, 3)
{
    uint32_t atom = 0;
    char *name = class_name(ARG(1), 0, &atom);
    wclass_t *c = find_class(name, atom);
    free(name);
    if (!c || !ARG(2) || !void_vm_writable(ARG(2), 40)) return 0;
    memset(GPTR(ARG(2)), 0, 40);
    MEM32(ARG(2) + 4) = c->wndproc;
    MEM32(ARG(2) + 8) = c->cls_extra;
    MEM32(ARG(2) + 12) = c->extra;
    MEM32(ARG(2) + 16) = c->instance;
    MEM32(ARG(2) + 20) = c->icon;
    MEM32(ARG(2) + 24) = c->cursor;
    MEM32(ARG(2) + 28) = c->background;
    MEM32(ARG(2) + 32) = c->menu;
    MEM32(ARG(2) + 36) = ARG(1);
    return 1;
}

WINAPI_EXPORT(U32, OffsetRect, 3)
{
    if (!rect_ok(ARG(0), 1)) return 0;
    MEM32(ARG(0)) += ARG(1); MEM32(ARG(0) + 8) += ARG(1);
    MEM32(ARG(0) + 4) += ARG(2); MEM32(ARG(0) + 12) += ARG(2);
    return 1;
}

WINAPI_EXPORT(U32, SetRectEmpty, 1)
{
    if (!rect_ok(ARG(0), 1)) return 0;
    memset(GPTR(ARG(0)), 0, 16);
    return 1;
}

WINAPI_EXPORT(U32, CopyRect, 2)
{
    if (!rect_ok(ARG(0), 1) || !rect_ok(ARG(1), 0)) return 0;
    memcpy(GPTR(ARG(0)), GPTR(ARG(1)), 16);
    return 1;
}

WINAPI_EXPORT(U32, EqualRect, 2)
{
    if (!rect_ok(ARG(0), 0) || !rect_ok(ARG(1), 0)) return 0;
    return memcmp(GPTR(ARG(0)), GPTR(ARG(1)), 16) == 0;
}

WINAPI_EXPORT(U32, InflateRect, 3)
{
    if (!rect_ok(ARG(0), 1)) return 0;
    MEM32(ARG(0)) -= ARG(1); MEM32(ARG(0) + 8) += ARG(1);
    MEM32(ARG(0) + 4) -= ARG(2); MEM32(ARG(0) + 12) += ARG(2);
    return 1;
}

WINAPI_EXPORT(U32, IntersectRect, 3)
{
    if (!rect_ok(ARG(0), 1) || !rect_ok(ARG(1), 0) || !rect_ok(ARG(2), 0)) return 0;
    int32_t left = MEM32(ARG(1)) > MEM32(ARG(2)) ? (int32_t)MEM32(ARG(1)) : (int32_t)MEM32(ARG(2));
    int32_t top = MEM32(ARG(1) + 4) > MEM32(ARG(2) + 4) ? (int32_t)MEM32(ARG(1) + 4) : (int32_t)MEM32(ARG(2) + 4);
    int32_t right = (int32_t)MEM32(ARG(1) + 8) < (int32_t)MEM32(ARG(2) + 8) ? (int32_t)MEM32(ARG(1) + 8) : (int32_t)MEM32(ARG(2) + 8);
    int32_t bottom = (int32_t)MEM32(ARG(1) + 12) < (int32_t)MEM32(ARG(2) + 12) ? (int32_t)MEM32(ARG(1) + 12) : (int32_t)MEM32(ARG(2) + 12);
    if (right <= left || bottom <= top) { memset(GPTR(ARG(0)), 0, 16); return 0; }
    MEM32(ARG(0)) = (uint32_t)left; MEM32(ARG(0) + 4) = (uint32_t)top;
    MEM32(ARG(0) + 8) = (uint32_t)right; MEM32(ARG(0) + 12) = (uint32_t)bottom;
    return 1;
}

/* POINT is passed by value, so the stdcall slot count is 3. */
WINAPI_EXPORT(U32, PtInRect, 3)
{
    if (!rect_ok(ARG(0), 0)) return 0;
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2);
    return x >= (int32_t)MEM32(ARG(0)) && x < (int32_t)MEM32(ARG(0) + 8) &&
           y >= (int32_t)MEM32(ARG(0) + 4) && y < (int32_t)MEM32(ARG(0) + 12);
}

WINAPI_EXPORT(U32, BeginPaint, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w || !ARG(1) || !void_vm_writable(ARG(1), 64)) { void_set_last_error(1400u); return 0; }
    memset(GPTR(ARG(1)), 0, 64);
    MEM32(ARG(1)) = 0x00040001u;
    MEM32(ARG(1) + 4) = 1;
    MEM32(ARG(1) + 16) = (uint32_t)w->w;
    MEM32(ARG(1) + 20) = (uint32_t)w->h;
    return 0x00040001u;
}

WINAPI_EXPORT(U32, EndPaint, 2) { return 1; }
WINAPI_EXPORT(U32, GetWindowDC, 1) { return find_window(ARG(0)) || ARG(0) == 0 || ARG(0) == 0x00010000u ? 0x00040001u : 0; }
WINAPI_EXPORT(U32, GetDCEx, 3) { return 0x00040001u; }

WINAPI_EXPORT(U32, GetMessageTime, 0) { return last_message_time ? last_message_time : void_tick_ms(); }
WINAPI_EXPORT(U32, GetMessagePos, 0) { return last_message_pos; }

WINAPI_EXPORT(U32, SetTimer, 4)
{
    uint32_t hwnd = ARG(0), id = ARG(1), elapse = ARG(2) ? ARG(2) : 1u, proc = ARG(3);
    if (hwnd && !find_window(hwnd)) { void_set_last_error(1400u); return 0; }
    guest_timer *slot = NULL;
    for (int i = 0; i < 32; ++i) {
        guest_timer *t = &guest_timers[i];
        if (t->alive && t->hwnd == hwnd && t->id == id && id) { slot = t; break; }
        if (!t->alive && !slot) slot = t;
    }
    if (!slot) return 0;
    if (!id) id = 1;
    slot->hwnd = hwnd; slot->id = id; slot->elapse = elapse; slot->proc = proc;
    slot->thread = void_thread_id();
    slot->next_ms = void_tick_ms() + elapse;
    slot->alive = 1;
    return id;
}

WINAPI_EXPORT(U32, KillTimer, 2)
{
    for (int i = 0; i < 32; ++i) {
        guest_timer *t = &guest_timers[i];
        if (t->alive && t->hwnd == ARG(0) && t->id == ARG(1)) { t->alive = 0; return 1; }
    }
    return 0;
}

WINAPI_EXPORT(U32, ShowWindowAsync, 2)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    return show_window(w, ARG(1));
}

WINAPI_EXPORT(U32, BringWindowToTop, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    activate(w);
    return 1;
}

WINAPI_EXPORT(U32, GetLastActivePopup, 1)
{
    window_t *w = find_window(ARG(0));
    if (!w) return 0;
    uint32_t top = top_level_window(w->hwnd);
    return top ? top : w->hwnd;
}

WINAPI_EXPORT(U32, EnumChildWindows, 3)
{
    uint32_t parent = ARG(0), kids[32], n = 0;
    if (parent == 0x00010000u) parent = 0;
    for (int i = 0; i < window_count && n < 32; ++i)
        if (windows[i].alive && windows[i].parent == parent) kids[n++] = windows[i].hwnd;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t args[2] = { kids[i], ARG(2) };
        if (ARG(1) && !void_call_guest(ARG(1), 2, args, 1)) break;
    }
    return 1;
}

WINAPI_EXPORT(U32, MessageBeep, 1) { return 1; }
WINAPI_EXPORT(U32, RedrawWindow, 4) { return 1; }
WINAPI_EXPORT(U32, LockWindowUpdate, 1) { return 1; }
WINAPI_EXPORT(U32, GetSystemMenu, 2) { return 0; }

WINAPI_EXPORT(U32, BeginDeferWindowPos, 1) { return 0x00060001u; }
WINAPI_EXPORT(U32, DeferWindowPos, 8)
{
    window_t *w = find_window(ARG(1));
    if (!w) return 0;
    uint32_t flags = ARG(7);
    if (!(flags & 0x0002u)) { w->x = (int)ARG(3); w->y = (int)ARG(4); }
    if (!(flags & 0x0001u)) { w->w = (int)ARG(5); w->h = (int)ARG(6); }
    if (flags & 0x0040u) w->visible = 1;
    if (flags & 0x0080u) w->visible = 0;
    save_normal_position(w);
    notify_geometry(w);
    return ARG(0) ? ARG(0) : 0x00060001u;
}
WINAPI_EXPORT(U32, EndDeferWindowPos, 1) { return ARG(0) != 0; }

WINAPI_EXPORT(U32, SetScrollInfo, 4) { return 0; }
WINAPI_EXPORT(U32, GetScrollInfo, 3) { return 0; }
WINAPI_EXPORT(U32, SetScrollPos, 4) { return 0; }
WINAPI_EXPORT(U32, GetScrollPos, 2) { return 0; }
WINAPI_EXPORT(U32, SetScrollRange, 5) { return 1; }
WINAPI_EXPORT(U32, GetScrollRange, 4)
{
    if (ARG(2) && void_vm_writable(ARG(2), 4)) MEM32(ARG(2)) = 0;
    if (ARG(3) && void_vm_writable(ARG(3), 4)) MEM32(ARG(3)) = 0;
    return 1;
}
WINAPI_EXPORT(U32, ShowScrollBar, 3) { return 1; }
WINAPI_EXPORT(U32, EnableScrollBar, 3) { return 0; }
WINAPI_EXPORT(U32, GetWindowThreadProcessId, 2)
{
    window_t *window = find_window(ARG(0));
    if (!window) { void_set_last_error(1400); return 0; }
    uint32_t process = ARG(1);
    if (process && !void_vm_writable(process, 4)) { void_set_last_error(998); return 0; }
    /* Windows in this host belong to its single virtual process, whose
     * Kernel32 GetCurrentProcessId is 0x100; the stored creator TID may differ
     * from the thread making this query. */
    if (process) MEM32(process) = 0x100u;
    return window->thread;
}
WINAPI_EXPORT(U32, IsWindowVisible, 1) { window_t *w = find_window(ARG(0)); return w && w->visible; }
WINAPI_EXPORT(U32, IsIconic, 1) { window_t *w = find_window(ARG(0)); return w && w->show_state == 2; }
WINAPI_EXPORT(U32, IsZoomed, 1) { window_t *w = find_window(ARG(0)); return w && w->show_state == 3; }
WINAPI_EXPORT(U32, GetDesktopWindow, 0) { return 0x00010000u; }

/* ------------------------------------------------------------- monitors */
/* Same stable system handle returned by IDirect3D9::GetAdapterMonitor. */
#define PRIMARY_MONITOR_ 0x00070001u

static uint32_t monitor_for_rect(int64_t left, int64_t top, int64_t right, int64_t bottom, uint32_t flags)
{
    if (flags > 2) { void_set_last_error(1004); return 0; } /* ERROR_INVALID_FLAGS */
    int width, height; void_input_screen_size(&width, &height);
    int hit;
    /* Native MonitorFromRect treats an empty/inverted rectangle as its
     * top-left point. Screen right/bottom edges remain exclusive. */
    if (right <= left || bottom <= top)
        hit = left >= 0 && left < width && top >= 0 && top < height;
    else hit = left < width && top < height && right > 0 && bottom > 0;
    return hit || flags ? PRIMARY_MONITOR_ : 0;
}

WINAPI_EXPORT(U32, MonitorFromWindow, 2)
{
    uint32_t hwnd = ARG(0), flags = ARG(1);
    if (flags > 2) { void_set_last_error(1004); return 0; }
    if (hwnd == 0x00010000u) return PRIMARY_MONITOR_; /* Existing GetDesktopWindow. */
    if (!hwnd) return flags ? PRIMARY_MONITOR_ : 0;
    window_t *window = find_window(hwnd);
    if (!window) { void_set_last_error(1400); return 0; }
    if (window->show_state == 2)
        return monitor_for_rect(window->normal_x, window->normal_y,
            (int64_t)window->normal_x + window->normal_w, (int64_t)window->normal_y + window->normal_h, flags);
    return monitor_for_rect(window->x, window->y, (int64_t)window->x + window->w,
        (int64_t)window->y + window->h, flags);
}

/* POINT is passed by value: two guest DWORDs, followed by dwFlags. */
WINAPI_EXPORT(U32, MonitorFromPoint, 3)
{
    int32_t x = (int32_t)ARG(0), y = (int32_t)ARG(1);
    return monitor_for_rect(x, y, x, y, ARG(2));
}

WINAPI_EXPORT(U32, MonitorFromRect, 2)
{
    if (ARG(1) > 2) { void_set_last_error(1004); return 0; }
    uint32_t rect = ARG(0);
    if (!rect || !void_vm_readable(rect, 16)) { void_set_last_error(998); return 0; }
    return monitor_for_rect((int32_t)MEM32(rect), (int32_t)MEM32(rect + 4),
        (int32_t)MEM32(rect + 8), (int32_t)MEM32(rect + 12), ARG(1));
}

static uint32_t get_monitor_info(uint32_t monitor, uint32_t out, int wide)
{
    if (monitor != PRIMARY_MONITOR_) { void_set_last_error(1461); return 0; } /* ERROR_INVALID_MONITOR_HANDLE */
    if (!out || !void_vm_readable(out, 4)) { void_set_last_error(998); return 0; }
    uint32_t size = MEM32(out), extended_size = wide ? 104 : 72;
    if (size != 40 && size != extended_size) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    if (!void_vm_writable(out, size)) { void_set_last_error(998); return 0; }
    int width, height; void_input_screen_size(&width, &height);
    store_rect(out + 4, 0, 0, width, height);
    /* The single Android guest desktop has no reserved taskbar/work area. */
    store_rect(out + 20, 0, 0, width, height);
    MEM32(out + 36) = 1; /* MONITORINFOF_PRIMARY */
    if (size == extended_size) {
        static const char device[] = "\\\\.\\DISPLAY1";
        if (wide) {
            for (unsigned i = 0; i < sizeof device; ++i) MEM16(out + 40 + 2 * i) = (uint8_t)device[i];
        } else memcpy(GPTR(out + 40), device, sizeof device);
    }
    return 1;
}
WINAPI_EXPORT(U32, GetMonitorInfoA, 2) { return get_monitor_info(ARG(0), ARG(1), 0); }
WINAPI_EXPORT(U32, GetMonitorInfoW, 2) { return get_monitor_info(ARG(0), ARG(1), 1); }

/* ------------------------------------------------------------- metrics */
extern int void_android_touch_only(void) __attribute__((weak));

WINAPI_EXPORT(U32, GetSystemMetrics, 1)
{
    int sw, sh;
    void_input_screen_size(&sw, &sh);
    switch (ARG(0)) {
    case 0: case 16: case 78: return (uint32_t)sw;    /* SM_CXSCREEN, SM_CXFULLSCREEN, SM_CXVIRTUALSCREEN */
    case 1: case 17: case 79: return (uint32_t)sh;
    case 2: case 3: return 17;                        /* scroll bars */
    case 4: return 23;                                /* SM_CYCAPTION */
    case 5: case 6: return 1;                         /* borders */
    case 7: case 8: return 3;                         /* dialog frame */
    case 11: case 12: return 32;                      /* icon */
    case 13: case 14: return 32;                      /* cursor */
    case 19: return void_android_touch_only && void_android_touch_only() ? 0 : 1; /* SM_MOUSEPRESENT */
    case 23: return 0;                                /* SM_SWAPBUTTON */
    case 32: case 33: return 4;                       /* frame */
    case 36: case 37: return 4;                       /* double click */
    case 43: return 3;                                /* SM_CMOUSEBUTTONS */
    case 75: return 1;                                /* SM_MOUSEWHEELPRESENT */
    case 76: case 77: return 0;                       /* virtual screen origin */
    case 80: return 1;                                /* SM_CMONITORS */
    case 0x1000: return 0;                            /* SM_REMOTESESSION */
    default: return 0;
    }
}

/* -------------------------------------------------------- cursor & keys */
WINAPI_EXPORT(U32, GetCursorPos, 1)
{
    if (!ARG(0) || !void_vm_writable(ARG(0), 8)) { void_set_last_error(998); return 0; }
    uint32_t x, y;
    void_input_cursor(&x, &y);
    MEM32(ARG(0)) = x;
    MEM32(ARG(0) + 4) = y;
    return 1;
}

WINAPI_EXPORT(U32, SetCursorPos, 2)
{
    void_input_set_cursor((int)ARG(0), (int)ARG(1));
    return 1;
}

static int cursor_count;
extern void void_input_cursor_visible(int shown);
static uint32_t current_cursor = 0x00020001u;
static uint8_t shared_cursors[256] = {1};
WINAPI_EXPORT(U32, ShowCursor, 1)
{
    cursor_count += ARG(0) ? 1 : -1;
    void_input_cursor_visible(cursor_count >= 0);
    return (uint32_t)cursor_count;
}

extern int void_input_clip_cursor(const int32_t *rect);
extern void void_input_clip_bounds(int32_t rect[4]);
WINAPI_EXPORT(U32, ClipCursor, 1)
{
    uint32_t input = ARG(0); int32_t rect[4];
    if (input) {
        if (!void_vm_readable(input, 16)) { void_set_last_error(998); return 0; }
        memcpy(rect, GPTR(input), sizeof rect);
    }
    if (!void_input_clip_cursor(input ? rect : NULL)) { void_set_last_error(ERROR_ACCESS_DENIED_); return 0; }
    return 1;
}
WINAPI_EXPORT(U32, GetClipCursor, 1)
{
    uint32_t out = ARG(0); int32_t rect[4];
    if (!out || !void_vm_writable(out, 16)) { void_set_last_error(998); return 0; }
    void_input_clip_bounds(rect); memcpy(GPTR(out), rect, sizeof rect); return 1;
}
WINAPI_EXPORT(U32, GetCursorInfo, 1)
{
    uint32_t out = ARG(0);
    if (!out || !void_vm_readable(out, 4)) { void_set_last_error(998); return 0; }
    if (MEM32(out) != 20) { void_set_last_error(ERROR_INVALID_PARAMETER_); return 0; }
    if (!void_vm_writable(out, 20)) { void_set_last_error(998); return 0; }
    uint32_t x, y; void_input_cursor(&x, &y);
    MEM32(out) = 0; /* Native Win32 output, independent of the input cbSize. */
    MEM32(out + 4) = current_cursor && cursor_count >= 0 &&
        (!void_android_touch_only || !void_android_touch_only()) ? 1 : 0;
    MEM32(out + 8) = current_cursor; MEM32(out + 12) = x; MEM32(out + 16) = y;
    return 1;
}
static int shared_cursor(uint32_t handle)
{
    return handle >= 0x00020001u && handle <= 0x00020100u && shared_cursors[handle - 0x00020001u];
}
WINAPI_EXPORT(U32, SetCursor, 1)
{
    if (ARG(0) && !shared_cursor(ARG(0))) { void_set_last_error(1402u); return 0; }
    uint32_t old = current_cursor;
    current_cursor = ARG(0);
    return old;
}
WINAPI_EXPORT(U32, GetCursor, 0) { return void_android_touch_only && void_android_touch_only() ? 0 : current_cursor; }
WINAPI_EXPORT(U32, GetKeyState, 1) { return (uint32_t)(int32_t)void_input_key_state(ARG(0) & 0xFF); }
WINAPI_EXPORT(U32, GetAsyncKeyState, 1) { return (uint32_t)(int32_t)void_input_key_state(ARG(0) & 0xFF); }
static uint32_t load_shared_cursor(uint32_t instance, uint32_t name)
{
    if (instance || name >= 0x10000u) { void_set_last_error(ERROR_NOT_SUPPORTED_); return 0; }
    switch (name) {
    case 32512: case 32513: case 32514: case 32515: case 32516:
    case 32640: case 32641: case 32642: case 32643: case 32644: case 32645:
    case 32646: case 32648: case 32649: case 32650: case 32651: case 32671: case 32672:
        shared_cursors[name & 0xFFu] = 1;
        return 0x00020001u + (name & 0xFFu);
    default: void_set_last_error(1814u); return 0;
    }
}
WINAPI_EXPORT(U32, LoadCursorA, 2) { return load_shared_cursor(ARG(0), ARG(1)); }
WINAPI_EXPORT(U32, LoadCursorW, 2) { return load_shared_cursor(ARG(0), ARG(1)); }
WINAPI_EXPORT(U32, LoadCursorFromFileA, 1) { void_set_last_error(ERROR_NOT_SUPPORTED_); return 0; }
WINAPI_EXPORT(U32, DestroyCursor, 1)
{
    if (!shared_cursor(ARG(0))) { void_set_last_error(1402u); return 0; }
    if (current_cursor == ARG(0)) { void_set_last_error(170u); return 0; }   /* ERROR_BUSY */
    return 1;   /* Shared system cursors remain valid for the module lifetime. */
}
WINAPI_EXPORT(U32, LoadIconW, 2) { return 0x00030001u + (ARG(1) & 0xFFu); }
WINAPI_EXPORT(U32, LoadIconA, 2) { return 0x00030001u + (ARG(1) & 0xFFu); }
WINAPI_EXPORT(U32, DestroyIcon, 1) { return ARG(0) != 0; }

WINAPI_EXPORT(U32, CharLowerA, 1)
{
    uint32_t address = ARG(0);
    if (address < 0x10000u) return (address & 0xFF00u) | void_ansi_lower((uint8_t)address);
    uint32_t end = address;
    for (;;) {
        if (!void_vm_readable(end, 1)) { void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
        if (!MEM8(end)) break;
        if (end == UINT32_MAX) { void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
        ++end;
    }
    if (!void_vm_writable(address, end - address + 1)) { void_set_last_error(ERROR_INVALID_ADDRESS_); return 0; }
    for (uint32_t p = address; p < end; ++p) MEM8(p) = void_ansi_lower(MEM8(p));
    return address;
}

/* ---------------------------------------------------------- resources */
/* pe_resources.c: the same bounded lookup used by the kernel32 resource APIs. */
uint32_t void_resource_find(uint32_t module, uint32_t type, uint32_t name, uint32_t *size);

WINAPI_EXPORT(U32, LoadStringW, 4)
{
    uint32_t module = ARG(0), id = ARG(1), buffer = ARG(2), cap = ARG(3);
    uint32_t size = 0;
    uint32_t block = void_resource_find(module, 6u, id / 16u + 1u, &size);
    if (!block) { if (cap) MEM16(buffer) = 0; return 0; }
    uint32_t p = block;
    for (uint32_t i = 0; i < (id & 15u); ++i) p += 2u + 2u * MEM16(p);
    uint32_t len = MEM16(p);
    if (!cap) { MEM32(buffer) = p + 2; return len; }   /* read-only pointer form */
    uint32_t n = len < cap - 1 ? len : cap - 1;
    memcpy(GPTR(buffer), GPTR(p + 2), 2 * n);
    MEM16(buffer + 2 * n) = 0;
    return n;
}

WINAPI_EXPORT(U32, LoadStringA, 4)
{
    uint32_t module = ARG(0), id = ARG(1), buffer = ARG(2), cap = ARG(3);
    uint32_t size = 0;
    uint32_t block = void_resource_find(module, 6u, id / 16u + 1u, &size);
    if (!block || !cap) { if (cap) MEM8(buffer) = 0; return 0; }
    uint32_t p = block;
    for (uint32_t i = 0; i < (id & 15u); ++i) p += 2u + 2u * MEM16(p);
    uint32_t len = MEM16(p), n = len < cap - 1 ? len : cap - 1;
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t b;
        void_u16_to_ansi(MEM16(p + 2 + 2 * i), &b);
        MEM8(buffer + i) = b;
    }
    MEM8(buffer + n) = 0;
    return n;
}

/* --------------------------------------------------------- message boxes */
static uint32_t message_box(uint32_t text_va, uint32_t caption_va, uint32_t type, int wide)
{
    char *text = wide ? void_wstr_utf8(text_va) : void_astr_utf8(text_va);
    char *caption = wide ? void_wstr_utf8(caption_va) : void_astr_utf8(caption_va);
    void_log("[void] MessageBox(\"%s\", \"%s\", %08X) from %08X", caption ? caption : "", text ? text : "", type, g_cur_func);
    /* Stock Game.lua:163 only returns from Game:Init after this warning.
     * Startup otherwise continues into SwitchMenu (1001D770), which constructs
     * a string from the still unset Lev._Name. Stop before returning to Lua;
     * guest DLL teardown also assumes initialization succeeded. */
    if (text && !strcmp(text, "Critical error: bad engine version or exe version; the game will not run")) {
        extern void void_process_exit(uint32_t, int);
        void_log("[pk] incompatible game scripts: stopping before incomplete Game:Init cleanup");
        free(text); free(caption);
        void_process_exit(65, 0);
    }
    if (caption && !strcmp(caption, "Error!") && text && strstr(text, "this message was produced in:") && !(type & 0xFu)) {
        extern void void_process_exit(uint32_t, int);
        free(text); free(caption);
        void_process_exit(65, 0);
    }
    /* Painkiller.exe's Lua error handler (_ALERT, 004021B0) asks Abort/Retry/Ignore:
     * Abort exits the game, Retry opens a debugger, Ignore resets the timer and
     * returns. An unprotected lua_call on Windows still exits after Ignore;
     * pk_script_recovery.h supplies a protected boundary for the Android host.
     * The text is already in script_error.log and in this log. */
    if (caption && !strcmp(caption, "Script Error") && (type & 0xFu) == 2) {
        free(text); free(caption);
        void_log("[void] Script Error selecting IDIGNORE (5), restoring window");
        /* Before the dialog the handler minimized the full-screen window and gave
         * the focus to the desktop. A minimized window has an empty client, so the
         * game would draw nothing more: restore it, as the PC player does after
         * the dialog. */
        window_t *w = last_minimized ? find_window(last_minimized) : NULL;
        if (w && w->show_state == 2) show_window(w, 9);   /* SW_RESTORE, activates */
        void_log("[void] Script Error result=5 (IDIGNORE)");
        return 5;          /* IDIGNORE */
    }
    free(text); free(caption);
    /* No interactive dialogs: the affirmative default the guest offers. */
    switch (type & 0xFu) {
    case 1: return 1;      /* MB_OKCANCEL -> IDOK */
    case 2: return 3;      /* MB_ABORTRETRYIGNORE -> IDABORT */
    case 3: case 4: return 6;   /* YESNO(CANCEL) -> IDYES */
    case 5: return 2;      /* MB_RETRYCANCEL -> IDCANCEL */
    default: return 1;
    }
}

WINAPI_EXPORT(U32, MessageBoxA, 4) { return message_box(ARG(1), ARG(2), ARG(3), 0); }
WINAPI_EXPORT(U32, MessageBoxW, 4) { return message_box(ARG(1), ARG(2), ARG(3), 1); }

WINAPI_EXPORT(U32, DrawTextA, 5)
{
    char *text = void_astr_utf8(ARG(1));
    VLOG("[void] DrawTextA(%08X, \"%s\")", ARG(0), text ? text : "");
    free(text);
    return 16;
}

WINAPI_EXPORT(U32, GetDC, 1) { return 0x00040001u; }
WINAPI_EXPORT(U32, ReleaseDC, 2) { return 1; }
/* shortcut: GDI splash bitmaps are unavailable; add bitmap surfaces if game rendering requires them. */
WINAPI_EXPORT(U32, LoadImageA, 6)
{
    void_log("[user32] LoadImageA type %u unavailable (caller %08X)", ARG(2), g_cur_func);
    void_set_last_error(ERROR_NOT_SUPPORTED_);
    return 0;
}
WINAPI_EXPORT(U32, InvalidateRect, 3) { return 1; }
WINAPI_EXPORT(U32, ValidateRect, 2) { return 1; }
