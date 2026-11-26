/* FSR1 (EASU + RCAS) for the native backends: AMD's CPU helpers compute the
 * constants, and the shader text is the one the Direct3D 9 path embeds
 * (android/host/fsr1_programs.inc, generated from reference/fsr1). The world
 * hop upscales the 3D scene into the interface buffer before the HUD; the
 * interface hop upscales that buffer to the window at present. The switches
 * are the port's: PK_FSR_WORLD (or CRASHDAY_UPSCALER=fsr1) and PK_FSR_UI. */
#include "pkr_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A_CPU 1
#include "../../build/dependencies/fsr1/ffx_a.h"
#include "../../build/dependencies/fsr1/ffx_fsr1.h"
#undef A_CPU
#include "../host/fsr1_programs.inc"

static int env_on(const char *name)
{
    const char *text = getenv(name);
    return text && text[0] == '1' && text[1] == 0;
}

int pkr_fsr_world(void)
{
    const char *mode = getenv("CRASHDAY_UPSCALER");
    return env_on("PK_FSR_WORLD") || (mode && !strcmp(mode, "fsr1"));
}

int pkr_fsr_ui(void) { return env_on("PK_FSR_UI"); }

/* The settings screen's upscaler state: 0 off, 1 running, -1 requested but
 * not available (the backend could not build the FSR1 passes). */
static int fsr_ready;
void pkr_fsr_note(int ready) { fsr_ready = ready ? 1 : -1; }
int pkr_upscaler_status(void)
{
    if (!pkr_fsr_world() && !pkr_fsr_ui()) return 0;
    return fsr_ready > 0 ? 1 : -1;
}

void pkr_fsr_constants(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, uint32_t easu[16], uint32_t rcas[4])
{
    AU1 c0[4], c1[4], c2[4], c3[4], r[4];
    FsrEasuCon(c0, c1, c2, c3, (AF1)sw, (AF1)sh, (AF1)sw, (AF1)sh, (AF1)dw, (AF1)dh);
    FsrRcasCon(r, 0.2f);
    memcpy(easu, c0, 16); memcpy(easu + 4, c1, 16); memcpy(easu + 8, c2, 16); memcpy(easu + 12, c3, 16);
    memcpy(rcas, r, 16);
}

/* A full-screen triangle strip from the vertex index (no inputs). */
const char *pkr_fsr_vertex_source(int vulkan)
{
    return vulkan ?
        "#version 450\n"
        "void main(){vec2 p=vec2(float(gl_VertexIndex&1),float(gl_VertexIndex>>1));gl_Position=vec4(p*2.-1.,0.,1.);}\n" :
        "#version 310 es\nprecision highp float;\n"
        "void main(){vec2 p=vec2(float(gl_VertexID&1),float(gl_VertexID>>1));gl_Position=vec4(p*2.-1.,0.,1.);}\n";
}

/* EASU (rcas 0) or RCAS (rcas 1): GLSL 4.50 with the constants as push
 * constants for Vulkan, GLSL ES 3.10 with uniforms for OpenGL ES. malloc'ed. */
char *pkr_fsr_source(int rcas, int vulkan)
{
    const char *prefix = vulkan ?
        "#version 450\n#define A_GPU 1\n#define A_GLSL 1\n"
        "layout(binding = 0) uniform sampler2D image;\n"
        "layout(push_constant) uniform FSR { uvec4 con0; uvec4 con1; uvec4 con2; uvec4 con3; };\n"
        "layout(location = 0) out vec4 color;\n" :
        "#version 310 es\nprecision highp float;precision highp int;precision highp sampler2D;\n"
        "#define A_GPU 1\n#define A_GLSL 1\n"
        "uniform sampler2D image;uniform uvec4 con0,con1,con2,con3;layout(location=0) out vec4 color;\n";
    const char *easu =
        "AF4 FsrEasuRF(AF2 p){return textureGather(image,p,0);}\n"
        "AF4 FsrEasuGF(AF2 p){return textureGather(image,p,1);}\n"
        "AF4 FsrEasuBF(AF2 p){return textureGather(image,p,2);}\n"
        "void main(){vec3 c;FsrEasuF(c,uvec2(gl_FragCoord.xy),con0,con1,con2,con3);color=vec4(c,1.);}\n";
    const char *rcas_main =
        "AF4 FsrRcasLoadF(ASU2 p){return texelFetch(image,clamp(p,ivec2(0),textureSize(image,0)-1),0);}\n"
        "void FsrRcasInputF(inout AF1 r,inout AF1 g,inout AF1 b){}\n"
        "void main(){vec3 c;FsrRcasF(c.r,c.g,c.b,uvec2(gl_FragCoord.xy),con0);color=vec4(c,1.);}\n";
    const char *mode = rcas ? "#define FSR_RCAS_F 1\n" : "#define FSR_EASU_F 1\n";
    const char *tail = rcas ? rcas_main : easu;
    size_t n = strlen(prefix) + strlen(mode) + strlen(fsr1_types_source) + strlen(fsr1_filter_source) + strlen(tail) + 1;
    char *out = (char *)malloc(n);
    if (!out) return NULL;
    snprintf(out, n, "%s%s%s%s%s", prefix, mode, fsr1_types_source, fsr1_filter_source, tail);
    return out;
}
