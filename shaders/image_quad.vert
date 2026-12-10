#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, set = 0, binding = 0) uniform CameraUBO {
    vec2 camTopLeftPt;
    vec2 viewportSizePx;
    float pixelsPerPt;
    float ptPerPixel;
    float yFlip;
    float reserved0;
} ubo;

layout(push_constant) uniform ImagePush {
    vec4 rectMinMax; // (minX, minY, maxX, maxY) in document pt
    vec4 params;     // x = rotationRad, y = opacity, z = 0, w = 0
} pc;

layout(location = 0) out vec2 v_uv;
layout(location = 1) flat out float v_opacity;

void main() {
    const vec2 corners[6] = vec2[6](
        vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
        vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
    );
    vec2 c = corners[gl_VertexIndex];
    vec2 mn = min(pc.rectMinMax.xy, pc.rectMinMax.zw);
    vec2 mx = max(pc.rectMinMax.xy, pc.rectMinMax.zw);
    vec2 worldPt = mix(mn, mx, c);

    float ang = pc.params.x;
    if (abs(ang) > 1e-4) {
        vec2 center = 0.5 * (mn + mx);
        vec2 rel = worldPt - center;
        float cs = cos(ang);
        float sn = sin(ang);
        worldPt = center + vec2(rel.x * cs - rel.y * sn, rel.x * sn + rel.y * cs);
    }

    vec2 screenPx = (worldPt - ubo.camTopLeftPt) * ubo.pixelsPerPt;
    vec2 ndc = (screenPx / max(ubo.viewportSizePx, vec2(1.0))) * 2.0 - 1.0;
    ndc.y *= ubo.yFlip;

    gl_Position = vec4(ndc, 0.0, 1.0);
    v_uv = c;
    v_opacity = pc.params.y;
}
