/* Host check for the boss-health ring fit. The game calls pk_hud_fit_boss_quad
 * once the lifter inserts it; this is the same math.
 * cc -std=c11 tests/test_boss_ring.c -o build/test_boss_ring && build/test_boss_ring
 */
#ifdef PK_BOSS_RAW
#define main boss_main
#endif
#include "../android/host/hud_boss.h"

#ifdef PK_BOSS_RAW
/* Hosts without the MSVC headers: kernel32 only. A normal cc leaves this off. */
__declspec(dllimport) void *__stdcall GetStdHandle(unsigned long);
__declspec(dllimport) int __stdcall WriteFile(void *, const void *, unsigned long, unsigned long *, void *);
static void say(const char *text)
{
    unsigned long wrote, n = 0;
    while (text[n]) ++n;
    WriteFile(GetStdHandle((unsigned long)-11), text, n, &wrote, 0);
}
#else
#include <stdio.h>
static void say(const char *text) { printf("%s\n", text); }
#endif

static int failures;

static void expect(int condition, const char *name)
{
    char line[160];
    const char *prefix = condition ? "PASS " : "FAIL ";
    unsigned i = 0;
    while (*prefix && i + 2 < sizeof line) line[i++] = *prefix++;
    while (*name && i + 2 < sizeof line) line[i++] = *name++;
    line[i++] = '\n';
    line[i] = 0;
    say(line);
    if (!condition) ++failures;
}

static int near(float a, float b)
{
    float d = a - b;
    if (d < 0) d = -d;
    return d < 0.02f;
}

int main(void)
{
    float x = (512.0f - 57.0f) * (1024.0f / 1024.0f);
    float w = 114.0f;
    pk_hud_fit_boss_apply(&x, &w, 1024.0f, 768.0f);
    expect(near(x, 455.0f) && near(w, 114.0f), "4:3 reference is unchanged");

    x = 455.0f * (1920.0f / 1024.0f);
    w = 114.0f * (1920.0f / 1024.0f);
    pk_hud_fit_boss_apply(&x, &w, 1920.0f, 1080.0f);
    expect(near(w, 114.0f * (1080.0f / 768.0f)), "16:9 width uses the height scale");
    expect(near(x + w * 0.5f, 960.0f), "16:9 ring is centered on the screen");

    /* HUD size 2: the virtual ring is still centered on 512. */
    x = (512.0f - 114.0f) * (2400.0f / 1024.0f);
    w = 228.0f * (2400.0f / 1024.0f);
    pk_hud_fit_boss_apply(&x, &w, 2400.0f, 1080.0f);
    expect(near(w, 228.0f * (1080.0f / 768.0f)), "hud scale stays inside x and width");
    expect(near(x + w * 0.5f, 1200.0f), "scaled ring stays on the emblem center");

    x = 100.0f;
    w = 50.0f;
    pk_hud_fit_boss_apply(&x, &w, 768.0f, 1024.0f);
    expect(near(x, 100.0f) && near(w, 50.0f), "a taller screen is unchanged");
    pk_hud_fit_boss_apply(&x, &w, 0.0f, 1080.0f);
    expect(near(x, 100.0f) && near(w, 50.0f), "a missing width is unchanged");
    pk_hud_fit_boss_apply(0, &w, 1920.0f, 1080.0f);
    expect(near(w, 50.0f), "a missing slot is ignored");

    const float widths[] = {1024, 1920, 2400, 2560, 3840};
    const float heights[] = {768, 1080, 1080, 1080, 1080};
    const float sizes[] = {0.65f, 1.0f, 1.4f};
    for (unsigned i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        for (unsigned j = 0; j < sizeof sizes / sizeof sizes[0]; ++j) {
            float sx = widths[i] / 1024.0f, sy = heights[i] / 768.0f;
            float size = sizes[j];
            x = (512.0f - 57.0f * size) * sx;
            w = 114.0f * size * sx;
            pk_hud_fit_boss_apply(&x, &w, widths[i], heights[i]);
            expect(near(w, 114.0f * size * sy), "ring width follows height at every HUD scale");
            expect(near(x + w * 0.5f, widths[i] * 0.5f), "ring remains centered at every HUD scale");
        }
    }

    return failures ? 1 : 0;
}

#ifdef PK_BOSS_RAW
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
void boss_entry(void)
{
    ExitProcess((unsigned int)boss_main());
}
#endif
