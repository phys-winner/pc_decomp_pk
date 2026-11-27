// Both gamma variants index the same ramp. GLES stores the final 8-bit display codes.
#ifdef PKR_VULKAN
layout(binding = 0) uniform sampler2D bb;
#ifdef PKR_GAMMA
layout(binding = 1) uniform sampler2D gammaRamp;
layout(constant_id = 0) const bool srgbTarget = false;
#endif
layout(location = 0) in vec2 uv;
#else
uniform highp sampler2D bb;
uniform mediump sampler2D gammaRamp;
in vec2 uv;
#endif
layout(location = 0) out vec4 color;

#ifdef PKR_GAMMA
#if defined(PKR_VULKAN)
float gammaLookup(float value) {
    int code = int(clamp(value, 0.0, 1.0) * 255.0 + 0.5);
    vec2 bytes = floor(texelFetch(gammaRamp, ivec2(code, 0), 0).rg * 255.0 + 0.5);
    return (bytes.r * 256.0 + bytes.g) / 65535.0;
}
vec3 encodeSrgb(vec3 rgb) {
    return mix(1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055, 12.92 * rgb,
               lessThanEqual(rgb, vec3(0.0031308)));
}
vec3 decodeSrgb(vec3 rgb) {
    return mix(pow((rgb + 0.055) / 1.055, vec3(2.4)), rgb / 12.92,
               lessThanEqual(rgb, vec3(0.04045)));
}
#else
mediump float gammaLookup(highp float value) {
    int code = int(clamp(value, 0.0, 1.0) * 255.0 + 0.5);
    return texelFetch(gammaRamp, ivec2(code, 0), 0).r;
}
#endif
#endif

void main() {
    vec4 sampleColor = texture(bb, uv);
    vec3 rgb = sampleColor.rgb;
#ifdef PKR_GAMMA
#ifdef PKR_VULKAN
    // An sRGB attachment encodes on store. Index the ramp in display space.
    if (srgbTarget) rgb = encodeSrgb(rgb);
#endif
    rgb = vec3(gammaLookup(rgb.r), gammaLookup(rgb.g), gammaLookup(rgb.b));
#ifdef PKR_VULKAN
    if (srgbTarget) rgb = decodeSrgb(rgb);
#endif
#endif
#ifdef PKR_VULKAN
    color = vec4(rgb, 1.0);
#else
    color = vec4(rgb, sampleColor.a);
#endif
}
