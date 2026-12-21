/* The Vulkan driver of the native Vulkan backend: the system's (libvulkan.so, the Android loader)
 * or an app-local Mesa driver, as the launcher chose (port.json modes "vulkan", "turnip" and
 * "panvk"). The loader is the launcher probe's own (launcher/native/replacements/vulkan_driver.h):
 * adrenotools opens the driver in a linker namespace of its own, so the system driver stays as it
 * is and the app-local one is called directly, with its own Android WSI. The player's driver
 * (PORT_TURNIP_DRIVER / PORT_PANVK_DRIVER, a full path the launcher imported) wins over the one
 * the APK carries. An app-local driver's version is its own: a phone whose system driver offers
 * Vulkan 1.0 still runs a Turnip of Vulkan 1.3, and this file never asks the system driver first.
 *
 * pkr_vulkan.c resolves every function through the returned vkGetInstanceProcAddr and checks that
 * the device it got is the driver asked for (port_vulkan_is_turnip, PanVK's vendor and mapping).
 *
 * Mesa's variables: only what this game needs is set. <storage>/vulkan.env (beside the profile
 * folder, e.g. /sdcard/Painkiller/vulkan.env) holds NAME=VALUE lines for TU_, FD_, IR3_, PAN_,
 * PANVK_, MESA_ and VK_ variables for diagnostics. TU_DEBUG=sysmem, which The Sims 2 needs on
 * Adreno 6xx, is not set here: on an Adreno 618 this game
 * ran both modes without a device loss, and tiles were faster. */
#define VK_NO_PROTOTYPES 1
#include "pkr_internal.h"
#include "pkr_vkdriver.h"
#include "../launcher/native/replacements/vulkan_driver.h"
#include "../launcher/native/panvk_identity.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include "../host/host.h"

#define LOGVD(...) void_log("[pkr-vk] " __VA_ARGS__)

static int driver_kind = -1;
static char library_dir[700];

const char *pkr_vk_driver_name(int kind)
{
    return kind == PKR_VK_TURNIP ? "Turnip" : kind == PKR_VK_PANVK ? "PanVK" : "system";
}

/* The launcher's renderer id (PORT_RENDERER; debug.pk.renderer and PK_RENDERER for tools). */
int pkr_vk_driver_from_choice(const char *choice)
{
    if (!choice) return -1;
    if (!strcmp(choice, "vulkan")) return PKR_VK_SYSTEM;
    if (!strcmp(choice, "turnip") || !strcmp(choice, "vulkan-turnip")) return PKR_VK_TURNIP;
    if (!strcmp(choice, "panvk") || !strcmp(choice, "vulkan-panvk")) return PKR_VK_PANVK;
    return -1;
}

void pkr_vk_set_driver(int kind) { driver_kind = kind; }
int pkr_vk_driver(void) { return driver_kind < 0 ? PKR_VK_SYSTEM : driver_kind; }

/* The player's own driver for the kind; NULL for the one the APK carries. */
static const char *custom_driver(int kind)
{
    const char *path = getenv(kind == PKR_VK_PANVK ? "PORT_PANVK_DRIVER" : "PORT_TURNIP_DRIVER");
    return path && path[0] ? path : NULL;
}

int pkr_vk_custom(void) { return pkr_vk_driver() != PKR_VK_SYSTEM && custom_driver(pkr_vk_driver()) != NULL; }

/* The folder of this library: nativeLibraryDir (the manifest keeps extractNativeLibs). */
static const char *native_dir(void)
{
    if (library_dir[0]) return library_dir;
    Dl_info info;
    if (dladdr((void *)&pkr_vk_open, &info) && info.dli_fname && info.dli_fname[0] == '/') {
        snprintf(library_dir, sizeof library_dir, "%s", info.dli_fname);
        char *slash = strrchr(library_dir, '/');
        if (slash) *slash = 0;
    }
    return library_dir;
}

static int mesa_name(const char *name)
{
    static const char *const prefixes[] = { "TU_", "FD_", "IR3_", "PAN_", "PANVK_", "MESA_", "VK_" };
    for (size_t i = 0; i < sizeof prefixes / sizeof *prefixes; ++i)
        if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) return 1;
    return 0;
}

static void environment_file(const char *path)
{
    FILE *in = fopen(path, "r");
    if (!in) return;
    char line[512];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\r\n")] = 0;
        char *value = strchr(line, '=');
        if (line[0] == '#' || !value || value == line) continue;
        *value++ = 0;
        if (!mesa_name(line)) continue;
        setenv(line, value, 1);
        LOGVD("%s: %s=%s", path, line, value);
    }
    fclose(in);
}

/* PKR_A650_WORKAROUND_BEGIN */
static int a650_identity(const char *gpu, const char *soc)
{
    const char *adreno = gpu ? strstr(gpu, "Adreno") : NULL;
    const char *number = adreno ? strpbrk(adreno, "0123456789") : NULL;
    if (number) return atoi(number) == 650;
    /* Fallback for the verified SM8250 device family when KGSL sysfs is hidden. */
    return soc && strstr(soc, "SM8250") != NULL;
}

static int a650_device(void)
{
    char gpu[128] = "", soc[PROP_VALUE_MAX] = "";
    FILE *in = fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
    if (in) { (void)fgets(gpu, sizeof gpu, in); fclose(in); }
    __system_property_get("ro.soc.model", soc);
    return a650_identity(gpu, soc);
}
/* PKR_A650_WORKAROUND_END */

static void driver_environment(int kind)
{
    unsetenv("PKR_TURNIP_DRAW_ORDER");
    if (kind == PKR_VK_PANVK) {
        /* PanVK presented corrupted frames with tiled gralloc buffers on these two devices in the
         * Frostpunk and The Sims 2 ports; the condition is theirs, by device. */
        char product[PROP_VALUE_MAX] = "";
        __system_property_get("ro.product.device", product);
        if (!strcmp(product, "TB373FU") || !strcmp(product, "begonia")) {
            setenv("MESA_GRALLOC_LINEAR", "1", 0);
            LOGVD("%s: PanVK with linear gralloc buffers (MESA_GRALLOC_LINEAR=%s)", product, getenv("MESA_GRALLOC_LINEAR"));
        }
    }
    const char *cache = void_cache_dir();
    if (cache && cache[0]) {
        char folder[1100];
        snprintf(folder, sizeof folder, "%s/mesa", cache);
        mkdir(folder, 0700);
        setenv("MESA_SHADER_CACHE_DIR", folder, 0);
    }
    char base[1100];
    snprintf(base, sizeof base, "%s", void_data_dir());
    char *slash = strrchr(base, '/');
    if (slash) {
        snprintf(slash, sizeof base - (size_t)(slash - base), "/vulkan.env");
        environment_file(base);
    }
    /* A650 also reproduces this texture corruption with imported Mesa 27.
     * An explicit TU_DEBUG (including empty) or TU_DEBUG_FILE takes priority. */
    if (kind == PKR_VK_TURNIP && !getenv("TU_DEBUG") && !getenv("TU_DEBUG_FILE") && a650_device()) {
        setenv("PKR_TURNIP_DRAW_ORDER", "1", 1);
    }
}

PFN_vkGetInstanceProcAddr pkr_vk_open(int kind, char *error, size_t error_size)
{
    error[0] = 0;
    if (kind == PKR_VK_SYSTEM) {
        PFN_vkGetInstanceProcAddr get = port_open_system_vulkan();
        if (!get) snprintf(error, error_size, "libvulkan.so: %s", dlerror());
        return get;
    }
    const char *label = pkr_vk_driver_name(kind), *directory = native_dir();
    if (!directory[0]) { snprintf(error, error_size, "%s: no native library folder", label); return NULL; }
    const char *custom = custom_driver(kind);
    if (kind == PKR_VK_PANVK) {
        const char *page = port_panvk_page_size_error(custom == NULL);
        if (page) { snprintf(error, error_size, "%s", page); return NULL; }
    }
    if (custom && (custom[0] != '/' || access(custom, R_OK))) {
        snprintf(error, error_size, "%s: the imported driver %s cannot be read", label, custom);
        return NULL;
    }
    const char *driver = custom ? custom : kind == PKR_VK_PANVK ? PORT_PANVK_DRIVER : PKR_TURNIP_LIBRARY;
    driver_environment(kind);
    char detail[512] = "";
    PFN_vkGetInstanceProcAddr get = port_open_vulkan_driver(directory, driver, detail, sizeof detail);
    if (!get) { snprintf(error, error_size, "%s: %s", label, detail); return NULL; }
    LOGVD("%s driver %s (%s) through adrenotools", label, driver, custom ? "the player's" : "the APK's");
    return get;
}

/* The file of the app-local driver in use (for the mapping check). */
void pkr_vk_driver_path(int kind, char *out, size_t size)
{
    const char *custom = custom_driver(kind);
    if (custom) snprintf(out, size, "%s", custom);
    else snprintf(out, size, "%s/%s", native_dir(), kind == PKR_VK_PANVK ? PORT_PANVK_DRIVER : PKR_TURNIP_LIBRARY);
}

int pkr_vk_driver_mapped(int kind)
{
    char path[1200];
    pkr_vk_driver_path(kind, path, sizeof path);
    return port_vulkan_driver_mapped(path);
}
