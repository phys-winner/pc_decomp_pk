/* Drives the shipped 3DNow and SSE unpack helpers. Expected bits are the
 * IEEE results of the inputs constructed below, not a stored answer table
 * copied from a previous run. */
#include "../android/runtime/recomp_types.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect_eq(const char *name, uint64_t got, uint64_t want)
{
    if (got == want) {
        printf("PASS %s\n", name);
        return;
    }
    printf("FAIL %s got=0x%llx want=0x%llx\n", name,
           (unsigned long long)got, (unsigned long long)want);
    ++failures;
}

static uint64_t pack(uint32_t lo, uint32_t hi)
{
    return (uint64_t)lo | ((uint64_t)hi << 32);
}

static uint64_t words(uint16_t w0, uint16_t w1, uint16_t w2, uint16_t w3)
{
    return (uint64_t)w0 | ((uint64_t)w1 << 16) | ((uint64_t)w2 << 32) | ((uint64_t)w3 << 48);
}

int main(void)
{
    const uint32_t f1 = 0x3f800000u;
    const uint32_t f2 = 0x40000000u;
    const uint32_t f3 = 0x40400000u;
    const uint32_t f4 = 0x40800000u;
    const uint32_t f5 = 0x40a00000u;
    const uint32_t f6 = 0x40c00000u;
    const uint32_t f9 = 0x41100000u;
    const uint32_t half = 0x3f000000u;
    const uint32_t neg1 = 0xbf800000u;
    const uint32_t nan = 0x7fc00000u;
    const uint32_t f15 = 0x3fc00000u;
    const uint32_t fneg15 = 0xbfc00000u;
    const uint32_t neg3 = 0xc0400000u;
    uint64_t reciprocal, step, refined, root;
    xmm_t dest, src, unpacked;

    expect_eq("pfadd", mmx_pfadd(pack(f1, f4), pack(f2, f5)), pack(f3, f9));
    expect_eq("pfsub", mmx_pfsub(pack(f3, f9), pack(f1, f4)), pack(f2, f5));
    expect_eq("pfsubr", mmx_pfsubr(pack(f1, f4), pack(f3, f9)), pack(f2, f5));
    expect_eq("pfmul", mmx_pfmul(pack(f2, f4), pack(f3, half)), pack(f6, f2));
    expect_eq("pfacc", mmx_pfacc(pack(f1, f2), pack(f4, f5)), pack(f3, f9));
    expect_eq("pfnacc", mmx_pfnacc(pack(f1, f2), pack(f4, f5)), pack(neg1, neg1));
    expect_eq("pfpnacc", mmx_pfpnacc(pack(f1, f2), pack(f4, f5)), pack(neg1, f9));
    expect_eq("pfmax", mmx_pfmax(pack(f1, f5), pack(f2, f4)), pack(f2, f5));
    expect_eq("pfmax-nan", mmx_pfmax(pack(nan, f1), pack(f2, nan)), pack(f2, f1));
    expect_eq("pfmax-nan-nan", mmx_pfmax(pack(nan, f1), pack(nan, f2)), pack(nan, f2));
    expect_eq("pfmin", mmx_pfmin(pack(f1, f5), pack(f2, f4)), pack(f1, f4));
    expect_eq("pfcmpeq-zero", mmx_pfcmpeq(pack(0x80000000u, f1), pack(0u, f2)), pack(0xffffffffu, 0u));
    expect_eq("pfcmpge", mmx_pfcmpge(pack(f2, f1), pack(f2, f2)), pack(0xffffffffu, 0u));
    expect_eq("pfcmpgt", mmx_pfcmpgt(pack(f2, f1), pack(f1, f1)), pack(0xffffffffu, 0u));
    expect_eq("pi2fd", mmx_pi2fd(0, pack(2u, 0xfffffffdu)), pack(f2, neg3));
    expect_eq("pf2id", mmx_pf2id(0, pack(f15, fneg15)), pack(1u, 0xffffffffu));
    expect_eq("pf2id-inf", mmx_pf2id(0, pack(0x7f800000u, 0xff800000u)), pack(0x80000000u, 0x80000000u));
    expect_eq("pswapd", mmx_pswapd(0, pack(0x11111111u, 0x22222222u)), pack(0x22222222u, 0x11111111u));

    reciprocal = mmx_pfrcp(pack(0xdeadbeefu, 0), pack(f2, 0x11111111u));
    expect_eq("pfrcp", reciprocal, pack(half, half));
    step = mmx_pfrcpit1(pack(f2, f2), reciprocal);
    expect_eq("pfrcpit1", step, pack(f1, f1));
    refined = mmx_pfrcpit2(reciprocal, step);
    expect_eq("pfrcpit2", refined, pack(half, half));

    root = mmx_pfrsqrt(0, pack(f4, 0x22222222u));
    expect_eq("pfrsqrt", root, pack(half, half));
    expect_eq("pfrsqit1", mmx_pfrsqit1(root, pack(f4, f4)), root);

    expect_eq("daz-mul", mmx_pfmul(pack(1u, f1), pack(f1, 1u)), pack(0u, 0u));
    expect_eq("negzero-mul", mmx_pfmul(pack(0x80000000u, f2), pack(f2, 0x80000000u)), pack(0x80000000u, 0x80000000u));
    expect_eq("pmaxsw", mmx_pmaxsw(words(1, (uint16_t)-2, 100, (uint16_t)-100),
                                   words(0, 5, 50, (uint16_t)-200)),
              words(1, 5, 100, (uint16_t)-100));
    expect_eq("pmovmskb", mmx_pmovmskb(0x0000807f00ff0180ull), 37u);

    memset(&dest, 0, sizeof dest);
    memset(&src, 0, sizeof src);
    dest.u16[0] = 1;
    dest.u16[1] = 2;
    dest.u16[2] = 3;
    dest.u16[3] = 4;
    dest.u16[4] = 5;
    src.u16[0] = 0x11;
    src.u16[1] = 0x12;
    src.u16[2] = 0x13;
    src.u16[3] = 0x14;
    src.u16[4] = 0x15;
    src.u16[5] = 0x16;
    src.u16[6] = 0x17;
    src.u16[7] = 0x18;
    unpacked = recomp_punpcklwd(dest, src);
    expect_eq("punpcklwd-lo",
              (uint64_t)unpacked.u16[0] | ((uint64_t)unpacked.u16[1] << 16)
                  | ((uint64_t)unpacked.u16[2] << 32) | ((uint64_t)unpacked.u16[3] << 48),
              (uint64_t)1u | (0x11ull << 16) | ((uint64_t)2u << 32) | (0x12ull << 48));
    expect_eq("punpcklwd-hi",
              (uint64_t)unpacked.u16[4] | ((uint64_t)unpacked.u16[5] << 16)
                  | ((uint64_t)unpacked.u16[6] << 32) | ((uint64_t)unpacked.u16[7] << 48),
              (uint64_t)3u | (0x13ull << 16) | ((uint64_t)4u << 32) | (0x14ull << 48));
    unpacked = recomp_punpckhwd(dest, src);
    expect_eq("punpckhwd",
              (uint64_t)unpacked.u16[0] | ((uint64_t)unpacked.u16[1] << 16)
                  | ((uint64_t)unpacked.u16[2] << 32) | ((uint64_t)unpacked.u16[3] << 48),
              (uint64_t)5u | (0x15ull << 16) | ((uint64_t)0u << 32) | (0x16ull << 48));

    if (failures) {
        printf("%d failed\n", failures);
        return 1;
    }
    printf("all passed\n");
    return 0;
}
