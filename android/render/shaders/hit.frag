#ifdef PKR_VULKAN
layout(location = 0) in vec2 uv;
layout(location = 0) out mediump vec4 color;
layout(set = 0, binding = 0) uniform sampler2D image;
#ifdef PKR_HIT_REDUCE
layout(set = 0, binding = 1) uniform sampler2D previousImage;
#endif
layout(push_constant) uniform HitParams { vec4 blurParams; };
#else
in highp vec2 uv;
out mediump vec4 color;
uniform mediump sampler2D image;
#ifdef PKR_HIT_REDUCE
uniform mediump sampler2D previousImage;
#endif
uniform highp vec4 blurParams;
#endif

void main() {
#ifdef PKR_HIT_REDUCE
    // Four bilinear samples cover a 4x4 source footprint at 4:1 reduction.
    vec2 tap = blurParams.xy;
    mediump vec3 rgb = 0.25 * (texture(image, uv + tap).rgb
                            + texture(image, uv - tap).rgb
                            + texture(image, uv + vec2(tap.x, -tap.y)).rgb
                            + texture(image, uv + vec2(-tap.x, tap.y)).rgb);
    if (blurParams.z > 0.0)
        rgb = mix(rgb, texture(previousImage, uv).rgb, blurParams.z);
    color = vec4(rgb, 1.0);
#else
    color = vec4(texture(image, uv).rgb, blurParams.w);
#endif
}
