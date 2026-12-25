#version 460
// o2n-local: scene_taa's second pass: the gathered picture into the game's
// own. Where the first pass kept little of the past (its alpha says so: a
// figure that moves by itself) the edges come as steps: they are smoothed
// along the edge, after the algorithm Timothy Lottes published as FXAA 3.11.
// Everything but strong edges is sharpened with RCAS (AMD FidelityFX FSR 1,
// MIT, notice in LICENSE-FSR1.txt); on a strong edge that only makes a light
// rim and hard steps.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D src;   // linear
layout (binding = 1) uniform sampler2D scene;
layout (std140, binding = 0) uniform Taa {
    vec4 size;
    vec4 inv;
    vec4 par;
    vec4 m[4];
    vec4 dz;  // z: the sharpening's strength, w: the smoothing's
    vec4 lin; // z: 1 where the scene lay in the picture itself, whose alpha is 1
    vec4 ext;
    vec4 edge; // contrast from which an edge is smoothed; the contrasts over
               // which the sharpening ends; the smoothing where the past was used
};

const int k_steps = 9;
const float k_step[k_steps] = float[](1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 4.0, 6.0);

float luma(vec3 c)
{
    return dot(c, vec3(0.299, 0.587, 0.114));
}

float at(vec2 p)
{
    return luma(textureLod(src, p * inv.zw, 0.0).rgb);
}

void main()
{
    ivec2 c = ivec2(gl_FragCoord.xy), top = ivec2(size.zw) - 1;
    vec4 e = texelFetch(src, c, 0);
    vec3 b = texelFetch(src, ivec2(c.x, max(c.y - 1, 0)), 0).rgb;
    vec3 h = texelFetch(src, ivec2(c.x, min(c.y + 1, top.y)), 0).rgb;
    vec3 d = texelFetch(src, ivec2(max(c.x - 1, 0), c.y), 0).rgb;
    vec3 f = texelFetch(src, ivec2(min(c.x + 1, top.x), c.y), 0).rgb;
    float lm = luma(e.rgb), ln = luma(b), ls = luma(h), lw = luma(d), le = luma(f);
    float lo = min(lm, min(min(ln, ls), min(lw, le))), hi = max(lm, max(max(ln, ls), max(lw, le)));
    float range = hi - lo;

    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    vec3 hit_min = mn4 / max(4.0 * mx4, vec3(1.0 / 1024.0));
    vec3 hit_max = (1.0 - mx4) / min(4.0 * mn4 - 4.0, vec3(-1.0 / 1024.0));
    vec3 lobe3 = max(-hit_min, hit_max);
    float lobe = max(-0.1875, min(max(lobe3.r, max(lobe3.g, lobe3.b)), 0.0)) * dz.z *
                 (1.0 - smoothstep(edge.y, edge.z, range));
    vec3 res = (lobe * (b + d + f + h) + e.rgb) / (4.0 * lobe + 1.0);

    float amount = dz.w * mix(edge.w, 1.0, e.a) * smoothstep(edge.x, edge.x * 2.0, range / (0.25 + hi));
    if (amount > 0.01)
    {
        vec2 s = gl_FragCoord.xy;
        float lnw = luma(texelFetch(src, clamp(c + ivec2(-1, -1), ivec2(0), top), 0).rgb);
        float lne = luma(texelFetch(src, clamp(c + ivec2(1, -1), ivec2(0), top), 0).rgb);
        float lsw = luma(texelFetch(src, clamp(c + ivec2(-1, 1), ivec2(0), top), 0).rgb);
        float lse = luma(texelFetch(src, clamp(c + ivec2(1, 1), ivec2(0), top), 0).rgb);
        // Whether the edge runs along the rows: the luma bends more across them.
        bool rows = abs(lnw + lsw - 2.0 * lw) + 2.0 * abs(ln + ls - 2.0 * lm) + abs(lne + lse - 2.0 * le) >=
                    abs(lnw + lne - 2.0 * ln) + 2.0 * abs(lw + le - 2.0 * lm) + abs(lsw + lse - 2.0 * ls);
        float g1 = (rows ? ln : lw) - lm, g2 = (rows ? ls : le) - lm;
        bool side1 = abs(g1) >= abs(g2);
        float stop = 0.25 * max(abs(g1), abs(g2));
        float mid = lm + 0.5 * (side1 ? g1 : g2);
        vec3 side = side1 ? (rows ? b : d) : (rows ? h : f);
        vec2 along = rows ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
        vec2 on = s + (rows ? vec2(0.0, 1.0) : vec2(1.0, 0.0)) * (side1 ? -0.5 : 0.5);
        // To both of the edge's ends, on the line between it and that neighbour.
        float t1 = k_step[0], t2 = k_step[0];
        float d1 = at(on - along * t1) - mid, d2 = at(on + along * t2) - mid;
        bool end1 = abs(d1) >= stop, end2 = abs(d2) >= stop;
        for (int i = 1; i < k_steps && !(end1 && end2); i++)
        {
            if (!end1)
            {
                t1 += k_step[i];
                d1 = at(on - along * t1) - mid;
                end1 = abs(d1) >= stop;
            }
            if (!end2)
            {
                t2 += k_step[i];
                d2 = at(on + along * t2) - mid;
                end2 = abs(d2) >= stop;
            }
        }
        float off = 0.5 - min(t1, t2) / (t1 + t2);
        if (((t1 < t2 ? d1 : d2) < 0.0) == (lm < mid))
        {
            off = 0.0; // the nearer end goes the same way: no step here
        }
        // A pixel that stands out by itself.
        float sub = clamp(abs((2.0 * (ln + ls + lw + le) + lnw + lne + lsw + lse) / 12.0 - lm) / range, 0.0, 1.0);
        sub = (-2.0 * sub + 3.0) * sub * sub;
        off = max(off, sub * sub * 0.6 * e.a);
        res = mix(res, mix(e.rgb, side, off), amount);
    }
    out_colour = vec4(res, lin.z > 0.0 ? 1.0 : texelFetch(scene, clamp(ivec2(gl_FragCoord.xy * inv.zw * size.xy), ivec2(0), ivec2(size.xy) - 1), 0).a);
}
