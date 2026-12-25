// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanMol3DTypes.hpp"
#include <QFont>
#include <QFontMetricsF>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QSettings>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <tuple>

namespace xdc::gpu3d {

using namespace xdc::mol3d;

namespace {

QSettings colorSettingsStore() {
    return QSettings(QStringLiteral("Jimmy"), QStringLiteral("JChemDraft"));
}

QString colorToHexRgb(const ColorRGBA& c) {
    QColor qc = QColor::fromRgbF(std::clamp(c.r, 0.0f, 1.0f),
                                 std::clamp(c.g, 0.0f, 1.0f),
                                 std::clamp(c.b, 0.0f, 1.0f), 1.0f);
    return qc.name(QColor::HexRgb).toUpper();
}

std::optional<ColorRGBA> parseHexRgbColor(const QString& hexStr) {
    QColor qc(hexStr.trimmed());
    if (!qc.isValid()) return std::nullopt;
    return ColorRGBA{float(qc.redF()), float(qc.greenF()), float(qc.blueF()), 1.0f};
}

struct BondStickGeom {
    Vec3d p0{};
    Vec3d p1{};
    float radius = 0.115f;
    float kind = 0.0f;      // 0 = flat cylinder, 1 = capsule
    float dashCount = 0.0f;
};

// Shared exact stick geometry generator used identically by BOTH `buildSceneBatch` AND `pickBond` / `pickAtomOrBond`!
void emitRenderedBondSticks(const Mol3DDocument& doc,
                            const std::vector<Vec3d>& positions,
                            const Bond3D& b,
                            Mol3DRepresentation rep,
                            float bndScale,
                            bool showMultipleBonds,
                            std::vector<BondStickGeom>& outSticks) {
    outSticks.clear();
    const Vec3d& pA = positions[size_t(b.atomA)];
    const Vec3d& pB = positions[size_t(b.atomB)];
    const float baseBondR = float(Mol3DSceneBatchBuilder::bondDisplayRadius(rep, bndScale));
    const Vec3d axis = (pB - pA).normalized();

    Vec3d planeRef{};
    for (int nb : doc.neighborsOf(b.atomA, false)) {
        if (nb == b.atomB || nb < 0 || size_t(nb) >= positions.size()) continue;
        Vec3d v = positions[size_t(nb)] - pA;
        Vec3d perp = v - axis * v.dot(axis);
        if (perp.normSq() > 1e-4) { planeRef = perp.normalized(); break; }
    }
    if (planeRef.normSq() < 0.5) {
        for (int nb : doc.neighborsOf(b.atomB, false)) {
            if (nb == b.atomA || nb < 0 || size_t(nb) >= positions.size()) continue;
            Vec3d v = positions[size_t(nb)] - pB;
            Vec3d perp = v - axis * v.dot(axis);
            if (perp.normSq() > 1e-4) { planeRef = perp.normalized(); break; }
        }
    }
    if (planeRef.normSq() < 0.5) {
        Vec3d helper = (std::abs(axis.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
        planeRef = axis.cross(helper).normalized();
    }

    if (b.isCoordination || b.order <= 0.6) {
        outSticks.push_back({pA, pB, baseBondR * 0.68f, 0.0f, 7.0f});
    } else if (!showMultipleBonds ||
               rep == Mol3DRepresentation::Licorice ||
               rep == Mol3DRepresentation::Wireframe ||
               rep == Mol3DRepresentation::Lines ||
               rep == Mol3DRepresentation::BackboneTube) {
        outSticks.push_back({pA, pB, baseBondR, 1.0f, 0.0f});
    } else if (b.isAromatic || std::abs(b.order - 1.5) < 0.15) {
        const double off = 0.095 * std::clamp(double(bndScale), 0.65, 1.35);
        outSticks.push_back({pA - planeRef * off, pB - planeRef * off, baseBondR * 0.78f, 0.0f, 0.0f});
        outSticks.push_back({pA + planeRef * off, pB + planeRef * off, baseBondR * 0.66f, 0.0f, 6.0f});
    } else if (b.order >= 2.5) {
        const double off = 0.135 * std::clamp(double(bndScale), 0.65, 1.35);
        const float rT = baseBondR * 0.62f;
        outSticks.push_back({pA, pB, rT, 0.0f, 0.0f});
        outSticks.push_back({pA + planeRef * off, pB + planeRef * off, rT, 0.0f, 0.0f});
        outSticks.push_back({pA - planeRef * off, pB - planeRef * off, rT, 0.0f, 0.0f});
    } else if (b.order >= 1.75) {
        const double off = 0.105 * std::clamp(double(bndScale), 0.65, 1.35);
        const float rD = baseBondR * 0.74f;
        outSticks.push_back({pA + planeRef * off, pB + planeRef * off, rD, 0.0f, 0.0f});
        outSticks.push_back({pA - planeRef * off, pB - planeRef * off, rD, 0.0f, 0.0f});
    } else {
        outSticks.push_back({pA, pB, baseBondR, 0.0f, 0.0f});
    }
}

} // namespace

Mol3DColorPreferences& Mol3DColorPreferences::instance() {
    static Mol3DColorPreferences inst;
    return inst;
}

int Mol3DColorPreferences::slotForAtom(int atomicNumber, bool isGhost) noexcept {
    if (atomicNumber >= 1 && atomicNumber <= 118) return atomicNumber;
    return isGhost ? kSlotGhostBq : kSlotDummyX;
}

Mol3DColorPreferences::Mol3DColorPreferences() {
    loadFromSettings();
}

void Mol3DColorPreferences::loadFromSettings() {
    QSettings s = colorSettingsStore();
    s.beginGroup(QStringLiteral("mol3dColors"));
    state_ = Snapshot{};
    if (auto lc = parseHexRgbColor(s.value(QStringLiteral("labelColor"), QStringLiteral("#FACC15")).toString())) {
        state_.labelColor = *lc;
    }
    state_.labelHaloEnabled = s.value(QStringLiteral("labelHalo"), true).toBool();
    state_.labelFontSizePt = std::clamp(s.value(QStringLiteral("labelFontSizePt"), 11).toInt(), 7, 28);

    s.beginGroup(QStringLiteral("elements"));
    const QStringList keys = s.childKeys();
    for (const QString& k : keys) {
        int slot = -1;
        if (k.compare(QLatin1String("Bq"), Qt::CaseInsensitive) == 0) {
            slot = kSlotGhostBq;
        } else if (k.compare(QLatin1String("X"), Qt::CaseInsensitive) == 0) {
            slot = kSlotDummyX;
        } else {
            bool ok = false;
            int z = k.toInt(&ok);
            if (ok && z >= 1 && z <= 118) {
                slot = z;
            } else {
                int zSym = atomicNumberFromSymbol3D(k.toStdString());
                if (zSym >= 1 && zSym <= 118) slot = zSym;
            }
        }
        if (slot >= 1 && slot < kTotalSlots) {
            if (auto ec = parseHexRgbColor(s.value(k).toString())) {
                state_.customElements[size_t(slot)] = *ec;
            }
        }
    }
    s.endGroup();
    s.endGroup();
    ++revision_;
}

void Mol3DColorPreferences::saveToSettings() const {
    QSettings s = colorSettingsStore();
    s.beginGroup(QStringLiteral("mol3dColors"));
    s.setValue(QStringLiteral("labelColor"), colorToHexRgb(state_.labelColor));
    s.setValue(QStringLiteral("labelHalo"), state_.labelHaloEnabled);
    s.setValue(QStringLiteral("labelFontSizePt"), state_.labelFontSizePt);
    s.remove(QStringLiteral("elements"));
    s.beginGroup(QStringLiteral("elements"));
    for (int z = 1; z <= 118; ++z) {
        if (state_.customElements[size_t(z)].has_value()) {
            s.setValue(QString::number(z), colorToHexRgb(*state_.customElements[size_t(z)]));
        }
    }
    if (state_.customElements[kSlotGhostBq].has_value()) {
        s.setValue(QStringLiteral("Bq"), colorToHexRgb(*state_.customElements[kSlotGhostBq]));
    }
    if (state_.customElements[kSlotDummyX].has_value()) {
        s.setValue(QStringLiteral("X"), colorToHexRgb(*state_.customElements[kSlotDummyX]));
    }
    s.endGroup();
    s.endGroup();
}

void Mol3DColorPreferences::restoreSnapshot(const Snapshot& snap, bool persist) {
    state_ = snap;
    state_.labelFontSizePt = std::clamp(state_.labelFontSizePt, 7, 28);
    bumpAndNotify(persist);
}

QColor Mol3DColorPreferences::labelQColor() const {
    return QColor::fromRgbF(std::clamp(state_.labelColor.r, 0.0f, 1.0f),
                            std::clamp(state_.labelColor.g, 0.0f, 1.0f),
                            std::clamp(state_.labelColor.b, 0.0f, 1.0f),
                            1.0f);
}

void Mol3DColorPreferences::setLabelColor(const ColorRGBA& col, bool persist) {
    state_.labelColor = {std::clamp(col.r, 0.0f, 1.0f),
                         std::clamp(col.g, 0.0f, 1.0f),
                         std::clamp(col.b, 0.0f, 1.0f), 1.0f};
    bumpAndNotify(persist);
}

void Mol3DColorPreferences::setLabelHaloEnabled(bool on, bool persist) {
    if (state_.labelHaloEnabled == on) return;
    state_.labelHaloEnabled = on;
    bumpAndNotify(persist);
}

void Mol3DColorPreferences::setLabelFontSizePt(int pt, bool persist) {
    int clamped = std::clamp(pt, 7, 28);
    if (state_.labelFontSizePt == clamped) return;
    state_.labelFontSizePt = clamped;
    bumpAndNotify(persist);
}

bool Mol3DColorPreferences::hasCustomElementColor(int atomicNumber, bool isGhost) const {
    int slot = slotForAtom(atomicNumber, isGhost);
    return slot >= 1 && slot < kTotalSlots && state_.customElements[size_t(slot)].has_value();
}

std::optional<ColorRGBA> Mol3DColorPreferences::customElementColor(int atomicNumber, bool isGhost) const {
    int slot = slotForAtom(atomicNumber, isGhost);
    if (slot < 1 || slot >= kTotalSlots) return std::nullopt;
    return state_.customElements[size_t(slot)];
}

ColorRGBA Mol3DColorPreferences::defaultElementColor(int atomicNumber,
                                                     bool isGhost,
                                                     Mol3DMaterialPreset preset) const {
    if (atomicNumber <= 0) {
        return isGhost
            ? ColorRGBA{0.08f, 0.78f, 0.92f, 1.0f}
            : ColorRGBA{0.94f, 0.30f, 0.76f, 1.0f};
    }
    const auto& ei = elementInfo3D(atomicNumber);
    uint32_t hex = ei.studioHex;
    if (preset == Mol3DMaterialPreset::GlossyDark) hex = ei.glossyHex;
    else if (preset == Mol3DMaterialPreset::ClassicSlate) hex = ei.classicHex;
    return ColorRGBA::fromHex(hex, 1.0f);
}

ColorRGBA Mol3DColorPreferences::effectiveElementColor(int atomicNumber,
                                                       bool isGhost,
                                                       Mol3DMaterialPreset preset) const {
    if (auto c = customElementColor(atomicNumber, isGhost)) {
        return *c;
    }
    return defaultElementColor(atomicNumber, isGhost, preset);
}

void Mol3DColorPreferences::setCustomElementColor(int atomicNumber, bool isGhost, const ColorRGBA& col, bool persist) {
    int slot = slotForAtom(atomicNumber, isGhost);
    if (slot < 1 || slot >= kTotalSlots) return;
    state_.customElements[size_t(slot)] = ColorRGBA{
        std::clamp(col.r, 0.0f, 1.0f),
        std::clamp(col.g, 0.0f, 1.0f),
        std::clamp(col.b, 0.0f, 1.0f),
        1.0f
    };
    bumpAndNotify(persist);
}

void Mol3DColorPreferences::clearCustomElementColor(int atomicNumber, bool isGhost, bool persist) {
    int slot = slotForAtom(atomicNumber, isGhost);
    if (slot < 1 || slot >= kTotalSlots) return;
    if (!state_.customElements[size_t(slot)].has_value()) return;
    state_.customElements[size_t(slot)].reset();
    bumpAndNotify(persist);
}

void Mol3DColorPreferences::resetAllElementColors(bool persist) {
    for (auto& opt : state_.customElements) opt.reset();
    bumpAndNotify(persist);
}

void Mol3DColorPreferences::resetAll(bool persist) {
    state_ = Snapshot{};
    bumpAndNotify(persist);
}

int Mol3DColorPreferences::addChangeListener(std::function<void()> cb) {
    int id = nextListenerId_++;
    listeners_.push_back({id, std::move(cb)});
    return id;
}

void Mol3DColorPreferences::removeChangeListener(int listenerId) {
    listeners_.erase(
        std::remove_if(listeners_.begin(), listeners_.end(),
                       [listenerId](const auto& kv) { return kv.first == listenerId; }),
        listeners_.end());
}

void Mol3DColorPreferences::bumpAndNotify(bool persist) {
    ++revision_;
    if (persist) saveToSettings();
    auto copy = listeners_;
    for (const auto& kv : copy) {
        if (kv.second) kv.second();
    }
}

void Mol3DCameraState::fitToDocument(const Mol3DDocument& doc) {
    pivot = doc.centroid(false);
    panViewOffset = {};
    double r = doc.boundingRadius(pivot);
    double halfFovRad = std::max(10.0, fovYDeg * 0.5) * kDegToRadD;
    distance = std::max(4.5, (r * 1.18) / std::tan(halfFovRad));
}

void Mol3DCameraState::buildMatrices(QSize viewportPx,
                                     QMatrix4x4& outView,
                                     QMatrix4x4& outVulkanProj,
                                     float& outNear,
                                     float& outFar,
                                     float& outOrthoHalfH) const {
    const float w = float(std::max(1, viewportPx.width()));
    const float h = float(std::max(1, viewportPx.height()));
    const float aspect = w / h;

    // Right-handed view matrix: rotate world around pivot, then translate to (panX, panY, -distance)
    Mat3d R = orientation.toMatrix();
    outView.setToIdentity();
    outView.translate(float(panViewOffset.x), float(panViewOffset.y), float(-distance));
    QMatrix4x4 rot4;
    rot4.setToIdentity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            rot4(r, c) = float(R.m[r][c]);
    outView = outView * rot4;
    outView.translate(float(-pivot.x), float(-pivot.y), float(-pivot.z));

    const float distF = float(std::max(1.0, distance));
    outNear = std::max(0.08f, distF * 0.04f);
    outFar = std::max(120.0f, distF * 6.0f + 80.0f);
    outOrthoHalfH = float(distance * std::tan(0.5 * fovYDeg * kDegToRadD));

    QMatrix4x4 glProj;
    glProj.setToIdentity();
    if (orthographic) {
        glProj.ortho(-outOrthoHalfH * aspect, outOrthoHalfH * aspect,
                     -outOrthoHalfH, outOrthoHalfH,
                     -outFar, outFar);
    } else {
        glProj.perspective(float(fovYDeg), aspect, outNear, outFar);
    }

    // Exact Vulkan clip correction (identical to QVulkanWindow::clipCorrectionMatrix():
    // flips NDC Y for Vulkan top-down framebuffer and maps OpenGL z_ndc in [-1, 1] -> Vulkan [0, 1])!
    QMatrix4x4 vkClip(1.0f,  0.0f, 0.0f, 0.0f,
                      0.0f, -1.0f, 0.0f, 0.0f,
                      0.0f,  0.0f, 0.5f, 0.5f,
                      0.0f,  0.0f, 0.0f, 1.0f);
    outVulkanProj = vkClip * glProj;
}

bool Mol3DCameraState::worldToLogicalScreen(const Vec3d& worldAng,
                                            QSize logicalViewport,
                                            QPointF& outLogicalPx,
                                            float* outDepth) const {
    if (logicalViewport.width() <= 0 || logicalViewport.height() <= 0) return false;
    QMatrix4x4 viewM, projM;
    float nearP = 0.1f, farP = 200.0f, orthoH = 5.0f;
    buildMatrices(logicalViewport, viewM, projM, nearP, farP, orthoH);

    QVector4D clip = projM * (viewM * QVector4D(float(worldAng.x), float(worldAng.y), float(worldAng.z), 1.0f));
    if (clip.w() <= 1e-6f) return false;
    float ndcX = clip.x() / clip.w();
    float ndcY = clip.y() / clip.w();
    float ndcZ = clip.z() / clip.w();
    outLogicalPx = QPointF((ndcX * 0.5f + 0.5f) * float(logicalViewport.width()),
                           (ndcY * 0.5f + 0.5f) * float(logicalViewport.height()));
    if (outDepth) *outDepth = ndcZ;
    return (ndcZ >= 0.0f && ndcZ <= 1.0f);
}

void Mol3DCameraState::logicalScreenToWorldRay(QPointF logicalPx,
                                               QSize logicalViewport,
                                               Vec3d& outOriginAng,
                                               Vec3d& outDirUnit) const {
    const double w = double(std::max(1, logicalViewport.width()));
    const double h = double(std::max(1, logicalViewport.height()));
    const double aspect = w / h;
    // Logical screen (+Y down) -> View space (+X right, +Y up, -Z forward)
    const double nx = (logicalPx.x() / w) * 2.0 - 1.0;
    const double ny = 1.0 - (logicalPx.y() / h) * 2.0;

    const double halfH = distance * std::tan(0.5 * fovYDeg * kDegToRadD);
    const double halfW = halfH * aspect;

    Mat3d Rt = orientation.toMatrix().transposed();
    auto viewToWorldPoint = [&](const Vec3d& pv) -> Vec3d {
        Vec3d shifted{pv.x - panViewOffset.x, pv.y - panViewOffset.y, pv.z + distance};
        return pivot + Rt * shifted;
    };

    if (orthographic) {
        Vec3d roView{nx * halfW, ny * halfH, distance + 40.0};
        outOriginAng = viewToWorldPoint(roView);
        outDirUnit = (Rt * Vec3d{0.0, 0.0, -1.0}).normalized();
    } else {
        outOriginAng = viewToWorldPoint({0.0, 0.0, 0.0});
        Vec3d rdView = Vec3d{nx * halfW, ny * halfH, -distance}.normalized();
        outDirUnit = (Rt * rdView).normalized();
    }
}

QString Mol3DSceneBatchBuilder::formatAtomViewportLabel(int atomIndex0Based,
                                                        const Atom3D& atom,
                                                        bool showElementLabels,
                                                        bool showIndexLabels) {
    if (!showElementLabels && !showIndexLabels) return QString();
    const QString sym = QString::fromStdString(atom.displaySymbol());
    if (showIndexLabels) {
        return QStringLiteral("(%1,%2)").arg(atomIndex0Based + 1).arg(sym);
    }
    return sym;
}

Mol3DCustomMaterialParams Mol3DCustomMaterialParams::forPreset(Mol3DSurfaceMaterial mat, Mol3DMaterialPreset theme) {
    Mol3DCustomMaterialParams p{};
    switch (mat) {
        case Mol3DSurfaceMaterial::AOChalky:
            p.ambient = 0.14f; p.diffuse = 0.88f; p.specular = 0.04f; p.shininess = 28.0f;
            p.metallic = 0.0f; p.rimStrength = 0.06f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.92f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::AOShiny:
            p.ambient = 0.12f; p.diffuse = 0.85f; p.specular = 0.36f; p.shininess = 54.0f;
            p.metallic = 0.0f; p.rimStrength = 0.16f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.86f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::AOEdgy:
            p.ambient = 0.12f; p.diffuse = 0.88f; p.specular = 0.28f; p.shininess = 48.0f;
            p.metallic = 0.0f; p.rimStrength = 0.18f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.82f; p.outlineStrength = 0.65f; p.outlineWidth = 0.93f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 2;
            return p;
        case Mol3DSurfaceMaterial::Opaque:
            p.ambient = 0.18f; p.diffuse = 0.72f; p.specular = 0.50f; p.shininess = 54.0f;
            p.metallic = 0.0f; p.rimStrength = 0.14f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.18f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::Glossy:
            p.ambient = 0.14f; p.diffuse = 0.68f; p.specular = 0.96f; p.shininess = 112.0f;
            p.metallic = 0.0f; p.rimStrength = 0.28f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.20f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::HardPlastic:
            p.ambient = 0.18f; p.diffuse = 0.60f; p.specular = 0.34f; p.shininess = 82.0f;
            p.metallic = 0.0f; p.rimStrength = 0.15f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.22f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::BrushedMetal:
            p.ambient = 0.20f; p.diffuse = 0.42f; p.specular = 0.62f; p.shininess = 18.0f;
            p.metallic = 0.85f; p.rimStrength = 0.32f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.35f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::MetallicPastel:
            p.ambient = 0.24f; p.diffuse = 0.50f; p.specular = 0.56f; p.shininess = 22.0f;
            p.metallic = 0.48f; p.rimStrength = 0.22f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.25f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::Edgy:
            p.ambient = 0.16f; p.diffuse = 0.70f; p.specular = 0.06f; p.shininess = 64.0f;
            p.metallic = 0.0f; p.rimStrength = 0.10f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.25f; p.outlineStrength = 0.75f; p.outlineWidth = 0.92f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 2;
            return p;
        case Mol3DSurfaceMaterial::EdgyShiny:
            p.ambient = 0.14f; p.diffuse = 0.68f; p.specular = 0.94f; p.shininess = 84.0f;
            p.metallic = 0.0f; p.rimStrength = 0.20f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.22f; p.outlineStrength = 0.85f; p.outlineWidth = 0.92f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 2;
            return p;
        case Mol3DSurfaceMaterial::Goodsell:
            p.ambient = 0.52f; p.diffuse = 0.62f; p.specular = 0.0f; p.shininess = 4.0f;
            p.metallic = 0.0f; p.rimStrength = 0.0f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.55f; p.outlineStrength = 2.80f; p.outlineWidth = 0.88f;
            p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 1;
            return p;
        case Mol3DSurfaceMaterial::Glass:
            p.ambient = 0.16f; p.diffuse = 0.42f; p.specular = 0.92f; p.shininess = 120.0f;
            p.metallic = 0.0f; p.rimStrength = 0.42f; p.silhouetteStrength = 0.0f;
            p.aoStrength = 0.15f; p.outlineStrength = 0.0f; p.outlineWidth = 0.90f;
            p.opacity = 0.32f; p.fresnelGlass = true; p.shadingMode = 0;
            return p;
        case Mol3DSurfaceMaterial::ThemeDefault:
        case Mol3DSurfaceMaterial::Custom:
        default:
            if (theme == Mol3DMaterialPreset::StudioMatte) {
                p.ambient = 0.42f; p.diffuse = 0.78f; p.specular = 0.22f; p.shininess = 28.0f;
                p.rimStrength = 0.16f; p.silhouetteStrength = 0.62f;
            } else if (theme == Mol3DMaterialPreset::GlossyDark) {
                p.ambient = 0.28f; p.diffuse = 0.78f; p.specular = 0.58f; p.shininess = 64.0f;
                p.rimStrength = 0.32f; p.silhouetteStrength = 0.0f;
            } else {
                p.ambient = 0.35f; p.diffuse = 0.78f; p.specular = 0.44f; p.shininess = 48.0f;
                p.rimStrength = 0.20f; p.silhouetteStrength = 0.15f;
            }
            p.metallic = 0.0f; p.aoStrength = 0.0f; p.outlineStrength = 0.0f;
            p.outlineWidth = 0.90f; p.opacity = 1.0f; p.fresnelGlass = false; p.shadingMode = 0;
            return p;
    }
}

ColorRGBA Mol3DSceneBatchBuilder::atomColor(const Atom3D& atom,
                                            Mol3DMaterialPreset preset,
                                            bool colorByPartialCharge,
                                            Mol3DColoringMethod method,
                                            int atomIndex0Based,
                                            int totalAtoms) {
    const auto& prefs = Mol3DColorPreferences::instance();
    if (atom.atomicNumber <= 0) {
        // Pure NICS/ESP ghost probe `Bq` (cyan-teal default) vs geometric dummy center `X` (magenta default)
        return prefs.effectiveElementColor(0, atom.isGhost, preset);
    }
    const Mol3DColoringMethod effMethod =
        (colorByPartialCharge && method == Mol3DColoringMethod::ElementCpk)
            ? Mol3DColoringMethod::PartialCharge
            : method;

    if (effMethod == Mol3DColoringMethod::PartialCharge && atom.hasPartialCharge) {
        float t = std::clamp(float((atom.partialCharge + 0.55) / 1.10), 0.0f, 1.0f);
        if (t < 0.5f) {
            float u = t * 2.0f;
            return {0.92f + 0.06f * u, 0.18f + 0.78f * u, 0.18f + 0.78f * u, 1.0f};
        }
        float u = (t - 0.5f) * 2.0f;
        return {0.98f * (1.0f - u) + 0.15f * u, 0.96f * (1.0f - u) + 0.38f * u, 0.96f * (1.0f - u) + 0.94f * u, 1.0f};
    }

    if (effMethod == Mol3DColoringMethod::AtomIndex) {
        const float t = (totalAtoms > 1)
            ? std::clamp(float(atomIndex0Based) / float(totalAtoms - 1), 0.0f, 1.0f)
            : 0.5f;
        // Smooth VMD-style spectral ramp: blue -> cyan -> green -> amber -> crimson
        auto lerpC = [](ColorRGBA a, ColorRGBA b, float u) -> ColorRGBA {
            return {a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u, 1.0f};
        };
        const ColorRGBA stops[5] = {
            {0.18f, 0.36f, 0.92f, 1.0f},
            {0.10f, 0.76f, 0.84f, 1.0f},
            {0.20f, 0.78f, 0.38f, 1.0f},
            {0.96f, 0.72f, 0.16f, 1.0f},
            {0.88f, 0.22f, 0.22f, 1.0f}
        };
        const float scaled = t * 4.0f;
        const int seg = std::clamp(int(std::floor(scaled)), 0, 3);
        return lerpC(stops[seg], stops[seg + 1], scaled - float(seg));
    }

    if (effMethod == Mol3DColoringMethod::Fragment) {
        static constexpr uint32_t kFragPalette[10] = {
            0x2563EB, 0xEA580C, 0x059669, 0x9333EA, 0xDC2626,
            0x0891B2, 0xCA8A04, 0xDB2777, 0x4F46E5, 0x16A34A
        };
        int fid = std::max(0, atom.fragmentId);
        return ColorRGBA::fromHex(kFragPalette[size_t(fid) % 10u], 1.0f);
    }

    ColorRGBA base{};
    if (effMethod == Mol3DColoringMethod::ElementVmd) {
        // Classic VMD Element palette (cyan carbon, crisp white H, vivid O/N/S, ochre P/halogens)
        switch (atom.atomicNumber) {
            case 1:  base = {0.96f, 0.96f, 0.97f, 1.0f}; break;
            case 6:  base = {0.25f, 0.75f, 0.75f, 1.0f}; break; // Iconic VMD cyan Carbon
            case 7:  base = {0.15f, 0.28f, 0.95f, 1.0f}; break;
            case 8:  base = {0.92f, 0.16f, 0.16f, 1.0f}; break;
            case 15: base = {0.55f, 0.55f, 0.22f, 1.0f}; break;
            case 16: base = {0.94f, 0.88f, 0.18f, 1.0f}; break;
            case 9:
            case 17: base = {0.24f, 0.78f, 0.36f, 1.0f}; break;
            case 35: base = {0.62f, 0.24f, 0.16f, 1.0f}; break;
            case 53: base = {0.54f, 0.20f, 0.72f, 1.0f}; break;
            default: base = prefs.effectiveElementColor(atom.atomicNumber, false, preset); break;
        }
    } else {
        base = prefs.effectiveElementColor(atom.atomicNumber, false, preset);
    }
    if (atom.isGhost) {
        // Basis-carrying counterpoise ghost (`El-Bq` / `El:`): pastel cyan-tinted appearance
        base.r = 0.55f * base.r + 0.45f * 0.38f;
        base.g = 0.55f * base.g + 0.45f * 0.88f;
        base.b = 0.55f * base.b + 0.45f * 0.96f;
    }
    return base;
}

bool Mol3DSceneBatchBuilder::isAtomVisible(const mol3d::Atom3D& atom,
                                           int atomIndex0Based,
                                           bool showHydrogens,
                                           const std::unordered_set<int>* selectedSet,
                                           int hotLinkAtomIndex) noexcept {
    if (atom.atomicNumber < 0) return false;
    if (!showHydrogens && atom.atomicNumber == 1 &&
        hotLinkAtomIndex != atomIndex0Based &&
        (!selectedSet || !selectedSet->count(atomIndex0Based))) {
        return false;
    }
    return true;
}

double Mol3DSceneBatchBuilder::bondDisplayRadius(Mol3DRepresentation rep, float bondRadiusScale) {
    const double bndScale = std::clamp(double(bondRadiusScale), 0.25, 2.20);
    const double rawBondR = (rep == Mol3DRepresentation::Licorice) ? 0.19
                          : (rep == Mol3DRepresentation::Cpk) ? 0.135
                          : (rep == Mol3DRepresentation::Lines) ? 0.032
                          : (rep == Mol3DRepresentation::Wireframe) ? 0.055
                          : 0.115;
    return rawBondR * bndScale;
}

double Mol3DSceneBatchBuilder::atomDisplayRadius(int atomicNumber, Mol3DRepresentation rep, float sphereScale) {
    const double sScale = std::clamp(double(sphereScale), 0.15, 1.80);
    if (atomicNumber <= 0) {
        switch (rep) {
            case Mol3DRepresentation::VdwSpacefill: return 0.55 * sScale;
            case Mol3DRepresentation::Licorice: return 0.17 * sScale;
            case Mol3DRepresentation::Wireframe: return 0.09 * sScale;
            case Mol3DRepresentation::Lines: return 0.045 * sScale;
            case Mol3DRepresentation::Cpk: return 0.28 * sScale;
            default: return 0.25 * sScale;
        }
    }
    const auto& ei = elementInfo3D(atomicNumber);
    switch (rep) {
        case Mol3DRepresentation::VdwSpacefill:
            return ei.vdwRadiusAng * sScale;
        case Mol3DRepresentation::Licorice:
            return 0.19 * sScale;
        case Mol3DRepresentation::Wireframe:
            return 0.075 * sScale;
        case Mol3DRepresentation::Lines:
            return 0.036 * sScale;
        case Mol3DRepresentation::BackboneTube:
            return ((atomicNumber == 1) ? 0.16 : 0.28) * sScale;
        case Mol3DRepresentation::Cpk:
            // Classic VMD CPK proportion (~0.27-0.31x vdW radius so H and heavy atoms show crisp chemical hierarchy)
            return std::clamp(ei.vdwRadiusAng * 0.275, 0.26, 0.72) * sScale;
        case Mol3DRepresentation::BallAndStick:
        default:
            return ((atomicNumber == 1) ? 0.24 : std::clamp(ei.covalentRadiusAng * 0.44 + 0.11, 0.28, 0.68)) * sScale;
    }
}

void Mol3DSceneBatchBuilder::buildSceneBatch(const Mol3DDocument& doc,
                                             const IsosurfaceMesh3D* activeSurface,
                                             const Mol3DCameraState& camera,
                                             QSize physicalViewportPx,
                                             const Mol3DBuildOptions& opts,
                                             bool transparentBackground,
                                             Mol3DRenderBatch& outBatch,
                                             const std::vector<IsosurfaceMesh3D>* extraOuterToInnerShells) {
    outBatch.spheres.clear();
    outBatch.cylinders.clear();
    outBatch.meshVertices.clear();
    outBatch.meshIndices.clear();
    outBatch.meshShellRanges.clear();
    outBatch.hudOverlayImage = QImage();

    // 1. Camera & Material UBO
    QMatrix4x4 viewM, projM;
    float nearP = 0.1f, farP = 200.0f, orthoH = 6.0f;
    camera.buildMatrices(physicalViewportPx, viewM, projM, nearP, farP, orthoH);
    bool invOk = false;
    QMatrix4x4 invProjM = projM.inverted(&invOk);

    std::memcpy(outBatch.ubo.viewMatrix, viewM.constData(), 16 * sizeof(float));
    std::memcpy(outBatch.ubo.projMatrix, projM.constData(), 16 * sizeof(float));
    std::memcpy(outBatch.ubo.invProjMatrix, invProjM.constData(), 16 * sizeof(float));
    outBatch.ubo.viewportAndNearFar[0] = float(std::max(1, physicalViewportPx.width()));
    outBatch.ubo.viewportAndNearFar[1] = float(std::max(1, physicalViewportPx.height()));
    outBatch.ubo.viewportAndNearFar[2] = nearP;
    outBatch.ubo.viewportAndNearFar[3] = farP;

    outBatch.ubo.cameraParams[0] = camera.orthographic ? 1.0f : 0.0f;
    outBatch.ubo.cameraParams[1] = orthoH;
    outBatch.ubo.cameraParams[2] = float(std::max(1.5, camera.distance));

    if (opts.material == Mol3DMaterialPreset::StudioMatte) {
        outBatch.clearColor = {0.968f, 0.976f, 0.988f, 1.0f};
        outBatch.ubo.lightDirAndAmbient[0] = 0.38f;
        outBatch.ubo.lightDirAndAmbient[1] = 0.56f;
        outBatch.ubo.lightDirAndAmbient[2] = 0.73f;
    } else if (opts.material == Mol3DMaterialPreset::GlossyDark) {
        outBatch.clearColor = {0.055f, 0.075f, 0.125f, 1.0f};
        outBatch.ubo.lightDirAndAmbient[0] = 0.45f;
        outBatch.ubo.lightDirAndAmbient[1] = 0.55f;
        outBatch.ubo.lightDirAndAmbient[2] = 0.70f;
    } else {
        // Classic Slate theme
        outBatch.clearColor = {0.265f, 0.355f, 0.545f, 1.0f};
        outBatch.ubo.lightDirAndAmbient[0] = 0.35f;
        outBatch.ubo.lightDirAndAmbient[1] = 0.48f;
        outBatch.ubo.lightDirAndAmbient[2] = 0.80f;
    }
    if (opts.useCustomLightDir) {
        const double az = double(opts.lightAzimuthDeg) * kDegToRadD;
        const double el = double(std::clamp(opts.lightElevationDeg, -75.0f, 85.0f)) * kDegToRadD;
        outBatch.ubo.lightDirAndAmbient[0] = float(std::cos(el) * std::sin(az));
        outBatch.ubo.lightDirAndAmbient[1] = float(std::sin(el));
        outBatch.ubo.lightDirAndAmbient[2] = float(std::cos(el) * std::cos(az));
    }

    const Mol3DCustomMaterialParams matP = (opts.surfaceMaterial == Mol3DSurfaceMaterial::Custom)
        ? opts.customMaterial
        : Mol3DCustomMaterialParams::forPreset(opts.surfaceMaterial, opts.material);

    outBatch.ubo.cameraParams[3]       = std::clamp(matP.silhouetteStrength, 0.0f, 1.0f);
    outBatch.ubo.lightDirAndAmbient[3] = std::clamp(matP.ambient, 0.0f, 1.0f);
    outBatch.ubo.materialParams[0]     = std::clamp(matP.specular, 0.0f, 1.5f);
    outBatch.ubo.materialParams[1]     = std::clamp(matP.shininess, 2.0f, 180.0f);
    outBatch.ubo.materialParams[2]     = std::clamp(matP.rimStrength, 0.0f, 1.2f);
    outBatch.ubo.materialParams[3]     = std::clamp(opts.depthFogStrength, 0.0f, 1.0f);

    outBatch.ubo.vmdMatParams0[0]      = std::clamp(matP.diffuse, 0.0f, 1.5f);
    outBatch.ubo.vmdMatParams0[1]      = std::clamp(matP.metallic, 0.0f, 1.0f);
    outBatch.ubo.vmdMatParams0[2]      = std::clamp(matP.opacity, 0.05f, 1.0f);
    outBatch.ubo.vmdMatParams0[3]      = std::clamp(matP.outlineStrength, 0.0f, 4.0f);

    outBatch.ubo.vmdMatParams1[0]      = std::clamp(matP.outlineWidth, 0.05f, 1.0f);
    outBatch.ubo.vmdMatParams1[1]      = std::clamp(matP.aoStrength, 0.0f, 1.0f);
    outBatch.ubo.vmdMatParams1[2]      = matP.fresnelGlass ? 1.0f : 0.0f;
    outBatch.ubo.vmdMatParams1[3]      = float(std::clamp(matP.shadingMode, 0, 2));

    // Preserve the theme backdrop RGB inside `bgAndFogColor.rgb` ALWAYS so transparent-background PNG exports
    // still evaluate Depth Cueing fog identically to the live viewport; only clearColor becomes transparent black!
    const ColorRGBA themeFogColor = outBatch.clearColor;
    if (transparentBackground) {
        outBatch.clearColor = {0.0f, 0.0f, 0.0f, 0.0f};
    }
    outBatch.ubo.bgAndFogColor[0] = themeFogColor.r;
    outBatch.ubo.bgAndFogColor[1] = themeFogColor.g;
    outBatch.ubo.bgAndFogColor[2] = themeFogColor.b;
    outBatch.ubo.bgAndFogColor[3] = transparentBackground ? 0.0f : 1.0f;

    if (doc.atoms.empty() && !activeSurface && opts.lassoLogicalPoints.size() < 2) return;

    // Effective displaced positions during active vibrational normal-mode animation
    const size_t nAtoms = doc.atoms.size();
    std::vector<Vec3d> animPos(nAtoms);
    const NormalMode3D* activeMode = (opts.activeNormalModeIndex >= 0 &&
                                      size_t(opts.activeNormalModeIndex) < doc.normalModes.size() &&
                                      doc.normalModes[size_t(opts.activeNormalModeIndex)].displacements.size() == nAtoms)
        ? &doc.normalModes[size_t(opts.activeNormalModeIndex)]
        : nullptr;
    const double dispFactor = activeMode ? (opts.normalModeAmplitudeAng * std::sin(opts.normalModePhaseRad)) : 0.0;
    for (size_t i = 0; i < nAtoms; ++i) {
        animPos[i] = doc.atoms[i].pos + (activeMode ? (activeMode->displacements[i] * dispFactor) : Vec3d{});
    }

    std::unordered_set<int> selSet(opts.selectedAtoms.begin(), opts.selectedAtoms.end());
    const float sphScale = std::clamp(opts.sphereScale, 0.15f, 1.80f);
    const float bndScale = std::clamp(opts.bondRadiusScale, 0.25f, 2.20f);

    // Analytical O(N) steric neighbor solid-angle ambient occlusion (cached across pure camera/lighting repaints!)
    std::vector<float> atomAo(nAtoms, 1.0f);
    if (matP.aoStrength > 0.01f && nAtoms > 1) {
        std::vector<float> effRad(nAtoms, 0.0f);
        std::vector<uint8_t> visMask(nAtoms, 0);
        uint64_t sig = 14695981039346656037ULL ^ (uint64_t(nAtoms) * 0x9E3779B97F4A7C15ULL);
        auto hashMix = [&](uint64_t v) {
            sig ^= v + 0x9E3779B97F4A7C15ULL + (sig << 6) + (sig >> 2);
        };
        for (size_t i = 0; i < nAtoms; ++i) {
            const auto& a = doc.atoms[i];
            if (!isAtomVisible(a, int(i), opts.showHydrogens, &selSet, opts.hotLinkAtomIndex)) {
                hashMix(0xFFFFFFFFULL);
                continue;
            }
            visMask[i] = 1;
            const float r = std::max(0.24f, float(atomDisplayRadius(a.atomicNumber, opts.representation, sphScale)));
            effRad[i] = r;
            const int64_t qx = static_cast<int64_t>(std::llround(animPos[i].x * 1e4));
            const int64_t qy = static_cast<int64_t>(std::llround(animPos[i].y * 1e4));
            const int64_t qz = static_cast<int64_t>(std::llround(animPos[i].z * 1e4));
            const int64_t qr = static_cast<int64_t>(std::llround(double(r) * 1e3));
            hashMix(static_cast<uint64_t>(qx));
            hashMix(static_cast<uint64_t>(qy));
            hashMix(static_cast<uint64_t>(qz));
            hashMix(static_cast<uint64_t>(qr));
        }

        struct AoCacheEntry {
            uint64_t sig = 0;
            size_t count = 0;
            std::vector<float> ao;
        };
        static std::mutex s_aoCacheMutex;
        static std::array<AoCacheEntry, 4> s_aoCache{};
        static size_t s_aoWriteIdx = 0;

        bool cacheHit = false;
        {
            std::lock_guard<std::mutex> lk(s_aoCacheMutex);
            for (const auto& entry : s_aoCache) {
                if (entry.count == nAtoms && entry.sig == sig && entry.ao.size() == nAtoms) {
                    atomAo = entry.ao;
                    cacheHit = true;
                    break;
                }
            }
        }

        if (!cacheHit) {
            constexpr double kAoCell = 4.6;
            auto aoKey = [](int cx, int cy, int cz) -> uint64_t {
                uint64_t ux = static_cast<uint64_t>(static_cast<uint32_t>(cx + 32768)) & 0xFFFFFULL;
                uint64_t uy = static_cast<uint64_t>(static_cast<uint32_t>(cy + 32768)) & 0xFFFFFULL;
                uint64_t uz = static_cast<uint64_t>(static_cast<uint32_t>(cz + 32768)) & 0xFFFFFULL;
                return (ux << 40) | (uy << 20) | uz;
            };
            std::unordered_map<uint64_t, std::vector<int>> aoGrid;
            aoGrid.reserve(nAtoms);
            for (size_t i = 0; i < nAtoms; ++i) {
                if (!visMask[i]) continue;
                int cx = int(std::floor(animPos[i].x / kAoCell));
                int cy = int(std::floor(animPos[i].y / kAoCell));
                int cz = int(std::floor(animPos[i].z / kAoCell));
                aoGrid[aoKey(cx, cy, cz)].push_back(int(i));
            }
            for (size_t i = 0; i < nAtoms; ++i) {
                if (!visMask[i]) continue;
                int cx = int(std::floor(animPos[i].x / kAoCell));
                int cy = int(std::floor(animPos[i].y / kAoCell));
                int cz = int(std::floor(animPos[i].z / kAoCell));
                double occ = 0.0;
                const double ri = double(effRad[i]);
                for (int dx = -1; dx <= 1; ++dx) {
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dz = -1; dz <= 1; ++dz) {
                            auto it = aoGrid.find(aoKey(cx + dx, cy + dy, cz + dz));
                            if (it == aoGrid.end()) continue;
                            for (int j : it->second) {
                                if (j == int(i)) continue;
                                double d2 = (animPos[size_t(j)] - animPos[i]).normSq();
                                if (d2 < 0.04 || d2 > kAoCell * kAoCell) continue;
                                double rj = double(effRad[size_t(j)]);
                                double falloff = 1.0 - std::sqrt(d2) / kAoCell;
                                double omega = (rj * rj) / (d2 + ri * ri * 0.45);
                                occ += omega * falloff * 0.95;
                            }
                        }
                    }
                }
                // Smooth exponential cavity falloff in [0.28, 1.0]
                atomAo[i] = float(std::clamp(0.28 + 0.72 * std::exp(-0.42 * occ), 0.28, 1.0));
            }
            {
                std::lock_guard<std::mutex> lk(s_aoCacheMutex);
                s_aoCache[s_aoWriteIdx] = AoCacheEntry{sig, nAtoms, atomAo};
                s_aoWriteIdx = (s_aoWriteIdx + 1) % s_aoCache.size();
            }
        }
    }

    // 2. Atom Sphere Impostors (including Z==0 Ghost `Bq` probes and Dummy `X` centers)
    for (size_t i = 0; i < nAtoms; ++i) {
        const auto& a = doc.atoms[i];
        if (!isAtomVisible(a, int(i), opts.showHydrogens, &selSet, opts.hotLinkAtomIndex)) continue;
        ColorRGBA col = atomColor(a, opts.material, opts.colorByPartialCharge, opts.coloringMethod, int(i), int(nAtoms));
        float rad = float(atomDisplayRadius(a.atomicNumber, opts.representation, sphScale));
        bool isHotLink = (opts.hotLinkAtomIndex == int(i));
        bool isSelected = isHotLink || (selSet.count(int(i)) > 0);
        SphereImpostorInstance sp;
        sp.cx = float(animPos[i].x);
        sp.cy = float(animPos[i].y);
        sp.cz = float(animPos[i].z);
        sp.radius = rad;
        sp.r = col.r; sp.g = col.g; sp.b = col.b; sp.a = col.a;
        sp.selected = isSelected ? 1.0f : 0.0f;
        sp.highlightKind = isHotLink ? 1.0f : 0.0f; // 1.0 = golden-amber 3D Link-Point halo!
        sp.atomIndex = float(i);
        sp.outlineScale = atomAo[i]; // Carries per-atom analytical steric AO into mol3d_sphere.frag!
        outBatch.spheres.push_back(sp);
    }

    // 3. Bond Cylinder Impostors (Single, Double, Triple, Aromatic, Coordination / TS Dashed)
    if (opts.representation != Mol3DRepresentation::VdwSpacefill) {
        auto pushCyl = [&](const Vec3d& p0, const Vec3d& p1, float r0, float r1,
                           ColorRGBA cA, ColorRGBA cB, float kind, bool sel, float dashes, float bondAo = 1.0f) {
            CylinderImpostorInstance ci;
            ci.p0x = float(p0.x); ci.p0y = float(p0.y); ci.p0z = float(p0.z); ci.r0 = r0;
            ci.p1x = float(p1.x); ci.p1y = float(p1.y); ci.p1z = float(p1.z); ci.r1 = r1;
            ci.rA = cA.r; ci.gA = cA.g; ci.bA = cA.b; ci.aA = cA.a;
            ci.rB = cB.r; ci.gB = cB.g; ci.bB = cB.b; ci.aB = cB.a;
            ci.kind = kind;
            ci.selected = sel ? 1.0f : 0.0f;
            ci.dashCount = dashes;
            ci.reserved = bondAo; // Carries endpoint steric AO into mol3d_cylinder.frag!
            outBatch.cylinders.push_back(ci);
        };

        std::vector<BondStickGeom> sticks;
        sticks.reserve(3);
        for (const auto& b : doc.bonds) {
            if (b.atomA < 0 || b.atomB < 0 || size_t(b.atomA) >= nAtoms || size_t(b.atomB) >= nAtoms) continue;
            const auto& aA = doc.atoms[size_t(b.atomA)];
            const auto& aB = doc.atoms[size_t(b.atomB)];
            if (!isAtomVisible(aA, b.atomA, opts.showHydrogens, &selSet, opts.hotLinkAtomIndex) ||
                !isAtomVisible(aB, b.atomB, opts.showHydrogens, &selSet, opts.hotLinkAtomIndex)) {
                continue;
            }

            ColorRGBA cA = atomColor(aA, opts.material, opts.colorByPartialCharge, opts.coloringMethod, b.atomA, int(nAtoms));
            ColorRGBA cB = atomColor(aB, opts.material, opts.colorByPartialCharge, opts.coloringMethod, b.atomB, int(nAtoms));
            const float bAo = 0.5f * (atomAo[size_t(b.atomA)] + atomAo[size_t(b.atomB)]);
            bool bothSel = selSet.count(b.atomA) > 0 && selSet.count(b.atomB) > 0;

            emitRenderedBondSticks(doc, animPos, b, opts.representation, bndScale, opts.showMultipleBonds, sticks);
            for (const auto& st : sticks) {
                pushCyl(st.p0, st.p1, st.radius, st.radius, cA, cB, st.kind, bothSel, st.dashCount, bAo);
            }
        }

        // Smooth Backbone Tube spline through sequentially spaced C-alpha / P atoms within the same chain/fragment
        if (opts.representation == Mol3DRepresentation::BackboneTube) {
            struct BackboneNode { Vec3d pos; int fragId; bool isPhosphorus; };
            std::vector<BackboneNode> nodes;
            for (size_t i = 0; i < nAtoms; ++i) {
                bool isCa = (doc.atoms[i].customLabel == "CA");
                bool isP = (!isCa && doc.atoms[i].atomicNumber == 15 && doc.neighborsOf(int(i), false).size() == 4);
                if (isCa || isP) {
                    nodes.push_back({animPos[i], doc.atoms[i].fragmentId, isP});
                }
            }
            if (nodes.size() >= 2) {
                ColorRGBA tubeCol{0.18f, 0.62f, 0.86f, 1.0f};
                auto canLink = [&](size_t a, size_t b) {
                    if (nodes[a].fragId != nodes[b].fragId || nodes[a].isPhosphorus != nodes[b].isPhosphorus) return false;
                    double d = (nodes[b].pos - nodes[a].pos).norm();
                    return nodes[a].isPhosphorus ? (d >= 4.2 && d <= 7.4) : (d >= 2.5 && d <= 4.5);
                };
                for (size_t i = 0; i + 1 < nodes.size(); ++i) {
                    if (!canLink(i, i + 1)) continue;
                    Vec3d p1 = nodes[i].pos;
                    Vec3d p2 = nodes[i + 1].pos;
                    Vec3d p0 = (i > 0 && canLink(i - 1, i)) ? nodes[i - 1].pos : p1;
                    Vec3d p3 = (i + 2 < nodes.size() && canLink(i + 1, i + 2)) ? nodes[i + 2].pos : p2;
                    Vec3d prev = p1;
                    for (int s = 1; s <= 6; ++s) {
                        double t = double(s) / 6.0;
                        double t2 = t * t, t3 = t2 * t;
                        Vec3d cur = (p1 * 2.0 + (p2 - p0) * t + (p0 * 2.0 - p1 * 5.0 + p2 * 4.0 - p3) * t2 +
                                     (p1 * 3.0 - p0 - p2 * 3.0 + p3) * t3) * 0.5;
                        pushCyl(prev, cur, 0.24f, 0.24f, tubeCol, tubeCol, 1.0f, false, 0.0f);
                        prev = cur;
                    }
                }
            }
        }

        // Optional Non-Covalent Hydrogen Bonds (D-H ... A with O(N) spatial cell lookup & chemical lone-pair checks)
        if (opts.showHydrogenBonds && opts.showHydrogens) {
            ColorRGBA hbCol{0.16f, 0.78f, 0.58f, 1.0f};
            std::vector<std::vector<std::pair<int, double>>> covAdj(nAtoms); // (neighborIdx, effectiveBondOrder)
            for (const auto& b : doc.bonds) {
                if (b.isCoordination) continue;
                if (b.atomA >= 0 && b.atomB >= 0 && size_t(b.atomA) < nAtoms && size_t(b.atomB) < nAtoms) {
                    const double effBo = b.isAromatic ? 1.5 : b.order;
                    covAdj[size_t(b.atomA)].push_back({b.atomB, effBo});
                    covAdj[size_t(b.atomB)].push_back({b.atomA, effBo});
                }
            }

            constexpr double kCellAng = 2.60;
            auto cellKey = [&](int cx, int cy, int cz) -> uint64_t {
                uint64_t ux = static_cast<uint64_t>(static_cast<uint32_t>(cx + 32768)) & 0xFFFFFULL;
                uint64_t uy = static_cast<uint64_t>(static_cast<uint32_t>(cy + 32768)) & 0xFFFFFULL;
                uint64_t uz = static_cast<uint64_t>(static_cast<uint32_t>(cz + 32768)) & 0xFFFFFULL;
                return (ux << 40) | (uy << 20) | uz;
            };
            std::unordered_map<uint64_t, std::vector<int>> accGrid;
            accGrid.reserve(nAtoms / 3 + 1);

            for (size_t acc = 0; acc < nAtoms; ++acc) {
                if (doc.atoms[acc].isGhost) continue;
                int zA = doc.atoms[acc].atomicNumber;
                if (zA != 7 && zA != 8 && zA != 9) continue;
                if (doc.atoms[acc].formalCharge > 0) continue;
                // Covalent C-F rarely acts as classic H-bond acceptor (unlike F- anion or HF);
                // delocalized 3-coordinate amide N adjacent to C=O lacks localized basic lone pair
                if (zA == 9 && !covAdj[acc].empty() && doc.atoms[acc].formalCharge == 0) {
                    bool isHF = (covAdj[acc].size() == 1 && doc.atoms[size_t(covAdj[acc][0].first)].atomicNumber == 1);
                    if (!isHF) continue;
                }
                int maxCoordForLonePair = (zA == 7) ? 3 : ((zA == 8) ? 2 : 1);
                if (int(covAdj[acc].size()) > maxCoordForLonePair) continue;
                if (zA == 7 && covAdj[acc].size() == 3) {
                    bool amideLike = false;
                    for (auto [nb, _boN] : covAdj[acc]) {
                        (void)_boN;
                        if (doc.atoms[size_t(nb)].atomicNumber == 6) {
                            for (auto [cNb, boCO] : covAdj[size_t(nb)]) {
                                if ((doc.atoms[size_t(cNb)].atomicNumber == 8 || doc.atoms[size_t(cNb)].atomicNumber == 16) &&
                                    boCO >= 1.75) {
                                    amideLike = true;
                                    break;
                                }
                            }
                        }
                        if (amideLike) break;
                    }
                    if (amideLike) continue;
                }
                int cx = int(std::floor(animPos[acc].x / kCellAng));
                int cy = int(std::floor(animPos[acc].y / kCellAng));
                int cz = int(std::floor(animPos[acc].z / kCellAng));
                accGrid[cellKey(cx, cy, cz)].push_back(int(acc));
            }

            if (!accGrid.empty()) {
                for (size_t hi = 0; hi < nAtoms; ++hi) {
                    if (doc.atoms[hi].isGhost || doc.atoms[hi].atomicNumber != 1 || covAdj[hi].size() != 1) continue;
                    int donor = covAdj[hi][0].first;
                    if (doc.atoms[size_t(donor)].isGhost) continue;
                    int zD = doc.atoms[size_t(donor)].atomicNumber;
                    if (zD != 7 && zD != 8 && zD != 9) continue;
                    int hcx = int(std::floor(animPos[hi].x / kCellAng));
                    int hcy = int(std::floor(animPos[hi].y / kCellAng));
                    int hcz = int(std::floor(animPos[hi].z / kCellAng));
                    for (int dx = -1; dx <= 1; ++dx) {
                        for (int dy = -1; dy <= 1; ++dy) {
                            for (int dz = -1; dz <= 1; ++dz) {
                                auto it = accGrid.find(cellKey(hcx + dx, hcy + dy, hcz + dz));
                                if (it == accGrid.end()) continue;
                                for (int acc : it->second) {
                                    if (acc == donor || acc == int(hi)) continue;
                                    double dHA = (animPos[hi] - animPos[size_t(acc)]).norm();
                                    if (dHA < 1.45 || dHA > 2.55) continue;
                                    Vec3d uDH = (animPos[size_t(donor)] - animPos[hi]).normalized();
                                    Vec3d uAH = (animPos[size_t(acc)] - animPos[hi]).normalized();
                                    if (uDH.dot(uAH) < -0.573) { // > 125 deg
                                        pushCyl(animPos[hi], animPos[size_t(acc)], 0.048f, 0.048f, hbCol, hbCol, 0.0f, false, 6.0f);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // 4. 3D Vector Arrows (Dipole Moment Vector & Vibrational Normal Mode Displacement Vectors & Inquire 3D HUD!)
    auto emitArrow3D = [&](const Vec3d& start, const Vec3d& end, float shaftR, ColorRGBA col) {
        Vec3d d = end - start;
        double len = d.norm();
        if (len < 0.08) return;
        Vec3d u = d / len;
        double headLen = std::min(len * 0.36, double(shaftR) * 4.5);
        Vec3d neck = end - u * headLen;
        CylinderImpostorInstance shaft{};
        shaft.p0x = float(start.x); shaft.p0y = float(start.y); shaft.p0z = float(start.z); shaft.r0 = shaftR;
        shaft.p1x = float(neck.x);  shaft.p1y = float(neck.y);  shaft.p1z = float(neck.z);  shaft.r1 = shaftR;
        shaft.rA = shaft.rB = col.r; shaft.gA = shaft.gB = col.g; shaft.bA = shaft.bB = col.b; shaft.aA = shaft.aB = col.a;
        shaft.kind = 0.0f;
        outBatch.cylinders.push_back(shaft);

        CylinderImpostorInstance cone = shaft;
        cone.p0x = float(neck.x); cone.p0y = float(neck.y); cone.p0z = float(neck.z); cone.r0 = shaftR * 2.35f;
        cone.p1x = float(end.x);  cone.p1y = float(end.y);  cone.p1z = float(end.z);  cone.r1 = 0.002f;
        cone.kind = 2.0f;
        outBatch.cylinders.push_back(cone);
    };

    if (opts.showDipoleVector && doc.hasDipole && doc.dipoleDebye.norm() > 1.0e-4) {
        Vec3d anchor = (opts.dipoleAnchorMode == 1) ? doc.centerOfNuclearCharge()
                     : ((opts.dipoleAnchorMode == 2) ? Vec3d{0.0, 0.0, 0.0} : doc.centroid(true));
        Vec3d dir = opts.dipoleChemicalConvention ? (-doc.dipoleDebye.normalized()) : doc.dipoleDebye.normalized();
        Vec3d vec = dir * std::clamp(doc.dipoleDebye.norm() * 0.85, 1.2, 4.5);
        Vec3d tail = anchor - vec * 0.5;
        Vec3d tip  = anchor + vec * 0.5;
        ColorRGBA dipCol = opts.dipoleChemicalConvention
            ? ColorRGBA{0.88f, 0.28f, 0.62f, 1.0f}
            : ColorRGBA{0.95f, 0.62f, 0.08f, 1.0f};
        emitArrow3D(tail, tip, 0.065f, dipCol);
        // Chemical convention (+--->) adds a perpendicular cross-bar near the positive tail!
        if (opts.dipoleChemicalConvention) {
            Vec3d helper = (std::abs(dir.z) < 0.85) ? Vec3d{0.0, 0.0, 1.0} : Vec3d{1.0, 0.0, 0.0};
            Vec3d perp = dir.cross(helper).normalized() * 0.24;
            Vec3d crossCenter = tail + dir * 0.22;
            CylinderImpostorInstance bar{};
            Vec3d b0 = crossCenter - perp, b1 = crossCenter + perp;
            bar.p0x = float(b0.x); bar.p0y = float(b0.y); bar.p0z = float(b0.z); bar.r0 = 0.048f;
            bar.p1x = float(b1.x); bar.p1y = float(b1.y); bar.p1z = float(b1.z); bar.r1 = 0.048f;
            bar.rA = bar.rB = dipCol.r; bar.gA = bar.gB = dipCol.g; bar.bA = bar.bB = dipCol.b; bar.aA = bar.aB = 1.0f;
            bar.kind = 1.0f;
            outBatch.cylinders.push_back(bar);
        }
    }

    if (opts.showNormalModeVectors && activeMode) {
        ColorRGBA vCol{0.15f, 0.82f, 0.42f, 1.0f};
        for (size_t i = 0; i < nAtoms; ++i) {
            Vec3d dv = activeMode->displacements[i] * 1.35;
            if (dv.norm() > 0.12) {
                emitArrow3D(animPos[i], animPos[i] + dv, 0.045f, vCol);
            }
        }
    }

    // 3D Inquire / Selection Geometric Indicator (2 atoms = dashed distance line, 3 atoms = 3D angle arc!)
    if (opts.selectedAtoms.size() >= 2) {
        ColorRGBA hudCol{0.98f, 0.58f, 0.10f, 1.0f};
        auto validSel = [&](size_t k) -> bool {
            return k < opts.selectedAtoms.size() && opts.selectedAtoms[k] >= 0 && size_t(opts.selectedAtoms[k]) < nAtoms;
        };
        if (validSel(0) && validSel(1)) {
            const Vec3d& p0 = animPos[size_t(opts.selectedAtoms[0])];
            const Vec3d& p1 = animPos[size_t(opts.selectedAtoms[1])];
            if (doc.findBondIndex(opts.selectedAtoms[0], opts.selectedAtoms[1]) < 0) {
                CylinderImpostorInstance ln{};
                ln.p0x = float(p0.x); ln.p0y = float(p0.y); ln.p0z = float(p0.z); ln.r0 = 0.036f;
                ln.p1x = float(p1.x); ln.p1y = float(p1.y); ln.p1z = float(p1.z); ln.r1 = 0.036f;
                ln.rA = ln.rB = hudCol.r; ln.gA = ln.gB = hudCol.g; ln.bA = ln.bB = hudCol.b; ln.aA = ln.aB = 1.0f;
                ln.dashCount = 8.0f;
                outBatch.cylinders.push_back(ln);
            }
        }
        if (opts.selectedAtoms.size() >= 3 && validSel(0) && validSel(1) && validSel(2)) {
            const Vec3d& pA = animPos[size_t(opts.selectedAtoms[0])];
            const Vec3d& pB = animPos[size_t(opts.selectedAtoms[1])];
            const Vec3d& pC = animPos[size_t(opts.selectedAtoms[2])];
            Vec3d u = (pA - pB).normalized();
            Vec3d v = (pC - pB).normalized();
            double ang = std::acos(std::clamp(u.dot(v), -1.0, 1.0));
            Vec3d axis = u.cross(v);
            if (axis.normSq() > 1e-6 && ang > 0.05) {
                axis = axis.normalized();
                double rArc = 0.65;
                Vec3d prev = pB + u * rArc;
                for (int s = 1; s <= 12; ++s) {
                    Vec3d cur = pB + (Mat3d::axisAngle(axis, ang * double(s) / 12.0) * u) * rArc;
                    CylinderImpostorInstance seg{};
                    seg.p0x = float(prev.x); seg.p0y = float(prev.y); seg.p0z = float(prev.z); seg.r0 = 0.028f;
                    seg.p1x = float(cur.x);  seg.p1y = float(cur.y);  seg.p1z = float(cur.z);  seg.r1 = 0.028f;
                    seg.rA = seg.rB = hudCol.r; seg.gA = seg.gB = hudCol.g; seg.bA = seg.bB = hudCol.b; seg.aA = seg.aB = 1.0f;
                    seg.kind = 1.0f;
                    outBatch.cylinders.push_back(seg);
                    prev = cur;
                }
            }
        }
    }

    // Unified back-to-front depth sort interleaving spheres AND cylinders when using translucent / Fresnel Glass materials
    outBatch.translucentMoleculeRuns.clear();
    outBatch.translucentMeshBehindMolecule = false;
    auto viewZOf = [&](float wx, float wy, float wz) -> float {
        return (viewM * QVector4D(wx, wy, wz, 1.0f)).z();
    };
    float molMinViewZ = 1e30f;
    if (isMoleculeBatchTranslucent(outBatch.ubo)) {
        struct PrimRef {
            int64_t qz = 0; // Independently quantized depth guarantees exact strict weak ordering for std::sort!
            uint8_t isSphere = 1;
            uint32_t oldIndex = 0;
        };
        std::vector<PrimRef> order;
        order.reserve(outBatch.spheres.size() + outBatch.cylinders.size());
        for (size_t i = 0; i < outBatch.spheres.size(); ++i) {
            const auto& s = outBatch.spheres[i];
            const float z = viewZOf(s.cx, s.cy, s.cz);
            molMinViewZ = std::min(molMinViewZ, z - s.radius);
            order.push_back({static_cast<int64_t>(std::llround(double(z) * 1e4)), 1u, static_cast<uint32_t>(i)});
        }
        for (size_t i = 0; i < outBatch.cylinders.size(); ++i) {
            const auto& c = outBatch.cylinders[i];
            const float zMid = viewZOf(0.5f * (c.p0x + c.p1x), 0.5f * (c.p0y + c.p1y), 0.5f * (c.p0z + c.p1z));
            molMinViewZ = std::min(molMinViewZ, zMid - std::max(c.r0, c.r1));
            order.push_back({static_cast<int64_t>(std::llround(double(zMid) * 1e4)), 0u, static_cast<uint32_t>(i)});
        }
        // More negative viewZ = farther from camera -> draw first; deterministic strict weak ordering!
        std::sort(order.begin(), order.end(), [](const PrimRef& a, const PrimRef& b) {
            return std::tie(a.qz, a.isSphere, a.oldIndex) < std::tie(b.qz, b.isSphere, b.oldIndex);
        });

        std::vector<SphereImpostorInstance> sortedSpheres;
        std::vector<CylinderImpostorInstance> sortedCylinders;
        sortedSpheres.reserve(outBatch.spheres.size());
        sortedCylinders.reserve(outBatch.cylinders.size());
        for (const auto& pr : order) {
            const bool isSph = (pr.isSphere != 0u);
            uint32_t newIdx = 0;
            if (isSph) {
                newIdx = static_cast<uint32_t>(sortedSpheres.size());
                sortedSpheres.push_back(outBatch.spheres[pr.oldIndex]);
            } else {
                newIdx = static_cast<uint32_t>(sortedCylinders.size());
                sortedCylinders.push_back(outBatch.cylinders[pr.oldIndex]);
            }
            if (!outBatch.translucentMoleculeRuns.empty() &&
                outBatch.translucentMoleculeRuns.back().isSphere == isSph &&
                outBatch.translucentMoleculeRuns.back().firstInstance + outBatch.translucentMoleculeRuns.back().instanceCount == newIdx) {
                ++outBatch.translucentMoleculeRuns.back().instanceCount;
            } else {
                outBatch.translucentMoleculeRuns.push_back({isSph, newIdx, 1u});
            }
        }
        outBatch.spheres = std::move(sortedSpheres);
        outBatch.cylinders = std::move(sortedCylinders);
    }

    // 5. Molecular Orbital / Electron Density / Multi-Shell Cloud / ESP Isosurface Mesh(es)
    auto appendOneShellMesh = [&](const IsosurfaceMesh3D& surf, float overrideAlpha) {
        if (surf.empty()) return;
        uint32_t rangeStart = static_cast<uint32_t>(outBatch.meshIndices.size());
        auto appendHalf = [&](const std::vector<SurfaceVertex3D>& sv, const std::vector<uint32_t>& si) {
            uint32_t base = static_cast<uint32_t>(outBatch.meshVertices.size());
            outBatch.meshVertices.reserve(outBatch.meshVertices.size() + sv.size());
            for (const auto& v : sv) {
                float a = (overrideAlpha > 0.0f) ? overrideAlpha : v.color.a;
                outBatch.meshVertices.push_back({
                    v.posAngstrom.x, v.posAngstrom.y, v.posAngstrom.z,
                    v.normalWorld.x, v.normalWorld.y, v.normalWorld.z,
                    v.color.r, v.color.g, v.color.b, a
                });
            }
            outBatch.meshIndices.reserve(outBatch.meshIndices.size() + si.size());
            for (uint32_t idx : si) outBatch.meshIndices.push_back(base + idx);
        };
        appendHalf(surf.positiveVertices, surf.positiveIndices);
        appendHalf(surf.negativeVertices, surf.negativeIndices);
        uint32_t count = static_cast<uint32_t>(outBatch.meshIndices.size()) - rangeStart;
        if (count > 0) outBatch.meshShellRanges.push_back({rangeStart, count});
    };

    if (extraOuterToInnerShells && !extraOuterToInnerShells->empty()) {
        outBatch.meshIsTranslucent = true;
        // Scale relative per-shell alphas (e.g. 0.16, 0.30, 0.52) by the user's global opacity slider
        const float opacityScale = std::clamp(opts.surfaceOpacity / 0.74f, 0.12f, 1.50f);
        auto appendScaledShell = [&](const IsosurfaceMesh3D& sh) {
            if (sh.empty()) return;
            uint32_t rangeStart = static_cast<uint32_t>(outBatch.meshIndices.size());
            auto appendHalfScaled = [&](const std::vector<SurfaceVertex3D>& sv, const std::vector<uint32_t>& si) {
                uint32_t base = static_cast<uint32_t>(outBatch.meshVertices.size());
                outBatch.meshVertices.reserve(outBatch.meshVertices.size() + sv.size());
                for (const auto& v : sv) {
                    float a = std::clamp(v.color.a * opacityScale, 0.03f, 0.96f);
                    outBatch.meshVertices.push_back({
                        v.posAngstrom.x, v.posAngstrom.y, v.posAngstrom.z,
                        v.normalWorld.x, v.normalWorld.y, v.normalWorld.z,
                        v.color.r, v.color.g, v.color.b, a
                    });
                }
                outBatch.meshIndices.reserve(outBatch.meshIndices.size() + si.size());
                for (uint32_t idx : si) outBatch.meshIndices.push_back(base + idx);
            };
            appendHalfScaled(sh.positiveVertices, sh.positiveIndices);
            appendHalfScaled(sh.negativeVertices, sh.negativeIndices);
            uint32_t count = static_cast<uint32_t>(outBatch.meshIndices.size()) - rangeStart;
            if (count > 0) outBatch.meshShellRanges.push_back({rangeStart, count});
        };
        // Outermost shell is stored in `activeSurface`, followed by inner shells in `extraOuterToInnerShells`
        if (activeSurface && !activeSurface->empty()) {
            appendScaledShell(*activeSurface);
        }
        for (const auto& sh : *extraOuterToInnerShells) {
            appendScaledShell(sh);
        }
    } else if (activeSurface && !activeSurface->empty()) {
        outBatch.meshIsTranslucent = opts.surfaceTranslucent;
        const float alpha = opts.surfaceTranslucent ? std::clamp(opts.surfaceOpacity, 0.10f, 0.96f) : 1.0f;
        appendOneShellMesh(*activeSurface, alpha);
    }

    if (outBatch.meshIsTranslucent && !outBatch.meshVertices.empty() && isMoleculeBatchTranslucent(outBatch.ubo) && molMinViewZ < 1e20f) {
        float meshMaxViewZ = -1e30f;
        for (const auto& mv : outBatch.meshVertices) {
            meshMaxViewZ = std::max(meshMaxViewZ, viewZOf(mv.px, mv.py, mv.pz));
        }
        outBatch.translucentMeshBehindMolecule = (meshMaxViewZ <= molMinViewZ);
    }

    // 6. 2D Premultiplied RGBA8 HUD Overlay (Atom Element/Serial Labels `C`, `(7,C)` & Live Freehand Lasso Contour)
    const bool wantLabels = !doc.atoms.empty() && (opts.showAtomElementLabels || opts.showAtomIndexLabels);
    const bool wantLasso = opts.lassoLogicalPoints.size() >= 2;
    if ((wantLabels || wantLasso) && physicalViewportPx.width() >= 16 && physicalViewportPx.height() >= 16) {
        const int pw = physicalViewportPx.width();
        const int ph = physicalViewportPx.height();
        const float effDpr = std::clamp(opts.dpr, 0.5f, 6.0f);

        QImage hud(pw, ph, QImage::Format_RGBA8888_Premultiplied);
        hud.fill(Qt::transparent);
        QPainter hp(&hud);
        hp.setRenderHint(QPainter::Antialiasing, true);
        hp.setRenderHint(QPainter::TextAntialiasing, true);

        if (wantLabels) {
            const auto& prefs = Mol3DColorPreferences::instance();
            const QColor textCol = prefs.labelQColor();
            const int luma = (textCol.red() * 299 + textCol.green() * 587 + textCol.blue() * 114) / 1000;
            const QColor haloCol = (luma < 118) ? QColor(255, 255, 255, 238) : QColor(15, 23, 42, 238);

            QFont font(QStringLiteral("Helvetica Neue"));
            font.setStyleHint(QFont::SansSerif);
            font.setWeight(QFont::Bold);
            const int pxFont = std::max(9, int(std::lround(double(prefs.labelFontSizePt()) * double(effDpr) * 1.22)));
            font.setPixelSize(pxFont);
            hp.setFont(font);
            QFontMetricsF fm(font);

            struct ProjectedAtomLabel {
                QPointF posPx;
                float depth = 0.0f;
                QString text;
            };
            std::vector<ProjectedAtomLabel> labels;
            labels.reserve(nAtoms);
            for (size_t i = 0; i < nAtoms; ++i) {
                const auto& a = doc.atoms[i];
                if (a.atomicNumber < 0) continue;
                if (!opts.showHydrogens && a.atomicNumber == 1 &&
                    !selSet.count(int(i)) && opts.hotLinkAtomIndex != int(i)) {
                    continue;
                }
                QPointF ptPx;
                float depth = 0.0f;
                if (!camera.worldToLogicalScreen(animPos[i], physicalViewportPx, ptPx, &depth)) continue;
                if (ptPx.x() < -60.0 || ptPx.x() > double(pw) + 60.0 ||
                    ptPx.y() < -40.0 || ptPx.y() > double(ph) + 40.0) {
                    continue;
                }
                QString lbl = formatAtomViewportLabel(int(i), a, opts.showAtomElementLabels, opts.showAtomIndexLabels);
                if (!lbl.isEmpty()) {
                    labels.push_back({ptPx, depth, std::move(lbl)});
                }
            }

            // Back-to-front ordering so nearer atoms' labels paint cleanly on top of occluded atoms
            std::sort(labels.begin(), labels.end(),
                      [](const ProjectedAtomLabel& a, const ProjectedAtomLabel& b) { return a.depth > b.depth; });

            const QPen haloPen(haloCol, std::max(2.2, 2.55 * double(effDpr)),
                               Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            for (const auto& item : labels) {
                const QRectF br = fm.tightBoundingRect(item.text);
                const QPointF baseline(item.posPx.x() - br.width() * 0.5 - br.left(),
                                       item.posPx.y() + br.height() * 0.5 - br.bottom());
                QPainterPath path;
                path.addText(baseline, font, item.text);
                if (prefs.labelHaloEnabled()) {
                    hp.strokePath(path, haloPen);
                }
                hp.fillPath(path, textCol);
            }
        }

        if (wantLasso) {
            QPolygonF poly;
            poly.reserve(int(opts.lassoLogicalPoints.size()));
            for (const QPointF& lp : opts.lassoLogicalPoints) {
                poly.push_back(QPointF(lp.x() * double(effDpr), lp.y() * double(effDpr)));
            }
            QPainterPath lassoPath;
            lassoPath.addPolygon(poly);
            lassoPath.closeSubpath();

            const QColor fillCol = opts.lassoIsDeselect
                ? QColor(239, 68, 68, 42)
                : QColor(14, 165, 233, 42);
            const QColor strokeCol = opts.lassoIsDeselect
                ? QColor(220, 38, 38, 245)
                : QColor(2, 132, 199, 245);

            hp.fillPath(lassoPath, fillCol);
            hp.strokePath(lassoPath, QPen(QColor(255, 255, 255, 195), std::max(2.6, 3.0 * double(effDpr)),
                                          Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPen dashPen(strokeCol, std::max(1.5, 1.85 * double(effDpr)),
                         Qt::DashLine, Qt::RoundCap, Qt::RoundJoin);
            dashPen.setDashPattern({5.0, 3.5});
            hp.strokePath(lassoPath, dashPen);
        }

        hp.end();
        outBatch.hudOverlayImage = std::move(hud);
    }
}

namespace {

bool isWorldPointInClip(const QMatrix4x4& viewProj, const Vec3d& pt) {
    QVector4D clip = viewProj * QVector4D(float(pt.x), float(pt.y), float(pt.z), 1.0f);
    if (clip.w() <= 1e-6f) return false;
    float d = clip.z() / clip.w();
    return d >= 0.0f && d <= 1.0f;
}

// Returns the nearest positive in-clip sphere intersection (accepts exit hit when camera starts inside a space-filling sphere, matching mol3d_sphere.frag!)
bool raySphereHitInClip(const Vec3d& ro, const Vec3d& rd, const Vec3d& center, double radius,
                        const QMatrix4x4& viewProj, double& outT) {
    Vec3d oc = ro - center;
    double b = oc.dot(rd);
    double c = oc.normSq() - radius * radius;
    double disc = b * b - c;
    if (disc < 0.0) return false;
    double sq = std::sqrt(disc);
    double t1 = -b - sq;
    double t2 = -b + sq;
    if (t1 > 0.0) {
        if (!isWorldPointInClip(viewProj, ro + rd * t1)) return false;
        outT = t1;
        return true;
    }
    if (t2 > 0.0 && isWorldPointInClip(viewProj, ro + rd * t2)) {
        outT = t2;
        return true;
    }
    return false;
}

// Exact ray vs single cylinder/capsule stick matching `emitRenderedBondSticks` & `mol3d_cylinder.frag` (including dashed gaps!)
bool rayStickHit(const Vec3d& ro, const Vec3d& rd, const BondStickGeom& st, double extraRadius,
                 const QMatrix4x4& viewProj, double& outT, double& outDistFromSurf) {
    Vec3d seg = st.p1 - st.p0;
    double segLen = seg.norm();
    if (segLen < 1e-6) return false;
    Vec3d axis = seg / segLen;
    const double effR = std::max(0.004, double(st.radius)) + extraRadius;
    const bool roundCaps = (st.kind > 0.5f);

    Vec3d w0 = ro - st.p0;
    double bDot = rd.dot(axis);
    double dDot = rd.dot(w0);
    double eDot = axis.dot(w0);
    double denom = 1.0 - bDot * bDot;
    double sParam = 0.0;
    if (std::abs(denom) > 1e-8) {
        sParam = (eDot - bDot * dDot) / denom;
    } else {
        sParam = eDot;
    }
    const double sClamped = std::clamp(sParam, 0.0, segLen);
    if (!roundCaps && (sParam < -extraRadius || sParam > segLen + extraRadius)) {
        return false;
    }
    Vec3d ptOnSeg = st.p0 + axis * sClamped;
    double t = (ptOnSeg - ro).dot(rd);
    if (t <= 0.0) return false;
    double dist = ((ro + rd * t) - ptOnSeg).norm();
    if (dist > effR) return false;

    if (st.dashCount > 0.5f && extraRadius <= 0.0) {
        double hAlong = std::clamp(sClamped / segLen, 0.0, 1.0);
        double phase = hAlong * double(st.dashCount);
        phase -= std::floor(phase);
        if (phase > 0.56) return false;
    }
    const double hitT = std::max(1e-4, t - std::sqrt(std::max(0.0, effR * effR - dist * dist)));
    if (!isWorldPointInClip(viewProj, ro + rd * hitT)) return false;
    outT = hitT;
    outDistFromSurf = std::max(0.0, dist - std::max(0.004, double(st.radius)));
    return true;
}

} // namespace

int Mol3DSceneBatchBuilder::pickAtom(const Mol3DDocument& doc,
                                     const Mol3DCameraState& camera,
                                     QPointF logicalPos,
                                     QSize logicalViewport,
                                     Mol3DRepresentation rep,
                                     bool showHydrogens,
                                     float sphereScale,
                                     const std::vector<int>* selectedAtoms,
                                     int hotLinkAtomIndex) {
    if (doc.atoms.empty() || logicalViewport.width() <= 0 || logicalViewport.height() <= 0) return -1;
    Vec3d ro, rd;
    camera.logicalScreenToWorldRay(logicalPos, logicalViewport, ro, rd);
    QMatrix4x4 viewM, projM;
    float nearP = 0.1f, farP = 200.0f, orthoH = 6.0f;
    camera.buildMatrices(logicalViewport, viewM, projM, nearP, farP, orthoH);
    const QMatrix4x4 viewProj = projM * viewM;

    std::unordered_set<int> selSet;
    if (selectedAtoms && !selectedAtoms->empty()) {
        selSet.insert(selectedAtoms->begin(), selectedAtoms->end());
    }
    const std::unordered_set<int>* selPtr = selSet.empty() ? nullptr : &selSet;

    // Pass 1: Exact rendered sphere intersection (supports camera inside VDW sphere via exit intersection!)
    int exactBestIdx = -1;
    double exactBestT = 1e30;
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        const auto& a = doc.atoms[i];
        if (!isAtomVisible(a, int(i), showHydrogens, selPtr, hotLinkAtomIndex)) continue;
        const double R = std::max(0.005, atomDisplayRadius(a.atomicNumber, rep, sphereScale));
        double t = 0.0;
        if (raySphereHitInClip(ro, rd, a.pos, R, viewProj, t) && t < exactBestT) {
            exactBestT = t;
            exactBestIdx = static_cast<int>(i);
        }
    }
    if (exactBestIdx >= 0) return exactBestIdx;

    // Pass 2: Bounded screen-pixel slop (7 px) ONLY when the click missed every exact rendered sphere
    const double vh = std::max(1.0, double(logicalViewport.height()));
    const double tanHalfFov = std::tan(0.5 * camera.fovYDeg * kDegToRadD);
    int slopBestIdx = -1;
    double slopBestDistPx = 1e30;
    double slopBestT = 1e30;
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        const auto& a = doc.atoms[i];
        if (!isAtomVisible(a, int(i), showHydrogens, selPtr, hotLinkAtomIndex)) continue;
        const double rExact = std::max(0.005, atomDisplayRadius(a.atomicNumber, rep, sphereScale));
        Vec3d toAtom = a.pos - ro;
        double tAlong = toAtom.dot(rd);
        if (tAlong <= 0.0) continue;
        const double worldPerPx = camera.orthographic
            ? (2.0 * std::max(0.5, camera.distance * tanHalfFov) / vh)
            : (2.0 * std::max(0.25, tAlong) * tanHalfFov / vh);
        const double tolWorld = std::min(0.22, 7.0 * worldPerPx);
        const double R = rExact + tolWorld;
        double t = 0.0;
        if (!raySphereHitInClip(ro, rd, a.pos, R, viewProj, t)) continue;
        double perpAng = ((ro + rd * tAlong) - a.pos).norm();
        double distPx = std::max(0.0, perpAng - rExact) / std::max(1e-6, worldPerPx);
        if (distPx < slopBestDistPx - 0.5 || (std::abs(distPx - slopBestDistPx) <= 0.5 && t < slopBestT)) {
            slopBestDistPx = distPx;
            slopBestT = t;
            slopBestIdx = static_cast<int>(i);
        }
    }
    return slopBestIdx;
}

int Mol3DSceneBatchBuilder::pickBond(const Mol3DDocument& doc,
                                     const Mol3DCameraState& camera,
                                     QPointF logicalPos,
                                     QSize logicalViewport,
                                     Mol3DRepresentation rep,
                                     bool showHydrogens,
                                     float bondRadiusScale,
                                     const std::vector<int>* selectedAtoms,
                                     int hotLinkAtomIndex,
                                     bool showMultipleBonds) {
    if (doc.bonds.empty() || rep == Mol3DRepresentation::VdwSpacefill ||
        logicalViewport.width() <= 0 || logicalViewport.height() <= 0) {
        return -1;
    }
    Vec3d ro, rd;
    camera.logicalScreenToWorldRay(logicalPos, logicalViewport, ro, rd);
    QMatrix4x4 viewM, projM;
    float nearP = 0.1f, farP = 200.0f, orthoH = 6.0f;
    camera.buildMatrices(logicalViewport, viewM, projM, nearP, farP, orthoH);
    const QMatrix4x4 viewProj = projM * viewM;

    std::unordered_set<int> selSet;
    if (selectedAtoms && !selectedAtoms->empty()) {
        selSet.insert(selectedAtoms->begin(), selectedAtoms->end());
    }
    const std::unordered_set<int>* selPtr = selSet.empty() ? nullptr : &selSet;

    std::vector<Vec3d> positions(doc.atoms.size());
    for (size_t i = 0; i < doc.atoms.size(); ++i) positions[i] = doc.atoms[i].pos;

    const float bndScale = std::clamp(bondRadiusScale, 0.25f, 2.20f);
    const double vh = std::max(1.0, double(logicalViewport.height()));
    const double tanHalfFov = std::tan(0.5 * camera.fovYDeg * kDegToRadD);

    int exactBestBond = -1;
    double exactBestT = 1e30;
    int slopBestBond = -1;
    double slopBestDistPx = 1e30;
    double slopBestT = 1e30;
    std::vector<BondStickGeom> sticks;
    sticks.reserve(3);

    for (size_t bi = 0; bi < doc.bonds.size(); ++bi) {
        const auto& b = doc.bonds[bi];
        if (b.atomA < 0 || b.atomB < 0 || size_t(b.atomA) >= doc.atoms.size() || size_t(b.atomB) >= doc.atoms.size()) continue;
        if (!isAtomVisible(doc.atoms[size_t(b.atomA)], b.atomA, showHydrogens, selPtr, hotLinkAtomIndex) ||
            !isAtomVisible(doc.atoms[size_t(b.atomB)], b.atomB, showHydrogens, selPtr, hotLinkAtomIndex)) {
            continue;
        }
        emitRenderedBondSticks(doc, positions, b, rep, bndScale, showMultipleBonds, sticks);
        for (const auto& st : sticks) {
            double tHit = 0.0, dSurf = 0.0;
            if (rayStickHit(ro, rd, st, 0.0, viewProj, tHit, dSurf)) {
                if (tHit < exactBestT) {
                    exactBestT = tHit;
                    exactBestBond = static_cast<int>(bi);
                }
            }
            const Vec3d mid = (st.p0 + st.p1) * 0.5;
            const double tMid = std::max(0.25, (mid - ro).dot(rd));
            const double worldPerPx = camera.orthographic
                ? (2.0 * std::max(0.5, camera.distance * tanHalfFov) / vh)
                : (2.0 * tMid * tanHalfFov / vh);
            const double extraTol = std::min(0.20, 6.5 * worldPerPx);
            if (rayStickHit(ro, rd, st, extraTol, viewProj, tHit, dSurf)) {
                double distPx = dSurf / std::max(1e-6, worldPerPx);
                if (distPx < slopBestDistPx - 0.5 || (std::abs(distPx - slopBestDistPx) <= 0.5 && tHit < slopBestT)) {
                    slopBestDistPx = distPx;
                    slopBestT = tHit;
                    slopBestBond = static_cast<int>(bi);
                }
            }
        }
    }
    return (exactBestBond >= 0) ? exactBestBond : slopBestBond;
}

Mol3DPickHit Mol3DSceneBatchBuilder::pickAtomOrBond(const Mol3DDocument& doc,
                                                    const Mol3DCameraState& camera,
                                                    QPointF logicalPos,
                                                    QSize logicalViewport,
                                                    Mol3DRepresentation rep,
                                                    bool showHydrogens,
                                                    float sphereScale,
                                                    float bondRadiusScale,
                                                    bool showMultipleBonds,
                                                    const std::vector<int>* selectedAtoms,
                                                    int hotLinkAtomIndex) {
    Mol3DPickHit result;
    if (doc.atoms.empty() || logicalViewport.width() <= 0 || logicalViewport.height() <= 0) return result;
    Vec3d ro, rd;
    camera.logicalScreenToWorldRay(logicalPos, logicalViewport, ro, rd);
    QMatrix4x4 viewM, projM;
    float nearP = 0.1f, farP = 200.0f, orthoH = 6.0f;
    camera.buildMatrices(logicalViewport, viewM, projM, nearP, farP, orthoH);
    const QMatrix4x4 viewProj = projM * viewM;

    std::unordered_set<int> selSet;
    if (selectedAtoms && !selectedAtoms->empty()) {
        selSet.insert(selectedAtoms->begin(), selectedAtoms->end());
    }
    const std::unordered_set<int>* selPtr = selSet.empty() ? nullptr : &selSet;

    // Pass 1: Compare EXACT rendered atom sphere intersections vs EXACT rendered bond stick intersections by depth!
    Mol3DPickHit exactBest;
    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        const auto& a = doc.atoms[i];
        if (!isAtomVisible(a, int(i), showHydrogens, selPtr, hotLinkAtomIndex)) continue;
        const double R = std::max(0.005, atomDisplayRadius(a.atomicNumber, rep, sphereScale));
        double t = 0.0;
        if (raySphereHitInClip(ro, rd, a.pos, R, viewProj, t) && t < exactBest.depthT) {
            exactBest = {Mol3DPickHit::Kind::Atom, static_cast<int>(i), t, true};
        }
    }

    std::vector<Vec3d> positions(doc.atoms.size());
    for (size_t i = 0; i < doc.atoms.size(); ++i) positions[i] = doc.atoms[i].pos;
    const float bndScale = std::clamp(bondRadiusScale, 0.25f, 2.20f);
    std::vector<BondStickGeom> sticks;
    sticks.reserve(3);

    if (rep != Mol3DRepresentation::VdwSpacefill) {
        for (size_t bi = 0; bi < doc.bonds.size(); ++bi) {
            const auto& b = doc.bonds[bi];
            if (b.atomA < 0 || b.atomB < 0 || size_t(b.atomA) >= doc.atoms.size() || size_t(b.atomB) >= doc.atoms.size()) continue;
            if (!isAtomVisible(doc.atoms[size_t(b.atomA)], b.atomA, showHydrogens, selPtr, hotLinkAtomIndex) ||
                !isAtomVisible(doc.atoms[size_t(b.atomB)], b.atomB, showHydrogens, selPtr, hotLinkAtomIndex)) {
                continue;
            }
            emitRenderedBondSticks(doc, positions, b, rep, bndScale, showMultipleBonds, sticks);
            for (const auto& st : sticks) {
                double tHit = 0.0, dSurf = 0.0;
                if (rayStickHit(ro, rd, st, 0.0, viewProj, tHit, dSurf) && tHit < exactBest.depthT) {
                    exactBest = {Mol3DPickHit::Kind::Bond, static_cast<int>(bi), tHit, true};
                }
            }
        }
    }
    if (exactBest.kind != Mol3DPickHit::Kind::None) return exactBest;

    // Pass 2: Neither atom nor bond had an exact rendered hit -> compare bounded screen-pixel tolerance by screen distance!
    const double vh = std::max(1.0, double(logicalViewport.height()));
    const double tanHalfFov = std::tan(0.5 * camera.fovYDeg * kDegToRadD);
    double bestDistPx = 1e30;

    for (size_t i = 0; i < doc.atoms.size(); ++i) {
        const auto& a = doc.atoms[i];
        if (!isAtomVisible(a, int(i), showHydrogens, selPtr, hotLinkAtomIndex)) continue;
        const double rExact = std::max(0.005, atomDisplayRadius(a.atomicNumber, rep, sphereScale));
        double tAlong = (a.pos - ro).dot(rd);
        if (tAlong <= 0.0) continue;
        const double worldPerPx = camera.orthographic
            ? (2.0 * std::max(0.5, camera.distance * tanHalfFov) / vh)
            : (2.0 * std::max(0.25, tAlong) * tanHalfFov / vh);
        const double tolWorld = std::min(0.22, 7.0 * worldPerPx);
        double t = 0.0;
        if (!raySphereHitInClip(ro, rd, a.pos, rExact + tolWorld, viewProj, t)) continue;
        double perpAng = ((ro + rd * tAlong) - a.pos).norm();
        double distPx = std::max(0.0, perpAng - rExact) / std::max(1e-6, worldPerPx);
        if (distPx < bestDistPx - 0.5 || (std::abs(distPx - bestDistPx) <= 0.5 && t < result.depthT)) {
            bestDistPx = distPx;
            result = {Mol3DPickHit::Kind::Atom, static_cast<int>(i), t, false};
        }
    }
    if (rep != Mol3DRepresentation::VdwSpacefill) {
        for (size_t bi = 0; bi < doc.bonds.size(); ++bi) {
            const auto& b = doc.bonds[bi];
            if (b.atomA < 0 || b.atomB < 0 || size_t(b.atomA) >= doc.atoms.size() || size_t(b.atomB) >= doc.atoms.size()) continue;
            if (!isAtomVisible(doc.atoms[size_t(b.atomA)], b.atomA, showHydrogens, selPtr, hotLinkAtomIndex) ||
                !isAtomVisible(doc.atoms[size_t(b.atomB)], b.atomB, showHydrogens, selPtr, hotLinkAtomIndex)) {
                continue;
            }
            emitRenderedBondSticks(doc, positions, b, rep, bndScale, showMultipleBonds, sticks);
            for (const auto& st : sticks) {
                const Vec3d mid = (st.p0 + st.p1) * 0.5;
                const double tMid = std::max(0.25, (mid - ro).dot(rd));
                const double worldPerPx = camera.orthographic
                    ? (2.0 * std::max(0.5, camera.distance * tanHalfFov) / vh)
                    : (2.0 * tMid * tanHalfFov / vh);
                const double extraTol = std::min(0.20, 6.5 * worldPerPx);
                double tHit = 0.0, dSurf = 0.0;
                if (rayStickHit(ro, rd, st, extraTol, viewProj, tHit, dSurf)) {
                    double distPx = dSurf / std::max(1e-6, worldPerPx);
                    if (distPx < bestDistPx - 0.5 || (std::abs(distPx - bestDistPx) <= 0.5 && tHit < result.depthT)) {
                        bestDistPx = distPx;
                        result = {Mol3DPickHit::Kind::Bond, static_cast<int>(bi), tHit, false};
                    }
                }
            }
        }
    }
    return result;
}

} // namespace xdc::gpu3d
