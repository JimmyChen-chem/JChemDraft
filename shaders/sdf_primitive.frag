#version 450
// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

layout(std140, binding = 0) uniform CameraUBO {
    vec2 camTopLeftPt;
    vec2 viewportSizePx;
    float pixelsPerPt;
    float ptPerPixel;
    float yFlip;
    float reserved0;
} ubo;

layout(binding = 1) uniform sampler2D u_sdfAtlas;

layout(location = 0) in vec2 v_worldPt;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in vec4 v_p0p1;
layout(location = 3) flat in vec4 v_aux;
layout(location = 4) flat in vec4 v_color;
layout(location = 5) flat in int v_kind;
layout(location = 6) flat in float v_extra0;

layout(location = 0) out vec4 fragColor;

// Exact 2D capsule / butt-segment / dashed-or-dotted segment signed distance
// dutyRatio: ~0.28 for Dashed (- - -), ~0.04 for Dotted (. . .)
float sdSegment(vec2 p, vec2 a, vec2 b, float halfW, float buttCap, float dashPeriodPt, float dutyRatio) {
    vec2 pa = p - a;
    vec2 ba = b - a;
    float lenSq = dot(ba, ba);
    if (lenSq < 1e-6) {
        return length(pa) - halfW;
    }
    float len = sqrt(lenSq);
    vec2 dir = ba / len;
    vec2 nrm = vec2(-dir.y, dir.x);
    float along = dot(pa, dir);
    float across = abs(dot(pa, nrm));

    if (dashPeriodPt > 0.20) {
        float nDashes = max(2.0, floor(len / dashPeriodPt + 0.5));
        float stepX = len / nDashes;
        float ratio = (dutyRatio > 0.001) ? dutyRatio : 0.28;
        float dashHalfLen = stepX * ratio;
        float idx = clamp(floor(along / stepX), 0.0, nDashes - 1.0);
        float centerAlong = (idx + 0.5) * stepX;
        float dx = max(abs(along - centerAlong) - dashHalfLen, 0.0);
        return length(vec2(dx, across)) - halfW;
    }

    if (buttCap > 0.5) {
        vec2 d = vec2(max(max(-along, along - len), 0.0), max(across - halfW, 0.0));
        float outside = length(d);
        float inside = min(max(max(-along, along - len), across - halfW), 0.0);
        return outside + inside;
    }
    float h = clamp(along / len, 0.0, 1.0);
    return length(pa - ba * h) - halfW;
}

// Analytical tapered wedge (trapezoid along a -> b with half-widths r0 and r1)
float sdTaperedWedge(vec2 p, vec2 a, vec2 b, float r0, float r1) {
    vec2 ba = b - a;
    float len = length(ba);
    if (len < 1e-5) return length(p - a) - max(r0, r1);
    vec2 dir = ba / len;
    vec2 nrm = vec2(-dir.y, dir.x);
    float x = dot(p - a, dir);
    float y = abs(dot(p - a, nrm));

    float t = clamp(x / len, 0.0, 1.0);
    float halfW = mix(r0, r1, t);

    // Distance to slanted side edge + end caps
    vec2 sideA = vec2(0.0, r0);
    vec2 sideB = vec2(len, r1);
    vec2 se = sideB - sideA;
    vec2 sp = vec2(x, y) - sideA;
    float st = clamp(dot(sp, se) / max(dot(se, se), 1e-6), 0.0, 1.0);
    float dSide = length(sp - se * st);

    float dCap0 = (x < 0.0) ? length(vec2(-x, max(y - r0, 0.0))) : 1e6;
    float dCap1 = (x > len) ? length(vec2(x - len, max(y - r1, 0.0))) : 1e6;
    float dOut = min(dSide, min(dCap0, dCap1));

    bool inside = (x >= 0.0 && x <= len && y <= halfW);
    if (!inside) return dOut;
    float dIn = min(min(x, len - x), halfW - y);
    return -dIn;
}

// Analytical hashed stereochemical wedge (1 instance = entire multi-bar hashed wedge!)
float sdHashedWedge(vec2 p, vec2 a, vec2 b, float r0, float r1, float spacingPt, float barHalfThickPt) {
    vec2 ba = b - a;
    float len = length(ba);
    if (len < 1e-5) return length(p - a) - r0;
    vec2 dir = ba / len;
    vec2 nrm = vec2(-dir.y, dir.x);
    float x = dot(p - a, dir);
    float y = abs(dot(p - a, nrm));

    float nBars = max(3.0, floor(len / max(spacingPt, 0.8) + 0.5));
    float stepX = len / nBars;
    float nearestIdx = clamp(floor(x / stepX + 0.5), 0.0, nBars);
    float barX = nearestIdx * stepX;
    float t = nearestIdx / nBars;
    float halfW = mix(r0, r1, t);

    float dx = abs(x - barX) - barHalfThickPt;
    float dy = y - halfW;
    vec2 q = max(vec2(dx, dy), vec2(0.0));
    return length(q) + min(max(dx, dy), 0.0);
}

// Analytical sinusoidal wavy OR sawtooth zig-zag bond (with optional linear wedge taper!)
float sdWavySegment(vec2 p, vec2 a, vec2 b, float halfStrokePt, float ampPt, float wavelengthPt, float taperMode, float sawtoothMode) {
    vec2 ba = b - a;
    float len = length(ba);
    if (len < 1e-5) return length(p - a) - halfStrokePt;
    vec2 dir = ba / len;
    vec2 nrm = vec2(-dir.y, dir.x);
    float x = dot(p - a, dir);
    float y = dot(p - a, nrm);

    float xc = clamp(x, 0.0, len);
    float wl = max(wavelengthPt, 1.0);
    float env = (taperMode > 0.5)
        ? clamp(xc / len, 0.0, 1.0)
        : (smoothstep(0.0, min(wl * 0.4, len * 0.25), xc) *
           smoothstep(0.0, min(wl * 0.4, len * 0.25), len - xc));

    float waveY = 0.0;
    float slope = 0.0;
    if (sawtoothMode > 0.5) {
        float cyc = xc / wl;
        float frac = fract(cyc);
        float tri = (frac < 0.25) ? (4.0 * frac) : ((frac < 0.75) ? (2.0 - 4.0 * frac) : (-4.0 + 4.0 * frac));
        float dTri = (frac < 0.25 || frac >= 0.75) ? (4.0 / wl) : (-4.0 / wl);
        waveY = tri * ampPt * env;
        slope = dTri * ampPt * env;
    } else {
        float freq = 6.2831853 / wl;
        waveY = sin(xc * freq) * ampPt * env;
        slope = cos(xc * freq) * freq * ampPt * env;
    }
    float perpDist = abs(y - waveY) / sqrt(1.0 + slope * slope);
    float endDist = (x < 0.0) ? -x : ((x > len) ? (x - len) : 0.0);
    return length(vec2(endDist, perpDist)) - halfStrokePt;
}

// Exact 2D rounded box SDF
float sdRoundedBox(vec2 p, vec2 bMin, vec2 bMax, float radius) {
    vec2 center = 0.5 * (bMin + bMax);
    vec2 halfSize = 0.5 * (bMax - bMin);
    float r = min(radius, min(halfSize.x, halfSize.y));
    vec2 q = abs(p - center) - (halfSize - vec2(r));
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Exact 2D triangle SDF (Inigo Quilez formulation)
float sdTriangle(vec2 p, vec2 p0, vec2 p1, vec2 p2) {
    vec2 e0 = p1 - p0, e1 = p2 - p1, e2 = p0 - p2;
    vec2 v0 = p - p0,  v1 = p - p1,  v2 = p - p2;
    vec2 pq0 = v0 - e0 * clamp(dot(v0, e0) / max(dot(e0, e0), 1e-6), 0.0, 1.0);
    vec2 pq1 = v1 - e1 * clamp(dot(v1, e1) / max(dot(e1, e1), 1e-6), 0.0, 1.0);
    vec2 pq2 = v2 - e2 * clamp(dot(v2, e2) / max(dot(e2, e2), 1e-6), 0.0, 1.0);
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    if (abs(s) < 0.5) s = 1.0;
    vec2 d = min(min(vec2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
                     vec2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
                     vec2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

// Exact 2D uneven capsule SDF (Inigo Quilez) for C1-smooth, zero-polygon atomic/hybrid orbital lobes!
float sdUnevenCapsule(vec2 p, vec2 pa, vec2 pb, float ra, float rb) {
    p  -= pa;
    pb -= pa;
    float h = dot(pb, pb);
    if (h < 1e-6) return length(p) - max(ra, rb);
    float l = sqrt(h);
    vec2  q = vec2(dot(p, vec2(pb.y, -pb.x)), dot(p, pb)) / l;
    q.x = abs(q.x);
    float b = ra - rb;
    vec2  c = vec2(sqrt(max(h - b * b, 0.0)), b);
    float k = c.x * q.y - c.y * q.x;
    float m = dot(c, q);
    float n = dot(q, q);
    if (k < 0.0) return sqrt(n) - ra;
    if (k > c.x * l) return sqrt(max(n + h - 2.0 * l * q.y, 0.0)) - rb;
    return m / l - ra;
}

void main() {
    vec2 p0 = v_p0p1.xy;
    vec2 p1 = v_p0p1.zw;
    float dPt = 1e5;

    vec4 baseCol = v_color;

    if (v_kind == 0) {
        dPt = sdSegment(v_worldPt, p0, p1, v_aux.x, v_aux.y, v_aux.z, v_aux.w);
    } else if (v_kind == 1) {
        dPt = sdTaperedWedge(v_worldPt, p0, p1, v_aux.x, v_aux.y);
        if (v_aux.z > 0.0) {
            dPt = abs(dPt) - v_aux.z; // Hollow stereochemical wedge / Bold Hollow bond!
        }
    } else if (v_kind == 2) {
        dPt = sdHashedWedge(v_worldPt, p0, p1, v_aux.x, v_aux.y, v_aux.z, v_aux.w);
    } else if (v_kind == 3) {
        dPt = sdWavySegment(v_worldPt, p0, p1, v_aux.x, v_aux.y, v_aux.z, v_aux.w, v_extra0);
    } else if (v_kind == 4) {
        float distC = length(v_worldPt - p0) - v_aux.x;
        if (v_aux.y > 0.0) {
            dPt = abs(distC) - v_aux.y;
        } else {
            dPt = distC;
            if (v_extra0 > 0.5) {
                vec2 foc = p0 + vec2(-0.32, -0.32) * v_aux.x;
                float t = clamp(length(v_worldPt - foc) / max(1.32 * v_aux.x, 0.5), 0.0, 1.0);
                float rim = smoothstep(-v_aux.x * 0.85, 0.0, distC);
                float s = clamp(0.70 * t + 0.30 * rim, 0.0, 1.0);
                baseCol = vec4(mix(vec3(1.0), v_color.rgb, s * 0.90 + 0.06), mix(1.0, max(v_color.a, 0.90), s));
            }
        }
    } else if (v_kind == 5) {
        vec2 mn = min(p0, p1);
        vec2 mx = max(p0, p1);
        float boxD = sdRoundedBox(v_worldPt, mn, mx, v_aux.x);
        if (v_aux.y > 0.0) {
            dPt = abs(boxD) - v_aux.y;
            if (v_aux.z > 0.5) {
                float perimCoord = v_worldPt.x + v_worldPt.y;
                float dashWave = sin(perimCoord * 6.2831853 / v_aux.z);
                if (dashWave < 0.0) discard;
            }
        } else {
            dPt = boxD;
            if (v_extra0 > 0.5) {
                vec2 sz = max(mx - mn, vec2(1.0));
                vec2 foc = mn + vec2(0.32, 0.28) * sz;
                float t = clamp(length((v_worldPt - foc) / (sz * 0.82)), 0.0, 1.0);
                float rim = smoothstep(-min(sz.x, sz.y) * 0.45, 0.0, boxD);
                float s = clamp(0.72 * t + 0.28 * rim, 0.0, 1.0);
                baseCol = vec4(mix(vec3(1.0), v_color.rgb, s * 0.86 + 0.06), mix(1.0, max(v_color.a, 0.88), s));
            }
        }
    } else if (v_kind == 6) {
        dPt = sdTriangle(v_worldPt, p0, p1, v_aux.xy);
        if (v_extra0 > 0.5) {
            vec2 v2 = v_aux.xy;
            vec2 eOuter = v2 - p1;
            float outerLenSq = max(dot(eOuter, eOuter), 1e-6);
            float tOut = clamp(dot(v_worldPt - p1, eOuter) / outerLenSq, 0.0, 1.0);
            float distOuter = length(v_worldPt - (p1 + eOuter * tOut));
            if (dPt <= 0.45 * ubo.ptPerPixel && distOuter > 1.2 * ubo.ptPerPixel) {
                fragColor = v_color;
                return;
            }
        }
    } else if (v_kind == 7) {
        vec2 texSize = vec2(textureSize(u_sdfAtlas, 0));
        vec2 duvDx = dFdx(v_uv) * texSize;
        vec2 duvDy = dFdy(v_uv) * texSize;
        float texelsPerPx = max(0.5 * (length(duvDx) + length(duvDy)), 1e-4);
        float sdfSample = texture(u_sdfAtlas, v_uv).r;
        float signedDistTexels = (0.5 - sdfSample) * 16.0;
        float signedDistPx = signedDistTexels / texelsPerPx;
        float glyphAlpha = 1.0 - smoothstep(-0.74, 0.74, signedDistPx);
        if (glyphAlpha <= 0.004) discard;
        fragColor = vec4(v_color.rgb, v_color.a * glyphAlpha);
        return;
    } else if (v_kind == 8) {
        float lobeD = sdUnevenCapsule(v_worldPt, p0, p1, v_aux.x, v_aux.y);
        if (v_aux.z > 0.0) {
            dPt = abs(lobeD) - v_aux.z;
        } else {
            dPt = lobeD;
            if (v_extra0 > 0.5) {
                vec2 ba = p1 - p0;
                float bl = max(length(ba), 1e-4);
                vec2 ax = ba / bl;
                vec2 pr = vec2(-ax.y, ax.x);
                vec2 foc = p1 - pr * (v_aux.y * 0.30) + ax * (v_aux.y * 0.14);
                float span = max(bl + v_aux.y, 1.0);
                float t = clamp(length(v_worldPt - foc) / (span * 0.80), 0.0, 1.0);
                float rim = smoothstep(-v_aux.y * 0.82, 0.0, lobeD);
                float s = clamp(0.66 * t + 0.34 * rim, 0.0, 1.0);
                baseCol = vec4(mix(vec3(1.0), v_color.rgb, s * 0.90 + 0.06), mix(1.0, max(v_color.a, 0.92), s));
            }
        }
    } else if (v_kind == 9) {
        float cs = cos(-v_aux.z);
        float sn = sin(-v_aux.z);
        vec2 rel = v_worldPt - p0;
        vec2 lp = vec2(rel.x * cs - rel.y * sn, rel.x * sn + rel.y * cs);
        vec2 rad = max(p1, vec2(0.25));
        vec2 q = lp / rad;
        float rNorm = length(q);
        float gradLen = max(length(q / rad), 1e-4);
        float ellD = (rNorm < 1e-4) ? (-min(rad.x, rad.y)) : (rNorm * (rNorm - 1.0) / gradLen);
        if (v_aux.x > 0.0) {
            dPt = abs(ellD) - v_aux.x;
            if (v_aux.y > 0.5) {
                float theta = atan(lp.y / rad.y, lp.x / rad.x);
                float approxPerim = 3.14159265 * (rad.x + rad.y);
                float nDashes = max(4.0, floor(approxPerim / v_aux.y + 0.5));
                if (sin(theta * nDashes) < 0.0) discard;
            }
        } else {
            dPt = ellD;
            if (v_extra0 > 0.5) {
                vec2 foc = vec2(-0.30 * rad.x, -0.30 * rad.y);
                float t = clamp(length((lp - foc) / (1.35 * rad)), 0.0, 1.0);
                float rim = smoothstep(-min(rad.x, rad.y) * 0.82, 0.0, ellD);
                float s = clamp(0.68 * t + 0.32 * rim, 0.0, 1.0);
                baseCol = vec4(mix(vec3(1.0), v_color.rgb, s * 0.88 + 0.06), mix(1.0, max(v_color.a, 0.90), s));
            }
        }
    }

    float dPx = dPt * ubo.pixelsPerPt;
    float alpha = 1.0 - smoothstep(-0.74, 0.74, dPx);
    float finalAlpha = baseCol.a * alpha;
    if (finalAlpha <= 0.004) discard;
    fragColor = vec4(baseCol.rgb, finalAlpha);
}
