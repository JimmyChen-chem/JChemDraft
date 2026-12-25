// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../mol3d/Mol3DTypes.hpp"
#include "../mol3d/WavefunctionCore.hpp"
#include <QColor>
#include <QImage>
#include <QMatrix4x4>
#include <QPointF>
#include <QSize>
#include <QString>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace xdc::gpu3d {

enum class Mol3DRepresentation : uint8_t {
    BallAndStick = 0,
    Licorice = 1,
    VdwSpacefill = 2,
    Wireframe = 3,
    BackboneTube = 4,
    Cpk = 5,   // VMD-style CPK (clean tunable sphere-scale + bond-radius ball-and-stick)
    Lines = 6  // VMD-style crisp thin bond lines
};

enum class Mol3DMaterialPreset : uint8_t {
    StudioMatte = 0,    // Studio soft matte + crisp silhouette outline + clean light/white background
    GlossyDark = 1,     // High-contrast specular glossy + deep dark navy/black background
    ClassicSlate = 2    // Classic 3D Builder slate-blue background & element palette
};

// VMD-inspired hardware GPU surface material presets (evaluated in Vulkan 1.2 ray-cast shaders)
enum class Mol3DSurfaceMaterial : uint8_t {
    ThemeDefault = 0,   // Uses the active backdrop theme's default shading parameters
    AOChalky = 1,       // VMD AOChalky: soft matte diffuse + strong analytical GPU ambient occlusion
    AOShiny = 2,        // VMD AOShiny: polished diffuse/ceramic highlight + analytical GPU AO
    AOEdgy = 3,         // VMD AOEdgy: analytical GPU AO + Fresnel grazing rim accent
    Opaque = 4,         // VMD Opaque: balanced Blinn-Phong default
    Glossy = 5,         // VMD Glossy: lacquered high-gloss specular highlight
    HardPlastic = 6,    // VMD HardPlastic: crisp tight specular
    BrushedMetal = 7,   // VMD BrushedMetal: tinted broad metallic reflection
    MetallicPastel = 8, // VMD MetallicPastel: soft satin pastel metallic sheen
    Edgy = 9,           // VMD Edgy: matte with grazing Fresnel rim lighting
    EdgyShiny = 10,     // VMD EdgyShiny: glossy with grazing Fresnel rim lighting
    Goodsell = 11,      // VMD Goodsell: flat molecular-illustration toon shading + crisp dark ink outline
    Glass = 12,         // VMD BlownGlass/EdgyGlass: Fresnel angle-modulated translucency
    Custom = 13         // Live user-tuned GPU shader parameters
};

// VMD-style atom coloring schemes
enum class Mol3DColoringMethod : uint8_t {
    ElementCpk = 0,     // Standard Element CPK (honors Preferences -> Color overrides)
    ElementVmd = 1,     // Classic VMD Element palette (cyan carbon #40BFBF, white H, red O, blue N)
    PartialCharge = 2,  // Electrostatic Red-White-Blue partial charge mapping
    AtomIndex = 3,      // Sequential rainbow/spectrum ramp from atom 1 to N
    Fragment = 4        // Distinct high-contrast categorical color per molecular fragment
};

struct Mol3DCustomMaterialParams {
    float ambient = 0.36f;           // 0.0 .. 1.0
    float diffuse = 0.78f;           // 0.0 .. 1.2
    float specular = 0.32f;          // 0.0 .. 1.2
    float shininess = 40.0f;         // 2.0 .. 160.0
    float metallic = 0.0f;           // 0.0 .. 1.0 (tints specular by atom color)
    float rimStrength = 0.20f;       // 0.0 .. 1.0
    float silhouetteStrength = 0.0f; // 0.0 .. 1.0 (dark silhouette contour)
    float aoStrength = 0.0f;         // 0.0 .. 1.0 (GPU analytical neighbor + sky AO)
    float outlineStrength = 0.0f;    // 0.0 .. 4.0 (VMD Edgy/Goodsell outline strength)
    float outlineWidth = 0.90f;      // 0.05 .. 1.0
    float opacity = 1.0f;            // 0.08 .. 1.0
    bool fresnelGlass = false;       // VMD TransMode: angle-modulated glass opacity
    int shadingMode = 0;             // 0 = Blinn-Phong, 1 = Goodsell Toon, 2 = Edgy Rim

    static Mol3DCustomMaterialParams forPreset(Mol3DSurfaceMaterial mat, Mol3DMaterialPreset theme);
};

// Matches `layout(std140, binding = 0) uniform Mol3DSceneUBO` across all 6 3D graphics shaders (304 bytes)
struct alignas(16) Mol3DSceneUBO {
    float viewMatrix[16]{};
    float projMatrix[16]{};
    float invProjMatrix[16]{};
    float viewportAndNearFar[4]{1280.0f, 800.0f, 0.1f, 200.0f};
    float cameraParams[4]{0.0f, 6.0f, 12.0f, 0.55f};
    float lightDirAndAmbient[4]{0.42f, 0.52f, 0.74f, 0.36f};
    float materialParams[4]{0.32f, 36.0f, 0.22f, 0.0f};
    float bgAndFogColor[4]{0.97f, 0.98f, 0.99f, 1.0f};
    float vmdMatParams0[4]{0.78f, 0.0f, 1.0f, 0.0f};
    float vmdMatParams1[4]{0.90f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(Mol3DSceneUBO) == 304, "Mol3DSceneUBO must match 304-byte std140 layout");

// Matches `mol3d_sphere.vert` per-instance vertex attributes (48 bytes)
struct alignas(16) SphereImpostorInstance {
    float cx = 0.0f, cy = 0.0f, cz = 0.0f, radius = 0.4f;
    float r = 0.7f, g = 0.7f, b = 0.7f, a = 1.0f;
    float selected = 0.0f, highlightKind = 0.0f, atomIndex = 0.0f, outlineScale = 1.0f;
};
static_assert(sizeof(SphereImpostorInstance) == 48, "SphereImpostorInstance must be 48 bytes");

// Matches `mol3d_cylinder.vert` per-instance vertex attributes (80 bytes)
struct alignas(16) CylinderImpostorInstance {
    float p0x = 0.0f, p0y = 0.0f, p0z = 0.0f, r0 = 0.12f;
    float p1x = 0.0f, p1y = 0.0f, p1z = 1.0f, r1 = 0.12f;
    float rA = 0.7f, gA = 0.7f, bA = 0.7f, aA = 1.0f;
    float rB = 0.7f, gB = 0.7f, bB = 0.7f, aB = 1.0f;
    float kind = 0.0f, selected = 0.0f, dashCount = 0.0f, reserved = 0.0f; // kind: 0=flat cyl, 1=capsule, 2=cone
};
static_assert(sizeof(CylinderImpostorInstance) == 80, "CylinderImpostorInstance must be 80 bytes");

// Matches `mol3d_mesh.vert` vertex layout (40 bytes)
struct MeshVertex3D {
    float px = 0.0f, py = 0.0f, pz = 0.0f;
    float nx = 0.0f, ny = 0.0f, nz = 1.0f;
    float r = 0.2f, g = 0.5f, b = 0.9f, a = 0.72f;
};
static_assert(sizeof(MeshVertex3D) == 40, "MeshVertex3D must be 40 bytes");

// Matches `orbital_grid.comp` SSBO & Push Constant layouts byte-for-byte
struct alignas(16) GpuBasisShell {
    float centerCutoff[4]{};   // xyz = centerBohr, w = cutoffRadiusSqBohr2
    uint32_t metadata[4]{};    // x = L (0..4), y = primOffset, z = primCount, w = weightOffset
};
static_assert(sizeof(GpuBasisShell) == 32, "GpuBasisShell must be 32 bytes");

struct alignas(16) GpuPrimitive {
    float data[4]{};           // x = exponent, y = radialCoeff, z = aux0, w = aux1
};
static_assert(sizeof(GpuPrimitive) == 16, "GpuPrimitive must be 16 bytes");

struct alignas(16) GridPushConstants {
    float origin[4]{};         // xyz = originBohr, w = regSq
    float axisX[4]{};          // xyz = axisXBohr
    float axisY[4]{};          // xyz = axisYBohr
    float axisZ[4]{};          // xyz = axisZBohr
    uint32_t dimsAndMode[4]{}; // x = Nx, y = Ny, z = Nz, w = mode (0=MO, 1=Density, 2=ESP)
    uint32_t counts[4]{};      // x = shellCount/atomCount, y = batchCount, z = cartStride, w = zSlabStart
};
static_assert(sizeof(GridPushConstants) == 96, "GridPushConstants must be 96 bytes");

enum class ComputeBackendKind : uint8_t {
    None = 0,
    PhysicalVulkanGpu = 1,
    SoftwareVulkanIcd = 2,
    MultiCoreCpuFallback = 3
};

struct ComputeTelemetry {
    ComputeBackendKind backend = ComputeBackendKind::None;
    std::string adapterName;
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint32_t queueFamilyIndex = 0;
    uint32_t completedDispatches = 0;
    uint64_t processedVoxels = 0;
    uint64_t allocatedGpuBytes = 0;
    bool sentinelOverwritten = false;
    double uploadMs = 0.0;
    double computeMs = 0.0;
    double readbackMs = 0.0;
};

struct Mol3DCameraState {
    mol3d::Quatd orientation = mol3d::Quatd::identity();
    mol3d::Vec3d pivot{};
    mol3d::Vec3d panViewOffset{}; // XY pan in view-space Angstroms
    double distance = 12.0;
    double fovYDeg = 34.0;
    bool orthographic = false;

    void fitToDocument(const mol3d::Mol3DDocument& doc);

    // Builds OpenGL/Qt right-handed viewMatrix and Vulkan clip-corrected projMatrix (NDC Y-down, Z in [0,1])
    void buildMatrices(QSize viewportPx,
                       QMatrix4x4& outView,
                       QMatrix4x4& outVulkanProj,
                       float& outNear,
                       float& outFar,
                       float& outOrthoHalfH) const;

    // Projects a 3D world point (Angstrom) to logical viewport coordinates (px) and normalized depth [0,1]
    bool worldToLogicalScreen(const mol3d::Vec3d& worldAng,
                              QSize logicalViewport,
                              QPointF& outLogicalPx,
                              float* outDepth = nullptr) const;

    // Unprojects a logical cursor position into a world-space picking ray (originAng, unitDir)
    void logicalScreenToWorldRay(QPointF logicalPx,
                                 QSize logicalViewport,
                                 mol3d::Vec3d& outOriginAng,
                                 mol3d::Vec3d& outDirUnit) const;
};

struct Mol3DBuildOptions {
    Mol3DRepresentation representation = Mol3DRepresentation::BallAndStick;
    Mol3DMaterialPreset material = Mol3DMaterialPreset::StudioMatte;
    Mol3DSurfaceMaterial surfaceMaterial = Mol3DSurfaceMaterial::ThemeDefault;
    Mol3DCustomMaterialParams customMaterial{};
    Mol3DColoringMethod coloringMethod = Mol3DColoringMethod::ElementCpk;
    float sphereScale = 1.0f;              // VMD-style atom sphere radius scale (0.15..1.80)
    float bondRadiusScale = 1.0f;          // VMD-style bond cylinder radius scale (0.25..2.20)
    bool showMultipleBonds = true;         // False gives clean single-stick VMD CPK / Licorice look
    float depthFogStrength = 0.0f;         // VMD Depth Cueing fog intensity (0.0..1.0)
    float lightAzimuthDeg = 30.0f;         // Key light horizontal azimuth (-180..180 deg)
    float lightElevationDeg = 34.0f;       // Key light vertical elevation (-60..85 deg)
    bool useCustomLightDir = false;
    bool showHydrogens = true;
    bool showHydrogenBonds = true;
    bool showDipoleVector = false;
    bool dipoleChemicalConvention = false; // False = Physical/3D (- -> +), True = Chemical (+ -> -, crossed tail)
    int dipoleAnchorMode = 0;              // 0 = Center of Mass, 1 = Center of Nuclear Charge, 2 = Origin (0,0,0)
    bool colorByPartialCharge = false;
    int activeNormalModeIndex = -1;
    double normalModePhaseRad = 0.0;
    double normalModeAmplitudeAng = 0.35;
    bool showNormalModeVectors = false;
    int hotLinkAtomIndex = -1;             // Highlighted in golden-amber inside Fragment Preview Canvas!
    std::vector<int> selectedAtoms;        // Ordered selection (1..4 atoms used for Inquire / Modify Bond/Angle/Dihedral, or N atoms from Lasso)
    bool surfaceTranslucent = true;
    float surfaceOpacity = 0.72f;

    // 3D Viewport Atom Overlay Labels & Freehand Lasso HUD
    bool showAtomElementLabels = false;    // Displays element symbol on every visible atom, e.g. `C`
    bool showAtomIndexLabels = false;      // Displays 1-based file atom serial + element symbol, e.g. `(7,C)`
    float dpr = 1.0f;                      // Device pixel ratio for Retina-crisp text & lasso stroke rendering
    std::vector<QPointF> lassoLogicalPoints;
    bool lassoIsDeselect = false;
};

// Persistent user-customizable 3D Atom Label & Per-Element Color Preferences (`Preferences -> Color`)
class Mol3DColorPreferences {
public:
    static constexpr int kSlotGhostBq = 119;
    static constexpr int kSlotDummyX  = 120;
    static constexpr int kTotalSlots  = 121; // 1..118 = elements, 119 = Bq, 120 = X

    struct Snapshot {
        ColorRGBA labelColor{0.98f, 0.80f, 0.08f, 1.0f}; // Crisp golden-yellow (#FACC15)
        bool labelHaloEnabled = true;
        int labelFontSizePt = 11;
        std::array<std::optional<ColorRGBA>, kTotalSlots> customElements{};
    };

    static Mol3DColorPreferences& instance();
    static int slotForAtom(int atomicNumber, bool isGhost) noexcept;

    void loadFromSettings();
    void saveToSettings() const;

    Snapshot snapshot() const { return state_; }
    void restoreSnapshot(const Snapshot& snap, bool persist = true);

    ColorRGBA labelColor() const { return state_.labelColor; }
    QColor labelQColor() const;
    void setLabelColor(const ColorRGBA& col, bool persist = true);

    bool labelHaloEnabled() const { return state_.labelHaloEnabled; }
    void setLabelHaloEnabled(bool on, bool persist = true);

    int labelFontSizePt() const { return state_.labelFontSizePt; }
    void setLabelFontSizePt(int pt, bool persist = true);

    bool hasCustomElementColor(int atomicNumber, bool isGhost = false) const;
    std::optional<ColorRGBA> customElementColor(int atomicNumber, bool isGhost = false) const;
    ColorRGBA defaultElementColor(int atomicNumber,
                                         bool isGhost = false,
                                         Mol3DMaterialPreset preset = Mol3DMaterialPreset::StudioMatte) const;
    ColorRGBA effectiveElementColor(int atomicNumber,
                                           bool isGhost = false,
                                           Mol3DMaterialPreset preset = Mol3DMaterialPreset::StudioMatte) const;

    void setCustomElementColor(int atomicNumber, bool isGhost, const ColorRGBA& col, bool persist = true);
    void clearCustomElementColor(int atomicNumber, bool isGhost = false, bool persist = true);
    void resetAllElementColors(bool persist = true);
    void resetAll(bool persist = true);

    uint64_t revision() const { return revision_; }
    int addChangeListener(std::function<void()> cb);
    void removeChangeListener(int listenerId);

private:
    Mol3DColorPreferences();
    void bumpAndNotify(bool persist);

    Snapshot state_{};
    uint64_t revision_ = 1;
    int nextListenerId_ = 1;
    std::vector<std::pair<int, std::function<void()>>> listeners_;
};

struct MeshShellDrawRange {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
};

struct Mol3DTranslucentDrawRun {
    bool isSphere = true;
    uint32_t firstInstance = 0;
    uint32_t instanceCount = 0;
};

struct Mol3DPickHit {
    enum class Kind : uint8_t {
        None = 0,
        Atom = 1,
        Bond = 2
    };
    Kind kind = Kind::None;
    int index = -1;
    double depthT = 1e30;
    bool exact = false;
};

inline bool isMoleculeBatchTranslucent(const Mol3DSceneUBO& ubo) noexcept {
    // Any material whose effective output alpha can be < 1.0 (either opacity < 1 or Fresnel glass transMode enabled)
    // MUST use the depth-sorted translucent pass (depthWrite = false) to avoid occluding rear layers.
    return (ubo.vmdMatParams0[2] < 0.995f) || (ubo.vmdMatParams1[2] > 0.5f);
}

struct Mol3DRenderBatch {
    Mol3DSceneUBO ubo{};
    ColorRGBA clearColor{0.97f, 0.98f, 0.99f, 1.0f};
    std::vector<SphereImpostorInstance> spheres;
    std::vector<CylinderImpostorInstance> cylinders;
    // Unified back-to-front draw runs interleaving spheres and cylinders when `isMoleculeBatchTranslucent(ubo)` is true
    std::vector<Mol3DTranslucentDrawRun> translucentMoleculeRuns;
    std::vector<MeshVertex3D> meshVertices;
    std::vector<uint32_t> meshIndices;
    // Ordered outer -> inner shell ranges (so back-faces draw outer->inner and front-faces draw inner->outer!)
    std::vector<MeshShellDrawRange> meshShellRanges;
    bool meshIsTranslucent = true;
    // True when a translucent mesh lies strictly behind a translucent Glass molecule (draw both back & front before Glass)
    bool translucentMeshBehindMolecule = false;
    // Optional premultiplied RGBA8 2D HUD overlay texture (atom labels `C` / `(7,C)` and live freehand lasso contour)
    QImage hudOverlayImage;
};

class Mol3DSceneBatchBuilder {
public:
    static bool isAtomVisible(const mol3d::Atom3D& atom,
                              int atomIndex0Based,
                              bool showHydrogens,
                              const std::unordered_set<int>* selectedSet = nullptr,
                              int hotLinkAtomIndex = -1) noexcept;

    static QString formatAtomViewportLabel(int atomIndex0Based,
                                           const mol3d::Atom3D& atom,
                                           bool showElementLabels,
                                           bool showIndexLabels);

    static ColorRGBA atomColor(const mol3d::Atom3D& atom,
                               Mol3DMaterialPreset preset,
                               bool colorByPartialCharge,
                               Mol3DColoringMethod method = Mol3DColoringMethod::ElementCpk,
                               int atomIndex0Based = 0,
                               int totalAtoms = 1);

    static double atomDisplayRadius(int atomicNumber, Mol3DRepresentation rep, float sphereScale = 1.0f);
    static double bondDisplayRadius(Mol3DRepresentation rep, float bondRadiusScale = 1.0f);

    static void buildSceneBatch(const mol3d::Mol3DDocument& doc,
                                const mol3d::IsosurfaceMesh3D* activeSurface,
                                const Mol3DCameraState& camera,
                                QSize physicalViewportPx,
                                const Mol3DBuildOptions& opts,
                                bool transparentBackground,
                                Mol3DRenderBatch& outBatch,
                                const std::vector<mol3d::IsosurfaceMesh3D>* extraOuterToInnerShells = nullptr);

    // Exact ray-sphere & ray-cylinder 3D picking in logical window coordinates (exact rendered hit first, then bounded pixel tolerance!)
    static int pickAtom(const mol3d::Mol3DDocument& doc,
                        const Mol3DCameraState& camera,
                        QPointF logicalPos,
                        QSize logicalViewport,
                        Mol3DRepresentation rep,
                        bool showHydrogens = true,
                        float sphereScale = 1.0f,
                        const std::vector<int>* selectedAtoms = nullptr,
                        int hotLinkAtomIndex = -1);

    static int pickBond(const mol3d::Mol3DDocument& doc,
                        const Mol3DCameraState& camera,
                        QPointF logicalPos,
                        QSize logicalViewport,
                        Mol3DRepresentation rep,
                        bool showHydrogens = true,
                        float bondRadiusScale = 1.0f,
                        const std::vector<int>* selectedAtoms = nullptr,
                        int hotLinkAtomIndex = -1,
                        bool showMultipleBonds = true);

    // Unified Delete-mode picker: resolves exact atom hits vs exact bond-stick hits by nearest depth BEFORE applying any pixel tolerance!
    static Mol3DPickHit pickAtomOrBond(const mol3d::Mol3DDocument& doc,
                                       const Mol3DCameraState& camera,
                                       QPointF logicalPos,
                                       QSize logicalViewport,
                                       Mol3DRepresentation rep,
                                       bool showHydrogens = true,
                                       float sphereScale = 1.0f,
                                       float bondRadiusScale = 1.0f,
                                       bool showMultipleBonds = true,
                                       const std::vector<int>* selectedAtoms = nullptr,
                                       int hotLinkAtomIndex = -1);
};

} // namespace xdc::gpu3d
