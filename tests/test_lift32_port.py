"""CPU comparisons of the actual Painkiller window and scalar x87 adapters."""
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))

OUT = ROOT.parent / 'cross_instr_math/work/painkiller/carry/port-tests'


def linux(path):
    value = path.resolve().as_posix()
    return '/mnt/' + value[0].lower() + value[2:]


def main():
    from fix_lift32_math import codes_for
    from x87_scalar import rewrite

    OUT.mkdir(parents=True, exist_ok=True)
    header = (ROOT / 'android/runtime/recomp_types.h').read_text()
    header = re.sub(r'^#error .*runtime model.*$', '/* native CPU comparison */', header, flags=re.M)
    (OUT / 'recomp_types.h').write_text(header)
    (OUT / 'instruction_math.h').write_bytes((ROOT / 'android/runtime/instruction_math.h').read_bytes())
    functions = []
    for name, asm in [('sincos', 'fsincos'), ('selfpop', 'fdivp st(0)'),
                      ('copy', 'fstp st(3)'), ('integer', 'fistp qword ptr [edi]'),
                      ('sign', 'fabs'), ('restore', 'fldenv [edi]'),
                      ('dup', 'fld st(0)'), ('dup3', 'fld st(3)')]:
        code = codes_for(asm, 0x401000)[0]
        functions.append(f'void sub_{name}(void) {{ RECOMP_REGS_LOCALS; {code} RECOMP_REGS_OUT(); }}')
    # x87_scalar recognizes sub_<hex>, as emitted by the port.
    names = ['sincos', 'selfpop', 'copy', 'integer', 'sign', 'restore', 'dup', 'dup3']
    text = '\n'.join(functions)
    for index, name in enumerate(names):
        text = text.replace('sub_' + name, f'sub_{0x401000 + index * 16:08X}')
    bodies = rewrite(text.encode()).decode()
    for index, name in enumerate(names):
        bodies = bodies.replace(f'sub_{0x401000 + index * 16:08X}', 'emitted_' + name)
    native = (ROOT / 'android/host/pk_native.c').read_text()
    ftol = re.search(r'static void ftol2_body\(void\)\n\{.*?\n\}', native, re.S)[0]
    snapshots = native[native.index('typedef struct {\n    int sp, top;'):native.index('static int same_double')]
    # Compile the real native hook and its check-mode snapshot, without the Android API.
    bodies += '\n' + ftol + '\n' + snapshots
    source = r'''
#define _GNU_SOURCE
#define RECOMP_GENERATED_CODE 1
#define RECOMP_LOCAL_REGS 1
#define RECOMP_X87_WINDOW 1
#define RECOMP_X87_SCALAR 1
#include <assert.h>
#include <sys/mman.h>
#include "recomp_types.h"
recomp_gpr_file g_gpr;
double g_st_win[RECOMP_X87_SLOTS]; int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp=128, g_fp_top, void_fpu_cmp;
uint16_t g_fpu_cw,g_fpu_sw,g_fpu_tw; unsigned g_fpu_top_bias;
uint64_t g_fp_round_mask,g_fp_store_mask;
uint32_t g_cur_func,g_mxcsr; xmm_t g_xmm[8];
void void_lift_trap(uint32_t pc,const char *reason) { fprintf(stderr,"%08X %s\n",pc,reason); abort(); }
int void_lift32_span(uintptr_t memory,unsigned bytes,unsigned write,uint32_t pc) { return 1; }
/* EMITTED */
static uint64_t bits(double x) { uint64_t b; memcpy(&b,&x,8);return b; }
static void reset(void) { g_fp_sp=128; (lift32_fninit)(); }
int main(void) {
    double inputs[]={0.,-0.,0.125,-0.125,1000000.,-1000000.,0x1p63,-0x1p63};
    unsigned n=sizeof inputs/sizeof *inputs;
    for(unsigned i=0;i<n;i++) {
        double x=inputs[i],a=0,b=0;uint16_t sw;
        __asm__ volatile("fninit; fldl %1; fsincos; fnstsw %0":"=m"(sw):"m"(x):"st","st(1)");
        __asm__ volatile("fstpl %0":"=m"(a)::"st");
        if(!(sw&0x400))__asm__ volatile("fstpl %0":"=m"(b)::"st");
        __asm__ volatile("fninit":::"st");
        reset();fp_window_push(x);g_st_i64[0]=123;
        double before[8];int64_t shadows[8];memcpy(before,g_st,sizeof before);memcpy(shadows,g_st_i64,sizeof shadows);
        uint16_t tags=g_fpu_tw;unsigned top=lift32_top();
        emitted_sincos();uint16_t actual=(lift32_status)();
        assert((actual&0x3c00)==(sw&0x3c00));
        if(sw&0x400) {
            assert(g_fp_top==1 && lift32_top()==top && g_fpu_tw==tags);
            assert(!memcmp(before,g_st,sizeof before) && !memcmp(shadows,g_st_i64,sizeof shadows));
            assert(bits(a)==bits(g_st[0]));
        } else {
            assert(g_fp_top==2 && fabs(g_st[0]-a)<2e-14 && fabs(g_st[1]-b)<2e-14);
            if(x==0)assert(g_st[0]==1 && bits(g_st[1])==bits(x));
            assert(g_st_i64[0]==0 && g_st_i64[1]==0);
        }
    }
    reset();fp_window_push((double)INT64_C(9007199254740993));g_st_i64[0]=INT64_C(9007199254740993);
    fp_window_push(3);emitted_selfpop();assert(g_fp_top==1 && g_st_i64[0]==INT64_C(9007199254740993));
    assert(g_st[0]==(double)INT64_C(9007199254740993));
    uint8_t *memory=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_32BIT,-1,0);
    assert(memory!=MAP_FAILED);g_edi=(uint32_t)(uintptr_t)memory;
    emitted_integer();int64_t q;memcpy(&q,memory,8);assert(q==INT64_C(9007199254740993));
    reset();fp_window_push(1);emitted_copy();assert(g_fp_top==1 && lift32_top()==0 && g_fpu_tw==0xffcf);
    reset();fp_window_push(-(double)INT64_C(9007199254740993));g_st_i64[0]=-INT64_C(9007199254740993);
    emitted_sign();assert(g_st_i64[0]==INT64_C(9007199254740993));
    reset();for(unsigned i=0;i<8;i++)fp_window_push(i+1);
    uint8_t env[28]={0};uint16_t cw=0x007f,sw=3<<11,tw=0;
    memcpy(env,&cw,2);memcpy(env+4,&sw,2);memcpy(env+8,&tw,2);memcpy(memory,env,28);
    emitted_restore();assert(lift32_top()==3 && g_fp_top==8 && g_st[0]==5);
    assert(g_fpu_cw==cw && g_fp_round_mask!=UINT64_MAX);
    /* fld st(i) pushes the old st(i): its emitted _v once met a macro local of that name. */
    reset();for(unsigned i=0;i<4;i++)fp_window_push(i+0.5);g_st_i64[3]=77;
    emitted_dup();assert(g_fp_top==5 && g_st[0]==3.5 && g_st[1]==3.5);
    emitted_dup3();assert(g_fp_top==6 && g_st[0]==1.5 && g_st[4]==1.5);
    reset();for(unsigned i=0;i<4;i++)fp_window_push(i+0.5);g_st_i64[3]=77;
    emitted_dup3();assert(g_st[0]==0.5 && g_st_i64[0]==77);
    reset();fp_window_push(19);g_st_i64[0]=19;assert(fp_window_pop()==19 && g_st[7]==19 && g_st_i64[7]==19);
    for(unsigned i=0;i<1000;i++) {
        int64_t integer=INT64_C(9007199254740993)+2*i;
        reset();fp_window_push((double)integer);g_st_i64[0]=integer;
        g_fpu_sw=0x20;void_fpu_cmp=-1;unsigned old_bias=g_fpu_top_bias;
        uint16_t old_tags=g_fpu_tw;x87_snap snapshot;take(&snapshot);
        ftol2_body();g_fpu_cw=0x0f7f;g_fpu_top_bias=7;g_fpu_tw=0;void_fpu_cmp=2;
        g_fp_round_mask=g_fp_store_mask=0;put(&snapshot);
        assert(g_fpu_cw==0x037f && g_fpu_sw==0x20 && g_fpu_tw==old_tags);
        assert(g_fpu_top_bias==old_bias && void_fpu_cmp==-1 && g_fp_round_mask==UINT64_MAX);
        ftol2_body();assert((((uint64_t)g_edx<<32)|g_eax)==(uint64_t)integer);
        assert(g_fp_top==0 && g_fpu_tw==0xffff);
    }
    printf("PASS Painkiller scalar/window FSINCOS=%u selfpop=1 exact_FIST=1 FSTP_tags=1 sign=1 environment=1 pop_payload=1 native_ftol_snapshot=1000\n",n);
    return 0;
}
'''.replace('/* EMITTED */', bodies)
    path = OUT / 'port.c'
    path.write_text(source)
    command = ['wsl', '-d', 'Ubuntu-22.04', '--', 'clang', '-O1', '-g',
               '-fno-strict-aliasing', '-fsanitize=undefined,float-cast-overflow',
               '-fno-sanitize-recover=all', '-DVOID_GUEST_BASE=0', '-I' + linux(OUT),
               linux(path), '-lm', '-o', linux(OUT / 'port')]
    for args in [command, ['wsl', '-d', 'Ubuntu-22.04', '--', linux(OUT / 'port')]]:
        result = subprocess.run(args, capture_output=True, text=True)
        print(result.stdout + result.stderr, flush=True)
        if result.returncode:
            return result.returncode
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
