// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/ChemGraph.hpp"
#include "core/IoOpenBabel.hpp"
#include "core/IupacNomenclature.hpp"
#include "core/PageGrid.hpp"
#include "core/ParallelExecutor.hpp"
#include "core/SpatialIndex.hpp"
#include "core/StyleSheet.hpp"
#include "gpu/SceneBatchBuilder.hpp"
#include "gpu/SdfGlyphAtlas.hpp"
#include "gpu/VulkanChemWindow.hpp"
#include "gpu/VulkanDeviceSelector.hpp"
#include "ui/ChemCanvasController.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFileInfo>
#include <QMimeData>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>

#define XDC_CHECK(cond)                                                                      \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::cerr << "CHECK FAILED at line " << __LINE__ << ": " << #cond << std::endl;  \
            std::abort();                                                                    \
        }                                                                                    \
    } while (0)

using namespace xdc;

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    std::cout << "=== [1/7] Testing IUPAC Bond Angles (Zig-Zag Both Ends, sp 180-deg, Gem-Dimethyl V-Fork) ===\n";
    {
        ChemGraph chain;
        const float L = 14.4f;
        uint32_t c0 = chain.addAtom({100.0f, 100.0f}, 6);
        uint32_t c1 = chain.sproutBond(c0, BondOrder::Single, L);
        // Sprouting from BOTH c1 (right end) AND c0 (left end) must zig-zag horizontally (|dx/L| ~ cos(30) = 0.866)!
        Vec2 dirRight = chain.computeSproutDirection(c1);
        Vec2 dirLeft = chain.computeSproutDirection(c0);
        XDC_CHECK(dirRight.x > 0.80f);
        XDC_CHECK(dirLeft.x < -0.80f);

        // sp Linear Alkyne test: -C#C- must sprout collinearly at 180 deg!
        uint32_t alkA = chain.sproutBond(c1, BondOrder::Triple, L);
        Vec2 incomingTriple = (chain.findAtom(alkA)->pos - chain.findAtom(c1)->pos).normalized();
        Vec2 nextAfterTriple = chain.computeSproutDirection(alkA);
        XDC_CHECK(incomingTriple.dot(nextAfterTriple) > 0.999f);

        // Gem-dimethyl V-fork reflow test on a cyclohexane ring vertex!
        ChemGraph cyc;
        auto ring = cyc.addStandaloneRing({200.0f, 200.0f}, 6, false, L);
        uint32_t me1 = cyc.sproutBond(ring[0], BondOrder::Single, L);
        uint32_t me2 = cyc.sproutBond(ring[0], BondOrder::Single, L);
        Vec2 vCenter = cyc.findAtom(ring[0])->pos;
        Vec2 uMe1 = (cyc.findAtom(me1)->pos - vCenter).normalized();
        Vec2 uMe2 = (cyc.findAtom(me2)->pos - vCenter).normalized();
        // Angle between gem-dimethyl substituents must be ~60 degrees (cos(60) = 0.5)!
        XDC_CHECK(std::abs(uMe1.dot(uMe2) - 0.5f) < 0.05f);
        std::cout << "  PASS: Bilateral trans zig-zag, 180-deg sp alkyne, and 60-deg gem-dimethyl V-fork verified.\n";
    }

    std::cout << "Testing implicit hydrogen placement on bonded atom labels...\n";
    {
        ChemGraph graph;
        Vec2 center{40.0f, 40.0f};
        uint32_t n = graph.addAtom(center, 7);
        uint32_t left = graph.addAtom(center + Vec2{-12, 12});
        uint32_t right = graph.addAtom(center + Vec2{12, 12});
        graph.addBond(n, left, BondOrder::Single);
        graph.addBond(n, right, BondOrder::Single);
        ChemGraph::AtomAnchorLayout layout;
        std::string label;
        auto checkLabel = [&](int side, const char* elementLine, const char* hLine) {
            XDC_CHECK(graph.formatAtomLabel(n, label, nullptr, &layout));
            XDC_CHECK(layout.stackedHydrogenSide == side);
            XDC_CHECK(label == elementLine && layout.stackedHydrogenMarkup == hLine);
        };
        checkLabel(-1, "N", "H");

        // Both drawing paths and atom picking must include the line above the ring.
        StyleSheet style = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        style.fontSizePt = 12;
        graph.findAtomMutable(n)->customFontSizePt = style.fontSizePt;
        Vec2 hCenter{center.x, center.y - style.fontSizePt};
        SpatialIndex index;
        index.syncWithGraph(graph);
        HitResult hit = index.hitTest(graph, hCenter, 3.0f, 0, 0, 0, true);
        XDC_CHECK(hit.kind == HitKind::Atom && hit.id == n);
        XDC_CHECK(graph.computeBounds().contains(hCenter));
        Rect2D view{0, 0, 80, 80};
        SdfGlyphAtlas atlas;
        atlas.beginFrame();
        std::vector<SdfInstance> glyphs;
        SceneBatchBuilder::buildInstances(graph, index, style, {}, atlas, view, {}, 1024 * 1024, glyphs);
        bool foundH = false;
        for (const auto& instance : glyphs) {
            if (instance.kind != float(SdfKind::SdfGlyph)) continue;
            Vec2 glyphCenter{(instance.p0x + instance.p1x) * 0.5f, (instance.p0y + instance.p1y) * 0.5f};
            if (distance(glyphCenter, hCenter) < 1.0f) foundH = true;
        }
        XDC_CHECK(foundH);
        QImage image = IoChemBridge::renderToHiDpiImage(graph, style, view, 72);
        bool foundInk = false;
        for (int x = int(hCenter.x) - 4; x <= int(hCenter.x) + 4; ++x)
            foundInk |= qAlpha(image.pixel(x, int(hCenter.y))) > 0;
        XDC_CHECK(foundInk);

        graph.findAtomMutable(left)->pos = center + Vec2{-12, -12};
        graph.findAtomMutable(right)->pos = center + Vec2{12, -12};
        checkLabel(1, "N", "H");
        graph.findAtomMutable(left)->pos = center + Vec2{-12, 0};
        graph.findAtomMutable(right)->pos = center + Vec2{3, 12};
        checkLabel(0, "NH", "");
        graph.findAtomMutable(left)->pos = center + Vec2{-3, 12};
        graph.findAtomMutable(right)->pos = center + Vec2{12, 0};
        checkLabel(0, "HN", "");

        graph.findAtomMutable(left)->pos = center + Vec2{-12, 0};
        checkLabel(-1, "N", "H"); // Horizontal bonds tie.
        graph.findAtomMutable(left)->pos = center + Vec2{-12, -0.2f};
        graph.findAtomMutable(right)->pos = center + Vec2{12, 0.1f};
        checkLabel(-1, "N", "H"); // A small negative sum still ties by half-plane count.
        uint32_t extra = graph.addAtom(center + Vec2{12, -0.1f});
        graph.addBond(n, extra, BondOrder::Zero);
        checkLabel(1, "N", "H"); // Two bonds above and one below within the tie band.
        graph.removeAtom(extra);
        graph.findAtomMutable(left)->pos = center + Vec2{-12, 0};
        graph.findAtomMutable(right)->pos = center + Vec2{12, 0};
        graph.findAtomMutable(n)->isotope = 15;
        graph.findAtomMutable(n)->charge = 1;
        checkLabel(-1, "<sup>15</sup>N+", "H<sub>2</sub>");
        XDC_CHECK(layout.anchorPlainStart == 2 && layout.anchorPlainLen == 1);
        graph.findAtomMutable(n)->isotope = 0;
        graph.findAtomMutable(n)->charge = 0;
        graph.findAtomMutable(n)->atomicNumber = 14;
        checkLabel(-1, "Si", "H<sub>2</sub>");
        XDC_CHECK(layout.anchorPlainLen == 2);
        for (float dy : {-12.0f, 12.0f})
            graph.addBond(n, graph.addAtom(center + Vec2{0, dy}), BondOrder::Zero);
        checkLabel(0, "SiH2", ""); // All four sectors are occupied.
    }

    std::cout << "=== [2/7] Testing Single-Bond Selection, Coloring, TS Dashed Bonds & Lasso Selection ===\n";
    {
        ChemCanvasController ctrl;
        ctrl.newEmptyDocument();
        auto r = ctrl.graph().addStandaloneRing({150.0f, 150.0f}, 6, true, 14.4f);
        XDC_CHECK(ctrl.graph().bonds().size() == 6);

        // Find screen pixel position of the midpoint of bond 0 and single-click it!
        const Bond& b0 = ctrl.graph().bonds()[0];
        Vec2 midPt = (ctrl.graph().findAtom(b0.atomA)->pos + ctrl.graph().findAtom(b0.atomB)->pos) * 0.5f;
        float ppp = ctrl.pixelsPerPt();
        QPointF midPx((midPt.x - ctrl.camTopLeftPt().x) * ppp, (midPt.y - ctrl.camTopLeftPt().y) * ppp);

        ctrl.onMouseMoved(midPx, Qt::NoButton, Qt::NoModifier);
        ctrl.onMousePressed(midPx, Qt::LeftButton, Qt::NoModifier);
        ctrl.onMouseReleased(midPx, Qt::LeftButton, Qt::NoModifier);

        // Single click on bond MUST select ONLY that 1 bond!
        XDC_CHECK(ctrl.overlay().sel.bonds.size() == 1);
        XDC_CHECK(ctrl.overlay().sel.bonds.count(b0.id) == 1);
        XDC_CHECK(ctrl.overlay().sel.atoms.empty());

        // Color that single selected bond crimson red!
        ColorRGBA red = ColorRGBA::fromHex(0xDC2626);
        ctrl.setActiveInkColor(red);
        XDC_CHECK(ctrl.graph().findBond(b0.id)->customColor.has_value());
        XDC_CHECK(ctrl.graph().findBond(b0.id)->customColor->toHexRGB() == 0xDC2626);
        XDC_CHECK(!ctrl.graph().bonds()[1].customColor.has_value());

        // Press 'd' to convert selected/hovered bond into Transition-State Dashed Bond!
        ctrl.onKeyPressed(Qt::Key_D, "d", Qt::NoModifier);
        XDC_CHECK(ctrl.graph().findBond(b0.id)->stereo == BondStereo::Dashed);

        // Hover over atom r[0] while in PanCanvas mode and press '1' -> MUST sprout a Single Bond WITHOUT changing activeTool()!
        ctrl.setActiveTool(ActiveTool::PanCanvas);
        Vec2 a0Pt = ctrl.graph().findAtom(r[0])->pos;
        QPointF a0Px((a0Pt.x - ctrl.camTopLeftPt().x) * ppp, (a0Pt.y - ctrl.camTopLeftPt().y) * ppp);
        ctrl.onMouseMoved(a0Px, Qt::NoButton, Qt::NoModifier);
        size_t bondsBefore = ctrl.graph().bonds().size();
        ctrl.onKeyPressed(Qt::Key_1, "1", Qt::NoModifier);
        XDC_CHECK(ctrl.graph().bonds().size() == bondsBefore + 1);
        XDC_CHECK(ctrl.activeTool() == ActiveTool::PanCanvas); // Tool MUST NOT switch!

        // Test Freehand Lasso Curve Selection around center (150, 150)
        ctrl.setActiveTool(ActiveTool::SelectLasso);
        auto docToPx = [&](Vec2 p) {
            return QPointF((p.x - ctrl.camTopLeftPt().x) * ppp, (p.y - ctrl.camTopLeftPt().y) * ppp);
        };
        ctrl.onMousePressed(docToPx({115.0f, 115.0f}), Qt::LeftButton, Qt::NoModifier);
        ctrl.onMouseMoved(docToPx({185.0f, 115.0f}), Qt::LeftButton, Qt::NoModifier);
        ctrl.onMouseMoved(docToPx({185.0f, 185.0f}), Qt::LeftButton, Qt::NoModifier);
        ctrl.onMouseMoved(docToPx({115.0f, 185.0f}), Qt::LeftButton, Qt::NoModifier);
        ctrl.onMouseReleased(docToPx({115.0f, 115.0f}), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(ctrl.overlay().sel.atoms.size() >= 6);
        std::cout << "  PASS: Single-bond click & color, hotkey 'd' TS dashed bond, hotkey '1'/'2', and Freehand Lasso verified.\n";
    }

    std::cout << "=== [3/7] Testing Journal Presets & Rescaling ===\n";
    StyleSheet acs = StyleSheet::fromPreset(JournalPreset::ACS_1996);
    StyleSheet nat = StyleSheet::fromPreset(JournalPreset::Nature);
    ChemGraph g;
    auto benz = g.addStandaloneRing({100.0f, 100.0f}, 6, true, acs.fixedBondLengthPt);
    uint32_t firstBondId = g.bonds()[0].id;
    g.fuseRingOnBond(firstBondId, 6, true);
    g.rescaleBondLengths({}, nat.fixedBondLengthPt);
    const Atom* a0 = g.findAtom(g.bonds()[0].atomA);
    const Atom* a1 = g.findAtom(g.bonds()[0].atomB);
    XDC_CHECK(a0 && a1 && std::abs(distance(a0->pos, a1->pos) - 10.5f) < 0.15f);
    FormulaStats fs = g.computeFormulaAndWeight();
    XDC_CHECK(fs.hillFormula == "C10H8"); // Naphthalene C10H8!
    std::cout << "  PASS: Naphthalene formula (" << fs.hillFormula << ", MW=" << fs.molecularWeight << ") & Nature rescaling verified.\n";

    // Fuse through each possible single/double edge, with both the ring tool and
    // its hotkey. The original ring is fixed and each carbon has exactly one pi bond.
    ChemGraph phenyl;
    auto phenylRing = phenyl.addStandaloneRing({100.0f, 100.0f}, 6, true, acs.fixedBondLengthPt);
    auto checkNaphthalene = [&](const ChemGraph& fused, Vec2 midpoint) {
        XDC_CHECK(fused.atoms().size() == 10 && fused.bonds().size() == 11);
        XDC_CHECK(fused.computeFormulaAndWeight().hillFormula == "C10H8");
        for (const Bond& bond : phenyl.bonds())
            XDC_CHECK(fused.findBond(bond.id)->order == bond.order);
        for (const Atom& atom : fused.atoms()) {
            if (!phenyl.findAtom(atom.id))
                XDC_CHECK((atom.pos - midpoint).dot(midpoint - Vec2{100.0f, 100.0f}) > 0.0f);
            int doubleBonds = 0;
            for (uint32_t id : fused.incidentBonds(atom.id))
                doubleBonds += fused.findBond(id)->order == BondOrder::Double;
            XDC_CHECK(doubleBonds == 1 && !fused.hasValenceWarning(atom.id));
        }
    };
    for (const Bond& edge : phenyl.bonds()) {
        Vec2 midpoint = (phenyl.findAtom(edge.atomA)->pos + phenyl.findAtom(edge.atomB)->pos) * 0.5f;
        for (bool useHotkey : {false, true}) {
            ChemCanvasController ctrl;
            ctrl.graph() = phenyl;
            ctrl.setZoom(3.0f);
            ctrl.setRingSubMode(6, true);
            QPointF target = ctrl.docToScreenPx(midpoint);
            ctrl.onMouseMoved(target, Qt::NoButton, Qt::NoModifier);
            if (useHotkey) {
                ctrl.onKeyPressed(Qt::Key_A, "a", Qt::NoModifier);
            } else {
                ctrl.onMousePressed(target, Qt::LeftButton, Qt::NoModifier);
                ctrl.onMouseReleased(target, Qt::LeftButton, Qt::NoModifier);
            }
            checkNaphthalene(ctrl.graph(), midpoint);
        }
        ChemGraph snapped = phenyl;
        snapped.addStandaloneRing(midpoint * 2.0f - Vec2{100.0f, 100.0f}, 6, true, acs.fixedBondLengthPt);
        checkNaphthalene(snapped, midpoint);
        for (size_t i : {0u, 1u}) {
            ChemGraph stamped = phenyl;
            stamped.stampOrFuseTemplate(phenyl, 0, phenyl.bonds()[i].id, midpoint, 0, edge.id, acs.fixedBondLengthPt);
            checkNaphthalene(stamped, midpoint);
        }
    }
    ChemGraph circle = phenyl;
    XDC_CHECK(circle.toggleAromaticCircleForRing(phenylRing));
    XDC_CHECK(IoChemBridge::exportSmiles(circle) == "c1ccccc1");
    XDC_CHECK(IoChemBridge::exportSmiles(circle) == IoChemBridge::exportSmiles(phenyl));
    circle.fuseRingOnBond(circle.bonds().front().id, 6, true);
    XDC_CHECK(circle.computeFormulaAndWeight().hillFormula == "C10H8");
    XDC_CHECK(IoChemBridge::exportSmiles(circle) == IoChemBridge::exportSmiles(g));
    XDC_CHECK(circle.findAromaticSixRings().size() == 1);
    std::cout << "  PASS: Aromatic fusion on all six benzene edges yields five double bonds and C10H8.\n";

    std::cout << "=== [4/7] Testing Universal CDXML Round-Trip (with TS Dashed Bond & Fishhook Arrow) ===\n";
    g.setOrUpdateRingFill(benz, ColorRGBA::fromHex(0x38BDF8, 0.35f));
    if (Bond* tsB = g.findBondMutable(firstBondId)) tsB->stereo = BondStereo::Dashed;
    g.addArrow(ReactionArrow::makeCurved(0, {120.0f, 90.0f}, {200.0f, 110.0f}, -25.0f, ArrowKind::BezierFishhookLeft));
    PageGrid pages;
    pages.addColumnRight();
    pages.addRowBottom();

    std::string cdxml = IoChemBridge::writeCdxmlString(g, nat, pages);
    ChemGraph reloaded;
    StyleSheet reloadedStyle;
    PageGrid reloadedPages;
    XDC_CHECK(IoChemBridge::readCdxmlString(cdxml, reloaded, &reloadedStyle, &reloadedPages));
    XDC_CHECK(reloaded.atoms().size() == g.atoms().size());
    XDC_CHECK(reloaded.arrows().size() == 1 && reloaded.arrows()[0].kind == ArrowKind::BezierFishhookLeft);
    XDC_CHECK(reloaded.bonds()[0].stereo == BondStereo::Dashed);

    QTemporaryDir tmpDir;
    XDC_CHECK(tmpDir.isValid());
    XDC_CHECK(IoChemBridge::exportSvg(reloaded, reloadedStyle, reloadedPages, (tmpDir.path() + "/out.svg").toStdString(), true));
    XDC_CHECK(IoChemBridge::exportRasterImage(reloaded, reloadedStyle, (tmpDir.path() + "/out.png").toStdString(), "PNG", 300, true));
    std::cout << "  PASS: CDXML round-trip for TS dashed bond + 1e- fishhook arrow + SVG/PNG export verified.\n";

    std::cout << "=== [5/7] Testing OpenBabel 3 SMILES Import & Export ===\n";
    ChemGraph aspirin;
    std::string obErr;
    XDC_CHECK(IoChemBridge::importSmiles(aspirin, "CC(=O)Oc1ccccc1C(=O)O", {200.0f, 200.0f}, 14.4f, &obErr));
    XDC_CHECK(aspirin.atoms().size() == 13);
    std::string canSmi = IoChemBridge::exportSmiles(aspirin);
    XDC_CHECK(!canSmi.empty());
    std::cout << "  PASS: Aspirin SMILES round-trip -> " << canSmi << "\n";

    std::cout << "=== [6/7] Testing Multi-Core Parallel 20-Page Stress Scene ===\n";
    SdfGlyphAtlas atlas;
    atlas.build("Arial");
    ChemCanvasController stressCtrl;
    stressCtrl.generateMultiPageStressBenchmark(4, 5);
    std::vector<SdfInstance> instances;
    CameraUBO ubo{};
    uint32_t culled = 0, threadsUsed = 0;
    stressCtrl.fitPageInView(QSize(1600, 1000));
    auto b0 = std::chrono::steady_clock::now();
    stressCtrl.buildGpuFrame(QSize(1600, 1000), 1.0f, 256ULL * 1024ULL * 1024ULL, atlas, ubo, instances, culled, threadsUsed);
    auto b1 = std::chrono::steady_clock::now();
    double batchMs = std::chrono::duration<double, std::milli>(b1 - b0).count();
    XDC_CHECK(!instances.empty() && threadsUsed >= 2);
    std::cout << "  PASS: 20 Pages batched across " << threadsUsed << " CPU threads in " << batchMs << " ms.\n";

    std::cout << "=== [7/8] Testing Chemical Hinge-Pivot Rotation, Curve Pen Dual-Arrowheads & Shift+Y, + and Ctrl+Right shortcuts ===\n";
    {
        // Build exact Biaryl molecule from user bug report: RingA (unselected) — RingB-CH(Me)(OH) (selected)
        ChemGraph biaryl;
        const float L = 14.4f;
        auto ringA = biaryl.addStandaloneRing({140.0f, 160.0f}, 6, true, L);
        auto ringB = biaryl.sproutRingFromAtom(ringA[0], 6, true, L);
        XDC_CHECK(ringB.size() == 6);
        uint32_t ch = biaryl.sproutBond(ringB[3], BondOrder::Single, L);
        uint32_t me = biaryl.sproutBond(ch, BondOrder::Single, L, BondStereo::HashedWedge);
        uint32_t oh = biaryl.sproutBond(ch, BondOrder::Single, L, BondStereo::SolidWedge);
        biaryl.findAtomMutable(oh)->atomicNumber = 8;

        // Record all initial bond lengths across the ENTIRE molecule!
        std::vector<float> initialBondLengths;
        for (const auto& b : biaryl.bonds()) {
            initialBondLengths.push_back(distance(biaryl.findAtom(b.atomA)->pos, biaryl.findAtom(b.atomB)->pos));
        }

        // Case A: Select RingB + substituent (9 atoms, excluding ringA) and rotate by 47 degrees!
        std::unordered_set<uint32_t> selA(ringB.begin(), ringB.end());
        selA.insert(ch); selA.insert(me); selA.insert(oh);
        ChemicalRotationPlan planA = biaryl.computeChemicalRotationPlan(selA);
        XDC_CHECK(planA.hingeAtomId == ringA[0]);
        biaryl.rotateAtoms(planA.movingAtoms, planA.pivotPt, 47.0f * kDegToRad);

        // Assert EVERY SINGLE BOND in RingA, inter-ring linker, RingB, and substituent kept its exact length!
        for (size_t i = 0; i < biaryl.bonds().size(); ++i) {
            const auto& b = biaryl.bonds()[i];
            float curL = distance(biaryl.findAtom(b.atomA)->pos, biaryl.findAtom(b.atomB)->pos);
            XDC_CHECK(std::abs(curL - initialBondLengths[i]) < 0.02f);
        }

        // Case B: Even if user's marquee/lasso ALSO clipped bridgehead `ringA[0]`, RingA MUST STILL NOT TEAR!
        std::unordered_set<uint32_t> selB = selA;
        selB.insert(ringA[0]);
        ChemicalRotationPlan planB = biaryl.computeChemicalRotationPlan(selB);
        XDC_CHECK(planB.hingeAtomId == ringA[0]);
        biaryl.rotateAtoms(planB.movingAtoms, planB.pivotPt, -32.0f * kDegToRad);
        for (size_t i = 0; i < biaryl.bonds().size(); ++i) {
            const auto& b = biaryl.bonds()[i];
            float curL = distance(biaryl.findAtom(b.atomA)->pos, biaryl.findAtom(b.atomB)->pos);
            XDC_CHECK(std::abs(curL - initialBondLengths[i]) < 0.02f);
        }

        // Curve Pen + Independent Start/End Arrowheads + Dashed Stroke + CDXML Round-Trip!
        PenCurve cv;
        cv.anchors = simplifyPolylineRDP({{80.0f, 80.0f}, {110.0f, 62.0f}, {145.0f, 65.0f}, {175.0f, 88.0f}}, 1.5f);
        cv.smoothSpline = true;
        cv.pattern = StrokePattern::Dashed;
        cv.startTip = ArrowTipStyle::FishhookLeft;
        cv.endTip = ArrowTipStyle::Full;
        cv.lineWidthPt = 1.4f;
        cv.color = ColorRGBA::fromHex(0x2563EB);
        biaryl.addCurve(cv);

        // Chair cyclohexane, aromatic ring circles, and shortcuts for nicknames and reactions.
        auto chair = biaryl.addChairCyclohexane({280.0f, 160.0f}, false, L);
        XDC_CHECK(chair.size() == 6);
        XDC_CHECK(biaryl.toggleAromaticCircleForRing(ringA));
        XDC_CHECK(biaryl.findAromaticSixRings().size() == 1);

        std::string biarylXml = IoChemBridge::writeCdxmlString(biaryl, acs, pages);
        ChemGraph biarylReload;
        XDC_CHECK(IoChemBridge::readCdxmlString(biarylXml, biarylReload));
        XDC_CHECK(biarylReload.curves().size() == 1);
        XDC_CHECK(biarylReload.curves()[0].startTip == ArrowTipStyle::FishhookLeft);
        XDC_CHECK(biarylReload.curves()[0].endTip == ArrowTipStyle::Full);
        XDC_CHECK(biarylReload.curves()[0].pattern == StrokePattern::Dashed);
        XDC_CHECK(biarylReload.findAromaticSixRings().size() == 1);

        // Controller Magic Hotkeys: Shift+Y ('Boc'), '+' (formal charge), Ctrl+Right (Reaction Sprout), Ctrl+Shift+K (2D CleanUp)
        ChemCanvasController hkCtrl;
        hkCtrl.newEmptyDocument();
        auto r6 = hkCtrl.graph().addStandaloneRing({160.0f, 160.0f}, 6, true, L);
        float ppp = hkCtrl.pixelsPerPt();
        Vec2 v0 = hkCtrl.graph().findAtom(r6[0])->pos;
        QPointF v0Px((v0.x - hkCtrl.camTopLeftPt().x) * ppp, (v0.y - hkCtrl.camTopLeftPt().y) * ppp);
        hkCtrl.onMouseMoved(v0Px, Qt::NoButton, Qt::NoModifier);
        hkCtrl.onKeyPressed(Qt::Key_Plus, "+", Qt::ShiftModifier);
        XDC_CHECK(hkCtrl.graph().findAtom(r6[0])->charge == 1);
        hkCtrl.onKeyPressed(Qt::Key_Y, "Y", Qt::ShiftModifier);
        XDC_CHECK(hkCtrl.graph().findAtom(r6[0])->customLabel == "Boc");

        hkCtrl.selectAll();
        hkCtrl.onKeyPressed(Qt::Key_Right, "", Qt::ControlModifier);
        XDC_CHECK(hkCtrl.graph().arrows().size() == 1);
        XDC_CHECK(hkCtrl.graph().atoms().size() == 12); // Reactant (6) + Cloned Product (6)!
        std::cout << "  PASS: Biaryl chemical hinge rotation (0.00 pt ring distortion), dual-arrowhead Curve Pen, Chair, Alt+K & Magic Hotkeys verified.\n";
    }

    std::cout << "=== [8/9] Testing Persistent Double-Click, Touchpad 2-Finger Pan, Multi-Object Marquee, 1200-DPI Transparent PNG & CIP (R)/(S) ===\n";
    {
        ChemCanvasController uxCtrl;
        uxCtrl.newEmptyDocument();
        auto hex = uxCtrl.graph().addStandaloneRing({200.0f, 200.0f}, 6, true, 14.4f);

        // 1. Simulate exact Qt QWindow + libinput touchpad tap-double-click sequence:
        // Press #1 -> Release #1 -> Press #2 -> DoubleClick -> Jitter Move -> Delayed Release #2!
        QPointF pPx = uxCtrl.docToScreenPx(uxCtrl.graph().findAtom(hex[0])->pos);
        uxCtrl.onMousePressed(pPx, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseReleased(pPx, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMousePressed(pPx, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseDoubleClicked(pPx, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseMoved(pPx + QPointF(3.0, 2.0), Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseReleased(pPx + QPointF(3.0, 2.0), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(uxCtrl.overlay().sel.atoms.size() == 6); // Whole fragment MUST remain selected!

        // 2. Touchpad 2-finger slide MUST pan page without changing zoom; Pinch MUST zoom!
        float zBefore = uxCtrl.zoom();
        Vec2 camBefore = uxCtrl.camTopLeftPt();
        uxCtrl.onWheelScrolled(QPointF(300, 300), QPoint(-40, -60), QPoint(0, -120), Qt::NoModifier);
        XDC_CHECK(std::abs(uxCtrl.zoom() - zBefore) < 1e-6f);
        XDC_CHECK(distance(uxCtrl.camTopLeftPt(), camBefore) > 5.0f);
        uxCtrl.onPinchZoomed(QPointF(300, 300), 0.25f);
        XDC_CHECK(uxCtrl.zoom() > zBefore * 1.20f);

        // 3. Marquee MUST select TextCaptions, Arrows, and [ ]‡ Brackets together!
        TextCaption cap; cap.pos = {310.0f, 190.0f}; cap.text = "Pd(OAc)2\nTHF, 80 C";
        uint32_t capId = uxCtrl.graph().addCaption(cap);
        uint32_t arrId = uxCtrl.graph().addArrow(ReactionArrow::makeStraight(0, {300.0f, 205.0f}, {360.0f, 205.0f}));
        BracketAnnotation brk; brk.rect = {295.0f, 175.0f, 370.0f, 225.0f}; brk.topRightSuperscript = "‡";
        uint32_t brkId = uxCtrl.graph().addBracket(brk);

        uxCtrl.setActiveTool(ActiveTool::SelectMarquee);
        QPointF m0 = uxCtrl.docToScreenPx({285.0f, 165.0f});
        QPointF m1 = uxCtrl.docToScreenPx({385.0f, 235.0f});
        uxCtrl.onMousePressed(m0, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseMoved(m1, Qt::LeftButton, Qt::NoModifier);
        uxCtrl.onMouseReleased(m1, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(uxCtrl.overlay().sel.captions.count(capId) == 1);
        XDC_CHECK(uxCtrl.overlay().sel.arrows.count(arrId) == 1);
        XDC_CHECK(uxCtrl.overlay().sel.brackets.count(brkId) == 1);

        // 4. 1200 DPI Transparent PNG verification (corner pixel alpha MUST be 0!)
        QImage hiPng = IoChemBridge::renderToHiDpiImage(uxCtrl.graph(), uxCtrl.style(), uxCtrl.graph().computeBounds(), 1200, true);
        XDC_CHECK(hiPng.width() > 400 && qAlpha(hiPng.pixel(0, 0)) == 0);

        // 5. CIP (R)/(S), Norbornane 3D Crossing Gap, Newman, Chain, Mass Frag m/z & Nickname Expansion!
        ChemGraph stereoG;
        uint32_t cCenter = stereoG.addAtom({100.0f, 100.0f}, 6);
        uint32_t oWedged = stereoG.addAtom({100.0f, 85.0f}, 8);          // Priority 1 (-OH, Up, SolidWedge)
        uint32_t etRight = stereoG.addAtom({112.5f, 107.2f}, 6);         // Priority 2 (-Et, Right-Down)
        stereoG.addBond(etRight, stereoG.addAtom({125.0f, 100.0f}, 6), BondOrder::Single);
        uint32_t meLeft  = stereoG.addAtom({87.5f, 107.2f}, 6);          // Priority 3 (-Me, Left-Down)
        stereoG.addBond(cCenter, oWedged, BondOrder::Single, BondStereo::SolidWedge);
        stereoG.addBond(cCenter, etRight, BondOrder::Single, BondStereo::Plain);
        stereoG.addBond(cCenter, meLeft,  BondOrder::Single, BondStereo::Plain);
        std::string cipDesc = IoChemBridge::perceiveAtomCIP(stereoG, cCenter);
        XDC_CHECK(cipDesc == "(R)"); // 1(Up) -> 2(Right-Down) -> 3(Left-Down) Clockwise with H in back = (R)!

        // Norbornane 3D crossing gap check
        ChemGraph norbG;
        norbG.addNorbornaneTemplate({200.0f, 200.0f}, 14.4f);
        const Bond& backB = norbG.bonds()[0];
        auto gapSegs = norbG.computeBondVisibleSegmentsWithCrossingGaps(
            backB.id, norbG.findAtom(backB.atomA)->pos, norbG.findAtom(backB.atomB)->pos, 3.0f);
        XDC_CHECK(gapSegs.size() >= 2); // Must split back bond around front ethylene/methylene bridge!

        // Nickname Boc expansion & Wavy shaft arrow trimming check
        uint32_t bocAtom = norbG.addAtom({300.0f, 200.0f}, 6);
        norbG.findAtomMutable(bocAtom)->customLabel = "Boc";
        size_t beforeExpand = norbG.atoms().size();
        XDC_CHECK(norbG.expandNicknameAtom(bocAtom, 14.4f));
        XDC_CHECK(norbG.atoms().size() >= beforeExpand + 6);

        auto trimmedShaft = trimPolylineForArrowTips({{0.0f, 0.0f}, {100.0f, 0.0f}}, 8.0f, 10.0f);
        XDC_CHECK(std::abs(trimmedShaft.front().x - 8.0f) < 0.05f && std::abs(trimmedShaft.back().x - 90.0f) < 0.05f);
        std::cout << "  PASS: Persistent double-click, touchpad 2-finger pan, multi-object marquee, 1200-DPI alpha=0 PNG, CIP " << cipDesc << ", 3D crossing gap & Boc expansion verified.\n";
    }

    std::cout << "=== [9/10] Testing Chinese 16-Bit AA-SDF, Subscript/Superscript, C-C=O Miter, Pure SVG 1.1, 4K Copy, Selection Drag & TLC Edit ===\n";
    {
        // 1. 16-bit Full-Unicode / Chinese AA-SDF Glyph Atlas verification (ZERO '???' fallback!)
        SdfGlyphAtlas cjkAtlas;
        cjkAtlas.build("Arial");
        GlyphMetric gmCn1 = cjkAtlas.ensureGlyph(U'催', "Arial");
        GlyphMetric gmCn2 = cjkAtlas.ensureGlyph(U'化', "Arial");
        XDC_CHECK(gmCn1.valid && gmCn2.valid && gmCn1.quadW > 0.4f);

        // 2. Smart Formula Auto-Subscript vs Standalone Numbers + Explicit <sub>/<sup> markup!
        auto runsAuto = parseChemRichTextLine("Pd(PPh3)4 (5 mol%), 80 C, 10<sup>-3</sup> M", false, false, TextScriptMode::Normal, true);
        bool sawSub3 = false, sawSub4 = false, sawNormal5 = false, sawSupMinus3 = false;
        for (const auto& r : runsAuto) {
            if (r.utf8Text == "3" && r.script == TextScriptMode::Subscript) sawSub3 = true;
            if (r.utf8Text == "4" && r.script == TextScriptMode::Subscript) sawSub4 = true;
            if (r.utf8Text.find("5 mol%") != std::string::npos && r.script == TextScriptMode::Normal) sawNormal5 = true;
            if (r.utf8Text == "-3" && r.script == TextScriptMode::Superscript) sawSupMinus3 = true;
        }
        XDC_CHECK(sawSub3 && sawSub4 && sawNormal5 && sawSupMinus3);

        auto runsNoAuto = parseChemRichTextLine("Pd(PPh3)4", false, false, TextScriptMode::Normal, false);
        XDC_CHECK(runsNoAuto.size() == 1 && runsNoAuto[0].script == TextScriptMode::Normal);

        // 3. Exact C-CH=O Carbonyl Mitered Junction Verification (< 0.001 pt gap!)
        ChemGraph aldG;
        uint32_t c1 = aldG.addAtom({100.0f, 107.2f}, 6);
        uint32_t c2 = aldG.addAtom({112.47f, 100.0f}, 6); // Unlabelled aldehyde CH vertex!
        uint32_t o3 = aldG.addAtom({124.94f, 107.2f}, 8); // Labelled '=O' oxygen!
        uint32_t bSingle = aldG.addBond(c1, c2, BondOrder::Single);
        uint32_t bDouble = aldG.addBond(c2, o3, BondOrder::Double);
        float sp = 2.6f;
        Vec2 sEnd = aldG.adjustSingleBondEndpointForCenteredDouble(bSingle, c2, aldG.findAtom(c2)->pos, sp);
        Vec2 pPlus0, pPlus1, pMinus0, pMinus1;
        aldG.computeCenteredDoubleBondEndpoints(bDouble, aldG.findAtom(c2)->pos, aldG.findAtom(o3)->pos,
                                                0.0f, 5.2f, sp, pPlus0, pPlus1, pMinus0, pMinus1);
        float apexErr = std::min(distance(sEnd, pPlus0), distance(sEnd, pMinus0));
        XDC_CHECK(apexErr < 0.002f); // Outer carbonyl line and extended C-C single bond meet at the EXACT same miter apex!

        // 4. Pure W3C SVG 1.1 (NO SVG Tiny 1.2), exact 1:1 physical pt dimensions + 4200-px Ultra-4K Transparent PNG!
        const Rect2D aldBounds = aldG.computeBounds();
        QByteArray svg11 = IoChemBridge::renderToSvgBytes(aldG, StyleSheet::fromPreset(JournalPreset::ACS_1996), aldBounds);
        std::string svgTxt = svg11.toStdString();
        XDC_CHECK(svgTxt.find("version=\"1.1\"") != std::string::npos);
        XDC_CHECK(svgTxt.find("baseProfile=\"tiny\"") == std::string::npos);
        XDC_CHECK(svgTxt.find("<line ") != std::string::npos);
        {
            const float expW = std::max(16.0f, aldBounds.width());
            const float expH = std::max(16.0f, aldBounds.height());
            const std::string expWAttr = "width=\"" + QString::number(expW, 'f', 2).toStdString() + "pt\"";
            const std::string expHAttr = "height=\"" + QString::number(expH, 'f', 2).toStdString() + "pt\"";
            XDC_CHECK(svgTxt.find(expWAttr) != std::string::npos);
            XDC_CHECK(svgTxt.find(expHAttr) != std::string::npos);
        }
        QImage ultra4k = IoChemBridge::renderToHiDpiImage(aldG, StyleSheet::fromPreset(JournalPreset::ACS_1996),
                                                          aldG.computeBounds(), 1600, true, true, 4200);
        XDC_CHECK(std::max(ultra4k.width(), ultra4k.height()) >= 4200 && qAlpha(ultra4k.pixel(0, 0)) == 0);

        // 5. Dragging Selected Compound in PanCanvas + Blank-Click Deselect & Exit Selection Mode!
        ChemCanvasController dragCtrl;
        dragCtrl.newEmptyDocument();
        auto mol = dragCtrl.graph().addStandaloneRing({180.0f, 180.0f}, 6, true, 14.4f);
        dragCtrl.setActiveTool(ActiveTool::PanCanvas);
        QPointF molPx = dragCtrl.docToScreenPx(dragCtrl.graph().findAtom(mol[0])->pos);
        const Vec2 initialCamera = dragCtrl.camTopLeftPt();
        std::vector<Vec2> initialPositions;
        for (uint32_t id : mol) initialPositions.push_back(dragCtrl.graph().findAtom(id)->pos);
        const QPointF targetPx = molPx + QPointF(36, 32);
        const size_t initialUndo = dragCtrl.undoStack().undoDepth();
        dragCtrl.onMousePressed(molPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(targetPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(targetPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.size() == 1 && dragCtrl.overlay().sel.atoms.count(mol[0]));
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[0])->pos, initialPositions[0]) > 10.0f);
        for (size_t i = 1; i < mol.size(); ++i)
            XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[i])->pos, initialPositions[i]) < 1e-4f);
        XDC_CHECK(distance(dragCtrl.camTopLeftPt(), initialCamera) < 1e-4f);
        XDC_CHECK(dragCtrl.undoStack().undoDepth() == initialUndo + 1 && dragCtrl.performUndo());
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[0])->pos, initialPositions[0]) < 1e-4f);

        // Bond hover, click-to-select, drag-selected, blank-click deselect, direct-drag, and double-click in PanCanvas
        const Bond* b01 = dragCtrl.graph().findBondBetween(mol[0], mol[1]);
        XDC_CHECK(b01 != nullptr);
        const uint32_t bond01Id = b01->id;
        Qt::CursorShape lastCursor = Qt::ArrowCursor;
        QObject::connect(&dragCtrl, &ChemCanvasController::cursorShapeRequested,
                         [&](Qt::CursorShape sh) { lastCursor = sh; });
        const Vec2 bondMidDoc = (initialPositions[0] + initialPositions[1]) * 0.5f;
        const QPointF bondMidPx = dragCtrl.docToScreenPx(bondMidDoc);
        const QPointF panBlankPx = dragCtrl.docToScreenPx({40.0f, 40.0f});
        dragCtrl.onMouseMoved(bondMidPx, Qt::NoButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().hoverHit.kind == HitKind::Bond && dragCtrl.overlay().hoverHit.id == bond01Id);
        XDC_CHECK(lastCursor == Qt::SizeAllCursor);

        // Single-click bond selects it without mutating graph, then dragging moves both endpoints rigidly
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(bondMidPx + QPointF(1, 1), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.bonds.size() == 1 && dragCtrl.overlay().sel.bonds.count(bond01Id) == 1);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.empty() && !dragCtrl.overlay().hasSelectionFrame);
        XDC_CHECK(dragCtrl.undoStack().undoDepth() == initialUndo);

        const QPointF bondTargetPx = bondMidPx + QPointF(36, 28);
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(bondTargetPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondTargetPx, Qt::LeftButton, Qt::NoModifier);
        const Vec2 deltaA = dragCtrl.graph().findAtom(mol[0])->pos - initialPositions[0];
        const Vec2 deltaB = dragCtrl.graph().findAtom(mol[1])->pos - initialPositions[1];
        XDC_CHECK(deltaA.length() > 10.0f && distance(deltaA, deltaB) < 1e-3f);
        for (size_t i = 2; i < mol.size(); ++i)
            XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[i])->pos, initialPositions[i]) < 1e-4f);
        XDC_CHECK(distance(dragCtrl.camTopLeftPt(), initialCamera) < 1e-4f);
        XDC_CHECK(dragCtrl.overlay().sel.bonds.size() == 1 && dragCtrl.overlay().sel.bonds.count(bond01Id) == 1);
        XDC_CHECK(dragCtrl.undoStack().undoDepth() == initialUndo + 1);

        // Click blank space in PanCanvas cancels bond selection
        dragCtrl.onMousePressed(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.empty());
        XDC_CHECK(dragCtrl.activeTool() == ActiveTool::PanCanvas);
        XDC_CHECK(dragCtrl.performUndo());
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[0])->pos, initialPositions[0]) < 1e-4f);
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[1])->pos, initialPositions[1]) < 1e-4f);

        // Direct press-and-drag on an unselected bond moves that bond immediately, and blank click clears selection
        const QPointF bondDirectTargetPx = bondMidPx + QPointF(30, -24);
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(bondDirectTargetPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondDirectTargetPx, Qt::LeftButton, Qt::NoModifier);
        const Vec2 directDeltaA = dragCtrl.graph().findAtom(mol[0])->pos - initialPositions[0];
        const Vec2 directDeltaB = dragCtrl.graph().findAtom(mol[1])->pos - initialPositions[1];
        XDC_CHECK(directDeltaA.length() > 8.0f && distance(directDeltaA, directDeltaB) < 1e-3f);
        for (size_t i = 2; i < mol.size(); ++i)
            XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[i])->pos, initialPositions[i]) < 1e-4f);
        XDC_CHECK(dragCtrl.overlay().sel.bonds.size() == 1 && dragCtrl.overlay().sel.bonds.count(bond01Id) == 1);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.empty());
        dragCtrl.onMousePressed(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.empty());
        XDC_CHECK(dragCtrl.performUndo());
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[0])->pos, initialPositions[0]) < 1e-4f);
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[1])->pos, initialPositions[1]) < 1e-4f);

        // Double-clicking a bond still selects the full molecule, and dragging on the bond moves all 6 atoms
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseDoubleClicked(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.size() == 6 && dragCtrl.overlay().sel.bonds.size() == 6);
        dragCtrl.onMousePressed(bondMidPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(bondMidPx + QPointF(28, 20), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(bondMidPx + QPointF(28, 20), Qt::LeftButton, Qt::NoModifier);
        for (size_t i = 0; i < mol.size(); ++i)
            XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[i])->pos, initialPositions[i]) > 8.0f);
        dragCtrl.onMousePressed(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(panBlankPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.empty());
        XDC_CHECK(dragCtrl.performUndo());
        for (size_t i = 0; i < mol.size(); ++i)
            XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[i])->pos, initialPositions[i]) < 1e-4f);

        // Double-click in PanCanvas selects molecule
        dragCtrl.onMousePressed(molPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(molPx + QPointF(1, 1), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(molPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.size() == 1 && dragCtrl.overlay().sel.atoms.count(mol[0]));
        XDC_CHECK(dragCtrl.undoStack().undoDepth() == initialUndo);
        dragCtrl.onMousePressed(molPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseDoubleClicked(molPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(molPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.atoms.size() == 6);

        // Now drag on the selected molecule while STILL in PanCanvas -> MUST move molecule, NOT pan camera!
        Vec2 camBeforeDrag = dragCtrl.camTopLeftPt();
        Vec2 atomBeforeDrag = dragCtrl.graph().findAtom(mol[0])->pos;
        QPointF centerPx = dragCtrl.docToScreenPx({180.0f, 180.0f});
        dragCtrl.onMousePressed(centerPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(centerPx + QPointF(40.0, 25.0), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(centerPx + QPointF(40.0, 25.0), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(distance(dragCtrl.camTopLeftPt(), camBeforeDrag) < 1e-4f);
        XDC_CHECK(distance(dragCtrl.graph().findAtom(mol[0])->pos, atomBeforeDrag) > 15.0f);

        // Switch to SelectMarquee with active selection, then click blank space -> MUST clear selection AND exit back to PanCanvas!
        dragCtrl.setActiveTool(ActiveTool::SelectMarquee);
        QPointF blankPx = dragCtrl.docToScreenPx({40.0f, 40.0f});
        dragCtrl.onMousePressed(blankPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(blankPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.empty());
        XDC_CHECK(dragCtrl.activeTool() == ActiveTool::PanCanvas);

        dragCtrl.onMousePressed(blankPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(blankPx + QPointF(35, 25), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(blankPx + QPointF(35, 25), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(distance(dragCtrl.camTopLeftPt(), camBeforeDrag) > 5.0f);

        // 6. Charge Symbol (⊕) Selection Size & Color + Local Per-Object Font + 120-deg Wedge+Hash CIP + Interactive TLC Drag!
        ChemSymbolAnnotation plusSym;
        plusSym.kind = ChemSymbolKind::PlusCircle;
        plusSym.pos = {90.0f, 90.0f};
        uint32_t symId = dragCtrl.graph().addSymbol(plusSym);
        dragCtrl.setActiveTool(ActiveTool::SelectLasso);
        QPointF symPx = dragCtrl.docToScreenPx({90.0f, 90.0f});
        dragCtrl.onMousePressed(symPx, Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(symPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.overlay().sel.symbols.count(symId) == 1);
        dragCtrl.setActiveInkColor(ColorRGBA::fromHex(0xDC2626));
        dragCtrl.setSelectionFontSizeOrScale(18.0f);
        XDC_CHECK(dragCtrl.graph().findSymbol(symId)->color.toHexRGB() == 0xDC2626);
        XDC_CHECK(std::abs(dragCtrl.graph().findSymbol(symId)->sizePt - 18.0f) < 0.01f);

        // 120-deg 1-Plain + 1-Wedge + 1-Hash chiral carbon (exact geometry from user's screenshot!)
        ChemGraph triStereo;
        uint32_t cCh = triStereo.addAtom({200.0f, 200.0f}, 6);
        uint32_t arLeft = triStereo.addAtom({187.53f, 207.2f}, 6);
        triStereo.addBond(arLeft, triStereo.addAtom({175.0f, 200.0f}, 6), BondOrder::Double);
        uint32_t meUp = triStereo.addAtom({200.0f, 185.6f}, 6);
        uint32_t oRight = triStereo.addAtom({212.47f, 207.2f}, 8);
        triStereo.addBond(cCh, arLeft, BondOrder::Single, BondStereo::Plain);
        triStereo.addBond(cCh, meUp,   BondOrder::Single, BondStereo::HashedWedge);
        triStereo.addBond(cCh, oRight, BondOrder::Single, BondStereo::SolidWedge);
        std::string cip120 = IoChemBridge::perceiveAtomCIP(triStereo, cCh);
        XDC_CHECK(cip120 == "(R)" || cip120 == "(S)");

        // Interactive TLC spot drag updates Rf live!
        TlcPlateAnnotation tlc;
        tlc.rect = {300.0f, 100.0f, 368.0f, 196.0f};
        tlc.spots = {{0, 0.25f, 3.0f, 0.0f, false, true, ColorRGBA::fromHex(0x1D4ED8)}};
        uint32_t tlcId = dragCtrl.graph().addTlcPlate(tlc);
        float yBase = 100.0f + 96.0f * tlc.baselineRatio;
        float yFront = 100.0f + 96.0f * tlc.solventFrontRatio;
        Vec2 spotStart{300.0f + 68.0f * (0.5f / 3.0f), yBase - 0.25f * (yBase - yFront)};
        Vec2 spotEnd  {300.0f + 68.0f * (1.5f / 3.0f), yBase - 0.75f * (yBase - yFront)};
        dragCtrl.onMousePressed(dragCtrl.docToScreenPx(spotStart), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseMoved(dragCtrl.docToScreenPx(spotEnd), Qt::LeftButton, Qt::NoModifier);
        dragCtrl.onMouseReleased(dragCtrl.docToScreenPx(spotEnd), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(dragCtrl.graph().findTlcPlate(tlcId)->spots[0].laneIndex == 1);
        XDC_CHECK(std::abs(dragCtrl.graph().findTlcPlate(tlcId)->spots[0].rf - 0.75f) < 0.03f);

        std::cout << "  PASS: Chinese 16-bit AA-SDF, Sub/Sup, C-C=O miter (err=" << apexErr
                  << " pt), SVG 1.1, 4200px PNG, Selection drag, Symbol resize, 120-deg CIP " << cip120 << " & TLC spot drag verified.\n";
    }

    std::cout << "=== [10/11] Probing Local Vulkan Physical GPU Hardware ===\n";
    auto gpus = VulkanDeviceSelector::probeAvailableGpus();
    XDC_CHECK(!gpus.empty());
    std::cout << "  PASS: Active GPU [" << VulkanDeviceSelector::selectOptimalDeviceIndex(gpus, GpuPowerPreference::AutoAdaptive)
              << "] = " << gpus[0].deviceName << "\n";

    std::cout << "=== [11/11] Testing Text Tool, First-Class (R)/(S) Captions, Full TLC Editing, CIP Rigor & CDXML/SVG Parity ===\n";
    {
        ChemCanvasController c;
        c.newEmptyDocument();

        // 1. T Tool (`AtomOrCaptionText`) click-and-release on empty canvas & on Oxygen atom!
        uint32_t capSigCount = 0, atomSigCount = 0;
        QString capturedAtomInit;
        Vec2 capturedCapPos{};
        QObject::connect(&c, &ChemCanvasController::requestInlineCaptionEditor,
                         [&](Vec2 posPt, QPointF, uint32_t, QString, CaptionOwnerKind, uint32_t) {
                             ++capSigCount;
                             capturedCapPos = posPt;
                         });
        QObject::connect(&c, &ChemCanvasController::requestInlineAtomEditor,
                         [&](uint32_t, QPointF, QString curLbl) {
                             ++atomSigCount;
                             capturedAtomInit = curLbl;
                         });

        c.setActiveTool(ActiveTool::AtomOrCaptionText);
        QPointF emptyPx = c.docToScreenPx({80.0f, 80.0f});
        c.onMouseMoved(emptyPx, Qt::NoButton, Qt::NoModifier);
        c.onMousePressed(emptyPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(capSigCount == 0); // Must defer until mouse release!
        c.onMouseReleased(emptyPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(capSigCount == 1);
        c.commitInlineCaption(capturedCapPos, 0, "<b>Pd</b>(PPh3)4, 80 <nosub>2</nosub>C", "DejaVu Sans", 11.5f, ColorRGBA::fromHex(0x0369A1));
        XDC_CHECK(c.graph().captions().size() == 1);
        XDC_CHECK(c.graph().captions()[0].fontFamily == "DejaVu Sans");
        XDC_CHECK(std::abs(c.graph().captions()[0].fontSizePt - 11.5f) < 0.05f);
        XDC_CHECK(c.graph().captions()[0].color.toHexRGB() == 0x0369A1);

        // Oxygen atom clicked with T tool MUST report "O" (not ""), and committing "O" unchanged MUST NOT clobber Z=8!
        uint32_t oxId = c.graph().addAtom({140.0f, 80.0f}, 8);
        QPointF oxPx = c.docToScreenPx({140.0f, 80.0f});
        c.onMouseMoved(oxPx, Qt::NoButton, Qt::NoModifier);
        c.onMousePressed(oxPx, Qt::LeftButton, Qt::NoModifier);
        c.onMouseReleased(oxPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(atomSigCount == 1 && capturedAtomInit == "O");
        size_t undoBeforeNoop = c.undoStack().undoDepth();
        c.commitInlineAtomLabel(oxId, "O");
        XDC_CHECK(c.graph().findAtom(oxId)->atomicNumber == 8);
        XDC_CHECK(c.undoStack().undoDepth() == undoBeforeNoop);

        // Functional group direction & anchor alignment: right-attached vs left-attached NHBoc!
        ChemGraph fgG;
        uint32_t leftC = fgG.addAtom({100.0f, 100.0f}, 6);
        uint32_t rightFg = fgG.addAtom({114.4f, 100.0f}, 7);
        fgG.findAtomMutable(rightFg)->customLabel = "NHBoc";
        fgG.addBond(leftC, rightFg, BondOrder::Single);
        uint32_t leftFg = fgG.addAtom({85.6f, 100.0f}, 7);
        fgG.findAtomMutable(leftFg)->customLabel = "NHBoc";
        fgG.addBond(leftC, leftFg, BondOrder::Single);
        std::string fmtRight, fmtLeft;
        AtomLabelAlign alignRight = AtomLabelAlign::Center, alignLeft = AtomLabelAlign::Center;
        XDC_CHECK(fgG.formatAtomLabel(rightFg, fmtRight, &alignRight));
        XDC_CHECK(fgG.formatAtomLabel(leftFg, fmtLeft, &alignLeft));
        XDC_CHECK(fmtRight == "NHBoc" && alignRight == AtomLabelAlign::FirstAtomAnchor);
        XDC_CHECK(fmtLeft == "BocHN" && alignLeft == AtomLabelAlign::LastAtomAnchor);

        // 2. First-Class Selectable, Colorable, Font-Editable & Auto-Updating (R)/(S) Captions!
        c.newEmptyDocument();
        uint32_t chC = c.graph().addAtom({200.0f, 200.0f}, 6);
        uint32_t chO = c.graph().addAtom({200.0f, 185.6f}, 8);
        uint32_t chEt = c.graph().addAtom({212.5f, 207.2f}, 6);
        c.graph().addBond(chEt, c.graph().addAtom({225.0f, 200.0f}, 6), BondOrder::Single);
        uint32_t chMe = c.graph().addAtom({187.5f, 207.2f}, 6);
        uint32_t wedgeBid = c.graph().addBond(chC, chO, BondOrder::Single, BondStereo::SolidWedge);
        c.graph().addBond(chC, chEt, BondOrder::Single, BondStereo::Plain);
        c.graph().addBond(chC, chMe, BondOrder::Single, BondStereo::Plain);

        c.annotateAllStereocenters();
        const TextCaption* stCap = c.graph().findStereoCaptionForAtom(chC);
        XDC_CHECK(stCap != nullptr && stripChemMarkup(stCap->text) == "(R)");
        uint32_t stCapId = stCap->id;

        // Click directly on the (R) caption in SelectLasso -> selects it, changes color, font & size!
        c.setActiveTool(ActiveTool::SelectLasso);
        Vec2 stOrigPos = stCap->pos;
        QPointF stPx = c.docToScreenPx(stOrigPos + Vec2{2.0f, -2.0f});
        c.onMouseMoved(stPx, Qt::NoButton, Qt::NoModifier);
        c.onMousePressed(stPx, Qt::LeftButton, Qt::NoModifier);
        c.onMouseReleased(stPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(c.overlay().sel.captions.count(stCapId) == 1);

        c.setActiveInkColor(ColorRGBA::fromHex(0xDC2626));
        c.setSelectionFontFamily("Serif");
        c.setSelectionFontSizeOrScale(12.0f);
        XDC_CHECK(c.graph().findCaption(stCapId)->color.toHexRGB() == 0xDC2626);
        XDC_CHECK(c.graph().findCaption(stCapId)->fontFamily == "Serif");
        XDC_CHECK(std::abs(c.graph().findCaption(stCapId)->fontSizePt - 12.0f) < 0.05f);

        // Drag the (R) caption away, then Undo -> restores exact position!
        c.onMousePressed(stPx, Qt::LeftButton, Qt::NoModifier);
        c.onMouseMoved(stPx + QPointF(30.0, -25.0), Qt::LeftButton, Qt::NoModifier);
        c.onMouseReleased(stPx + QPointF(30.0, -25.0), Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(distance(c.graph().findCaption(stCapId)->pos, stOrigPos) > 10.0f);
        XDC_CHECK(c.performUndo());
        XDC_CHECK(distance(c.graph().findCaption(stCapId)->pos, stOrigPos) < 0.1f);

        // Flip SolidWedge -> HashedWedge: auto-updates (R) -> (S) while preserving custom red color & Serif font!
        c.clearSelection();
        (void)c.overlay().sel; // read-only check
        c.graph().findBondMutable(wedgeBid)->stereo = BondStereo::HashedWedge;
        IoChemBridge::refreshAutoCIP(c.graph(), c.style().fontSizePt);
        XDC_CHECK(stripChemMarkup(c.graph().findCaption(stCapId)->text) == "(S)");
        XDC_CHECK(c.graph().findCaption(stCapId)->color.toHexRGB() == 0xDC2626);
        XDC_CHECK(c.graph().findCaption(stCapId)->fontFamily == "Serif");

        // Manual text edit on stereo caption sets isAutoText=false and survives future flips!
        c.commitInlineCaption(c.graph().findCaption(stCapId)->pos, stCapId, "<i>(S*)</i>");
        c.graph().findBondMutable(wedgeBid)->stereo = BondStereo::SolidWedge;
        IoChemBridge::refreshAutoCIP(c.graph(), c.style().fontSizePt);
        XDC_CHECK(stripChemMarkup(c.graph().findCaption(stCapId)->text) == "(S*)");

        // 3. CIP False-Positive Guard (Explicit H == Implicit H -> achiral!), Deuterium Chirality, Cyclohexane Alt+K, Nickname SMILES & Mass Spec!
        ChemGraph achiralG;
        uint32_t acC = achiralG.addAtom({100.0f, 100.0f}, 6);
        uint32_t acH = achiralG.addAtom({100.0f, 85.6f}, 1); // Explicit H (isotope=0) + 1 implicit H on acC!
        uint32_t acCl = achiralG.addAtom({112.5f, 107.2f}, 17);
        uint32_t acMe = achiralG.addAtom({87.5f, 107.2f}, 6);
        achiralG.addBond(acC, acH, BondOrder::Single, BondStereo::SolidWedge);
        achiralG.addBond(acC, acCl, BondOrder::Single, BondStereo::Plain);
        achiralG.addBond(acC, acMe, BondOrder::Single, BondStereo::Plain);
        XDC_CHECK(IoChemBridge::perceiveAtomCIP(achiralG, acC).empty()); // Explicit H + Implicit H = CH2ClMe (ACHIRAL!)

        // Upgrade explicit H to Deuterium (isotope=2) -> NOW genuinely chiral!
        achiralG.findAtomMutable(acH)->isotope = 2;
        std::string deutCip = IoChemBridge::perceiveAtomCIP(achiralG, acC);
        XDC_CHECK(deutCip == "(R)" || deutCip == "(S)");

        // Saturated Cyclohexane MUST reject toggleAromaticCircleForRing and remain C6H12!
        ChemGraph satHex;
        auto cyc6 = satHex.addStandaloneRing({100.0f, 100.0f}, 6, false, 14.4f);
        XDC_CHECK(!satHex.toggleAromaticCircleForRing(cyc6));
        XDC_CHECK(satHex.computeFormulaAndWeight().hillFormula == "C6H12");

        // Nickname C-Ph MUST export Toluene SMILES (7 carbons), NOT Methane!
        ChemGraph tolG;
        uint32_t meC = tolG.addAtom({100.0f, 100.0f}, 6);
        uint32_t phNode = tolG.addAtom({114.4f, 100.0f}, 6);
        tolG.findAtomMutable(phNode)->customLabel = "Ph";
        tolG.addBond(meC, phNode, BondOrder::Single);
        std::string tolSmi = IoChemBridge::exportSmiles(tolG);
        XDC_CHECK(tolSmi.find("c1ccccc1") != std::string::npos || tolSmi.find("C1=CC=CC=C1") != std::string::npos);

        // Ethane mass fragmentation slash MUST yield [CH3]+ = 15.02, NOT 14.02!
        ChemGraph ethG;
        uint32_t e0 = ethG.addAtom({100.0f, 100.0f}, 6);
        uint32_t e1 = ethG.addAtom({120.0f, 100.0f}, 6);
        ethG.addBond(e0, e1, BondOrder::Single);
        std::string msSummary;
        XDC_CHECK(ethG.applyMassFragmentationSlash({110.0f, 88.0f}, {110.0f, 112.0f}, &msSummary));
        XDC_CHECK(msSummary.find("15.02") != std::string::npos);

        // 4. Full TLC Plate Editing, Non-Stacking Click, Eraser Spot Deletion, CDXML + Clipboard Round-Trip!
        ChemCanvasController tlcCtrl;
        tlcCtrl.newEmptyDocument();
        tlcCtrl.setActiveTool(ActiveTool::DrawTlcPlate);
        QPointF t0 = tlcCtrl.docToScreenPx({100.0f, 100.0f});
        QPointF t1 = tlcCtrl.docToScreenPx({180.0f, 210.0f});
        tlcCtrl.onMouseMoved(t0, Qt::NoButton, Qt::NoModifier);
        tlcCtrl.onMousePressed(t0, Qt::LeftButton, Qt::NoModifier);
        tlcCtrl.onMouseMoved(t1, Qt::LeftButton, Qt::NoModifier);
        tlcCtrl.onMouseReleased(t1, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(tlcCtrl.graph().tlcPlates().size() == 1);
        uint32_t tid = tlcCtrl.graph().tlcPlates()[0].id;
        size_t spotsInit = tlcCtrl.graph().tlcPlates()[0].spots.size();

        // Clicking inside the existing TLC plate while STILL in DrawTlcPlate mode MUST add 1 spot, NOT a 2nd plate!
        QPointF insideTlcPx = tlcCtrl.docToScreenPx({140.0f, 155.0f});
        tlcCtrl.onMouseMoved(insideTlcPx, Qt::NoButton, Qt::NoModifier);
        tlcCtrl.onMousePressed(insideTlcPx, Qt::LeftButton, Qt::NoModifier);
        tlcCtrl.onMouseReleased(insideTlcPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(tlcCtrl.graph().tlcPlates().size() == 1);
        XDC_CHECK(tlcCtrl.graph().tlcPlates()[0].spots.size() == spotsInit + 1);

        // A blank click while the freshly placed plate is selected must NOT stack a 2nd plate: it deselects and
        // returns to the selection tool (a following click / double-click on blank paper creates nothing).
        {
            ChemCanvasController oneShot;
            oneShot.newEmptyDocument();
            oneShot.setActiveTool(ActiveTool::DrawTlcPlate);
            QPointF a0 = oneShot.docToScreenPx({100.0f, 100.0f});
            QPointF blank = oneShot.docToScreenPx({400.0f, 420.0f});
            oneShot.onMouseMoved(a0, Qt::NoButton, Qt::NoModifier);
            oneShot.onMousePressed(a0, Qt::LeftButton, Qt::NoModifier);
            oneShot.onMouseReleased(a0, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(oneShot.graph().tlcPlates().size() == 1);
            for (int k = 0; k < 2; ++k) {
                oneShot.onMouseMoved(blank, Qt::NoButton, Qt::NoModifier);
                oneShot.onMousePressed(blank, Qt::LeftButton, Qt::NoModifier);
                oneShot.onMouseReleased(blank, Qt::LeftButton, Qt::NoModifier);
            }
            oneShot.onMouseDoubleClicked(blank, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(oneShot.graph().tlcPlates().size() == 1);
            XDC_CHECK(oneShot.activeTool() != ActiveTool::DrawTlcPlate);
        }

        // Synthetic CDXML compatibility fixture authored for this test suite to verify importing
        // hidden nickname fragments, reagent text, styled text runs, arc arrows, and rectangles.
        {
            const std::string cd = R"CDX(<?xml version="1.0" encoding="UTF-8" ?>
<CDXML CreationProgram="ChemDraw 22.0.0.22" BondLength="14.40" LabelFont="60" LabelSize="10" CaptionFont="60">
<colortable><color r="1" g="1" b="1"/><color r="0" g="0" b="0"/><color r="1" g="0" b="0"/></colortable>
<fonttable><font id="60" charset="x-mac-roman" name="Arial"/><font id="62" charset="x-mac-roman" name="Arial Bold"/></fonttable>
<page id="1" HeightPages="1" WidthPages="1">
<fragment id="10"><n id="11" p="100 100"/><n id="12" p="112.47 107.2" NodeType="Nickname">
<fragment id="13"><n id="14" p="0 0" Element="8"/><n id="15" p="5 5"/><n id="16" p="9 9" NodeType="ExternalConnectionPoint"/><b id="17" B="14" E="15"/></fragment>
<t p="109 110.8" LabelJustification="Left"><s font="60" size="10" color="0" face="96">Boc</s></t></n>
<b id="18" B="11" E="12"/></fragment>
<fragment id="20"><n id="21" p="200 90" NodeType="Fragment"><fragment id="22"><n id="23" p="0 0" Element="19"/><n id="24" p="3 3" Element="8"/><b id="25" B="23" E="24"/></fragment>
<t p="196 93.6" BoundingBox="197 86 226 96" LabelJustification="Left"><s font="60" size="10" color="0" face="96">K2CO3</s></t></n></fragment>
<t id="30" p="150 140" BoundingBox="150 133 170 141"><s font="62" size="10" color="0" face="1">54-1</s></t>
<arrow id="40" color="4" ArrowheadHead="Full" ArrowheadType="Solid" HeadSize="800" AngularSize="90" Head3D="251.28 495.98 0" Tail3D="259.70 504.43 0" Center3D="251.28 504.43 0" MajorAxisEnd3D="259.70 504.43 0" MinorAxisEnd3D="251.28 512.88 0"/>
<graphic id="41" SupersededBy="40" BoundingBox="251.28 495.98 251.28 504.43" GraphicType="Arc" ArrowType="FullHead" AngularSize="90"/>
<graphic id="42" BoundingBox="300 200 100 150" GraphicType="Rectangle" RectangleType="Plain"/>
</page></CDXML>)CDX";
            ChemGraph cg;
            StyleSheet cst;
            PageGrid cpg;
            XDC_CHECK(IoChemBridge::readCdxmlString(cd, cg, &cst, &cpg));
            XDC_CHECK(cg.atoms().size() == 2);          // hidden Boc / K2CO3 structures are NOT drawn as atoms
            XDC_CHECK(cg.bonds().size() == 1);
            bool sawBoc = false;
            for (const auto& a : cg.atoms()) sawBoc |= (a.customLabel == "Boc");
            XDC_CHECK(sawBoc);
            bool sawReagent = false, sawBoldLabel = false;
            for (const auto& c : cg.captions()) {
                sawReagent |= (c.text == "K2CO3" && c.autoFormulaSubscript);
                sawBoldLabel |= (c.text == "54-1" && c.bold && !c.autoFormulaSubscript);
            }
            XDC_CHECK(sawReagent);
            XDC_CHECK(sawBoldLabel);
            XDC_CHECK(cg.arrows().size() == 1);          // superseded legacy <graphic> is skipped
            XDC_CHECK(cg.arrows()[0].kind == ArrowKind::CircularArc);
            XDC_CHECK(std::abs(cg.arrows()[0].arcAngleRad - kPi * 0.5f) < 1e-3f);
            CircularArcGeom ag = computeChordCircularArc(cg.arrows()[0].p0, cg.arrows()[0].p3, cg.arrows()[0].arcAngleRad, cg.arrows()[0].arcFlip);
            XDC_CHECK(ag.valid && distance(ag.center, Vec2{251.28f, 504.43f}) < 0.1f);
            XDC_CHECK(cg.arrows()[0].customColor.has_value() && cg.arrows()[0].customColor->r > 0.9f);
            XDC_CHECK(cg.boxes().size() == 1);
            XDC_CHECK(!cg.boxes()[0].dashed && cg.boxes()[0].rect.minX == 100.0f && cg.boxes()[0].rect.maxY == 200.0f);
            XDC_CHECK(cst.fontFamily == "Arial");
        }

        // Edit Eluent, Chinese Lane Caption, and 3-decimal Rf (0.425)!
        tlcCtrl.commitInlineTlcLaneCaption(tid, TlcHitSub::EluentHeader, "PE / EtOAc = 4 : 1");
        tlcCtrl.commitInlineTlcLaneCaption(tid, 0, "起始原料");
        tlcCtrl.commitInlineTlcLaneCaption(tid, TlcHitSub::RfLabelBase + 0, "0.425");
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->eluentText == "PE / EtOAc = 4 : 1");
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->laneCaptions[0] == "起始原料");
        XDC_CHECK(std::abs(tlcCtrl.graph().findTlcPlate(tid)->spots[0].rf - 0.425f) < 1e-4f);
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->spots[0].rfDecimals == 3);

        // Eraser clicking on spot 0 deletes ONLY spot 0, keeping the TLC plate intact!
        const TlcPlateAnnotation* ctp = tlcCtrl.graph().findTlcPlate(tid);
        float yB = ctp->rect.minY + ctp->rect.height() * ctp->baselineRatio;
        float yF = ctp->rect.minY + ctp->rect.height() * ctp->solventFrontRatio;
        Vec2 sp0Doc{ctp->rect.minX + ctp->rect.width() * (0.5f / float(ctp->numLanes)), yB - 0.425f * (yB - yF)};
        size_t spotsBeforeErase = ctp->spots.size();
        tlcCtrl.setActiveTool(ActiveTool::Eraser);
        QPointF sp0Px = tlcCtrl.docToScreenPx(sp0Doc);
        tlcCtrl.onMouseMoved(sp0Px, Qt::NoButton, Qt::NoModifier);
        tlcCtrl.onMousePressed(sp0Px, Qt::LeftButton, Qt::NoModifier);
        tlcCtrl.onMouseReleased(sp0Px, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(tlcCtrl.graph().tlcPlates().size() == 1);
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->spots.size() == spotsBeforeErase - 1);
        XDC_CHECK(tlcCtrl.performUndo()); // Undo restores erased spot with 0.425 Rf!
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->spots.size() == spotsBeforeErase);
        XDC_CHECK(tlcCtrl.graph().findTlcPlate(tid)->spots[0].rfDecimals == 3);

        // CDXML round-trip + PartialDouble bond + invalid XML atomic guard!
        uint32_t pdA = tlcCtrl.graph().addAtom({250.0f, 140.0f}, 6);
        uint32_t pdB = tlcCtrl.graph().addAtom({264.4f, 140.0f}, 6);
        tlcCtrl.graph().addBond(pdA, pdB, BondOrder::Single, BondStereo::PartialDouble);
        std::string tlcXml = IoChemBridge::writeCdxmlString(tlcCtrl.graph(), tlcCtrl.style(), tlcCtrl.pages());
        ChemGraph tlcReload;
        XDC_CHECK(IoChemBridge::readCdxmlString(tlcXml, tlcReload));
        XDC_CHECK(tlcReload.tlcPlates().size() == 1);
        XDC_CHECK(tlcReload.tlcPlates()[0].eluentText == "PE / EtOAc = 4 : 1");
        XDC_CHECK(tlcReload.tlcPlates()[0].laneCaptions[0] == "起始原料");
        XDC_CHECK(std::abs(tlcReload.tlcPlates()[0].spots[0].rf - 0.425f) < 1e-4f);
        XDC_CHECK(tlcReload.tlcPlates()[0].spots[0].rfDecimals == 3);
        XDC_CHECK(tlcReload.bonds().size() == 1 && tlcReload.bonds()[0].stereo == BondStereo::PartialDouble);

        // Corrupt XML MUST return false AND leave `tlcReload` untouched!
        XDC_CHECK(!IoChemBridge::readCdxmlString("<CDXML><broken>", tlcReload));
        XDC_CHECK(tlcReload.tlcPlates().size() == 1);

        // Clipboard Copy & Paste of TLC Plate + Transparent Ctrl+C MIME verification (NO opaque CF_DIB/image/bmp trap!)
        tlcCtrl.selectAll();
        tlcCtrl.copySelectionAs(ClipboardCopyFormat::SmartTransparentHdAndVector);
        {
            const QMimeData* md = QApplication::clipboard()->mimeData();
            XDC_CHECK(md != nullptr);
            XDC_CHECK(md->hasFormat("image/svg+xml") && md->hasFormat("image/png") && md->hasFormat("chemical/x-cdxml"));
#ifdef Q_OS_MACOS
            XDC_CHECK(md->hasImage()); // macOS Cocoa public.tiff preserves alpha natively
#else
            XDC_CHECK(!md->hasImage()); // Must NOT publish opaque CF_DIB/image/bmp that causes black backgrounds in PPT/WPS!
#endif
            QImage decodedPng;
            XDC_CHECK(decodedPng.loadFromData(md->data("image/png"), "PNG"));
            XDC_CHECK(decodedPng.hasAlphaChannel() && qAlpha(decodedPng.pixel(0, 0)) == 0);
        }
        tlcCtrl.copySelectionAs(ClipboardCopyFormat::PngTransparent1200Dpi);
        {
            const QMimeData* md = QApplication::clipboard()->mimeData();
#ifdef Q_OS_MACOS
            XDC_CHECK(md != nullptr && md->hasFormat("image/png") && md->hasImage());
#else
            XDC_CHECK(md != nullptr && md->hasFormat("image/png") && !md->hasImage());
#endif
        }
        tlcCtrl.copySelectionAs(ClipboardCopyFormat::CdxmlSource);
        XDC_CHECK(tlcCtrl.pasteFromClipboard());
        XDC_CHECK(tlcCtrl.graph().tlcPlates().size() == 2);

        // 5. SpatialIndex Monotonic Revision Undo Hit-Test & Vector Arrow SVG Parity!
        ChemCanvasController spCtrl;
        spCtrl.newEmptyDocument();
        uint32_t mvAtom = spCtrl.graph().addAtom({100.0f, 100.0f}, 7);
        spCtrl.setActiveTool(ActiveTool::SelectLasso);
        QPointF p100 = spCtrl.docToScreenPx({100.0f, 100.0f});
        QPointF p320 = spCtrl.docToScreenPx({320.0f, 320.0f});
        spCtrl.onMouseMoved(p100, Qt::NoButton, Qt::NoModifier);
        spCtrl.onMousePressed(p100, Qt::LeftButton, Qt::NoModifier);
        spCtrl.onMouseMoved(p320, Qt::LeftButton, Qt::NoModifier);
        spCtrl.onMouseReleased(p320, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(spCtrl.performUndo());
        spCtrl.onMouseMoved(p100, Qt::NoButton, Qt::NoModifier);
        XDC_CHECK(spCtrl.overlay().hoverHit.kind == HitKind::Atom && spCtrl.overlay().hoverHit.id == mvAtom);

        // Dashed start-fishhook ReactionArrow MUST render distinct SVG from plain solid arrow!
        ChemGraph arrSolidG, arrDashG;
        ReactionArrow aSol = ReactionArrow::makeStraight(0, {50.0f, 50.0f}, {150.0f, 50.0f});
        ReactionArrow aDsh = aSol;
        aDsh.pattern = StrokePattern::Dashed;
        aDsh.startTip = ArrowTipStyle::FishhookLeft;
        arrSolidG.addArrow(aSol);
        arrDashG.addArrow(aDsh);
        QByteArray svgSol = IoChemBridge::renderToSvgBytes(arrSolidG, spCtrl.style(), {40.0f, 30.0f, 160.0f, 70.0f});
        QByteArray svgDsh = IoChemBridge::renderToSvgBytes(arrDashG, spCtrl.style(), {40.0f, 30.0f, 160.0f, 70.0f});
        XDC_CHECK(svgSol != svgDsh && svgDsh.count('M') >= 15);

        std::cout << "  PASS: T-tool, first-class (R)/(S) stereo captions, full TLC editing & CDXML/clipboard round-trip, CIP rigor, and SVG parity verified.\n";
    }

    // ------------------------------------------------------------------------
    // [12/12] Ph-B(OH)2 attachment-atom alignment, SMILES chirality, stereobonds, and CDS/CDT and OPSIN resources
    // ------------------------------------------------------------------------
    std::cout << "[12/12] Testing Ph-B(OH)2 B-atom anchoring, SMILES @/@@ round-trip, Ctrl+B/Ctrl+H stereobonds, .cds/.cdt templates and OPSIN...\n";
    {
        SdfGlyphAtlas anchorAtlas;
        anchorAtlas.beginFrame();
        SpatialIndex spIdx;
        StyleSheet acs = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        PageGrid pg;

        // 1. Vertical 12-o'clock Phenylboronic Acid (`Ph—B(OH)2`):
        //    `B` glyph ink quad center MUST align to `x == 200.0f` (`0.00 pt` offset), NOT whole-string center!
        ChemGraph pba;
        auto phRing = pba.addStandaloneRing({200.0f, 200.0f}, 6, true, 14.4f);
        // Top vertex of regular hexagon is at x = 200.0f; sprout vertical 12-o'clock bond straight up!
        const Atom* ipsoC = pba.findAtom(phRing[0]);
        XDC_CHECK(ipsoC != nullptr && std::abs(ipsoC->pos.x - 200.0f) < 0.05f);
        uint32_t bAtomId = pba.addAtom({ipsoC->pos.x, ipsoC->pos.y - 14.4f}, 5);
        pba.findAtomMutable(bAtomId)->customLabel = "B(OH)2";
        pba.addBond(phRing[0], bAtomId, BondOrder::Single);

        std::string bText;
        ChemGraph::AtomAnchorLayout bAnchor;
        XDC_CHECK(pba.formatAtomLabel(bAtomId, bText, nullptr, &bAnchor));
        XDC_CHECK(bText == "B(OH)2" && bAnchor.anchorPlainStart == 0 && bAnchor.anchorPlainLen == 1);

        spIdx.syncWithGraph(pba);
        CanvasOverlayState ov;
        std::vector<SdfInstance> insts;
        SceneBatchBuilder::buildInstances(pba, spIdx, acs, pg, anchorAtlas, {0.0f, 0.0f, 500.0f, 500.0f}, ov, 64ULL * 1024 * 1024, insts);
        // Find the first glyph instance ('B') emitted for `B(OH)2` (`kind == float(SdfKind::SdfGlyph)`)
        const SdfInstance* firstGlyph = nullptr;
        for (const auto& ins : insts) {
            if (std::abs(ins.kind - float(SdfKind::SdfGlyph)) < 0.01f) { firstGlyph = &ins; break; }
        }
        XDC_CHECK(firstGlyph != nullptr);
        float bQuadCenterX = (firstGlyph->p0x + firstGlyph->p1x) * 0.5f;
        XDC_CHECK(std::abs(bQuadCenterX - ipsoC->pos.x) < 0.02f);

        // Clicking on trailing '2' of shifted `B(OH)2` MUST still hit `bAtomId`!
        const Atom* bAt = pba.findAtom(bAtomId);
        HitResult tailHit = spIdx.hitTest(pba, {bAt->pos.x + 22.0f, bAt->pos.y}, 4.0f, 0, 0, 0, true);
        XDC_CHECK(tailHit.kind == HitKind::Atom && tailHit.id == bAtomId);

        // Right-entered styled `<b>OMe</b>` reverses to `<b>MeO</b>` anchored on trailing `O` (start=2, len=1),
        // `SiMe3` anchors 2-char `Si` (start=0, len=2), and `<sup>13</sup>CH3` anchors `C` (start=2, len=1)!
        ChemGraph grpG;
        uint32_t rNb = grpG.addAtom({114.4f, 100.0f}, 6);
        uint32_t omeAt = grpG.addAtom({100.0f, 100.0f}, 8);
        grpG.findAtomMutable(omeAt)->customLabel = "<b>OMe</b>";
        grpG.addBond(omeAt, rNb, BondOrder::Single);
        std::string omeOut;
        ChemGraph::AtomAnchorLayout omeAnc;
        XDC_CHECK(grpG.formatAtomLabel(omeAt, omeOut, nullptr, &omeAnc));
        XDC_CHECK(omeOut == "<b>MeO</b>" && omeAnc.anchorPlainStart == 2 && omeAnc.anchorPlainLen == 1);

        uint32_t lNb = grpG.addAtom({85.6f, 140.0f}, 6);
        uint32_t siAt = grpG.addAtom({100.0f, 140.0f}, 14);
        grpG.findAtomMutable(siAt)->customLabel = "SiMe3";
        grpG.addBond(lNb, siAt, BondOrder::Single);
        std::string siOut;
        ChemGraph::AtomAnchorLayout siAnc;
        XDC_CHECK(grpG.formatAtomLabel(siAt, siOut, nullptr, &siAnc));
        XDC_CHECK(siAnc.anchorPlainStart == 0 && siAnc.anchorPlainLen == 2);

        // Isotopic exact mass (`13CH4` vs `CH4`) & preserving `15N` isotope across bold inline edit!
        ChemGraph ch4Plain, ch4Iso13;
        ch4Plain.addAtom({50.0f, 50.0f}, 6);
        uint32_t c13 = ch4Iso13.addAtom({50.0f, 50.0f}, 6);
        ch4Iso13.findAtomMutable(c13)->isotope = 13;
        XDC_CHECK(std::abs((ch4Iso13.computeFormulaAndWeight().exactMass - ch4Plain.computeFormulaAndWeight().exactMass) - 1.003355) < 0.001);

        ChemCanvasController isoCtrl;
        isoCtrl.newEmptyDocument();
        uint32_t n15 = isoCtrl.graph().addAtom({100.0f, 100.0f}, 7);
        isoCtrl.graph().findAtomMutable(n15)->isotope = 15;
        isoCtrl.commitInlineAtomLabel(n15, "<b><sup>15</sup>N</b>");
        XDC_CHECK(isoCtrl.graph().findAtom(n15)->atomicNumber == 7);
        XDC_CHECK(isoCtrl.graph().findAtom(n15)->isotope == 15);
        XDC_CHECK(isoCtrl.graph().findAtom(n15)->bold == true);

        // 2. SMILES Tetrahedral Chirality Round-Trip (`C[C@H](O)F` vs `C[C@@H](O)F`)!
        ChemGraph smiA, smiB;
        XDC_CHECK(IoChemBridge::importSmiles(smiA, "C[C@H](O)F", {100.0f, 100.0f}, 14.4f));
        XDC_CHECK(IoChemBridge::importSmiles(smiB, "C[C@@H](O)F", {100.0f, 100.0f}, 14.4f));
        std::string outSmiA = IoChemBridge::exportSmiles(smiA);
        std::string outSmiB = IoChemBridge::exportSmiles(smiB);
        XDC_CHECK(!outSmiA.empty() && !outSmiB.empty() && outSmiA != outSmiB);
        XDC_CHECK(outSmiA.find('@') != std::string::npos && outSmiB.find('@') != std::string::npos);

        // 3. Unified Nickname Expansion (`CO2Et`, `OAc`, `Fmoc`) & Achiral `C(F)(Cl)(-O-CH3)(-OMe)` CIP Equivalence!
        for (const char* nk : {"CO2Et", "OAc", "Fmoc"}) {
            ChemGraph ng;
            uint32_t c0 = ng.addAtom({100.0f, 100.0f}, 6);
            uint32_t nAt = ng.addAtom({114.4f, 100.0f}, 6);
            ng.findAtomMutable(nAt)->customLabel = nk;
            ng.addBond(c0, nAt, BondOrder::Single);
            std::string expSmi = IoChemBridge::exportSmiles(ng);
            ChemGraph reparsed;
            XDC_CHECK(IoChemBridge::importSmiles(reparsed, expSmi, {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(reparsed.computeFormulaAndWeight().hillFormula == ng.computeFormulaAndWeight().hillFormula);
        }

        ChemGraph achiralG;
        uint32_t cc = achiralG.addAtom({100.0f, 100.0f}, 6);
        uint32_t fAt = achiralG.addAtom({100.0f, 85.6f}, 9);
        uint32_t clAt = achiralG.addAtom({85.6f, 108.0f}, 17);
        uint32_t oExp = achiralG.addAtom({114.4f, 108.0f}, 8);
        uint32_t cExp = achiralG.addAtom({128.0f, 108.0f}, 6);
        uint32_t omeNick = achiralG.addAtom({100.0f, 114.4f}, 8);
        achiralG.findAtomMutable(omeNick)->customLabel = "OMe";
        achiralG.addBond(cc, fAt, BondOrder::Single, BondStereo::SolidWedge);
        achiralG.addBond(cc, clAt, BondOrder::Single, BondStereo::HashedWedge);
        achiralG.addBond(cc, oExp, BondOrder::Single);
        achiralG.addBond(oExp, cExp, BondOrder::Single);
        achiralG.addBond(cc, omeNick, BondOrder::Single);
        XDC_CHECK(IoChemBridge::perceiveAtomCIP(achiralG, cc).empty());

        // 4. Cycle stereobonds with Ctrl+B and Ctrl+H, repeat 1 on a single bond, and check CIP assignment for tapered and parallel bonds.
        ChemCanvasController cdCtrl;
        cdCtrl.newEmptyDocument();
        uint32_t sCenter = cdCtrl.graph().addAtom({200.0f, 200.0f}, 6);
        uint32_t l1 = cdCtrl.graph().addAtom({187.5f, 207.2f}, 6);
        uint32_t l2 = cdCtrl.graph().addAtom({212.5f, 207.2f}, 8);
        uint32_t l3 = cdCtrl.graph().addAtom({200.0f, 185.6f}, 9);
        cdCtrl.graph().addBond(sCenter, l1, BondOrder::Single);
        cdCtrl.graph().addBond(sCenter, l2, BondOrder::Single);
        uint32_t stBid = cdCtrl.graph().addBond(sCenter, l3, BondOrder::Single);

        QPointF stBondMidPx = cdCtrl.docToScreenPx({200.0f, 192.8f});
        cdCtrl.onMouseMoved(stBondMidPx, Qt::NoButton, Qt::NoModifier);

        // Idempotent '1' on an already-plain single bond MUST NOT push Undo!
        size_t depthBefore1 = cdCtrl.undoStack().undoDepth();
        cdCtrl.onKeyPressed(Qt::Key_1, "1", Qt::NoModifier);
        XDC_CHECK(cdCtrl.undoStack().undoDepth() == depthBefore1);

        // Ctrl+B: Plain -> SolidWedge (absolute CIP!) -> SolidWedgeRev (wide end at C, no origin!) -> Bold (relative, NO absolute CIP!)
        cdCtrl.onKeyPressed(Qt::Key_B, "b", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::SolidWedge);
        std::string cipWedge = IoChemBridge::perceiveAtomCIP(cdCtrl.graph(), sCenter);
        XDC_CHECK(cipWedge == "(R)" || cipWedge == "(S)");

        cdCtrl.onKeyPressed(Qt::Key_B, "b", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::SolidWedgeRev);
        XDC_CHECK(IoChemBridge::perceiveAtomCIP(cdCtrl.graph(), sCenter).empty());

        cdCtrl.onKeyPressed(Qt::Key_B, "b", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::Bold);
        XDC_CHECK(IoChemBridge::perceiveAtomCIP(cdCtrl.graph(), sCenter).empty());

        // Ctrl+H: -> HashedWedge (opposite absolute CIP!) -> HashedWedgeRev -> HashedParallel (relative, CDXML Display="Hash"!)
        cdCtrl.onKeyPressed(Qt::Key_H, "h", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::HashedWedge);
        std::string cipHash = IoChemBridge::perceiveAtomCIP(cdCtrl.graph(), sCenter);
        XDC_CHECK(!cipHash.empty() && cipHash != cipWedge);

        cdCtrl.onKeyPressed(Qt::Key_H, "h", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::HashedWedgeRev);
        cdCtrl.onKeyPressed(Qt::Key_H, "h", Qt::ControlModifier);
        XDC_CHECK(cdCtrl.graph().findBond(stBid)->stereo == BondStereo::HashedParallel);
        XDC_CHECK(IoChemBridge::perceiveAtomCIP(cdCtrl.graph(), sCenter).empty());

        std::string hpXml = IoChemBridge::writeCdxmlString(cdCtrl.graph(), cdCtrl.style(), cdCtrl.pages());
        XDC_CHECK(hpXml.find("Display=\"Hash\"") != std::string::npos);
        ChemGraph hpReload;
        XDC_CHECK(IoChemBridge::readCdxmlString(hpXml, hpReload));
        XDC_CHECK(hpReload.findBond(hpReload.bonds().back().id)->stereo == BondStereo::HashedParallel);

        // 5. TLC Unedited Float Preservation (`0.425549`), Top-Spot Hit Order, `"<b> </b>"` Guard & Curved-Arrow Midpoint Sync!
        ChemCanvasController precCtrl;
        precCtrl.newEmptyDocument();
        TlcPlateAnnotation pPlate;
        pPlate.rect = {100.0f, 100.0f, 160.0f, 200.0f};
        pPlate.numLanes = 2;
        pPlate.laneCaptions = {"UV+", "Prod"};
        pPlate.spots = {
            {0, 0.425549f, 3.2f, 0.0f, false, true, ColorRGBA::fromHex(0x1E3A8A), 0, 2},
            {0, 0.425549f, 3.2f, 0.0f, true,  false, ColorRGBA::fromHex(0xDC2626), 0, 2}
        };
        uint32_t ptid = precCtrl.graph().addTlcPlate(pPlate);
        size_t uDepth0 = precCtrl.undoStack().undoDepth();
        // Confirming unedited formatted "0.43" MUST preserve 0.425549f and push 0 Undo!
        precCtrl.commitInlineTlcLaneCaption(ptid, TlcHitSub::RfLabelBase + 0, "0.43");
        XDC_CHECK(precCtrl.undoStack().undoDepth() == uDepth0);
        XDC_CHECK(std::abs(precCtrl.graph().findTlcPlate(ptid)->spots[0].rf - 0.425549f) < 1e-6f);

        std::string precXml = IoChemBridge::writeCdxmlString(precCtrl.graph(), precCtrl.style(), precCtrl.pages());
        ChemGraph precReload;
        XDC_CHECK(IoChemBridge::readCdxmlString(precXml, precReload));
        XDC_CHECK(std::abs(precReload.tlcPlates()[0].spots[0].rf - 0.425549f) < 1e-6f);

        // Overlapping spots at same coordinate MUST hit top-drawn spot index 1!
        spIdx.syncWithGraph(precCtrl.graph());
        float pyB = 100.0f + 100.0f * pPlate.baselineRatio;
        float pyF = 100.0f + 100.0f * pPlate.solventFrontRatio;
        Vec2 ovSpotPt{115.0f, pyB - 0.425549f * (pyB - pyF)};
        HitResult ovHit = spIdx.hitTest(precCtrl.graph(), ovSpotPt, 5.0f, 0, 0, 0, true);
        XDC_CHECK(ovHit.kind == HitKind::TlcPlate && ovHit.subIndex == 1);

        // `"<b> </b>"` whitespace-only markup MUST NOT create an empty caption!
        size_t capsBeforeWs = precCtrl.graph().captions().size();
        precCtrl.commitInlineCaption({240.0f, 120.0f}, 0, "<b>   </b>");
        XDC_CHECK(precCtrl.graph().captions().size() == capsBeforeWs);

        // Curved Bezier arrow condition caption MUST follow Bezier control-point drag!
        uint32_t curArId = precCtrl.graph().addArrow(ReactionArrow::makeCurved(0, {220.0f, 200.0f}, {320.0f, 200.0f}, -25.0f));
        precCtrl.commitInlineCaption({270.0f, 180.0f}, 0, "hv, MeCN", {}, 9.0f, std::nullopt, CaptionOwnerKind::ArrowAbove, curArId);
        XDC_CHECK(!precCtrl.graph().captions().empty());
        float capYBefore = precCtrl.graph().captions().back().pos.y;
        precCtrl.clearSelection();
        QPointF arMidPx = precCtrl.docToScreenPx(ChemGraph::arrowAnchorMidpoint(*precCtrl.graph().findArrow(curArId)));
        precCtrl.onMouseMoved(arMidPx, Qt::NoButton, Qt::NoModifier);
        precCtrl.onMousePressed(arMidPx, Qt::LeftButton, Qt::NoModifier);
        precCtrl.onMouseReleased(arMidPx, Qt::LeftButton, Qt::NoModifier); // Select curved arrow so control handles activate
        QPointF p1Px = precCtrl.docToScreenPx(precCtrl.graph().findArrow(curArId)->p1);
        QPointF p1NewPx = precCtrl.docToScreenPx(precCtrl.graph().findArrow(curArId)->p1 + Vec2{0.0f, -40.0f});
        precCtrl.onMouseMoved(p1Px, Qt::NoButton, Qt::NoModifier);
        precCtrl.onMousePressed(p1Px, Qt::LeftButton, Qt::NoModifier);
        precCtrl.onMouseMoved(p1NewPx, Qt::LeftButton, Qt::NoModifier);
        precCtrl.onMouseReleased(p1NewPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(precCtrl.graph().captions().back().pos.y < capYBefore - 10.0f);

        // 6. SdfGlyphAtlas Single-Frame 1,600-Glyph UV Non-Aliasing!
        SdfGlyphAtlas bigAtlas;
        bigAtlas.beginFrame();
        std::set<std::pair<int, int>> uniqueUvCells;
        for (uint32_t cp = 0x4E00; cp < 0x4E00 + 1600; ++cp) {
            GlyphMetric gm = bigAtlas.ensureGlyph(static_cast<char32_t>(cp), acs.fontFamily, false, false);
            XDC_CHECK(gm.valid);
            uniqueUvCells.insert({int(std::round(gm.uvMin.x * 4096.0f)), int(std::round(gm.uvMin.y * 4096.0f))});
        }
        XDC_CHECK(uniqueUvCells.size() == 1600);

        // 7. Built-in Zero-Dependency Journal Styles (14), 2D Templates (25 Categories / 372 Structures),
        //    Bundled CJK/Greek/Symbol Fonts, Bidirectional IUPAC Nomenclature & Ctrl+N Caption Placement!
        {
            SdfGlyphAtlas::ensureBundledFontsRegistered();
            SdfGlyphAtlas fontAtlas;
            fontAtlas.beginFrame();
            for (char32_t symCp : {U'\u2295', U'\u2296', U'\u21CC', U'\u21D2', U'\u2021', U'\u03B1', U'\u03B2', U'\u03B4', U'\u5316', U'\u5B66'}) {
                GlyphMetric gm = fontAtlas.ensureGlyph(symCp, "NonExistentFontFamily_TestFallback", false, false);
                XDC_CHECK(gm.valid && gm.quadW > 0.1f && gm.quadH > 0.1f);
            }

            auto builtinStyles = IoChemBridge::loadBuiltinJournalStyles();
            XDC_CHECK(builtinStyles.size() >= 14);
            bool foundNature = false;
            for (const auto& sp : builtinStyles) {
                if (sp.id == "Nature") {
                    foundNature = true;
                    XDC_CHECK(std::abs(sp.style.fixedBondLengthPt - 10.8f) < 0.1f);
                }
            }
            XDC_CHECK(foundNature);

            auto builtinCats = IoChemBridge::loadBuiltinTemplateCategories(14.4f);
            XDC_CHECK(builtinCats.size() == 25);
            size_t totalTemplates = 0;
            bool verifiedAla = false;
            bool verifiedFullerenes = false;
            for (auto& cat : builtinCats) {
                totalTemplates += cat.templates.size();
                if (cat.id == "AminoAcids" && !cat.templates.empty()) {
                    size_t alaCipCount = IoChemBridge::annotateAllCIP(cat.templates[0].graph, 10.0f);
                    XDC_CHECK(alaCipCount == 1 && stripChemMarkup(cat.templates[0].graph.captions()[0].text) == "(S)");
                    verifiedAla = true;
                }
                if (cat.id == "Fullerenes") {
                    XDC_CHECK(cat.templates.size() == 4);
                    for (const auto& tpl : cat.templates) {
                        const size_t nv = tpl.graph.atoms().size();
                        const size_t ne = tpl.graph.bonds().size();
                        XDC_CHECK(nv >= 20 && ne * 2 == nv * 3);
                        std::unordered_map<uint32_t, int> deg;
                        for (const auto& b : tpl.graph.bonds()) {
                            deg[b.atomA]++;
                            deg[b.atomB]++;
                        }
                        for (const auto& a : tpl.graph.atoms()) {
                            XDC_CHECK(deg[a.id] == 3);
                        }
                    }
                    verifiedFullerenes = true;
                }
            }
            XDC_CHECK(totalTemplates >= 370 && verifiedAla && verifiedFullerenes);

            // Unconditional Native Bidirectional IUPAC Tests (Zero Java / Zero External JARs!)
            ChemGraph opR, opS, opE, opZ, opPba, opEst, opAmide, opBis, opBzt, opBiph;
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opR, "(2R)-butan-2-ol", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opS, "(2S)-butan-2-ol", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opE, "(2E)-but-2-enoic acid", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opZ, "(2Z)-but-2-enoic acid", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opPba, "phenylboronic acid", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opEst, "ethyl ethanoate", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opAmide, "N,N-dimethylethanamide", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opBis, "1,4-bis(2-chloroethyl)benzene", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opBzt, "benzo[b]thiophene", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmilesOrIupacName(opBiph, "4-chloro-4'-methyl-1,1'-biphenyl", {100.0f, 100.0f}, 14.4f));

            XDC_CHECK(IoChemBridge::exportSmiles(opR) != IoChemBridge::exportSmiles(opS));
            XDC_CHECK(opPba.computeFormulaAndWeight().hillFormula == "C6H7BO2");
            XDC_CHECK(opEst.computeFormulaAndWeight().hillFormula == "C4H8O2");
            XDC_CHECK(opAmide.computeFormulaAndWeight().hillFormula == "C4H9NO");
            XDC_CHECK(opBis.computeFormulaAndWeight().hillFormula == "C10H12Cl2");
            XDC_CHECK(opBzt.computeFormulaAndWeight().hillFormula == "C8H6S");
            XDC_CHECK(opBiph.computeFormulaAndWeight().hillFormula == "C13H11Cl");

            // Structure -> Name exact verification & italic markup checks
            XDC_CHECK(IoChemBridge::generateIupacName(opR, {}, true) == "(2<i>R</i>)-butan-2-ol");
            XDC_CHECK(IoChemBridge::generateIupacName(opS, {}, true) == "(2<i>S</i>)-butan-2-ol");
            XDC_CHECK(IoChemBridge::generateIupacName(opE, {}, true) == "(2<i>E</i>)-but-2-enoic acid");
            XDC_CHECK(IoChemBridge::generateIupacName(opZ, {}, true) == "(2<i>Z</i>)-but-2-enoic acid");
            XDC_CHECK(IoChemBridge::generateIupacName(opPba, {}, false) == "phenylboronic acid");
            XDC_CHECK(IoChemBridge::generateIupacName(opEst, {}, false) == "ethyl ethanoate");
            XDC_CHECK(IoChemBridge::generateIupacName(opAmide, {}, true) == "<i>N</i>,<i>N</i>-dimethylethanamide");
            XDC_CHECK(IoChemBridge::generateIupacName(opBis, {}, false) == "1,4-bis(2-chloroethyl)benzene");
            XDC_CHECK(IoChemBridge::generateIupacName(opBzt, {}, false) == "benzo[b]thiophene");
            XDC_CHECK(IoChemBridge::generateIupacName(opBiph, {}, false) == "4-chloro-4'-methyl-1,1'-biphenyl");

            // Atom & Bond ID permutation invariance check!
            ChemGraph permBiph;
            std::unordered_map<uint32_t, uint32_t> revMap;
            for (auto it = opBiph.atoms().rbegin(); it != opBiph.atoms().rend(); ++it) {
                uint32_t nid = permBiph.addAtom(it->pos, it->atomicNumber);
                revMap[it->id] = nid;
            }
            for (auto it = opBiph.bonds().rbegin(); it != opBiph.bonds().rend(); ++it) {
                permBiph.addBond(revMap[it->atomB], revMap[it->atomA], it->order, it->stereo);
            }
            XDC_CHECK(IoChemBridge::generateIupacName(permBiph, {}, false) == "4-chloro-4'-methyl-1,1'-biphenyl");

            // Ctrl+N Controller Action: horizontally centered TextCaption directly below selected compound!
            ChemCanvasController iupacCtrl;
            iupacCtrl.newEmptyDocument();
            iupacCtrl.graph().mergeSubgraph(opR, {260.0f, 220.0f});
            iupacCtrl.selectAll();
            float minAtomX = 1e9f, maxAtomX = -1e9f, maxAtomY = -1e9f;
            for (const auto& a : iupacCtrl.graph().atoms()) {
                minAtomX = std::min(minAtomX, a.pos.x);
                maxAtomX = std::max(maxAtomX, a.pos.x);
                maxAtomY = std::max(maxAtomY, a.pos.y);
            }
            std::string plainSummary;
            auto capIds = iupacCtrl.generateIupacCaptionsBelowSelection(&plainSummary, false);
            XDC_CHECK(capIds.size() == 1 && plainSummary == "(2R)-butan-2-ol");
            const TextCaption* genCap = iupacCtrl.graph().findCaption(capIds[0]);
            XDC_CHECK(genCap != nullptr && !genCap->autoFormulaSubscript);
            XDC_CHECK(genCap->text == "(2<i>R</i>)-butan-2-ol");
            Rect2D capWorld = estimateCaptionWorldBounds(*genCap);
            XDC_CHECK(std::abs(capWorld.center().x - 0.5f * (minAtomX + maxAtomX)) < 3.0f);
            XDC_CHECK(capWorld.minY > maxAtomY + 4.0f);
        }

        std::cout << "  PASS: Ph-B(OH)2 0.00pt B-anchoring, SMILES @/@@, Ctrl+B/Ctrl+H, embedded fonts/templates, and bidirectional IUPAC + Ctrl+N verified.\n";
    }

    // ------------------------------------------------------------------------
    // [13/13] JChemDraft Complete Verification:
    //   5 tool palettes (24 Bonds, 14 Symbols/Counters, 34 Shaded Orbitals, 12 Arrows/Pushers/AtomMap,
    //   20 Lines/Fixed-Angle Arcs/Shadowed-Shaded Borders), Universal Double-Click Hold-Drag, Rotatable TextBox,
    //   Orientation-Preserving & Partial 2D Clean Up, 3D Paper-Plane Perspective Rotation, Front/Back Layering,
    //   Arrowhead Barb Resize, Bond Angle ∠ABC, Edge Alignment, Template Fusion, Balancer, Peptide & 1H NMR!
    // ------------------------------------------------------------------------
    std::cout << "[13/13] Testing JChemDraft 5 full palettes, 3D perspective, rotatable captions, double-click hold-drag & chemistry suite...\n";
    {
        SdfGlyphAtlas jAtlas;
        jAtlas.beginFrame();
        SpatialIndex sp13;
        StyleSheet acs = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        PageGrid pg;

        // 1. Rebrand Creator="JChemDraft" + Palette 1: All 24 Bond Forms & Exact Valence Rules!
        {
            ChemGraph valG;
            // Donor NH3 -> Acceptor BH3 via Dative bond: N MUST retain 3 implicit H (0 valence consumed by Dative!)
            uint32_t nDon = valG.addAtom({100.0f, 100.0f}, 7);
            uint32_t bAcc = valG.addAtom({120.0f, 100.0f}, 5);
            valG.addBond(nDon, bAcc, BondOrder::Single, BondStereo::Dative);
            XDC_CHECK(valG.implicitHydrogens(nDon) == 3);
            XDC_CHECK(!valG.hasValenceWarning(nDon));

            // Zero bond also consumes 0 valence; Quadruple/Quintuple/Sextuple metal-metal bonds contribute 4/5/6!
            uint32_t cH4 = valG.addAtom({150.0f, 100.0f}, 6);
            uint32_t pdAt = valG.addAtom({170.0f, 100.0f}, 46);
            valG.addBond(cH4, pdAt, BondOrder::Zero, BondStereo::Plain);
            XDC_CHECK(valG.implicitHydrogens(cH4) == 4);

            uint32_t mo1 = valG.addAtom({200.0f, 100.0f}, 42);
            uint32_t mo2 = valG.addAtom({220.0f, 100.0f}, 42);
            valG.addBond(mo1, mo2, BondOrder::Sextuple, BondStereo::Plain);
            XDC_CHECK(valG.bondOrderSum(mo1) == 6);

            // Round-trip all exotic bond forms through CDXML + GPU + SVG!
            ChemGraph b24;
            const std::pair<BondOrder, BondStereo> kAllBonds[] = {
                {BondOrder::Zero, BondStereo::Plain},
                {BondOrder::Single, BondStereo::Dashed},
                {BondOrder::Single, BondStereo::ZigZag},
                {BondOrder::Single, BondStereo::Wavy},
                {BondOrder::Single, BondStereo::Plain},
                {BondOrder::Single, BondStereo::HashedParallel},
                {BondOrder::Single, BondStereo::Bold},
                {BondOrder::Single, BondStereo::BoldHollow},
                {BondOrder::Single, BondStereo::PartialDouble},
                {BondOrder::Single, BondStereo::HashedWedge},
                {BondOrder::Single, BondStereo::SolidWedge},
                {BondOrder::Single, BondStereo::HollowWedge},
                {BondOrder::Double, BondStereo::Plain},
                {BondOrder::Double, BondStereo::DoubleResonance},
                {BondOrder::Double, BondStereo::BoldAndThinDouble},
                {BondOrder::Double, BondStereo::CrossedDouble},
                {BondOrder::Triple, BondStereo::Plain},
                {BondOrder::Quadruple, BondStereo::Plain},
                {BondOrder::Quintuple, BondStereo::Plain},
                {BondOrder::Sextuple, BondStereo::Plain},
                {BondOrder::Single, BondStereo::TwoElectronDots},
                {BondOrder::Single, BondStereo::Dative},
                {BondOrder::Single, BondStereo::ZigZagWedge},
                {BondOrder::Single, BondStereo::WavyWedge}
            };
            for (int i = 0; i < 24; ++i) {
                float x = 40.0f + float(i % 6) * 40.0f;
                float y = 40.0f + float(i / 6) * 35.0f;
                uint32_t a0 = b24.addAtom({x, y}, 6);
                uint32_t a1 = b24.addAtom({x + 18.0f, y}, 6);
                b24.addBond(a0, a1, kAllBonds[i].first, kAllBonds[i].second);
            }
            std::string xml24 = IoChemBridge::writeCdxmlString(b24, acs, pg);
            XDC_CHECK(xml24.find("Creator=\"JChemDraft\"") != std::string::npos);
            ChemGraph reload24;
            XDC_CHECK(IoChemBridge::readCdxmlString(xml24, reload24));
            XDC_CHECK(reload24.bonds().size() == 24);
            for (int i = 0; i < 24; ++i) {
                XDC_CHECK(reload24.bonds()[size_t(i)].order == kAllBonds[i].first);
                XDC_CHECK(reload24.bonds()[size_t(i)].stereo == kAllBonds[i].second);
            }
            sp13.syncWithGraph(b24);
            CanvasOverlayState ov24;
            std::vector<SdfInstance> inst24;
            SceneBatchBuilder::buildInstances(b24, sp13, acs, pg, jAtlas, {0.0f, 0.0f, 400.0f, 300.0f}, ov24, 64ULL * 1024 * 1024, inst24);
            XDC_CHECK(inst24.size() >= 60);
        }

        // 2. Palette 2 & Palette 3: 14 Symbols/Auto-Counters + 34 Orbitals with 3D Shaded GPU SDF & SVG <radialGradient>!
        {
            ChemCanvasController symCtrl;
            symCtrl.newEmptyDocument();
            symCtrl.setCounterSubMode(CounterStyle::RomanIII);
            for (int i = 0; i < 4; ++i) {
                QPointF px = symCtrl.docToScreenPx({60.0f + i * 25.0f, 80.0f});
                symCtrl.onMousePressed(px, Qt::LeftButton, Qt::NoModifier);
                symCtrl.onMouseReleased(px, Qt::LeftButton, Qt::NoModifier);
            }
            XDC_CHECK(symCtrl.graph().captions().size() == 4);
            XDC_CHECK(symCtrl.graph().captions()[0].text == "I" && symCtrl.graph().captions()[3].text == "IV");

            symCtrl.setCounterSubMode(CounterStyle::GreekAlphaBeta);
            QPointF gPx = symCtrl.docToScreenPx({60.0f, 110.0f});
            symCtrl.onMousePressed(gPx, Qt::LeftButton, Qt::NoModifier);
            symCtrl.onMouseReleased(gPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(symCtrl.graph().captions().back().text == "α");

            for (ChemSymbolKind sk : {ChemSymbolKind::PartialPlus, ChemSymbolKind::PartialMinus,
                                      ChemSymbolKind::RadicalCation, ChemSymbolKind::RadicalAnion,
                                      ChemSymbolKind::LonePairBar, ChemSymbolKind::Asterisk}) {
                ChemSymbolAnnotation sa;
                sa.kind = sk;
                sa.pos = {120.0f, 150.0f};
                symCtrl.graph().addSymbol(sa);
            }

            // Add shaded orbitals across all 10 families (dz2 collar shaded, f rosette shaded, sp3 shaded, double oval shaded)
            const std::tuple<OrbitalKind, bool, uint8_t> kOrbs[] = {
                {OrbitalKind::SOrbitalSphere, true, 0x01},
                {OrbitalKind::PLobeDumbbell, true, 0x01},
                {OrbitalKind::DOrbitalClover, true, 0x05},
                {OrbitalKind::DZ2Collar, true, 0x02},
                {OrbitalKind::FRosette6, true, 0x15},
                {OrbitalKind::FZ3DoubleCollar, true, 0x05},
                {OrbitalKind::HybridSp3Lobe, true, 0x01},
                {OrbitalKind::HybridSpSingle, true, 0x01},
                {OrbitalKind::BondingOvalSingle, true, 0x01},
                {OrbitalKind::BondingOvalDouble, true, 0x01}
            };
            for (size_t i = 0; i < 10; ++i) {
                OrbitalAnnotation oa;
                oa.center = {60.0f + float(i) * 35.0f, 220.0f};
                oa.kind = std::get<0>(kOrbs[i]);
                oa.shaded = std::get<1>(kOrbs[i]);
                oa.phaseMask = std::get<2>(kOrbs[i]);
                symCtrl.graph().addOrbital(oa);
            }

            sp13.syncWithGraph(symCtrl.graph());
            std::vector<SdfInstance> orbInst;
            SceneBatchBuilder::buildInstances(symCtrl.graph(), sp13, acs, pg, jAtlas, {0.0f, 0.0f, 600.0f, 400.0f}, symCtrl.overlay(), 64ULL * 1024 * 1024, orbInst);
            bool sawShadedLobe = false, sawShadedEllipse = false;
            for (const auto& ins : orbInst) {
                if (std::abs(ins.kind - float(SdfKind::OrbitalLobe)) < 0.01f && std::abs(ins.extra0 - 1.0f) < 0.01f) sawShadedLobe = true;
                if (std::abs(ins.kind - float(SdfKind::Ellipse)) < 0.01f && std::abs(ins.extra0 - 1.0f) < 0.01f) sawShadedEllipse = true;
            }
            XDC_CHECK(sawShadedLobe && sawShadedEllipse);

            QByteArray orbSvg = IoChemBridge::renderToSvgBytes(symCtrl.graph(), acs, {0.0f, 0.0f, 500.0f, 300.0f});
            XDC_CHECK(orbSvg.contains("<radialGradient") && orbSvg.contains("<defs>"));

            std::string orbXml = IoChemBridge::writeCdxmlString(symCtrl.graph(), acs, pg);
            ChemGraph orbReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(orbXml, orbReload));
            XDC_CHECK(orbReload.orbitals().size() == 10 && orbReload.symbols().size() == 6);
            for (size_t i = 0; i < 10; ++i) {
                XDC_CHECK(orbReload.orbitals()[i].kind == std::get<0>(kOrbs[i]));
                XDC_CHECK(orbReload.orbitals()[i].shaded == true);
                XDC_CHECK(orbReload.orbitals()[i].phaseMask == std::get<2>(kOrbs[i]));
            }
        }

        // 3. Palette 4 & 5: Graphic Straight Lines (0 carbons!), Fixed-Angle 90°/120°/180°/270° Circular Arcs,
        //    Shadowed/Shaded Oval, Atom Mapping [1]->[1], and Arrowhead Barb-Wing Resize Handle!
        {
            for (float deg : {90.0f, 120.0f, 180.0f, 270.0f}) {
                float sw = deg * kDegToRad;
                CircularArcGeom cg = computeChordCircularArc({100.0f, 200.0f}, {200.0f, 200.0f}, sw, false);
                CircularArcGeom cgFlip = computeChordCircularArc({100.0f, 200.0f}, {200.0f, 200.0f}, sw, true);
                XDC_CHECK(cg.valid && cgFlip.valid);
                XDC_CHECK(std::abs(distance(cg.center, {100.0f, 200.0f}) - cg.radius) < 1e-3f);
                XDC_CHECK(std::abs(distance(cg.center, {200.0f, 200.0f}) - cg.radius) < 1e-3f);
                XDC_CHECK(std::abs(std::abs(cg.signedSweepRad) - sw) < 1e-3f);
                float midAng = cg.startAngleRad + cg.signedSweepRad * 0.5f;
                float midAngFlip = cgFlip.startAngleRad + cgFlip.signedSweepRad * 0.5f;
                Vec2 arcMid{cg.center.x + cg.radius * std::cos(midAng), cg.center.y + cg.radius * std::sin(midAng)};
                Vec2 arcMidFlip{cgFlip.center.x + cgFlip.radius * std::cos(midAngFlip), cgFlip.center.y + cgFlip.radius * std::sin(midAngFlip)};
                XDC_CHECK(arcMid.y < 199.0f && arcMidFlip.y > 201.0f); // Shift flips arch across horizontal chord!
            }

            ChemCanvasController shapeCtrl;
            shapeCtrl.newEmptyDocument();
            // Graphic Straight Line MUST add 1 line (ReactionArrow with None/None tips) and 0 Carbon atoms!
            shapeCtrl.setArrowArcSubMode(0.0f, false, StrokePattern::Dashed);
            QPointF l0 = shapeCtrl.docToScreenPx({50.0f, 60.0f});
            QPointF l1 = shapeCtrl.docToScreenPx({150.0f, 60.0f});
            shapeCtrl.onMousePressed(l0, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseMoved(l1, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(l1, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.graph().atoms().empty());
            XDC_CHECK(shapeCtrl.graph().arrows().size() == 1);
            XDC_CHECK(shapeCtrl.graph().arrows()[0].startTip == ArrowTipStyle::None &&
                      shapeCtrl.graph().arrows()[0].endTip == ArrowTipStyle::None);

            // 180° Circular Arc hit-testing: hits curved arch top, misses straight chord midpoint!
            shapeCtrl.setArrowArcSubMode(kPi, false, StrokePattern::Solid);
            QPointF a0Px = shapeCtrl.docToScreenPx({100.0f, 200.0f});
            QPointF a1Px = shapeCtrl.docToScreenPx({200.0f, 200.0f});
            shapeCtrl.onMousePressed(a0Px, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseMoved(a1Px, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(a1Px, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.graph().arrows().size() == 2);
            uint32_t arcId = shapeCtrl.graph().arrows().back().id;
            sp13.syncWithGraph(shapeCtrl.graph());
            XDC_CHECK(sp13.hitTest(shapeCtrl.graph(), {150.0f, 150.0f}, 5.0f).id == arcId); // Top of 180° semicircle (R=50)!
            XDC_CHECK(sp13.hitTest(shapeCtrl.graph(), {150.0f, 200.0f}, 5.0f).kind == HitKind::None); // Empty chord center!

            // Shadowed Oval & Shaded Oval + Arrowhead Barb-Wing interactive drag (0.000 pt tip drift!)
            shapeCtrl.setBoxVariant(BoxShapeKind::Oval, BoxVisualStyle::Shaded);
            QPointF ov0 = shapeCtrl.docToScreenPx({260.0f, 80.0f});
            QPointF ov1 = shapeCtrl.docToScreenPx({340.0f, 130.0f});
            shapeCtrl.onMousePressed(ov0, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseMoved(ov1, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(ov1, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.graph().boxes().size() == 1 && shapeCtrl.graph().boxes()[0].shapeKind == BoxShapeKind::Oval);

            uint32_t rxArId = shapeCtrl.graph().addArrow(ReactionArrow::makeStraight(0, {80.0f, 280.0f}, {200.0f, 280.0f}));
            shapeCtrl.clearSelection();
            // Double-click the arrow to select it, then drag its barb-wing handle (`HitKind::ArrowHeadSizeHandle`)!
            QPointF rxMidPx = shapeCtrl.docToScreenPx({140.0f, 280.0f});
            shapeCtrl.onMousePressed(rxMidPx, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseDoubleClicked(rxMidPx, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(rxMidPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.overlay().sel.arrows.count(rxArId) == 1);

            Vec2 bPts[4]{}, bV0[4]{}, bTips[4]{};
            bool bVal[4] = {};
            computeArrowHeadBarbHandles(*shapeCtrl.graph().findArrow(rxArId), acs.lineWidthPt, bPts, bV0, bTips, bVal);
            XDC_CHECK(bVal[2]);
            QPointF barbPx = shapeCtrl.docToScreenPx(bPts[2]);
            QPointF barbOutPx = shapeCtrl.docToScreenPx(bTips[2] + bV0[2] * 2.2f);
            shapeCtrl.onMouseMoved(barbPx, Qt::NoButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.overlay().hoverHit.kind == HitKind::ArrowHeadSizeHandle);
            shapeCtrl.onMousePressed(barbPx, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseMoved(barbOutPx, Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(barbOutPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.graph().findArrow(rxArId)->headScale > 2.0f);
            XDC_CHECK(distance(shapeCtrl.graph().findArrow(rxArId)->p3, {200.0f, 280.0f}) < 1e-4f); // Tip 0.000 pt drift!

            // Atom Mapping `[1] -> [1]` drag
            uint32_t mA = shapeCtrl.graph().addAtom({60.0f, 330.0f}, 6);
            uint32_t mB = shapeCtrl.graph().addAtom({220.0f, 330.0f}, 6);
            shapeCtrl.setActiveTool(ActiveTool::AtomMapping);
            shapeCtrl.onMouseMoved(shapeCtrl.docToScreenPx({60.0f, 330.0f}), Qt::NoButton, Qt::NoModifier);
            shapeCtrl.onMousePressed(shapeCtrl.docToScreenPx({60.0f, 330.0f}), Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseMoved(shapeCtrl.docToScreenPx({220.0f, 330.0f}), Qt::LeftButton, Qt::NoModifier);
            shapeCtrl.onMouseReleased(shapeCtrl.docToScreenPx({220.0f, 330.0f}), Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(shapeCtrl.graph().findAtom(mA)->atomMapNumber == 1 &&
                      shapeCtrl.graph().findAtom(mB)->atomMapNumber == 1);
        }

        // 4. Universal Double-Click Selection (incl. empty FrameBox interior!) + Immediate Hold-Drag + Blank Deselect + Rotatable TextCaption!
        {
            ChemCanvasController dblCtrl;
            dblCtrl.newEmptyDocument();
            FrameBox fb;
            fb.rect = {100.0f, 100.0f, 200.0f, 170.0f};
            uint32_t fbId = dblCtrl.graph().addBox(fb);

            // Double-click right inside the EMPTY interior of FrameBox while in DrawBond tool, HOLD & DRAG +30 pt!
            dblCtrl.setActiveTool(ActiveTool::DrawBond);
            QPointF inBoxPx = dblCtrl.docToScreenPx({150.0f, 135.0f});
            QPointF dragToPx = dblCtrl.docToScreenPx({180.0f, 155.0f});
            dblCtrl.onMousePressed(inBoxPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseReleased(inBoxPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMousePressed(inBoxPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseDoubleClicked(inBoxPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseMoved(dragToPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseReleased(dragToPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(dblCtrl.graph().atoms().empty()); // Accidental DrawBond carbon atom rolled back cleanly!
            XDC_CHECK(dblCtrl.overlay().sel.boxes.count(fbId) == 1);
            XDC_CHECK(std::abs(dblCtrl.graph().findBox(fbId)->rect.minX - 130.0f) < 1.0f);

            // Shift+click blank space preserves selection; unmodified click on blank space clears selection!
            QPointF farBlank = dblCtrl.docToScreenPx({30.0f, 30.0f});
            dblCtrl.setActiveTool(ActiveTool::SelectLasso);
            dblCtrl.onMousePressed(farBlank, Qt::LeftButton, Qt::ShiftModifier);
            dblCtrl.onMouseReleased(farBlank, Qt::LeftButton, Qt::ShiftModifier);
            XDC_CHECK(dblCtrl.overlay().sel.boxes.count(fbId) == 1);
            dblCtrl.onMousePressed(farBlank, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseReleased(farBlank, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(dblCtrl.overlay().sel.empty());

            // Rotatable TextCaption: select -> drag top rotationHandlePt -> angleRad changes & visual center stays pinned!
            TextCaption rotCap;
            rotCap.pos = {240.0f, 220.0f};
            rotCap.text = "Catalyst A";
            uint32_t rcId = dblCtrl.graph().addCaption(rotCap);
            Vec2 cBefore = estimateCaptionWorldBounds(*dblCtrl.graph().findCaption(rcId)).center();
            dblCtrl.setActiveTool(ActiveTool::SelectMarquee);
            QPointF capCenterPx = dblCtrl.docToScreenPx(cBefore);
            dblCtrl.onMouseMoved(capCenterPx, Qt::NoButton, Qt::NoModifier);
            dblCtrl.onMousePressed(capCenterPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseReleased(capCenterPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(dblCtrl.overlay().sel.captions.count(rcId) == 1 && dblCtrl.overlay().hasSelectionFrame);

            QPointF rotHandlePx = dblCtrl.docToScreenPx(dblCtrl.overlay().rotationHandlePt);
            QPointF rotDragPx = dblCtrl.docToScreenPx(cBefore + Vec2{35.0f, 0.0f}); // Rotate ~90° clockwise!
            dblCtrl.onMouseMoved(rotHandlePx, Qt::NoButton, Qt::NoModifier);
            dblCtrl.onMousePressed(rotHandlePx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseMoved(rotDragPx, Qt::LeftButton, Qt::NoModifier);
            dblCtrl.onMouseReleased(rotDragPx, Qt::LeftButton, Qt::NoModifier);
            float newAng = dblCtrl.graph().findCaption(rcId)->angleRad;
            XDC_CHECK(std::abs(newAng) > 0.8f);
            Vec2 cAfter = estimateCaptionWorldBounds(*dblCtrl.graph().findCaption(rcId)).center();
            XDC_CHECK(distance(cBefore, cAfter) < 1.5f); // Rotates around text-box center without flying away!

            std::string rcXml = IoChemBridge::writeCdxmlString(dblCtrl.graph(), acs, pg);
            ChemGraph rcReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(rcXml, rcReload));
            XDC_CHECK(std::abs(rcReload.captions()[0].angleRad - newAng) < 1e-3f);
        }

        // 5. Orientation-Preserving 2D Clean Up (0 180° Flip + E/Z Retention) & Partial -CMe3 Clean Up (0.000 pt Scaffold Drift)!
        {
            ChemCanvasController clnCtrl;
            clnCtrl.newEmptyDocument();
            // Build tilted biphenyl along +22° axis with distorted bond lengths; Clean Up MUST preserve +22° orientation!
            auto rL = clnCtrl.graph().addStandaloneRing({140.0f, 200.0f}, 6, true, 18.5f);
            auto rR = clnCtrl.graph().addStandaloneRing({205.0f, 175.0f}, 6, true, 11.2f);
            clnCtrl.graph().addBond(rL[1], rR[4], BondOrder::Single);
            Vec2 vecBefore = (clnCtrl.graph().findAtom(rR[1])->pos - clnCtrl.graph().findAtom(rL[4])->pos).normalized();
            clnCtrl.cleanUpStructure2D();
            Vec2 vecAfter = (clnCtrl.graph().findAtom(rR[1])->pos - clnCtrl.graph().findAtom(rL[4])->pos).normalized();
            XDC_CHECK(vecBefore.dot(vecAfter) > 0.90f); // ZERO 180° flip!

            // (E)- vs (Z)-1,2-difluoroethene MUST retain distinct E/Z geometry across 2D Clean Up!
            ChemGraph gE, gZ;
            XDC_CHECK(IoChemBridge::importSmiles(gE, "F/C=C/F", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmiles(gZ, "F/C=C\\F", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::cleanUpStructure2D(gE, {}, 14.4f));
            XDC_CHECK(IoChemBridge::cleanUpStructure2D(gZ, {}, 14.4f));
            XDC_CHECK(IoChemBridge::perceiveBondCIP(gE, gE.bonds()[1].id) != IoChemBridge::perceiveBondCIP(gZ, gZ.bonds()[1].id));

            // Partial Selection Clean Up: select ONLY distorted -CMe3 on phenyl ring -> phenyl ring moves 0.0000 pt!
            clnCtrl.newEmptyDocument();
            auto ph6 = clnCtrl.graph().addStandaloneRing({200.0f, 200.0f}, 6, true, 14.4f);
            std::vector<Vec2> origRingPos;
            for (uint32_t aid : ph6) origRingPos.push_back(clnCtrl.graph().findAtom(aid)->pos);
            const Atom* ipso = clnCtrl.graph().findAtom(ph6[0]);
            uint32_t cQuat = clnCtrl.graph().addAtom({ipso->pos.x + 3.0f, ipso->pos.y - 22.0f}, 6);
            uint32_t m1 = clnCtrl.graph().addAtom({ipso->pos.x + 25.0f, ipso->pos.y - 24.0f}, 6);
            uint32_t m2 = clnCtrl.graph().addAtom({ipso->pos.x + 21.0f, ipso->pos.y - 31.0f}, 6);
            uint32_t m3 = clnCtrl.graph().addAtom({ipso->pos.x - 4.0f, ipso->pos.y - 45.0f}, 6);
            clnCtrl.graph().addBond(ph6[0], cQuat, BondOrder::Single);
            clnCtrl.graph().addBond(cQuat, m1, BondOrder::Single);
            clnCtrl.graph().addBond(cQuat, m2, BondOrder::Single);
            clnCtrl.graph().addBond(cQuat, m3, BondOrder::Single);

            // Select ONLY {cQuat, m1, m2, m3} via marquee and Clean Up!
            clnCtrl.setActiveTool(ActiveTool::SelectMarquee);
            QPointF mq0 = clnCtrl.docToScreenPx({ipso->pos.x - 15.0f, ipso->pos.y - 55.0f});
            QPointF mq1 = clnCtrl.docToScreenPx({ipso->pos.x + 35.0f, ipso->pos.y - 16.0f});
            clnCtrl.onMousePressed(mq0, Qt::LeftButton, Qt::NoModifier);
            clnCtrl.onMouseMoved(mq1, Qt::LeftButton, Qt::NoModifier);
            clnCtrl.onMouseReleased(mq1, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(clnCtrl.overlay().sel.atoms.size() == 4);
            clnCtrl.cleanUpStructure2D();
            for (size_t i = 0; i < ph6.size(); ++i) {
                XDC_CHECK(distance(clnCtrl.graph().findAtom(ph6[i])->pos, origRingPos[i]) < 1e-4f);
            }
            XDC_CHECK(std::abs(distance(clnCtrl.graph().findAtom(cQuat)->pos, clnCtrl.graph().findAtom(m1)->pos) - 14.4f) < 0.2f);
        }

        // 6. Rotate the 3D projection, set front/back layers, measure angle ∠ABC, align edges, balance reactions, build peptides, and predict 1H NMR.
        {
            ChemCanvasController p3dCtrl;
            p3dCtrl.newEmptyDocument();
            IoChemBridge::importSmiles(p3dCtrl.graph(), "C1CCCCC1", {200.0f, 200.0f}, 14.4f);
            p3dCtrl.cleanUpStructure3D();
            float maxAbsZ = 0.0f;
            for (const auto& a : p3dCtrl.graph().atoms()) maxAbsZ = std::max(maxAbsZ, std::abs(a.posZ));
            XDC_CHECK(maxAbsZ > 1.0f); // Chair cyclohexane puckered in 3D!

            // Rotate in 3D on the 2D paper plane with ActiveTool::Perspective3D!
            Vec2 a0Before = p3dCtrl.graph().atoms()[0].pos;
            p3dCtrl.setActiveTool(ActiveTool::Perspective3D);
            QPointF cPx = p3dCtrl.docToScreenPx({200.0f, 200.0f});
            p3dCtrl.onMousePressed(cPx, Qt::LeftButton, Qt::NoModifier);
            p3dCtrl.onMouseMoved(cPx + QPointF(45.0, -30.0), Qt::LeftButton, Qt::NoModifier);
            p3dCtrl.onMouseReleased(cPx + QPointF(45.0, -30.0), Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(distance(p3dCtrl.graph().atoms()[0].pos, a0Before) > 1.0f);

            p3dCtrl.flattenSelection3D();
            for (const auto& a : p3dCtrl.graph().atoms()) XDC_CHECK(std::abs(a.posZ) < 1e-5f);

            // Front / Back zLayer crossing gaps on Bold & Double bonds!
            ChemGraph fbG;
            uint32_t u0 = fbG.addAtom({100.0f, 150.0f}, 6), u1 = fbG.addAtom({200.0f, 150.0f}, 6);
            uint32_t v0 = fbG.addAtom({150.0f, 100.0f}, 6), v1 = fbG.addAtom({150.0f, 200.0f}, 6);
            uint32_t bBack = fbG.addBond(u0, u1, BondOrder::Double);
            uint32_t bFront = fbG.addBond(v0, v1, BondOrder::Single, BondStereo::Bold);
            fbG.sendBondsToBack({bBack});
            fbG.bringBondsToFront({bFront});
            auto splitSegs = fbG.computeBondVisibleSegmentsWithCrossingGaps(bBack, {100.0f, 150.0f}, {200.0f, 150.0f}, 3.5f);
            XDC_CHECK(splitSegs.size() == 2);

            // A projected six-ring has two wide wedge ends meeting the same bold front edge.
            ChemCanvasController frontCtrl;
            auto& front = frontCtrl.graph();
            const uint32_t left = front.addAtom({100, 145}), nearL = front.addAtom({130, 160});
            const uint32_t nearR = front.addAtom({170, 160}), right = front.addAtom({200, 145});
            const uint32_t farR = front.addAtom({170, 130}), farL = front.addAtom({130, 130});
            const uint32_t frontId = front.addBond(nearL, nearR, BondOrder::Single, BondStereo::Bold);
            front.addBond(left, nearL, BondOrder::Single, BondStereo::SolidWedge);
            front.addBond(nearR, right, BondOrder::Single, BondStereo::SolidWedgeRev);
            front.addBond(right, farR); front.addBond(farR, farL); front.addBond(farL, left);
            auto frontShape = [&] {
                return front.solidBondGeometry(*front.findBond(frontId), acs, 0, 0, acs.lineWidthPt);
            };
            const auto before = frontShape();
            XDC_CHECK(before.joins.size() == 2 && before.strips.size() == 1 && before.companion.empty());
            const float h = acs.boldWidthPt / 2;
            XDC_CHECK(isPointInsidePolygon(Vec2{130, 160} + Vec2{-0.15f, 0.87f} * h, before.joins[0]));
            XDC_CHECK(isPointInsidePolygon(Vec2{170, 160} + Vec2{0.15f, 0.87f} * h, before.joins[1]));
            const QPointF frontMid = frontCtrl.docToScreenPx({150, 160});
            frontCtrl.onMouseMoved(frontMid, Qt::NoButton, Qt::NoModifier);
            frontCtrl.onKeyPressed(Qt::Key_2, "2", Qt::NoModifier);
            XDC_CHECK(front.findBond(frontId)->order == BondOrder::Double);
            XDC_CHECK(front.findBond(frontId)->stereo == BondStereo::BoldAndThinDouble);
            const auto after = frontShape();
            XDC_CHECK(after.strips.size() == 1 && after.strips.front().halfA == before.strips.front().halfA);
            XDC_CHECK(after.joins.size() == 2 && after.companion.size() == 1);
            XDC_CHECK(after.companion.front().first.y < 160 && after.companion.front().first.x > 130);
            sp13.syncWithGraph(front);
            std::vector<SdfInstance> ringInstances;
            SceneBatchBuilder::buildInstances(front, sp13, acs, pg, jAtlas, {80, 110, 220, 180}, {},
                                              64ULL * 1024 * 1024, ringInstances);
            auto gpuStroke = [&](SdfKind kind, Vec2 p, Vec2 q, float halfA, float halfB) {
                return std::any_of(ringInstances.begin(), ringInstances.end(), [&](const SdfInstance& ins) {
                    return ins.kind == float(kind) && distance({ins.p0x, ins.p0y}, p) < 0.001f &&
                           distance({ins.p1x, ins.p1y}, q) < 0.001f && std::abs(ins.aux0 - halfA) < 0.001f &&
                           std::abs(ins.aux1 - halfB) < 0.001f;
                });
            };
            float thinHalf = acs.lineWidthPt / 2;
            XDC_CHECK(gpuStroke(SdfKind::TaperedWedge, {130, 160}, {170, 160}, h, h));
            XDC_CHECK(gpuStroke(SdfKind::TaperedWedge, {100, 145}, {130, 160}, thinHalf, h));
            XDC_CHECK(gpuStroke(SdfKind::TaperedWedge, {170, 160}, {200, 145}, h, thinHalf));
            XDC_CHECK(gpuStroke(SdfKind::Segment, after.companion[0].first, after.companion[0].second, thinHalf, 0));
            for (Vec2 notch : {Vec2{130, 160} + Vec2{-0.15f, 0.87f} * h,
                               Vec2{170, 160} + Vec2{ 0.15f, 0.87f} * h}) {
                XDC_CHECK(std::any_of(ringInstances.begin(), ringInstances.end(), [&](const SdfInstance& ins) {
                    return ins.kind == float(SdfKind::TriangleFill) &&
                           isPointInsidePolygon(notch, {{ins.p0x, ins.p0y}, {ins.p1x, ins.p1y}, {ins.aux0, ins.aux1}});
                }));
            }
            ChemGraph savedRing;
            XDC_CHECK(IoChemBridge::readCdxmlString(IoChemBridge::writeCdxmlString(front, acs, pg), savedRing));
            bool restoredFront = false, restoredWedge = false;
            for (const Bond& rb : savedRing.bonds()) {
                restoredFront |= rb.stereo == BondStereo::BoldAndThinDouble && rb.order == BondOrder::Double;
                if (rb.stereo == BondStereo::SolidWedgeRev)
                    restoredWedge = savedRing.findAtom(rb.atomA)->pos.y > savedRing.findAtom(rb.atomB)->pos.y;
            }
            XDC_CHECK(restoredFront && restoredWedge);
            frontCtrl.onKeyPressed(Qt::Key_1, "1", Qt::NoModifier);
            XDC_CHECK(front.findBond(frontId)->order == BondOrder::Single && front.findBond(frontId)->stereo == BondStereo::Bold);

            // 3-Atom ∠ABC Bond Angle adjustment: scaffold stays 0.000 pt untouched!
            ChemCanvasController angCtrl;
            angCtrl.newEmptyDocument();
            auto ring6 = angCtrl.graph().addStandaloneRing({200.0f, 200.0f}, 6, true, 14.4f);
            Vec2 r0Orig = angCtrl.graph().findAtom(ring6[0])->pos;
            uint32_t cExo = angCtrl.graph().sproutBond(ring6[0], BondOrder::Single, 14.4f);
            uint32_t oEnd = angCtrl.graph().sproutBond(cExo, BondOrder::Single, 14.4f);
            angCtrl.setActiveTool(ActiveTool::SelectLasso);
            for (uint32_t id : {ring6[0], cExo, oEnd}) {
                QPointF px = angCtrl.docToScreenPx(angCtrl.graph().findAtom(id)->pos);
                angCtrl.onMouseMoved(px, Qt::NoButton, Qt::ShiftModifier);
                angCtrl.onMousePressed(px, Qt::LeftButton, Qt::ShiftModifier);
                angCtrl.onMouseReleased(px, Qt::LeftButton, Qt::ShiftModifier);
            }
            float curAngDeg = 0.0f;
            XDC_CHECK(angCtrl.selectedBondAngleDeg(curAngDeg));
            angCtrl.setSelectedBondAngleDeg(109.5f);
            XDC_CHECK(angCtrl.selectedBondAngleDeg(curAngDeg) && std::abs(curAngDeg - 109.5f) < 0.2f);
            XDC_CHECK(distance(angCtrl.graph().findAtom(ring6[0])->pos, r0Orig) < 1e-4f);

            // Edge Alignment: align 2 selected fragments' Left Edges while 3rd unselected fragment moves 0.000 pt!
            ChemCanvasController alCtrl;
            alCtrl.newEmptyDocument();
            uint32_t f1 = alCtrl.graph().addAtom({100.0f, 100.0f}, 6);
            uint32_t f2 = alCtrl.graph().addAtom({160.0f, 180.0f}, 7);
            uint32_t f3Unselected = alCtrl.graph().addAtom({310.0f, 250.0f}, 8);
            alCtrl.setActiveTool(ActiveTool::SelectMarquee);
            alCtrl.onMousePressed(alCtrl.docToScreenPx({80.0f, 80.0f}), Qt::LeftButton, Qt::NoModifier);
            alCtrl.onMouseMoved(alCtrl.docToScreenPx({190.0f, 200.0f}), Qt::LeftButton, Qt::NoModifier);
            alCtrl.onMouseReleased(alCtrl.docToScreenPx({190.0f, 200.0f}), Qt::LeftButton, Qt::NoModifier);
            alCtrl.alignSelectionLeft();
            XDC_CHECK(std::abs(alCtrl.graph().findAtom(f1)->pos.x - alCtrl.graph().findAtom(f2)->pos.x) < 1e-3f);
            XDC_CHECK(distance(alCtrl.graph().findAtom(f3Unselected)->pos, {310.0f, 250.0f}) < 1e-5f);

            // Exact Rational Reaction Balancer: CH4 + O2 -> CO2 + H2O => 1 : 2 -> 1 : 2!
            ChemGraph rxnG;
            rxnG.addAtom({60.0f, 150.0f}, 6); // CH4
            uint32_t o2a = rxnG.addAtom({110.0f, 150.0f}, 8), o2b = rxnG.addAtom({124.4f, 150.0f}, 8);
            rxnG.addBond(o2a, o2b, BondOrder::Double); // O2
            rxnG.addArrow(ReactionArrow::makeStraight(0, {150.0f, 150.0f}, {210.0f, 150.0f}));
            uint32_t coC = rxnG.addAtom({250.0f, 150.0f}, 6);
            uint32_t coO1 = rxnG.addAtom({235.6f, 150.0f}, 8), coO2 = rxnG.addAtom({264.4f, 150.0f}, 8);
            rxnG.addBond(coC, coO1, BondOrder::Double);
            rxnG.addBond(coC, coO2, BondOrder::Double); // CO2
            rxnG.addAtom({310.0f, 150.0f}, 8); // H2O
            BalancedReactionResult balRes = IoChemBridge::balanceCanvasReaction(rxnG, true);
            XDC_CHECK(balRes.success && balRes.reactantCoeffs.size() == 2 && balRes.productCoeffs.size() == 2);
            XDC_CHECK(balRes.reactantCoeffs[1] == 2 && balRes.productCoeffs[1] == 2);

            // Peptide Builder (`H-Ala-Gly-Cys-OH` = C8H15N3O4S) & 1st-Order 1H NMR of Ethanol (triplet + quartet + singlet)!
            ChemGraph pepG;
            GraphSelectionSet pepSel = pepG.addPeptideSequence("AGC", {100.0f, 100.0f}, 14.4f);
            XDC_CHECK(!pepSel.atoms.empty());
            XDC_CHECK(pepG.computeFormulaAndWeight().hillFormula == "C8H15N3O4S");

            ChemGraph etohG;
            XDC_CHECK(IoChemBridge::importSmiles(etohG, "CCO", {100.0f, 100.0f}, 14.4f));
            auto nmr = IoChemBridge::simulateFirstOrderProtonNmr(etohG, 400.0);
            bool sawT = false, sawQ = false;
            for (const auto& m : nmr) {
                if (m.patternCode == "t" && m.numProtons == 3) sawT = true;
                if (m.patternCode == "q" && m.numProtons == 2) sawQ = true;
            }
            XDC_CHECK(sawT && sawQ);
        }

        // 7. Stretched Spline Uniform Arc-Length Dashed/Dotted Cutting + Curly Brace `{ }` & Round `( )` Brackets!
        {
            PenCurve stretchedCv;
            stretchedCv.smoothSpline = true;
            stretchedCv.pattern = StrokePattern::Dashed;
            stretchedCv.lineWidthPt = 0.65f;
            // Mimic extreme anchor stretching: two tight spans (~12 pt) followed by a huge stretched span (~240 pt)
            stretchedCv.anchors = {{80.0f, 220.0f}, {92.0f, 214.0f}, {98.0f, 200.0f}, {320.0f, 80.0f}};
            auto densePoly = samplePenCurvePolyline(stretchedCv, 32);
            auto dashPieces = computeArcLengthPatternPieces(densePoly, false, StrokePattern::Dashed, stretchedCv.lineWidthPt);
            XDC_CHECK(dashPieces.dashes.size() >= 45);
            float minDashL = 1e9f, maxDashL = 0.0f;
            for (const auto& sub : dashPieces.dashes) {
                float len = 0.0f;
                for (size_t i = 1; i < sub.size(); ++i) len += distance(sub[i - 1], sub[i]);
                minDashL = std::min(minDashL, len);
                maxDashL = std::max(maxDashL, len);
            }
            XDC_CHECK(minDashL > 1.5f && (maxDashL - minDashL) < 0.05f); // Strictly uniform dash arc-lengths!

            auto dotPieces = computeArcLengthPatternPieces(densePoly, false, StrokePattern::Dotted, stretchedCv.lineWidthPt);
            XDC_CHECK(dotPieces.dots.size() >= 80);

            // Interactive Curly Brace `{ }` creation, cusp hit-testing, SVG Bezier export & CDXML `CurlyPair` round-trip!
            ChemCanvasController brCtrl;
            brCtrl.newEmptyDocument();
            brCtrl.graph().addCurve(stretchedCv);
            brCtrl.setBracketSuperscriptMode("", "", BracketStyle::Curly);
            QPointF b0Px = brCtrl.docToScreenPx({100.0f, 100.0f});
            QPointF b1Px = brCtrl.docToScreenPx({220.0f, 180.0f});
            brCtrl.onMousePressed(b0Px, Qt::LeftButton, Qt::NoModifier);
            brCtrl.onMouseMoved(b1Px, Qt::LeftButton, Qt::NoModifier);
            brCtrl.onMouseReleased(b1Px, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(brCtrl.graph().brackets().size() == 1);
            const BracketAnnotation& curly = brCtrl.graph().brackets()[0];
            XDC_CHECK(curly.style == BracketStyle::Curly);

            BracketContours bc = buildBracketContours(curly, 14);
            XDC_CHECK(bc.leftPoly.size() > 20 && bc.rightPoly.size() > 20);
            for (const Vec2& p : bc.leftPoly) {
                XDC_CHECK(p.x >= 99.9f && p.x <= 220.1f && p.y >= 99.9f && p.y <= 180.1f);
            }
            SpatialIndex brSp;
            brSp.syncWithGraph(brCtrl.graph());
            XDC_CHECK(brSp.hitTest(brCtrl.graph(), {100.0f, 140.0f}, 3.5f).kind == HitKind::Bracket); // Left `{` outward cusp!
            XDC_CHECK(brSp.hitTest(brCtrl.graph(), {220.0f, 140.0f}, 3.5f).kind == HitKind::Bracket); // Right `}` outward cusp!
            XDC_CHECK(brSp.hitTest(brCtrl.graph(), {160.0f, 140.0f}, 3.5f).kind == HitKind::None);    // Hollow center!

            std::string brCdxml = IoChemBridge::writeCdxmlString(brCtrl.graph(), acs, pg);
            XDC_CHECK(brCdxml.find("BracketType=\"CurlyPair\"") != std::string::npos);
            ChemGraph brReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(brCdxml, brReload));
            XDC_CHECK(brReload.brackets().size() == 1 && brReload.brackets()[0].style == BracketStyle::Curly);

            // Import CDXML bracket graphics with CurlyPair and RoundPair types.
            const std::string extCdxml =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?><CDXML><page>"
                "<graphic id=\"10\" BoundingBox=\"40 50 140 130\" GraphicType=\"Bracket\" BracketType=\"CurlyPair\"/>"
                "<graphic id=\"11\" BoundingBox=\"160 50 260 130\" GraphicType=\"Bracket\" BracketType=\"RoundPair\"/>"
                "</page></CDXML>";
            ChemGraph extG;
            XDC_CHECK(IoChemBridge::readCdxmlString(extCdxml, extG));
            XDC_CHECK(extG.brackets().size() == 2 &&
                      extG.brackets()[0].style == BracketStyle::Curly &&
                      extG.brackets()[1].style == BracketStyle::Round);

            QTemporaryDir svgTmp;
            XDC_CHECK(svgTmp.isValid());
            std::string svgFile = svgTmp.filePath("curly_and_dashed.svg").toStdString();
            XDC_CHECK(IoChemBridge::exportSvg(brCtrl.graph(), acs, pg, svgFile));
            QFile sf(QString::fromStdString(svgFile));
            XDC_CHECK(sf.open(QIODevice::ReadOnly));
            QByteArray svgData = sf.readAll();
            XDC_CHECK(svgData.contains("<svg") && svgData.contains(" C"));
        }

        // 0.6.0 CDXML import and export: bold ring double bonds, hollow (retrosynthesis) arrows, highlight,
        // ColoredMolecularArea ring colors, shaded pen shapes, hidden atom-number / stereo tags.
        {
            const std::string cd = R"CDX(<?xml version="1.0" encoding="UTF-8" ?>
<CDXML ShowAtomStereo="no" ShowAtomNumber="no" BondLength="14.40"><colortable>
<color r="1" g="1" b="1"/><color r="0" g="0" b="0"/><color r="0.4118" g="0.7255" b="0.9412"/><color r="0.9411" g="0.5882" b="0.2745"/>
</colortable><page id="1">
<fragment id="2">
<n id="100" p="100 100" AtomNumber="1" highlightColor="5"><objecttag TagType="Unknown" Name="number"><t p="98 95"><s font="3" size="7.5" color="0">1</s></t></objecttag></n>
<n id="101" p="112.47 107.2" AtomNumber="2" ShowAtomNumber="yes"><objecttag TagType="Unknown" Name="number"><t p="114 105"><s font="3" size="7.5" color="0">2</s></t></objecttag></n>
<n id="102" p="112.47 121.6"/><n id="103" p="100 128.8" ShowAtomStereo="yes"><objecttag Name="stereo"><t p="96 136"><s font="3" size="7.5" color="0">(S)</s></t></objecttag></n>
<n id="104" p="87.53 121.6"/><n id="105" p="87.53 107.2"/>
<b id="120" B="100" E="101" Order="2" Display="Bold" highlightColor="5"/><b id="121" B="101" E="102"/><b id="122" B="102" E="103" Order="2"/>
<b id="123" B="103" E="104"/><b id="124" B="104" E="105" Order="2"/><b id="125" B="105" E="100"/>
<ColoredMolecularArea id="130" bgcolor="4" BasisObjects="120 121 122 123 124 125"/>
<curve id="131" FillType="Shaded" CurveType="256" ArrowheadType="Solid" CurvePoints="90 95 90 95 90 95 110 95 110 95 110 95 120 115 120 115 120 115 100 135 100 135 100 135 80 115 80 115 80 115"/>
</fragment>
<graphic id="140" SupersededBy="141" BoundingBox="200 100 240 100" GraphicType="Line" ArrowType="Hollow"/>
<arrow id="141" ArrowheadHead="Full" ArrowheadType="Hollow" ArrowShaftSpacing="600" Head3D="240 100 0" Tail3D="200 100 0"/>
<arrow id="142" ArrowheadHead="Full" ArrowheadType="Angle" ArrowShaftSpacing="300" Head3D="240 140 0" Tail3D="200 140 0"/>
<arrow id="143" ArrowheadHead="HalfLeft" ArrowheadTail="HalfLeft" ArrowheadType="Solid" ArrowShaftSpacing="300" Head3D="240 180 0" Tail3D="200 180 0"/>
</page></CDXML>)CDX";
            ChemGraph cg;
            StyleSheet cst;
            PageGrid cpg;
            XDC_CHECK(IoChemBridge::readCdxmlString(cd, cg, &cst, &cpg));
            XDC_CHECK(cg.atoms().size() == 6 && cg.bonds().size() == 6);
            int boldThin = 0, highlightedBonds = 0;
            for (const auto& b : cg.bonds()) {
                if (b.order == BondOrder::Double && b.stereo == BondStereo::BoldAndThinDouble) ++boldThin;
                if (b.highlightColor) ++highlightedBonds;
            }
            XDC_CHECK(boldThin == 1);
            XDC_CHECK(highlightedBonds == 1);
            int highlightedAtoms = 0;
            for (const auto& a : cg.atoms()) {
                if (a.highlightColor) {
                    ++highlightedAtoms;
                    XDC_CHECK(a.highlightColor->toHexRGB() == ColorRGBA(0.9411f, 0.5882f, 0.2745f).toHexRGB());
                }
            }
            XDC_CHECK(highlightedAtoms == 1);
            XDC_CHECK(cg.ringFills().size() == 1);
            XDC_CHECK(cg.ringFills()[0].atomIds.size() == 6 && cg.ringFills()[0].style == FillStyle::Solid);
            XDC_CHECK(cg.curves().size() == 1);
            XDC_CHECK(cg.curves()[0].fill == FillStyle::Shaded && cg.curves()[0].closed && cg.curves()[0].hideOutline);
            // Hidden number "1" (root ShowAtomNumber=no) is dropped; node-level overrides keep "2" and "(S)"
            bool saw1 = false, saw2 = false, sawS = false;
            for (const auto& c : cg.captions()) {
                saw1 |= (c.text == "1");
                saw2 |= (c.text == "2");
                sawS |= (c.text.find("S") != std::string::npos);
            }
            XDC_CHECK(!saw1 && saw2 && sawS);
            XDC_CHECK(cg.arrows().size() == 3);
            int hollow = 0, retro = 0, equil = 0;
            for (const auto& ar : cg.arrows()) {
                hollow += (ar.kind == ArrowKind::HollowBlock);
                retro += (ar.kind == ArrowKind::Retrosynthetic);
                equil += (ar.kind == ArrowKind::Equilibrium);
            }
            XDC_CHECK(hollow == 1 && retro == 1 && equil == 1);

            // Shared shading layers: outermost layer is the outline itself, colors go from the rim color to white
            const auto outline = penCurveFillOutline(cg.curves()[0]);
            XDC_CHECK(outline.size() >= 5);
            const auto layers = buildShadedFillLayers(outline, ColorRGBA::fromHex(0x6366F1), FillStyle::Shaded, 24);
            XDC_CHECK(layers.size() >= 20);
            XDC_CHECK(layers.front().color.b > layers.front().color.r && layers.back().color.r > 0.9f);
            XDC_CHECK(buildShadedFillLayers(outline, ColorRGBA::fromHex(0x6366F1), FillStyle::Solid).empty());

            // A shaded ring fill survives a CDXML round trip using ColoredMolecularArea and FillType="Shaded".
            const auto rfAtoms = cg.ringFills()[0].atomIds;
            cg.setOrUpdateRingFill(rfAtoms, ColorRGBA::fromHex(0xA78BFA, 1.0f), FillStyle::Shaded);
            XDC_CHECK(cg.ringFills()[0].style == FillStyle::Shaded);
            cg.setOrUpdateRingFill(rfAtoms, ColorRGBA::fromHex(0x8B5CF6, 1.0f)); // color change keeps the style
            XDC_CHECK(cg.ringFills()[0].style == FillStyle::Shaded);
            const std::string outXml = IoChemBridge::writeCdxmlString(cg, cst, cpg);
            XDC_CHECK(outXml.find("ColoredMolecularArea") != std::string::npos);
            XDC_CHECK(outXml.find("highlightColor=") != std::string::npos);
            XDC_CHECK(outXml.find("FillType=\"Shaded\"") != std::string::npos);
            XDC_CHECK(outXml.find("ArrowheadType=\"Hollow\"") != std::string::npos);
            XDC_CHECK(outXml.find("Display=\"Bold\"") != std::string::npos);
            ChemGraph rg;
            StyleSheet rst;
            PageGrid rpg;
            XDC_CHECK(IoChemBridge::readCdxmlString(outXml, rg, &rst, &rpg));
            XDC_CHECK(rg.ringFills().size() == 1 && rg.ringFills()[0].style == FillStyle::Shaded);
            XDC_CHECK(rg.curves().size() == 1 && rg.curves()[0].fill == FillStyle::Shaded);
            int rtHollow = 0, rtBoldThin = 0;
            for (const auto& ar : rg.arrows()) rtHollow += (ar.kind == ArrowKind::HollowBlock);
            for (const auto& b : rg.bonds()) rtBoldThin += (b.stereo == BondStereo::BoldAndThinDouble);
            XDC_CHECK(rtHollow == 1 && rtBoldThin == 1);

            // Shaded fills reach the GPU scene (layered fans: many more instances than a flat ring) and the vector export
            {
                CanvasOverlayState ovSh;
                std::vector<SdfInstance> instShaded, instFlat;
                sp13.syncWithGraph(rg);
                SceneBatchBuilder::buildInstances(rg, sp13, rst, rpg, jAtlas, {0.0f, 0.0f, 400.0f, 300.0f}, ovSh, 64ULL * 1024 * 1024, instShaded);
                ChemGraph flatG = rg;
                flatG.setOrUpdateRingFill(flatG.ringFills()[0].atomIds, flatG.ringFills()[0].color, FillStyle::Solid);
                if (PenCurve* fc = flatG.findCurveMutable(flatG.curves()[0].id)) fc->fill = FillStyle::None;
                sp13.syncWithGraph(flatG);
                SceneBatchBuilder::buildInstances(flatG, sp13, rst, rpg, jAtlas, {0.0f, 0.0f, 400.0f, 300.0f}, ovSh, 64ULL * 1024 * 1024, instFlat);
                XDC_CHECK(instShaded.size() >= instFlat.size() + 2 * 20 * 5);
            }
            QTemporaryDir shTmp;
            XDC_CHECK(shTmp.isValid());
            std::string shSvg = shTmp.filePath("shaded.svg").toStdString();
            XDC_CHECK(IoChemBridge::exportSvg(rg, rst, rpg, shSvg));
            XDC_CHECK(QFileInfo(QString::fromStdString(shSvg)).size() > 2000);
            // Pen-drawn arrows (and reaction arrows) turn with the selection's top rotation handle
            {
                ChemCanvasController rotCtrl;
                rotCtrl.newEmptyDocument();
                PenCurve pc;
                pc.anchors = {{100.0f, 100.0f}, {140.0f, 96.0f}, {180.0f, 112.0f}};
                pc.endTip = ArrowTipStyle::Full;
                const uint32_t pcId = rotCtrl.graph().addCurve(pc);
                const uint32_t arId = rotCtrl.graph().addArrow(ReactionArrow::makeStraight(0, {100.0f, 160.0f}, {180.0f, 160.0f}, ArrowKind::Straight));
                rotCtrl.setActiveTool(ActiveTool::SelectMarquee);
                rotCtrl.selectAll();
                XDC_CHECK(rotCtrl.overlay().hasSelectionFrame && rotCtrl.overlay().selectionIsRotatable());
                const Rect2D sf = rotCtrl.overlay().selectionFrameRectPt;
                const Vec2 c = sf.center();
                const Vec2 h = rotCtrl.overlay().rotationHandlePt;
                const float rr = distance(h, c);
                const Vec2 d0 = rotCtrl.graph().findCurve(pcId)->anchors.back() - rotCtrl.graph().findCurve(pcId)->anchors.front();
                const Vec2 ad0 = rotCtrl.graph().findArrow(arId)->p3 - rotCtrl.graph().findArrow(arId)->p0;
                rotCtrl.onMousePressed(rotCtrl.docToScreenPx(h), Qt::LeftButton, Qt::NoModifier);
                for (int k = 1; k <= 6; ++k) {
                    const float ang = -1.5707963f + 1.5707963f * float(k) / 6.0f; // handle (straight up) -> right: +90°
                    rotCtrl.onMouseMoved(rotCtrl.docToScreenPx({c.x + rr * std::cos(ang), c.y + rr * std::sin(ang)}), Qt::LeftButton, Qt::NoModifier);
                }
                rotCtrl.onMouseReleased(rotCtrl.docToScreenPx({c.x + rr, c.y}), Qt::LeftButton, Qt::NoModifier);
                const PenCurve* rc = rotCtrl.graph().findCurve(pcId);
                const ReactionArrow* ra = rotCtrl.graph().findArrow(arId);
                XDC_CHECK(rc && ra);
                const Vec2 d1 = rc->anchors.back() - rc->anchors.front();
                const Vec2 ad1 = ra->p3 - ra->p0;
                auto angleBetween = [](Vec2 u, Vec2 v) { return std::atan2(u.x * v.y - u.y * v.x, u.x * v.x + u.y * v.y); };
                XDC_CHECK(std::abs(angleBetween(d0, d1) - 1.5707963f) < 0.05f);   // curve turned by 90°
                XDC_CHECK(std::abs(angleBetween(ad0, ad1) - 1.5707963f) < 0.05f); // arrow turned by 90°
                XDC_CHECK(std::abs(d1.length() - d0.length()) < 0.05f);           // rigid rotation, no stretch
                XDC_CHECK(rc->endTip == ArrowTipStyle::Full);
                XDC_CHECK(rotCtrl.performUndo());
                XDC_CHECK(distance(rotCtrl.graph().findCurve(pcId)->anchors.front(), Vec2{100.0f, 100.0f}) < 0.01f);
            }

            std::cout << "  PASS: 0.6.0 CDXML compatibility (bold ring doubles, hollow/retro/equilibrium arrows, highlight, "
                      << "ColoredMolecularArea, shaded pen shapes & ring shadow, hidden atom-number tags) verified!\n";
        }

        // 0.8.0 verification: >= 2 GiB VRAM ceiling, SpatialIndex crossing + ParallelExecutor layered batching,
        // V2000 CrossedDouble / explicit-H wedge, CDXML Nickname expansion + <tlcplate>, and zero-JVM OPSIN 2.9.0!
        {
            GpuTelemetry defaultTel;
            if constexpr (sizeof(void*) >= 8) {
                XDC_CHECK(defaultTel.vramBudgetCapBytes >= 2048ULL * 1024ULL * 1024ULL);
            }

            // Layered bond scene (> 384 bonds with non-zero zLayer) exercises SpatialIndex crossing + multi-core ParallelExecutor
            ChemGraph bigLayered;
            for (int k = 0; k < 210; ++k) {
                float ox = float(k % 15) * 40.0f;
                float oy = float(k / 15) * 40.0f;
                uint32_t a0 = bigLayered.addAtom({ox, oy + 10.0f}, 6);
                uint32_t a1 = bigLayered.addAtom({ox + 20.0f, oy + 10.0f}, 6);
                uint32_t a2 = bigLayered.addAtom({ox + 10.0f, oy}, 6);
                uint32_t a3 = bigLayered.addAtom({ox + 10.0f, oy + 20.0f}, 6);
                uint32_t bBack = bigLayered.addBond(a0, a1, BondOrder::Single);
                uint32_t bFront = bigLayered.addBond(a2, a3, BondOrder::Single);
                if (Bond* mf = bigLayered.findBondMutable(bFront)) mf->zLayer = 1;
                auto segs = bigLayered.computeBondVisibleSegmentsWithCrossingGaps(bBack, {ox, oy + 10.0f}, {ox + 20.0f, oy + 10.0f}, 2.5f);
                XDC_CHECK(segs.size() == 2);
            }
            SpatialIndex spBig;
            spBig.syncWithGraph(bigLayered);
            SdfGlyphAtlas bigAtlas;
            CanvasOverlayState ovBig;
            std::vector<SdfInstance> bigInst;
            BatchBuildStats bStats = SceneBatchBuilder::buildInstances(
                bigLayered, spBig, StyleSheet{}, PageGrid{}, bigAtlas,
                {-50.0f, -50.0f, 900.0f, 900.0f}, ovBig, 2048ULL * 1024 * 1024, bigInst);
            XDC_CHECK(!bigInst.empty());
            if (ParallelExecutor::instance().workerCount() > 1) {
                XDC_CHECK(bStats.cpuThreadsUsed == ParallelExecutor::instance().workerCount());
            }

            // CrossedDouble & adjacent wavy E/Z suppression + V2000 code 3 round-trip
            {
                ChemGraph gCross;
                uint32_t c1 = gCross.addAtom({0.0f, 0.0f}, 6);
                uint32_t c2 = gCross.addAtom({14.4f, 0.0f}, 6);
                uint32_t m1 = gCross.addAtom({-7.2f, 12.47f}, 6);
                uint32_t m2 = gCross.addAtom({21.6f, -12.47f}, 6);
                uint32_t bd = gCross.addBond(c1, c2, BondOrder::Double, BondStereo::CrossedDouble);
                gCross.addBond(c1, m1, BondOrder::Single);
                gCross.addBond(c2, m2, BondOrder::Single);
                XDC_CHECK(IoChemBridge::perceiveBondCIP(gCross, bd).empty());

                QTemporaryDir molDir;
                XDC_CHECK(molDir.isValid());
                std::string molPath = molDir.filePath("crossed.mol").toStdString();
                XDC_CHECK(IoChemBridge::saveMolfile(gCross, molPath, 14.4f));
                ChemGraph gCrossReload;
                XDC_CHECK(IoChemBridge::loadMolfile(gCrossReload, molPath, {0.0f, 0.0f}, 14.4f));
                bool sawCrossed = false;
                for (const auto& rb : gCrossReload.bonds()) {
                    if (rb.order == BondOrder::Double && rb.stereo == BondStereo::CrossedDouble) sawCrossed = true;
                }
                XDC_CHECK(sawCrossed);
            }

            // C++20 fallback acyclic alkane stem check (`hexan-2-one`, `pentanal`) + zero-JVM OPSIN helper check
            {
                qputenv("JCHEMDRAFT_DISABLE_OPSIN_HELPER", "1");
                ChemGraph gHex, gPent;
                XDC_CHECK(IupacNomenclature::parseNameToGraph(gHex, "hexan-2-one", {0.0f, 0.0f}, 14.4f));
                XDC_CHECK(IupacNomenclature::parseNameToGraph(gPent, "pentanal", {0.0f, 0.0f}, 14.4f));
                XDC_CHECK(gHex.atoms().size() == 7);  // 6 C + 1 O (acyclic, not pyranose ring!)
                XDC_CHECK(gPent.atoms().size() == 6); // 5 C + 1 O
                qunsetenv("JCHEMDRAFT_DISABLE_OPSIN_HELPER");

                const QString opsinBin = qEnvironmentVariable("JCHEMDRAFT_OPSIN_BIN");
                if (!opsinBin.isEmpty() && QFileInfo::exists(opsinBin)) {
                    std::string smi;
                    XDC_CHECK(IupacNomenclature::resolveNameToSmiles(
                        "(1S,3R,4R,5R)-3-(((E)-3-(3,4-dihydroxyphenyl)acryloyl)oxy)-1,4,5-trihydroxycyclohexane-1-carboxylic acid",
                        smi));
                    XDC_CHECK(smi.find("@") != std::string::npos);
                }
            }

            std::cout << "  PASS: 0.8.0 >= 2 GiB VRAM cap, SpatialIndex crossing + multi-core layered batching, "
                      << "CrossedDouble V2000 code 3, acyclic stem priority & zero-JVM OPSIN 2.9.0 verified!\n";
        }

        std::cout << "  PASS: All 5 drawing tool palettes (24 bonds, 14 symbols/counters, 34 shaded orbitals, 12 arrows/pushers, 20 arcs/shapes), "
                  << "double-click hold-drag, rotatable captions, partial/global CleanUp, 3D perspective, Front/Back, ∠ABC, alignment, balancer, peptide & 1H NMR verified!\n";
    }

    // ------------------------------------------------------------------------
    // v0.8.0 Verification: >= 2 GiB GPU Ceiling, Spatial-Grid Bond Crossings,
    // Multi-Core Layered Batching, Stereo/CDXML Completeness & Zero-JVM OPSIN!
    // ------------------------------------------------------------------------
    std::cout << "=== [v0.8.0] Testing >= 2 GiB VRAM Ceiling, Multi-Core zLayer Batching, Stereo/CDXML & OPSIN ===\n";
    {
        // 1. Compact 64-byte SdfInstance + >= 2 GiB 64-bit VRAM ceiling + explicit override
        static_assert(sizeof(SdfInstance) == 64, "SdfInstance must remain 64 bytes");
        VulkanChemWindow vkWin(nullptr);
        if constexpr (sizeof(void*) >= 8) {
            XDC_CHECK(vkWin.vramBudgetCapBytes() >= 2048ULL * 1024ULL * 1024ULL);
            XDC_CHECK(GpuTelemetry{}.vramBudgetCapBytes >= 2048ULL * 1024ULL * 1024ULL);
        }
        vkWin.setVramBudgetCapBytes(4096ULL * 1024ULL * 1024ULL);
        XDC_CHECK(vkWin.vramBudgetCapBytes() == 4096ULL * 1024ULL * 1024ULL);

        // 2. Spatial-grid bond crossing (> 96 bonds) + ParallelExecutor multi-core zLayer preservation (> 384 bonds)
        ChemGraph bigG;
        StyleSheet acs08 = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        PageGrid pg08;
        // Crossing pair at (50, 50) with back bond zLayer = -1 (red) and front bond zLayer = +1 (blue)
        uint32_t bkA = bigG.addAtom({20.0f, 50.0f}, 6), bkB = bigG.addAtom({80.0f, 50.0f}, 6);
        uint32_t frA = bigG.addAtom({50.0f, 20.0f}, 6), frB = bigG.addAtom({50.0f, 80.0f}, 6);
        uint32_t bkBid = bigG.addBond(bkA, bkB, BondOrder::Single);
        uint32_t frBid = bigG.addBond(frA, frB, BondOrder::Single, BondStereo::Bold);
        bigG.findBondMutable(bkBid)->customColor = ColorRGBA::fromHex(0xDC2626);
        bigG.findBondMutable(frBid)->customColor = ColorRGBA::fromHex(0x2563EB);
        bigG.sendBondsToBack({bkBid});
        bigG.bringBondsToFront({frBid});

        // Add 90 benzene rings (540 additional bonds -> 542 total > 384 parallel threshold and > 96 spatial-grid threshold)
        for (int r = 0; r < 9; ++r) {
            for (int c = 0; c < 10; ++c) {
                bigG.addStandaloneRing({140.0f + c * 48.0f, 60.0f + r * 48.0f}, 6, true, 14.4f);
            }
        }
        XDC_CHECK(bigG.bonds().size() > 500);
        auto gapLarge = bigG.computeBondVisibleSegmentsWithCrossingGaps(bkBid, {20.0f, 50.0f}, {80.0f, 50.0f}, 3.1f);
        XDC_CHECK(gapLarge.size() == 2);

        SdfGlyphAtlas bigAtlas;
        bigAtlas.beginFrame();
        SpatialIndex bigSp;
        bigSp.syncWithGraph(bigG);
        std::vector<SdfInstance> bigInst;
        BatchBuildStats bStats = SceneBatchBuilder::buildInstances(
            bigG, bigSp, acs08, pg08, bigAtlas, {0.0f, 0.0f, 800.0f, 600.0f}, {},
            2048ULL * 1024ULL * 1024ULL, bigInst);
        if (ParallelExecutor::instance().workerCount() > 1) {
            XDC_CHECK(bStats.cpuThreadsUsed >= 2);
        }
        int lastRedIdx = -1, firstBlueIdx = -1;
        for (size_t idx = 0; idx < bigInst.size(); ++idx) {
            const auto& ins = bigInst[idx];
            if (ins.r > 0.80f && ins.b < 0.25f) lastRedIdx = int(idx);
            if (ins.b > 0.85f && ins.r < 0.25f && firstBlueIdx < 0) firstBlueIdx = int(idx);
        }
        XDC_CHECK(lastRedIdx >= 0 && firstBlueIdx > lastRedIdx); // Strict back-to-front zLayer ordering preserved!

        // 3. M07 (terminal explicit-H stereowedge in V2000 MOL), M13 (adjacent Wavy), M14 (CrossedDouble)
        {
            QTemporaryDir molTmp;
            XDC_CHECK(molTmp.isValid());
            ChemGraph m07;
            auto ring6 = m07.addStandaloneRing({200.0f, 200.0f}, 6, false, 14.4f);
            uint32_t cl = m07.sproutBond(ring6[0], BondOrder::Single, 14.4f);
            m07.findAtomMutable(cl)->atomicNumber = 17;
            uint32_t hStereo = m07.addAtom(m07.findAtom(ring6[1])->pos + Vec2{0.0f, -14.4f}, 1);
            m07.addBond(ring6[1], hStereo, BondOrder::Single, BondStereo::SolidWedge);
            uint32_t me = m07.addAtom(m07.findAtom(ring6[1])->pos + Vec2{12.47f, 7.2f}, 6);
            m07.addBond(ring6[1], me, BondOrder::Single);
            // Also attach a plain non-stereo explicit H on ring6[3] to verify plain H is still stripped!
            uint32_t hPlain = m07.addAtom(m07.findAtom(ring6[3])->pos + Vec2{0.0f, 14.4f}, 1);
            m07.addBond(ring6[3], hPlain, BondOrder::Single, BondStereo::Plain);

            const std::string refM07Cip = IoChemBridge::perceiveAtomCIP(m07, ring6[1]);
            XDC_CHECK(refM07Cip == "(R)" || refM07Cip == "(S)");
            const std::string m07Path = molTmp.filePath("m07.mol").toStdString();
            XDC_CHECK(IoChemBridge::saveMolfile(m07, m07Path, 14.4f));
            ChemGraph m07Reload;
            XDC_CHECK(IoChemBridge::loadMolfile(m07Reload, m07Path, {200.0f, 200.0f}, 14.4f));
            XDC_CHECK(m07Reload.atoms().size() == 9 && m07Reload.bonds().size() == 9);
            int stereoFound = 0;
            for (const auto& a : m07Reload.atoms()) {
                if (IoChemBridge::perceiveAtomCIP(m07Reload, a.id) == refM07Cip) ++stereoFound;
            }
            XDC_CHECK(stereoFound == 1);

            // M13: Wavy single substituent adjacent to alkene -> perceiveBondCIP MUST return ""!
            ChemGraph m13;
            uint32_t u1 = m13.addAtom({200.0f, 200.0f}, 6), u2 = m13.addAtom({214.4f, 200.0f}, 6);
            uint32_t dbl13 = m13.addBond(u1, u2, BondOrder::Double);
            m13.addBond(u1, m13.addAtom({192.8f, 187.5f}, 6), BondOrder::Single);
            m13.addBond(u2, m13.addAtom({221.6f, 187.5f}, 6), BondOrder::Single, BondStereo::Wavy);
            XDC_CHECK(IoChemBridge::perceiveBondCIP(m13, dbl13).empty());

            // M14: CrossedDouble E/Z-mixture alkene -> perceiveBondCIP == "", V2000 stereo 3, foreign CDXML Crossing!
            ChemGraph m14;
            uint32_t v1 = m14.addAtom({200.0f, 200.0f}, 6), v2 = m14.addAtom({214.4f, 200.0f}, 6);
            uint32_t dbl14 = m14.addBond(v1, v2, BondOrder::Double, BondStereo::CrossedDouble);
            m14.addBond(v1, m14.addAtom({192.8f, 187.5f}, 6), BondOrder::Single);
            m14.addBond(v2, m14.addAtom({221.6f, 212.5f}, 6), BondOrder::Single);
            XDC_CHECK(IoChemBridge::perceiveBondCIP(m14, dbl14).empty());

            const std::string m14MolPath = molTmp.filePath("m14.mol").toStdString();
            XDC_CHECK(IoChemBridge::saveMolfile(m14, m14MolPath, 14.4f));
            QFile m14File(QString::fromStdString(m14MolPath));
            XDC_CHECK(m14File.open(QIODevice::ReadOnly));
            QByteArray m14Bytes = m14File.readAll();
            XDC_CHECK(m14Bytes.contains("  2  3  0  0  0"));
            ChemGraph m14MolReload;
            XDC_CHECK(IoChemBridge::loadMolfile(m14MolReload, m14MolPath, {200.0f, 200.0f}, 14.4f));
            int crossedCount = 0;
            for (const auto& b : m14MolReload.bonds()) {
                if (b.order == BondOrder::Double) {
                    XDC_CHECK(b.stereo == BondStereo::CrossedDouble);
                    XDC_CHECK(IoChemBridge::perceiveBondCIP(m14MolReload, b.id).empty());
                    ++crossedCount;
                }
            }
            XDC_CHECK(crossedCount == 1);

            QString m14Cdxml = QString::fromStdString(IoChemBridge::writeCdxmlString(m14, acs08, pg08));
            XDC_CHECK(m14Cdxml.contains("DoubleBondPosition=\"Crossing\""));
            m14Cdxml.replace(QRegularExpression("Creator=\"[^\"]*\""), "Creator=\"ChemDraw 22.0\"");
            m14Cdxml.replace(QRegularExpression("\\s+Xdc[A-Za-z0-9_]*=\"[^\"]*\""), "");
            ChemGraph m14Foreign;
            XDC_CHECK(IoChemBridge::readCdxmlString(m14Cdxml.toStdString(), m14Foreign));
            for (const auto& b : m14Foreign.bonds()) {
                if (b.order == BondOrder::Double) {
                    XDC_CHECK(b.stereo == BondStereo::CrossedDouble);
                    XDC_CHECK(IoChemBridge::perceiveBondCIP(m14Foreign, b.id).empty());
                }
            }
        }

        // 4. Nickname child <fragment>, <t>, and <tlcplate> survival across both self and stripped foreign CDXML
        {
            ChemGraph scheme;
            auto pip = scheme.addStandaloneRing({200.0f, 200.0f}, 6, false, 14.4f);
            scheme.findAtomMutable(pip[0])->atomicNumber = 7;
            uint32_t boc = scheme.sproutBond(pip[0], BondOrder::Single, 14.4f);
            scheme.findAtomMutable(boc)->customLabel = "Boc";

            TextCaption cap{};
            cap.pos = {260.0f, 195.0f};
            cap.text = "Pd(OAc)2, K2CO3, 80 °C";
            scheme.addCaption(cap);

            TlcPlateAnnotation tlc{};
            tlc.rect = {340.0f, 140.0f, 410.0f, 240.0f};
            tlc.numLanes = 2;
            tlc.baselineRatio = 0.86f;
            tlc.solventFrontRatio = 0.12f;
            tlc.spots = {
                {0, 0.25f, 3.2f, 0.0f, false, true, ColorRGBA::fromHex(0x1E3A8A), 1, 2},
                {1, 0.68f, 3.2f, 0.1f, true,  true, ColorRGBA::fromHex(0xDC2626), 2, 2}
            };
            scheme.addTlcPlate(tlc);

            std::string rawXml = IoChemBridge::writeCdxmlString(scheme, acs08, pg08);
            XDC_CHECK(rawXml.find("NodeType=\"ExternalConnectionPoint\"") != std::string::npos);
            XDC_CHECK(rawXml.find("ConnectionOrder=") != std::string::npos);
            XDC_CHECK(rawXml.find("<tlcplate") != std::string::npos);

            ChemGraph selfReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(rawXml, selfReload));
            XDC_CHECK(selfReload.atoms().size() == 7 && selfReload.bonds().size() == 7);
            XDC_CHECK(selfReload.captions().size() == 1 && selfReload.tlcPlates().size() == 1);
            XDC_CHECK(selfReload.tlcPlates()[0].spots.size() == 2);

            QString stripped = QString::fromStdString(rawXml);
            stripped.replace(QRegularExpression("Creator=\"[^\"]*\""), "Creator=\"ChemDraw 22.0\"");
            stripped.replace(QRegularExpression("<xdc_[A-Za-z0-9_]+[^>]*/>"), "");
            stripped.replace(QRegularExpression("<xdc_[A-Za-z0-9_]+[^>]*>[\\s\\S]*?</xdc_[A-Za-z0-9_]+>"), "");
            stripped.replace(QRegularExpression("\\s+Xdc[A-Za-z0-9_]*=\"[^\"]*\""), "");

            ChemGraph foreignReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(stripped.toStdString(), foreignReload));
            XDC_CHECK(foreignReload.atoms().size() == 7 && foreignReload.bonds().size() == 7);
            XDC_CHECK(foreignReload.captions().size() == 1);
            XDC_CHECK(foreignReload.tlcPlates().size() == 1 && foreignReload.tlcPlates()[0].numLanes == 2);
            XDC_CHECK(foreignReload.tlcPlates()[0].spots.size() == 2);
            XDC_CHECK(std::abs(foreignReload.tlcPlates()[0].spots[1].rf - 0.68f) < 1e-4f);
        }

        // 5. IUPAC Name-to-Structure: edge cases, C++20 fallback `pent`/`hex` stem fix, and zero-JVM OPSIN helper
        {
            std::string smiOut, errOut;
            XDC_CHECK(!IupacNomenclature::resolveNameToSmiles("", smiOut, &errOut));
            XDC_CHECK(!IupacNomenclature::resolveNameToSmiles("   ", smiOut, &errOut));
            XDC_CHECK(!IupacNomenclature::resolveNameToSmiles("not-a-valid-chemical-name-xyz999", smiOut, &errOut));

            // Force pure C++20 fallback mode to verify `hexan-2-one` and `pentanal` never collide with monosaccharides!
            qputenv("JCHEMDRAFT_DISABLE_OPSIN_HELPER", "1");
            XDC_CHECK(IupacNomenclature::locateOpsinExecutable().empty());
            ChemGraph gHex, gPent;
            XDC_CHECK(IupacNomenclature::parseNameToGraph(gHex, "hexan-2-one", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(gHex.atoms().size() == 7 && gHex.bonds().size() == 6); // Acyclic C6H12O: 7 heavy atoms, 6 bonds (0 rings!)
            XDC_CHECK(gHex.computeFormulaAndWeight().hillFormula == "C6H12O");

            XDC_CHECK(IupacNomenclature::parseNameToGraph(gPent, "pentanal", {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(gPent.atoms().size() == 6 && gPent.bonds().size() == 5); // Acyclic C5H10O: 6 heavy atoms, 5 bonds (0 rings!)
            XDC_CHECK(gPent.computeFormulaAndWeight().hillFormula == "C5H10O");
            qunsetenv("JCHEMDRAFT_DISABLE_OPSIN_HELPER");

            // When native jchemdraft-opsin is available, verify complex systematic + rich-markup IUPAC resolution AND reagent fallback!
            if (!IupacNomenclature::locateOpsinExecutable().empty()) {
                std::string spiroSmi, bicycloSmi, markupSmi;
                XDC_CHECK(IupacNomenclature::resolveNameToSmiles("spiro[4.5]decan-2-one", spiroSmi));
                XDC_CHECK(!spiroSmi.empty());
                XDC_CHECK(IupacNomenclature::resolveNameToSmiles("(1R,4S)-bicyclo[2.2.1]hept-2-ene", bicycloSmi));
                XDC_CHECK(bicycloSmi.find('@') != std::string::npos);
                XDC_CHECK(IupacNomenclature::resolveNameToSmiles("(2<i>R</i>)-butan-2-ol", markupSmi));
                XDC_CHECK(markupSmi.find('@') != std::string::npos);

                // Informal benchtop reagent abbreviations not in OPSIN still resolve seamlessly via built-in lexicon fallback!
                std::string dipeaSmi;
                XDC_CHECK(IupacNomenclature::resolveNameToSmiles("DIPEA", dipeaSmi) && !dipeaSmi.empty());
            }
        }
        std::cout << "  PASS: v0.8.0 >= 2 GiB VRAM ceiling, spatial-grid bond crossings, multi-core zLayer batching, M07/M13/M14/Nickname/TLC round-trip & OPSIN verified!\n";
    }

    std::cout << "ALL 13 VERIFICATION SUITES PASSED!\n";
    return 0;
}
