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
