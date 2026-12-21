// PKR_RENDERFIX1: keep position arithmetic identical across multipass shaders.
#if __VERSION__ >= 400 || (defined(GL_ES) && __VERSION__ >= 320)
#define PKR_PRECISE precise
#elif defined(GL_EXT_gpu_shader5)
#extension GL_EXT_gpu_shader5 : enable
#define PKR_PRECISE precise
#elif defined(GL_OES_gpu_shader5)
#extension GL_OES_gpu_shader5 : enable
#define PKR_PRECISE precise
#else
#define PKR_PRECISE
#endif
#ifdef GL_ES
precision highp float;
#endif
invariant gl_Position;
#if __VERSION__ >= 320 || defined(GL_EXT_gpu_shader5) || defined(GL_OES_gpu_shader5)
PKR_PRECISE gl_Position;
#endif

#ifdef PKR_VULKAN
layout(location = 0) out vec2 uv;
#define VERTEX_ID gl_VertexIndex
#else
out highp vec2 uv;
#define VERTEX_ID gl_VertexID
#endif

void main() {
    uv = vec2(float((VERTEX_ID << 1) & 2), float(VERTEX_ID & 2));
    gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
}
