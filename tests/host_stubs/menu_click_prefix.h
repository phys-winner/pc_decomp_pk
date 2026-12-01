/* Included ahead of input.c and pk_port.c so the host test can compile them
 * on x86 without the ARM64 guest window. */
#ifndef MENU_CLICK_PREFIX_H
#define MENU_CLICK_PREFIX_H
#include <stdint.h>
#include <string.h>
#define RECOMP_TYPES_H
#define VOID_HIDDEN
#ifndef CRASHDAY_ANDROID_APP
#define CRASHDAY_ANDROID_APP 1
#endif
typedef struct { uint32_t words[4]; } xmm_t;
typedef struct recomp_ehframe recomp_ehframe_t;
extern uint32_t g_eax, g_ecx, g_edx;
extern uint8_t pk_test_guest[65536];
#define GPTR(va) (pk_test_guest + ((va) & 65535u))
#define MEM8(va) (*GPTR(va))
#define MEM32(va) (*(uint32_t *)(void *)GPTR(va))
#define MEMF(va) (*(float *)(void *)GPTR(va))
/* MinGW's mkdir takes only the path. pk_port.c passes a mode. */
#define mkdir(path, ...) pk_test_mkdir_unused(path)
#endif
