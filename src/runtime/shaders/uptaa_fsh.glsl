#version 460
// o2n-local: the temporal pass of scene_taa (src/runtime/nvn_taa.c). Every
// frame's scene is drawn a part of a texel aside; this gathers the frames at
// the picture's full size: the new frame's texels around the output pixel,
// weighted by their distance, joined to last frame's result fetched from
// where the camera's motion says this spot was, and kept within the colours
// found around the pixel now, so what moved by itself leaves no trail.

layout (location = 0) out vec4 out_colour;
layout (binding = 0) uniform sampler2D scene;
layout (binding = 1) uniform sampler2D depth;
layout (binding = 2) uniform sampler2D past;
layout (std140, binding = 0) uniform Taa {
    vec4 size; // the scene's and the picture's size
    vec4 inv;  // 1 / those
    vec4 par;  // the scene's shift (texels), the new frame's share (1: no
               // history), +1: a smaller depth is closer, -1: a larger one
    vec4 m[4]; // rows: last frame's clip position from this frame's
    vec4 dz;   // clip z = depth * x + y; z: the sharpening's strength
    vec4 lin;  // view depth = y / (clip z + x)
    vec4 ext;  // the new frame's share in motion, and of what changes close by;
               // up to which view depth; per deviation the past is off
};

vec3 enc(vec3 c)
{
    return vec3(dot(c, vec3(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b),
                dot(c, vec3(-0.25, 0.5, -0.25)));
}

vec3 dec(vec3 c)
{
    float t = c.x - c.z;
    return vec3(t + c.y, c.x + c.z, t - c.y);
}

// Catmull-Rom in five bilinear taps (the corners left out).
vec3 fetch_past(vec2 uv)
{
    vec2 p = uv * size.zw;
    vec2 c = floor(p - 0.5) + 0.5;
    vec2 f = p - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (c - 1.0) * inv.zw;
    vec2 t3 = (c + 2.0) * inv.zw;
    vec2 t12 = (c + w2 / w12) * inv.zw;
    float a = w12.x * w0.y, b = w0.x * w12.y, e = w12.x * w12.y, g = w3.x * w12.y,
          h = w12.x * w3.y;
    vec3 s = textureLod(past, vec2(t12.x, t0.y), 0.0).rgb * a +
             textureLod(past, vec2(t0.x, t12.y), 0.0).rgb * b +
             textureLod(past, t12, 0.0).rgb * e +
             textureLod(past, vec2(t3.x, t12.y), 0.0).rgb * g +
             textureLod(past, vec2(t12.x, t3.y), 0.0).rgb * h;
    return max(s / (a + b + e + g + h), vec3(0.0));
}

void main()
{
    vec2 uv = gl_FragCoord.xy * inv.zw;
    vec2 p = uv * size.xy + par.xy;
    ivec2 ic = ivec2(floor(p));
    vec2 f = p - vec2(ic) - 0.5;
    ivec2 top = ivec2(size.xy) - 1;
    vec3 dx = vec3(-1.0, 0.0, 1.0) - f.x, dy = vec3(-1.0, 0.0, 1.0) - f.y;
    vec3 wx = exp(-2.0 * dx * dx), wy = exp(-2.0 * dy * dy);
    vec3 tx = max(1.0 - abs(dx), 0.0), ty = max(1.0 - abs(dy), 0.0), plain = vec3(0.0);
    vec3 sum = vec3(0.0), m1 = vec3(0.0), m2 = vec3(0.0), lo = vec3(8.0), hi = vec3(-8.0);
    for (int y = 0; y < 3; y++)
    {
        for (int x = 0; x < 3; x++)
        {
            ivec2 t = clamp(ic + ivec2(x - 1, y - 1), ivec2(0), top);
            vec3 s = enc(texelFetch(scene, t, 0).rgb);
            sum += s * (wx[x] * wy[y]);
            plain += s * (tx[x] * ty[y]); // the frame by itself: bilinear, sharper
            m1 += s;
            m2 += s * s;
            lo = min(lo, s);
            hi = max(hi, s);
        }
    }
    vec3 now = sum / ((wx.x + wx.y + wx.z) * (wy.x + wy.y + wy.z));
    float share = par.z;
    if (share < 1.0)
    {
        // The closest of the depths around: an edge moves with its front.
        vec4 near = textureGather(depth, p * inv.xy, 0) * par.w;
        float d = min(min(near.x, near.y), min(near.z, near.w));
        vec4 clip = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d * par.w * dz.x + dz.y, 1.0);
        float w = dot(m[3], clip);
        vec2 was = vec2(dot(m[0], clip), -dot(m[1], clip)) / w * 0.5 + 0.5;
        if (w <= 0.0 || was.x <= 0.0 || was.y <= 0.0 || was.x >= 1.0 || was.y >= 1.0)
        {
            share = 1.0;
        }
        else
        {
            float speed = length((was - uv) * size.zw);
            vec3 mid = m1 / 9.0;
            vec3 dev = sqrt(max(m2 / 9.0 - mid * mid, vec3(0.0)));
            float run = clamp(speed * 0.2 - 0.05, 0.0, 1.0);
            float room = mix(1.6, 1.0, run);
            vec3 a = max(min(mid - dev * room, now), lo), b = min(max(mid + dev * room, now), hi);
            vec3 h = enc(fetch_past(was));
            vec3 hc = clamp(h, a, b);
            // In motion the past, fetched again and again, only blurs: the new
            // frame leads there, where the past is far from what is here now (a
            // trail), and where something close to the camera changes.
            vec3 off = abs(h - hc) / (dev + 0.02), now_off = abs(h - now) / (dev + 0.02);
            float reach = lin.y / (dz.y + d * par.w * dz.x + lin.x);
            float close = 1.0 - smoothstep(ext.z, ext.z * 1.8, reach);
            share = mix(share, max(share, ext.x), run);
            share = max(share, min(max(off.x, max(off.y, off.z)) * ext.w, 1.0));
            share = max(share, ext.y * close * smoothstep(0.4, 1.1, max(now_off.x, max(now_off.y, now_off.z))));
            if (speed > 1.0)
            {
                // What moves with the camera (the player's figure) stayed
                // where it was on the screen.
                vec3 k = enc(textureLod(past, uv, 0.0).rgb);
                vec3 e1 = abs(h - now), e2 = abs(k - now);
                if ((e2.x + e2.y + e2.z) * 2.0 + 0.02 < e1.x + e1.y + e1.z)
                {
                    hc = clamp(k, a, b);
                }
            }
            // A texel near the pixel's centre says more than a far one.
            share *= mix(0.6, 1.2, wx.y * wy.y);
            share = clamp(share, 0.0, 1.0);
            now = mix(hc, mix(now, plain, smoothstep(0.12, 0.5, share)), share);
        }
    }
    // Alpha: how little of the past is in it, for the second pass.
    out_colour = vec4(dec(now), smoothstep(0.12, 0.5, share));
}
