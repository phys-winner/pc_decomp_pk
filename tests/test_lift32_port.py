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
    # Pure integer helpers must retain the integer frame even around an x87 callee.
    shim = b'''void sub_00402000(void) {
RECOMP_REGS_LOCALS;
uint32_t ov; eax = lift32_imul(7, 9, 32, &ov);
lift32_divide(&eax, &edx, 3, 4, 0, 0x402000);
RECOMP_REGS_OUT(); emitted_dup(); RECOMP_REGS_IN(); RECOMP_REGS_OUT();
}'''
    shim = rewrite(shim).decode()
    assert 'RECOMP_REGS_LOCALS_INT' in shim and 'RECOMP_REGS_OUT_INT()' in shim
    bodies += '\n' + shim
    # Compare the real profiled leaf's guarded clone with its unmodified general body.
    from x87_precision import rewrite as precision
    real = (ROOT / 'generated/engine/functions_0064.c').read_bytes()
    start = real.index(b'void sub_101D6530(void) {')
    end = real.index(b'\n}', start) + 2
    # Redirect the read-only engine constant to the low guest test allocation.
    # No MAP_FIXED dependency is needed by either native CPU test environment.
    probe = real[start:end].replace(b'0x103A74AC', b'test_constant_address')
    bodies += '\nstatic uint32_t test_constant_address;\n' + rewrite(precision(probe)).decode()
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
/* Legacy host adapters: SAVE resets metadata, failed RESTORE leaves it alone. */
int (void_fpu_save32)(uint32_t address) { (lift32_fninit)();return 1; }
int (void_fpu_restore32)(uint32_t address) { if(address)fp_window_push(99);return address!=0; }
static void legacy_adapter_probe(void) {
    RECOMP_REGS_LOCALS;
    fp_push_i64(INT64_C(9007199254740993));
    assert(!void_fpu_restore32(0));
    assert(l_top==1 && l_si0==INT64_C(9007199254740993));
    assert(void_fpu_save32(1));assert(l_top==0 && l_tw==0xffff);
    assert(void_fpu_restore32(1));assert(l_top==1 && l_st0==99);
    RECOMP_REGS_OUT();
}
static void private_fist_probe(void) {
    RECOMP_REGS_LOCALS;
    fp_push_i64(INT64_C(9007199254740993));
    /* No global payload, SP, depth or tag publication is needed by FIST. */
    int old_sp=g_fp_sp,old_depth=g_fp_top;uint16_t old_tags=g_fpu_tw;
    double values[8];int64_t shadows[8];
    memcpy(values,g_st,sizeof values);memcpy(shadows,g_st_i64,sizeof shadows);
    assert(lift32_fist_status(l_st0,l_si0,64,g_fpu_cw,0)==UINT64_C(9007199254740993));
    assert(g_fp_sp==old_sp && g_fp_top==old_depth && g_fpu_tw==old_tags);
    assert(!memcmp(values,g_st,sizeof values) && !memcmp(shadows,g_st_i64,sizeof shadows));
    assert((lift32_status()&0x3800)==0x3800);
    RECOMP_REGS_OUT();
}
static void private_status_probe(void) {
    RECOMP_REGS_LOCALS;
    uint16_t old_sw=g_fpu_sw;int old_cmp=void_fpu_cmp;
    fp_push(1);
    assert(!(l_sw&0x200) && !(l_fcmp&0x200));
    assert(g_fpu_sw==old_sw && void_fpu_cmp==old_cmp);
    (void)fp_pop();lift32_fnclex();
    assert(!(l_sw&0x80ff));RECOMP_REGS_OUT();
}
static void local_metadata_probe(unsigned op) {
    RECOMP_REGS_LOCALS;
    if(op==0) { fp_push(1.25); (void)fp_pop(); }
    if(op==1) { (void)fp_pop(); fp_push(1.25); }
    if(op==2) fp_occupy(3);
    if(op==3) (void)lift32_fist_status(l_st0,l_si0,32,g_fpu_cw,0);
    if(op==4) RECOMP_ST(0)=lift32_fscale(0,INFINITY);
    if(op==5) lift32_shadow_sign(&RECOMP_SI(0),1);
    if(op==6) lift32_fnclex();
    if(op==7) l_fcmp=FPU_CMP(l_st0,l_st1);
    if(op==8) { RECOMP_ST(3)=99.25;RECOMP_SI(3)=0; }
    if(op==9) RECOMP_SI(7)=INT64_C(9007199254740993);
    if(op==10) fp_xch(7);
    if(op==11) { fp_push(1.25);RECOMP_REGS_OUT();emitted_dup();RECOMP_REGS_IN();
                 assert(l_dirty==0);(void)fp_pop();(void)fp_pop(); }
    if(op==12) { RECOMP_ST(2)=7.5;RECOMP_X87_FLUSH();assert(l_dirty==0);
                 fp_push(3);RECOMP_SI(3)=777;(void)fp_pop(); }
    if(op==13) { fp_push_i64(INT64_C(9007199254740993));RECOMP_X87_FLUSH();(void)fp_pop(); }
    if(op==14) { fp_push(2);RECOMP_X87_FLUSH();(void)fp_pop();RECOMP_ST(5)=-11.5; }
    if(op==15) { (void)RECOMP_ST(6);(void)RECOMP_SI(7);fp_xch(7); }
    if(op==16) { RECOMP_ST(0)+=1;RECOMP_SI(0)=0;(void)fp_pop(); }
    if(op==17) { RECOMP_ST(2)=7.5;fp_push(1.25);RECOMP_X87_RECENTRE();(void)fp_pop(); }
    if(op==18) { RECOMP_ST(4)=6.5;RECOMP_REGS_OUT();RECOMP_REGS_IN();assert(l_dirty==0);
                 fp_xch(4);RECOMP_REGS_OUT();RECOMP_REGS_OUT();RECOMP_REGS_IN(); }
    RECOMP_REGS_OUT();
}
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
    reset();legacy_adapter_probe();assert(g_fp_top==1 && g_st[0]==99);
    reset();g_fpu_sw=0x223;void_fpu_cmp=0x14700;private_status_probe();
    assert(!(g_fpu_sw&0x80ff) && !(void_fpu_cmp&0x200));
    reset();private_fist_probe();assert(g_fp_top==1 && g_st_i64[0]==INT64_C(9007199254740993));
    reset();fp_window_push(3.5);g_eax=0;g_edx=0;sub_00402000();
    assert(g_eax==21 && g_edx==0 && g_fp_top==2 && g_st[0]==3.5 && g_st[1]==3.5);
    unsigned metadata_cases=0;
    for(unsigned bias=0;bias<8;bias++)for(unsigned mask=0;mask<256;mask++)
    for(int depth_offset=-8;depth_offset<=8;depth_offset+=8)for(unsigned op=0;op<19;op++) {
        reset();g_fpu_top_bias=bias;g_fpu_tw=0;g_fp_top=depth_offset;
        g_fpu_cw=(mask&8)?0x037f:0x037e;
        g_fpu_sw=0x200 | ((mask&1)?0x21:0);
        void_fpu_cmp=(mask&2)?0x14700:(mask&4)?-1:2;
        for(unsigned i=0;i<8;i++) {
            if(mask&(1u<<i))g_fpu_tw|=3u<<(2*i);
            else { ++g_fp_top;g_fpu_tw|=((i+bias)%3)<<(2*i); }
            g_st[i]=i+0.5;g_st_i64[i]=(int64_t)i-3;
        }
        x87_snap initial={0},expected={0},actual={0};take(&initial);
        if(op==0){fp_window_push(1.25);(void)fp_window_pop();}
        if(op==1){(void)fp_window_pop();fp_window_push(1.25);}
        if(op==2)lift32_occupy(&g_fpu_tw,&g_fp_top,&g_fpu_top_bias,3);
        if(op==3)(void)(lift32_fist_status)(g_st[0],g_st_i64[0],32,g_fpu_cw,0);
        if(op==4)g_st[0]=(lift32_fscale)(0,INFINITY);
        if(op==5)(lift32_shadow_sign)(&g_st_i64[0],1);
        if(op==6)(lift32_fnclex)();
        if(op==7)void_fpu_cmp=FPU_CMP(g_st[0],g_st[1]);
        if(op==8){g_st[3]=99.25;g_st_i64[3]=0;}
        if(op==9)g_st_i64[7]=INT64_C(9007199254740993);
        if(op==10 || op==15 || op==18) {
            unsigned index=op==18?4:7;if(op==18)g_st[4]=6.5;
            double v=g_st[0];g_st[0]=g_st[index];g_st[index]=v;
            int64_t s=g_st_i64[0];g_st_i64[0]=g_st_i64[index];g_st_i64[index]=s;(lift32_clear_c1)();
        }
        if(op==11){fp_window_push(1.25);double v=g_st[0];int64_t s=g_st_i64[0];
                  fp_window_push(v);g_st_i64[0]=s;(void)fp_window_pop();(void)fp_window_pop();}
        if(op==12){g_st[2]=7.5;fp_window_push(3);g_st_i64[3]=777;(void)fp_window_pop();}
        if(op==13){fp_window_push((double)INT64_C(9007199254740993));g_st_i64[0]=INT64_C(9007199254740993);(void)fp_window_pop();}
        if(op==14){fp_window_push(2);(void)fp_window_pop();g_st[5]=-11.5;}
        if(op==16){g_st[0]+=1;g_st_i64[0]=0;(void)fp_window_pop();}
        if(op==17){g_st[2]=7.5;fp_window_push(1.25);fp_window_recentre();(void)fp_window_pop();}
        take(&expected);put(&initial);local_metadata_probe(op);take(&actual);
        assert(!memcmp(&expected,&actual,sizeof actual));++metadata_cases;
    }
    printf("PASS scalar private_status=1 legacy_adapters=1 private_FIST=1 integer_nested_x87=1 metadata=%u\n",metadata_cases);
    test_constant_address=(uint32_t)(uintptr_t)(memory+4000);
    uint32_t edges[]={0,0x80000000u,0x3f800000u,0xbf800000u,0x7f800000u,0xff800000u,0x7fc12345u,0x7f812345u};
    uint32_t random=0x9e3779b9;unsigned fast_cases=0;
    uint8_t before_memory[4096],expected_memory[4096];
    for(unsigned test=0;test<4096;test++) {
        memset(memory,0x5a,4096);
        memset(memory+4000,0,4);
        for(unsigned word=0;word<10;word++) {
            random=random*1664525u+1013904223u;
            uint32_t raw=test<256?edges[(test+word)%8]:((random&0x807fffffu)|((120u+word%10)<<23));
            memcpy(memory+4*word,&raw,4);
        }
        reset();for(unsigned i=0;i<8;i++){g_st[i]=i+0.125;g_st_i64[i]=(int64_t)i-3;}
        g_fpu_cw=(test&1?0x037f:0x007f)|((test&6)<<9);fp_cw_masks(g_fpu_cw);
        if(test&128)g_fpu_cw&=~1u;
        g_fpu_sw=0x200|((test&8)?0x21:0);void_fpu_cmp=(test&16)?0x14700:-1;
        switch((test>>5)&3) {
        case 1:g_fpu_top_bias=5;break;
        case 2:g_fp_top=4;break;
        case 3:g_fpu_tw=0xffcc;g_fp_top=4;g_fpu_top_bias=5;break;
        }
        g_eax=random;g_ecx=(uint32_t)(uintptr_t)memory;g_esp=(uint32_t)(uintptr_t)(memory+1024);
        g_flag_k=FK_NONE;g_flag_a=random;g_flag_b=~random;g_flag_cf=1;
        uint32_t box=(uint32_t)(uintptr_t)(memory+16);memcpy(memory+1028,&box,4);
        memcpy(before_memory,memory,4096);
        x87_snap initial={0},expected={0},actual={0};take(&initial);
        recomp_gpr_file initial_gpr=g_gpr;
        sub_101D6530_general();take(&expected);recomp_gpr_file expected_gpr=g_gpr;
        memcpy(expected_memory,memory,4096);
        put(&initial);g_gpr=initial_gpr;memcpy(memory,before_memory,4096);
        sub_101D6530();take(&actual);
        assert(!memcmp(&expected,&actual,sizeof actual));
        assert(!memcmp(&expected_gpr,&g_gpr,sizeof g_gpr));
        assert(!memcmp(expected_memory,memory,4096));++fast_cases;
    }
    printf("PASS real sub_101D6530 guarded_empty_entry=%u full_registers_payloads_memory PC_RC_NaNs_fallback\n",fast_cases);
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
