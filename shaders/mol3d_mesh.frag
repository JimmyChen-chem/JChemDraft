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

layout(location = 0) in vec3 v_posView;
layout(location = 1) in vec3 v_normalView;
layout(location = 2) in vec4 v_color;

layout(location = 0) out vec4 fragColor;

void main() {
    vec3 N = normalize(v_normalView);
    vec3 V = (ubo.cameraParams.x > 0.5)
        ? vec3(0.0, 0.0, 1.0)
        : normalize(-v_posView);

    // Two-sided smooth lighting for back-face / front-face translucent orbital & ESP surfaces
    if (dot(N, V) < 0.0) {
        N = -N;
    }

    vec3 L1 = normalize(ubo.lightDirAndAmbient.xyz);
    vec3 L2 = normalize(vec3(-0.50, -0.30, 0.80));
    float diff1 = max(dot(N, L1), 0.0);
    float diff2 = max(dot(N, L2), 0.0) * 0.28;
    float hemi = 0.5 + 0.5 * N.y;

    vec3 H = normalize(L1 + V);
    float spec = pow(max(dot(N, H), 0.0), max(8.0, ubo.materialParams.y * 1.15)) * (ubo.materialParams.x * 1.1);

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = pow(1.0 - ndotv, 2.4);

    float amb = ubo.lightDirAndAmbient.w * mix(0.86, 1.14, hemi);
    vec3 lit = v_color.rgb * (amb + 0.76 * diff1 + diff2) + vec3(spec + fresnel * 0.18);

    // Subtle glass-like rim opacity boost on translucent isosurfaces so 3D lobe contours read clearly!
    float alpha = v_color.a;
    if (alpha < 0.98) {
        alpha = clamp(alpha + fresnel * 0.22 * (1.0 - alpha), 0.02, 0.96);
    }

    fragColor = vec4(clamp(lit, 0.0, 1.0), alpha);
}
