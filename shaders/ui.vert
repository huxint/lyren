#version 460
#extension GL_GOOGLE_include_directive : require
#include "prim.glsl"

layout(location = 0) out vec2 v_pos;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out uint v_index;
layout(location = 3) flat out vec4 v_extra;

void main() {
    Prim p = pc.prims.p[gl_InstanceIndex];
    vec2 c = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    uint kind = p.info.x;
    vec4 r = p.rect;
    vec4 extra = vec4(0.0);
    if (kind == KIND_RECT || kind == KIND_SHADOW || kind == KIND_IMAGE) {
        float pad = kind == KIND_SHADOW ? 3.0 * p.params.y : 1.0;
        if (p.params.w != 0.0) {
            float ca = cos(p.params.w), sa = sin(p.params.w);
            vec2 hs = r.zw * 0.5;
            vec2 rot_hs = vec2(abs(ca) * hs.x + abs(sa) * hs.y, abs(sa) * hs.x + abs(ca) * hs.y);
            vec2 ctr = r.xy + hs;
            r = vec4(ctr - rot_hs - pad, (rot_hs + pad) * 2.0);
            extra = vec4(ca, sa, 0.0, 0.0);
        } else {
            r += vec4(-pad, -pad, 2.0 * pad, 2.0 * pad);
        }
    } else if (kind != KIND_GLYPH || (p.info.z & FLAG_OUTLINE) != 0u) {
        float pad = kind == KIND_GLYPH ? p.params.z + 1.0 : 1.0;
        r += vec4(-pad, -pad, 2.0 * pad, 2.0 * pad);
    }
    vec2 q0 = max(r.xy, p.clip.xy);
    vec2 q1 = min(r.xy + r.zw, p.clip.zw);
    if (q0.x >= q1.x || q0.y >= q1.y) {
        gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
        v_pos = vec2(0.0);
        v_uv = vec2(0.0);
        v_index = gl_InstanceIndex;
        v_extra = vec4(0.0);
        return;
    }
    vec2 pos = mix(q0, q1, c);
    v_pos = pos;
    v_uv = mix(p.uv.xy, p.uv.zw, (pos - p.rect.xy) / max(p.rect.zw, vec2(1e-5)));
    v_index = gl_InstanceIndex;
    if (kind == KIND_ARC) {
        float mid = p.params.y + p.params.z * 0.5;
        float half_sweep = min(p.params.z * 0.5, 3.14159265);
        extra = vec4(cos(mid), sin(mid), sin(half_sweep), cos(half_sweep));
    } else if (kind == KIND_GLYPH && (p.info.z & FLAG_OUTLINE) != 0u) {
        extra.xy = p.params.z * (p.uv.zw - p.uv.xy) / p.rect.zw;
    } else if (kind == KIND_GLYPH && (p.info.z & FLAG_GRADIENT) == 0u) {
        vec3 fg = clamp(p.color.rgb / max(p.color.a, 1e-4), 0.0, 1.0);
        extra.x = mix(0.96, 1.22, dot(fg, vec3(0.2126, 0.7152, 0.0722)));
    }
    v_extra = extra;
    gl_Position = vec4(pos / pc.screen * 2.0 - 1.0, 0.0, 1.0);
}
