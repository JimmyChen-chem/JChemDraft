#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform Mol3DSceneUBO {
    mat4 viewMatrix;
    mat4 projMatrix;
    mat4 invProjMatrix;
    vec4 viewportAndNearFar;  // x=widthPx, y=heightPx, z=nearPlane, w=farPlane
    vec4 cameraParams;        // x=isOrtho, y=orthoHalfH, z=pivotDistView, w=silhouetteStrength
    vec4 lightDirAndAmbient;  // xyz=keyLightDirView, w=ambientStrength
    vec4 materialParams;      // x=specularStrength, y=shininess, z=rimStrength, w=depthFogStrength
    vec4 bgAndFogColor;       // rgb=fog/bg color, a=bgAlpha (0=transparent export)
    vec4 vmdMatParams0;       // x=diffuseStrength, y=metallicTint, z=opacity, w=outlineStrength
    vec4 vmdMatParams1;       // x=outlineWidth, y=aoStrength, z=transMode, w=shadingMode
} ubo;

// Per-instance attributes (48 bytes = 3 x vec4)
layout(location = 0) in vec4 i_centerRadius; // xyz = world center (Angstrom), w = radius (Angstrom)
layout(location = 1) in vec4 i_color;        // rgba
layout(location = 2) in vec4 i_meta;         // x = selected (0/1), y = highlightType, z = atomIndex, w = outlineScale

layout(location = 0) out vec3 v_viewSamplePos;
layout(location = 1) flat out vec3 v_centerView;
layout(location = 2) flat out float v_radius;
layout(location = 3) flat out vec4 v_color;
layout(location = 4) flat out vec4 v_meta;

void main() {
    const vec2 quadCorners[6] = vec2[6](
        vec2(-1.0, -1.0), vec2( 1.0, -1.0), vec2( 1.0,  1.0),
        vec2(-1.0, -1.0), vec2( 1.0,  1.0), vec2(-1.0,  1.0)
    );
    vec2 corner = quadCorners[gl_VertexIndex];

    vec3 cView = (ubo.viewMatrix * vec4(i_centerRadius.xyz, 1.0)).xyz;
    float R = max(0.005, i_centerRadius.w);
    float ringPad = (i_meta.x > 0.5) ? 1.28 : 1.06;
    float rBound = R * ringPad;

    vec3 sampleView;
    if (ubo.cameraParams.x > 0.5) {
        // Orthographic camera: view rays travel along -Z
        float zFront = cView.z + R;
        sampleView = vec3(cView.xy + corner * rBound, zFront);
    } else {
        // Perspective camera: place conservative billboard on the front tangent plane (clamped behind near plane)
        // and expand half-extent by d / sqrt(max(d^2 - R^2, eps)) so steep off-axis horizon tangents never clip.
        float nearP = max(0.02, ubo.viewportAndNearFar.z);
        float dist = length(cView);
        float absZ = abs(cView.z);
        float extent = rBound * 1.45;
        if (absZ > rBound * 1.08) {
            float denom = max(1e-4, absZ * absZ - rBound * rBound);
            extent = rBound * (absZ * (dist + length(cView.xy)) / denom) * 1.08;
        } else {
            extent = max(rBound * 4.0, nearP * 4.0);
        }
        float quadZ = min(-nearP * 1.02, cView.z + rBound);
        // Scale quad extent at quadZ relative to cView.z when cView is behind near plane
        if (cView.z < -nearP * 1.02) {
            float zScale = abs(quadZ) / max(abs(cView.z), nearP);
            sampleView = vec3(cView.xy * zScale + corner * extent * zScale, quadZ);
        } else {
            sampleView = vec3(cView.xy + corner * extent, quadZ);
        }
    }

    gl_Position = ubo.projMatrix * vec4(sampleView, 1.0);
    v_viewSamplePos = sampleView;
    v_centerView = cView;
    v_radius = R;
    v_color = i_color;
    v_meta = i_meta;
}
