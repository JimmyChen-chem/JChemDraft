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
} ubo;

// Per-instance attributes (80 bytes = 5 x vec4)
layout(location = 0) in vec4 i_p0r0;   // xyz = world p0 (Angstrom), w = r0
layout(location = 1) in vec4 i_p1r1;   // xyz = world p1 (Angstrom), w = r1
layout(location = 2) in vec4 i_colorA; // rgba at p0
layout(location = 3) in vec4 i_colorB; // rgba at p1
layout(location = 4) in vec4 i_meta;   // x = kind (0=flat cyl, 1=capsule, 2=cone), y = selected, z = dashCount, w = unused

layout(location = 0) out vec3 v_viewSamplePos;
layout(location = 1) flat out vec4 v_p0r0View;
layout(location = 2) flat out vec4 v_p1r1View;
layout(location = 3) flat out vec4 v_colorA;
layout(location = 4) flat out vec4 v_colorB;
layout(location = 5) flat out vec4 v_meta;

void main() {
    // 12 triangles (36 vertices) forming an oriented 3D bounding box around p0..p1 in view space
    const vec3 boxVerts[8] = vec3[8](
        vec3(-1.0, -1.0, 0.0), vec3( 1.0, -1.0, 0.0),
        vec3( 1.0,  1.0, 0.0), vec3(-1.0,  1.0, 0.0),
        vec3(-1.0, -1.0, 1.0), vec3( 1.0, -1.0, 1.0),
        vec3( 1.0,  1.0, 1.0), vec3(-1.0,  1.0, 1.0)
    );
    const int boxIdx[36] = int[36](
        0, 2, 1,  0, 3, 2, // bottom (z=0)
        4, 5, 6,  4, 6, 7, // top (z=1)
        0, 1, 5,  0, 5, 4, // -y
        1, 2, 6,  1, 6, 5, // +x
        2, 3, 7,  2, 7, 6, // +y
        3, 0, 4,  3, 4, 7  // -x
    );

    vec3 p0 = (ubo.viewMatrix * vec4(i_p0r0.xyz, 1.0)).xyz;
    vec3 p1 = (ubo.viewMatrix * vec4(i_p1r1.xyz, 1.0)).xyz;
    float r0 = max(0.002, i_p0r0.w);
    float r1 = max(0.0, i_p1r1.w);
    float maxR = max(r0, r1) * 1.12;

    vec3 axis = p1 - p0;
    float len = length(axis);
    vec3 wDir = (len > 1e-5) ? (axis / len) : vec3(0.0, 0.0, 1.0);
    vec3 helper = (abs(wDir.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
    vec3 uDir = normalize(cross(helper, wDir));
    vec3 vDir = cross(wDir, uDir);

    float padEnd = (int(floor(i_meta.x + 0.5)) == 1) ? maxR : (maxR * 0.06);
    vec3 c = boxVerts[boxIdx[gl_VertexIndex]];
    float zAlong = mix(-padEnd, len + padEnd, c.z);
    vec3 vPos = p0 + wDir * zAlong + (uDir * c.x + vDir * c.y) * maxR;

    gl_Position = ubo.projMatrix * vec4(vPos, 1.0);
    v_viewSamplePos = vPos;
    v_p0r0View = vec4(p0, r0);
    v_p1r1View = vec4(p1, r1);
    v_colorA = i_colorA;
    v_colorB = i_colorB;
    v_meta = i_meta;
}
