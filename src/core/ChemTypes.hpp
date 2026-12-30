// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xdc {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kDegToRad = kPi / 180.0f;
inline constexpr float kRadToDeg = 180.0f / kPi;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2() = default;
    constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}

    constexpr Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
    constexpr Vec2 operator/(float s) const { return {x / s, y / s}; }
    constexpr Vec2& operator+=(const Vec2& o) { x += o.x; y += o.y; return *this; }
    constexpr Vec2& operator-=(const Vec2& o) { x -= o.x; y -= o.y; return *this; }

    float lengthSq() const { return x * x + y * y; }
    float length() const { return std::sqrt(lengthSq()); }

    Vec2 normalized() const {
        float len = length();
        return (len > 1e-6f) ? Vec2{x / len, y / len} : Vec2{1.0f, 0.0f};
    }

    constexpr Vec2 perp() const { return {-y, x}; }
    constexpr float dot(const Vec2& o) const { return x * o.x + y * o.y; }
    constexpr float cross(const Vec2& o) const { return x * o.y - y * o.x; }

    Vec2 rotated(float radians) const {
        float c = std::cos(radians);
        float s = std::sin(radians);
        return {x * c - y * s, x * s + y * c};
    }
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

    constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    constexpr Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }

    constexpr float dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
    constexpr Vec3 cross(const Vec3& o) const {
        return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x};
    }
    float lengthSq() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(lengthSq()); }
    Vec3 normalized() const {
        float l = length();
        return (l > 1e-6f) ? Vec3{x / l, y / l, z / l} : Vec3{1.0f, 0.0f, 0.0f};
    }

    Vec3 rotatedX(float rad) const {
        float c = std::cos(rad), s = std::sin(rad);
        return {x, y * c - z * s, y * s + z * c};
    }
    Vec3 rotatedY(float rad) const {
        float c = std::cos(rad), s = std::sin(rad);
        return {x * c + z * s, y, -x * s + z * c};
    }
    Vec3 rotatedZ(float rad) const {
        float c = std::cos(rad), s = std::sin(rad);
        return {x * c - y * s, x * s + y * c, z};
    }
    Vec3 rotatedAroundAxis(Vec3 axisUnit, float rad) const {
        Vec3 k = axisUnit.normalized();
        float c = std::cos(rad), s = std::sin(rad);
        return (*this) * c + k.cross(*this) * s + k * (k.dot(*this) * (1.0f - c));
    }
};

inline float distanceSq(Vec2 a, Vec2 b) { return (a - b).lengthSq(); }
inline float distance(Vec2 a, Vec2 b) { return (a - b).length(); }

inline float distPointToSegment(Vec2 p, Vec2 a, Vec2 b, float* outT = nullptr) {
    Vec2 ab = b - a;
    float lenSq = ab.lengthSq();
    float t = 0.0f;
    if (lenSq > 1e-8f) {
        t = std::clamp((p - a).dot(ab) / lenSq, 0.0f, 1.0f);
    }
    if (outT) *outT = t;
    return distance(p, a + ab * t);
}

// Strict interior segment-segment intersection for 3D Bond Crossing Gaps & Mass Spec Bond Cleavage!
inline bool segmentIntersectionInterior(Vec2 a0, Vec2 a1, Vec2 b0, Vec2 b1,
                                        float marginT = 0.12f,
                                        float* outTa = nullptr,
                                        Vec2* outHit = nullptr) {
    Vec2 r = a1 - a0;
    Vec2 s = b1 - b0;
    float rxs = r.cross(s);
    if (std::abs(rxs) < 1e-5f) return false;
    Vec2 qp = b0 - a0;
    float t = qp.cross(s) / rxs;
    float u = qp.cross(r) / rxs;
    if (t > marginT && t < (1.0f - marginT) && u > marginT && u < (1.0f - marginT)) {
        if (outTa) *outTa = t;
        if (outHit) *outHit = a0 + r * t;
        return true;
    }
    return false;
}

inline Vec2 evalCubicBezier(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float t) {
    float u = 1.0f - t;
    float tt = t * t;
    float uu = u * u;
    return p0 * (uu * u) + p1 * (3.0f * uu * t) + p2 * (3.0f * u * tt) + p3 * (tt * t);
}

inline Vec2 evalCubicBezierTangent(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float t) {
    float u = 1.0f - t;
    Vec2 d = (p1 - p0) * (3.0f * u * u)
           + (p2 - p1) * (6.0f * u * t)
           + (p3 - p2) * (3.0f * t * t);
    return (d.lengthSq() < 1e-8f) ? (p3 - p0).normalized() : d.normalized();
}

// Catmull-Rom smooth spline evaluation passing directly through control anchors p1 and p2!
inline Vec2 evalCatmullRom(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float t) {
    float t2 = t * t;
    float t3 = t2 * t;
    return (p1 * 2.0f +
            (p2 - p0) * t +
            (p0 * 2.0f - p1 * 5.0f + p2 * 4.0f - p3) * t2 +
            (p1 * 3.0f - p0 - p2 * 3.0f + p3) * t3) * 0.5f;
}

struct ColorRGBA {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;

    constexpr ColorRGBA() = default;
    constexpr ColorRGBA(float r_, float g_, float b_, float a_ = 1.0f)
        : r(r_), g(g_), b(b_), a(a_) {}

    static constexpr ColorRGBA fromHex(uint32_t rgb, float alpha = 1.0f) {
        return {
            float((rgb >> 16) & 0xFF) / 255.0f,
            float((rgb >> 8) & 0xFF) / 255.0f,
            float(rgb & 0xFF) / 255.0f,
            alpha
        };
    }

    uint32_t toHexRGB() const {
        uint32_t ri = std::clamp(int(std::round(r * 255.0f)), 0, 255);
        uint32_t gi = std::clamp(int(std::round(g * 255.0f)), 0, 255);
        uint32_t bi = std::clamp(int(std::round(b * 255.0f)), 0, 255);
        return (ri << 16) | (gi << 8) | bi;
    }
};

struct Rect2D {
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;

    constexpr float width() const { return maxX - minX; }
    constexpr float height() const { return maxY - minY; }
    constexpr Vec2 center() const { return {(minX + maxX) * 0.5f, (minY + maxY) * 0.5f}; }
    bool isValid() const noexcept {
        return std::isfinite(minX) && std::isfinite(minY) &&
               std::isfinite(maxX) && std::isfinite(maxY) &&
               maxX > minX && maxY > minY;
    }

    constexpr bool contains(Vec2 p) const {
        return p.x >= minX && p.x <= maxX && p.y >= minY && p.y <= maxY;
    }

    constexpr bool intersects(const Rect2D& o) const {
        return !(o.maxX < minX || o.minX > maxX || o.maxY < minY || o.minY > maxY);
    }

    constexpr Rect2D expanded(float margin) const {
        return {minX - margin, minY - margin, maxX + margin, maxY + margin};
    }

    void include(Vec2 p) {
        minX = std::min(minX, p.x);
        minY = std::min(minY, p.y);
        maxX = std::max(maxX, p.x);
        maxY = std::max(maxY, p.y);
    }
};

enum class BondOrder : uint8_t {
    Zero = 0,      // Zero-order / H-bond / ionic dotted connectivity (0 covalent valence)
    Single = 1,
    Double = 2,
    Triple = 3,
    Aromatic = 4,  // Delocalized Thiele inner-circle aromatic ring bond (toggled via Alt+K)
    Quadruple = 5, // δ-bond quadruple bond (4 parallel lines, valence 4)
    Quintuple = 6, // Quintuple metal-metal bond (5 parallel lines, valence 5)
    Sextuple = 7   // Sextuple metal-metal bond (6 parallel lines, valence 6)
};

enum class BondStereo : uint8_t {
    Plain = 0,
    SolidWedge = 1,        // Tapered solid wedge (absolute tetrahedral front configuration)
    HashedWedge = 2,       // Tapered hashed wedge (absolute tetrahedral back configuration)
    Wavy = 3,              // Ambiguous / scalemic / E-Z mixture sinusoidal wavy bond
    SolidWedgeRev = 4,
    HashedWedgeRev = 5,
    Dashed = 6,            // Longitudinal dashed bond (- - - coordination / Half-Single / TS)
    PartialDouble = 7,     // Resonance / 1.5-order bond (one solid + one dashed)
    Bold = 8,              // Straight uniform-width bold bar (relative front / Haworth configuration)
    HollowWedge = 9,       // Outlined hollow tapered wedge (IUPAC relative / ambiguous stereo)
    HashedParallel = 10,   // Straight uniform-width perpendicular-hashed bond (||||||| Bold Dashed)
    HollowWedgeRev = 11,
    ZigZag = 12,           // Sharp sawtooth / stair-step covalent bond
    BoldHollow = 13,       // Outlined thick hollow rectangular bar (Bold Hollow)
    DoubleResonance = 14,  // Two parallel dashed lines (Double Resonance)
    BoldAndThinDouble = 15,// One thick bold bar + one thin parallel line (Haworth / ring front double)
    CrossedDouble = 16,    // Crossed X double bond (ambiguous E/Z alkene stereochemistry)
    TwoElectronDots = 17,  // Two electron dots along bond axis (Two-Electron / Lewis bond)
    Dative = 18,           // Coordinate dative arrow bond (atomA -> atomB, 0 valence deduction)
    DativeRev = 19,        // Reversed coordinate dative arrow bond (atomB -> atomA)
    ZigZagWedge = 20,      // Tapering sawtooth / zig-zag stereochemical wedge
    ZigZagWedgeRev = 21,
    WavyWedge = 22,        // Tapering sinusoidal wavy stereochemical wedge
    WavyWedgeRev = 23
};

enum class DoubleBondAlign : int8_t {
    Auto = 0,
    Left = 1,
    Right = -1,
    Centered = 2
};

// Top-left Formatting Bar & Arrow/Line Popup: Universal Stroke Pattern
enum class StrokePattern : uint8_t {
    Solid = 0,     // ————————
    Dashed = 1,    // — — — —
    Dotted = 2,    // · · · · ·
    Wavy = 3,      // ~~~~~~~~
    ZigZag = 4,    // \/\/\/\/
    NoGoCross = 5, // —✕— blocked / failed reaction arrow
    NoGoSlash = 6  // —//— broken / disallowed reaction arrow
};

// Independent Start & End Arrowhead Tip Styles!
enum class ArrowTipStyle : uint8_t {
    None = 0,
    Full = 1,           // Indented barbed filled arrowhead
    FishhookLeft = 2,   // 1e- radical single-sided harpoon (left/top barb)
    FishhookRight = 3,  // 1e- radical single-sided harpoon (right/bottom barb)
    HollowOpen = 4,     // Outlined hollow triangle arrowhead
    Chevron = 5,        // Open V chevron arrowhead (>)
    FilledTriangle = 6  // Solid flat-backed triangle arrowhead
};

// Fraction of `headLen` to trim back from shaft endpoints so wavy/dashed/dotted strokes NEVER bleed into arrowheads!
inline constexpr float arrowTipNeckTrimRatio(ArrowTipStyle ts) {
    switch (ts) {
        case ArrowTipStyle::Full:           return 0.74f;
        case ArrowTipStyle::FishhookLeft:   return 0.62f;
        case ArrowTipStyle::FishhookRight:  return 0.62f;
        case ArrowTipStyle::HollowOpen:     return 1.00f; // Stops cleanly at flat back base of hollow triangle!
        case ArrowTipStyle::Chevron:        return 0.08f; // Shaft meets tip apex of open V chevron
        case ArrowTipStyle::FilledTriangle: return 0.96f;
        default:                            return 0.0f;
    }
}

enum class OrbitalKind : uint8_t {
    PLobeDumbbell = 0,     // p_{x|y|z} 2-lobe dumbbell
    HybridSp3Lobe = 1,     // sp3 asymmetric 2-lobe hybrid (major + minor tail lobe)
    DOrbitalClover = 2,    // d_{xy|xz|yz|x2-y2} 4-lobe cloverleaf
    SOrbitalSphere = 3,    // s spherical orbital
    DZ2Collar = 4,         // d_{z2} 2-lobe dumbbell + equatorial torus collar
    FRosette6 = 5,         // f 6-lobe rosette atomic orbital
    FZ3DoubleCollar = 6,   // f_{z3} 2-lobe dumbbell + double torus collar
    HybridSpSingle = 7,    // Single teardrop hybrid / lone-pair lobe
    BondingOvalSingle = 8, // Single oval delocalized / ring orbital
    BondingOvalDouble = 9  // Stacked double-oval π-bonding orbital
};

enum class ArrowKind : uint8_t {
    Straight = 0,
    Retrosynthetic = 1,
    Equilibrium = 2,
    Resonance = 3,
    BezierFull = 4,
    BezierFishhookLeft = 5,
    BezierFishhookRight = 6,
    SmoothCurve = 7,
    HollowBlock = 8, // Wide outlined block reaction arrow (⇨)
    CircularArc = 9  // Exact fixed-angle circular arc / arced arrow (90°, 120°, 180°, 270°)
};

enum class BoxShapeKind : uint8_t {
    RoundedRect = 0,
    Rectangle = 1,
    Oval = 2
};

enum class BoxVisualStyle : uint8_t {
    Plain = 0,
    Dashed = 1,
    Shadowed = 2, // Offset drop-shadow behind bottom-right ("Shadowed Oval / Rectangle")
    Shaded = 3    // Smooth 3D specular-to-rim gradient interior ("Shaded Oval / Rectangle")
};

enum class BracketStyle : uint8_t {
    Square = 0, // [ ... ]
    Round = 1,  // ( ... )
    Curly = 2   // { ... }
};

enum class ChemSymbolKind : uint8_t {
    PlusCircle = 0,     // (+) circled formal positive charge
    MinusCircle = 1,    // (-) circled formal negative charge
    RadicalDot = 2,     // • single electron radical
    LonePairDots = 3,   // •• electron pair
    DoubleDagger = 4,   // ‡ transition-state double dagger
    NewmanBackDisc = 5, // Newman projection back-carbon occluding circle
    PartialPlus = 6,    // δ+ positive dipole
    PartialMinus = 7,   // δ− negative dipole
    RadicalCation = 8,  // •+ radical cation
    RadicalAnion = 9,   // •− radical anion
    LonePairBar = 10,   // ▬ Lewis lone-pair bar (rotatable around atom)
    Asterisk = 11       // * stereocenter / isotopic / excited-state star
};

constexpr int chemSymbolFormalChargeDelta(ChemSymbolKind kind) noexcept {
    switch (kind) {
        case ChemSymbolKind::PlusCircle:
        case ChemSymbolKind::RadicalCation:
            return +1;
        case ChemSymbolKind::MinusCircle:
        case ChemSymbolKind::RadicalAnion:
            return -1;
        default:
            return 0;
    }
}

constexpr int chemSymbolRadicalElectrons(ChemSymbolKind kind) noexcept {
    switch (kind) {
        case ChemSymbolKind::RadicalDot:
        case ChemSymbolKind::RadicalCation:
        case ChemSymbolKind::RadicalAnion:
            return 1;
        default:
            return 0;
    }
}

constexpr bool chemSymbolBindsToAtom(ChemSymbolKind kind) noexcept {
    switch (kind) {
        case ChemSymbolKind::PlusCircle:
        case ChemSymbolKind::MinusCircle:
        case ChemSymbolKind::RadicalDot:
        case ChemSymbolKind::LonePairDots:
        case ChemSymbolKind::RadicalCation:
        case ChemSymbolKind::RadicalAnion:
        case ChemSymbolKind::LonePairBar:
            return true;
        default:
            return false;
    }
}

// Exact circular arc geometry from chord P0 -> P1 with central sweep angle `sweepRad` in (0, 2π)
struct CircularArcGeom {
    Vec2 center{};
    float radius = 0.0f;
    float startAngleRad = 0.0f;  // atan2(P0.y - center.y, P0.x - center.x)
    float signedSweepRad = 0.0f; // Signed angular travel from P0 to P1
    Vec2 startTangentOut{};      // Outward unit tangent at P0 (pointing away from arc interior)
    Vec2 endTangentOut{};        // Outward unit tangent at P1 (pointing along forward travel at tip!)
    bool valid = false;
};

inline CircularArcGeom computeChordCircularArc(Vec2 p0, Vec2 p1, float absSweepRad, bool flipSide = false) {
    CircularArcGeom g{};
    Vec2 chord = p1 - p0;
    float cLen = chord.length();
    float sweep = std::clamp(std::abs(absSweepRad), 0.10f, 2.0f * kPi - 0.10f);
    if (cLen < 1e-3f) return g;
    float half = sweep * 0.5f;
    float sinH = std::sin(half);
    if (std::abs(sinH) < 1e-4f) return g;

    g.radius = cLen / (2.0f * sinH);
    float h = g.radius * std::cos(half); // Positive for <180°, 0 for 180°, negative for 270°!
    Vec2 dir = chord / cLen;
    // Paper coordinates increase downward in y. For a left-to-right chord,
    // nUp points toward the top of the page and flipSide reverses the bulge.
    float side = flipSide ? -1.0f : 1.0f;
    Vec2 nUp{dir.y, -dir.x}; // Screen-up normal for left->right chord
    g.center = (p0 + p1) * 0.5f - nUp * (h * side);
    g.startAngleRad = std::atan2(p0.y - g.center.y, p0.x - g.center.x);
    // Moving from p0 over the top arch to p1 in Y-down coordinates is clockwise (+angle when x->right, y->down):
    // Verify: p0=(-R,0)->ang=π, top=(0,-R)->ang=-π/2 (+π/2 step!), p1=(+R,0)->ang=0 (+π total!).
    g.signedSweepRad = sweep * side;
    float endAng = g.startAngleRad + g.signedSweepRad;
    float sgn = (g.signedSweepRad >= 0.0f) ? 1.0f : -1.0f;
    Vec2 tanAt0{-std::sin(g.startAngleRad) * sgn, std::cos(g.startAngleRad) * sgn};
    Vec2 tanAt1{-std::sin(endAng) * sgn, std::cos(endAng) * sgn};
    g.startTangentOut = tanAt0 * -1.0f;
    g.endTangentOut = tanAt1;
    g.valid = true;
    return g;
}

inline int maxAllowedNeutralValence(uint8_t z) {
    switch (z) {
        case 0: return 16; // MultiAttachment / VariableAttachment dummy centroid
        case 1: return 1; // H, D, T
        case 2: case 10: case 18: case 36: return 0; // He, Ne, Ar, Kr
        case 54: return 8; // Xe (XeF2, XeF4, XeO4)
        case 3: case 11: case 19: case 37: case 55: return 1; // Alkali metals
        case 4: case 12: case 20: case 38: case 56: return 2; // Alkaline earth
        case 5: case 13: case 31: case 49: case 81: return 4; // B, Al, Ga, In, Tl (up to 4 in ate complexes)
        case 6: return 4; // C (pentavalent > 4 triggers Texas-Carbon warning!)
        case 7: return 4; // N (up to 4 in ammonium; > 4 triggers warning unless NO2 nickname)
        case 8: return 3; // O (oxonium up to 3)
        case 9: return 1; // F
        case 14: case 32: case 50: case 82: return 6; // Si, Ge, Sn, Pb
        case 15: case 33: case 51: case 83: return 5; // P, As, Sb, Bi
        case 16: case 34: case 52: return 6; // S, Se, Te
        case 17: return 1; // Cl (organic covalent)
        case 35: return 1; // Br
        case 53: return 7; // I (hypervalent Dess-Martin / PhI(OAc)2 / IBX / IF7)
        default: return 10; // Transition metals & lanthanides allow coordination complexes
    }
}

struct ElementInfo {
    uint8_t atomicNumber;
    const char* symbol;
    uint8_t defaultValence;
    ColorRGBA cpkColor;
};

inline ElementInfo elementInfo(uint8_t z) {
    switch (z) {
        case 0:  return {0,  "*",  0, ColorRGBA::fromHex(0x64748B)};
        case 1:  return {1,  "H",  1, ColorRGBA::fromHex(0x333333)};
        case 2:  return {2,  "He", 0, ColorRGBA::fromHex(0x0EA5E9)};
        case 3:  return {3,  "Li", 1, ColorRGBA::fromHex(0x7C3AED)};
        case 4:  return {4,  "Be", 2, ColorRGBA::fromHex(0x15803D)};
        case 5:  return {5,  "B",  3, ColorRGBA::fromHex(0xB5651D)};
        case 6:  return {6,  "C",  4, ColorRGBA::fromHex(0x111111)};
        case 7:  return {7,  "N",  3, ColorRGBA::fromHex(0x1D4ED8)};
        case 8:  return {8,  "O",  2, ColorRGBA::fromHex(0xDC2626)};
        case 9:  return {9,  "F",  1, ColorRGBA::fromHex(0x16A34A)};
        case 10: return {10, "Ne", 0, ColorRGBA::fromHex(0x0EA5E9)};
        case 11: return {11, "Na", 1, ColorRGBA::fromHex(0x7C3AED)};
        case 12: return {12, "Mg", 2, ColorRGBA::fromHex(0x15803D)};
        case 13: return {13, "Al", 3, ColorRGBA::fromHex(0x64748B)};
        case 14: return {14, "Si", 4, ColorRGBA::fromHex(0xB45309)};
        case 15: return {15, "P",  3, ColorRGBA::fromHex(0xEA580C)};
        case 16: return {16, "S",  2, ColorRGBA::fromHex(0xCA8A04)};
        case 17: return {17, "Cl", 1, ColorRGBA::fromHex(0x059669)};
        case 18: return {18, "Ar", 0, ColorRGBA::fromHex(0x0EA5E9)};
        case 19: return {19, "K",  1, ColorRGBA::fromHex(0x6D28D9)};
        case 20: return {20, "Ca", 2, ColorRGBA::fromHex(0x15803D)};
        case 21: return {21, "Sc", 3, ColorRGBA::fromHex(0x475569)};
        case 22: return {22, "Ti", 4, ColorRGBA::fromHex(0x475569)};
        case 23: return {23, "V",  5, ColorRGBA::fromHex(0x475569)};
        case 24: return {24, "Cr", 3, ColorRGBA::fromHex(0x4F46E5)};
        case 25: return {25, "Mn", 2, ColorRGBA::fromHex(0x7C3AED)};
        case 26: return {26, "Fe", 2, ColorRGBA::fromHex(0xB45309)};
        case 27: return {27, "Co", 2, ColorRGBA::fromHex(0x1D4ED8)};
        case 28: return {28, "Ni", 2, ColorRGBA::fromHex(0x059669)};
        case 29: return {29, "Cu", 2, ColorRGBA::fromHex(0xC2410C)};
        case 30: return {30, "Zn", 2, ColorRGBA::fromHex(0x475569)};
        case 31: return {31, "Ga", 3, ColorRGBA::fromHex(0x64748B)};
        case 32: return {32, "Ge", 4, ColorRGBA::fromHex(0x475569)};
        case 33: return {33, "As", 3, ColorRGBA::fromHex(0x7C3AED)};
        case 34: return {34, "Se", 2, ColorRGBA::fromHex(0xD97706)};
        case 35: return {35, "Br", 1, ColorRGBA::fromHex(0x991B1B)};
        case 36: return {36, "Kr", 0, ColorRGBA::fromHex(0x0EA5E9)};
        case 37: return {37, "Rb", 1, ColorRGBA::fromHex(0x6D28D9)};
        case 38: return {38, "Sr", 2, ColorRGBA::fromHex(0x15803D)};
        case 39: return {39, "Y",  3, ColorRGBA::fromHex(0x0F766E)};
        case 40: return {40, "Zr", 4, ColorRGBA::fromHex(0x0F766E)};
        case 41: return {41, "Nb", 5, ColorRGBA::fromHex(0x0F766E)};
        case 42: return {42, "Mo", 6, ColorRGBA::fromHex(0x0F766E)};
        case 43: return {43, "Tc", 7, ColorRGBA::fromHex(0x0F766E)};
        case 44: return {44, "Ru", 3, ColorRGBA::fromHex(0x0F766E)};
        case 45: return {45, "Rh", 3, ColorRGBA::fromHex(0x0F766E)};
        case 46: return {46, "Pd", 2, ColorRGBA::fromHex(0x0F766E)};
        case 47: return {47, "Ag", 1, ColorRGBA::fromHex(0x64748B)};
        case 48: return {48, "Cd", 2, ColorRGBA::fromHex(0xCA8A04)};
        case 49: return {49, "In", 3, ColorRGBA::fromHex(0x64748B)};
        case 50: return {50, "Sn", 4, ColorRGBA::fromHex(0x475569)};
        case 51: return {51, "Sb", 3, ColorRGBA::fromHex(0x7E22CE)};
        case 52: return {52, "Te", 2, ColorRGBA::fromHex(0xB45309)};
        case 53: return {53, "I",  1, ColorRGBA::fromHex(0x7E22CE)};
        case 54: return {54, "Xe", 0, ColorRGBA::fromHex(0x0284C7)};
        case 55: return {55, "Cs", 1, ColorRGBA::fromHex(0x6D28D9)};
        case 56: return {56, "Ba", 2, ColorRGBA::fromHex(0x15803D)};
        case 57: return {57, "La", 3, ColorRGBA::fromHex(0x0284C7)};
        case 58: return {58, "Ce", 4, ColorRGBA::fromHex(0xCA8A04)};
        case 59: return {59, "Pr", 3, ColorRGBA::fromHex(0x059669)};
        case 60: return {60, "Nd", 3, ColorRGBA::fromHex(0x059669)};
        case 61: return {61, "Pm", 3, ColorRGBA::fromHex(0x059669)};
        case 62: return {62, "Sm", 2, ColorRGBA::fromHex(0x059669)};
        case 63: return {63, "Eu", 3, ColorRGBA::fromHex(0x059669)};
        case 64: return {64, "Gd", 3, ColorRGBA::fromHex(0x059669)};
        case 65: return {65, "Tb", 3, ColorRGBA::fromHex(0x059669)};
        case 66: return {66, "Dy", 3, ColorRGBA::fromHex(0x059669)};
        case 67: return {67, "Ho", 3, ColorRGBA::fromHex(0x059669)};
        case 68: return {68, "Er", 3, ColorRGBA::fromHex(0x059669)};
        case 69: return {69, "Tm", 3, ColorRGBA::fromHex(0x059669)};
        case 70: return {70, "Yb", 3, ColorRGBA::fromHex(0x059669)};
        case 71: return {71, "Lu", 3, ColorRGBA::fromHex(0x059669)};
        case 72: return {72, "Hf", 4, ColorRGBA::fromHex(0x0284C7)};
        case 73: return {73, "Ta", 5, ColorRGBA::fromHex(0x0284C7)};
        case 74: return {74, "W",  6, ColorRGBA::fromHex(0x0284C7)};
        case 75: return {75, "Re", 4, ColorRGBA::fromHex(0x4F46E5)};
        case 76: return {76, "Os", 4, ColorRGBA::fromHex(0x0369A1)};
        case 77: return {77, "Ir", 3, ColorRGBA::fromHex(0x0369A1)};
        case 78: return {78, "Pt", 2, ColorRGBA::fromHex(0x0F766E)};
        case 79: return {79, "Au", 1, ColorRGBA::fromHex(0xCA8A04)};
        case 80: return {80, "Hg", 2, ColorRGBA::fromHex(0x64748B)};
        case 81: return {81, "Tl", 1, ColorRGBA::fromHex(0x7C3AED)};
        case 82: return {82, "Pb", 2, ColorRGBA::fromHex(0x334155)};
        case 83: return {83, "Bi", 3, ColorRGBA::fromHex(0x7E22CE)};
        case 84: return {84, "Po", 2, ColorRGBA::fromHex(0x7E22CE)};
        case 85: return {85, "At", 1, ColorRGBA::fromHex(0x7E22CE)};
        case 86: return {86, "Rn", 0, ColorRGBA::fromHex(0x0284C7)};
        case 87: return {87, "Fr", 1, ColorRGBA::fromHex(0x7C3AED)};
        case 88: return {88, "Ra", 2, ColorRGBA::fromHex(0x15803D)};
        case 89: return {89, "Ac", 3, ColorRGBA::fromHex(0x0284C7)};
        case 90: return {90, "Th", 4, ColorRGBA::fromHex(0x0284C7)};
        case 91: return {91, "Pa", 5, ColorRGBA::fromHex(0x0284C7)};
        case 92: return {92, "U",  6, ColorRGBA::fromHex(0x0284C7)};
        default: return {6,  "C",  4, ColorRGBA::fromHex(0x111111)};
    }
}

inline bool parseElementOrHydrogenIsotope(std::string_view sym, uint8_t& outZ, uint8_t& outIsotope) {
    outIsotope = 0;
    if (sym == "D")  { outZ = 1; outIsotope = 2; return true; }
    if (sym == "T")  { outZ = 1; outIsotope = 3; return true; }
    for (uint8_t z = 1; z <= 92; ++z) {
        if (sym == elementInfo(z).symbol) {
            outZ = z;
            return true;
        }
    }
    outZ = 6;
    return false;
}

// Parses both plain element symbols ("O", "D", "Si") and explicit mass-number isotopes ("13C", "15N", "18O", "2H")
inline bool parseIsotopicOrElementSymbol(std::string_view plain, uint8_t& outZ, uint8_t& outIsotope) {
    if (parseElementOrHydrogenIsotope(plain, outZ, outIsotope)) return true;
    size_t d = 0;
    while (d < plain.size() && d < 3 && plain[d] >= '0' && plain[d] <= '9') ++d;
    if (d == 0 || d >= plain.size()) return false;
    int massNum = 0;
    for (size_t i = 0; i < d; ++i) massNum = massNum * 10 + (plain[i] - '0');
    if (massNum <= 0 || massNum > 250) return false;
    uint8_t baseZ = 6, baseIso = 0;
    if (!parseElementOrHydrogenIsotope(plain.substr(d), baseZ, baseIso) || baseIso != 0) return false;
    outZ = baseZ;
    outIsotope = static_cast<uint8_t>(massNum);
    return true;
}

inline uint8_t atomicNumberFromSymbol(std::string_view sym) {
    uint8_t z = 6, iso = 0;
    parseElementOrHydrogenIsotope(sym, z, iso);
    return z;
}

} // namespace xdc
