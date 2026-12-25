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

layout(location = 0) in vec3 v_viewSamplePos;
layout(location = 1) flat in vec4 v_p0r0View;
layout(location = 2) flat in vec4 v_p1r1View;
layout(location = 3) flat in vec4 v_colorA;
layout(location = 4) flat in vec4 v_colorB;
layout(location = 5) flat in vec4 v_meta;

layout(location = 0) out vec4 fragColor;

bool intersectSphere(vec3 ro, vec3 rd, vec3 center, float rad, out float tOut, out vec3 nOut) {
    vec3 oc = ro - center;
    float b = dot(oc, rd);
    vec3 perp = cross(oc, rd);
    float disc = rad * rad - dot(perp, perp);
    if (disc < 0.0) return false;
    float s = sqrt(disc);
    float t = -b - s;
    if (t <= 0.0) t = -b + s;
    if (t <= 0.0) return false;
    tOut = t;
    nOut = normalize((ro + t * rd) - center);
    return true;
}

// Exact ray intersection with finite cylinder (r0 == r1) or cone/frustum (r0 -> r1) along pa -> pb
bool intersectCappedConeOrCylinder(vec3 ro, vec3 rd, vec3 pa, vec3 pb, float ra, float rb,
                                   bool roundCaps, out float tBest, out vec3 nBest, out float hBest) {
    vec3 ba = pb - pa;
    float len2 = dot(ba, ba);
    if (len2 < 1e-8) {
        hBest = 0.5;
        return intersectSphere(ro, rd, pa, max(ra, rb), tBest, nBest);
    }
    float len = sqrt(len2);
    vec3 axis = ba / len;
    vec3 oa = ro - pa;

    tBest = 1e30;
    nBest = vec3(0.0, 0.0, 1.0);
    hBest = 0.0;
    bool hit = false;

    if (abs(ra - rb) < 1e-5) {
        // Exact finite cylinder of radius ra
        float dAxis = dot(rd, axis);
        float oAxis = dot(oa, axis);
        vec3 rdPerp = rd - axis * dAxis;
        vec3 oaPerp = oa - axis * oAxis;
        float A = dot(rdPerp, rdPerp);
        float B = dot(oaPerp, rdPerp);
        float C = dot(oaPerp, oaPerp) - ra * ra;
        if (A > 1e-8) {
            float disc = ra * ra * A - dot(cross(oaPerp, rdPerp), cross(oaPerp, rdPerp));
            if (disc >= 0.0) {
                float s = sqrt(disc);
                float cand[2] = float[2]((-B - s) / A, (-B + s) / A);
                for (int i = 0; i < 2; ++i) {
                    float t0 = cand[i];
                    if (t0 > 0.0 && t0 < tBest) {
                        float y0 = oAxis + t0 * dAxis;
                        if (y0 >= 0.0 && y0 <= len) {
                            tBest = t0;
                            vec3 pHit = oa + t0 * rd;
                            nBest = normalize(pHit - axis * y0);
                            hBest = y0 / len;
                            hit = true;
                        }
                    }
                }
            }
        }
        if (roundCaps) {
            float tc;
            vec3 nc;
            if (intersectSphere(ro, rd, pa, ra, tc, nc) && tc < tBest) {
                tBest = tc; nBest = nc; hBest = 0.0; hit = true;
            }
            if (intersectSphere(ro, rd, pb, ra, tc, nc) && tc < tBest) {
                tBest = tc; nBest = nc; hBest = 1.0; hit = true;
            }
        } else if (abs(dAxis) > 1e-6) {
            // Flat end-cap discs
            float ta = -oAxis / dAxis;
            if (ta > 0.0 && ta < tBest) {
                vec3 qa = oa + ta * rd;
                if (dot(qa, qa) <= ra * ra) {
                    tBest = ta; nBest = -axis; hBest = 0.0; hit = true;
                }
            }
            float tb = (len - oAxis) / dAxis;
            if (tb > 0.0 && tb < tBest) {
                vec3 qb = (ro + tb * rd) - pb;
                if (dot(qb, qb) <= ra * ra) {
                    tBest = tb; nBest = axis; hBest = 1.0; hit = true;
                }
            }
        }
    } else {
        // Exact capped frustum / cone (e.g. dipole or vibrational vector arrowhead!)
        float dr = rb - ra;
        float k = dr / len; // r(y) = ra + k * y
        float dAxis = dot(rd, axis);
        float oAxis = dot(oa, axis);
        vec3 rdPerp = rd - axis * dAxis;
        vec3 oaPerp = oa - axis * oAxis;

        float r0AtO = ra + k * oAxis;
        float A = dot(rdPerp, rdPerp) - (k * dAxis) * (k * dAxis);
        float B = dot(oaPerp, rdPerp) - r0AtO * (k * dAxis);
        float C = dot(oaPerp, oaPerp) - r0AtO * r0AtO;

        if (abs(A) > 1e-8) {
            float disc = B * B - A * C;
            if (disc >= 0.0) {
                float s = sqrt(disc);
                float q = (B >= 0.0) ? (-B - s) : (-B + s);
                float cand[2] = float[2](q / A, (abs(q) > 1e-12) ? (C / q) : ((-B + s) / A));
                for (int i = 0; i < 2; ++i) {
                    float t = cand[i];
                    if (t > 0.0 && t < tBest) {
                        float y = oAxis + t * dAxis;
                        if (y >= 0.0 && y <= len) {
                            vec3 radial = (oa + t * rd) - axis * y;
                            float rNow = max(1e-5, ra + k * y);
                            tBest = t;
                            nBest = normalize(radial / rNow - axis * k);
                            hBest = y / len;
                            hit = true;
                        }
                    }
                }
            }
        } else if (abs(B) > 1e-8) {
            // Near-linear ray parallel to cone generator
            float t = -C / (2.0 * B);
            if (t > 0.0 && t < tBest) {
                float y = oAxis + t * dAxis;
                if (y >= 0.0 && y <= len) {
                    vec3 radial = (oa + t * rd) - axis * y;
                    float rNow = max(1e-5, ra + k * y);
                    tBest = t;
                    nBest = normalize(radial / rNow - axis * k);
                    hBest = y / len;
                    hit = true;
                }
            }
        }
        if (abs(dAxis) > 1e-6) {
            if (ra > 1e-5) {
                float ta = -oAxis / dAxis;
                if (ta > 0.0 && ta < tBest) {
                    vec3 qa = oa + ta * rd;
                    if (dot(qa, qa) <= ra * ra) {
                        tBest = ta; nBest = -axis; hBest = 0.0; hit = true;
                    }
                }
            }
            if (rb > 1e-5) {
                float tb = (len - oAxis) / dAxis;
                if (tb > 0.0 && tb < tBest) {
                    vec3 qb = (ro + tb * rd) - pb;
                    if (dot(qb, qb) <= rb * rb) {
                        tBest = tb; nBest = axis; hBest = 1.0; hit = true;
                    }
                }
            }
        }
    }
    return hit;
}

void main() {
    vec3 ro;
    vec3 rd;
    if (ubo.cameraParams.x > 0.5) {
        // Bond-local startZ avoids catastrophic fp32 cancellation when farPlane is large
        float maxR = max(v_p0r0View.w, v_p1r1View.w);
        float startZ = max(v_p0r0View.z, v_p1r1View.z) + maxR * 2.0 + 1.0;
        ro = vec3(v_viewSamplePos.xy, startZ);
        rd = vec3(0.0, 0.0, -1.0);
    } else {
        ro = vec3(0.0);
        float len = length(v_viewSamplePos);
        if (len < 1e-6) discard;
        rd = v_viewSamplePos / len;
    }

    int kind = int(floor(v_meta.x + 0.5));
    bool roundCaps = (kind == 1);
    float tHit;
    vec3 N;
    float hAlong;
    if (!intersectCappedConeOrCylinder(ro, rd, v_p0r0View.xyz, v_p1r1View.xyz,
                                       v_p0r0View.w, v_p1r1View.w, roundCaps,
                                       tHit, N, hAlong)) {
        discard;
    }

    // Optional dashed pattern along bond axis (for H-bonds, aromatic Companion, TS bonds, or Inquire lines)
    if (v_meta.z > 0.5) {
        float dashes = v_meta.z;
        float phase = fract(hAlong * dashes);
        if (phase > 0.56) discard;
    }

    vec3 hitView = ro + tHit * rd;
    vec4 hitClip = ubo.projMatrix * vec4(hitView, 1.0);
    if (hitClip.w <= 0.0) discard;
    float depth = hitClip.z / hitClip.w;
    if (depth < 0.0 || depth > 1.0) discard;
    gl_FragDepth = depth;

    vec3 V = -rd;
    if (dot(N, V) < 0.0) N = -N;

    // Crisp anti-aliased midpoint color split between Atom A and Atom B
    float splitBlend = smoothstep(0.485, 0.515, hAlong);
    vec4 baseRgba = mix(v_colorA, v_colorB, splitBlend);
    vec3 baseCol = baseRgba.rgb;
    if (v_meta.y > 0.5) {
        baseCol = mix(baseCol, vec3(0.28, 0.78, 1.0), 0.32);
    }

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

    // Endpoint steric AO (v_meta.w) + bond-junction crevice contact darkening near both ends (hAlong -> 0 or 1)
    float endOcc = (v_meta.w > 0.05) ? clamp(v_meta.w, 0.22, 1.0) : 1.0;
    float jointCrevice = mix(0.74, 1.0, sin(clamp(hAlong, 0.0, 1.0) * 3.14159265));
    float skyAo = mix(0.72, 1.05, hemi);
    float aoFactor = mix(1.0, clamp(endOcc * jointCrevice * skyAo, 0.24, 1.06), aoStrength);

    vec3 specCol = mix(vec3(1.0), baseCol * 0.85 + vec3(0.15), metallicTint);
    float specScalar = 0.0;
    if (diff1 > 0.0) {
        vec3 halfSum = L1 + V;
        float halfLenSq = dot(halfSum, halfSum);
        if (halfLenSq > 1e-6) {
            vec3 H = halfSum * inversesqrt(halfLenSq);
            specScalar = pow(max(dot(N, H), 0.0), max(2.0, ubo.materialParams.y)) * ubo.materialParams.x * mix(1.0, aoFactor, 0.45);
        }
    }
    float fresnel = pow(1.0 - ndotv, 2.8) * ubo.materialParams.z;
    float amb = ubo.lightDirAndAmbient.w * mix(0.82, 1.12, hemi);

    vec3 lit;
    if (shadingMode == 1) {
        float cel = 0.62 + 0.38 * smoothstep(0.08, 0.55, diff1);
        lit = baseCol * clamp(amb + diffStrength * cel, 0.0, 1.15) * mix(1.0, endOcc, aoStrength * 0.55);
        float thresh = clamp(0.14 + 0.24 * outlineWidth, 0.10, 0.48);
        float inkMask = smoothstep(thresh - 0.055, thresh + 0.055, ndotv);
        lit = mix(vec3(0.06, 0.07, 0.09), lit, mix(1.0, inkMask, clamp(outlineStr * 0.35, 0.0, 1.0)));
    } else {
        lit = baseCol * (amb + diffStrength * diff1 + diff2 * (1.0 + 0.25 * aoStrength)) * aoFactor
            + specCol * (specScalar + fresnel * (0.28 + 0.35 * metallicTint));

        if (shadingMode == 2 && outlineStr > 0.001) {
            float edgePow = mix(4.2, 1.35, outlineWidth);
            float edgyRim = pow(1.0 - ndotv, edgePow) * clamp(outlineStr, 0.0, 2.0);
            lit += mix(baseCol, vec3(1.0), 0.48) * edgyRim * 0.44;
        }
        if (ubo.cameraParams.w > 0.001) {
            float edgeMask = smoothstep(0.05, 0.25, ndotv);
            lit = mix(baseCol * 0.16, lit, mix(1.0, edgeMask, clamp(ubo.cameraParams.w, 0.0, 1.0)));
        }
    }

    float fogStr = clamp(ubo.materialParams.w, 0.0, 1.0);
    if (fogStr > 0.001) {
        float pivotZ = max(2.0, ubo.cameraParams.z);
        float distZ = -hitView.z;
        float fogT = clamp((distZ - pivotZ * 0.72) / max(3.5, pivotZ * 1.15), 0.0, 1.0);
        lit = mix(lit, ubo.bgAndFogColor.rgb, fogT * fogStr * 0.85);
    }

    float outAlpha = baseRgba.a * matOpacity;
    if (transMode > 0.5) {
        float glassEdge = pow(1.0 - ndotv, 2.2);
        outAlpha = clamp(outAlpha + (1.0 - outAlpha) * glassEdge * 0.80, 0.04, 0.96);
    }

    fragColor = vec4(clamp(lit, 0.0, 1.0), clamp(outAlpha, 0.02, 1.0));
}
