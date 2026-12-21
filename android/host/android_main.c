#define PORT_ADPF_IMPLEMENTATION
#include "port_adpf.h"
#ifdef CRASHDAY_ANDROID_APP
#define _GNU_SOURCE
#include "host.h"
#include "input.h"
#include "port_policy.h"
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

int crashday_game_main(const char *, const char *, const char *, int);
static ANativeWindow *window;
static pthread_mutex_t window_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t window_cond = PTHREAD_COND_INITIALIZER;
static uint32_t window_serial;
static uint32_t window_acked;
static pthread_cond_t window_ack_cond;
static pthread_once_t window_ack_once = PTHREAD_ONCE_INIT;
static void init_window_ack(void)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&window_ack_cond, &attr);
    pthread_condattr_destroy(&attr);
}
static int display_width, display_height, game_started, game_result = INT_MIN, frame_ready, launcher_ready;
static float selected_fps = 60;
static int aspect_correction = 1, instant_steering, digital_steering;

double crashday_world_aspect_numerator(void)
{
    return __atomic_load_n(&aspect_correction, __ATOMIC_ACQUIRE) ? .75 : .85;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeAspectCorrection(JNIEnv *env, jclass type, jboolean value)
{
    (void)env; (void)type;
    __atomic_store_n(&aspect_correction, value != 0, __ATOMIC_RELEASE);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeInstantSteering(JNIEnv *env, jclass type, jboolean value)
{
    (void)env; (void)type;
    __atomic_store_n(&instant_steering, value != 0, __ATOMIC_RELEASE);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeSteeringDigital(JNIEnv *env, jclass type, jboolean value)
{
    (void)env; (void)type;
    __atomic_store_n(&digital_steering, value != 0, __ATOMIC_RELEASE);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeRumble(JNIEnv *env, jclass type, jboolean clear)
{
    (void)env; (void)type;
    extern uint32_t void_input_rumble(int);
    return (jint)void_input_rumble(clear);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeUpscaler(JNIEnv *env, jclass type, jint value)
{
    (void)env; (void)type;
    if (!game_started && value >= 0 && value <= 2) setenv("CRASHDAY_UPSCALER", value == 2 ? "fsr3" : value == 1 ? "fsr1" : "off", 1);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeUpscalerStatus(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    extern int pkr_upscaler_status(void);
    return pkr_upscaler_status();
}
static float selected_refresh = 60;
static uint32_t display_rates[32] = {60}, display_rate_count = 1;
static void apply_frame_limit(void);

static int frame_limit_follows_refresh(void)
{
    return selected_fps == 0.0f || selected_fps == PK_FPS_HALF || selected_fps == PK_FPS_THIRD;
}

uint32_t void_android_refresh_rate(int index)
{
    pthread_mutex_lock(&window_lock);
    uint32_t rate = index < 0 ? (uint32_t)lroundf(selected_refresh) :
        (uint32_t)index < display_rate_count ? display_rates[index] : 0;
    pthread_mutex_unlock(&window_lock);
    return rate;
}

uint32_t void_android_refresh_count(void)
{
    pthread_mutex_lock(&window_lock);
    uint32_t count = display_rate_count;
    pthread_mutex_unlock(&window_lock);
    return count;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeDisplayRates(JNIEnv *env, jclass type, jfloatArray rates, jfloat selected)
{
    (void)type;
    if (!rates || !isfinite(selected) || selected < 1 || selected > 1000) return;
    jsize count = (*env)->GetArrayLength(env, rates);
    if (count < 1 || count > 32) return;
    jfloat values[32];
    (*env)->GetFloatArrayRegion(env, rates, 0, count, values);
    if ((*env)->ExceptionCheck(env)) return;
    uint32_t rounded[32], used = 0;
    for (jsize i = 0; i < count; ++i) {
        if (!isfinite(values[i]) || values[i] < 1 || values[i] > 1000) return;
        uint32_t rate = (uint32_t)lroundf(values[i]);
        if (!used || rounded[used - 1] != rate) rounded[used++] = rate;
    }
    pthread_mutex_lock(&window_lock);
    memcpy(display_rates, rounded, used * sizeof *rounded);
    display_rate_count = used;
    selected_refresh = selected;
    pthread_mutex_unlock(&window_lock);
    if (frame_limit_follows_refresh()) apply_frame_limit();
}
static int touch_only;
static int menu_debug;
static int cinematic_playing;
static int touch_hud;

float crashday_hud_y(float y, float offset) { return y - (__atomic_load_n(&touch_hud, __ATOMIC_ACQUIRE) ? offset : 0.0f); }

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeTouchHud(JNIEnv *env, jclass type, jboolean active)
{
    (void)env; (void)type;
    __atomic_store_n(&touch_hud, active != 0, __ATOMIC_RELEASE);
}

static int weapon_hud_mask = -1;
static float weapon_hud_anchors[6];

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeWeaponHud(JNIEnv *env, jclass type, jint mask, jfloatArray anchors)
{
    (void)type;
    if (!game_started || !__atomic_load_n(&frame_ready, __ATOMIC_ACQUIRE)) return;
    if (mask < -1 || mask > 3 || !anchors || (*env)->GetArrayLength(env, anchors) != 6) return;
    float values[6];
    (*env)->GetFloatArrayRegion(env, anchors, 0, 6, values);
    if ((*env)->ExceptionCheck(env)) return;
    for (unsigned i = 0; i < 6; ++i) if (!isfinite(values[i]) || values[i] < 0 || values[i] > 1) return;
    for (unsigned i = 0; i < 2; ++i) if (mask >= 0 && (mask & (1 << i)) && values[i * 3 + 2] <= 0) return;
    void_machine_enter();
    memcpy(weapon_hud_anchors, values, sizeof values);
    weapon_hud_mask = mask;
    void_machine_leave();
}

float crashday_weapon_coord(unsigned weapon, unsigned axis, float value, float origin)
{
    if (weapon_hud_mask < 0 || weapon > 1 || axis > 2) return value;
    if (!(weapon_hud_mask & (1 << weapon))) return axis == 2 ? value : -1000;
    uint32_t renderer = MEM32(0x870260u);
    if (!renderer || !void_vm_readable(renderer + 0xE4, 4)) return value;
    float *anchor = weapon_hud_anchors + weapon * 3;
    float scale = anchor[2] * 480 / 25.5999755859375f;
    if (axis == 2) return value * scale;
    float center = axis ? 442.39971923828125f : origin - MEMF(0x808C54u) + MEMF(0x809400u) * .5f;
    float target = anchor[axis] * (axis ? 480 : 640 * MEMF(renderer + 0xE4));
    return (value - center) * scale + target;
}

void crashday_cinematic_active(int active) { cinematic_playing = active; }
static int menu_overlay;

int void_android_menu_overlay(void) { return __atomic_load_n(&menu_overlay, __ATOMIC_ACQUIRE); }

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeMenuOverlay(JNIEnv *env, jclass type, jboolean shown)
{
    (void)env; (void)type;
    __atomic_store_n(&menu_overlay, shown != 0, __ATOMIC_RELEASE);
}
static uint64_t pause_state;
static float pointer_remainder_x, pointer_remainder_y;
static char game_dir[1024], images_dir[1024], data_dir[1024];

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeLanguage(JNIEnv *env, jclass type, jstring language)
{
    (void)type;
    if (game_started || !language) return;
    const char *value = (*env)->GetStringUTFChars(env, language, NULL);
    if (!value) return;
    static const char *allowed[] = {"english", "german", "italian", "russian", "turkish", "hungarian", "brazilian", "spanish", "polish"};
    for (unsigned i = 0; i < sizeof allowed / sizeof *allowed; ++i)
        if (!strcmp(value, allowed[i])) { setenv("CRASHDAY_LANGUAGE", value, 1); break; }
    (*env)->ReleaseStringUTFChars(env, language, value);
}

uint64_t void_audio_pause_state(void)
{
    return __atomic_load_n(&pause_state, __ATOMIC_ACQUIRE);
}

void void_android_frame_presented(void)
{
    __atomic_store_n(&launcher_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&frame_ready, 1, __ATOMIC_RELEASE);
}

void void_android_launcher_ready(void)
{
    __atomic_store_n(&launcher_ready, 1, __ATOMIC_RELEASE);
}

void void_android_load_ready(void)
{
    void_android_frame_presented();
}

int void_android_display_size(int *w, int *h)
{
    pthread_mutex_lock(&window_lock);
    *w = display_width;
    *h = display_height;
    pthread_mutex_unlock(&window_lock);
    return *w > 0 && *h > 0;
}

int void_android_render_ready(void)
{
    pthread_mutex_lock(&window_lock);
    int ready = window != NULL && !(void_audio_pause_state() & 1u);
    pthread_mutex_unlock(&window_lock);
    return ready;
}

void *void_android_window_current(uint32_t *serial, int wait)
{
    pthread_mutex_lock(&window_lock);
    while (wait && !window) pthread_cond_wait(&window_cond, &window_lock);
    *serial = window_serial;
    ANativeWindow *result = window;
    pthread_mutex_unlock(&window_lock);
    return result;
}

void *void_android_window(void)
{
    uint32_t serial;
    return void_android_window_current(&serial, 1);
}

/* A retained snapshot protects EGL creation even after the UI's bounded wait expires. */
void *void_android_window_acquire(uint32_t *serial, int wait)
{
    pthread_mutex_lock(&window_lock);
    while (wait && !window) pthread_cond_wait(&window_cond, &window_lock);
    *serial = window_serial;
    ANativeWindow *result = window;
    if (result) ANativeWindow_acquire(result);
    pthread_mutex_unlock(&window_lock);
    return result;
}

void void_android_window_release(void *snapshot)
{
    if (snapshot) ANativeWindow_release((ANativeWindow *)snapshot);
}

void void_android_window_ack(uint32_t serial)
{
    pthread_once(&window_ack_once, init_window_ack);
    pthread_mutex_lock(&window_lock);
    if ((int32_t)(serial - window_acked) > 0) window_acked = serial;
    pthread_cond_broadcast(&window_ack_cond);
    pthread_mutex_unlock(&window_lock);
}

static int wait_window_ack(uint32_t serial)
{
    pthread_once(&window_ack_once, init_window_ack);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    ++deadline.tv_sec;
    pthread_mutex_lock(&window_lock);
    while ((int32_t)(window_acked - serial) < 0) {
        int error = pthread_cond_timedwait(&window_ack_cond, &window_lock, &deadline);
        if (error) break;
    }
    int acknowledged = (int32_t)(window_acked - serial) >= 0;
    pthread_mutex_unlock(&window_lock);
    return acknowledged;
}

static void release_input(void)
{
    extern void void_input_cancel(void);
    void_input_cancel();
    void_input_raw_reset();
    pointer_remainder_x = pointer_remainder_y = 0;
    for (unsigned vk = 1; vk < 256; ++vk) if (void_input_key_state(vk) < 0) void_input_key(vk, 0);
    for (int i = 0; i < 8; ++i) void_input_mouse_button(i, 0);
    extern void void_input_gamepad_reset(void);
    void_input_gamepad_reset();
    extern void void_input_drive(float, float, float);
    extern void void_input_horizon_set(float);
    void_input_drive(0, 0, 0);
    void_input_horizon_set(0);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeSurface(JNIEnv *env, jclass type, jobject surface)
{
    port_adpf_block(2, surface == NULL);
    (void)type;
    ANativeWindow *next = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (next) {
        typedef int32_t (*set_frame_rate_fn)(ANativeWindow *, float, int8_t);
        set_frame_rate_fn set_frame_rate = (set_frame_rate_fn)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
        if (set_frame_rate) set_frame_rate(next, selected_refresh, 0);
    }
    void_log("[gl] nativeSurface next=%p serial=%u", next, window_serial + 1);
    pthread_mutex_lock(&window_lock);
    ANativeWindow *old = window;
    window = next;
    if (window) {
        display_width = ANativeWindow_getWidth(window);
        display_height = ANativeWindow_getHeight(window);
        /* The window is 2340x1080. The menu is the 1560x720 client. Replacing
         * the client with the window sends taps into the letterbox of the UI. */
        int client_w = 0, client_h = 0, keep_w = 0, keep_h = 0;
        void_input_screen_size(&client_w, &client_h);
        pk_surface_client(display_width, display_height, client_w, client_h, &keep_w, &keep_h);
        if (keep_w != client_w || keep_h != client_h)
            void_input_set_screen_size(keep_w, keep_h);
    }
    uint32_t serial = ++window_serial;
    pthread_cond_broadcast(&window_cond);
    pthread_mutex_unlock(&window_lock);
    if (!surface) release_input();
    if (!surface && old && game_started && !wait_window_ack(serial))
        void_log("[gl] surface detach acknowledgement timed out serial=%u", serial);
    if (old) ANativeWindow_release(old);
}

void void_android_set_paused(int pause)
{
    port_adpf_block(1, pause);
    uint64_t state = void_audio_pause_state(), next;
    do {
        if ((state & 1u) == (pause ? 1u : 0u)) break;
        next = ((state & ~UINT64_C(1)) + 2u) | (pause ? 1u : 0u);
    } while (!__atomic_compare_exchange_n(&pause_state, &state, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if (pause) release_input();
    extern void void_audio_lifecycle_changed(void);
    void_audio_lifecycle_changed();
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePause(JNIEnv *env, jclass type, jboolean pause)
{
    (void)env;
    (void)type;
    void_android_set_paused(pause);
}

int crash_test_requested;

static void *run_game(void *unused)
{
    (void)unused;
    char selftest_path[1100];
    int selftest = snprintf(selftest_path, sizeof selftest_path, "%s/selftest", data_dir) < (int)sizeof selftest_path &&
        access(selftest_path, F_OK) == 0;
    int result = crashday_game_main(game_dir, data_dir, images_dir, selftest);
    __atomic_store_n(&game_result, result, __ATOMIC_RELEASE);
    void_log("[painkiller] Android game thread returned %d", result);
    return NULL;
}

static void apply_frame_limit(void)
{
    float applied = pk_applied_cap(selected_fps, selected_refresh);
    char value[32];
    snprintf(value, sizeof value, "%.3f", applied);
    if (setenv("CRASHDAY_FPS_LIMIT", value, 1)) return;
    if (!game_started) return;
    extern void pkr_pace_set_limit(float);
    pkr_pace_set_limit(applied);
    typedef int32_t (*set_frame_rate_fn)(ANativeWindow *, float, int8_t);
    set_frame_rate_fn set_frame_rate = (set_frame_rate_fn)dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate");
    pthread_mutex_lock(&window_lock);
    if (set_frame_rate && window) set_frame_rate(window, selected_refresh, 0);
    pthread_mutex_unlock(&window_lock);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeConfigure(JNIEnv *env, jclass type, jfloat fps)
{
    (void)env;
    (void)type;
    if (!isfinite(fps) || (fps < 0 && fps != PK_FPS_HALF && fps != PK_FPS_THIRD) ||
        fps > PK_FPS_UNLIMITED) return EINVAL;
    selected_fps = fps;
    apply_frame_limit();
    return 0;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeBackAction(JNIEnv *env, jclass type,
    jboolean settings, jboolean editor, jboolean started)
{
    (void)env; (void)type;
    return pk_back_action(settings, editor, started);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeGesture(JNIEnv *env, jclass type,
    jfloat moved, jfloat slop, jint held, jint hold, jboolean cancelled)
{
    (void)env; (void)type;
    return pk_gesture(moved, slop, held, hold, cancelled);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeCollectRates(JNIEnv *env, jclass type,
    jintArray widths, jintArray heights, jfloatArray hz, jint physical_w, jint physical_h)
{
    (void)type;
    if (!widths || !heights || !hz) return 0;
    jsize count = (*env)->GetArrayLength(env, widths);
    if (count < 1 || count > 64 || (*env)->GetArrayLength(env, heights) != count ||
        (*env)->GetArrayLength(env, hz) != count) return 0;
    jint ws[64], hs[64];
    jfloat rates_in[64];
    (*env)->GetIntArrayRegion(env, widths, 0, count, ws);
    (*env)->GetIntArrayRegion(env, heights, 0, count, hs);
    (*env)->GetFloatArrayRegion(env, hz, 0, count, rates_in);
    if ((*env)->ExceptionCheck(env)) return 0;
    pk_mode modes[64];
    for (jsize i = 0; i < count; ++i) {
        modes[i].width = ws[i];
        modes[i].height = hs[i];
        modes[i].refresh_hz = rates_in[i];
    }
    float out[32];
    int got = pk_display_rates(modes, count, physical_w, physical_h, out, 32);
    uint32_t rounded[32];
    for (int i = 0; i < got; ++i) rounded[i] = (uint32_t)lroundf(out[i]);
    pthread_mutex_lock(&window_lock);
    if (got > 0) {
        memcpy(display_rates, rounded, (size_t)got * sizeof *rounded);
        display_rate_count = (uint32_t)got;
    }
    pthread_mutex_unlock(&window_lock);
    return got;
}

JNIEXPORT jfloat JNICALL Java_org_painkiller_port_GameActivity_nativeSelectRefresh(JNIEnv *env, jclass type,
    jfloat saved, jfloat current)
{
    (void)env; (void)type;
    float rates[32];
    int count;
    pthread_mutex_lock(&window_lock);
    count = (int)display_rate_count;
    for (int i = 0; i < count; ++i) rates[i] = (float)display_rates[i];
    pthread_mutex_unlock(&window_lock);
    float chosen = pk_select_refresh(rates, count, saved, current);
    pthread_mutex_lock(&window_lock);
    selected_refresh = chosen;
    pthread_mutex_unlock(&window_lock);
    if (frame_limit_follows_refresh()) apply_frame_limit();
    return chosen;
}

JNIEXPORT jfloat JNICALL Java_org_painkiller_port_GameActivity_nativeResolveCap(JNIEnv *env, jclass type,
    jfloat saved, jint legacy, jfloat refresh, jintArray migrated)
{
    (void)type;
    int flag = 0;
    float cap = pk_resolve_cap(saved, legacy, refresh, &flag);
    if (migrated && (*env)->GetArrayLength(env, migrated) >= 1) {
        jint value = flag;
        (*env)->SetIntArrayRegion(env, migrated, 0, 1, &value);
    }
    return cap;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeRateEqual(JNIEnv *env, jclass type,
    jfloat a, jfloat b)
{
    (void)env; (void)type;
    return pk_rate_equal(a, b) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeFalseGamepad(JNIEnv *env, jclass type,
    jstring name)
{
    (void)type;
    if (!name) return JNI_FALSE;
    const char *text = (*env)->GetStringUTFChars(env, name, NULL);
    if (!text) return JNI_FALSE;
    int false_pad = pk_false_gamepad(text);
    (*env)->ReleaseStringUTFChars(env, name, text);
    return false_pad ? JNI_TRUE : JNI_FALSE;
}

static int previous_exit_reason = -1;

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePreviousExit(JNIEnv *env, jclass type, jint reason)
{
    (void)env; (void)type;
    previous_exit_reason = reason;
}

int void_android_previous_exit(void) { return previous_exit_reason; }

static int copy_path(JNIEnv *env, jstring text, char *out, size_t cap)
{
    if (!text) return EINVAL;
    const char *value = (*env)->GetStringUTFChars(env, text, NULL);
    if (!value) return ENOMEM;
    int size = snprintf(out, cap, "%s", value);
    (*env)->ReleaseStringUTFChars(env, text, value);
    return size < 0 || size >= (int)cap ? EOVERFLOW : 0;
}

/* The game reads Cfg.Resolution from Bin\config.ini. UT3 sizes that mode to the
 * display aspect (width snapped to 8) and passes it before the engine starts.
 * logical_w/h are already that size divided by the interface scale. */
static void pk_write_resolution(const char *root, int width, int height)
{
    char path[1100], tmp[1120], line[80];
    if (width < 8 || height < 8 || width > 8192 || height > 8192) return;
    int nw = snprintf(path, sizeof path, "%s/Bin/config.ini", root);
    int nl = snprintf(line, sizeof line, "Cfg.Resolution = \"%dX%d\"", width, height);
    if (nw < 0 || nw >= (int)sizeof path || nl < 0 || nl >= (int)sizeof line) return;
    FILE *in = fopen(path, "rb");
    if (!in) {
        void_log("[pk] resolution config missing: %s", path);
        return;
    }
    if (fseek(in, 0, SEEK_END) != 0) { fclose(in); return; }
    long size = ftell(in);
    if (size < 0 || size > 1024 * 1024 || fseek(in, 0, SEEK_SET) != 0) { fclose(in); return; }
    char *buf = (char *)malloc((size_t)size + 1);
    if (!buf || fread(buf, 1, (size_t)size, in) != (size_t)size) { free(buf); fclose(in); return; }
    buf[size] = 0;
    fclose(in);
    char *at = strstr(buf, "Cfg.Resolution");
    char *built = NULL;
    size_t built_len;
    if (!at) {
        built_len = (size_t)size + 1u + (size_t)nl;
        built = (char *)malloc(built_len + 1);
        if (!built) { free(buf); return; }
        memcpy(built, buf, (size_t)size);
        built[size] = '\n';
        memcpy(built + size + 1, line, (size_t)nl);
        built[built_len] = 0;
    } else {
        char *eol = at;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        if ((size_t)(eol - at) == (size_t)nl && !memcmp(at, line, (size_t)nl)) {
            free(buf);
            void_log("[pk] resolution already %dX%d", width, height);
            return;
        }
        size_t head = (size_t)(at - buf), tail = (size_t)size - (size_t)(eol - buf);
        built_len = head + (size_t)nl + tail;
        built = (char *)malloc(built_len + 1);
        if (!built) { free(buf); return; }
        memcpy(built, buf, head);
        memcpy(built + head, line, (size_t)nl);
        memcpy(built + head + (size_t)nl, eol, tail);
        built[built_len] = 0;
    }
    free(buf);
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) { free(built); return; }
    FILE *out = fopen(tmp, "wb");
    if (!out || fwrite(built, 1, built_len, out) != built_len || fclose(out) != 0) {
        if (out) fclose(out);
        free(built);
        unlink(tmp);
        void_log("[pk] resolution write failed");
        return;
    }
    free(built);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        void_log("[pk] resolution rename failed");
        return;
    }
    void_log("[pk] resolution %dX%d", width, height);
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeStart(JNIEnv *env, jclass type,
    jstring game, jstring images, jstring data, jobject assets, jboolean crash_test, jint render_scale,
    jint logical_w, jint logical_h, jboolean world_fsr, jboolean ui_fsr)
{
    (void)type;
    if (render_scale < 25 || render_scale > 200) return EINVAL;
    extern void void_android_asset_init(JNIEnv *, jobject);
    void_android_asset_init(env, assets);
    if (game_started) return 0;
    int error = copy_path(env, game, game_dir, sizeof game_dir);
    if (error) return error;
    error = copy_path(env, images, images_dir, sizeof images_dir);
    if (error) return error;
    error = copy_path(env, data, data_dir, sizeof data_dir);
    if (error) return error;
    {
        /* The Vulkan pipeline cache needs a cache folder; without one every start
         * compiled and linked each material's program again in the frame that first drew it. */
        char cache[1100];
        int count = snprintf(cache, sizeof cache, "%s/ShaderCache", data_dir);
        if (count > 0 && count < (int)sizeof cache && (mkdir(cache, 0775) == 0 || errno == EEXIST))
            void_files_set_cache(cache);
    }
    char verbose_path[1100];
    if (snprintf(verbose_path, sizeof verbose_path, "%s/verbose", data_dir) < (int)sizeof verbose_path)
        void_verbose = access(verbose_path, F_OK) == 0;
    if (void_verbose) setenv("VOID_TRACE_CALLS", "00405BA0,005CF620,006B7DA0,006B8FF0,006B87B0,00666D80", 1);
    char menu_debug_path[1100];
    if (snprintf(menu_debug_path, sizeof menu_debug_path, "%s/menu-debug", data_dir) < (int)sizeof menu_debug_path)
        menu_debug = access(menu_debug_path, F_OK) == 0;
    /* Diagnostics: <data>/count-thunks logs the busiest imports with the frame statistics. */
    char thunks_path[1100];
    if (snprintf(thunks_path, sizeof thunks_path, "%s/count-thunks", data_dir) < (int)sizeof thunks_path &&
        access(thunks_path, F_OK) == 0)
        setenv("VOID_COUNT_THUNKS", "1", 1);
    const char *renderer = getenv("PORT_RENDERER");
    void_log("[port] launcher renderer PORT_RENDERER=%s", renderer ? renderer : "(unset)");
    if (setenv("CRASHDAY_RENDERER", renderer && *renderer ? renderer : "gles", 1)) return errno;
    char scale[16];
    snprintf(scale, sizeof scale, "%d", render_scale);
    if (setenv("CRASHDAY_RENDER_SCALE", scale, 1)) return errno;
    if (logical_w >= 8 && logical_h >= 8 && logical_w <= 8192 && logical_h <= 8192 && logical_w >= logical_h) {
        char dim[16];
        snprintf(dim, sizeof dim, "%d", (int)logical_w);
        if (setenv("CRASHDAY_RENDER_WIDTH", dim, 1)) return errno;
        snprintf(dim, sizeof dim, "%d", (int)logical_h);
        if (setenv("CRASHDAY_RENDER_HEIGHT", dim, 1)) return errno;
        /* A mod run must never rewrite the base installation's config. */
        const char *player_mod = getenv("PK_MOD");
        if (!player_mod || !*player_mod) pk_write_resolution(game_dir, logical_w, logical_h);
        /* Reads prefer userdata/overlay when that copy exists, so the
         * installation file alone leaves the engine on the old mode. */
        char overlay[1100];
        if (snprintf(overlay, sizeof overlay, "%s/overlay", data_dir) < (int)sizeof overlay)
            pk_write_resolution(overlay, logical_w, logical_h);
    }
    if (setenv("PK_FSR_WORLD", world_fsr ? "1" : "0", 1) || setenv("PK_FSR_UI", ui_fsr ? "1" : "0", 1)) return errno;
    extern void pk_port_prepare(const char *data_dir);
    pk_port_prepare(data_dir);
    void_log("[pk] port logical %dx%d render %d%% world-fsr %d ui-fsr %d",
        (int)logical_w, (int)logical_h, (int)render_scale, world_fsr ? 1 : 0, ui_fsr ? 1 : 0);
    extern int crash_test_requested;
    crash_test_requested = crash_test;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t thread;
    error = pthread_create(&thread, &attr, run_game, NULL);
    pthread_attr_destroy(&attr);
    if (error) return error;
    pthread_detach(thread);
    game_started = 1;
    return 0;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeStatus(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    int result = __atomic_load_n(&game_result, __ATOMIC_ACQUIRE);
    if (result != INT_MIN) return result;
    if (__atomic_load_n(&frame_ready, __ATOMIC_ACQUIRE)) return INT_MAX;
    return __atomic_load_n(&launcher_ready, __ATOMIC_ACQUIRE) ? INT_MAX - 1 : INT_MIN;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeLauncherClick(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    extern int void_window_launcher_click(void);
    return void_window_launcher_click() ? JNI_TRUE : JNI_FALSE;
}

static uint32_t crashday_ui_container(void)
{
    if (!void_vm_readable(0x869418u, 4)) return 0;
    uint32_t ui = MEM32(0x869418u);
    uint32_t widgets = ui && void_vm_readable(ui, 0x2A8) ? MEM32(ui + 0x264) : 0;
    if (!widgets || !void_vm_readable(widgets + 0x30, 12)) return 0;
    uint32_t count = (uint16_t)MEM16(widgets + 0x30);
    if (!count || count > 64 || !void_vm_readable(MEM32(widgets + 0x34), count * 4)) return 0;
    return widgets;
}

static const char *crashday_widget_text(uint32_t widget)
{
    if (!void_vm_readable(widget, 0x38)) return NULL;
    uint32_t length = MEM32(widget + 0x30);
    if (length > 127) return NULL;
    uint32_t address = length < 16 ? widget + 0x20 : MEM32(widget + 0x20);
    if (!address || !void_vm_readable(address, length + 1) || MEM8(address + length)) return NULL;
    return (const char *)GPTR(address);
}

static int crashday_widget_name(uint32_t widget, const char *expected)
{
    const char *name = crashday_widget_text(widget);
    return name && !strcmp(name, expected);
}

static int crashday_widget_caption(uint32_t widget, const char *expected)
{
    if (!void_vm_readable(widget, 0x1A0)) return 0;
    uint32_t length = MEM32(widget + 0x190);
    if (length > 128) return 0;
    uint32_t address = length < 16 ? widget + 0x180 : MEM32(widget + 0x180);
    if (!address || !void_vm_readable(address, length + 1)) return 0;
    char *caption = void_astr_utf8(address);
    int match = caption && !strcmp(caption, expected);
    free(caption);
    return match;
}

static uint32_t crashday_race_player(void)
{
    uint32_t race = MEM32(0x87C79Cu);
    uint32_t players = race && void_vm_readable(race + 0x64, 4) ? MEM32(race + 0x64) : 0;
    uint32_t player = players && void_vm_readable(players + 4, 4) ? MEM32(players + 4) : 0;
    return player && void_vm_readable(player + 0x654, 20) ? player : 0;
}

static struct {
    uint32_t player, state, count;
    int drawing;
    float bounds[8][4];
} race_menu;

void crashday_race_menu_begin(uint32_t player)
{
    race_menu.player = player;
    race_menu.state = player && void_vm_readable(player + 0x654, 1) ? MEM8(player + 0x654) : 0;
    race_menu.count = 0;
    race_menu.drawing = race_menu.state != 0;
}

void crashday_race_menu_end(void) { race_menu.drawing = 0; }

void crashday_race_menu_button(void)
{
    if (!race_menu.drawing || race_menu.count >= 8 || !void_vm_readable(g_esp + 4, 8)) return;
    float x = g_xmm[2].f32[0], y = g_xmm[3].f32[0], w = MEMF(g_esp + 4), h = MEMF(g_esp + 8);
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w <= 0 || h <= 0) return;
    float *b = race_menu.bounds[race_menu.count++];
    b[0] = x - w / 2; b[1] = y - h / 2; b[2] = w; b[3] = h;
}

static int crashday_race_menu_select(float x, float y)
{
    if (!isfinite(x) || !isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1) return 0;
    uint32_t player = crashday_race_player(), renderer = MEM32(0x870260u);
    if (!player || player != race_menu.player || !race_menu.state || MEM8(player + 0x654) != race_menu.state ||
        !renderer || !void_vm_readable(renderer + 0xE4, 4)) return 0;
    x *= 640 * MEMF(renderer + 0xE4); y *= 480;
    int hit = -1;
    float nearest = 129;
    for (unsigned i = 0; i < race_menu.count; ++i) {
        const float *b = race_menu.bounds[i];
        float dx = fmaxf(0, fmaxf(b[0] - x, x - b[0] - b[2]));
        float dy = fmaxf(0, fmaxf(b[1] - y, y - b[1] - b[3]));
        float distance = dx * dx + dy * dy;
        if (dx <= 8 && dy <= 8 && distance < nearest) {
            hit = (int)i; nearest = distance;
        }
    }
    if (hit < 0 && race_menu.state == 3) hit = 0; /* A blank-area tap continues the original finish menu. */
    if (hit < 0 || !void_vm_writable(player + 0x658, 4)) return 0;
    /* HUD menus have no mouse handler: select the nearest drawn row, then use ordinary Enter. */
    MEM32(player + 0x658) = (uint32_t)hit;
    return 1;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeRaceMenuSelect(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started) return JNI_FALSE;
    void_machine_enter();
    int hit = crashday_race_menu_select(x, y);
    void_machine_leave();
    return hit ? JNI_TRUE : JNI_FALSE;
}

static uint32_t crashday_race_car(void)
{
    /* The race HUD uses 0040A630's player collection; 87CBB4 is CDUser. */
    uint32_t players = MEM32(0x868DB8u);
    uint32_t first = players && void_vm_readable(players, 8) ? MEM32(players) : 0;
    uint32_t end = players && void_vm_readable(players, 8) ? MEM32(players + 4) : 0;
    uint32_t player = first && end > first && void_vm_readable(first, 4) ? MEM32(first) : 0;
    return player && void_vm_readable(player + 0xCAB0, 4) ? MEM32(player + 0xCAB0) : 0;
}

uint32_t crashday_steering_bits(uint32_t car, uint32_t previous)
{
    if (!__atomic_load_n(&instant_steering, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&digital_steering, __ATOMIC_ACQUIRE) || car != crashday_race_car() ||
        !void_vm_writable(car + 0x6CB0, 4) || !void_vm_writable(car + 0x6E18, 4) ||
        !void_vm_readable(car + 0x7177, 2) || !void_vm_readable(car + 0x6858, 4)) return previous;
    float angle = MEMF(car + 0x6858);
    if (!isfinite(angle) || angle < 0 || angle > 180) return previous;
    float target = angle * ((MEM8(car + 0x7178) != 0) - (MEM8(car + 0x7177) != 0));
    MEMF(car + 0x6CB0) = MEMF(car + 0x6E18) = target;
    return MEM32(car + 0x6CB0);
}

static int crashday_race_weapons(void)
{
    uint32_t car = crashday_race_car();
    if (!car || !void_vm_readable(car + 0x6ACC, 1) || !void_vm_readable(car + 0x7154, 4)) return 0;
    /* Original HUD 005B09B5/005B0C63 tests the secondary weapon and minigun independently. */
    return (MEM8(car + 0x6ACC) ? 0x0100 : 0) | (MEM32(car + 0x7154) ? 0x0200 : 0);
}

static int crashday_racing_scene(void)
{
    uint32_t session = MEM32(0x8692E8u);
    if (session && void_vm_readable(session + 0xB0, 1) && MEM8(session + 0xB0) == 4) return 18;
    /* Original 0047A9D0: first local player's vehicle health determines wrecked state. */
    uint32_t car = crashday_race_car();
    if (car && void_vm_readable(car + 0x7198, 4) && MEMF(car + 0x7198) <= 0) return 17;
    return 9;
}

static int crashday_hud_hit(float x, float y)
{
    uint32_t renderer = MEM32(0x870260u);
    if (!isfinite(x) || !isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1 ||
        !renderer || !void_vm_readable(renderer + 0xE4, 4) || !crashday_race_car() || crashday_racing_scene() != 9) return 0;
    float right = 640 * MEMF(renderer + 0xE4), px = x * right, py = y * 480;
    if (px >= right - 175 && px <= right - 15 && py >= crashday_hud_y(329, 250) && py <= crashday_hud_y(470, 250)) return 1;
    uint32_t hud = crashday_race_player();
    uint32_t settings = hud && void_vm_readable(hud + 0x14, 4) ? MEM32(hud + 0x14) : 0;
    if (settings && void_vm_readable(settings + 5, 1) && MEM8(settings + 5) &&
        px >= 13 && px <= 163 && py >= crashday_hud_y(323, 230) && py <= crashday_hud_y(463, 230)) return 2;
    return 0;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeHudHit(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started) return 0;
    void_machine_enter();
    int hit = crashday_hud_hit(x, y);
    void_machine_leave();
    return hit;
}

static uint32_t crashday_editor_view(void)
{
    uint32_t editor = MEM32(0x86942Cu), widgets = crashday_ui_container();
    if (!editor || !widgets || MEM8(0x869C1Au) || !void_vm_readable(editor + 0x14, 4)) return 0;
    unsigned count = (uint16_t)MEM16(widgets + 0x30);
    for (unsigned i = 0; i < count; ++i) {
        uint32_t w = MEM32(MEM32(widgets + 0x34) + i * 4);
        if (crashday_widget_name(w, "picClickArea") && void_vm_readable(w, 0x88) && MEM8(w + 0x75)) {
            uint32_t view = MEM32(editor + 0x14);
            return view && void_vm_readable(view, 0x5C) ? view : 0;
        }
    }
    return 0;
}

static uint32_t crashday_replay_hud(void)
{
    uint32_t session = MEM32(0x8692E8u), race = MEM32(0x87C79Cu);
    if (!session || !void_vm_readable(session + 0x1C, 1) || !MEM8(session + 0x1C) ||
        !race || !void_vm_readable(race + 0x64, 4) || MEM8(race + 0x55)) return 0;
    uint32_t players = MEM32(race + 0x64);
    if (!players || !void_vm_readable(players, 8)) return 0;
    uint32_t owner = MEM32(players + 4);
    if (!owner || !void_vm_readable(owner + 0xC, 4)) return 0;
    uint32_t hud = MEM32(owner + 0xC);
    /* The controller type changes with the camera; the replay HUD retains its own class. */
    return hud && void_vm_readable(hud, 0x2D4) && MEM32(hud) == 0x007F43F0u && MEM8(hud + 0x298) < 9 ? hud : 0;
}

static int crashday_replay_state(void)
{
    uint32_t hud = crashday_replay_hud();
    if (!hud) return 0;
    /* The mouse menu times out after one second; touch selection waits for confirmation. */
    if (MEM8(hud + 0x299) && void_vm_writable(hud, 0x2A8)) {
        MEM8(hud + 4) = 1; MEMF(hud + 8) = 4; MEMF(hud + 0x2A4) = 1;
    }
    unsigned state = 0;
    for (unsigned i = 0; i < 9; ++i) if (MEM8(hud + 0x10 + i * 0x48)) state |= 1u << i;
    state |= (MEM8(hud + 0x299) != 0) << 16;
    state |= (unsigned)MEM8(hud + 0x298) << 20;
    uint32_t players = MEM32(MEM32(0x87C79Cu) + 0x64);
    if (void_vm_readable(players + 0xC, 4)) {
        uint32_t controller = MEM32(players + 0xC);
        if (controller && void_vm_readable(controller + 0xC, 4)) {
            if (MEM32(controller + 0xC) == 17) state |= 14u << 24;
        }
    }
    return (int)state;
}

static int crashday_replay_select(unsigned item)
{
    uint32_t hud = crashday_replay_hud();
    if (hud && item == 9 && void_vm_writable(hud, 0x2D4)) {
        MEM8(hud + 0x299) = 0;
        return 0;
    }
    if (!hud || item >= 9 || !MEM8(hud + 0x10 + item * 0x48) || !void_vm_writable(hud, 0x2D4)) return 0;
    /* Popup choices are applied by the original replay update; other commands need Enter. */
    int popup = item >= 4 && item <= 7;
    MEM8(hud + 0x299) = (uint8_t)popup;
    if (popup) { MEMF(hud + 0x2A0) = 0; MEMF(hud + 0x2A4) = 1; }
    MEM8(hud + 0x298) = (uint8_t)item;
    MEM8(hud + 4) = 1;
    MEMF(hud + 8) = 4.0f;
    MEMF(hud + 0xC) = 0;
    return !popup;
}

static int crashday_replay_point(float x, float y)
{
    uint32_t hud = crashday_replay_hud(), renderer = MEM32(0x870260u);
    if (!hud || !renderer || !void_vm_readable(renderer + 0xE4, 4) ||
        !isfinite(x) || !isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1 || !void_vm_writable(hud, 0x2D4)) return 0;
    if (!MEM8(hud + 4)) { MEM8(hud + 4) = 1; MEMF(hud + 8) = 4; MEMF(hud + 0xC) = 0; return 0; }
    float px = x * 640 * MEMF(renderer + 0xE4), py = y * 480;
    if (MEM8(hud + 0x299)) {
        uint32_t slot = hud + MEM8(hud + 0x298) * 0x48;
        uint32_t first = MEM32(slot + 0x3C), end = MEM32(slot + 0x40);
        if (!first || end < first || end - first > 24 * 256 || (end - first) % 24) return 0;
        unsigned count = (end - first) / 24;
        if (fabsf(px - MEMF(slot + 0x4C)) > MEMF(slot + 0x50) * .5f + 12) return 0;
        for (unsigned i = 0; i < count; ++i) if (fabsf(py - (397 - 15 * (float)(count - 1 - i))) <= 8) {
            /* Original Down sets ChangedValue and applies the selected camera/speed/player. */
            MEM16(slot + 0x48) = (uint16_t)((i + count - 1) % count);
            return 40;
        }
        return 0;
    }
    if (py < 410 || py > 466) return 0;
    int nearest = -1;
    float distance = 25;
    for (unsigned i = 0; i < 9; ++i) if (MEM8(hud + 0x10 + i * 0x48)) {
        float dx = fabsf(px - MEMF(hud + 0x4C + i * 0x48));
        if (dx < distance) { distance = dx; nearest = (int)i; }
    }
    return nearest >= 0 && crashday_replay_select((unsigned)nearest) ? 13 : 0;
}

static int crashday_editor_transform(float dx, float dy, float scale, float x, float y)
{
    if (!isfinite(dx) || !isfinite(dy) || !isfinite(scale) || !isfinite(x) || !isfinite(y) ||
        fabsf(dx) > 2 || fabsf(dy) > 2 || scale < .25f || scale > 4 || x < 0 || x > 1 || y < 0 || y > 1) return 0;
    uint32_t view = crashday_editor_view(), renderer = MEM32(0x870260u);
    if (!view || !void_vm_writable(view, 0x48) || !renderer || !void_vm_readable(renderer + 0xE4, 4)) return 0;
    float width = 640 * MEMF(renderer + 0xE4), zoom = MEMF(view + 0x3C);
    float minimum = MEMF(view + 0x40), maximum = MEMF(view + 0x44);
    if (!isfinite(width) || width <= 0 || !isfinite(zoom) || zoom <= 0 ||
        !isfinite(minimum) || !isfinite(maximum) || minimum <= 0 || maximum < minimum || maximum > 1000 ||
        !isfinite(MEMF(view + 0x24)) || !isfinite(MEMF(view + 0x2C)) ||
        !isfinite(MEMF(view + 0x10)) || !isfinite(MEMF(view + 0x14))) return 0;
    float next = fmaxf(minimum, fminf(maximum, zoom * scale));
    float px = x * width - MEMF(view + 0x10), py = y * 480 - MEMF(view + 0x14);
    float cx = MEMF(view + 0x24) + px / zoom - px / next - dx * width / next;
    float cz = MEMF(view + 0x2C) - py / zoom + py / next + dy * 480 / next;
    /* 004D1A80 applies the original map bounds on the next editor update. */
    MEMF(view + 0x24) = MEMF(view + 0x30) = cx;
    MEMF(view + 0x2C) = MEMF(view + 0x38) = cz;
    MEMF(view + 0x3C) = next;
    return 1;
}

static int crashday_ui_scene(uint32_t *out)
{
    if (cinematic_playing) return 16;
    uint32_t ui = MEM32(0x869418u);
    if (ui && void_vm_readable(ui, 4) && MEM32(ui) == 0x005221F0u && MEM8(0x8698E0u) == 5) return 15;
    uint32_t widgets = crashday_ui_container();
    if (out) *out = widgets;
    if (crashday_editor_view()) return 19;
    if (crashday_replay_hud()) return 20;
    if (!widgets) return MEM32(0x87C79Cu) ? crashday_racing_scene() : -1;
    uint32_t count = (uint16_t)MEM16(widgets + 0x30);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t widget = MEM32(MEM32(widgets + 0x34) + i * 4);
        if (crashday_widget_name(widget, "btnContinueRace")) {
            uint32_t session = MEM32(0x8692E8u), renderer = MEM32(0x870260u);
            if (session && void_vm_readable(session + 0xB0, 1) && MEM8(session + 0xB0) == 1) return 14;
            uint32_t player = crashday_race_player();
            /* The race HUD owns pause/dialog state; these CUI buttons stay offscreen. */
            if (player && MEM8(player + 0x654)) return 7;
            float width = renderer && void_vm_readable(renderer + 0xE4, 4) ? 640 * MEMF(renderer + 0xE4) : 640;
            return void_vm_readable(widget, 0xB8) && MEM8(widget + 0x75) &&
                ((MEMF(widget + 0x78) >= 0 && MEMF(widget + 0x78) < width) ||
                 (MEMF(widget + 0xA8) >= 0 && MEMF(widget + 0xA8) < width)) ? 7 : crashday_racing_scene();
        }
        if (crashday_widget_name(widget, "lblGameObjective")) {
            return MEM8(0x855096u) == 0x66 ? 14 : 13;
        }
        if (crashday_widget_name(widget, "btnRestoreQuickChatDefaults")) return 12;
        if (crashday_widget_name(widget, "btnSingleplayerQuickRace")) return 0;
        if (crashday_widget_name(widget, "btnQuitOptions")) return 5;
        if (crashday_widget_name(widget, "btnNextCar")) return 4;
        if (crashday_widget_name(widget, "btnQuitCredits")) return 21;
        if (crashday_widget_name(widget, "btnQuitAdvControllerOptions")) return 22;
    }
    return 8;
}

int crashday_ui_scene_current(void) { return crashday_ui_scene(NULL); }

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeRaceWeapons(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    if (!game_started) return 0;
    void_machine_enter();
    int available = crashday_race_weapons();
    void_machine_leave();
    return available;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeReplayState(JNIEnv *env, jclass type)
{
    (void)env; (void)type;
    if (!game_started) return 0;
    void_machine_enter();
    int state = crashday_replay_state();
    uint32_t hud = menu_debug ? crashday_replay_hud() : 0;
    if (hud) {
        static int last_state = -1, last_camera = -1, last_speed = -1, last_car = -1;
        static uint64_t next_log;
        int camera = MEM16(hud + 0x168), speed = MEM16(hud + 0x1B0), car = MEM16(hud + 0x1F8);
        uint32_t session = MEM32(0x8692E8u), replay = MEM32(0x87C7A4u);
        uint64_t now = void_perf_now_ns();
        if ((state != last_state || camera != last_camera || speed != last_speed || car != last_car || now >= next_log) &&
            void_vm_readable(session + 0xB4, 4) && void_vm_readable(replay + 0x4038, 1)) {
            void_log("[replay] state=%08X camera=%d speed=%d car=%d seconds=%.3f ended=%u mono_ns=%llu",
                (unsigned)state, camera, speed, car, MEMF(session + 0xB4), MEM8(replay + 0x4038), (unsigned long long)now);
            last_state = state; last_camera = camera; last_speed = speed; last_car = car;
            next_log = now + 500000000ull;
        }
    }
    void_machine_leave();
    return state;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeReplaySelect(JNIEnv *env, jclass type, jint item)
{
    (void)env; (void)type;
    if (!game_started) return JNI_FALSE;
    void_machine_enter();
    int selected = crashday_replay_select((unsigned)item);
    void_machine_leave();
    return selected ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeReplayPoint(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started) return 0;
    void_machine_enter();
    int selected = crashday_replay_point(x, y);
    void_machine_leave();
    return selected;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeEditorTransform(JNIEnv *env, jclass type,
    jfloat dx, jfloat dy, jfloat scale, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started) return JNI_FALSE;
    void_machine_enter();
    int changed = crashday_editor_transform(dx, dy, scale, x, y);
    void_machine_leave();
    return changed ? JNI_TRUE : JNI_FALSE;
}

static uint32_t gesture_widget, gesture_container, gesture_callback;
static struct { uint32_t widget, container, callback, selection; } scrolled_list;

int crashday_ui_list_detached(uint32_t widget)
{
    uint32_t ui = MEM32(0x869418u);
    return widget == scrolled_list.widget && ui && crashday_ui_container() == scrolled_list.container &&
        MEM32(ui) == scrolled_list.callback && void_vm_readable(widget, 0x220) &&
        MEM32(widget + 0x208) == scrolled_list.selection;
}

static int crashday_ui_list_scroll(int steps)
{
    uint32_t w = gesture_widget, ui = MEM32(0x869418u);
    if (!w || !ui || crashday_ui_container() != gesture_container || MEM32(ui) != gesture_callback ||
        !void_vm_writable(w, 0x220) || !crashday_widget_text(w) ||
        strncmp(crashday_widget_text(w), "lst", 3) || !MEM8(w + 0x74) || !MEM8(w + 0x75)) return 0;
    int count = (int)MEM32(w + 0x1F4), visible = (int)MEM32(w + 0x21C), first = (int)MEM32(w + 0x218);
    if (count < 0 || count > 100000 || visible <= 0 || visible > 100000 || first < 0 || first > count) return 0;
    int maximum = count > visible ? count - visible : 0;
    first -= steps;
    if (first < 0) first = 0;
    if (first > maximum) first = maximum;
    /* 004A07E0 draws from FirstVisible (+218); SelectedEntry (+208) stays untouched. */
    MEM32(w + 0x218) = (uint32_t)first;
    scrolled_list.widget = w; scrolled_list.container = gesture_container;
    scrolled_list.callback = gesture_callback; scrolled_list.selection = MEM32(w + 0x208);
    return 1;
}

static void crashday_ui_snap_pointer(float *x, float *y)
{
    uint32_t widgets = crashday_ui_container(), renderer = MEM32(0x870260u);
    if (!widgets || !renderer || !void_vm_readable(renderer + 0xE4, 4)) return;
    float width = 640 * MEMF(renderer + 0xE4);
    if (!isfinite(width) || width < 640) return;
    float px = *x * width, py = *y * 480, best = INFINITY, tx = px, ty = py;
    uint32_t view = crashday_editor_view();
    if (view && px >= MEMF(view) && px < MEMF(view + 8) && py >= MEMF(view + 4) && py < MEMF(view + 12)) return;
    uint32_t result_continue = 0;
    unsigned count = (uint16_t)MEM16(widgets + 0x30);
    for (unsigned i = 0; i < count; ++i) {
        uint32_t w = MEM32(MEM32(widgets + 0x34) + i * 4);
        const char *name = crashday_widget_text(w);
        if (!name || (strncmp(name, "btn", 3) && strncmp(name, "chk", 3) && strncmp(name, "swt", 3)) ||
            !void_vm_readable(w, 0x88) || !MEM8(w + 0x74) || !MEM8(w + 0x75)) continue;
        float left = MEMF(w + 0x78), top = MEMF(w + 0x7C), rw = MEMF(w + 0x80), rh = MEMF(w + 0x84);
        int car_button = !strcmp(name, "btnLastCar") || !strcmp(name, "btnNextCar");
        if (car_button && isfinite(left) && isfinite(rw)) {
            float right = fminf(width, left + rw);
            left = fmaxf(0, left); rw = right - left;
        }
        if (!isfinite(left) || !isfinite(top) || !isfinite(rw) || !isfinite(rh) || rw < 2 || rh < 2 ||
            left < 0 || top < 0 || left + rw > width || top + rh > 480) continue;
        if (!strcmp(name, "btnContinueFromHighscore") || !strcmp(name, "btnContinueFromStats")) result_continue = w;
        float cx = fmaxf(left, fminf(left + rw, px)), cy = fmaxf(top, fminf(top + rh, py));
        float dx = cx - px, dy = cy - py, distance = dx * dx + dy * dy;
        float margin = car_button ? 48 : 10;
        if (fabsf(dx) <= margin && fabsf(dy) <= margin && distance < best) {
            best = distance;
            /* Center car arrows so conversion to the guest's coarser cursor cannot round outside. */
            tx = car_button ? left + rw * .5f : fmaxf(left + 1, fminf(left + rw - 1, px));
            ty = car_button ? top + rh * .5f : fmaxf(top + 1, fminf(top + rh - 1, py));
        }
    }
    if (!isfinite(best) && result_continue) {
        tx = MEMF(result_continue + 0x78) + MEMF(result_continue + 0x80) * .5f;
        ty = MEMF(result_continue + 0x7C) + MEMF(result_continue + 0x84) * .5f;
    }
    *x = tx / width; *y = ty / 480;
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeMenuControl(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started || !isfinite(x) || !isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1) return 0;
    void_machine_enter();
    gesture_widget = 0;
    crashday_ui_snap_pointer(&x, &y);
    uint32_t widgets = crashday_ui_container(), ui = MEM32(0x869418u), renderer = MEM32(0x870260u);
    int kind = 0;
    if (widgets && renderer && void_vm_readable(renderer + 0xE4, 4)) {
        if (crashday_ui_scene(NULL) == 4) {
            gesture_container = widgets; gesture_callback = MEM32(ui);
        }
        float px = x * 640 * MEMF(renderer + 0xE4), py = y * 480;
        if (menu_debug) void_log("[ui] touch %.1f %.1f scene=%d cursor=%u,%u mode=%08X warp=%u focus=%08X/%08X page=%08X/%08X",
            px, py, crashday_ui_scene(NULL), MEM32(MEM32(0x870268u)+0x18), MEM32(MEM32(0x870268u)+0x1C),
            MEM32(0x926A2Cu), MEM32(0x926A30u), MEM32(0x926A0Cu), MEM32(0x925FD0u), MEM32(ui+0x54), MEM32(ui+0x58));
        unsigned count = (uint16_t)MEM16(widgets + 0x30);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t w = MEM32(MEM32(widgets + 0x34) + i * 4);
            const char *name = crashday_widget_text(w);
            if (menu_debug && name && crashday_widget_name(w, "btnContinueRace"))
                void_log("[ui] pause tap %.1f %.1f control %.1f %.1f caption %.1f %.1f cursor %u %u relative=%u", px, py,
                    MEMF(w+0x78), MEMF(w+0x7C), MEMF(w+0xA8), MEMF(w+0xAC),
                    MEM32(MEM32(0x870268u)+0x18), MEM32(MEM32(0x870268u)+0x1C), MEM32(0x926A30u));
            if (!name || !void_vm_readable(w, 0x88) || !MEM8(w + 0x74) || !MEM8(w + 0x75) ||
                py < MEMF(w + 0x7C) || py >= MEMF(w + 0x7C) + MEMF(w + 0x84)) continue;
            int candidate = !strncmp(name, "sld", 3) ? 1 : !strncmp(name, "swt", 3) ? 2 : !strncmp(name, "lst", 3) ? 3 : 0;
            if (!candidate || (candidate != 2 && (px < MEMF(w + 0x78) || px >= MEMF(w + 0x78) + MEMF(w + 0x80)))) continue;
            gesture_widget = w; gesture_container = widgets; gesture_callback = MEM32(ui); kind = candidate;
            break;
        }
        uint32_t view = crashday_editor_view();
        if (view) {
            if (px >= MEMF(view) && px < MEMF(view + 8) && py >= MEMF(view + 4) && py < MEMF(view + 12)) kind = 4;
            else if (px < MEMF(view) && py >= 140 && py < 425) kind = 5;
        }
    }
    void_machine_leave();
    return kind;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeMenuOption(JNIEnv *env, jclass type, jint direction)
{
    (void)env; (void)type;
    if (!game_started || (direction != -1 && direction != 1)) return JNI_FALSE;
    void_machine_enter();
    uint32_t w = gesture_widget, ui = MEM32(0x869418u), widgets = crashday_ui_container(), renderer = MEM32(0x870260u);
    int car = !gesture_widget && crashday_ui_scene(NULL) == 4;
    if (car && widgets) {
        w = 0;
        unsigned count = (uint16_t)MEM16(widgets + 0x30);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t candidate = MEM32(MEM32(widgets + 0x34) + i * 4);
            if (crashday_widget_name(candidate, direction > 0 ? "btnNextCar" : "btnLastCar")) { w = candidate; break; }
        }
    }
    const char *name = crashday_widget_text(w);
    int ok = widgets && widgets == gesture_container && ui && MEM32(ui) == gesture_callback && name &&
        (car || !strncmp(name, "swt", 3)) &&
        void_vm_readable(w, 0x88) && MEM8(w + 0x74) && MEM8(w + 0x75) && renderer && void_vm_readable(renderer + 0xE4, 4);
    if (ok) {
        int width, height; void_input_screen_size(&width, &height);
        float aspect = MEMF(renderer + 0xE4);
        float x = MEMF(w + 0x78) + MEMF(w + 0x80) * (car ? .5f : direction > 0 ? .94f : .06f);
        float y = MEMF(w + 0x7C) + MEMF(w + 0x84) * .5f;
        ok = isfinite(x) && isfinite(y) && isfinite(aspect) && aspect >= 1;
        if (ok) {
            void_input_mouse_warp((int)(x * width / (640 * aspect)), (int)(y * height / 480));
            void_input_mouse_button(0, 1); void_input_mouse_button(0, 0);
        }
    }
    void_machine_leave();
    return ok ? JNI_TRUE : JNI_FALSE;
}

static int menu_scale = 100, menu_scroll_steps, menu_scrollable;
static struct {
    uint32_t ui, container, list, callback, count;
    int applied_scale;
    float scroll, maximum, top, bottom;
    struct { uint32_t widget; float bounds[4], caption[4]; uint8_t visible; } rows[256];
} menu_layout;

static _Thread_local float menu_draw_scale = 1;
static _Thread_local uint32_t menu_draw_widget;
static pthread_mutex_t settings_caption_lock = PTHREAD_MUTEX_INITIALIZER;
static char settings_caption[512] = "ADDITIONAL SETTINGS";

static float settings_entry_y(uint32_t widget)
{
    float top = MEMF(widget + 0x7C), height = MEMF(widget + 0x84);
    if (!isfinite(top) || !isfinite(height) || height <= 0) return NAN;
    float y = fminf(top + height * 1.3f, 420 - height);
    return y >= top + height ? y : NAN;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeSettingsCaption(JNIEnv *env, jclass type, jstring text)
{
    (void)type;
    if (!text) return;
    const char *value = (*env)->GetStringUTFChars(env, text, NULL);
    if (!value) return;
    size_t size = strlen(value);
    if (size && size < sizeof settings_caption) {
        pthread_mutex_lock(&settings_caption_lock);
        memcpy(settings_caption, value, size + 1);
        pthread_mutex_unlock(&settings_caption_lock);
    }
    (*env)->ReleaseStringUTFChars(env, text, value);
}

void crashday_ui_draw_begin(uint32_t widget)
{
    menu_draw_widget = widget;
    menu_draw_scale = 1;
    for (unsigned i = 0; i < menu_layout.count; ++i) {
        const float *b = menu_layout.rows[i].bounds;
        if (menu_layout.rows[i].widget == widget && b[1] >= 100 && b[3] > 0 && b[3] <= 45) {
            menu_draw_scale = __atomic_load_n(&menu_scale, __ATOMIC_ACQUIRE) / 100.0f;
            break;
        }
    }
}

void crashday_ui_draw_end(void)
{
    uint32_t w = menu_draw_widget;
    menu_draw_widget = 0;
    if (crashday_widget_name(w, "btnCredits") && crashday_ui_scene(NULL) == 5 &&
        void_vm_writable(w, 0x198) && void_vm_readable(MEM32(w), 16)) {
        float y = settings_entry_y(w);
        float h = MEMF(w + 0x84);
        uint32_t draw = MEM32(MEM32(w) + 12);
        if (isfinite(y) && isfinite(h) && y >= 100 && h > 0 && y + h <= 420 && void_dispatch_find(draw)) {
            static uint32_t caption;
            if (!caption) caption = void_galloc(sizeof settings_caption);
            if (caption) {
                uint8_t saved_caption[24], visible = MEM8(w + 0x75);
                float bounds[4], text_bounds[4];
                memcpy(saved_caption, GPTR(w + 0x180), 24);
                memcpy(bounds, GPTR(w + 0x78), 16);
                memcpy(text_bounds, GPTR(w + 0xA8), 16);
                pthread_mutex_lock(&settings_caption_lock);
                size_t size = strlen(settings_caption);
                memcpy(GPTR(caption), settings_caption, size + 1);
                pthread_mutex_unlock(&settings_caption_lock);
                memset(GPTR(w + 0x180), 0, 24);
                MEM32(w + 0x180) = caption; MEM32(w + 0x190) = (uint32_t)size;
                MEM32(w + 0x194) = sizeof settings_caption - 1;
                MEMF(w + 0x7C) = y; MEMF(w + 0xAC) = text_bounds[1] + y - bounds[1];
                MEM8(w + 0x75) = 1;
                /* Use the original widget/font, then restore its caption and all guest registers. */
                void_regs regs; void_regs_save(&regs);
#ifdef RECOMP_X87_WINDOW
                double fp[RECOMP_X87_SLOTS]; int64_t integers[RECOMP_X87_SLOTS]; int sp = g_fp_sp;
                memcpy(fp, g_st_win, sizeof fp); memcpy(integers, g_st_i64_win, sizeof integers);
#endif
                uint32_t args[3] = {0, 0, 0};
                void_call_guest_this(draw, w, 3, args);
#ifdef RECOMP_X87_WINDOW
                g_fp_sp = sp; memcpy(g_st_win, fp, sizeof fp); memcpy(g_st_i64_win, integers, sizeof integers);
#endif
                void_regs_load(&regs);
                memcpy(GPTR(w + 0x180), saved_caption, 24);
                memcpy(GPTR(w + 0x78), bounds, 16); memcpy(GPTR(w + 0xA8), text_bounds, 16);
                MEM8(w + 0x75) = visible;
            }
        }
    }
    menu_draw_scale = 1;
}

float crashday_ui_text_begin(unsigned kind)
{
    float scale = menu_draw_scale;
    menu_draw_scale = 1;
    if (scale == 1 || !void_vm_writable(g_esp, 24)) return scale;
    uint32_t font = MEM32(g_esp + (kind == 1 ? 4 : 8)) & 255u;
    uint32_t renderer = MEM32(0x870260u), metric = renderer + font * 0x1434u + 0x1AC0u;
    if (!renderer || font > 7 || !void_vm_readable(metric, 4)) return scale;
    float height = kind == 2 ? g_xmm[3].f32[0] : MEMF(g_esp + (kind == 0 ? 12 : 20));
    if (height == 0) height = MEMF(metric);
    if (isfinite(height) && height > 0 && height <= 256) {
        if (kind == 2) g_xmm[3].f32[0] = height * scale;
        else MEMF(g_esp + (kind == 0 ? 12 : 20)) = height * scale;
    }
    return scale;
}

void crashday_ui_text_end(float scale) { menu_draw_scale = scale; }

void crashday_ui_prepare(void)
{
    uint32_t widgets = crashday_ui_container(), ui = MEM32(0x869418u);
    int scene = crashday_ui_scene(NULL);
    float factor = __atomic_load_n(&menu_scale, __ATOMIC_ACQUIRE) / 100.0f;
    if (!widgets || scene == 7 || scene == 9 || scene == 13 || scene == 14) {
        menu_layout.count = 0;
        __atomic_store_n(&menu_scrollable, 0, __ATOMIC_RELEASE);
        return;
    }
    uint32_t count = (uint16_t)MEM16(widgets + 0x30), list = MEM32(widgets + 0x34);
    if (count > 256) return;
    if (menu_layout.ui != ui || menu_layout.container != widgets || menu_layout.list != list ||
        menu_layout.callback != MEM32(ui) || menu_layout.count != count) {
        memset(&menu_layout, 0, sizeof menu_layout);
        menu_layout.ui = ui; menu_layout.container = widgets; menu_layout.list = list;
        menu_layout.callback = MEM32(ui); menu_layout.count = count;
        __atomic_store_n(&menu_scroll_steps, 0, __ATOMIC_RELEASE);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t w = MEM32(list + i * 4);
            if (!void_vm_readable(w, 0xB8)) continue;
            menu_layout.rows[i].widget = w;
            memcpy(menu_layout.rows[i].bounds, GPTR(w + 0x78), 16);
            memcpy(menu_layout.rows[i].caption, GPTR(w + 0xA8), 16);
            menu_layout.rows[i].visible = MEM8(w + 0x75);
            const char *name = crashday_widget_text(w);
            if (scene == 22 && name && (!strncmp(name, "sld", 3) || !strncmp(name, "swt", 3))) {
                /* The XInput page parks its original axis controls 600 units offscreen. */
                float shift = menu_layout.rows[i].bounds[1] >= 600 ? -540 : 60;
                menu_layout.rows[i].bounds[1] += shift;
                menu_layout.rows[i].caption[1] += shift;
                menu_layout.rows[i].visible = MEM8(w + 0x74) != 0;
            }
        }
    }
    uint32_t renderer = MEM32(0x870260u);
    float width = renderer && void_vm_readable(renderer + 0xE4, 4) ? 640 * MEMF(renderer + 0xE4) : 640;
    if (!isfinite(width) || width < 640) width = 640;
    menu_layout.maximum = 0;
    menu_layout.top = 100;
    menu_layout.bottom = 420;
    float inset = void_vm_readable(0x85502Cu, 4) ? MEMF(0x85502Cu) * .5f : 0;
    if (!isfinite(inset) || inset < 0 || inset > 64) inset = 0;
    for (unsigned i = 0; i < count; ++i) {
        const float *b = menu_layout.rows[i].bounds;
        const char *name = crashday_widget_text(menu_layout.rows[i].widget);
        if (name && !strncmp(name, "frm", 3) && b[1] >= 90 && b[3] >= 200 && b[3] <= 330) {
            /* 00484AF0 clips at half the border and fades the next 10 units. */
            menu_layout.top = fmaxf(menu_layout.top, b[1] + inset);
            menu_layout.bottom = fminf(menu_layout.bottom, b[1] + b[3] - inset - 10);
        }
    }
    if (scene == 22) menu_layout.top = fmaxf(menu_layout.top, 182);
    for (unsigned i = 0; i < count; ++i) {
        const float *b = menu_layout.rows[i].bounds;
        if (menu_layout.rows[i].visible && b[1] >= 100 && b[3] > 0 && b[3] <= 45)
            menu_layout.maximum = fmaxf(menu_layout.maximum, 100 + (b[1] - 100 + b[3]) * factor - menu_layout.bottom);
        if (scene == 5 && crashday_widget_name(menu_layout.rows[i].widget, "btnCredits"))
            menu_layout.maximum = fmaxf(menu_layout.maximum, 100 + (b[1] - 100 + b[3] * 2.3f) * factor - menu_layout.bottom);
    }
    if (factor == 1 && menu_layout.maximum == 0) {
        if (menu_layout.applied_scale > 100) for (unsigned i = 0; i < count; ++i) {
            uint32_t w = menu_layout.rows[i].widget;
            if (!w || !void_vm_writable(w, 0xB8)) continue;
            memcpy(GPTR(w + 0x78), menu_layout.rows[i].bounds, 16);
            memcpy(GPTR(w + 0xA8), menu_layout.rows[i].caption, 16);
            MEM8(w + 0x75) = menu_layout.rows[i].visible;
        }
        menu_layout.applied_scale = 100;
        menu_layout.scroll = 0;
        __atomic_store_n(&menu_scrollable, 0, __ATOMIC_RELEASE);
        return;
    }
    int steps = __atomic_exchange_n(&menu_scroll_steps, 0, __ATOMIC_ACQ_REL);
    menu_layout.scroll = fmaxf(0, fminf(menu_layout.maximum, menu_layout.scroll - steps * 24));
    __atomic_store_n(&menu_scrollable, menu_layout.maximum > 0, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < count; ++i) {
        uint32_t w = menu_layout.rows[i].widget;
        const float *b = menu_layout.rows[i].bounds;
        if (!w || !void_vm_writable(w, 0xB8) || !isfinite(b[0]) || !isfinite(b[1]) ||
            !isfinite(b[2]) || !isfinite(b[3])) continue;
        if (b[1] < 100 || b[3] <= 0 || b[3] > 45) continue;
        float rect[4] = {b[0], 100 + (b[1] - 100) * factor - menu_layout.scroll,
            fminf(b[2], width - 32), b[3] * factor};
        const char *name = crashday_widget_text(w);
        if (name && !strncmp(name, "btn", 3)) {
            rect[2] = fminf(b[2] * factor, width - 32);
            if (b[0] > width * .25f) rect[0] += (b[2] - rect[2]) / 2;
        }
        rect[0] = fmaxf(16, fminf(width - rect[2] - 16, rect[0]));
        memcpy(GPTR(w + 0x78), rect, 16);
        /* The caption rectangle can be in the left column of a right-column control. */
        const float *c = menu_layout.rows[i].caption;
        float caption[4] = {c[0] + rect[0] - b[0], 100 + (c[1] - 100) * factor - menu_layout.scroll,
            c[2] + rect[2] - b[2], c[3] * factor};
        memcpy(GPTR(w + 0xA8), caption, 16);
        MEM8(w + 0x75) = menu_layout.rows[i].visible && rect[1] >= menu_layout.top && rect[1] + rect[3] <= menu_layout.bottom;
    }
    menu_layout.applied_scale = (int)lroundf(factor * 100);
}

JNIEXPORT jfloatArray JNICALL Java_org_painkiller_port_GameActivity_nativeSettingsEntry(JNIEnv *env, jclass type)
{
    (void)type;
    if (!game_started) return NULL;
    float bounds[4] = {.04f, .61f, .56f, .055f};
    void_machine_enter();
    uint32_t widgets = crashday_ui_container(), renderer = MEM32(0x870260u);
    if (widgets && renderer && void_vm_readable(renderer + 0xE4, 4)) {
        float width = 640 * MEMF(renderer + 0xE4);
        uint32_t count = (uint16_t)MEM16(widgets + 0x30);
        for (unsigned i = 0; i < count; ++i) {
            uint32_t w = MEM32(MEM32(widgets + 0x34) + i * 4);
            if (!crashday_widget_name(w, "btnCredits") || !void_vm_readable(w, 0x88) || !isfinite(width) || width < 640) continue;
            bounds[0] = MEMF(w + 0x78) / width;
            bounds[1] = settings_entry_y(w) / 480;
            bounds[2] = fmaxf(.56f, MEMF(w + 0x80) / width);
            bounds[3] = MEMF(w + 0x84) / 480;
            break;
        }
    }
    void_machine_leave();
    jfloatArray result = (*env)->NewFloatArray(env, 4);
    if (result) (*env)->SetFloatArrayRegion(env, result, 0, 4, bounds);
    return result;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeUiScale(JNIEnv *env, jclass type, jint percent)
{
    (void)env; (void)type;
    if (percent == 100 || percent == 125 || percent == 150) __atomic_store_n(&menu_scale, percent, __ATOMIC_RELEASE);
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeMenuScroll(JNIEnv *env, jclass type, jint steps)
{
    (void)env; (void)type;
    if (!game_started || !steps || steps < -16 || steps > 16) return JNI_FALSE;
    void_machine_enter();
    int list = crashday_ui_list_scroll(steps);
    void_machine_leave();
    if (list) return JNI_TRUE;
    if (!__atomic_load_n(&menu_scrollable, __ATOMIC_ACQUIRE)) return JNI_FALSE;
    __atomic_add_fetch(&menu_scroll_steps, steps, __ATOMIC_RELEASE);
    return JNI_TRUE;
}

static uint32_t editor_request_epoch;

void crashday_text_editor_request(uint32_t epoch)
{
    __atomic_store_n(&editor_request_epoch, epoch, __ATOMIC_RELEASE);
}

void crashday_text_editor_at_cursor(void)
{
    uint32_t epoch = __atomic_load_n(&editor_request_epoch, __ATOMIC_ACQUIRE);
    if (!epoch) return;
    __atomic_store_n(&editor_request_epoch, 0, __ATOMIC_RELEASE);
    if (!game_started || void_audio_pause_state() & 1u) return;
    uint32_t widgets = 0;
    crashday_ui_scene(&widgets);
    uint32_t ui = widgets ? MEM32(0x869418u) : 0;
    float x = ui && void_vm_readable(ui + 0x26Cu, 8) ? MEMF(ui + 0x26Cu) : -1.0f;
    float y = ui && void_vm_readable(ui + 0x270u, 4) ? MEMF(ui + 0x270u) : -1.0f;
    if (!ui || !void_vm_readable(ui + 0x26Cu, 8) || !isfinite(x) || !isfinite(y)) return;
    uint32_t count = (uint16_t)MEM16(widgets + 0x30);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t widget = MEM32(MEM32(widgets + 0x34) + i * 4);
        if (!void_vm_readable(widget, 0x88) || MEM32(widget) != 0x007E5EF0u ||
            !MEM8(widget + 0x74) || !MEM8(widget + 0x75) || MEM8(widget + 0x76)) continue;
        float left = MEMF(widget + 0x78), top = MEMF(widget + 0x7C);
        float right = left + MEMF(widget + 0x80), bottom = top + MEMF(widget + 0x84);
        if (!isfinite(left) || !isfinite(top) || !isfinite(right) || !isfinite(bottom) ||
            x < left || x >= right || y < top || y >= bottom || !void_dispatch_find(0x0049DE40u)) continue;
        uint32_t kind = 3;
        g_ecx = widget;
        g_edx = 0;
        void_call_guest(0x0049DE40u, 1, &kind, 1);
        return;
    }
}

JNIEXPORT jint JNICALL Java_org_painkiller_port_GameActivity_nativeUiScene(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    if (!game_started || !__atomic_load_n(&frame_ready, __ATOMIC_ACQUIRE)) return -1;
    void_machine_enter();
    int scene = crashday_ui_scene(NULL);
    static int previous_scene = -99;
    static uint64_t loading_started;
    if (scene != previous_scene) {
        if (scene == 13) loading_started = void_perf_now_ns();
        if (scene == 14 && loading_started) {
            void_log("[loading] race ready after %.3f seconds", (double)(void_perf_now_ns() - loading_started) / 1e9);
            loading_started = 0;
        }
        if (scene == 0 || scene == 5) loading_started = 0;
        if (menu_debug) {
            char cwd[1024]; void_cwd_get(cwd, sizeof cwd);
            void_log("[ui] scene=%d cwd=%s", scene, cwd);
        }
        previous_scene = scene;
    }
    static uint32_t logged_ui;
    uint32_t ui = MEM32(0x869418u), widgets = crashday_ui_container();
    uint32_t page = widgets ? MEM32(widgets + 0x34) ^ MEM32(ui) : 0;
    if (menu_debug && page != logged_ui && widgets) {
        logged_ui = page;
        void_log("[ui] page %08X scene=%d progress=%u relative=%u", ui, scene, MEM8(0x855096u), MEM32(0x926A30u));
        uint32_t count = (uint16_t)MEM16(widgets + 0x30);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t w = MEM32(MEM32(widgets + 0x34) + i * 4);
            if (!void_vm_readable(w, 0x1A4)) continue;
            uint32_t length = MEM32(w + 0x30), name = length < 16 ? w + 0x20 : MEM32(w + 0x20);
            if (length > 127 || !void_vm_readable(name, length + 1) || MEM8(name + length)) continue;
            void_log("[ui] %08X %08X %.1f %.1f %.1f %.1f %u/%u %s", w, MEM32(w),
                MEMF(w+0x78), MEMF(w+0x7C), MEMF(w+0x80), MEMF(w+0x84), MEM8(w+0x74), MEM8(w+0x75), (char *)GPTR(name));
        }
    }
    void_machine_leave();
    return scene;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeRaceCountdown(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    if (!game_started) return JNI_FALSE;
    void_machine_enter();
    uint32_t session = MEM32(0x8692E8u);
    int countdown = 0;
    if (session && void_vm_readable(session, 0xB8) && MEM8(session + 0xB0) != 4) {
        // Original countdown HUD at 0x005B03F2 uses the race clock's final three negative seconds.
        float clock = MEMF(session + 0xB4);
        countdown = isfinite(clock) && clock > -3.f && clock < 0.f;
    }
    void_machine_leave();
    return countdown ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL Java_org_painkiller_port_GameActivity_nativeUiFrame(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    if (!game_started) return 0;
    void_machine_enter();
    extern uint32_t void_input_frame(void);
    jlong frame = void_input_frame();
    void_machine_leave();
    return frame;
}

/* The three stock editable menu widgets share MenuItemTextEdit's edit flag
 * and handlers. NumEdit additionally filters and finalizes numeric values. */
enum {
    PK_TEXT_VTABLE = 0x102AED78u,
    PK_PASSWORD_VTABLE = 0x102AEDC0u,
    PK_NUMBER_VTABLE = 0x102AEE08u,
    PK_TEXT_EDIT_FLAG = 0x134u,
    PK_ON_PRINTABLE = 0x10089330u,
    PK_ON_BACKSPACE = 0x10088EB0u,
    PK_ON_DELETE = 0x10089150u,
    PK_ON_ENTER = 0x10088720u,
    PK_NUMBER_SEND_EVENT = 0x10089890u
};

static int pk_pin8(uint32_t va, const uint8_t expect[8])
{
    if (!void_dispatch_find(va) || !void_vm_readable(va, 8)) return 0;
    for (int i = 0; i < 8; ++i) if (MEM8(va + (uint32_t)i) != expect[i]) return 0;
    return 1;
}

/* The scroll bar of the open page (the key binding lists), 0 without one. */
enum { PK_SCROLLER_VTABLE = 0x102AEC30u, PK_SCROLLER_VISIBLE = 137u, PK_SCROLLER_MIN = 308u,
       PK_SCROLLER_MAX = 312u, PK_SCROLLER_VALUE = 316u };
static uint32_t pk_scroller_found;  /* by pk_menu_text_edit's walk */
static int pk_menu_scroller;        /* a page with a scroll bar is open */
static int pk_menu_scroll_rows;     /* rows asked by the gamepad, down is positive */

static void pk_menu_scroll_drain(int menu)
{
    uint32_t bar = menu ? pk_scroller_found : 0;
    __atomic_store_n(&pk_menu_scroller, bar != 0, __ATOMIC_RELEASE);
    int rows = __atomic_exchange_n(&pk_menu_scroll_rows, 0, __ATOMIC_ACQ_REL);
    if (!bar || !rows) return;
    int low = (int)MEM32(bar + PK_SCROLLER_MIN), high = (int)MEM32(bar + PK_SCROLLER_MAX);
    int value = (int)MEM32(bar + PK_SCROLLER_VALUE) + rows;
    if (value > high) value = high;
    if (value < low) value = low;
    MEM32(bar + PK_SCROLLER_VALUE) = (uint32_t)value;
}

static uint32_t pk_menu_text_edit(void)
{
    pk_scroller_found = 0;
    if (!void_vm_readable(0x14FEBE68u, 4)) return 0;
    uint32_t engine = MEM32(0x14FEBE68u);
    if (!engine || !void_vm_readable(engine + 0xF0u, 4)) return 0;
    uint32_t system = MEM32(engine + 0xF0u);
    if (!system || !void_vm_readable(system + 0x5D6BD4u, 4)) return 0;
    uint32_t screen = MEM32(system + 0x5D6BD4u);
    if (!screen || !void_vm_readable(screen, 8)) return 0;
    uint32_t items = MEM32(screen);
    uint32_t count = MEM32(screen + 4);
    if (!items || count == 0 || count > 4096 || !void_vm_readable(items, count * 4u)) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t item = MEM32(items + i * 4u);
        if (!item || !void_vm_readable(item, PK_TEXT_EDIT_FLAG + 1u)) continue;
        uint32_t vtable = MEM32(item);
        if (vtable == PK_SCROLLER_VTABLE && void_vm_readable(item, PK_SCROLLER_VALUE + 4u) && MEM8(item + PK_SCROLLER_VISIBLE))
            pk_scroller_found = item;
        if ((vtable == PK_TEXT_VTABLE || vtable == PK_PASSWORD_VTABLE ||
             vtable == PK_NUMBER_VTABLE) && MEM8(item + PK_TEXT_EDIT_FLAG)) return item;
    }
    return 0;
}

static pthread_mutex_t pk_text_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct { uint32_t item, codepoint; } pk_text_event;
static pk_text_event pk_text_q[64];
static int pk_text_head, pk_text_tail;
static uint64_t pk_text_target;
static int pk_menu_key_capture;
int pk_pad_page;    /* the Gamepad page is open (pk_port.c) */

/* A row of the key binding list (MenuItemTypes.ControlCfg, vtable 102B2098): +428 is 1 or 2 while
 * its first or second cell waits for a key. */
enum { PK_KEY_LIST_EVENT = 0x100678B0u, PK_KEY_LIST_VTABLE = 0x102B2098u, PK_KEY_LIST_WAIT = 428u,
       PK_PAD_KEY = 0xC3u };
static uint32_t pk_key_list;        /* game thread */
static void_fn pk_key_list_original;
static uint32_t pk_pad_key;         /* a pad button for the waiting cell: DirectInput has no such key */

static int pk_key_list_waits(void)
{
    uint32_t item = pk_key_list;
    if (!item || !void_vm_readable(item, PK_KEY_LIST_WAIT + 4u) || MEM32(item) != PK_KEY_LIST_VTABLE) return 0;
    uint32_t cell = MEM32(item + PK_KEY_LIST_WAIT);
    return cell == 1 || cell == 2;
}

/* thiscall (event, key, data); event 2 = pressed. On the Gamepad page only pad buttons are stored:
 * a click marks the cell under it anew (or none) instead of becoming "Left Mouse Button". */
static void pk_key_list_event(void)
{
    uint32_t item = g_ecx, key = MEM32(g_esp + 8);
    if (__atomic_load_n(&pk_pad_page, __ATOMIC_ACQUIRE) && MEM32(item + PK_KEY_LIST_WAIT)) {
        if (key == 1) {
            if (MEM32(g_esp + 4) == 2) MEM32(item + PK_KEY_LIST_WAIT) = 0;
        } else if (key != 27 && (key < PK_PAD_KEY || key > PK_PAD_KEY + 15u)) {
            MEM32(g_esp + 4) = 0;
            MEM32(g_esp + 8) = 0;
        }
    }
    pk_key_list_original();
    /* Every row is a widget of its own and gets each event: keep the one that waits. */
    uint32_t cell = MEM32(item + PK_KEY_LIST_WAIT);
    if (cell) pk_key_list = item;
    else if (pk_key_list == item) pk_key_list = 0;
}

static void pk_text_enqueue(uint32_t codepoint)
{
    uint32_t item = (uint32_t)__atomic_load_n(&pk_text_target, __ATOMIC_ACQUIRE);
    if (!item) return;
    pthread_mutex_lock(&pk_text_lock);
    int next = (pk_text_tail + 1) & 63;
    if (next != pk_text_head) {
        pk_text_q[pk_text_tail] = (pk_text_event){item, codepoint};
        pk_text_tail = next;
    }
    pthread_mutex_unlock(&pk_text_lock);
}

static void pk_editor_call(uint32_t va, uint32_t item, int nargs, const uint32_t *args)
{
    void_regs regs;
    void_regs_save(&regs);
    void_call_guest_this(va, item, nargs, args);
    void_regs_load(&regs);
}

/* The gamepad's buttons as keys of the engine's input system (GEngine +0xE0), so its key
 * binding widget can show and store them: PhysicalInput.PAD_KEY + bit. The names by code are
 * arrays of String {text, size, capacity}: the shown ones, then the English ones that Cfg keeps
 * (PortMenu.padButtons in Port.lua). */
static void pk_pad_names(void)
{
    enum { PAD_KEY = PK_PAD_KEY, SHOWN = 1027, ENGLISH = 1795, STRING_CTOR = 0x1000D1D0 };
    static const char *const names[16][2] = {{"A", "PadA"}, {"B", "PadB"}, {"X", "PadX"}, {"Y", "PadY"},
        {"LB", "PadLB"}, {"RB", "PadRB"}, {"LT", "PadLT"}, {"RT", "PadRT"}, {"Back", "PadBack"},
        {"Start", "PadStart"}, {"L3", "PadL3"}, {"R3", "PadR3"}, {"D-pad Up", "PadUp"},
        {"D-pad Down", "PadDown"}, {"D-pad Left", "PadLeft"}, {"D-pad Right", "PadRight"}};
    static uint32_t named, marker;
    if (!void_vm_readable(0x14FEBE68u, 4)) return;
    uint32_t engine = MEM32(0x14FEBE68u);
    if (!engine || !void_vm_readable(engine + 0xE0u, 4)) return;
    uint32_t input = MEM32(engine + 0xE0u);
    if (!input || !void_vm_readable(input + 4u * (ENGLISH + 3 * 256) - 4u, 4)) return;
    uint32_t last = input + 4u * (ENGLISH + 3 * (PAD_KEY + 15));
    if (input == named && MEM32(last) == marker) return;
    for (uint32_t i = 0; i < 16; ++i) {
        for (uint32_t j = 0; j < 2; ++j) {
            uint32_t text = void_gstrdup(names[i][j]);
            pk_editor_call(STRING_CTOR, input + 4u * ((j ? ENGLISH : SHOWN) + 3 * (PAD_KEY + i)), 1, &text);
        }
    }
    named = input;
    marker = MEM32(last);
    if (!pk_key_list_original) {
        pk_key_list_original = void_dispatch_find(PK_KEY_LIST_EVENT);
        if (pk_key_list_original) void_dispatch_add(PK_KEY_LIST_EVENT, pk_key_list_event);
    }
    void_log("[pad] 16 buttons named for the key binding page");
}

/* Drained on the game thread from the message pump, where the guest stack is live. */
void pk_text_drain(void)
{
    extern int pk_port_state(void);
    int menu = game_started && (pk_port_state() & 1);
    if (menu) pk_pad_names();
    uint32_t item = menu ? pk_menu_text_edit() : 0;
    pk_menu_scroll_drain(menu);
    /* The stock single key widget sets this byte while waiting for a key; the list has its own state. */
    int listing = menu && pk_key_list_waits();
    int capturing = listing || (menu && void_vm_readable(0x103E9D88u, 1) && MEM8(0x103E9D88u));
    uint32_t pad_key = __atomic_exchange_n(&pk_pad_key, 0, __ATOMIC_ACQ_REL);
    if (pad_key && listing && __atomic_load_n(&pk_pad_page, __ATOMIC_ACQUIRE)) {
        const uint32_t args[3] = {2, pad_key, 0};
        pk_editor_call(PK_KEY_LIST_EVENT, pk_key_list, 3, args);
        capturing = pk_key_list_waits();
        void_log("[pad] button %u bound on the key page", pad_key - PK_PAD_KEY);
    }
    __atomic_store_n(&pk_menu_key_capture, item != 0 || capturing, __ATOMIC_RELEASE);
    uint32_t vtable = item ? MEM32(item) : 0;
    uint32_t kind = vtable == PK_PASSWORD_VTABLE ? 2 : vtable == PK_NUMBER_VTABLE ? 3 : 1;
    uint64_t target = item ? ((uint64_t)kind << 32) | item : 0;
    __atomic_store_n(&pk_text_target, target, __ATOMIC_RELEASE);
    pk_text_event batch[64];
    int count = 0;
    pthread_mutex_lock(&pk_text_lock);
    while (pk_text_head != pk_text_tail && count < 64) {
        batch[count++] = pk_text_q[pk_text_head];
        pk_text_head = (pk_text_head + 1) & 63;
    }
    pthread_mutex_unlock(&pk_text_lock);
    if (!count || !item) return;
    static const uint8_t pin_print[8] = {0x6A, 0xFF, 0x68, 0xC6, 0x2B, 0x2A, 0x10, 0x64};
    static const uint8_t pin_bs[8] = {0x64, 0xA1, 0x00, 0x00, 0x00, 0x00, 0x6A, 0xFF};
    static const uint8_t pin_enter[8] = {0x6A, 0xFF, 0x68, 0x96, 0x2A, 0x2A, 0x10, 0x64};
    for (int i = 0; i < count; ++i) {
        if (batch[i].item != item) continue;
        uint32_t codepoint = batch[i].codepoint;
        int action = pk_text_action(codepoint);
        if (action == PK_TEXT_CHAR) {
            int byte = pk_text_byte(codepoint);
            if (byte < 0 || !pk_pin8(PK_ON_PRINTABLE, pin_print)) continue;
            if (kind == 3 && (byte < '0' || byte > '9')) continue;
            uint32_t args[2] = {(uint32_t)byte, kind == 3};
            pk_editor_call(PK_ON_PRINTABLE, item, 2, args);
        } else if (action == PK_TEXT_BACKSPACE) {
            if (!pk_pin8(PK_ON_BACKSPACE, pin_bs)) continue;
            pk_editor_call(PK_ON_BACKSPACE, item, 0, NULL);
        } else if (action == PK_TEXT_DELETE) {
            if (!pk_pin8(PK_ON_DELETE, pin_bs)) continue;
            pk_editor_call(PK_ON_DELETE, item, 0, NULL);
        } else if (action == PK_TEXT_ENTER) {
            if (kind == 3 && void_dispatch_find(PK_NUMBER_SEND_EVENT)) {
                const uint32_t args[] = {1, 13, 0};
                pk_editor_call(PK_NUMBER_SEND_EVENT, item, 3, args);
            } else if (pk_pin8(PK_ON_ENTER, pin_enter)) {
                pk_editor_call(PK_ON_ENTER, item, 0, NULL);
            }
            break;
        }
    }
}

JNIEXPORT jlong JNICALL Java_org_painkiller_port_GameActivity_nativeTextEditorTarget(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    return (jlong)__atomic_load_n(&pk_text_target, __ATOMIC_ACQUIRE);
}

/* Scrolls the open page's list by rows; false when the page has no scroll bar. */
JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeListScroll(JNIEnv *env, jclass type, jint rows)
{
    (void)env;
    (void)type;
    if (!__atomic_load_n(&pk_menu_scroller, __ATOMIC_ACQUIRE)) return JNI_FALSE;
    if (rows) __atomic_fetch_add(&pk_menu_scroll_rows, rows, __ATOMIC_ACQ_REL);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeMenuKeyCapture(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    return __atomic_load_n(&pk_menu_key_capture, __ATOMIC_ACQUIRE) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeTextEditorClose(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    pk_text_enqueue(13u);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeKey(JNIEnv *env, jclass type, jint vk, jboolean down)
{
    (void)env;
    (void)type;
    if (vk >= (jint)PK_PAD_KEY && vk < (jint)PK_PAD_KEY + 16) {
        if (down) __atomic_store_n(&pk_pad_key, (uint32_t)vk, __ATOMIC_RELEASE);
        return;
    }
    if (vk > 0 && vk < 256) void_input_key((uint32_t)vk, down);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeText(JNIEnv *env, jclass type, jstring text)
{
    (void)type;
    if (!text) return;
    jsize length = (*env)->GetStringLength(env, text);
    if (length < 0 || length > 256) return;
    uint16_t units[256];
    (*env)->GetStringRegion(env, text, 0, length, (jchar *)units);
    if ((*env)->ExceptionCheck(env)) return;
    for (jsize i = 0; i < length;) {
        uint32_t cp = units[i++];
        if (cp >= 0xD800u && cp <= 0xDBFFu && i < length) {
            uint32_t low = units[i];
            if (low >= 0xDC00u && low <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                ++i;
            }
        }
        pk_text_enqueue(cp);
    }
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeDelete(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    pk_text_enqueue(8u);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeButton(JNIEnv *env, jclass type, jboolean down)
{
    (void)env;
    (void)type;
    void_input_mouse_button(0, down);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeRightButton(JNIEnv *env, jclass type, jboolean down)
{
    (void)env;
    (void)type;
    void_input_mouse_button(1, down);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeMouseButton(JNIEnv *env, jclass type, jint button, jboolean down)
{
    (void)env; (void)type;
    if (button >= 0 && button < 5) void_input_mouse_button(button, down);
}

/* A physical mouse under pointer capture (PhysicalInput.java): counts as the device reports
 * them, the DirectInput relative axes the engine's MouseTick turns into the camera with the
 * game's own sensitivity. Fractions (high-resolution mice) carry to the next event. */
static float mouse_rest_x, mouse_rest_y;
JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeMouseMove(JNIEnv *env, jclass type, jfloat dx, jfloat dy)
{
    (void)env; (void)type;
    if (!isfinite(dx) || !isfinite(dy) || fabsf(dx) > 65536 || fabsf(dy) > 65536) return;
    float fx = dx + mouse_rest_x, fy = dy + mouse_rest_y;
    int ix = (int)fx, iy = (int)fy;
    mouse_rest_x = fx - (float)ix;
    mouse_rest_y = fy - (float)iy;
    if (ix || iy) void_input_mouse_move(ix, iy);
}

/* Wheel detents of a physical mouse: WHEEL_DELTA (120) each, as Windows reports them. */
static float wheel_rest;
JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeMouseWheel(JNIEnv *env, jclass type, jfloat detents)
{
    (void)env; (void)type;
    if (!isfinite(detents) || fabsf(detents) > 64) return;
    float f = detents * 120.0f + wheel_rest;
    int delta = (int)f;
    wheel_rest = f - (float)delta;
    if (delta) void_input_mouse_wheel(delta);
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativeProfileHit(JNIEnv *env, jclass type, jfloat x, jfloat y)
{
    (void)env; (void)type;
    if (!game_started || !isfinite(x) || !isfinite(y) || x < 0 || x > 1 || y < 0 || y > 1) return JNI_FALSE;
    void_machine_enter();
    uint32_t renderer = MEM32(0x870260u);
    float width = renderer && void_vm_readable(renderer + 0xE4, 4) ? 640 * MEMF(renderer + 0xE4) : 0;
    /* Include the name next to MainMenu.cpp's small avatar, with touch padding. */
    int hit = crashday_ui_scene(NULL) == 0 && isfinite(width) && width >= 640 &&
        x * width >= width - 200 && x * width <= width - 4 && y * 480 >= 12 && y * 480 <= 60;
    void_machine_leave();
    return hit ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jbyteArray JNICALL Java_org_painkiller_port_GameActivity_nativePlayerNameGet(JNIEnv *env, jclass type)
{
    (void)type;
    extern const char *void_steam_player_name(void);
    void_machine_enter();
    const char *name = void_steam_player_name();
    jsize length = (jsize)strlen(name);
    jbyteArray result = (*env)->NewByteArray(env, length);
    if (result) (*env)->SetByteArrayRegion(env, result, 0, length, (const jbyte *)name);
    void_machine_leave();
    return result;
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativePlayerName(JNIEnv *env, jclass type, jbyteArray utf8)
{
    (void)type;
    if (!utf8) return;
    jsize length = (*env)->GetArrayLength(env, utf8);
    if (length < 0 || length > 63) return;
    char name[64] = {0};
    (*env)->GetByteArrayRegion(env, utf8, 0, length, (jbyte *)name);
    if ((*env)->ExceptionCheck(env)) return;
    for (jsize i = 0; i < length; ++i) if ((unsigned char)name[i] < 32 || name[i] == 127) return;
    extern void void_steam_player_name_set(const char *);
    if (game_started) void_machine_enter();
    void_steam_player_name_set(name);
    if (game_started) void_machine_leave();
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeCancelInput(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    void_input_cancel();
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeDrive(JNIEnv *env, jclass type,
    jfloat steer, jfloat throttle, jfloat brake)
{
    (void)env;
    (void)type;
    extern void void_input_drive(float, float, float);
    void_input_drive(steer, throttle, brake);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeDriving(JNIEnv *env, jclass type, jboolean active)
{
    (void)env;
    (void)type;
    extern void void_input_drive_active(int);
    void_input_drive_active(active);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeGamepad(JNIEnv *env, jclass type, jint mask, jboolean down)
{
    (void)env;
    (void)type;
    extern void void_input_pad_buttons(uint32_t, int);
    void_input_pad_buttons((uint32_t)mask, down);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeController(JNIEnv *env, jclass type,
    jint buttons, jfloat left_x, jfloat left_y, jfloat right_x, jfloat right_y,
    jfloat left_trigger, jfloat right_trigger)
{
    (void)env;
    (void)type;
    extern void void_input_controller(uint32_t, float, float, float, float, float, float);
    void_input_controller((uint32_t)buttons, left_x, left_y, right_x, right_y, left_trigger, right_trigger);
}

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeHorizon(JNIEnv *env, jclass type, jfloat degrees)
{
    (void)env;
    (void)type;
    extern void void_input_horizon_set(float);
    void_input_horizon_set(degrees);
}

int void_android_touch_only(void) { return touch_only; }

JNIEXPORT void JNICALL Java_org_painkiller_port_GameActivity_nativeTouchMode(JNIEnv *env, jclass type, jboolean touch)
{
    (void)env;
    (void)type;
    touch_only = touch != 0;
}

JNIEXPORT jboolean JNICALL Java_org_painkiller_port_GameActivity_nativePointer(JNIEnv *env, jclass type,
    jfloat x, jfloat y, jboolean relative)
{
    (void)env;
    (void)type;
    if (!isfinite(x) || !isfinite(y) || fabsf(x) > 4 || fabsf(y) > 4) return JNI_FALSE;
    int w, h, sw, sh;
    void_input_screen_size(&w, &h);
    if (w <= 0 || h <= 0) return JNI_FALSE;
    if (relative) {
        float dx = x * w + pointer_remainder_x, dy = y * h + pointer_remainder_y;
        int ix = (int)dx, iy = (int)dy;
        pointer_remainder_x = dx - ix;
        pointer_remainder_y = dy - iy;
        void_input_mouse_move(ix, iy);
        return JNI_TRUE;
    }
    if (!void_android_display_size(&sw, &sh)) return JNI_FALSE;
    if (touch_only && game_started) {
        void_machine_enter();
        crashday_ui_snap_pointer(&x, &y);
        void_machine_leave();
    }
    int px = 0, py = 0;
    if (!pk_pointer_client(x, y, w, h, sw, sh, &px, &py)) return JNI_FALSE;
    void_input_mouse_warp(px, py);
    return JNI_TRUE;
}
#else
double crashday_world_aspect_numerator(void) { return .85; }
uint32_t crashday_steering_bits(uint32_t car, uint32_t previous) { (void)car; return previous; }
__attribute__((weak)) void void_android_request_refresh(uint32_t rate) { (void)rate; }
__attribute__((weak)) float crashday_hud_y(float y, float offset) { (void)offset; return y; }
__attribute__((weak)) float crashday_weapon_coord(unsigned weapon, unsigned axis, float value, float origin)
{ (void)weapon; (void)axis; (void)origin; return value; }
__attribute__((weak)) void crashday_cinematic_active(int active) { (void)active; }
__attribute__((weak)) int crash_test_requested;
__attribute__((weak)) void crashday_text_editor_at_cursor(void) {}
__attribute__((weak)) void crashday_race_menu_begin(uint32_t player) { (void)player; }
__attribute__((weak)) void crashday_race_menu_end(void) {}
__attribute__((weak)) void crashday_race_menu_button(void) {}
__attribute__((weak)) void crashday_ui_prepare(void) {}
__attribute__((weak)) int crashday_ui_list_detached(uint32_t widget) { (void)widget; return 0; }
__attribute__((weak)) int void_android_menu_overlay(void) { return 0; }
__attribute__((weak)) void crashday_ui_draw_begin(uint32_t widget) { (void)widget; }
__attribute__((weak)) void crashday_ui_draw_end(void) {}
__attribute__((weak)) float crashday_ui_text_begin(unsigned kind) { (void)kind; return 1; }
__attribute__((weak)) void crashday_ui_text_end(float scale) { (void)scale; }
#endif
