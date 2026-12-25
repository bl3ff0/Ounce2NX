// Replacement for the game's plain copy 29e3c9dd92b8a571 (shader_swap in
// patches/60-upscaling.ini), which stretches the 3D scene to the picture
// with one bilinear tap. The game has no antialiasing of its own at this
// point, so edges are found and smoothed here on the scene's own texels
// (FXAA 3.11 quality style: local contrast, edge direction, a search along
// the edge, a shift across it), and the flat rest is sharpened with RCAS, the
// sharpening of AMD FidelityFX FSR 1 (MIT, notice in LICENSE-FSR1.txt).
// The game uses the same copy for the finished picture, interface included,
// into its window at the same size: a copy that does not enlarge stays a
// copy. Same bindings as the original.
#version 450 core
#extension GL_ARB_gpu_shader_int64 : enable
#extension GL_ARB_shader_ballot : enable
#extension GL_ARB_shader_group_vote : enable
#extension GL_EXT_shader_image_load_formatted : enable
#extension GL_EXT_texture_shadow_lod : enable
#extension GL_ARB_fragment_shader_interlock : enable
#extension GL_NV_viewport_array2 : enable

layout (binding = 0, std140) uniform _support_buffer
{
    uint alpha_test;
    uint is_bgra[8];
    precise vec4 viewport_inverse;
    precise vec4 viewport_size;
    int frag_scale_count;
    precise float render_scale[73];
    ivec4 tfe_offset;
    int tfe_vertex_count;
} support_buffer;

layout (binding = 0) uniform sampler2D fp_t_tcb_8;
layout (location = 0) in vec4 in_attr0;

layout (location = 0) out vec4 out_attr0;

float luma(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 rcas(vec3 b, vec3 d, vec3 e, vec3 f, vec3 h, float strength)
{
    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    vec3 hit_min = mn4 / max(4.0 * mx4, vec3(1.0 / 1024.0));
    vec3 hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, vec3(-1.0 / 1024.0));
    vec3 lobe3 = max(-hit_min, hit_max);
    float lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * strength;
    return (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
}

void main()
{
    vec2 uv = in_attr0.xy;
    vec4 c = textureLod(fp_t_tcb_8, uv, 0.0);
    vec2 size = vec2(textureSize(fp_t_tcb_8, 0));
    vec2 step_out = vec2(dFdx(uv.x), dFdy(uv.y));
    if (abs(step_out.x) * size.x < 0.985)
    {
        // One texel of the scene, with the signs of the picture's axes.
        vec2 px = sign(step_out) / size;
        vec3 cn = textureLod(fp_t_tcb_8, uv + vec2(0.0, -px.y), 0.0).rgb;
        vec3 cs = textureLod(fp_t_tcb_8, uv + vec2(0.0, px.y), 0.0).rgb;
        vec3 cw = textureLod(fp_t_tcb_8, uv + vec2(-px.x, 0.0), 0.0).rgb;
        vec3 ce = textureLod(fp_t_tcb_8, uv + vec2(px.x, 0.0), 0.0).rgb;
        float m = luma(c.rgb), n = luma(cn), s = luma(cs), w = luma(cw), e = luma(ce);
        float hi = max(max(max(n, s), max(w, e)), m);
        float lo = min(min(min(n, s), min(w, e)), m);
        float range = hi - lo;
        float limit = max(0.045, hi * 0.125);
        // The flat part keeps its detail: sharpened, less so near an edge.
        vec3 sharp = clamp(rcas(cn, cw, c.rgb, ce, cs, 0.55), 0.0, 1.0);
        if (range < limit)
        {
            c.rgb = mix(c.rgb, sharp, 1.0 - 0.6 * clamp(range / limit, 0.0, 1.0));
        }
        else
        {
            float nw = luma(textureLod(fp_t_tcb_8, uv + vec2(-px.x, -px.y), 0.0).rgb);
            float ne = luma(textureLod(fp_t_tcb_8, uv + vec2(px.x, -px.y), 0.0).rgb);
            float sw = luma(textureLod(fp_t_tcb_8, uv + vec2(-px.x, px.y), 0.0).rgb);
            float se = luma(textureLod(fp_t_tcb_8, uv + vec2(px.x, px.y), 0.0).rgb);
            float eh = abs(nw + sw - 2.0 * w) + 2.0 * abs(n + s - 2.0 * m) + abs(ne + se - 2.0 * e);
            float ev = abs(nw + ne - 2.0 * n) + 2.0 * abs(w + e - 2.0 * m) + abs(sw + se - 2.0 * s);
            bool horz = eh >= ev;
            float l1 = horz ? n : w, l2 = horz ? s : e;
            float g1 = abs(l1 - m), g2 = abs(l2 - m);
            float across = horz ? px.y : px.x;
            across = g1 >= g2 ? -across : across;
            float grad = max(g1, g2) * 0.25;
            float mid = 0.5 * ((g1 >= g2 ? l1 : l2) + m);
            vec2 on = uv + (horz ? vec2(0.0, 0.5 * across) : vec2(0.5 * across, 0.0));
            vec2 along = horz ? vec2(px.x, 0.0) : vec2(0.0, px.y);
            // The ends of the edge, both ways.
            const float reach[5] = float[5](1.0, 2.5, 4.5, 6.5, 10.5);
            float da = reach[4], db = reach[4], ea = 0.0, eb = 0.0;
            bool fa = false, fb = false;
            for (int i = 0; i < 5 && !(fa && fb); i++)
            {
                if (!fa)
                {
                    ea = luma(textureLod(fp_t_tcb_8, on - along * reach[i], 0.0).rgb) - mid;
                    if (abs(ea) >= grad)
                    {
                        fa = true;
                        da = reach[i];
                    }
                }
                if (!fb)
                {
                    eb = luma(textureLod(fp_t_tcb_8, on + along * reach[i], 0.0).rgb) - mid;
                    if (abs(eb) >= grad)
                    {
                        fb = true;
                        db = reach[i];
                    }
                }
            }
            float near = min(da, db);
            bool good = ((da < db ? ea : eb) < 0.0) != (m < mid);
            float shift = good ? 0.5 - near / (da + db) : 0.0;
            // Lines and dots thinner than a texel: towards their surroundings.
            float around = (2.0 * (n + s + w + e) + nw + ne + sw + se) / 12.0;
            float sub = clamp(abs(around - m) / range, 0.0, 1.0);
            sub = (3.0 - 2.0 * sub) * sub * sub;
            shift = max(shift, sub * sub * 0.75);
            c.rgb = textureLod(fp_t_tcb_8,
                               uv + (horz ? vec2(0.0, shift * across) : vec2(shift * across, 0.0)),
                               0.0).rgb;
        }
    }
    out_attr0 = c;
}
