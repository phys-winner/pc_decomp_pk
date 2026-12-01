/* ABI harness for sub_1023FD80_lifted's stack, not a qhull run.

   The generated body (generated/engine/functions_0078.c) spills the qhull
   status onto the incoming &buf argument slot, then returns AL from that
   spill. The guest writes *count and *buf through registers captured at
   entry. hull_cook re-reads the argument slots after the ret and therefore
   sees a zero buffer pointer on success.

   Guest addresses are an integer stack. MEM is the array. No product file
   is linked.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { STACK = 256, BASE = 128 };

static uint32_t mem[STACK];
static int fails;

static void expect(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", msg);
        fails++;
    }
}

/* Same displacements as functions_0078.c sub_1023FD80_lifted. esp is the
 * guest pointer; mem[i] is guest address i. BASE is the return address. */
static void lifted_success(uint32_t *esp, uint32_t facet_count, uint32_t buffer)
{
    uint32_t eax = 0, ebx, ecx, edx, esi, edi, ebp = 0x11111111u;
    *esp = BASE;
    *esp -= 0x20;                 /* sub esp, 0x20 */
    *esp -= 4;
    mem[*esp] = 0xB0B0B0B0u;      /* push ebx */
    ebx = mem[*esp + 0x34];       /* &buf */
    *esp -= 4;
    mem[*esp] = 0x51515151u;      /* push esi */
    esi = mem[*esp + 0x34];       /* &count */
    mem[esi] = 0;
    mem[ebx] = 0;
    *esp -= 4;
    mem[*esp] = 0xD1D1D1D1u;      /* push edi */
    *esp -= 4;                    /* push 0 */
    *esp -= 4;                    /* push 0 */
    *esp -= 4;                    /* push command */
    ecx = mem[*esp + 0x40];       /* points */
    *esp -= 4;                    /* push 0 */
    edx = mem[*esp + 0x40];       /* numpoints */
    *esp -= 4;
    mem[*esp] = ecx;
    *esp -= 4;
    mem[*esp] = edx;
    *esp -= 4;
    mem[*esp] = 3;
    *esp += 0x1C;                 /* add esp, 0x1C after qh_new_qhull */
    edi = 0;                      /* status */
    mem[*esp + 0x3C] = edi;       /* 0x1023FDF7, spills over the &buf slot */
    *esp -= 4;
    mem[*esp] = ebp;              /* push ebp */
    mem[esi] = facet_count;       /* *count */
    mem[ebx] = buffer;            /* *buf */
    edi = mem[*esp + 0x40];       /* 0x1023FE80 reloads the status */
    ebp = mem[*esp];
    *esp += 4;                    /* pop ebp */
    *esp -= 12;                   /* freeqhull + two memfree args */
    *esp += 0xC;
    {
        int zf = (edi == 0);
        edi = mem[*esp];
        *esp += 4;                /* pop edi */
        esi = mem[*esp];
        *esp += 4;                /* pop esi */
        if (zf) eax = 1;          /* sete al */
        ebx = mem[*esp];
        *esp += 4;                /* pop ebx */
    }
    *esp += 0x20;
    *esp += 4;                    /* ret */
    mem[BASE - 1] = eax;
    (void)ecx;
    (void)edx;
}

/* What hull_cook does today: read the out slots after ret. */
static int post_read(uint32_t esp, uint32_t eax, uint32_t *count, uint32_t *buf)
{
    uint32_t count_ptr, buf_ptr;
    if ((eax & 0xFFu) == 0) return 0;
    count_ptr = mem[esp + 8];
    buf_ptr = mem[esp + 12];
    /* Address 0 is the spilled qhull status, not a guest buffer. */
    if (count_ptr == 0 || buf_ptr == 0 || count_ptr >= STACK || buf_ptr >= STACK) return 0;
    *count = mem[count_ptr];
    *buf = mem[buf_ptr];
    if (*buf == 0) return 0;
    return 1;
}

/* Capture the out pointers before the body runs. */
static int pre_read(uint32_t count_ptr, uint32_t buf_ptr, uint32_t eax, uint32_t *count, uint32_t *buf)
{
    if ((eax & 0xFFu) == 0) return 0;
    if (count_ptr >= STACK || buf_ptr >= STACK) return 0;
    *count = mem[count_ptr];
    *buf = mem[buf_ptr];
    if (*buf == 0) return 0;
    return 1;
}

int main(void)
{
    uint32_t esp, count = 0, buf = 0;
    uint32_t count_slot = 40, buf_slot = 44;
    uint32_t count_ptr, buf_ptr;
    memset(mem, 0xCC, sizeof mem);
    mem[BASE + 0] = 0xDEAD0000u;
    mem[BASE + 4] = 8;
    mem[BASE + 8] = 70;
    mem[BASE + 12] = count_slot;
    mem[BASE + 16] = buf_slot;
    mem[count_slot] = 0xFFFFFFFFu;
    mem[buf_slot] = 0xFFFFFFFFu;
    count_ptr = mem[BASE + 12];
    buf_ptr = mem[BASE + 16];
    esp = BASE;
    lifted_success(&esp, 6, 90);
    expect(esp == BASE + 4, "ret leaves esp on the first argument");
    expect(mem[BASE - 1] == 1, "AL is 1 when qhull status is 0");
    expect(mem[count_slot] == 6 && mem[buf_slot] == 90, "outs were written through the entry registers");
    expect(mem[BASE + 16] == 0, "the &buf argument slot now holds the zero status");
    expect(post_read(esp, mem[BASE - 1], &count, &buf) == 0, "post-return reload rejects the success");
    expect(pre_read(count_ptr, buf_ptr, mem[BASE - 1], &count, &buf) == 1, "pointers captured at entry see the outs");
    expect(count == 6 && buf == 90, "captured pointers return the facet count and buffer");
    if (fails) {
        fprintf(stderr, "%d failed\n", fails);
        return 1;
    }
    printf("hull_cook abi: post-return arg reload misses the outs; entry pointers do not\n");
    return 0;
}
