/* Native ARM64 port of Engine.dll sub_1022E1F0 (Havok sequential-impulse
 * bytecode, 17 schemas). The lifted body stays the fallback: an empty
 * native-solver.off next to the game root, or under /sdcard/Painkiller,
 * selects it. native-zlib.off is a different switch and is not touched.
 *
 * The hot kernels are NEON float32 (vmul/vmla/vpadd). Each product-add is
 * one FMLA, which is not the x87 fstp-between-muls rounding of the lifted
 * body. The off file is the bit-exact path. Stores of velocity and of the
 * constraint error are float32, matching fstp dword.
 *
 * Guest ABI, cdecl, sole caller sub_1020BE00: four stack args, dummy return
 * popped here, eax is the jacobian of the header in front of schema 0.
 * ebx/esi/edi/ebp belong to that caller and are restored around schema 14.
 */
#include "pk_solver.h"
#include "host.h"

#include <arm_neon.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if !defined(__aarch64__)
#error "pk_solver.c is the ARM64 NEON port of sub_1022E1F0"
#endif

static uint64_t st_calls, st_rows, st_ns, st_fallbacks;

static float ld_f(const void *p)
{
    float f;
    memcpy(&f, p, 4);
    return f;
}

static uint32_t ld_u(const void *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void st_u(void *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static float sf(const uint8_t *s, int i)
{
    return ld_f(s + (unsigned)i * 4u);
}

static float *as_f(uint32_t va)
{
    return (float *)GPTR(va);
}

/* Sum of lanes 0..2. Lane 3 is the error / inverse-mass slot and is not
 * part of J·v. */
static float hsum3(float32x4_t p)
{
    p = vsetq_lane_f32(0.f, p, 3);
    float32x2_t s = vadd_f32(vget_low_f32(p), vget_high_f32(p));
    s = vpadd_f32(s, s);
    return vget_lane_f32(s, 0);
}

static float sqrt_f(float x)
{
    float32x2_t v = vdup_n_f32(x);
    v = vsqrt_f32(v);
    return vget_lane_f32(v, 0);
}

/* 12-float row: lin xyz, error, ang0 xyz, mass, ang1 xyz, mass. */
static float rel12(const float *b0, const float *b1, const float *row)
{
    float32x4_t dl = vsubq_f32(vld1q_f32(b0 + 4), vld1q_f32(b1 + 4));
    float32x4_t p = vmulq_f32(dl, vld1q_f32(row));
    p = vmlaq_f32(p, vld1q_f32(b0 + 8), vld1q_f32(row + 4));
    p = vmlaq_f32(p, vld1q_f32(b1 + 8), vld1q_f32(row + 8));
    return hsum3(p);
}

/* 8-float angular row: ang0 xyz, mass, ang1 xyz, error. */
static float rel8(const float *b0, const float *b1, const float *row)
{
    float32x4_t p = vmulq_f32(vld1q_f32(b0 + 8), vld1q_f32(row));
    p = vmlaq_f32(p, vld1q_f32(b1 + 8), vld1q_f32(row + 4));
    return hsum3(p);
}

static void apply12(float *b0, float *b1, const float *row, float imp)
{
    float s0 = imp * b0[15];
    float s1 = -(imp * b1[15]);
    float32x4_t scale = vdupq_n_f32(imp);
    vst1q_f32(b0 + 4, vmlaq_f32(vld1q_f32(b0 + 4), vld1q_f32(row), vdupq_n_f32(s0)));
    vst1q_f32(b1 + 4, vmlaq_f32(vld1q_f32(b1 + 4), vld1q_f32(row), vdupq_n_f32(s1)));
    vst1q_f32(b0 + 8, vmlaq_f32(vld1q_f32(b0 + 8),
        vmulq_f32(vld1q_f32(b0 + 12), vld1q_f32(row + 4)), scale));
    vst1q_f32(b1 + 8, vmlaq_f32(vld1q_f32(b1 + 8),
        vmulq_f32(vld1q_f32(b1 + 12), vld1q_f32(row + 8)), scale));
}

static void apply8(float *b0, float *b1, const float *row, float imp)
{
    float32x4_t scale = vdupq_n_f32(imp);
    vst1q_f32(b0 + 8, vmlaq_f32(vld1q_f32(b0 + 8),
        vmulq_f32(vld1q_f32(b0 + 12), vld1q_f32(row)), scale));
    vst1q_f32(b1 + 8, vmlaq_f32(vld1q_f32(b1 + 8),
        vmulq_f32(vld1q_f32(b1 + 12), vld1q_f32(row + 4)), scale));
}

static void rhs12(float *b0, float *b1, float *row)
{
    row[3] -= rel12(b0, b1, row);
}

static void rhs8(float *b0, float *b1, float *row)
{
    row[7] -= rel8(b0, b1, row);
}

static int fixed_size(unsigned op)
{
    switch (op) {
    case 2: return 4;
    case 3: return 8;
    case 4: return 20;
    case 5: return 20;
    case 6: return 8;
    case 7: return 20;
    case 8: return 24;
    case 9: return 8;
    case 10: return 16;
    case 11: return 12;
    case 12: return 4;
    case 13: return 4;
    case 15: return 12;
    case 16: return 4;
    default: return 0;
    }
}

/* Walk one iteration of the schema stream. NULL means the native body can
 * run it; anything else is a reason to keep the lifted function. */
static const char *scan_stream(uint8_t *a2)
{
    uint8_t *s = a2 + 24;
    for (int steps = 0; steps < 1000000; ++steps) {
        unsigned op = *s;
        if (op == 0) return 0;
        if (op == 1) {
            s += 24;
            continue;
        }
        if (op > 16) return "opcode";
        if (s[2] > 6) return "nested";
        int n = op == 14 ? (int)s[1] : fixed_size(op);
        if (n <= 0) return "size";
        s += n;
    }
    return "runaway";
}

static void load_header(uint8_t *s, float **b0, float **b1, float **jac)
{
    *jac = as_f(ld_u(s + 4));
    *b0 = as_f(ld_u(s + 12));
    *b1 = as_f(ld_u(s + 16));
}

static void accum_bodies(uint8_t *a3, int iter)
{
    uint8_t *p = a3;
    for (int n = 0; n < 8192; ++n) {
        uint8_t t = *p;
        if (t == 3) return;
        if (t != 2) return;
        float *f = (float *)p;
        if (iter == 0) {
            memcpy(f + 16, f + 4, 8 * sizeof(float));
        } else {
            for (int i = 0; i < 8; ++i)
                f[16 + i] = (float)((double)f[16 + i] + (double)f[4 + i]);
        }
        p += 128;
        RECOMP_BACKEDGE();
    }
}

static void rhs_pass(uint8_t *a2)
{
    uint8_t *s = a2;
    float *b0, *b1, *jac;
    int guard = 0;
header:
    if (++guard > 1000000) return;
    load_header(s, &b0, &b1, &jac);
    s += 24;
dispatch:
    if (++guard > 1000000) return;
    switch (s[2]) {
    case 0:
        return;
    case 1:
        goto header;
    case 2: {
        unsigned n = s[1];
        if (!n) return;
        s += n;
        goto dispatch;
    }
    case 3:
        while (s[2] == 3) {
            rhs12(b0, b1, jac);
            jac += 12;
            unsigned n = s[1];
            if (!n) return;
            s += n;
            RECOMP_BACKEDGE();
            if (++guard > 1000000) return;
        }
        goto dispatch;
    case 4:
        while (s[2] == 4) {
            rhs8(b0, b1, jac);
            jac += 8;
            unsigned n = s[1];
            if (!n) return;
            s += n;
            RECOMP_BACKEDGE();
            if (++guard > 1000000) return;
        }
        goto dispatch;
    case 5:
        while (s[2] == 5) {
            rhs12(b0, b1, jac);
            rhs12(b0, b1, jac + 12);
            jac += 24;
            unsigned n = s[1];
            if (!n) return;
            s += n;
            RECOMP_BACKEDGE();
            if (++guard > 1000000) return;
        }
        goto dispatch;
    case 6: {
        rhs12(b0, b1, jac);
        rhs12(b0, b1, jac + 12);
        rhs8(b0, b1, jac + 24);
        unsigned n = s[1];
        if (!n) return;
        unsigned next = s[n];
        s += n;
        if (next == 1) goto header;
        goto dispatch;
    }
    default:
        return;
    }
}

/* Two coupled 12-float rows. Schema float +4 is the off-diagonal. */
static void solve_pair(float *b0, float *b1, float *row, float off, float tau, float damp, float *acc)
{
    float e0 = row[3] * tau - rel12(b0, b1, row) * damp;
    float e1 = row[15] * tau - rel12(b0, b1, row + 12) * damp;
    float p0 = e1 * off + e0 * row[11];
    float p1 = e1 * row[23] + e0 * off;
    if (!(p0 > 0.f)) {
        float q1 = e1 * row[19];
        if (!(q1 > 0.f)) {
            float q0 = e0 * row[7];
            if (q0 > 0.f) { apply12(b0, b1, row, q0); acc[0] += q0; }
        } else {
            apply12(b0, b1, row + 12, q1);
            acc[1] += q1;
        }
    } else if (!(p1 > 0.f)) {
        float q1 = e1 * row[19];
        if (!(q1 > 0.f)) {
            float q0 = e0 * row[7];
            if (q0 > 0.f) { apply12(b0, b1, row, q0); acc[0] += q0; }
        } else {
            apply12(b0, b1, row + 12, q1);
            acc[1] += q1;
        }
    } else {
        apply12(b0, b1, row, p0);
        acc[0] += p0;
        apply12(b0, b1, row + 12, p1);
        acc[1] += p1;
    }
}

static void clamp_scale(float *imp, float *integrated, float hi, float lo)
{
    if (*imp > hi) {
        float k = hi / *imp;
        *imp *= k;
        *integrated *= k;
    } else if (*imp < lo) {
        float k = lo / *imp;
        *imp *= k;
        *integrated *= k;
    }
}

static void clamp_abs(float *imp, float *slot, float lim)
{
    float a = fabsf(*imp);
    if (a > lim) {
        float k = lim / a;
        *imp *= k;
        *slot *= k;
    }
}

static void guest_schema14(uint32_t fn, uint32_t jac, uint32_t arg1,
                            uint32_t b0, uint32_t b1)
{
    uint32_t saved_esp = g_esp;
    uint32_t saved_eax = g_eax, saved_ecx = g_ecx, saved_edx = g_edx;
    uint32_t saved_ebx = g_ebx, saved_esi = g_esi, saved_edi = g_edi, saved_ebp = g_ebp;
    g_ebx = jac;
    g_esi = b0;
    g_edi = b1;
    g_esp = saved_esp - 12;
    st_u(GPTR(g_esp), 0xDEAD0000u);
    st_u(GPTR(g_esp + 4), jac);
    st_u(GPTR(g_esp + 8), arg1);
    void_resolve(fn)();
    g_esp = saved_esp;
    g_eax = saved_eax;
    g_ecx = saved_ecx;
    g_edx = saved_edx;
    g_ebx = saved_ebx;
    g_esi = saved_esi;
    g_edi = saved_edi;
    g_ebp = saved_ebp;
}

static float tau_of(uint8_t *a1) { return ld_f(a1 + 4); }
static float damp_of(uint8_t *a1) { return ld_f(a1 + 8); }
static float tau2_of(uint8_t *a1) { return ld_f(a1 + 12); }

static void solve_schemas(uint8_t *a1, uint8_t *a2, uint8_t *a3, float *a4, int iters)
{
    int iter = 0;
restart:
    {
        float *acc = a4;
        float *b0, *b1, *jac;
        uint8_t *s = a2;
        uint32_t save_tau = ld_u(a1 + 4);
        uint32_t save_damp = ld_u(a1 + 8);
        load_header(s, &b0, &b1, &jac);
        s += 24;
        for (int guard = 0; guard < 1000000; ++guard) {
            unsigned op = *s;
            float tau = tau_of(a1);
            float damp = damp_of(a1);
            float tau2 = tau2_of(a1);
            RECOMP_BACKEDGE();
            switch (op) {
            case 0:
                accum_bodies(a3, iter);
                rhs_pass(a2);
                if (++iter < iters) goto restart;
                return;
            case 1:
                save_tau = ld_u(a1 + 4);
                save_damp = ld_u(a1 + 8);
                load_header(s, &b0, &b1, &jac);
                s += 24;
                break;
            case 2:
                while (*s == 2) {
                    float e = jac[3] * tau_of(a1) - rel12(b0, b1, jac) * damp_of(a1);
                    if (e > 0.f) {
                        float imp = e * jac[7];
                        apply12(b0, b1, jac, imp);
                        *acc += imp;
                    }
                    jac += 12;
                    ++acc;
                    s += 4;
                    ++st_rows;
                    RECOMP_BACKEDGE();
                }
                break;
            case 3:
                while (*s == 3) {
                    solve_pair(b0, b1, jac, sf(s, 1), tau_of(a1), damp_of(a1), acc);
                    jac += 24;
                    acc += 2;
                    s += 8;
                    st_rows += 2;
                    RECOMP_BACKEDGE();
                }
                break;
            case 4: {
                float integrated = sf(s, 3) + jac[7];
                float imp = (integrated * tau - rel8(b0, b1, jac) * damp) * jac[3];
                clamp_scale(&imp, &integrated, sf(s, 1), sf(s, 2));
                jac[7] = integrated;
                apply8(b0, b1, jac, imp);
                *acc += imp;
                jac += 8;
                ++acc;
                s += 20;
                ++st_rows;
                break;
            }
            case 5: {
                float integrated = sf(s, 3) + jac[3];
                float imp = (integrated * tau - rel12(b0, b1, jac) * damp) * jac[7];
                clamp_scale(&imp, &integrated, sf(s, 1), sf(s, 2));
                jac[3] = integrated;
                apply12(b0, b1, jac, imp);
                *acc += imp;
                jac += 12;
                ++acc;
                s += 20;
                ++st_rows;
                break;
            }
            case 6: {
                float imp = (jac[3] * tau2 - rel12(b0, b1, jac) * damp) * jac[7];
                clamp_abs(&imp, &jac[3], sf(s, 1));
                apply12(b0, b1, jac, imp);
                *acc += imp;
                jac += 12;
                ++acc;
                s += 8;
                ++st_rows;
                break;
            }
            case 7: {
                float e0 = jac[3] * tau2 - rel12(b0, b1, jac) * damp;
                float e1 = jac[15] * tau2 - rel12(b0, b1, jac + 12) * damp;
                float off = sf(s, 2);
                float i0 = e0 * jac[11] + e1 * off;
                float i1 = e1 * jac[23] + e0 * off;
                float lim = sf(s, 3);
                float mag = i0 * i0 + i1 * i1;
                float lim2 = lim * lim;
                if (mag > lim2) {
                    float k = sqrt_f(lim2 / mag);
                    i0 *= k;
                    i1 *= k;
                    jac[3] *= k;
                    jac[15] *= k;
                }
                apply12(b0, b1, jac, i0);
                apply12(b0, b1, jac + 12, i1);
                acc[0] += i0;
                acc[1] += i1;
                jac += 24;
                acc += 2;
                s += 20;
                st_rows += 2;
                break;
            }
            case 8: {
                float e0 = jac[3] * tau2 - rel12(b0, b1, jac) * damp;
                float e1 = jac[15] * tau2 - rel12(b0, b1, jac + 12) * damp;
                float i2 = (jac[31] * tau2 - rel8(b0, b1, jac + 24) * damp) * jac[27];
                float off = sf(s, 2);
                float i0 = e0 * jac[11] + e1 * off;
                float i1 = e1 * jac[23] + e0 * off;
                float lim = sf(s, 3);
                float mag = i0 * i0 + i1 * i1 + i2 * i2;
                if (mag > lim * lim) {
                    float k = lim / sqrt_f(mag);
                    i0 *= k;
                    i1 *= k;
                    i2 *= k;
                    jac[3] *= k;
                    jac[15] *= k;
                    jac[31] *= k;
                }
                i2 *= sf(s, 5);
                apply12(b0, b1, jac, i0);
                apply12(b0, b1, jac + 12, i1);
                apply8(b0, b1, jac + 24, i2);
                acc[0] += i0;
                acc[1] += i1;
                acc[2] += i2;
                jac += 32;
                acc += 3;
                s += 24;
                st_rows += 3;
                break;
            }
            case 9: {
                float imp = (jac[7] * tau2 - rel8(b0, b1, jac) * damp) * jac[3];
                clamp_abs(&imp, &jac[7], sf(s, 1));
                apply8(b0, b1, jac, imp);
                *acc += imp;
                jac += 8;
                ++acc;
                s += 8;
                ++st_rows;
                break;
            }
            case 10: {
                float rel = rel8(b0, b1, jac) * damp;
                float scale = sf(s, 3);
                float hi = (jac[7] - sf(s, 1)) * scale - rel;
                if (hi > 0.f) {
                    float imp = hi * jac[3];
                    apply8(b0, b1, jac, imp);
                    *acc += imp;
                }
                float lo = (jac[7] - sf(s, 2)) * scale - rel;
                if (lo < 0.f) {
                    float imp = lo * jac[3];
                    apply8(b0, b1, jac, imp);
                    *acc += imp;
                }
                jac += 8;
                ++acc;
                s += 16;
                ++st_rows;
                break;
            }
            case 11: {
                float rel = rel12(b0, b1, jac) * damp;
                float hi = (jac[3] - sf(s, 1)) * tau - rel;
                if (hi > 0.f) {
                    float imp = hi * jac[7];
                    apply12(b0, b1, jac, imp);
                    *acc += imp;
                }
                float lo = (jac[3] - sf(s, 2)) * tau - rel;
                if (lo < 0.f) {
                    float imp = lo * jac[7];
                    apply12(b0, b1, jac, imp);
                    *acc += imp;
                }
                jac += 12;
                ++acc;
                s += 12;
                ++st_rows;
                break;
            }
            case 12: {
                float imp = (jac[7] * tau - rel8(b0, b1, jac) * damp) * jac[3];
                apply8(b0, b1, jac, imp);
                *acc += imp;
                jac += 8;
                ++acc;
                s += 4;
                ++st_rows;
                break;
            }
            case 13: {
                float imp = (jac[3] * tau - rel12(b0, b1, jac) * damp) * jac[7];
                apply12(b0, b1, jac, imp);
                *acc += imp;
                jac += 12;
                ++acc;
                s += 4;
                ++st_rows;
                break;
            }
            case 14: {
                uint32_t fn = ld_u(s + 4);
                uint32_t arg1 = (uint32_t)(GVA(s) + 8u);
                unsigned n = s[1];
                guest_schema14(fn, (uint32_t)GVA(jac), arg1,
                    (uint32_t)GVA(b0), (uint32_t)GVA(b1));
                if (!n) return;
                s += n;
                break;
            }
            case 15:
                save_tau = ld_u(a1 + 4);
                save_damp = ld_u(a1 + 8);
                st_u(a1 + 4, ld_u(s + 4));
                st_u(a1 + 8, ld_u(s + 8));
                s += 12;
                break;
            case 16:
                st_u(a1 + 4, save_tau);
                st_u(a1 + 8, save_damp);
                s += 4;
                break;
            default:
                return;
            }
            if ((op == 4 || op == 5 || op == 6 || op == 9 || op == 10 ||
                 op == 11 || op == 12 || op == 13) && *s == op) {
                /* The switch advanced one schema. The original loops while
                 * the next byte is the same opcode. Step back into it. */
                continue;
            }
        }
    }
}

/* The trailing pass writes the accumulated impulse and a scaled jacobian
 * component back to the constraint runtime. eax on return is the jacobian
 * of the header immediately before schema 0. */
static uint32_t export_pass(uint8_t *a1, uint8_t *a2, float *acc)
{
    uint8_t *s = a2;
    float sor = ld_f(a1 + 16);
    uint32_t ret = 0;
    uint32_t stride = 0;
    float *out = 0;
    float *jac = 0;
    for (int guard = 0; guard < 1000000; ++guard) {
        stride = ld_u(s + 0x14);
        ret = ld_u(s + 4);
        jac = as_f(ret);
        out = as_f(ld_u(s + 8));
        s += 24;
    read_op:
        {
            int op = (int8_t)*s;
            if (op == 0) return ret;
            if (op == 1) continue;
            if (op == 2 || op == 5 || op == 6 || op == 11 || op == 13) {
                int op0 = op;
                do {
                    unsigned n = s[1];
                    out[0] = *acc;
                    out[1] = (float)((double)jac[3] * (double)sor);
                    out = (float *)((uint8_t *)out + stride);
                    jac += 12;
                    ++acc;
                    if (!n) return ret;
                    op = (int8_t)s[n];
                    s += n;
                } while (op == op0);
                goto read_op;
            }
            if (op == 3) {
                out[0] = acc[0];
                out[1] = (float)((double)jac[3] * (double)sor);
                out = (float *)((uint8_t *)out + stride);
                out[0] = acc[1];
                out[1] = (float)((double)jac[15] * (double)sor);
                out = (float *)((uint8_t *)out + stride);
                jac += 24;
                acc += 2;
                s += 8;
                goto read_op;
            }
            if (op == 4 || op == 9 || op == 10 || op == 12) {
                int op0 = op;
                do {
                    unsigned n = s[1];
                    out[0] = *acc;
                    out[1] = (float)((double)jac[7] * (double)sor);
                    out = (float *)((uint8_t *)out + stride);
                    jac += 8;
                    ++acc;
                    if (!n) return ret;
                    op = (int8_t)s[n];
                    s += n;
                } while (op == op0);
                goto read_op;
            }
            if (op == 7) {
                float *dest = as_f(ld_u(s + 4));
                uint32_t step = ld_u(s + 0x10);
                dest[0] = acc[0];
                dest[1] = (float)((double)jac[3] * (double)sor);
                dest = (float *)((uint8_t *)dest + step);
                dest[0] = acc[1];
                dest[1] = (float)((double)jac[15] * (double)sor);
                jac += 24;
                acc += 2;
                s += 20;
                goto read_op;
            }
            if (op == 8) {
                float *dest = as_f(ld_u(s + 4));
                uint32_t step = ld_u(s + 0x10);
                dest[0] = acc[0];
                dest[1] = (float)((double)jac[3] * (double)sor);
                dest = (float *)((uint8_t *)dest + step);
                dest[0] = acc[1];
                dest[1] = (float)((double)jac[15] * (double)sor);
                dest = (float *)((uint8_t *)dest + step);
                dest[0] = acc[2];
                dest[1] = (float)((double)jac[31] * (double)sor);
                /* sub_1022E1D0 from jac+24, then xor edi,edi; add esi,18h; redisp. */
                jac += 32;
                out = 0;
                acc += 3;
                s += 24;
                goto read_op;
            }
            if (op == 14 || op == 15 || op == 16) {
                unsigned n = s[1];
                if (!n) return ret;
                s += n;
                goto read_op;
            }
            return ret;
        }
    }
    return ret;
}

static int native_wanted(void)
{
    static int cached = -1;
    if (cached >= 0) return cached;
    if (access("/sdcard/Painkiller/native-solver.off", F_OK) == 0) {
        cached = 0;
        void_log("[pk] solver native off");
        return 0;
    }
    const char *root = void_root_dir();
    if (root && root[0]) {
        char path[512];
        snprintf(path, sizeof path, "%s/native-solver.off", root);
        if (access(path, F_OK) == 0) {
            cached = 0;
            void_log("[pk] solver native off");
            return 0;
        }
    }
    cached = 1;
    void_log("[pk] solver native on");
    return 1;
}

static void pulse(void)
{
    if ((st_calls & 255u) != 0) return;
    void_log("[pk] solver calls %llu rows %llu cpu %.3f s fb %llu",
        (unsigned long long)st_calls, (unsigned long long)st_rows,
        (double)st_ns / 1e9, (unsigned long long)st_fallbacks);
}

static void note_fallback(const char *why)
{
    ++st_fallbacks;
    if (st_fallbacks <= 4)
        void_log("[pk] solver fallback %s", why);
}

int pk_solver_fast(void)
{
    if (!native_wanted()) return 0;
    if (!void_vm_readable(g_esp, 20)) return 0;
    uint32_t a1 = MEM32(g_esp + 4);
    uint32_t a2 = MEM32(g_esp + 8);
    uint32_t a3 = MEM32(g_esp + 12);
    uint32_t a4 = MEM32(g_esp + 16);
    if (!a1 || !a2 || !a3 || !a4) { note_fallback("null"); return 0; }
    if (!void_vm_readable(a1, 32) || !void_vm_readable(a2, 24) ||
        !void_vm_readable(a3, 1) || !void_vm_writable(a4, 4)) {
        note_fallback("args");
        return 0;
    }
    uint8_t *s1 = (uint8_t *)GPTR(a1);
    uint8_t *s2 = (uint8_t *)GPTR(a2);
    const char *bad = scan_stream(s2);
    if (bad) { note_fallback(bad); return 0; }
    int iters = (int)ld_u(s1 + 28);
    uint64_t t0 = void_perf_now_ns();
    uint32_t result;
    if (iters > 0)
        solve_schemas(s1, s2, (uint8_t *)GPTR(a3), as_f(a4), iters);
    result = export_pass(s1, s2, as_f(a4));
    st_ns += void_perf_now_ns() - t0;
    ++st_calls;
    g_eax = result;
    g_esp += 4;
    pulse();
    return 1;
}
