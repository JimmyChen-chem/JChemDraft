#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform Mol3DSceneUBO {
    mat4 viewMatrix;
    mat4 projMatrix;
    mat4 invProjMatrix;
    vec4 viewportAndNearFar;
    vec4 cameraParams;        // x=isOrtho, y=orthoHalfH, z=stylePreset, w=silhouetteStrength
    vec4 lightDirAndAmbient;  // xyz=keyLightDirView, w=ambientStrength
    vec4 materialParams;      // x=specularStrength, y=shininess, z=rimStrength, w=depthFogStrength
    vec4 bgAndFogColor;
} ubo;

layout(location = 0) in vec3 v_viewSamplePos;
layout(location = 1) flat in vec3 v_centerView;
layout(location = 2) flat in float v_radius;
layout(location = 3) flat in vec4 v_color;
layout(location = 4) flat in vec4 v_meta;

layout(location = 0) out vec4 fragColor;

void main() {
    float rOuter = (v_meta.x > 0.5) ? (v_radius * 1.18) : v_radius;
    vec3 rd;
    vec3 hitView;
    vec3 N;
    bool insideSphere = false;

    if (ubo.cameraParams.x > 0.5) {
        // Orthographic ray along -Z evaluated in sphere-local transverse coordinates (zero far-plane cancellation!)
        rd = vec3(0.0, 0.0, -1.0);
        vec2 dxy = v_viewSamplePos.xy - v_centerView.xy;
        float d2 = dot(dxy, dxy);
        float r2 = v_radius * v_radius;
        if (d2 > r2) {
            if (v_meta.x > 0.5 && d2 <= rOuter * rOuter) {
                float hz = sqrt(max(0.0, rOuter * rOuter - d2));
                vec3 haloHit = vec3(v_viewSamplePos.xy, v_centerView.z + hz);
                vec4 hc = ubo.projMatrix * vec4(haloHit, 1.0);
                if (hc.w > 0.0) {
                    float hd = hc.z / hc.w;
                    if (hd >= 0.0 && hd <= 1.0) {
                        gl_FragDepth = min(1.0, hd + 0.00015);
                        fragColor = (v_meta.y > 0.5)
                            ? vec4(0.98, 0.55, 0.09, 0.92)
                            : vec4(0.14, 0.68, 0.98, 0.90);
                        return;
                    }
                }
            }
            discard;
        }
        float dz = sqrt(max(0.0, r2 - d2));
        hitView = vec3(v_viewSamplePos.xy, v_centerView.z + dz);
        N = normalize(vec3(dxy, dz));
    } else {
        float len = length(v_viewSamplePos);
        if (len < 1e-6) discard;
        rd = v_viewSamplePos / len;
        vec3 oc = -v_centerView;
        float b = dot(oc, rd);
        vec3 perp = cross(oc, rd);
        float perp2 = dot(perp, perp);
        float r2 = v_radius * v_radius;

        if (dot(oc, oc) > r2 && v_meta.x > 0.5) {
            float discOut = rOuter * rOuter - perp2;
            float discIn = r2 - perp2;
            if (discOut >= 0.0 && discIn < 0.0) {
                float tHalo = -b - sqrt(discOut);
                if (tHalo > 0.0) {
                    vec3 haloHit = tHalo * rd;
                    vec4 hc = ubo.projMatrix * vec4(haloHit, 1.0);
                    if (hc.w > 0.0) {
                        float hd = hc.z / hc.w;
                        if (hd >= 0.0 && hd <= 1.0) {
                            gl_FragDepth = min(1.0, hd + 0.00015);
                            fragColor = (v_meta.y > 0.5)
                                ? vec4(0.98, 0.55, 0.09, 0.92)
                                : vec4(0.14, 0.68, 0.98, 0.90);
                            return;
                        }
                    }
                }
            }
        }

        float disc = r2 - perp2;
        if (disc < 0.0) discard;
        float sqrtDisc = sqrt(disc);
        float tHit = -b - sqrtDisc;
        if (tHit < 0.0) {
            tHit = -b + sqrtDisc;
            insideSphere = true;
            if (tHit <= 0.0) discard;
        }
        hitView = tHit * rd;
        N = normalize(hitView - v_centerView);
        if (insideSphere) N = -N;
    }

    vec4 hitClip = ubo.projMatrix * vec4(hitView, 1.0);
    if (hitClip.w <= 0.0) discard;
    float depth = hitClip.z / hitClip.w;
    if (depth < 0.0 || depth > 1.0) discard;
    gl_FragDepth = depth;

    vec3 V = -rd;

    // 3-point studio lighting in view space (Studio Matte / Glossy Dark / Classic Slate)
    vec3 L1 = normalize(ubo.lightDirAndAmbient.xyz);
    vec3 L2 = normalize(vec3(-0.55, -0.35, 0.75));
    float diff1 = max(dot(N, L1), 0.0);
    float diff2 = max(dot(N, L2), 0.0) * 0.24;
    float hemi = 0.5 + 0.5 * N.y;

    vec3 H = normalize(L1 + V);
    float spec = pow(max(dot(N, H), 0.0), max(4.0, ubo.materialParams.y)) * ubo.materialParams.x;

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = pow(1.0 - ndotv, 3.0) * ubo.materialParams.z;

    float amb = ubo.lightDirAndAmbient.w * mix(0.82, 1.12, hemi);
    vec3 baseCol = v_color.rgb;
    if (v_meta.x > 0.5) {
        vec3 tint = (v_meta.y > 0.5) ? vec3(1.0, 0.68, 0.18) : vec3(0.32, 0.78, 1.0);
        baseCol = mix(baseCol, tint, 0.25);
    }

    vec3 lit = baseCol * (amb + 0.78 * diff1 + diff2) + vec3(spec + fresnel * 0.35);

    // ChimeraX-style crisp silhouette edge darkening when silhouetteStrength > 0
    if (ubo.cameraParams.w > 0.001) {
        float edgeMask = smoothstep(0.06, 0.28, ndotv);
        lit = mix(baseCol * 0.14, lit, mix(1.0, edgeMask, clamp(ubo.cameraParams.w, 0.0, 1.0)));
    }

    fragColor = vec4(clamp(lit, 0.0, 1.0), v_color.a);
}
