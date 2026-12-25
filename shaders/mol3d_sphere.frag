#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform Mol3DSceneUBO {
    mat4 viewMatrix;
    mat4 projMatrix;
    mat4 invProjMatrix;
    vec4 viewportAndNearFar;
    vec4 cameraParams;        // x=isOrtho, y=orthoHalfH, z=pivotDistView, w=silhouetteStrength
    vec4 lightDirAndAmbient;  // xyz=keyLightDirView, w=ambientStrength
    vec4 materialParams;      // x=specularStrength, y=shininess, z=rimStrength, w=depthFogStrength
    vec4 bgAndFogColor;
    vec4 vmdMatParams0;       // x=diffuseStrength, y=metallicTint, z=opacity, w=outlineStrength
    vec4 vmdMatParams1;       // x=outlineWidth, y=aoStrength, z=transMode, w=shadingMode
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

    // 3-point studio lighting + VMD GPU material model (AOChalky / AOShiny / Glossy / Metal / Edgy / Goodsell / Glass)
    vec3 L1 = normalize(ubo.lightDirAndAmbient.xyz);
    vec3 L2 = normalize(vec3(-0.55, -0.35, 0.75));
    float diff1 = max(dot(N, L1), 0.0);
    float diff2 = max(dot(N, L2), 0.0) * 0.24;
    float hemi = 0.5 + 0.5 * N.y;

    float diffStrength = max(0.0, ubo.vmdMatParams0.x);
    float metallicTint = clamp(ubo.vmdMatParams0.y, 0.0, 1.0);
    float matOpacity   = clamp(ubo.vmdMatParams0.z, 0.04, 1.0);
    float outlineStr   = max(0.0, ubo.vmdMatParams0.w);
    float outlineWidth = clamp(ubo.vmdMatParams1.x, 0.05, 1.0);
    float aoStrength   = clamp(ubo.vmdMatParams1.y, 0.0, 1.0);
    float transMode    = ubo.vmdMatParams1.z;
    int shadingMode    = int(floor(ubo.vmdMatParams1.w + 0.5));

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    vec3 baseCol = v_color.rgb;
    if (v_meta.x > 0.5) {
        vec3 tint = (v_meta.y > 0.5) ? vec3(1.0, 0.68, 0.18) : vec3(0.32, 0.78, 1.0);
        baseCol = mix(baseCol, tint, 0.25);
    }

    // Analytical neighbor solid-angle AO (packed in v_meta.w) + hemisphere sky-dome occlusion
    float atomOcc = clamp(v_meta.w, 0.20, 1.0);
    float skyAo = mix(0.66, 1.06, hemi) * mix(0.84, 1.0, sqrt(ndotv));
    float aoFactor = mix(1.0, clamp(atomOcc * skyAo, 0.22, 1.08), aoStrength);

    vec3 specCol = mix(vec3(1.0), baseCol * 0.85 + vec3(0.15), metallicTint);
    float specScalar = 0.0;
    if (diff1 > 0.0) {
        vec3 halfSum = L1 + V;
        float halfLenSq = dot(halfSum, halfSum);
        if (halfLenSq > 1e-6) {
            vec3 H = halfSum * inversesqrt(halfLenSq);
            float specPow = pow(max(dot(N, H), 0.0), max(2.0, ubo.materialParams.y));
            specScalar = specPow * ubo.materialParams.x * mix(1.0, aoFactor, 0.45);
        }
    }
    float fresnel = pow(1.0 - ndotv, 2.8) * ubo.materialParams.z;

    float amb = ubo.lightDirAndAmbient.w * mix(0.82, 1.12, hemi);
    vec3 lit;
    if (shadingMode == 1) {
        // VMD Goodsell molecular-illustration cel/flat shading with crisp bold silhouette contour
        float cel = 0.62 + 0.38 * smoothstep(0.08, 0.55, diff1);
        lit = baseCol * clamp(amb + diffStrength * cel, 0.0, 1.15) * mix(1.0, atomOcc, aoStrength * 0.6);
        float thresh = clamp(0.14 + 0.26 * outlineWidth, 0.10, 0.50);
        float inkMask = smoothstep(thresh - 0.055, thresh + 0.055, ndotv);
        lit = mix(vec3(0.06, 0.07, 0.09), lit, mix(1.0, inkMask, clamp(outlineStr * 0.35, 0.0, 1.0)));
    } else {
        lit = baseCol * (amb + diffStrength * diff1 + diff2 * (1.0 + 0.25 * aoStrength)) * aoFactor
            + specCol * (specScalar + fresnel * (0.35 + 0.35 * metallicTint));

        if (shadingMode == 2 && outlineStr > 0.001) {
            // VMD Edgy / AOEdgy / EdgyShiny Fresnel grazing highlight modulation
            float edgePow = mix(4.2, 1.35, outlineWidth);
            float edgyRim = pow(1.0 - ndotv, edgePow) * clamp(outlineStr, 0.0, 2.0);
            lit += mix(baseCol, vec3(1.0), 0.48) * edgyRim * 0.48;
        }
        // Studio silhouette edge darkening when silhouetteStrength > 0
        if (ubo.cameraParams.w > 0.001) {
            float edgeMask = smoothstep(0.06, 0.28, ndotv);
            lit = mix(baseCol * 0.14, lit, mix(1.0, edgeMask, clamp(ubo.cameraParams.w, 0.0, 1.0)));
        }
    }

    // VMD Depth Cueing (Fog) centered around camera pivot distance (preserved even on transparent-background PNG exports)
    float fogStr = clamp(ubo.materialParams.w, 0.0, 1.0);
    if (fogStr > 0.001) {
        float pivotZ = max(2.0, ubo.cameraParams.z);
        float distZ = -hitView.z;
        float fogT = clamp((distZ - pivotZ * 0.72) / max(3.5, pivotZ * 1.15), 0.0, 1.0);
        lit = mix(lit, ubo.bgAndFogColor.rgb, fogT * fogStr * 0.85);
    }

    // Opacity & VMD Fresnel angle-modulated glass translucency (TransMode == 1)
    float outAlpha = v_color.a * matOpacity;
    if (transMode > 0.5) {
        float glassEdge = pow(1.0 - ndotv, 2.2);
        outAlpha = clamp(outAlpha + (1.0 - outAlpha) * glassEdge * 0.80, 0.04, 0.96);
    }

    fragColor = vec4(clamp(lit, 0.0, 1.0), clamp(outAlpha, 0.02, 1.0));
}
