/* Keep the first-person model's 4:3 framing independently of the world camera. */
#include "host.h"
#include "../render/pkr_internal.h"
#include <errno.h>
#include <math.h>

extern void sub_1013D220_lifted(void);
extern void sub_101D1A70_lifted(void);
extern void sub_10002BB0_lifted(void);
extern int pk_port_state(void);

static uint32_t weapon_model;
static int weapon_fov_degrees = 95;
static _Thread_local int posing_weapon;
static _Thread_local float weapon_clip_scale = 1.0f;

void pk_weapon_fov_set(int degrees)
{
    weapon_fov_degrees = degrees ? degrees : 95;
}

/* Identify the exact Model at the virtual transform call made by the stock
 * first-person pose binding. World models and other renders keep their FOV. */
void pk_weapon_pose(void)
{
    int previous = posing_weapon;
    posing_weapon = 1;
    sub_1013D220_lifted();
    posing_weapon = previous;
}

void pk_weapon_transform(void)
{
    uint32_t model = g_ecx;
    if (posing_weapon && model && void_vm_readable(model, 0x24) && MEM32(model + 0x20u) == 4)
        weapon_model = model;
    sub_101D1A70_lifted();
}

static uint32_t read_pointer(uint32_t address)
{
    return void_vm_readable(address, 4) ? MEM32(address) : 0;
}

static float world_fov(void)
{
    uint32_t engine = read_pointer(0x14FEBE68u);
    uint32_t system = engine ? read_pointer(engine + 0xF0u) : 0;
    uint32_t view = system ? read_pointer(system + 0x5D6BF8u) : 0;
    /* R3D.GetCameraFOV reads View.Camera.FOV at +0x1C. */
    if (view && void_vm_readable(view + 0x1Cu, 4)) {
        float degrees = MEMF(view + 0x1Cu);
        if (degrees > 0 && degrees < 180) return degrees;
    }
    return 95;
}

float pk_weapon_fov_clip_scale(void) { return weapon_clip_scale; }

void pk_weapon_draw(void)
{
    int saved_errno = errno;
    float previous = weapon_clip_scale;
    weapon_clip_scale = 1.0f;
    if (weapon_model && pkr_dev && pkr_dev->bb_width && pkr_dev->bb_height &&
        !pk_port_state() && void_vm_readable(g_esp, 12) &&
        MEM32(g_esp + 4u) == weapon_model) {
        uint32_t flags = MEM32(g_esp + 8u);
        if (!(flags & (0x20000000u | 0x10000000u | 0x0C000000u | 0x00040000u))) {
            const double half_radians = 0.008726646259971648;
            double aspect = (double)pkr_dev->bb_width / pkr_dev->bb_height;
            float current = world_fov();
            weapon_clip_scale = (float)(tan(current * half_radians) /
                (tan(weapon_fov_degrees * half_radians) * aspect * 0.75));
            static int logged_weapon;
            static int logged_world;
            if (logged_weapon != weapon_fov_degrees || logged_world != (int)current) {
                logged_weapon = weapon_fov_degrees;
                logged_world = (int)current;
                void_log("[pk_fov] world %.1f, 4:3 weapon %d, clip scope %.4f",
                    current, weapon_fov_degrees, weapon_clip_scale);
            }
        }
    }
    errno = saved_errno;
    sub_10002BB0_lifted();
    weapon_clip_scale = previous;
}
