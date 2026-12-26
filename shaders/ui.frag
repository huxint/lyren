#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "prim.glsl"

layout(constant_id = 0) const bool k_dither = true;
layout(set = 0, binding = 0) uniform sampler2D textures[];

layout(location = 0) in vec2 v_pos;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in uint v_index;
layout(location = 3) flat in vec4 v_extra;
layout(location = 0) out vec4 o;

// Signed distance to a continuous-curvature rounded rectangle centred at the origin (y down).
// Straight-edged corners use a G2 cubic superellipse whose 45-degree apex matches a circle of radius rad,
// blending smoothly to an exact Euclidean circle as rad approaches min(half_size.x, half_size.y).
float sd_rrect(vec2 p, vec2 half_size, vec4 r) {
    float rad = p.x < 0.0 ? (p.y < 0.0 ? r.x : r.w) : (p.y < 0.0 ? r.y : r.z);
    float min_half = max(min(half_size.x, half_size.y), 0.0);
    float r0 = clamp(rad, 0.0, min_half);
    if (r0 <= 0.0) {
        vec2 d = abs(p) - half_size;
        return min(max(d.x, d.y), 0.0) + length(max(d, 0.0));
    }
    vec2 d = abs(p) - half_size;
    // For n in [2, 3], a / r0 = (1 - 2^-0.5) / (1 - 2^(-1/n)) <= 1.41975; outside the corner box a cancels out.
    if (d.x <= -r0 * 1.42 || d.y <= -r0 * 1.42) {
        return max(d.x, d.y);
    }
    float s = smoothstep(0.0, 0.4, 1.0 - r0 / min_half);
    float n = 2.0 + s;
    float a = s > 0.0 ? r0 * (1.0 - 0.70710678) / (1.0 - exp2(-1.0 / n)) : r0;
    vec2 q = d + a;
    if (q.x <= 0.0 || q.y <= 0.0) {
        return max(q.x, q.y) - a;
    }
    if (s <= 0.0) {
        return length(q) - r0;
    }
    float scale = max(q.x, q.y);
    vec2 u = q / scale;
    float norm_n = pow(pow(u.x, n) + pow(u.y, n), 1.0 / n);
    float m = scale * norm_n;
    float grad = length(pow(u / norm_n, vec2(n - 1.0)));
    return (m - a) / mix(1.0, grad, clamp(m / a, 0.0, 1.0));
}

float unpack_feather(uint b) {
    uint e = b >> 5u;
    return e > 1u ? float((32u | (b & 31u)) << (e - 1u)) : float(b);
}

// Deterministic Interleaved Gradient Noise in [-0.5, 0.5] for sub-LSB 8-bit UNORM anti-banding.
float ign(vec2 px) {
    return fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715)))) - 0.5;
}
vec4 dither(vec4 c, float cov) {
    if (!k_dither) {
        return c;
    }
    float w = cov * smoothstep(0.0, 2.0 / 255.0, c.a);
    vec2 px = floor(gl_FragCoord.xy);
    float na = (ign(px + vec2(17.0, 31.0)) / 255.0) * w * step(c.a, 0.999);
    float a = clamp(c.a + na, 0.0, 1.0);
    vec3 rgb = c.rgb * (c.a > 1e-5 ? a / c.a : 0.0);
    float nr = (ign(px) / 255.0) * w;
    rgb = clamp(rgb + nr * smoothstep(0.0, 1.5 / 255.0, rgb), vec3(0.0), vec3(a));
    return vec4(rgb, a);
}

// Gaussian-blurred rounded box, after Evan Wallace's "fast rounded rectangle shadows".
float gaussian(float x, float sigma) {
    return exp(-(x * x) / (2.0 * sigma * sigma)) / (2.5066283 * sigma);
}
vec2 erf(vec2 x) {
    vec2 s = sign(x), a = abs(x);
    x = 1.0 + (0.278393 + (0.230389 + 0.078108 * (a * a)) * a) * a;
    x *= x;
    return s - s / (x * x);
}
float shadow_x(float x, float y, float sigma, float corner, vec2 half_size) {
    float delta = min(half_size.y - corner - abs(y), 0.0);
    float curved = half_size.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
    vec2 integral = 0.5 + 0.5 * erf((x + vec2(-curved, curved)) * (0.70710678 / sigma));
    return integral.y - integral.x;
}
float rounded_box_shadow(vec2 p, vec2 half_size, float sigma, float corner) {
    corner = clamp(corner, 0.0, max(min(half_size.x, half_size.y), 0.0));
    float low = p.y - half_size.y, high = p.y + half_size.y;
    float start = clamp(-3.0 * sigma, low, high), end = clamp(3.0 * sigma, low, high);
    float step = (end - start) / 4.0, y = start + step * 0.5, value = 0.0;
    for (int i = 0; i < 4; i++) {
        value += shadow_x(p.x, p.y - y, sigma, corner, half_size) * gaussian(y, sigma) * step;
        y += step;
    }
    return value;
}

// Arc of radius ra and half-thickness rb with round caps, symmetric around +y; sc = sin/cos of half the aperture.
float sd_arc(vec2 p, vec2 sc, float ra, float rb) {
    p.x = abs(p.x);
    return ((sc.y * p.x > sc.x * p.y) ? length(p - sc * ra) : abs(length(p) - ra)) - rb;
}

// Clamp outline taps to the centre of the empty texels around this glyph, away from its atlas neighbours.
float glyph_cov(uint atlas, vec4 cell, vec2 uv) {
    return texture(textures[nonuniformEXT(atlas)], clamp(uv, cell.xy, cell.zw)).r;
}

float glyph_outline(Prim p) {
    const float d = 0.70710678;
    const vec2 dirs[] = vec2[](vec2(1, 0), vec2(d, d), vec2(0, 1), vec2(-d, d), vec2(-1, 0), vec2(-d, -d), vec2(0, -1), vec2(d, -d));
    vec2 border = 0.5 / vec2(textureSize(textures[nonuniformEXT(p.info.y)], 0));
    vec4 cell = p.uv + vec4(-border, border);
    float cov = glyph_cov(p.info.y, cell, v_uv);
    float edge = 0.0;
    for (int i = 0; i < dirs.length(); ++i) {
        vec2 offset = dirs[i] * v_extra.xy;
        edge = max(edge, max(glyph_cov(p.info.y, cell, v_uv + offset * 0.5), glyph_cov(p.info.y, cell, v_uv + offset) * 0.7));
    }
    // Leave the interior clear so translucent words keep their colour.
    return edge * (1.0 - cov);
}

void main() {
    Prim p = pc.prims.p[v_index];
    vec2 half_size = p.rect.zw * 0.5;
    vec2 local = v_pos - p.rect.xy - half_size;
    uint kind = p.info.x;
    if ((kind == KIND_RECT || kind == KIND_SHADOW || kind == KIND_IMAGE) && p.params.w != 0.0) {
        local = vec2(v_extra.x * local.x + v_extra.y * local.y, -v_extra.y * local.x + v_extra.x * local.y);
    }
    if (kind == KIND_RECT) {
        float d = sd_rrect(local, half_size, p.radii);
        float cov = clamp(0.5 - d, 0.0, 1.0);
        if ((p.info.z & FLAG_GRADIENT) != 0u) {
            o = dither(mix(p.color, p.color2, clamp(local.y / p.rect.w + 0.5, 0.0, 1.0)) * cov, cov);
        } else if ((p.info.z & FLAG_HGRADIENT) != 0u) {
            o = dither(mix(p.color, p.color2, clamp(local.x / p.rect.z + 0.5, 0.0, 1.0)) * cov, cov);
        } else if ((p.info.z & FLAG_SHIMMER) != 0u) {
            float t = 1.0 - clamp(abs(dot(v_pos, p.params.xy) - p.params.z), 0.0, 1.0);
            float sheen = t * t * t * (t * (6.0 * t - 15.0) + 10.0);
            o = dither(mix(p.color, p.color2, sheen) * cov, cov);
        } else if (p.params.x > 0.0) {
            float inner = clamp(0.5 - d - p.params.x, 0.0, 1.0);
            o = p.color * inner + p.color2 * (cov - inner);
        } else {
            o = p.color * cov;
        }
    } else if (kind == KIND_SHADOW) {
        float mask = 1.0;
        if ((p.info.z & FLAG_CUTOUT) != 0u) {
            mask = clamp(0.5 + sd_rrect(local, half_size, p.radii), 0.0, 1.0);
            if (mask <= 0.0) {
                discard;
            }
        }
        o = dither(p.color * (rounded_box_shadow(local, half_size, p.params.y, p.radii.x) * mask), mask);
    } else if (kind == KIND_GLYPH) {
        vec4 c = p.color;
        // A horizontal wipe: colour left of params.x, color2 right of it, blended over ±params.y.
        if ((p.info.z & FLAG_GRADIENT) != 0u) {
            c = mix(p.color, p.color2, smoothstep(p.params.x - p.params.y, p.params.x + p.params.y, v_pos.x));
        }
        bool outline = (p.info.z & FLAG_OUTLINE) != 0u;
        float cov = outline ? glyph_outline(p) : texture(textures[nonuniformEXT(p.info.y)], v_uv).r;
        if (outline || cov <= 0.0 || cov >= 1.0) {
            o = c * cov;
        } else {
            float gamma = v_extra.x;
            if ((p.info.z & FLAG_GRADIENT) != 0u) {
                vec3 fg = clamp(c.rgb / max(c.a, 1e-4), 0.0, 1.0);
                gamma = mix(0.96, 1.22, dot(fg, vec3(0.2126, 0.7152, 0.0722)));
            }
            o = c * pow(cov, gamma);
        }
    } else if (kind == KIND_ARC) {
        // Rotate so the middle of the arc points up (+y with y flipped to point up).
        vec2 q = vec2(local.x, -local.y);
        q = vec2(v_extra.x * q.x - v_extra.y * q.y, v_extra.y * q.x + v_extra.x * q.y);
        float d = sd_arc(q, v_extra.zw, min(half_size.x, half_size.y) - p.params.x * 0.5, p.params.x * 0.5);
        o = p.color * clamp(0.5 - d, 0.0, 1.0);
    } else if (kind == KIND_WAVE) {
        // A single stroke joins the played wave to the flat tail, including when paused.
        // Optional uv.yz ([from, to) offsets from rect.x) restricts drawing to a sub-span on the same curve.
        float th = p.params.x, amp = p.params.y, k = 6.2831853 / p.params.z;
        float x0 = p.rect.x + th * 0.5, x1 = p.rect.x + p.rect.z - th * 0.5;
        float seg_l = p.rect.x + p.uv.y, seg_r = p.rect.x + p.uv.z;
        bool sub = p.uv.z > p.uv.y;
        float cap = sub ? min(th, seg_r - seg_l) * 0.5 : th * 0.5;
        float s0 = sub ? clamp(seg_l + cap, x0, x1) : x0;
        float s1 = sub ? clamp(seg_r - cap, s0, x1) : x1;
        float at = p.rect.x + p.uv.x, end = clamp(at, x0, x1), span = end - x0;
        float x = clamp(v_pos.x, s0, s1), y = p.rect.y + half_size.y, slope = 0.0;
        amp *= smoothstep(0.0, 2.0 * p.params.z, span);
        if (amp > 0.0 && x < end) {
            float taper = min(p.params.z, span * 0.5);
            vec2 t = clamp(vec2(x - x0, end - x) / taper, 0.0, 1.0);
            // Quintic smootherstep has zero first and second derivatives at both ends.
            vec2 e = t * t * t * (t * (6.0 * t - 15.0) + 10.0);
            vec2 de = 30.0 * t * t * (t - 1.0) * (t - 1.0) / taper;
            float envelope = e.x * e.y, derivative = de.x * e.y - e.x * de.y;
            float s = (x - x0) * k + p.params.w;
            y -= amp * envelope * sin(s);
            slope = amp * (derivative * sin(s) + envelope * k * cos(s));
        }
        // A pluck: a bump around radii.x, radii.z wide and radii.y high, which the caller swings and lets die away.
        // The stroke stays pinned at both ends.
        if (p.radii.y != 0.0) {
            float u = (x - p.rect.x - p.radii.x) / p.radii.z;
            vec2 t = clamp(vec2(x - x0, x1 - x) / (2.0 * p.radii.z), 0.0, 1.0);
            vec2 e = t * t * (3.0 - 2.0 * t), de = 3.0 * t * (1.0 - t) / p.radii.z;
            float pin = e.x * e.y, derivative = de.x * e.y - e.x * de.y;
            float bump = p.radii.y * exp(-u * u);
            y -= bump * pin;
            slope += bump * (derivative - 2.0 * u * pin / p.radii.z);
        }
        float d = (x != v_pos.x ? length(v_pos - vec2(x, y)) : abs(v_pos.y - y) / sqrt(1.0 + slope * slope)) - th * 0.5;
        if (sub) {
            d = max(d, max(seg_l - v_pos.x, v_pos.x - seg_r));
        }
        float played = clamp(at - v_pos.x + 0.5, 0.0, 1.0);
        o = mix(p.color2, p.color, played) * clamp(0.5 - d, 0.0, 1.0);
    } else {
        float cov = clamp(0.5 - sd_rrect(local, half_size, p.radii), 0.0, 1.0);
        vec2 sz = max(p.rect.zw, vec2(1.0));
        vec2 pad = min(vec2(0.5) / sz, vec2(0.5));
        vec2 uv = mix(p.uv.xy, p.uv.zw, clamp((local + half_size) / sz, pad, vec2(1.0) - pad));
        o = texture(textures[nonuniformEXT(p.info.y)], uv) * p.color * cov;
        if (p.color.a < 0.95 || (p.info.z & FLAG_GRADIENT) != 0u) {
            o = dither(o, cov);
        }
    }
    if (p.info.w != 0u) {
        float ft = unpack_feather(p.info.w & 0xffu);
        float fb = unpack_feather((p.info.w >> 16u) & 0xffu);
        float mask = 1.0;
        if (ft > 0.0) {
            float ot = ft * float((p.info.w >> 8u) & 0xffu) * (1.0 / 256.0);
            mask *= smoothstep(0.0, ft, v_pos.y - (p.clip.y - ot));
        }
        if (fb > 0.0) {
            float ob = fb * float(p.info.w >> 24u) * (1.0 / 256.0);
            mask *= smoothstep(0.0, fb, (p.clip.w + ob) - v_pos.y);
        }
        o *= mask;
    }
}
