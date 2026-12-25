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

    float diffStrength = max(0.0, ubo.vmdMatParams0.x);
    float metallicTint = clamp(ubo.vmdMatParams0.y, 0.0, 1.0);
    float aoStrength   = clamp(ubo.vmdMatParams1.y, 0.0, 1.0);
    int shadingMode    = int(floor(ubo.vmdMatParams1.w + 0.5));

    vec3 specCol = mix(vec3(1.0), v_color.rgb * 0.85 + vec3(0.15), metallicTint);
    float spec = 0.0;
    if (diff1 > 0.0) {
        vec3 halfSum = L1 + V;
        float halfLenSq = dot(halfSum, halfSum);
        if (halfLenSq > 1e-6) {
            vec3 H = halfSum * inversesqrt(halfLenSq);
            spec = pow(max(dot(N, H), 0.0), max(4.0, ubo.materialParams.y * 1.15)) * (ubo.materialParams.x * 1.1);
        }
    }

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = pow(1.0 - ndotv, 2.4);

    float amb = ubo.lightDirAndAmbient.w * mix(0.86, 1.14, hemi);
    float skyAo = mix(1.0, mix(0.76, 1.05, hemi), aoStrength * 0.7);
    vec3 lit = v_color.rgb * (amb + diffStrength * diff1 + diff2) * skyAo + specCol * (spec + fresnel * 0.18);

    if (shadingMode == 1) {
        float inkMask = smoothstep(0.16, 0.26, ndotv);
        lit = mix(vec3(0.08, 0.09, 0.11), lit, inkMask);
    }

    float fogStr = clamp(ubo.materialParams.w, 0.0, 1.0);
    if (fogStr > 0.001) {
        float pivotZ = max(2.0, ubo.cameraParams.z);
        float distZ = -v_posView.z;
        float fogT = clamp((distZ - pivotZ * 0.72) / max(3.5, pivotZ * 1.15), 0.0, 1.0);
        lit = mix(lit, ubo.bgAndFogColor.rgb, fogT * fogStr * 0.85);
    }

    // Subtle glass-like rim opacity boost on translucent isosurfaces so 3D lobe contours read clearly!
    float alpha = v_color.a;
    if (alpha < 0.98) {
        alpha = clamp(alpha + fresnel * 0.22 * (1.0 - alpha), 0.02, 0.96);
    }

    fragColor = vec4(clamp(lit, 0.0, 1.0), alpha);
}
