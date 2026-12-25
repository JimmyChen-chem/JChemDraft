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

// MeshVertex3D: 40 bytes (pos.xyz, normal.xyz, color.rgba)
layout(location = 0) in vec3 in_posWorld;
layout(location = 1) in vec3 in_normalWorld;
layout(location = 2) in vec4 in_color;

layout(location = 0) out vec3 v_posView;
layout(location = 1) out vec3 v_normalView;
layout(location = 2) out vec4 v_color;

void main() {
    vec4 pv = ubo.viewMatrix * vec4(in_posWorld, 1.0);
    // viewMatrix is rigid orthonormal rotation + translation
    vec3 nv = mat3(ubo.viewMatrix) * in_normalWorld;
    gl_Position = ubo.projMatrix * pv;
    v_posView = pv.xyz;
    v_normalView = nv;
    v_color = in_color;
}
