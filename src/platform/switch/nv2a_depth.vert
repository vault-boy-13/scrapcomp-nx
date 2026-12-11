#version 460

layout(location = 0) in vec4 v0;
layout(std140, binding = 0) uniform VsU {
    vec4 u_surf;
    vec4 u_m[4];
    vec4 u_vpoff;
    vec2 u_aa;
    int u_xform;
    float u_snap_y;
};

// Keep the fixed-function position path from gl_vsh.c, including NV2A
// subpixel snapping, deko3d Y orientation and the 0..1 depth range.
vec2 nv2a_snap(vec2 sw, float w) {
    if (w <= 0.0) return sw;
    vec2 h = vec2(0.5) - vec2(u_surf.w, u_snap_y);
    vec2 p = trunc(sw / w * 16.0) / 16.0;
    vec2 f = p - floor(p);
    vec2 c = f - vec2(greaterThan(f, vec2(0.5)));
    vec2 d = clamp(vec2(0.0), c - h, c + h - 1.0 / 64.0);
    return (p - d) * w;
}

vec4 nv2a_clip(vec3 sw, float w) {
    float z = sw.z * u_surf.z;
    sw.xy = nv2a_snap(sw.xy, w);
    return vec4(sw.x * u_surf.x - w, sw.y * u_surf.y - w,
                w > 0.0 ? clamp(z, 0.0, w) : z, w);
}

void main() {
    if (u_xform == 1) {
        vec4 clip = vec4(dot(u_m[0], v0), dot(u_m[1], v0),
                         dot(u_m[2], v0), dot(u_m[3], v0));
        float w = abs(clip.w) < 1e-6 ? 1e-6 : clip.w;
        vec3 sw = clip.xyz + u_vpoff.xyz * w;
        sw.xy *= u_aa;
        gl_Position = nv2a_clip(sw, w);
    } else {
        float w = (v0.w > 0.0) ? 1.0 / v0.w : 1.0;
        gl_Position = nv2a_clip(v0.xyz * w, w);
    }
    gl_Position.y = -gl_Position.y;
}
