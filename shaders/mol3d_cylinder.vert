#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform Mol3DSceneUBO {
    mat4 viewMatrix;
    mat4 projMatrix;
    mat4 invProjMatrix;
    vec4 viewportAndNearFar;
    vec4 cameraParams;
    vec4 lightDirAndAmbient;
    vec4 materialParams;
    vec4 bgAndFogColor;
    vec4 vmdMatParams0;
    vec4 vmdMatParams1;
} ubo;

// Per-instance attributes (80 bytes = 5 x vec4)
layout(location = 0) in vec4 i_p0r0;   // xyz = world p0 (Angstrom), w = r0
layout(location = 1) in vec4 i_p1r1;   // xyz = world p1 (Angstrom), w = r1
layout(location = 2) in vec4 i_colorA; // rgba at p0
layout(location = 3) in vec4 i_colorB; // rgba at p1
layout(location = 4) in vec4 i_meta;   // x = kind (0=flat cyl, 1=capsule, 2=cone), y = selected, z = dashCount, w = endpointAO

layout(location = 0) out vec3 v_viewSamplePos;
layout(location = 1) flat out vec4 v_p0r0View;
layout(location = 2) flat out vec4 v_p1r1View;
layout(location = 3) flat out vec4 v_colorA;
layout(location = 4) flat out vec4 v_colorB;
layout(location = 5) flat out vec4 v_meta;

void main() {
    vec3 p0 = (ubo.viewMatrix * vec4(i_p0r0.xyz, 1.0)).xyz;
    vec3 p1 = (ubo.viewMatrix * vec4(i_p1r1.xyz, 1.0)).xyz;
    float r0 = max(0.002, i_p0r0.w);
    float r1 = max(0.0, i_p1r1.w);
    float maxR = max(r0, r1) * 1.15;

    vec3 axis = p1 - p0;
    float len = length(axis);
    vec3 wDir = (len > 1e-5) ? (axis / len) : vec3(0.0, 0.0, 1.0);
    vec3 helper = (abs(wDir.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 uDir = normalize(cross(helper, wDir));
    vec3 vDir = cross(wDir, uDir);

    float padEnd = (int(floor(i_meta.x + 0.5)) == 1) ? maxR : (maxR * 0.08);
    vec3 corners[8];
    const vec3 boxSigns[8] = vec3[8](
        vec3(-1.0, -1.0, 0.0), vec3( 1.0, -1.0, 0.0),
        vec3( 1.0,  1.0, 0.0), vec3(-1.0,  1.0, 0.0),
        vec3(-1.0, -1.0, 1.0), vec3( 1.0, -1.0, 1.0),
        vec3( 1.0,  1.0, 1.0), vec3(-1.0,  1.0, 1.0)
    );
    for (int i = 0; i < 8; ++i) {
        float zAlong = mix(-padEnd, len + padEnd, boxSigns[i].z);
        corners[i] = p0 + wDir * zAlong + (uDir * boxSigns[i].x + vDir * boxSigns[i].y) * maxR;
    }

    vec2 ndcMin = vec2( 1e9);
    vec2 ndcMax = vec2(-1e9);
    bool anyVisible = false;
    bool isOrtho = (ubo.cameraParams.x > 0.5);
    float nearZ = max(0.01, ubo.viewportAndNearFar.z);

    if (isOrtho) {
        for (int i = 0; i < 8; ++i) {
            vec4 clip = ubo.projMatrix * vec4(corners[i], 1.0);
            vec2 ndc = clip.xy / max(1e-6, abs(clip.w));
            ndcMin = min(ndcMin, ndc);
            ndcMax = max(ndcMax, ndc);
            anyVisible = true;
        }
    } else {
        for (int i = 0; i < 8; ++i) {
            if (corners[i].z <= -nearZ) {
                vec4 clip = ubo.projMatrix * vec4(corners[i], 1.0);
                if (clip.w > 1e-6) {
                    vec2 ndc = clip.xy / clip.w;
                    ndcMin = min(ndcMin, ndc);
                    ndcMax = max(ndcMax, ndc);
                    anyVisible = true;
                }
            }
        }
        // Clip the 12 oriented bounding-box edges against the camera near plane so cylinders crossing nearZ stay bounded
        const ivec2 boxEdges[12] = ivec2[12](
            ivec2(0, 1), ivec2(1, 2), ivec2(2, 3), ivec2(3, 0),
            ivec2(4, 5), ivec2(5, 6), ivec2(6, 7), ivec2(7, 4),
            ivec2(0, 4), ivec2(1, 5), ivec2(2, 6), ivec2(3, 7)
        );
        for (int e = 0; e < 12; ++e) {
            vec3 a = corners[boxEdges[e].x];
            vec3 b = corners[boxEdges[e].y];
            bool aIn = (a.z <= -nearZ);
            bool bIn = (b.z <= -nearZ);
            if (aIn != bIn) {
                float denom = b.z - a.z;
                if (abs(denom) > 1e-6) {
                    float t = clamp((-nearZ - a.z) / denom, 0.0, 1.0);
                    vec3 pClip = mix(a, b, t);
                    vec4 clip = ubo.projMatrix * vec4(pClip, 1.0);
                    if (clip.w > 1e-6) {
                        vec2 ndc = clip.xy / clip.w;
                        ndcMin = min(ndcMin, ndc);
                        ndcMax = max(ndcMax, ndc);
                        anyVisible = true;
                    }
                }
            }
        }
    }

    // Emit a single 2-triangle (6-vertex) screen-aligned bounding quad -> exact 1 fragment per pixel (zero double-blending!)
    if (!anyVisible || ndcMax.x < -1.05 || ndcMin.x > 1.05 || ndcMax.y < -1.05 || ndcMin.y > 1.05) {
        gl_Position = vec4(0.0, 0.0, -2.0, 1.0);
        v_viewSamplePos = vec3(0.0, 0.0, -1.0);
    } else {
        vec2 pxPad = 2.0 / max(ubo.viewportAndNearFar.xy, vec2(1.0));
        ndcMin = max(ndcMin - pxPad, vec2(-1.05));
        ndcMax = min(ndcMax + pxPad, vec2( 1.05));
        const vec2 quadUv[6] = vec2[6](
            vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
            vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
        );
        vec2 ndcPos = mix(ndcMin, ndcMax, quadUv[gl_VertexIndex]);
        gl_Position = vec4(ndcPos, 0.5, 1.0);
        vec4 unproj = ubo.invProjMatrix * vec4(ndcPos, 0.5, 1.0);
        v_viewSamplePos = unproj.xyz / ((abs(unproj.w) > 1e-6) ? unproj.w : 1.0);
    }

    v_p0r0View = vec4(p0, r0);
    v_p1r1View = vec4(p1, r1);
    v_colorA = i_colorA;
    v_colorB = i_colorB;
    v_meta = i_meta;
}
