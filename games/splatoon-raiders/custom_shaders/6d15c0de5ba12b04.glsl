// Replacement for one of the game's interface shaders, 024caad89f53c255
// (shader_swap in patches/62-interface-pictures.ini): three pictures, one over the other.
// The interface's pictures are made for a 3840x2160 screen and have one level,
// and the game reads each of them once a pixel: at 1280x720 most of a picture
// is passed over, which leaves its edges in steps. Here a pixel is the mean of
// what it covers. Same bindings as the original.
#version 450 core

layout (binding = 1, std140) uniform _fp_c3
{
    vec4 data[9];
} fp_c3;

layout (binding = 0) uniform sampler2D fp_t_tcb_A;
layout (binding = 1) uniform sampler2D fp_t_tcb_8;
layout (binding = 2) uniform sampler2D fp_t_tcb_C;
layout (location = 0) in vec4 in_attr0;
layout (location = 1) in vec4 in_attr1;
layout (location = 2) in vec4 in_attr2;
layout (location = 3) in vec4 in_attr3;

layout (location = 0) out vec4 out_attr0;

// The mean of t over the pixel at uv, four bilinear taps, each in the middle of
// a quarter of the pixel. Weighted by alpha: what is clear adds no colour.
vec4 area(sampler2D t, vec2 uv)
{
    vec2 dx = dFdx(uv) * 0.25, dy = dFdy(uv) * 0.25, size = vec2(textureSize(t, 0));
    float span = max(length(dx * size), length(dy * size));
    if (!(span > 0.3))
    {
        return textureLod(t, uv, 0.0);
    }
    float lod = max(log2(span), 0.0);
    vec4 a = textureLod(t, uv - dx - dy, lod), b = textureLod(t, uv + dx - dy, lod);
    vec4 c = textureLod(t, uv - dx + dy, lod), d = textureLod(t, uv + dx + dy, lod);
    float w = a.a + b.a + c.a + d.a;
    return vec4(w > 0.004 ? (a.rgb * a.a + b.rgb * b.a + c.rgb * c.a + d.rgb * d.a) / w
                          : (a.rgb + b.rgb + c.rgb + d.rgb) * 0.25, w * 0.25);
}

// The same for a pattern laid over a picture: two taps, across the pixel.
vec4 pattern(sampler2D t, vec2 uv)
{
    vec2 o = (dFdx(uv) + dFdy(uv)) * 0.25;
    vec4 a = textureLod(t, uv - o, 0.0), b = textureLod(t, uv + o, 0.0);
    float w = a.a + b.a;
    return vec4(w > 0.004 ? (a.rgb * a.a + b.rgb * b.a) / w : (a.rgb + b.rgb) * 0.5, w * 0.5);
}

void main()
{
    vec4 a = area(fp_t_tcb_8, in_attr1.xy), b = pattern(fp_t_tcb_A, in_attr2.xy), d = pattern(fp_t_tcb_C, in_attr3.xy);
    int how = floatBitsToInt(fp_c3.data[8].x);
    vec4 c;
    c.rgb = mix(mix(a.rgb, b.rgb, b.a), d.rgb, d.a);
    c.a = (how & 0x80) != 0 ? min(a.a, b.a) : max(a.a, b.a);
    c.a = (how & 0x8000) != 0 ? min(c.a, d.a) : max(c.a, d.a);
    out_attr0 = vec4(c.rgb * fp_c3.data[0].rgb + fp_c3.data[1].rgb, c.a * fp_c3.data[0].a + fp_c3.data[1].a) * in_attr0;
    out_attr0.a = clamp(out_attr0.a, 0.0, 1.0);
}
