#version 460
#extension GL_GOOGLE_include_directive : require
#include "prim.glsl"

layout(location = 0) out vec2 v_pos;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out uint v_index;

void main() {
    Prim p = pc.prims.p[gl_InstanceIndex];
    vec2 c = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    vec4 r = p.rect;
    if (p.info.x == KIND_SHADOW) {
        r += vec4(-3.0, -3.0, 6.0, 6.0) * p.params.y;
    } else if (p.info.x != KIND_GLYPH) {
        r += vec4(-1.0, -1.0, 2.0, 2.0);
    }
    vec2 q0 = max(r.xy, p.clip.xy);
    vec2 q1 = min(r.xy + r.zw, p.clip.zw);
    if (q0.x >= q1.x || q0.y >= q1.y) {
        gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
        v_pos = vec2(0.0);
        v_uv = vec2(0.0);
        v_index = gl_InstanceIndex;
        return;
    }
    vec2 pos = mix(q0, q1, c);
    v_pos = pos;
    vec2 t = (pos - r.xy) / max(r.zw, vec2(1e-5));
    v_uv = mix(p.uv.xy, p.uv.zw, t);
    v_index = gl_InstanceIndex;
    gl_Position = vec4(pos / pc.screen * 2.0 - 1.0, 0.0, 1.0);
}
