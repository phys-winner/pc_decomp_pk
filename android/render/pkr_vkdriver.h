/* Which Vulkan driver the native Vulkan backend runs on (pkr_vkdriver.c). */
#ifndef PKR_VKDRIVER_H
#define PKR_VKDRIVER_H

#include <stddef.h>
#include <vulkan/vulkan_core.h>

enum { PKR_VK_SYSTEM = 0, PKR_VK_TURNIP = 1, PKR_VK_PANVK = 2 };
/* The Turnip build the APK carries (port.json "driver"; tools/build_apk.py packs it under this name). */
#define PKR_TURNIP_LIBRARY "libpk_turnip.so"

int pkr_vk_driver_from_choice(const char *choice);    /* -1: not a Vulkan renderer id */
void pkr_vk_set_driver(int kind);
int pkr_vk_driver(void);
int pkr_vk_custom(void);                               /* the player's imported driver is selected */
const char *pkr_vk_driver_name(int kind);
/* vkGetInstanceProcAddr of the driver, or NULL with the reason in `error`. */
PFN_vkGetInstanceProcAddr pkr_vk_open(int kind, char *error, size_t error_size);
void pkr_vk_driver_path(int kind, char *out, size_t size);
int pkr_vk_driver_mapped(int kind);

#endif
