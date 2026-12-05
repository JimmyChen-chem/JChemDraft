#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform CameraUBO {
    vec2 camTopLeftPt;
    vec2 viewportSizePx;
    float pixelsPerPt;
    float ptPerPixel;
    float yFlip;
    float reserved0;
} ubo;

// Per-instance attributes (64 bytes total, 16-byte aligned)
layout(location = 0) in vec4 i_p0p1;  // (p0.x, p0.y, p1.x, p1.y) in document pt
layout(location = 1) in vec4 i_aux;   // shape-specific parameters in document pt / UV
layout(location = 2) in vec4 i_color; // RGBA
layout(location = 3) in vec4 i_meta;  // x = kind (0..7), y = extra

layout(location = 0) out vec2 v_worldPt;
layout(location = 1) out vec2 v_uv;
layout(location = 2) flat out vec4 v_p0p1;
layout(location = 3) flat out vec4 v_aux;
layout(location = 4) flat out vec4 v_color;
layout(location = 5) flat out int v_kind;
layout(location = 6) flat out float v_extra0;

void main() {
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
        vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
    );
    vec2 c = corners[gl_VertexIndex];
    int kind = int( floor(i_meta.x + 0.5) );

    vec2 p0 = i_p0p1.xy;
    vec2 p1 = i_p0p1.zw;
    float aaPad = 2.5 * ubo.ptPerPixel;

    vec2 worldPt = vec2(0.0);
    vec2 uv = vec2(0.0);

    if (kind >= 0 && kind <= 3) {
        // Oriented tight bounding quad along segment p0 -> p1
        vec2 diff = p1 - p0;
        float len = length(diff);
        vec2 dir = (len > 1e-4) ? (diff / len) : vec2(1.0, 0.0);
        vec2 nrm = vec2(-dir.y, dir.x);

        float maxHalfW = max(i_aux.x, i_aux.y);
        if (kind == 3) {
            maxHalfW = i_aux.x + abs(i_aux.y);
        }
        float ext = maxHalfW + aaPad;
        float along = mix(-ext, len + ext, c.x);
        float across = mix(-ext, ext, c.y);
        worldPt = p0 + dir * along + nrm * across;
    } else if (kind == 4) {
        // Circle / ring
        float r = i_aux.x + max(0.0, i_aux.y) + aaPad;
        worldPt = mix(p0 - vec2(r), p0 + vec2(r), c);
    } else if (kind == 5) {
        // Rounded box (pages, shadows, selection marquee, margin guides)
        float pad = max(0.0, i_aux.y) + aaPad;
        vec2 mn = min(p0, p1) - vec2(pad);
        vec2 mx = max(p0, p1) + vec2(pad);
        worldPt = mix(mn, mx, c);
    } else if (kind == 6) {
        // Triangle (analytical arrowhead / fishhook)
        vec2 p2 = i_aux.xy;
        vec2 mn = min(min(p0, p1), p2) - vec2(aaPad);
        vec2 mx = max(max(p0, p1), p2) + vec2(aaPad);
        worldPt = mix(mn, mx, c);
    } else if (kind == 8) {
        // Analytical smooth orbital teardrop lobe (uneven capsule p0 -> p1 with radii r0, r1)
        vec2 diff = p1 - p0;
        float len = length(diff);
        vec2 dir = (len > 1e-4) ? (diff / len) : vec2(1.0, 0.0);
        vec2 nrm = vec2(-dir.y, dir.x);
        float maxR = max(i_aux.x, i_aux.y) + max(0.0, i_aux.z) + aaPad;
        float along = mix(-maxR, len + maxR, c.x);
        float across = mix(-maxR, maxR, c.y);
        worldPt = p0 + dir * along + nrm * across;
    } else if (kind == 9) {
        // Analytical rotated ellipse / oval / torus collar (p0 = center, p1 = radii, i_aux.x = strokeHalfW, i_aux.z = angleRad)
        float pad = max(0.0, i_aux.x) + aaPad;
        vec2 ext = p1 + vec2(pad);
        vec2 local = mix(-ext, ext, c);
        float cs = cos(i_aux.z);
        float sn = sin(i_aux.z);
        worldPt = p0 + vec2(local.x * cs - local.y * sn, local.x * sn + local.y * cs);
    } else {
        // kind == 7: SDF glyph quad (supports arbitrary 2D rotation `i_meta.y` around pivot `i_meta.zw`!)
        vec2 mn = min(p0, p1);
        vec2 mx = max(p0, p1);
        vec2 unrotPt = mix(mn, mx, c);
        if (abs(i_meta.y) > 1e-4) {
            float cs = cos(i_meta.y);
            float sn = sin(i_meta.y);
            vec2 rel = unrotPt - i_meta.zw;
            worldPt = i_meta.zw + vec2(rel.x * cs - rel.y * sn, rel.x * sn + rel.y * cs);
        } else {
            worldPt = unrotPt;
        }
        uv = mix(i_aux.xy, i_aux.zw, c);
    }

    vec2 screenPx = (worldPt - ubo.camTopLeftPt) * ubo.pixelsPerPt;
    vec2 ndc = (screenPx / max(ubo.viewportSizePx, vec2(1.0))) * 2.0 - 1.0;
    ndc.y *= ubo.yFlip;

    gl_Position = vec4(ndc, 0.0, 1.0);
    v_worldPt = worldPt;
    v_uv = uv;
    v_p0p1 = i_p0p1;
    v_aux = i_aux;
    v_color = i_color;
    v_kind = kind;
    v_extra0 = i_meta.y;
}
