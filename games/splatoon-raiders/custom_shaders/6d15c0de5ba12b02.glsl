// Replacement for one of the game's interface shaders, ec62aa1260058acc
// (shader_swap in patches/62-interface-pictures.ini): a picture times the corner colours.
// The interface's pictures are made for a 3840x2160 screen and have one level,
// and the game reads each of them once a pixel: at 1280x720 most of a picture
// is passed over, which leaves its edges in steps. Here a pixel is the mean of
// what it covers. Same bindings as the original.
#version 450 core

layout (binding = 1, std140) uniform _fp_c3
{
    vec4 data[2];
} fp_c3;

layout (binding = 0) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;
layout (location = 1) in vec4 in_attr1;

layout (location = 0) out vec4 out_attr0;

// The mean of t over the pixel at uv. Four bilinear taps, each in the middle of
// a quarter of the pixel, reach every texel up to four a pixel; past that nine.
// Weighted by alpha: what is clear adds no colour.
vec4 area(sampler2D t, vec2 uv)
{
    vec2 dx = dFdx(uv), dy = dFdy(uv), size = vec2(textureSize(t, 0));
    float span = max(length(dx * size), length(dy * size));
    if (!(span > 1.2))
    {
        return textureLod(t, uv, 0.0);
    }
    vec4 sum = vec4(0.0);
    vec3 plain = vec3(0.0);
    int n = span > 5.0 ? 3 : 2;
    float part = 1.0 / float(n), share = part * part, lod = max(log2(span * part * 0.5), 0.0);
    for (int y = 0; y < n; y++)
    {
        for (int x = 0; x < n; x++)
        {
            vec2 o = (vec2(float(x), float(y)) + 0.5) * part - 0.5;
            vec4 c = textureLod(t, uv + dx * o.x + dy * o.y, lod);
            sum += vec4(c.rgb * c.a, c.a);
            plain += c.rgb;
        }
    }
    return vec4(sum.a > 0.004 ? sum.rgb / sum.a : plain * share, sum.a * share);
}

void main()
{
    vec4 c = area(fp_t_tcb_8, in_attr1.xy);
    out_attr0 = vec4(c.rgb * fp_c3.data[0].rgb + fp_c3.data[1].rgb, c.a * fp_c3.data[0].a + fp_c3.data[1].a) * in_attr0;
    out_attr0.a = clamp(out_attr0.a, 0.0, 1.0);
}
