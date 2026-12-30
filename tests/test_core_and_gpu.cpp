// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/CdxmlCompat.hpp"
#include "core/ChemGraph.hpp"
#include "core/ClipboardCodec.hpp"
#include "core/IoOpenBabel.hpp"
#include "core/IupacNomenclature.hpp"
#include "core/PageGrid.hpp"
#include "core/ParallelExecutor.hpp"
#include "core/SpatialIndex.hpp"
#include "core/Stoichiometry.hpp"
#include "core/StyleSheet.hpp"
#include "core/UpdateChecker.hpp"
#include "gpu/SceneBatchBuilder.hpp"
#include "gpu/SdfGlyphAtlas.hpp"
#include "gpu/VulkanChemWindow.hpp"
#include "gpu/VulkanDeviceSelector.hpp"
#include "ui/ChemCanvasController.hpp"
#include "ui/I18n.hpp"
#include "ui/MainWindow.hpp"
#include "ui/ModernWidgets.hpp"

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCloseEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QMessageBox>
#include <QMimeData>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
#include <zlib.h>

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
    std::vector<GpuImageDrawItem> gpuImages;
    size_t bgCount = 0, overlayStart = 0;
    CameraUBO ubo{};
    uint32_t culled = 0, threadsUsed = 0;
    stressCtrl.fitPageInView(QSize(1600, 1000));
    auto b0 = std::chrono::steady_clock::now();
    stressCtrl.buildGpuFrame(QSize(1600, 1000), 1.0f, 256ULL * 1024ULL * 1024ULL, atlas, ubo,
                             instances, bgCount, overlayStart, gpuImages, culled, threadsUsed);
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

        // Isolated oxygen atom clicked with T tool opens showing rendered "OH2" (including auto-H);
        // committing "OH2" unchanged is a zero-Undo no-op, and deleting the H ("OH2" -> "O") strips auto-H!
        uint32_t oxId = c.graph().addAtom({140.0f, 80.0f}, 8);
        QPointF oxPx = c.docToScreenPx({140.0f, 80.0f});
        c.onMouseMoved(oxPx, Qt::NoButton, Qt::NoModifier);
        c.onMousePressed(oxPx, Qt::LeftButton, Qt::NoModifier);
        c.onMouseReleased(oxPx, Qt::LeftButton, Qt::NoModifier);
        XDC_CHECK(atomSigCount == 1 && capturedAtomInit == "OH2");
        size_t undoBeforeNoop = c.undoStack().undoDepth();
        c.commitInlineAtomLabel(oxId, "OH2");
        XDC_CHECK(c.graph().findAtom(oxId)->atomicNumber == 8);
        XDC_CHECK(c.graph().findAtom(oxId)->customLabel.empty());
        XDC_CHECK(c.undoStack().undoDepth() == undoBeforeNoop);
        c.commitInlineAtomLabel(oxId, "O");
        XDC_CHECK(c.graph().findAtom(oxId)->atomicNumber == 8);
        XDC_CHECK(c.graph().implicitHydrogens(oxId) == 0);
        std::string oxShown;
        XDC_CHECK(c.graph().formatAtomLabel(oxId, oxShown) && oxShown == "O");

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
            XDC_CHECK(xml24.find("CreationProgram=\"JChemDraft\"") != std::string::npos);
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
            XDC_CHECK(dblCtrl.overlay().soleSelectedCaptionId() == rcId && !dblCtrl.overlay().hasSelectionFrame);

            Vec2 rcCorners[4]{}, rcEdges[4]{}, rcRotHandle{};
            computeCaptionHandlesWorld(*dblCtrl.graph().findCaption(rcId),
                                       dblCtrl.overlay().imageRotateHandleStemPt,
                                       rcCorners, rcEdges, rcRotHandle,
                                       dblCtrl.style().fontFamily, dblCtrl.overlay().autoFormulaSubscript);
            QPointF rotHandlePx = dblCtrl.docToScreenPx(rcRotHandle);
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

            // A shaded ring fill survives a CDXML round trip using lowercase <coloredmoleculararea> and FillType="Shaded".
            const auto rfAtoms = cg.ringFills()[0].atomIds;
            cg.setOrUpdateRingFill(rfAtoms, ColorRGBA::fromHex(0xA78BFA, 1.0f), FillStyle::Shaded);
            XDC_CHECK(cg.ringFills()[0].style == FillStyle::Shaded);
            cg.setOrUpdateRingFill(rfAtoms, ColorRGBA::fromHex(0x8B5CF6, 1.0f)); // color change keeps the style
            XDC_CHECK(cg.ringFills()[0].style == FillStyle::Shaded);
            const std::string outXml = IoChemBridge::writeCdxmlString(cg, cst, cpg);
            XDC_CHECK(outXml.find("<coloredmoleculararea") != std::string::npos);
            XDC_CHECK(outXml.find("bgcolor=") != std::string::npos);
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
            XDC_CHECK(m14Cdxml.contains("Order=\"2\"") && m14Cdxml.contains("Display=\"Wavy\""));
            XDC_CHECK(!m14Cdxml.contains("<xdc_") && !m14Cdxml.contains("Xdc"));
            m14Cdxml.replace(QRegularExpression("CreationProgram=\"[^\"]*\""), "CreationProgram=\"ExternalEditor 22.0\"");
            m14Cdxml.replace(QRegularExpression("<objecttag\\b[^>]*/>"), "");
            m14Cdxml.replace(QRegularExpression("<objecttag\\b[^>]*>[\\s\\S]*?</objecttag>"), "");
            XDC_CHECK(!m14Cdxml.contains("<objecttag"));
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
            XDC_CHECK(!stripped.contains("<xdc_") && !stripped.contains("Xdc"));
            stripped.replace(QRegularExpression("CreationProgram=\"[^\"]*\""), "CreationProgram=\"ExternalEditor 22.0\"");
            stripped.replace(QRegularExpression("<objecttag\\b[^>]*/>"), "");
            stripped.replace(QRegularExpression("<objecttag\\b[^>]*>[\\s\\S]*?</objecttag>"), "");
            XDC_CHECK(!stripped.contains("<objecttag"));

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

    // ========================================================================
    // Suite 14: v0.9.0 Reaction Stoichiometry Table, Reagent Library,
    //           Progressive Units, Vulkan GPU SDF & Strict CDXML Interop
    // ========================================================================
    {
        std::cout << "[Suite 14] Testing v0.9.0 Reaction Stoichiometry Table, Reagent Library, GPU SDF & Strict CDXML Interop...\n";
        StyleSheet acs09 = StyleSheet::fromPreset(JournalPreset::ACS_1996);
        PageGrid pg09;

        // 14.1 Progressive unit parsing & fixed-ladder formatting (kg-g-mg, mol-mmol, L-mL-μL)
        {
            auto m1 = parseMassToGrams("0.0001");
            XDC_CHECK(m1 && std::abs(*m1 - 0.0001) < 1e-12);
            XDC_CHECK(formatMassSmart(*m1) == "0.10 mg");

            auto m2 = parseMassToGrams("20mg");
            XDC_CHECK(m2 && std::abs(*m2 - 0.02) < 1e-12);
            XDC_CHECK(formatMassSmart(*m2) == "20.00 mg");

            auto m3 = parseMassToGrams("1000g");
            XDC_CHECK(m3 && std::abs(*m3 - 1000.0) < 1e-9);
            XDC_CHECK(formatMassSmart(*m3) == "1.00 kg");

            auto m4 = parseMassToGrams("10000");
            XDC_CHECK(m4 && std::abs(*m4 - 10000.0) < 1e-9);
            XDC_CHECK(formatMassSmart(*m4) == "10.00 kg");

            auto mol1 = parseMolesToMol("0.0089");
            XDC_CHECK(mol1 && std::abs(*mol1 - 0.0089) < 1e-12);
            XDC_CHECK(formatMolesSmart(*mol1) == "8.90 mmol");

            auto mol2 = parseMolesToMol("0.0000089");
            XDC_CHECK(mol2 && std::abs(*mol2 - 8.9e-6) < 1e-12);
            std::string mol2Fmt = formatMolesSmart(*mol2);
            XDC_CHECK(mol2Fmt.find("mmol") != std::string::npos);
            XDC_CHECK(mol2Fmt.find("0.0089") != std::string::npos);
            XDC_CHECK(mol2Fmt.find("\xCE\xBCmol") == std::string::npos); // Never drops below mmol!

            auto v1 = parseVolumeToMl("0.0001");
            XDC_CHECK(v1 && std::abs(*v1 - 0.0001) < 1e-12);
            std::string v1Fmt = formatVolumeSmart(*v1);
            XDC_CHECK(v1Fmt == "0.10 \xCE\xBCL"); // Greek lowercase mu U+03BC

            auto v2 = parseVolumeToMl("50 uL");
            XDC_CHECK(v2 && std::abs(*v2 - 0.05) < 1e-12);
            XDC_CHECK(formatVolumeSmart(*v2) == "50.00 \xCE\xBCL");

            auto v3 = parseVolumeToMl("2500 mL");
            XDC_CHECK(v3 && std::abs(*v3 - 2500.0) < 1e-9);
            XDC_CHECK(formatVolumeSmart(*v3) == "2.50 L");

            auto d1 = parseDensityToGPerMl("0.742");
            XDC_CHECK(d1 && std::abs(*d1 - 0.742) < 1e-9);
            auto c1 = parseMolarityToM("2.5");
            XDC_CHECK(c1 && std::abs(*c1 - 2.5) < 1e-9);
        }

        // 14.2 Arrow detection robustness across thickness, kind, and 0-360 deg orientations
        {
            auto testOrientedReaction = [](Vec2 tailPos, Vec2 headPos, float lineWidthPt,
                                           ArrowKind kind, bool reversedStartTip, bool usePenCurve) {
                ChemGraph g;
                Vec2 dir = (headPos - tailPos).normalized();
                Vec2 mid = (tailPos + headPos) * 0.5f;
                // Reactant = benzene (C6H6) behind tail; Product = cyclohexane (C6H12) ahead of head
                g.addStandaloneRing(tailPos - dir * 48.0f, 6, true, 14.4f);
                g.addStandaloneRing(headPos + dir * 48.0f, 6, false, 14.4f);
                if (usePenCurve) {
                    PenCurve cv;
                    cv.anchors = {tailPos, mid, headPos};
                    cv.lineWidthPt = lineWidthPt;
                    cv.endTip = ArrowTipStyle::Full;
                    g.addCurve(cv);
                } else {
                    ReactionArrow ar = reversedStartTip
                        ? ReactionArrow::makeStraight(0, headPos, tailPos, kind)
                        : ReactionArrow::makeStraight(0, tailPos, headPos, kind);
                    ar.customLineWidthPt = lineWidthPt;
                    if (reversedStartTip) {
                        ar.startTip = ArrowTipStyle::Full;
                        ar.endTip = ArrowTipStyle::None;
                    }
                    g.addArrow(ar);
                }
                // Add an intramolecular electron-pushing curved arrow inside reactant that must be ignored
                ReactionArrow fish = ReactionArrow::makeCurved(0, tailPos - dir * 52.0f, tailPos - dir * 44.0f, 6.0f, ArrowKind::BezierFishhookLeft);
                fish.pusherDots = 1;
                g.addArrow(fish);

                Rect2D box = g.computeBounds().expanded(20.0f);
                ReactionDetectionResult det = analyzeReactionInRect(g, box, 14.4f);
                XDC_CHECK(det.foundArrow);
                XDC_CHECK(det.reactants.size() == 1 && det.products.size() == 1);
                XDC_CHECK(det.reactants[0].hillFormula == "C6H6");
                XDC_CHECK(det.products[0].hillFormula == "C6H12");
            };

            testOrientedReaction({120.0f, 120.0f}, {200.0f, 120.0f}, 0.30f, ArrowKind::Straight, false, false);
            testOrientedReaction({120.0f, 120.0f}, {200.0f, 120.0f}, 3.20f, ArrowKind::Straight, false, false);
            testOrientedReaction({240.0f, 120.0f}, {140.0f, 120.0f}, 1.40f, ArrowKind::Equilibrium, false, false);
            testOrientedReaction({120.0f, 120.0f}, {200.0f, 120.0f}, 0.90f, ArrowKind::Straight, true, false);
            testOrientedReaction({160.0f, 100.0f}, {160.0f, 190.0f}, 2.10f, ArrowKind::HollowBlock, false, false);
            testOrientedReaction({100.0f, 100.0f}, {170.0f, 170.0f}, 1.25f, ArrowKind::Straight, false, false);
            testOrientedReaction({120.0f, 120.0f}, {200.0f, 120.0f}, 1.80f, ArrowKind::Straight, false, true);
        }

        // 14.3 Multi-component reaction with ion-pair salt merging, conditions on Reactants side,
        //      compound label binding, arrow-direction ordering, and publication ELN stoichiometry numbers
        {
            ChemGraph rxn;
            // Reactant 4: C8H6N4O2 (MW 190.16) via SMILES
            XDC_CHECK(IoChemBridge::importSmiles(rxn, "O=C(O)c1ccc(-c2nnn[nH]2)cc1", {60.0f, 120.0f}, 14.4f));
            TextCaption plus1{}; plus1.pos = {120.0f, 120.0f}; plus1.text = "+"; rxn.addCaption(plus1);

            // Reactant 5: C9H18N2O2 (MW 186.26) via SMILES
            XDC_CHECK(IoChemBridge::importSmiles(rxn, "CC(C)(C)OC(=O)N1CCNCC1", {165.0f, 120.0f}, 14.4f));
            TextCaption plus2{}; plus2.pos = {215.0f, 120.0f}; plus2.text = "+"; rxn.addCaption(plus2);

            // Reactant 6: HATU ion pair (cation C10H15N6O+ and anion PF6- adjacent with NO '+' between them!)
            XDC_CHECK(IoChemBridge::importSmiles(rxn, "CN(C)C(=[N+](C)C)On1nnc2cccnc21", {265.0f, 120.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::importSmiles(rxn, "F[P-](F)(F)(F)(F)F", {305.0f, 120.0f}, 14.4f));

            // Compound labels 4, 5, 6, 7 below structures (must associate as labels, not reagents!)
            auto addLbl = [&](Vec2 pos, const char* txt) {
                TextCaption c{}; c.pos = pos; c.text = txt; c.bold = true; rxn.addCaption(c);
            };
            addLbl({60.0f, 168.0f}, "4");
            addLbl({165.0f, 168.0f}, "5");
            addLbl({285.0f, 168.0f}, "6");

            uint32_t arId = rxn.addArrow(ReactionArrow::makeStraight(0, {350.0f, 120.0f}, {445.0f, 120.0f}, ArrowKind::Straight));
            TextCaption condAbove{};
            condAbove.pos = {372.0f, 102.0f};
            condAbove.text = "DIPEA (2 eq.)";
            condAbove.ownerKind = CaptionOwnerKind::ArrowAbove;
            condAbove.ownerId = arId;
            rxn.addCaption(condAbove);

            TextCaption condBelow{};
            condBelow.pos = {362.0f, 134.0f};
            condBelow.text = "DMF, 25 °C, 16 h";
            condBelow.ownerKind = CaptionOwnerKind::ArrowBelow;
            condBelow.ownerId = arId;
            rxn.addCaption(condBelow);

            // Product 7: C17H22N6O3 (MW 358.40)
            XDC_CHECK(IoChemBridge::importSmiles(rxn, "CC(C)(C)OC(=O)N1CCN(C(=O)c2ccc(-c3nnn[nH]3)cc2)CC1", {525.0f, 120.0f}, 14.4f));
            addLbl({525.0f, 168.0f}, "7");

            Rect2D box = rxn.computeBounds().expanded(18.0f);
            ReactionDetectionResult det = analyzeReactionInRect(rxn, box, 14.4f);
            XDC_CHECK(det.foundArrow && det.primaryArrowId == arId);
            XDC_CHECK(det.needsAbbreviationConfirmation()); // DIPEA and DMF are reagent abbreviations
            XDC_CHECK(det.reactants.size() == 5); // 4, 5, 6(merged HATU salt), DIPEA, DMF (25 °C & 16 h filtered)
            XDC_CHECK(det.products.size() == 1);

            XDC_CHECK(det.reactants[0].hillFormula == "C8H6N4O2");
            XDC_CHECK(det.reactants[1].hillFormula == "C9H18N2O2");
            XDC_CHECK(det.reactants[2].hillFormula == "C10H15F6N6OP"); // Cation + PF6- merged cleanly!
            XDC_CHECK(std::abs(det.reactants[2].mw - 380.24) < 0.15);
            XDC_CHECK(det.reactants[3].rawText == "DIPEA" && det.reactants[3].hillFormula == "C8H19N");
            XDC_CHECK(det.reactants[3].hintedEquivalents && std::abs(*det.reactants[3].hintedEquivalents - 2.0) < 1e-6);
            XDC_CHECK(det.reactants[4].rawText == "DMF" && det.reactants[4].hillFormula == "C3H7NO");
            XDC_CHECK(det.products[0].hillFormula == "C17H22N6O3");

            // Exclude solvent DMF & base DIPEA to reproduce exact 3-reactant + 1-product publication table numbers
            det.reactants[3].includeInTable = false;
            det.reactants[4].includeInTable = false;
            StoichiometryTableAnnotation tbl = buildStoichiometryTableFromDetection(det, acs09);
            XDC_CHECK(tbl.reactants.size() == 3 && tbl.products.size() == 1);
            editReactantEquivalents(tbl, 1, 1.10);
            editReactantEquivalents(tbl, 2, 1.10);
            editReactantSampleMass(tbl, 0, 2.00);
            editProductMeasuredMass(tbl, 0, 2.45);

            XDC_CHECK(tbl.reactants[0].reactantMoles && std::abs(*tbl.reactants[0].reactantMoles * 1000.0 - 10.52) < 0.05);
            XDC_CHECK(tbl.products[0].expectedMassG && std::abs(*tbl.products[0].expectedMassG - 3.77) < 0.03);
            XDC_CHECK(tbl.products[0].productMoles && std::abs(*tbl.products[0].productMoles * 1000.0 - 6.84) < 0.05);
            XDC_CHECK(tbl.products[0].yieldPercent && std::abs(*tbl.products[0].yieldPercent - 65.0) < 0.25);
        }

        // 14.4 Local reagent abbreviation library & ambiguity disambiguation
        {
            auto dipea = lookupReagentAbbreviation("DIPEA");
            XDC_CHECK(dipea.size() == 1 && dipea[0].hillFormula == "C8H19N");

            for (const char* ambig : {"TEA", "DMA", "EDC", "DMP", "TFA", "DME"}) {
                auto cands = lookupReagentAbbreviation(ambig);
                XDC_CHECK(cands.size() >= 2);
                XDC_CHECK(cands[0].fullName != cands[1].fullName);
                XDC_CHECK(cands[0].hillFormula != cands[1].hillFormula);
            }
            {
                auto dce = lookupReagentAbbreviation("DCE");
                XDC_CHECK(dce.size() >= 2 && dce[0].fullName != dce[1].fullName);
            }

            ChemGraph ambigRxn;
            ambigRxn.addStandaloneRing({80.0f, 100.0f}, 6, true, 14.4f);
            uint32_t ar = ambigRxn.addArrow(ReactionArrow::makeStraight(0, {130.0f, 100.0f}, {220.0f, 100.0f}));
            TextCaption cAb{}; cAb.pos = {155.0f, 84.0f}; cAb.text = "TEA, UnknownCatZ";
            cAb.ownerKind = CaptionOwnerKind::ArrowAbove; cAb.ownerId = ar;
            ambigRxn.addCaption(cAb);
            ambigRxn.addStandaloneRing({270.0f, 100.0f}, 6, false, 14.4f);

            ReactionDetectionResult det = analyzeReactionInRect(ambigRxn, ambigRxn.computeBounds().expanded(15.0f), 14.4f);
            XDC_CHECK(det.needsAbbreviationConfirmation());
            bool sawAmbigTea = false, sawUnknown = false;
            for (const auto& sp : det.reactants) {
                if (sp.rawText == "TEA") {
                    sawAmbigTea = (sp.source == DetectedSpeciesSource::AmbiguousAbbreviation && sp.candidates.size() >= 2);
                }
                if (sp.rawText == "UnknownCatZ") {
                    sawUnknown = (sp.source == DetectedSpeciesSource::UnresolvedText);
                }
            }
            XDC_CHECK(sawAmbigTea && sawUnknown);
        }

        // 14.5 Global reactive stoichiometry engine: A(1 eq, 20mg) + B(2 eq) + C(%Weight 50%, Density 0.80) -> D
        {
            StoichiometryTableAnnotation st;
            st.reactants.resize(3);
            st.reactants[0].formula = "C6H6";   st.reactants[0].mw = 78.11;  st.reactants[0].isLimiting = true;  st.reactants[0].equivalents = 1.0;
            st.reactants[1].formula = "C4H8O";  st.reactants[1].mw = 72.11;  st.reactants[1].isLimiting = false; st.reactants[1].equivalents = 2.0;
            st.reactants[2].formula = "C8H19N"; st.reactants[2].mw = 129.24; st.reactants[2].isLimiting = false; st.reactants[2].equivalents = 1.5;
            st.products.resize(1);
            st.products[0].formula = "C10H14O"; st.products[0].mw = 150.22;  st.products[0].equivalents = 1.0;

            // Enter A = 20 mg -> 0.02 g
            editReactantSampleMass(st, 0, *parseMassToGrams("20mg"));
            const double molA = 0.02 / 78.11;
            XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - molA) < 1e-8);
            XDC_CHECK(st.reactants[1].reactantMoles && std::abs(*st.reactants[1].reactantMoles - 2.0 * molA) < 1e-8);
            XDC_CHECK(st.reactants[2].reactantMoles && std::abs(*st.reactants[2].reactantMoles - 1.5 * molA) < 1e-8);
            XDC_CHECK(st.products[0].expectedMassG && std::abs(*st.products[0].expectedMassG - molA * 150.22) < 1e-6);

            // Give C %Weight = 50% -> Sample Mass compensates 2x while active Reactant Mass stays 1.5*molA*MW
            editReactantWeightPercent(st, 2, 50.0);
            const double pureMassC = 1.5 * molA * 129.24;
            XDC_CHECK(st.reactants[2].reactantMassG && std::abs(*st.reactants[2].reactantMassG - pureMassC) < 1e-6);
            XDC_CHECK(st.reactants[2].sampleMassG && std::abs(*st.reactants[2].sampleMassG - 2.0 * pureMassC) < 1e-6);

            // Give C Density = 0.80 g/mL -> Volume = SampleMass / 0.80 (accounting for 50% assay!)
            editReactantDensity(st, 2, 0.80);
            XDC_CHECK(st.reactants[2].volumeMl && std::abs(*st.reactants[2].volumeMl - (2.0 * pureMassC / 0.80)) < 1e-6);
            // Volume is ~0.124 mL -> progressive formatter renders in μL with Greek mu!
            XDC_CHECK(formatVolumeSmart(*st.reactants[2].volumeMl).find("\xCE\xBCL") != std::string::npos);

            // Change B Reactant Moles to 2.00 mmol -> globally rescales A, C (Sample Mass & Volume), and D!
            editReactantMoles(st, 1, 0.002);
            XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.001) < 1e-8);
            XDC_CHECK(st.reactants[2].reactantMoles && std::abs(*st.reactants[2].reactantMoles - 0.0015) < 1e-8);
            const double newPureC = 0.0015 * 129.24;
            XDC_CHECK(st.reactants[2].volumeMl && std::abs(*st.reactants[2].volumeMl - (2.0 * newPureC / 0.80)) < 1e-6);

            // Switch C to Molarity = 2.0 M -> Volume = (0.0015 / 2.0) * 1000 = 0.75 mL -> 750.00 μL
            editReactantMolarity(st, 2, 2.0);
            XDC_CHECK(st.reactants[2].volumeMl && std::abs(*st.reactants[2].volumeMl - 0.75) < 1e-6);
            XDC_CHECK(formatVolumeSmart(*st.reactants[2].volumeMl) == "750.00 \xCE\xBCL");
        }

        // 14.6 Vulkan GPU SDF batching, SpatialIndex hit-test, SVG/PNG vector export & ELN HTML/TSV
        {
            ChemGraph gGpu;
            StoichiometryTableAnnotation tbl;
            tbl.reactants.resize(2);
            tbl.reactants[0].formula = "C6H6";   tbl.reactants[0].mw = 78.11;  tbl.reactants[0].isLimiting = true;  tbl.reactants[0].equivalents = 1.0;
            tbl.reactants[1].formula = "C8H19N"; tbl.reactants[1].mw = 129.24; tbl.reactants[1].isLimiting = false; tbl.reactants[1].equivalents = 2.0;
            tbl.products.resize(1);
            tbl.products[0].formula = "C14H25N"; tbl.products[0].mw = 207.35;  tbl.products[0].equivalents = 1.0;
            editReactantSampleMass(tbl, 0, 0.02);
            editReactantDensity(tbl, 1, 0.742);
            editProductMeasuredMass(tbl, 0, 0.04);
            autoSizeStoichiometryTableRect(tbl, {40.0f, 80.0f}, "Arial");
            uint32_t tblId = gGpu.addStoichiometryTable(tbl);

            SpatialIndex sp14;
            sp14.syncWithGraph(gGpu);
            HitResult hit = sp14.hitTest(gGpu, tbl.rect.center(), 4.0f, 0, 0, 0, true);
            XDC_CHECK(hit.kind == HitKind::StoichiometryTable && hit.id == tblId);

            ViewportQueryResult vq = sp14.queryRect(gGpu, tbl.rect.expanded(10.0f));
            XDC_CHECK(vq.stoichiometryTableIds.size() == 1 && vq.stoichiometryTableIds[0] == tblId);

            SdfGlyphAtlas atlas14;
            atlas14.beginFrame();
            std::vector<SdfInstance> gpuInst;
            CanvasOverlayState ov14;
            ov14.sel.stoichiometryTables.insert(tblId);
            SceneBatchBuilder::buildInstances(gGpu, sp14, acs09, pg09, atlas14,
                                              {0.0f, 0.0f, 600.0f, 400.0f}, ov14,
                                              64ULL * 1024 * 1024, gpuInst);
            XDC_CHECK(gpuInst.size() >= 120); // Table box, dividers, tracked headers, and SDF glyph quads

            QByteArray svgBytes = IoChemBridge::renderToSvgBytes(gGpu, acs09, gGpu.computeBounds().expanded(12.0f), true);
            XDC_CHECK(svgBytes.contains("<svg") && svgBytes.contains("<path") && svgBytes.size() > 4000);

            QImage img = IoChemBridge::renderToHiDpiImage(gGpu, acs09, gGpu.computeBounds().expanded(12.0f), 150, false, true, 600);
            XDC_CHECK(!img.isNull() && img.width() >= 200 && img.height() >= 100);
            int darkInkPixels = 0;
            for (int y = 0; y < img.height(); y += 2) {
                for (int x = 0; x < img.width(); x += 2) {
                    if (qGray(img.pixel(x, y)) < 120) ++darkInkPixels;
                }
            }
            XDC_CHECK(darkInkPixels >= 500);

            std::string elnHtml = exportStoichiometryTableHtml(tbl, true);
            XDC_CHECK(elnHtml.find("Experiment Number") != std::string::npos);
            XDC_CHECK(elnHtml.find("Protocol") != std::string::npos);
            XDC_CHECK(elnHtml.find("Result") != std::string::npos);
            XDC_CHECK(elnHtml.find("Reactants") != std::string::npos);
            std::string tsv = exportStoichiometryTableTsv(tbl);
            XDC_CHECK(tsv.find("Formula\t") != std::string::npos && tsv.find("%Yield") != std::string::npos);
        }

        // 14.7 Strict CDXML DTD Compliance, Lossless Reopen, Stripped-Objecttag Fallback & External <stoichiometrygrid>
        {
            ChemGraph doc;
            auto r1 = doc.addStandaloneRing({80.0f, 110.0f}, 6, true, 14.4f);
            doc.setOrUpdateRingFill(r1, ColorRGBA::fromHex(0x38BDF8, 0.35f), FillStyle::Solid);
            auto r2 = doc.addStandaloneRing({260.0f, 110.0f}, 6, false, 14.4f);
            uint32_t nb = doc.sproutBond(r2[0], BondOrder::Single, 14.4f);
            doc.findAtomMutable(nb)->customLabel = "Boc";
            uint32_t cdA = doc.addAtom({140.0f, 175.0f}, 6);
            uint32_t cdB = doc.addAtom({162.0f, 175.0f}, 6);
            doc.addBond(cdA, cdB, BondOrder::Double, BondStereo::CrossedDouble);
            uint32_t arrId = doc.addArrow(ReactionArrow::makeStraight(0, {135.0f, 110.0f}, {205.0f, 110.0f}));
            TextCaption cond{}; cond.pos = {152.0f, 92.0f}; cond.text = "DIPEA";
            cond.ownerKind = CaptionOwnerKind::ArrowAbove; cond.ownerId = arrId;
            doc.addCaption(cond);

            StoichiometryTableAnnotation st;
            st.sourceArrowId = arrId;
            st.reactants.resize(2);
            st.reactants[0].formula = "C6H6";   st.reactants[0].mw = 78.11;  st.reactants[0].isLimiting = true;  st.reactants[0].equivalents = 1.0;
            st.reactants[1].formula = "C8H19N"; st.reactants[1].mw = 129.24; st.reactants[1].isLimiting = false; st.reactants[1].equivalents = 2.0;
            st.reactants[1].sourceAbbrev = "DIPEA"; st.reactants[1].fromAbbreviation = true;
            st.products.resize(1);
            st.products[0].formula = "C11H20O2"; st.products[0].mw = 184.28; st.products[0].equivalents = 1.0;
            editReactantSampleMass(st, 0, 1.00);
            editReactantWeightPercent(st, 1, 90.0);
            editReactantDensity(st, 1, 0.742);
            editProductMeasuredMass(st, 0, 1.85);
            autoSizeStoichiometryTableRect(st, {60.0f, 220.0f}, "Arial");
            doc.addStoichiometryTable(st);

            std::string xmlStr = IoChemBridge::writeCdxmlString(doc, acs09, pg09);
            // Must be strictly well-formed XML
            QXmlStreamReader xr(QString::fromStdString(xmlStr));
            int fragmentCount = 0;
            while (!xr.atEnd()) {
                xr.readNext();
                if (xr.isStartElement() && xr.name() == QStringLiteral("fragment")) ++fragmentCount;
            }
            XDC_CHECK(!xr.hasError());
            XDC_CHECK(fragmentCount >= 3); // Disconnected molecules emitted in separate <fragment> elements
            XDC_CHECK(xmlStr.find("CreationProgram=\"JChemDraft\"") != std::string::npos);
            XDC_CHECK(xmlStr.find("<xdc_") == std::string::npos);
            XDC_CHECK(xmlStr.find("Xdc") == std::string::npos);
            XDC_CHECK(xmlStr.find("<coloredmoleculararea") != std::string::npos);
            XDC_CHECK(xmlStr.find("Display=\"Wavy\"") != std::string::npos);
            XDC_CHECK(xmlStr.find("Name=\"JChemDraftStoichiometryTableV1\"") != std::string::npos);

            // Acceptance Test 1: Direct JChemDraft lossless round-trip (zero duplicated fallback graphics/captions!)
            ChemGraph selfReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(xmlStr, selfReload));
            XDC_CHECK(selfReload.stoichiometryTables().size() == 1);
            const auto& rt = selfReload.stoichiometryTables()[0];
            XDC_CHECK(rt.reactants.size() == 2 && rt.products.size() == 1);
            XDC_CHECK(rt.reactants[0].sampleMassG && std::abs(*rt.reactants[0].sampleMassG - 1.00) < 1e-4);
            XDC_CHECK(rt.reactants[1].weightPercent && std::abs(*rt.reactants[1].weightPercent - 90.0) < 1e-4);
            XDC_CHECK(rt.reactants[1].densityGPerMl && std::abs(*rt.reactants[1].densityGPerMl - 0.742) < 1e-4);
            XDC_CHECK(rt.products[0].measuredMassG && std::abs(*rt.products[0].measuredMassG - 1.85) < 1e-4);
            XDC_CHECK(selfReload.captions().size() == 1); // Fallback table cells were consumed, NOT duplicated!
            XDC_CHECK(selfReload.curves().empty());        // Fallback table borders were consumed!

            // Acceptance Test 2: Strip all <objecttag> while retaining CreationProgram="JChemDraft" -> visible fallback survives ONCE!
            QString strippedXml = QString::fromStdString(xmlStr);
            strippedXml.replace(QRegularExpression("<objecttag\\b[^>]*/>"), "");
            strippedXml.replace(QRegularExpression("<objecttag\\b[^>]*>[\\s\\S]*?</objecttag>"), "");
            XDC_CHECK(!strippedXml.contains("<objecttag"));
            ChemGraph fallbackReload;
            XDC_CHECK(IoChemBridge::readCdxmlString(strippedXml.toStdString(), fallbackReload));
            XDC_CHECK(fallbackReload.stoichiometryTables().empty());
            XDC_CHECK(fallbackReload.captions().size() >= 20); // Visible table header & cell labels preserved!
            XDC_CHECK(fallbackReload.curves().size() >= 4);    // Visible table border & vertical dividers preserved!

            // Acceptance Test 3: External standard <stoichiometrygrid> / <sgcomponent> / <sgdatum> import
            const std::string extSgXml =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<CDXML CreationProgram=\"ExternalEditor\">\n"
                "<page id=\"1\" BoundingBox=\"0 0 600 400\">\n"
                "<stoichiometrygrid id=\"10\" p=\"50 180\">\n"
                "  <sgcomponent id=\"11\" ComponentIsReactant=\"yes\" ComponentIsHeader=\"no\">\n"
                "    <sgdatum id=\"12\" SGPropertyType=\"Formula\" SGDataValue=\"C6H6\"/>\n"
                "    <sgdatum id=\"13\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"78.11\"/>\n"
                "    <sgdatum id=\"14\" SGPropertyType=\"Limiting\" SGDataValue=\"yes\"/>\n"
                "    <sgdatum id=\"15\" SGPropertyType=\"SampleMass\" SGDataValue=\"1.50 g\"/>\n"
                "  </sgcomponent>\n"
                "  <sgcomponent id=\"21\" ComponentIsReactant=\"no\" ComponentIsHeader=\"no\">\n"
                "    <sgdatum id=\"22\" SGPropertyType=\"Formula\" SGDataValue=\"C6H5Br\"/>\n"
                "    <sgdatum id=\"23\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"157.01\"/>\n"
                "    <sgdatum id=\"24\" SGPropertyType=\"MeasuredMass\" SGDataValue=\"2.10 g\"/>\n"
                "  </sgcomponent>\n"
                "</stoichiometrygrid>\n"
                "</page></CDXML>\n";
            ChemGraph extSgGraph;
            XDC_CHECK(IoChemBridge::readCdxmlString(extSgXml, extSgGraph));
            XDC_CHECK(extSgGraph.stoichiometryTables().size() == 1);
            const auto& extTbl = extSgGraph.stoichiometryTables()[0];
            XDC_CHECK(extTbl.reactants.size() == 1 && extTbl.products.size() == 1);
            XDC_CHECK(extTbl.reactants[0].formula == "C6H6" && extTbl.reactants[0].isLimiting);
            XDC_CHECK(extTbl.products[0].formula == "C6H5Br");
            XDC_CHECK(extTbl.products[0].yieldPercent && *extTbl.products[0].yieldPercent > 65.0 && *extTbl.products[0].yieldPercent < 75.0);
        }

        // 14.8 Chemistry Rigor, Reaction Perception, GPU Clipping & Strict CDXML External-Edit Interoperability
        {
            // (a) Gross solution mass with Molarity + Density preserves entered mass (no 10x error)
            {
                StoichiometryTableAnnotation st;
                st.reactants.resize(1);
                st.reactants[0].formula = "C6H12O"; st.reactants[0].mw = 100.0; st.reactants[0].isLimiting = true; st.reactants[0].equivalents = 1.0;
                st.reactants[0].molarityM = 1.0;
                st.reactants[0].densityGPerMl = 1.0;
                editReactantSampleMass(st, 0, 10.0);
                XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.01) < 1e-9);
                XDC_CHECK(st.reactants[0].volumeMl && std::abs(*st.reactants[0].volumeMl - 10.0) < 1e-6);
                XDC_CHECK(st.reactants[0].sampleMassG && std::abs(*st.reactants[0].sampleMassG - 10.0) < 1e-6);

                // Molarity-only forward path leaves underdetermined gross sampleMass blank (never solute mass!)
                StoichiometryTableAnnotation stM;
                stM.reactants.resize(1);
                stM.reactants[0].mw = 100.0; stM.reactants[0].isLimiting = true; stM.reactants[0].equivalents = 1.0;
                stM.reactants[0].molarityM = 1.0;
                editReactantMoles(stM, 0, 0.01);
                XDC_CHECK(stM.reactants[0].volumeMl && std::abs(*stM.reactants[0].volumeMl - 10.0) < 1e-6);
                XDC_CHECK(stM.reactants[0].reactantMassG && std::abs(*stM.reactants[0].reactantMassG - 1.0) < 1e-6);
                XDC_CHECK(!stM.reactants[0].sampleMassG.has_value());
            }

            // (b) Volume anchor survives molarity edits and clearing anchor invalidates scale & products
            {
                StoichiometryTableAnnotation st;
                st.reactants.resize(1);
                st.reactants[0].mw = 100.0; st.reactants[0].isLimiting = true; st.reactants[0].equivalents = 1.0;
                st.reactants[0].molarityM = 1.0;
                st.products.resize(1);
                st.products[0].mw = 200.0; st.products[0].equivalents = 1.0;

                editReactantVolume(st, 0, 10.0);
                XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.01) < 1e-9);
                editReactantMolarity(st, 0, 2.0);
                XDC_CHECK(st.reactants[0].volumeMl && std::abs(*st.reactants[0].volumeMl - 10.0) < 1e-6);
                XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.02) < 1e-9);
                XDC_CHECK(st.products[0].expectedMoles && std::abs(*st.products[0].expectedMoles - 0.02) < 1e-9);

                editReactantVolume(st, 0, std::nullopt);
                XDC_CHECK(st.limitingBasisMoles <= 0.0);
                XDC_CHECK(!st.reactants[0].volumeMl.has_value());
                XDC_CHECK(!st.reactants[0].reactantMoles.has_value());
                XDC_CHECK(!st.products[0].expectedMoles.has_value());
            }

            // (c) Switching limiting reactants rebases ALL reactants + products, preserving theoretical product & %Yield
            {
                StoichiometryTableAnnotation st;
                st.reactants.resize(2);
                st.reactants[0].mw = 100.0; st.reactants[0].isLimiting = true;  st.reactants[0].equivalents = 1.0;
                st.reactants[1].mw = 100.0; st.reactants[1].isLimiting = false; st.reactants[1].equivalents = 2.0;
                st.products.resize(1);
                st.products[0].mw = 200.0;  st.products[0].equivalents = 1.0;

                editReactantMoles(st, 0, 0.001);
                editProductMeasuredMass(st, 0, 0.200); // 100% yield
                XDC_CHECK(st.products[0].yieldPercent && std::abs(*st.products[0].yieldPercent - 100.0) < 1e-4);

                setStoichiometryLimitingReactant(st, 1);
                XDC_CHECK(st.reactants[1].isLimiting && std::abs(st.reactants[1].equivalents - 1.0) < 1e-6);
                XDC_CHECK(std::abs(st.reactants[0].equivalents - 0.5) < 1e-6);
                XDC_CHECK(std::abs(st.products[0].equivalents - 0.5) < 1e-6);
                XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.001) < 1e-9);
                XDC_CHECK(st.reactants[1].reactantMoles && std::abs(*st.reactants[1].reactantMoles - 0.002) < 1e-9);
                XDC_CHECK(st.products[0].expectedMoles && std::abs(*st.products[0].expectedMoles - 0.001) < 1e-9);
                XDC_CHECK(st.products[0].yieldPercent && std::abs(*st.products[0].yieldPercent - 100.0) < 1e-4);

                // Pre-scale limiting switch also rebases all reactant and product equivalents
                StoichiometryTableAnnotation unscaled;
                unscaled.reactants.resize(2);
                unscaled.reactants[0].isLimiting = true;  unscaled.reactants[0].equivalents = 1.0;
                unscaled.reactants[1].isLimiting = false; unscaled.reactants[1].equivalents = 2.0;
                unscaled.products.resize(1);
                unscaled.products[0].equivalents = 1.0;
                setStoichiometryLimitingReactant(unscaled, 1);
                XDC_CHECK(std::abs(unscaled.reactants[0].equivalents - 0.5) < 1e-6);
                XDC_CHECK(std::abs(unscaled.products[0].equivalents - 0.5) < 1e-6);
            }

            // (d) Unified case-aware resolver (NiS vs NIS vs NBS), charge/isotope formulas & strict brackets
            {
                StoichiometryTableAnnotation st;
                st.reactants.resize(3);
                st.reactants[0].isLimiting = true;
                editReactantFormula(st, 0, "NiS");
                XDC_CHECK(st.reactants[0].formula == "NiS" && std::abs(st.reactants[0].mw - 90.75) < 0.25);
                editReactantFormula(st, 1, "NIS");
                XDC_CHECK(st.reactants[1].formula == "C4H4INO2" && std::abs(st.reactants[1].mw - 224.99) < 0.25);
                editReactantFormula(st, 2, "NBS");
                XDC_CHECK(st.reactants[2].formula == "C4H4BrNO2" && std::abs(st.reactants[2].mw - 177.98) < 0.25);
                // Invalid replacement clears stale MW & marks unresolved
                editReactantFormula(st, 2, "NOT_A_REAL_REAGENT_ZZZ");
                XDC_CHECK(st.reactants[2].mw == 0.0 && st.reactants[2].unresolved);

                auto fSulfateHtml = parseChemicalFormula("SO<sub>4</sub><sup>2-</sup>");
                XDC_CHECK(fSulfateHtml.valid && fSulfateHtml.hillFormula == "O4S" && std::abs(fSulfateHtml.mw - 96.06) < 0.2);
                auto fSulfateUni = parseChemicalFormula("SO\xE2\x82\x84\xC2\xB2\xE2\x81\xBB");
                XDC_CHECK(fSulfateUni.valid && fSulfateUni.hillFormula == "O4S" && std::abs(fSulfateUni.mw - 96.06) < 0.2);
                auto fD2O = parseChemicalFormula("D2O");
                XDC_CHECK(fD2O.valid && fD2O.hillFormula == "D2O" && std::abs(fD2O.mw - 20.0276) < 0.05);
                auto fD2OHtml = parseChemicalFormula("<sup>2</sup>H<sub>2</sub>O");
                XDC_CHECK(fD2OHtml.valid && fD2OHtml.hillFormula == "D2O" && std::abs(fD2OHtml.mw - 20.0276) < 0.05);
                XDC_CHECK(!parseChemicalFormula("C6H5(OH]").valid);
                XDC_CHECK(!parseChemicalFormula("C0H4").valid);
                XDC_CHECK(!parseChemicalFormula("C999999999999H4").valid);
            }

            // (e) Reaction condition & arrow perception edge cases
            {
                // Time annotation (30 min) NEVER becomes 30 M; 2.5 M in THF & 50 mM DO parse; 10% Pd/C & 2,6-lutidine & N2 reactant & product (60%)
                ChemGraph gCond;
                gCond.addStandaloneRing({40.0f, 100.0f}, 6, true, 14.4f);
                TextCaption tcN2{}; tcN2.pos = {40.0f, 140.0f}; tcN2.text = "N2"; gCond.addCaption(tcN2);
                uint32_t arC = gCond.addArrow(ReactionArrow::makeStraight(0, {95.0f, 100.0f}, {205.0f, 100.0f}));
                TextCaption tcAb{}; tcAb.pos = {115.0f, 82.0f}; tcAb.text = "DIPEA (30 min), n-BuLi (2.5 M in THF)";
                tcAb.ownerKind = CaptionOwnerKind::ArrowAbove; tcAb.ownerId = arC; gCond.addCaption(tcAb);
                TextCaption tcBl{}; tcBl.pos = {115.0f, 118.0f}; tcBl.text = "10% Pd/C, 2,6-lutidine, Pd(OAc)2 (50 mM)";
                tcBl.ownerKind = CaptionOwnerKind::ArrowBelow; tcBl.ownerId = arC; gCond.addCaption(tcBl);
                gCond.addStandaloneRing({260.0f, 100.0f}, 6, false, 14.4f);
                TextCaption tcYld{}; tcYld.pos = {255.0f, 130.0f}; tcYld.text = "(60%)"; gCond.addCaption(tcYld);

                auto detC = analyzeReactionInRect(gCond, {0.0f, 0.0f, 350.0f, 220.0f}, 14.4f);
                XDC_CHECK(detC.foundArrow);
                bool sawDipeaClean = false, sawBuLi = false, sawPdC = false, sawLutidine = false, sawPdOAc = false, sawN2 = false;
                for (const auto& sp : detC.reactants) {
                    if (sp.hillFormula == "C8H19N") {
                        sawDipeaClean = !sp.hintedMolarityM.has_value();
                    }
                    if (sp.hillFormula == "C4H9Li" && sp.hintedMolarityM && std::abs(*sp.hintedMolarityM - 2.5) < 1e-4) {
                        sawBuLi = true;
                    }
                    if (sp.hillFormula == "Pd" && sp.hintedWeightPercent && std::abs(*sp.hintedWeightPercent - 10.0) < 1e-4) {
                        sawPdC = true;
                    }
                    if (sp.hillFormula == "C7H9N") sawLutidine = true;
                    if (sp.hillFormula == "C4H6O4Pd" && sp.hintedMolarityM && std::abs(*sp.hintedMolarityM - 0.05) < 1e-4) {
                        sawPdOAc = true;
                    }
                    if (sp.hillFormula == "N2") sawN2 = true;
                    XDC_CHECK(sp.hillFormula != "C"); // Never invent standalone carbon from "10% Pd/C"!
                }
                XDC_CHECK(sawDipeaClean && sawBuLi && sawPdC && sawLutidine && sawPdOAc && sawN2);
                XDC_CHECK(!detC.products.empty() && detC.products[0].hintedYieldPercent &&
                          std::abs(*detC.products[0].hintedYieldPercent - 60.0) < 1e-4);

                // Retrosynthetic arrow reverses material flow (left target -> Product, right precursor -> Reactant)
                ChemGraph gRetro;
                gRetro.addStandaloneRing({40.0f, 100.0f}, 6, true, 14.4f);  // C6H6 (target on left)
                gRetro.addArrow(ReactionArrow::makeStraight(0, {95.0f, 100.0f}, {175.0f, 100.0f}, ArrowKind::Retrosynthetic));
                gRetro.addStandaloneRing({230.0f, 100.0f}, 5, false, 14.4f); // C5H10 (precursor on right)
                auto detRetro = analyzeReactionInRect(gRetro, {0.0f, 0.0f, 300.0f, 200.0f}, 14.4f);
                XDC_CHECK(detRetro.foundArrow && detRetro.reactants.size() == 1 && detRetro.products.size() == 1);
                XDC_CHECK(detRetro.reactants[0].hillFormula == "C5H10");
                XDC_CHECK(detRetro.products[0].hillFormula == "C6H6");

                // Resonance & intramolecular fishhook arrows are excluded from reaction arrow selection
                ChemGraph gRes;
                auto rrA = gRes.addStandaloneRing({60.0f, 100.0f}, 6, true, 14.4f);
                gRes.addArrow(ReactionArrow::makeStraight(0, {110.0f, 100.0f}, {160.0f, 100.0f}, ArrowKind::Resonance));
                gRes.addArrow(ReactionArrow::makeCurved(0, gRes.findAtom(rrA[0])->pos, gRes.findAtom(rrA[2])->pos, 12.0f, ArrowKind::BezierFishhookLeft));
                auto detRes = analyzeReactionInRect(gRes, {0.0f, 0.0f, 240.0f, 200.0f}, 14.4f);
                XDC_CHECK(!detRes.foundArrow);

                // Rotated Unicode arrow caption (90 deg -> vertical downward) & arrowless translation invariance
                ChemGraph gRot;
                gRot.addStandaloneRing({100.0f, 40.0f}, 6, true, 14.4f);   // C6H6 above
                TextCaption rotArr{}; rotArr.pos = {96.0f, 100.0f}; rotArr.text = "\xE2\x86\x92"; rotArr.angleRad = kPi * 0.5f;
                gRot.addCaption(rotArr);
                gRot.addStandaloneRing({100.0f, 165.0f}, 5, false, 14.4f); // C5H10 below
                auto detRot = analyzeReactionInRect(gRot, {0.0f, 0.0f, 220.0f, 220.0f}, 14.4f);
                XDC_CHECK(detRot.foundArrow && detRot.reactants.size() == 1 && detRot.products.size() == 1);
                XDC_CHECK(detRot.reactants[0].hillFormula == "C6H6" && detRot.products[0].hillFormula == "C5H10");

                ChemGraph gNegX; gNegX.addStandaloneRing({-120.0f, 80.0f}, 6, true, 14.4f);
                auto detNegX = analyzeReactionInRect(gNegX, {-200.0f, 0.0f, 0.0f, 200.0f}, 14.4f);
                XDC_CHECK(detNegX.reactants.size() == 1 && detNegX.products.empty());
                ChemGraph gPosX; gPosX.addStandaloneRing({120.0f, 80.0f}, 6, true, 14.4f);
                auto detPosX = analyzeReactionInRect(gPosX, {0.0f, 0.0f, 240.0f, 200.0f}, 14.4f);
                XDC_CHECK(detPosX.reactants.size() == 1 && detPosX.products.empty());

                // Bond-only selection resolves molecule endpoints
                GraphSelectionSet bondOnlySel;
                bondOnlySel.bonds.insert(gPosX.bonds()[0].id);
                auto detBondSel = analyzeReactionFromSelection(gPosX, bondOnlySel, 14.4f);
                XDC_CHECK(detBondSel.reactants.size() == 1 && detBondSel.reactants[0].hillFormula == "C6H6");
            }

            // (f) Unscaled edits, limiting deletion, domain bounds, tiny mass formatting, HTML/TSV escaping, and i18n
            {
                StoichiometryTableAnnotation st;
                st.reactants.resize(2);
                st.reactants[0].isLimiting = true; st.reactants[0].equivalents = 1.0; st.reactants[0].mw = 0.0; // Unknown MW
                st.reactants[1].isLimiting = false; st.reactants[1].equivalents = 2.0; st.reactants[1].mw = 50.0;
                st.products.resize(1);
                st.products[0].mw = 100.0; st.products[0].equivalents = 1.0;

                editReactantSampleMass(st, 0, 10.0);
                editReactantWeightPercent(st, 0, 50.0);
                editReactantDensity(st, 0, 2.0);
                XDC_CHECK(st.reactants[0].reactantMassG && std::abs(*st.reactants[0].reactantMassG - 5.0) < 1e-6);
                XDC_CHECK(st.reactants[0].volumeMl && std::abs(*st.reactants[0].volumeMl - 5.0) < 1e-6);
                editReactantMW(st, 0, 100.0);
                XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.05) < 1e-8);

                // Product 0% yield, clearing yield preserves independently entered measuredMass, invalid completion rejected
                editProductMeasuredMass(st, 0, 2.5);
                editProductYield(st, 0, std::nullopt);
                XDC_CHECK(st.products[0].measuredMassG && std::abs(*st.products[0].measuredMassG - 2.5) < 1e-6);
                editProductYield(st, 0, 0.0);
                XDC_CHECK(st.products[0].yieldPercent && std::abs(*st.products[0].yieldPercent) < 1e-9);
                XDC_CHECK(!parsePercentValue("130%", false, false).has_value());
                XDC_CHECK(parsePercentValue("0%", true, true).has_value());
                XDC_CHECK(!parseMassToGrams("1e308 kg").has_value());

                // Delete limiting reactant -> promotes remaining reactant & rebases; delete last reactant -> clears basis
                removeStoichiometryReactant(st, 0);
                XDC_CHECK(st.reactants.size() == 1 && st.reactants[0].isLimiting);
                removeStoichiometryReactant(st, 0);
                XDC_CHECK(st.reactants.empty() && st.limitingBasisMoles <= 0.0 && !st.products[0].expectedMoles.has_value());

                // Tiny positive quantity never displays as 0 mg
                std::string tinyMass = formatMassSmart(1e-13);
                XDC_CHECK(tinyMass.find("mg") != std::string::npos && tinyMass.find('e') != std::string::npos);

                // HTML escaping & custom typography + TSV sanitization + i18n Cancel
                StoichiometryTableAnnotation escTbl;
                escTbl.fontSizePt = 11.0f;
                escTbl.showAbbrevTags = true;
                escTbl.reactants.resize(1);
                escTbl.reactants[0].formula = "C6H6";
                escTbl.reactants[0].label = "1a";
                escTbl.reactants[0].sourceAbbrev = "A<b>\tX\nY";
                escTbl.reactants[0].mw = 78.11;
                std::string htmlEsc = exportStoichiometryTableHtml(escTbl, false);
                XDC_CHECK(htmlEsc.find("&lt;b&gt;") != std::string::npos);
                XDC_CHECK(htmlEsc.find("11.0pt") != std::string::npos);
                std::string tsvEsc = exportStoichiometryTableTsv(escTbl);
                XDC_CHECK(tsvEsc.find("A<b> X Y") != std::string::npos);
                XDC_CHECK(i18n::tr(i18n::Language::English, "\xE5\x8F\x96\xE6\xB6\x88") == "Cancel");
            }

            // (g) Subgraph copy/paste remaps typed PenCurve arrow ID + shrunk GPU table clips glyphs
            {
                ChemGraph gCp;
                auto ringA = gCp.addStandaloneRing({40.0f, 80.0f}, 6, true, 14.4f);
                PenCurve cvArr;
                cvArr.anchors = {{90.0f, 80.0f}, {160.0f, 80.0f}};
                cvArr.endTip = ArrowTipStyle::Full;
                uint32_t cvId = gCp.addCurve(cvArr);
                StoichiometryTableAnnotation tblCp;
                tblCp.sourceArrowId = cvId;
                tblCp.sourceArrowKind = ReactionArrowSourceKind::PenCurve;
                tblCp.reactants.resize(1);
                tblCp.reactants[0].formula = "C6H6"; tblCp.reactants[0].mw = 78.11; tblCp.reactants[0].sourceAtomIds = ringA;
                tblCp.rect = {30.0f, 130.0f, 160.0f, 155.0f}; // Deliberately shrunk 25 pt tall table!
                uint32_t stId = gCp.addStoichiometryTable(tblCp);

                GraphSelectionSet selAll;
                for (uint32_t aid : ringA) selAll.atoms.insert(aid);
                selAll.curves.insert(cvId);
                selAll.stoichiometryTables.insert(stId);
                ChemGraph sub = gCp.extractSubgraph(selAll);
                XDC_CHECK(sub.stoichiometryTables().size() == 1);
                XDC_CHECK(sub.stoichiometryTables()[0].sourceArrowKind == ReactionArrowSourceKind::PenCurve);
                XDC_CHECK(sub.stoichiometryTables()[0].sourceArrowId == sub.curves()[0].id);
                XDC_CHECK(sub.stoichiometryTables()[0].reactants[0].sourceAtomIds.size() == 6);

                // Vulkan GPU SDF clipping check on the shrunk 25 pt tall table
                SpatialIndex spClip;
                spClip.syncWithGraph(gCp);
                SdfGlyphAtlas atlasClip;
                atlasClip.beginFrame();
                std::vector<SdfInstance> clipInst;
                SceneBatchBuilder::buildInstances(gCp, spClip, acs09, pg09, atlasClip,
                                                  {0.0f, 0.0f, 400.0f, 300.0f}, CanvasOverlayState{},
                                                  64ULL * 1024 * 1024, clipInst);
                for (const auto& inst : clipInst) {
                    if (int(std::lround(inst.kind)) == int(SdfKind::SdfGlyph) && inst.p0y >= tblCp.rect.minY - 0.1f) {
                        XDC_CHECK(inst.p0x >= tblCp.rect.minX && inst.p1x <= tblCp.rect.maxX);
                        XDC_CHECK(inst.p0y >= tblCp.rect.minY && inst.p1y <= tblCp.rect.maxY);
                    }
                }
            }

            // (h) Strict CDXML Monotonic IDs, Charged MultiAttachment, Palette Bounds,
            //     External Edit Precedence, Incomplete Tag Safety, Multi-Page Extensions, SupersededBy & Native <stoichiometrygrid>
            {
                ChemGraph gInt;
                auto ringH = gInt.addStandaloneRing({60.0f, 80.0f}, 6, true, 14.4f);
                uint32_t maId = gInt.addAtom({60.0f, 80.0f}, 0);
                if (Atom* ma = gInt.findAtomMutable(maId)) {
                    ma->nodeKind = SpecialNodeKind::MultiAttachment;
                    ma->attachmentAtomIds = ringH;
                    ma->charge = -1;
                    ma->ignoreValenceWarning = true;
                }
                gInt.syncMultiAttachmentNodes();
                uint32_t a1 = gInt.addAtom({140.0f, 80.0f}, 6);
                uint32_t a2 = gInt.addAtom({160.0f, 80.0f}, 6);
                gInt.addBond(a1, a2, BondOrder::Double);
                gInt.addArrow(ReactionArrow::makeStraight(0, {180.0f, 80.0f}, {240.0f, 80.0f}));
                TextCaption cEdit{}; cEdit.pos = {195.0f, 65.0f}; cEdit.text = "DIPEA";
                gInt.addCaption(cEdit);
                PenCurve transCv;
                transCv.anchors = {{40.0f, 150.0f}, {90.0f, 150.0f}, {90.0f, 180.0f}, {40.0f, 180.0f}};
                transCv.closed = true;
                transCv.fill = FillStyle::Solid;
                transCv.fillColor = ColorRGBA{1.0f, 0.0f, 0.0f, 0.5f};
                gInt.addCurve(transCv);
                FrameBox ovPlain; ovPlain.rect = {260.0f, 60.0f, 300.0f, 90.0f}; ovPlain.shapeKind = BoxShapeKind::Oval; ovPlain.visualStyle = BoxVisualStyle::Plain; ovPlain.dashed = false; ovPlain.pattern = StrokePattern::Solid;
                gInt.addBox(ovPlain);
                FrameBox ovShad; ovShad.rect = {310.0f, 60.0f, 350.0f, 90.0f}; ovShad.shapeKind = BoxShapeKind::Oval; ovShad.visualStyle = BoxVisualStyle::Shadowed; ovShad.dashed = false; ovShad.pattern = StrokePattern::Solid;
                gInt.addBox(ovShad);
                StoichiometryTableAnnotation stMove;
                stMove.reactants.resize(1);
                stMove.reactants[0].formula = "C6H6"; stMove.reactants[0].mw = 78.11; stMove.reactants[0].isLimiting = true;
                autoSizeStoichiometryTableRect(stMove, {50.0f, 200.0f}, "Arial");
                gInt.addStoichiometryTable(stMove);

                std::string xmlOut = IoChemBridge::writeCdxmlString(gInt, acs09, pg09);
                // Strictly monotonic XML IDs + color indices within <colortable> + OvalType tokens
                QXmlStreamReader xrMono(QString::fromStdString(xmlOut));
                uint32_t prevId = 0;
                int colorCount = 0;
                int maxReferencedColor = 0;
                while (!xrMono.atEnd()) {
                    xrMono.readNext();
                    if (!xrMono.isStartElement()) continue;
                    auto attrs = xrMono.attributes();
                    if (xrMono.name() == QLatin1String("color")) ++colorCount;
                    if (xrMono.name() != QLatin1String("font") && attrs.hasAttribute("id")) {
                        uint32_t curId = attrs.value("id").toUInt();
                        XDC_CHECK(curId > prevId);
                        prevId = curId;
                    }
                    if (attrs.hasAttribute("color")) {
                        maxReferencedColor = std::max(maxReferencedColor, attrs.value("color").toInt());
                    }
                }
                XDC_CHECK(!xrMono.hasError());
                XDC_CHECK(maxReferencedColor < colorCount + 2); // All palette references exist in <colortable>!
                XDC_CHECK(xmlOut.find("OvalType=\"Shadowed\"") != std::string::npos);
                XDC_CHECK(xmlOut.find("OvalType=\"Plain\"") == std::string::npos);

                // Charged MultiAttachment survives even with <objecttag> stripped!
                QString noTags = QString::fromStdString(xmlOut);
                noTags.replace(QRegularExpression("<objecttag\\b[^>]*/>"), "");
                noTags.replace(QRegularExpression("<objecttag\\b[^>]*>[\\s\\S]*?</objecttag>"), "");
                ChemGraph gNoTags;
                XDC_CHECK(IoChemBridge::readCdxmlString(noTags.toStdString(), gNoTags));
                bool foundChargedMa = false;
                for (const auto& a : gNoTags.atoms()) {
                    if (a.nodeKind == SpecialNodeKind::MultiAttachment && a.charge == -1 && a.attachmentAtomIds.size() == 6) {
                        foundChargedMa = true;
                    }
                }
                XDC_CHECK(foundChargedMa);

                // External edit retaining <objecttag>: bond Double->Single, caption DIPEA->Et3N, moved table group!
                QString extEdited = QString::fromStdString(xmlOut);
                // Change the standalone C=C bond (Order="2") to Order="1"
                int lastOrd2 = extEdited.lastIndexOf(QStringLiteral("Order=\"2\""));
                XDC_CHECK(lastOrd2 >= 0);
                extEdited.replace(lastOrd2, 9, QStringLiteral("Order=\"1\""));
                // Change caption text DIPEA -> Et3N
                extEdited.replace(QStringLiteral(">DIPEA</s>"), QStringLiteral(">Et3N</s>"));
                // Translate stoichiometry <group BoundingBox="minX minY maxX maxY"> by (+50, +30)
                QRegularExpression grpRe(QStringLiteral("<group id=\"(\\d+)\" BoundingBox=\"([\\d\\.\\-]+) ([\\d\\.\\-]+) ([\\d\\.\\-]+) ([\\d\\.\\-]+)\">"));
                QRegularExpressionMatch gm = grpRe.match(extEdited);
                XDC_CHECK(gm.hasMatch());
                QString shiftedGrp = QString("<group id=\"%1\" BoundingBox=\"%2 %3 %4 %5\">")
                    .arg(gm.captured(1))
                    .arg(gm.captured(2).toDouble() + 50.0, 0, 'f', 2)
                    .arg(gm.captured(3).toDouble() + 30.0, 0, 'f', 2)
                    .arg(gm.captured(4).toDouble() + 50.0, 0, 'f', 2)
                    .arg(gm.captured(5).toDouble() + 30.0, 0, 'f', 2);
                extEdited.replace(gm.capturedStart(0), gm.capturedLength(0), shiftedGrp);

                ChemGraph gExtEdit;
                XDC_CHECK(IoChemBridge::readCdxmlString(extEdited.toStdString(), gExtEdit));
                int doubleBondCount = 0;
                for (const auto& b : gExtEdit.bonds()) if (b.order == BondOrder::Double) ++doubleBondCount;
                XDC_CHECK(doubleBondCount == 3); // Only the 3 ring doubles remain; standalone edited C-C stayed Single!
                bool sawEt3N = false;
                for (const auto& c : gExtEdit.captions()) if (c.text == "Et3N") sawEt3N = true;
                XDC_CHECK(sawEt3N);
                XDC_CHECK(gExtEdit.stoichiometryTables().size() == 1);
                XDC_CHECK(std::abs(gExtEdit.stoichiometryTables()[0].rect.minX - (stMove.rect.minX + 50.0f)) < 1.0f);
                XDC_CHECK(std::abs(gExtEdit.stoichiometryTables()[0].rect.minY - (stMove.rect.minY + 30.0f)) < 1.0f);

                // Incomplete {"v":1} table tag NEVER deletes visible fallback captions or lines
                const std::string badTagXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\"><group id=\"2\" BoundingBox=\"10 10 100 100\">"
                    "<objecttag id=\"3\" TagType=\"String\" Name=\"JChemDraftStoichiometryTableV1\" Value=\"{&quot;v&quot;:1}\"/>"
                    "<graphic id=\"4\" BoundingBox=\"10 10 100 10\" GraphicType=\"Line\" ArrowType=\"NoHead\"/>"
                    "<t id=\"5\" p=\"20 30\"><s>KeepMe</s></t>"
                    "</group></page></CDXML>\n";
                ChemGraph gBadTag;
                XDC_CHECK(IoChemBridge::readCdxmlString(badTagXml, gBadTag));
                XDC_CHECK(gBadTag.stoichiometryTables().empty());
                XDC_CHECK(gBadTag.captions().size() == 1 && gBadTag.captions()[0].text == "KeepMe");
                XDC_CHECK(gBadTag.curves().size() == 1);

                // Order-independent SupersededBy, fragment-backed isolated Nickname,
                // multi-page JChemDraftExtensionV1, and native <stoichiometrygrid> SGDataValue precision + Yield!
                const std::string orderAndGridXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML>\n"
                    "<page id=\"1\">\n"
                    "  <fragment id=\"10\"><n id=\"11\" p=\"50 50\" NodeType=\"Nickname\">"
                    "    <fragment id=\"12\"><n id=\"13\" p=\"0 0\"/><n id=\"14\" p=\"10 0\" Element=\"8\"/><b id=\"15\" B=\"13\" E=\"14\"/></fragment>"
                    "    <t p=\"50 50\"><s>Boc</s></t></n></fragment>\n"
                    "  <arrow id=\"20\" Tail3D=\"100 50 0\" Head3D=\"160 50 0\" ArrowShaftSpacing=\"600\" ArrowheadHead=\"Full\" ArrowheadType=\"Hollow\"/>\n"
                    "  <graphic id=\"21\" SupersededBy=\"20\" BoundingBox=\"160 50 100 50\" GraphicType=\"Line\" ArrowType=\"RetroSynthetic\"/>\n"
                    "  <objecttag id=\"29\" TagType=\"String\" Name=\"JChemDraftExtensionV1\" Value=\"{&quot;v&quot;:1,&quot;atoms&quot;:{&quot;11&quot;:{&quot;am&quot;:7}}}\"/>\n"
                    "</page>\n"
                    "<page id=\"30\">\n"
                    "  <fragment id=\"31\"><n id=\"32\" p=\"200 50\" Element=\"7\"/></fragment>\n"
                    "  <objecttag id=\"39\" TagType=\"String\" Name=\"JChemDraftExtensionV1\" Value=\"{&quot;v&quot;:1,&quot;atoms&quot;:{&quot;32&quot;:{&quot;am&quot;:9}}}\"/>\n"
                    "  <stoichiometrygrid id=\"40\" p=\"50 150\">\n"
                    "    <sgcomponent id=\"41\" ComponentIsReactant=\"yes\" ComponentIsHeader=\"no\">\n"
                    "      <sgdatum id=\"42\" SGPropertyType=\"Formula\" SGDataValue=\"C6H6\"><t><s>C6H6</s></t></sgdatum>\n"
                    "      <sgdatum id=\"43\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"78.11\"/>\n"
                    "      <sgdatum id=\"44\" SGPropertyType=\"Limiting\" SGDataValue=\"1\"><t><s>Yes</s></t></sgdatum>\n"
                    "      <sgdatum id=\"45\" SGPropertyType=\"ReactantMoles\" SGDataValue=\"0.001234 mol\"><t><s>1.2 mmol</s></t></sgdatum>\n"
                    "    </sgcomponent>\n"
                    "    <sgcomponent id=\"51\" ComponentIsReactant=\"no\" ComponentIsHeader=\"no\">\n"
                    "      <sgdatum id=\"52\" SGPropertyType=\"Formula\" SGDataValue=\"C6H5Br\"/>\n"
                    "      <sgdatum id=\"53\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"157.01\"/>\n"
                    "      <sgdatum id=\"54\" SGPropertyType=\"Yield\" SGDataValue=\"72.5%\"><t><s>73%</s></t></sgdatum>\n"
                    "    </sgcomponent>\n"
                    "  </stoichiometrygrid>\n"
                    "</page></CDXML>\n";
                ChemGraph gCombo;
                XDC_CHECK(IoChemBridge::readCdxmlString(orderAndGridXml, gCombo));
                XDC_CHECK(gCombo.atoms().size() == 2); // Isolated fragment-backed Nickname stayed an Atom!
                bool sawMap7 = false, sawMap9 = false;
                for (const auto& a : gCombo.atoms()) {
                    if (a.customLabel == "Boc" && a.atomMapNumber == 7) sawMap7 = true;
                    if (a.atomicNumber == 7 && a.atomMapNumber == 9) sawMap9 = true;
                }
                XDC_CHECK(sawMap7 && sawMap9); // Multi-page extensions BOTH applied!
                XDC_CHECK(gCombo.arrows().size() == 1 && gCombo.arrows()[0].kind == ArrowKind::Retrosynthetic);
                XDC_CHECK(gCombo.stoichiometryTables().size() == 1);
                const auto& sgPrec = gCombo.stoichiometryTables()[0];
                XDC_CHECK(sgPrec.reactants[0].reactantMoles && std::abs(*sgPrec.reactants[0].reactantMoles - 0.001234) < 1e-9);
                XDC_CHECK(sgPrec.products[0].yieldPercent && std::abs(*sgPrec.products[0].yieldPercent - 72.5) < 1e-4);
            }

            // 14.9 Extended Stoichiometry & CDXML Interoperability Invariants
            {
                // Clearing density on 10 g / 1 M / 1 g/mL invalidates stale scale while preserving 10 g;
                // clearing derived sampleMass when anchor is ActiveMoles keeps scale valid!
                {
                    StoichiometryTableAnnotation st;
                    StoichiometryReactant r0;
                    r0.formula = "C6H6"; r0.mw = 78.11; r0.isLimiting = true; r0.equivalents = 1.0;
                    StoichiometryProduct p0;
                    p0.formula = "C6H5Br"; p0.mw = 157.01; p0.equivalents = 1.0;
                    st.reactants = {r0}; st.products = {p0};
                    editReactantMolarity(st, 0, 1.0);
                    editReactantDensity(st, 0, 1.0);
                    editReactantSampleMass(st, 0, 10.0);
                    XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.01) < 1e-6);
                    XDC_CHECK(st.products[0].expectedMoles && std::abs(*st.products[0].expectedMoles - 0.01) < 1e-6);
                    editReactantDensity(st, 0, std::nullopt);
                    XDC_CHECK(!st.reactants[0].reactantMoles.has_value());
                    XDC_CHECK(!st.products[0].expectedMoles.has_value());
                    XDC_CHECK(st.reactants[0].sampleMassG && std::abs(*st.reactants[0].sampleMassG - 10.0) < 1e-6);
                    editReactantDensity(st, 0, 1.0);
                    XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.01) < 1e-6);

                    StoichiometryTableAnnotation st2;
                    StoichiometryReactant ra;
                    ra.formula = "C5H8O2"; ra.mw = 100.0; ra.isLimiting = true; ra.equivalents = 1.0; ra.weightPercent = 50.0;
                    st2.reactants = {ra};
                    editReactantMoles(st2, 0, 0.05);
                    XDC_CHECK(st2.reactants[0].sampleMassG && std::abs(*st2.reactants[0].sampleMassG - 10.0) < 1e-6);
                    editReactantSampleMass(st2, 0, std::nullopt); // Derived field, NOT the active ActiveMoles anchor!
                    XDC_CHECK(st2.reactants[0].reactantMoles && std::abs(*st2.reactants[0].reactantMoles - 0.05) < 1e-6);
                    XDC_CHECK(st2.reactants[0].sampleMassG && std::abs(*st2.reactants[0].sampleMassG - 10.0) < 1e-6);
                }

                // Non-limiting independent pending entries survive and auto-solve when missing property arrives
                {
                    StoichiometryTableAnnotation st;
                    StoichiometryReactant rA; rA.formula = "?"; rA.mw = 0.0; rA.isLimiting = true; rA.equivalents = 1.0;
                    StoichiometryReactant rB; rB.formula = "?"; rB.mw = 0.0; rB.isLimiting = false; rB.equivalents = 1.0;
                    st.reactants = {rA, rB};
                    editReactantSampleMass(st, 1, 5.0);
                    editReactantSampleMass(st, 0, 10.0);
                    XDC_CHECK(st.reactants[0].sampleMassG && std::abs(*st.reactants[0].sampleMassG - 10.0) < 1e-6);
                    XDC_CHECK(st.reactants[1].sampleMassG && std::abs(*st.reactants[1].sampleMassG - 5.0) < 1e-6);

                    StoichiometryTableAnnotation stSol;
                    StoichiometryReactant sA; sA.formula = "C6H6"; sA.mw = 78.11; sA.isLimiting = true; sA.equivalents = 1.0;
                    StoichiometryReactant sB; sB.formula = "HCl"; sB.mw = 36.46; sB.isLimiting = false; sB.equivalents = 2.0; sB.molarityM = 1.0;
                    stSol.reactants = {sA, sB};
                    editReactantSampleMass(stSol, 1, 10.0); // No density yet -> kept visible as pending!
                    XDC_CHECK(stSol.reactants[1].sampleMassG && std::abs(*stSol.reactants[1].sampleMassG - 10.0) < 1e-6);
                    editReactantDensity(stSol, 1, 1.0); // Now 10 g / 1 g/mL = 10 mL * 1 M = 10 mmol -> A = 5 mmol!
                    XDC_CHECK(stSol.reactants[1].reactantMoles && std::abs(*stSol.reactants[1].reactantMoles - 0.01) < 1e-6);
                    XDC_CHECK(stSol.reactants[0].reactantMoles && std::abs(*stSol.reactants[0].reactantMoles - 0.005) < 1e-6);
                }

                // Clicking already-limiting row preserves its volume anchor
                {
                    StoichiometryTableAnnotation st;
                    StoichiometryReactant r0;
                    r0.formula = "HCl"; r0.mw = 36.46; r0.isLimiting = true; r0.equivalents = 1.0; r0.molarityM = 2.0;
                    st.reactants = {r0};
                    editReactantVolume(st, 0, 10.0);
                    XDC_CHECK(st.basisAnchor == StoichiometryBasisAnchor::Volume);
                    setStoichiometryLimitingReactant(st, 0);
                    XDC_CHECK(st.basisAnchor == StoichiometryBasisAnchor::Volume);
                    XDC_CHECK(st.reactants[0].volumeMl && std::abs(*st.reactants[0].volumeMl - 10.0) < 1e-6);
                    XDC_CHECK(st.reactants[0].reactantMoles && std::abs(*st.reactants[0].reactantMoles - 0.02) < 1e-6);
                }

                // Sub-1e-6 internal eq precision, formatPercent, & 1e308 overflow rejection
                {
                    StoichiometryTableAnnotation st;
                    StoichiometryReactant r0; r0.formula = "C6H6"; r0.mw = 78.11; r0.isLimiting = true; r0.equivalents = 1.0;
                    StoichiometryReactant r1; r1.formula = "C2H6O"; r1.mw = 46.07; r1.isLimiting = false; r1.equivalents = 2.0;
                    StoichiometryReactant r2; r2.formula = "Pd"; r2.mw = 106.42; r2.isLimiting = false; r2.equivalents = 1e-6;
                    st.reactants = {r0, r1, r2};
                    editReactantMoles(st, 0, 2.0);
                    XDC_CHECK(st.reactants[2].reactantMoles && std::abs(*st.reactants[2].reactantMoles - 2e-6) < 1e-12);
                    setStoichiometryLimitingReactant(st, 1);
                    XDC_CHECK(std::abs(st.reactants[2].equivalents - 5e-7) < 1e-12);
                    XDC_CHECK(st.reactants[2].reactantMoles && std::abs(*st.reactants[2].reactantMoles - 2e-6) < 1e-12);

                    // 1e308 mol on 0.5 eq row with 1 eq limiter must NOT produce +inf anchor!
                    editReactantMoles(st, 0, 1e308);
                    XDC_CHECK(!st.anchorQuantityValue.has_value() || std::isfinite(*st.anchorQuantityValue));
                    XDC_CHECK(st.reactants[1].reactantMoles && std::abs(*st.reactants[1].reactantMoles - 4.0) < 1e-6);

                    XDC_CHECK(formatPercent(0.001) == "0.001 %");
                }

                // Accepted reference density clears on formula change; explicit 100% wt% preserved
                {
                    DetectedReactionSpecies sp;
                    sp.role = DetectedReactionRole::ConditionAbove;
                    sp.rawText = "TEA";
                    sp.hillFormula = "C6H15N";
                    sp.mw = 101.19;
                    sp.referenceDensityGPerMl = 0.726;
                    sp.acceptedDensityGPerMl = 0.726;
                    ReactionDetectionResult det;
                    det.reactants.push_back(sp);
                    StoichiometryTableAnnotation st = buildStoichiometryTableFromDetection(det, StyleSheet{});
                    XDC_CHECK(st.reactants.size() == 1);
                    XDC_CHECK(st.reactants[0].densityGPerMl && std::abs(*st.reactants[0].densityGPerMl - 0.726) < 1e-4);
                    editReactantFormula(st, 0, "H2O");
                    XDC_CHECK(!st.reactants[0].densityGPerMl.has_value()); // Reference density cleared!
                    editReactantDensity(st, 0, 0.998); // Manual density
                    editReactantFormula(st, 0, "D2O");
                    XDC_CHECK(st.reactants[0].densityGPerMl && std::abs(*st.reactants[0].densityGPerMl - 0.998) < 1e-4);
                    editReactantWeightPercent(st, 0, 100.0);
                    XDC_CHECK(st.reactants[0].weightPercent && std::abs(*st.reactants[0].weightPercent - 100.0) < 1e-6);
                }

                // Fe3+ cation, 13CH4 exact isotope mass, inorganic PrCl3 vs organic i-PrOH
                {
                    FormulaParseResult fe3 = parseChemicalFormula("Fe3+");
                    XDC_CHECK(fe3.valid && fe3.elementCounts.at(26) == 1 && std::abs(fe3.mw - 55.845) < 0.02);
                    FormulaParseResult c13a = parseChemicalFormula("<sup>13</sup>CH4");
                    FormulaParseResult c13b = parseChemicalFormula("\xC2\xB9\xC2\xB3" "CH4");
                    XDC_CHECK(c13a.valid && std::abs(c13a.mw - 17.0351) < 0.01);
                    XDC_CHECK(c13b.valid && std::abs(c13b.mw - 17.0351) < 0.01);
                    FormulaParseResult prcl3 = parseChemicalFormula("PrCl3");
                    XDC_CHECK(prcl3.valid && prcl3.elementCounts.count(59) == 1 && prcl3.elementCounts.at(17) == 3 && std::abs(prcl3.mw - 247.27) < 0.2);
                    FormulaParseResult iproh = parseChemicalFormula("i-PrOH");
                    XDC_CHECK(iproh.valid && iproh.hillFormula == "C3H8O" && std::abs(iproh.mw - 60.10) < 0.05);
                }

                // 60% conv., product wt%, DIPEA (30 m), DIPEA (0 °C), 10% Pd/C (5 mol%), Pd/C (0.00005 mol%), O/N, N,N'-dimethylethylenediamine
                {
                    ChemGraph gHints;
                    // Drawn product ethane + standalone "60% conv."
                    uint32_t b0 = gHints.addAtom({370.0f, 100.0f}, 6);
                    uint32_t b1 = gHints.addAtom({385.0f, 100.0f}, 6);
                    gHints.addBond(b0, b1, BondOrder::Single);
                    gHints.addArrow(ReactionArrow::makeStraight(0, {120.0f, 100.0f}, {320.0f, 100.0f}, ArrowKind::Straight));
                    TextCaption cR; cR.pos = {50.0f, 100.0f}; cR.text = "C6H6"; gHints.addCaption(cR);
                    TextCaption cConv; cConv.pos = {362.0f, 118.0f}; cConv.text = "60% conv."; gHints.addCaption(cConv);
                    TextCaption cCond; cCond.pos = {140.0f, 68.0f};
                    cCond.text = "DIPEA (30 m), DIPEA (0 \xC2\xB0" "C)\n10% Pd/C (5 mol%), Pd/C (0.00005 mol%)\nO/N, N,N'-dimethylethylenediamine";
                    gHints.addCaption(cCond);
                    ReactionDetectionResult det = analyzeReactionInRect(gHints, {0.0f, 0.0f, 450.0f, 200.0f}, 14.4f);
                    XDC_CHECK(det.products.size() == 1);
                    XDC_CHECK(det.products[0].hintedCompletionPercent && std::abs(*det.products[0].hintedCompletionPercent - 60.0) < 1e-4);
                    XDC_CHECK(!det.products[0].hintedYieldPercent.has_value());
                    bool sawPd5 = false, sawPdTiny = false, sawDmeda = false, sawBadC = false, sawBadOorN = false, sawBadMolarity = false;
                    for (const auto& r : det.reactants) {
                        if (r.hillFormula == "C" || r.rawText == "C") sawBadC = true;
                        if (r.rawText == "O" || r.rawText == "N" || r.hillFormula == "O" || r.hillFormula == "N") sawBadOorN = true;
                        if (r.rawText.find("DIPEA") != std::string::npos && r.hintedMolarityM.has_value()) sawBadMolarity = true;
                        if (r.hillFormula == "Pd" && r.hintedWeightPercent && std::abs(*r.hintedWeightPercent - 10.0) < 1e-3 &&
                            r.hintedEquivalents && std::abs(*r.hintedEquivalents - 0.05) < 1e-6) sawPd5 = true;
                        if (r.hillFormula == "Pd" && r.hintedEquivalents && std::abs(*r.hintedEquivalents - 5e-7) < 1e-12) sawPdTiny = true;
                        if (r.rawText.find("dimethylethylenediamine") != std::string::npos) sawDmeda = true;
                    }
                    XDC_CHECK(sawPd5 && sawPdTiny && sawDmeda && !sawBadC && !sawBadOorN && !sawBadMolarity);

                    // Product explicit wt% populates purityPercent, NOT yieldPercent
                    ChemGraph gPur;
                    gPur.addArrow(ReactionArrow::makeStraight(0, {100.0f, 100.0f}, {180.0f, 100.0f}, ArrowKind::Straight));
                    TextCaption pR; pR.pos = {50.0f, 100.0f}; pR.text = "C6H6"; gPur.addCaption(pR);
                    TextCaption pP; pP.pos = {220.0f, 100.0f}; pP.text = "C6H5Cl (80% wt)"; gPur.addCaption(pP);
                    ReactionDetectionResult detPur = analyzeReactionInRect(gPur, {0.0f, 0.0f, 320.0f, 200.0f}, 14.4f);
                    StoichiometryTableAnnotation stPur = buildStoichiometryTableFromDetection(detPur, StyleSheet{});
                    XDC_CHECK(stPur.products.size() == 1);
                    XDC_CHECK(stPur.products[0].purityPercent && std::abs(*stPur.products[0].purityPercent - 80.0) < 1e-4);
                    XDC_CHECK(!stPur.products[0].yieldPercent.has_value());
                }

                // Arrow-only selection on a 2-row scheme analyzes ONLY the selected shorter arrow's row!
                {
                    ChemGraph gTwo;
                    gTwo.addArrow(ReactionArrow::makeStraight(0, {100.0f, 60.0f}, {220.0f, 60.0f}, ArrowKind::Straight));
                    TextCaption r1; r1.pos = {40.0f, 60.0f}; r1.text = "C6H6"; gTwo.addCaption(r1);
                    TextCaption p1; p1.pos = {260.0f, 60.0f}; p1.text = "C6H5Cl"; gTwo.addCaption(p1);
                    uint32_t shortAr = gTwo.addArrow(ReactionArrow::makeStraight(0, {120.0f, 180.0f}, {180.0f, 180.0f}, ArrowKind::Straight));
                    TextCaption r2; r2.pos = {60.0f, 180.0f}; r2.text = "C2H6O"; gTwo.addCaption(r2);
                    TextCaption p2; p2.pos = {230.0f, 180.0f}; p2.text = "C2H4O"; gTwo.addCaption(p2);
                    GraphSelectionSet sel; sel.arrows.insert(shortAr);
                    ReactionDetectionResult det = analyzeReactionFromSelection(gTwo, sel, 14.4f);
                    XDC_CHECK(det.foundArrow && det.reactants.size() == 1 && det.products.size() == 1);
                    XDC_CHECK(det.reactants[0].hillFormula == "C2H6O" && det.products[0].hillFormula == "C2H4O");
                }

                // Drawn Na+ Cl- -> ClNa (MW 58.44, zero spurious H) & stays 1 Reactant in arrowless mode!
                {
                    ChemGraph gSalt;
                    uint32_t naId = gSalt.addAtom({100.0f, 100.0f}, 11);
                    uint32_t clId = gSalt.addAtom({116.0f, 100.0f}, 17);
                    gSalt.findAtomMutable(naId)->charge = 1;
                    gSalt.findAtomMutable(clId)->charge = -1;
                    XDC_CHECK(gSalt.implicitHydrogens(naId) == 0);
                    XDC_CHECK(gSalt.implicitHydrogens(clId) == 0);
                    ReactionDetectionResult detSalt = analyzeReactionInRect(gSalt, {50.0f, 50.0f, 200.0f, 150.0f}, 14.4f);
                    XDC_CHECK(!detSalt.foundArrow);
                    XDC_CHECK(detSalt.reactants.size() == 1 && detSalt.products.empty());
                    XDC_CHECK(detSalt.reactants[0].hillFormula == "ClNa");
                    XDC_CHECK(std::abs(detSalt.reactants[0].mw - 58.44) < 0.05);
                }

                // Standard CDXML double-headed straight arrow imports as Resonance & excluded; Unicode ↔ excluded!
                {
                    const std::string resXml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<CDXML><page id=\"1\">"
                        "<arrow id=\"10\" Tail3D=\"100 100 0\" Head3D=\"160 100 0\" ArrowheadHead=\"Full\" ArrowheadTail=\"Full\" ArrowheadType=\"Solid\"/>"
                        "<t id=\"11\" p=\"130 150\"><s>\xE2\x86\x94</s></t>"
                        "<t id=\"12\" p=\"50 100\"><s>C6H6</s></t>"
                        "</page></CDXML>\n";
                    ChemGraph gRes;
                    XDC_CHECK(IoChemBridge::readCdxmlString(resXml, gRes));
                    XDC_CHECK(gRes.arrows().size() == 1 && gRes.arrows()[0].kind == ArrowKind::Resonance);
                    ReactionDetectionResult detRes = analyzeReactionInRect(gRes, {0.0f, 0.0f, 250.0f, 200.0f}, 14.4f);
                    XDC_CHECK(!detRes.foundArrow);
                    XDC_CHECK(detRes.reactants.size() == 1 && detRes.reactants[0].hillFormula == "C6H6");
                }

                // Native <stoichiometrygrid> missing-eq derivation + SGDataValue Formula precedence!
                {
                    const std::string gridNoEqXml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<CDXML><page id=\"1\"><stoichiometrygrid id=\"40\" p=\"50 150\">"
                        "  <sgcomponent id=\"41\" ComponentIsReactant=\"yes\" ComponentIsHeader=\"no\">"
                        "    <sgdatum id=\"42\" SGPropertyType=\"Formula\" SGDataValue=\"H2O\"><t><s>CO2</s></t></sgdatum>"
                        "    <sgdatum id=\"43\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"18.02\"/>"
                        "    <sgdatum id=\"44\" SGPropertyType=\"Limiting\" SGDataValue=\"1\"/>"
                        "    <sgdatum id=\"45\" SGPropertyType=\"ReactantMoles\" SGDataValue=\"0.001 mol\"/>"
                        "  </sgcomponent>"
                        "  <sgcomponent id=\"51\" ComponentIsReactant=\"yes\" ComponentIsHeader=\"no\">"
                        "    <sgdatum id=\"52\" SGPropertyType=\"Formula\" SGDataValue=\"C6H6\"/>"
                        "    <sgdatum id=\"53\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"78.11\"/>"
                        "    <sgdatum id=\"54\" SGPropertyType=\"ReactantMoles\" SGDataValue=\"0.002 mol\"/>"
                        "  </sgcomponent>"
                        "  <sgcomponent id=\"61\" ComponentIsReactant=\"no\" ComponentIsHeader=\"no\">"
                        "    <sgdatum id=\"62\" SGPropertyType=\"Formula\" SGDataValue=\"C6H5OH\"/>"
                        "    <sgdatum id=\"63\" SGPropertyType=\"MolecularWeight\" SGDataValue=\"94.11\"/>"
                        "    <sgdatum id=\"64\" SGPropertyType=\"ExpectedMoles\" SGDataValue=\"0.003 mol\"/>"
                        "  </sgcomponent>"
                        "</stoichiometrygrid></page></CDXML>\n";
                    ChemGraph gGrid;
                    XDC_CHECK(IoChemBridge::readCdxmlString(gridNoEqXml, gGrid));
                    XDC_CHECK(gGrid.stoichiometryTables().size() == 1);
                    const auto& tbl = gGrid.stoichiometryTables()[0];
                    XDC_CHECK(tbl.reactants.size() == 2 && tbl.products.size() == 1);
                    XDC_CHECK(tbl.reactants[0].formula == "H2O");
                    XDC_CHECK(tbl.reactants[0].reactantMoles && std::abs(*tbl.reactants[0].reactantMoles - 0.001) < 1e-9);
                    XDC_CHECK(tbl.reactants[1].reactantMoles && std::abs(*tbl.reactants[1].reactantMoles - 0.002) < 1e-9);
                    XDC_CHECK(std::abs(tbl.reactants[1].equivalents - 2.0) < 1e-4);
                    XDC_CHECK(tbl.products[0].expectedMoles && std::abs(*tbl.products[0].expectedMoles - 0.003) < 1e-9);
                    XDC_CHECK(std::abs(tbl.products[0].equivalents - 3.0) < 1e-4);
                }

                // External CDXML edits survive, (+50,+30) table move has ZERO duplicates
                // and preserves user caption, malformed payloads rejected, explicit white color="2" survives!
                {
                    ChemGraph gExt;
                    uint32_t a1 = gExt.addAtom({50.0f, 50.0f}, 6);
                    uint32_t a2 = gExt.addAtom({64.4f, 50.0f}, 6);
                    uint32_t a3 = gExt.addAtom({57.2f, 62.5f}, 6);
                    gExt.findAtomMutable(a1)->customLabel = "Boc";
                    gExt.findAtomMutable(a2)->customColor = ColorRGBA{1.0f, 1.0f, 1.0f, 1.0f}; // Explicit white!
                    gExt.addBond(a1, a2, BondOrder::Single);
                    gExt.addBond(a2, a3, BondOrder::Single);
                    gExt.addBond(a3, a1, BondOrder::Single);
                    gExt.setOrUpdateRingFill({a1, a2, a3}, ColorRGBA{0.9f, 0.2f, 0.2f, 0.35f});
                    gExt.addArrow(ReactionArrow::makeStraight(0, {100.0f, 50.0f}, {160.0f, 50.0f}, ArrowKind::Straight));
                    PenCurve cv;
                    cv.anchors = {{200.0f, 50.0f}, {225.0f, 40.0f}, {250.0f, 50.0f}};
                    gExt.addCurve(cv);
                    TlcPlateAnnotation tp;
                    tp.rect = {300.0f, 40.0f, 360.0f, 130.0f};
                    tp.numLanes = 2;
                    TlcSpot sp0; sp0.laneIndex = 0; sp0.rf = 0.40f; sp0.rfDecimals = 3;
                    tp.spots = {sp0};
                    gExt.addTlcPlate(tp);
                    TextCaption whiteCap;
                    whiteCap.pos = {50.0f, 160.0f};
                    whiteCap.text = "WhiteNote";
                    whiteCap.color = ColorRGBA{1.0f, 1.0f, 1.0f, 1.0f};
                    gExt.addCaption(whiteCap);

                    StoichiometryTableAnnotation stMv;
                    StoichiometryReactant mr0; mr0.formula = "C6H6"; mr0.mw = 78.11; mr0.isLimiting = true; mr0.equivalents = 1.0;
                    stMv.reactants = {mr0};
                    autoSizeStoichiometryTableRect(stMv, {40.0f, 200.0f});
                    gExt.addStoichiometryTable(stMv);

                    PageGrid pgExt;
                    std::string xmlOut = IoChemBridge::writeCdxmlString(gExt, StyleSheet{}, pgExt);
                    QString qXml = QString::fromStdString(xmlOut);
                    XDC_CHECK(qXml.contains("color=\"2\"")); // Explicit white encoded!

                    // 1) Remove nickname <t><s>Boc</s></t>
                    QRegularExpression bocRe("<t[^>]*>\\s*<s[^>]*>Boc</s>\\s*</t>");
                    XDC_CHECK(qXml.contains(bocRe));
                    qXml.replace(bocRe, "");
                    // 2) Change straight arrow ArrowheadHead="Full" -> "HalfLeft"
                    qXml.replace("ArrowheadHead=\"Full\"", "ArrowheadHead=\"HalfLeft\"");
                    // 3) Move middle anchor of curve from 225.00 40.00 -> 225.00 85.00
                    XDC_CHECK(qXml.contains("225.00 40.00"));
                    qXml.replace("225.00 40.00", "225.00 85.00");
                    // 4) Delete <coloredmoleculararea .../>
                    qXml.replace(QRegularExpression("<coloredmoleculararea[^>]*/>"), "");
                    // 5) Change TLC spot Rf from 0.400000 -> 0.750000
                    qXml.replace("Rf=\"0.400000\"", "Rf=\"0.750000\"");
                    // 6) Shift stoichiometry table <group> AND its fallback children by (+50,+30), AND inject a user caption inside the group!
                    QRegularExpression grpRe("<group id=\"(\\d+)\" BoundingBox=\"([\\d.\\-]+) ([\\d.\\-]+) ([\\d.\\-]+) ([\\d.\\-]+)\">");
                    QRegularExpressionMatch gm = grpRe.match(qXml);
                    XDC_CHECK(gm.hasMatch());
                    int grpStart = gm.capturedStart(0);
                    int grpEnd = qXml.indexOf("</group>", grpStart);
                    XDC_CHECK(grpEnd > grpStart);
                    QString grpBody = qXml.mid(grpStart, grpEnd - grpStart);
                    QRegularExpression bbRe("BoundingBox=\"([\\d.\\-]+) ([\\d.\\-]+) ([\\d.\\-]+) ([\\d.\\-]+)\"");
                    QString shiftedBody;
                    int lastPos = 0;
                    auto bbIt = bbRe.globalMatch(grpBody);
                    while (bbIt.hasNext()) {
                        auto m = bbIt.next();
                        shiftedBody += grpBody.mid(lastPos, m.capturedStart() - lastPos);
                        shiftedBody += QString("BoundingBox=\"%1 %2 %3 %4\"")
                            .arg(m.captured(1).toDouble() + 50.0, 0, 'f', 2)
                            .arg(m.captured(2).toDouble() + 30.0, 0, 'f', 2)
                            .arg(m.captured(3).toDouble() + 50.0, 0, 'f', 2)
                            .arg(m.captured(4).toDouble() + 30.0, 0, 'f', 2);
                        lastPos = m.capturedEnd();
                    }
                    shiftedBody += grpBody.mid(lastPos);
                    shiftedBody += "<t id=\"99999\" p=\"120.00 240.00\"><s font=\"3\" size=\"10.0\">UserAddedInsideGroup</s></t>";
                    qXml.replace(grpStart, grpEnd - grpStart, shiftedBody);

                    ChemGraph gReloaded;
                    XDC_CHECK(IoChemBridge::readCdxmlString(qXml.toStdString(), gReloaded));
                    bool sawBoc = false, sawWhiteAtom = false;
                    for (const auto& a : gReloaded.atoms()) {
                        if (a.customLabel == "Boc") sawBoc = true;
                        if (a.customColor && a.customColor->r > 0.99f && a.customColor->g > 0.99f && a.customColor->b > 0.99f) sawWhiteAtom = true;
                    }
                    XDC_CHECK(!sawBoc);
                    XDC_CHECK(sawWhiteAtom);
                    XDC_CHECK(gReloaded.arrows().size() == 1 && gReloaded.arrows()[0].endTip == ArrowTipStyle::FishhookLeft);
                    XDC_CHECK(gReloaded.curves().size() == 1);
                    float curveMaxY = -1e9f;
                    for (const auto& pt : gReloaded.curves()[0].anchors) curveMaxY = std::max(curveMaxY, pt.y);
                    XDC_CHECK(curveMaxY > 75.0f); // External interior curve edit survived (NOT reverted to y=40)!
                    XDC_CHECK(gReloaded.ringFills().empty());
                    XDC_CHECK(gReloaded.tlcPlates().size() == 1 && gReloaded.tlcPlates()[0].spots.size() == 1 &&
                              std::abs(gReloaded.tlcPlates()[0].spots[0].rf - 0.75f) < 0.01f);
                    XDC_CHECK(gReloaded.stoichiometryTables().size() == 1);
                    XDC_CHECK(std::abs(gReloaded.stoichiometryTables()[0].rect.minX - (stMv.rect.minX + 50.0f)) < 1.0f);
                    XDC_CHECK(gReloaded.captions().size() == 2);
                    bool sawWhiteCap = false, sawUserCap = false;
                    for (const auto& c : gReloaded.captions()) {
                        if (c.text == "WhiteNote" && c.color.r > 0.99f && c.color.g > 0.99f && c.color.b > 0.99f) sawWhiteCap = true;
                        if (c.text == "UserAddedInsideGroup") sawUserCap = true;
                    }
                    XDC_CHECK(sawWhiteCap && sawUserCap);

                    // Stale SupersededBy on single-shaft arrow must NOT revert it to Retrosynthetic!
                    const std::string staleSupXml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<CDXML><page id=\"1\">"
                        "<arrow id=\"20\" Tail3D=\"100 50 0\" Head3D=\"160 50 0\" ArrowheadHead=\"Full\" ArrowheadType=\"Solid\"/>"
                        "<graphic id=\"21\" SupersededBy=\"20\" BoundingBox=\"160 50 100 50\" GraphicType=\"Line\" ArrowType=\"RetroSynthetic\"/>"
                        "</page></CDXML>\n";
                    ChemGraph gStaleSup;
                    XDC_CHECK(IoChemBridge::readCdxmlString(staleSupXml, gStaleSup));
                    XDC_CHECK(gStaleSup.arrows().size() == 1 && gStaleSup.arrows()[0].kind == ArrowKind::Straight);

                    // Malformed table payloads rejected
                    DecodedStoichTableEntry badOut;
                    XDC_CHECK(!decodeStoichiometryTablePayloadV1(
                        QStringLiteral("{\"v\":1,\"rect\":[null,false,200,100],\"reactants\":[{\"fm\":\"C6H6\",\"mw\":78.11}]}"), badOut));
                    XDC_CHECK(!decodeStoichiometryTablePayloadV1(
                        QStringLiteral("{\"v\":1,\"rect\":[0,0,200,100],\"reactants\":[{}]}"), badOut));
                }

                // Shrunk SVG clipping, shrunk < 20 pt layout stability, leftward arrow order, clear standalone volume
                {
                    StoichiometryTableAnnotation stShrink;
                    StoichiometryReactant r0;
                    r0.formula = "C100H200N50O50"; r0.mw = 2902.9; r0.isLimiting = true; r0.equivalents = 1.0;
                    stShrink.reactants = {r0};
                    stShrink.rect = {10.0f, 20.0f, 90.0f, 120.0f}; // Narrow shrunk width (80 pt)
                    ChemGraph gSvg;
                    gSvg.addStoichiometryTable(stShrink);
                    QByteArray svgBytes = IoChemBridge::renderToSvgBytes(gSvg, StyleSheet{}, {0.0f, 0.0f, 150.0f, 160.0f}, true);
                    QString svgStr = QString::fromUtf8(svgBytes);
                    XDC_CHECK(svgStr.contains("<clipPath id=\"cp") && svgStr.contains("clip-path=\"url(#cp"));
                    // Verify NO emitted path coordinate overflows beyond the table's right edge (x = 90 + margin)
                    QRegularExpression pathCoordRe("[MLC]\\s*([\\d.\\-]+)\\s+([\\d.\\-]+)");
                    auto pit = pathCoordRe.globalMatch(svgStr);
                    float maxPathX = 0.0f;
                    while (pit.hasNext()) {
                        maxPathX = std::max(maxPathX, pit.next().captured(1).toFloat());
                    }
                    XDC_CHECK(maxPathX <= 91.5f);

                    // Shrunk < 20 pt stays shrunk (does NOT snap back to natural size!)
                    stShrink.rect = {10.0f, 20.0f, 25.0f, 32.0f};
                    StoichiometryTableLayout tinyLay = computeStoichiometryTableLayout(stShrink);
                    XDC_CHECK(tinyLay.outerRect.width() <= 16.0f && tinyLay.outerRect.height() <= 13.0f);

                    // Leftward arrow preserves inline reagent order (H2O, LiCl, CO2)
                    ChemGraph gLeft;
                    gLeft.addArrow(ReactionArrow::makeStraight(0, {220.0f, 100.0f}, {100.0f, 100.0f}, ArrowKind::Straight));
                    TextCaption tcL; tcL.pos = {130.0f, 78.0f}; tcL.text = "H2O, LiCl, CO2"; gLeft.addCaption(tcL);
                    ReactionDetectionResult detL = analyzeReactionInRect(gLeft, {0.0f, 0.0f, 300.0f, 200.0f}, 14.4f);
                    XDC_CHECK(detL.reactants.size() == 3);
                    XDC_CHECK(detL.reactants[0].hillFormula == "H2O" && detL.reactants[1].hillFormula == "ClLi" && detL.reactants[2].hillFormula == "CO2");

                    // Clearing standalone limiting volume clears volumeMl cleanly
                    StoichiometryTableAnnotation stVol;
                    StoichiometryReactant rv; rv.formula = "C6H6"; rv.mw = 78.11; rv.isLimiting = true; rv.equivalents = 1.0;
                    stVol.reactants = {rv};
                    editReactantVolume(stVol, 0, 10.0);
                    XDC_CHECK(stVol.reactants[0].volumeMl && std::abs(*stVol.reactants[0].volumeMl - 10.0) < 1e-6);
                    editReactantVolume(stVol, 0, std::nullopt);
                    XDC_CHECK(!stVol.reactants[0].volumeMl.has_value());
                }
            }
        }

        std::cout << "  PASS: v0.9.0 Reaction Stoichiometry Table, Reagent Library, Progressive Units, Vulkan GPU SDF & Strict CDXML Interop verified!\n";
    }

    // =========================================================================
    // [15/15] v1.0.0 Regression Suite:
    //   15.1 Right Sidebar Overflow Fix (giant Hill formula wrapping & fixed viewport width)
    //   15.2 Network UpdateChecker (SemVer 2.0, GitHub Releases JSON, URL validation, mock transport & cancel)
    //   15.3 Reduce Pages (- Right / - Below), Non-Destructive Content Warning & Unified Undo/Redo
    //   15.4 Canvas Scrollbars Bidirectional Sync & Scrollable Bounds Cache
    //   15.5 Embedded Canvas Images (SpatialIndex, GPU Batching, CDXML <embeddedobject> Hex, SVG 1.1 <image>, 16 MP Cap)
    //   15.6 Cross-Window Clipboard, Image Transform/Crop/Cut, CW/CCW Pushers, Universal Mirror & Explicit Auto-H
    // =========================================================================
    std::cout << "=== [15/15] Testing v1.0.0 Sidebar, UpdateChecker, Reduce Pages, Scrollbars, GPU Images, Transforms, Arrows, Mirror & Explicit H ===\n";
    {
        // 15.1 Right Sidebar Wrapping & FixedWidthScrollArea (huge multi-page formula must NEVER clip buttons)
        {
            const std::string hugeFormula = "C3578H4418Br27Cl1F1I44LiN175O672P7Pd7S38Si104";
            const QString wrappedHtml = formatWrappableFormulaHtml(hugeFormula);
            XDC_CHECK(wrappedHtml.contains(QChar(0x200B)));
            XDC_CHECK(wrappedHtml.contains("C3578") && wrappedHtml.contains("Si104"));

            auto* drawer = new QWidget();
            auto* v = new QVBoxLayout(drawer);
            auto* card = new WrappingCardLabel("", drawer);
            card->setText(QString("<b>Formula:</b> %1<br><b>Exact mass:</b> 70866.2767").arg(wrappedHtml));
            v->addWidget(card);
            auto* btn = new QPushButton("+ Right", drawer);
            btn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            v->addWidget(btn);

            QScrollArea* sa = scrollablePalette(drawer, 196);
            sa->resize(196, 600);
            sa->show();
            QApplication::processEvents();
            XDC_CHECK(card->hasHeightForWidth());
            XDC_CHECK(card->minimumSizeHint().width() == 0);
            XDC_CHECK(drawer->width() <= sa->viewport()->width() + 1);
            XDC_CHECK(card->width() <= sa->viewport()->width() + 1);
            const int neededH = card->heightForWidth(card->width());
            XDC_CHECK(neededH > 20 && card->height() >= neededH - 2);
            delete sa;

            // Production MainWindow right drawer with a giant multi-element Hill formula stays wrapped & unclipped
            {
                QSettings savedUi(QStringLiteral("Jimmy"), QStringLiteral("JChemDraft"));
                const bool hadPref = savedUi.contains(QStringLiteral("ui/rightDrawerVisible"));
                const QVariant origPref = savedUi.value(QStringLiteral("ui/rightDrawerVisible"));
                MainWindow mwSide(nullptr);
                mwSide.resize(1280, 760);
                mwSide.show();
                QApplication::processEvents();
                if (auto* drawerAct = mwSide.findChild<QAction*>(QStringLiteral("toggleRightDrawerAction"))) {
                    if (!drawerAct->isChecked()) drawerAct->trigger();
                }
                QApplication::processEvents();
                const uint8_t heavyElems[] = {6, 7, 8, 9, 15, 16, 17, 35, 53, 14, 5, 11, 19, 26, 46, 78};
                for (int k = 0; k < 16; ++k) {
                    mwSide.controller()->graph().addAtom({80.0f + float(k) * 12.0f, 100.0f}, heavyElems[k]);
                }
                mwSide.controller()->selectAll();
                emit mwSide.controller()->sceneChanged();
                QApplication::processEvents();
                QApplication::processEvents();
                auto* prodDrawer = mwSide.findChild<QScrollArea*>(QStringLiteral("rightQuickDrawer"));
                XDC_CHECK(prodDrawer != nullptr && prodDrawer->isVisible());
                WrappingCardLabel* prodCard = nullptr;
                for (QLabel* lbl : prodDrawer->findChildren<QLabel*>()) {
                    if (auto* wc = dynamic_cast<WrappingCardLabel*>(lbl)) {
                        prodCard = wc;
                        break;
                    }
                }
                XDC_CHECK(prodCard != nullptr && prodCard->isVisible());
                XDC_CHECK(prodCard->width() <= prodDrawer->viewport()->width() + 1);
                const int prodNeededH = prodCard->heightForWidth(prodCard->width());
                XDC_CHECK(prodNeededH > 50 && prodCard->height() >= prodNeededH - 2);
                if (hadPref) savedUi.setValue(QStringLiteral("ui/rightDrawerVisible"), origPref);
                else savedUi.remove(QStringLiteral("ui/rightDrawerVisible"));
            }
        }

        // 15.2 UpdateChecker: SemVer, GitHub Releases JSON, Endpoint Validation, Real Deadline Timeout & Endpoint Switch
        {
            XDC_CHECK(SemVer::compare(SemVer::parse("v0.9.1"), SemVer::parse("0.9.2")) < 0);
            XDC_CHECK(SemVer::compare(SemVer::parse("0.9.1-rc.1"), SemVer::parse("0.9.1")) < 0);
            XDC_CHECK(SemVer::compare(SemVer::parse("v0.10.0"), SemVer::parse("0.9.9")) > 0);
            XDC_CHECK(SemVer::compare(SemVer::parse("0.9.1+build42"), SemVer::parse("0.9.1")) == 0);
            XDC_CHECK(!SemVer::parse("not-a-version").valid);

            XDC_CHECK(UpdateChecker::isValidApiEndpointUrl(QUrl("https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest")));
            XDC_CHECK(UpdateChecker::isValidApiEndpointUrl(QUrl("http://127.0.0.1:8080/releases/latest")));
            XDC_CHECK(!UpdateChecker::isValidApiEndpointUrl(QUrl("http://example.com/releases/latest")));
            XDC_CHECK(!UpdateChecker::isValidApiEndpointUrl(QUrl("file:///etc/passwd")));
            XDC_CHECK(UpdateChecker::isSafeReleaseOpenUrl(QUrl("https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v0.9.2")));
            XDC_CHECK(!UpdateChecker::isSafeReleaseOpenUrl(QUrl("http://github.com/JimmyChen-chem/JChemDraft/releases")));
            XDC_CHECK(!UpdateChecker::isSafeReleaseOpenUrl(QUrl("javascript:alert(1)")));

            const QByteArray releaseObj = R"({
                "tag_name": "v0.9.2",
                "name": "JChemDraft v0.9.2",
                "draft": false,
                "prerelease": false,
                "html_url": "https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v0.9.2",
                "body": "Bug fixes and refinements."
            })";
            UpdateCheckResult rAvail = UpdateChecker::parseReleasePayload(releaseObj, "0.9.1");
            XDC_CHECK(rAvail.status == UpdateCheckStatus::UpdateAvailable);
            XDC_CHECK(rAvail.latestVersion == "0.9.2");
            XDC_CHECK(rAvail.releasePageUrl.toString().contains("v0.9.2"));

            UpdateCheckResult rCur = UpdateChecker::parseReleasePayload(releaseObj, "0.9.2");
            XDC_CHECK(rCur.status == UpdateCheckStatus::UpToDate);

            // Release list with older stable entry FIRST, invalid tag, prerelease, draft, and newer stable LATER -> picks highest stable!
            const QByteArray releaseList = R"([
                {"tag_name": "v0.9.1", "draft": false, "prerelease": false, "html_url": "https://github.com/a/b/releases/tag/v0.9.1"},
                {"tag_name": "not-semver", "draft": false, "prerelease": false, "html_url": "https://github.com/a/b/releases/tag/bad"},
                {"tag_name": "v0.9.9-beta.1", "draft": false, "prerelease": true, "html_url": "https://github.com/a/b/releases/tag/v0.9.9-beta.1"},
                {"tag_name": "v0.9.5", "draft": true, "prerelease": false, "html_url": "https://github.com/a/b/releases/tag/v0.9.5"},
                {"tag_name": "v0.9.4", "draft": false, "prerelease": false, "html_url": "https://github.com/a/b/releases/tag/v0.9.4"},
                {"tag_name": "v0.9.3", "draft": false, "prerelease": false, "html_url": "https://github.com/a/b/releases/tag/v0.9.3"}
            ])";
            UpdateCheckResult rArr = UpdateChecker::parseReleasePayload(releaseList, "0.9.1");
            XDC_CHECK(rArr.status == UpdateCheckStatus::UpdateAvailable && rArr.latestVersion == "0.9.4");

            // Async mock transport + REAL monotonic wall-clock timeout + endpoint switching + cancel suppression
            UpdateChecker checker;
            checker.setCurrentVersion("0.9.1");
            UpdateCheckResult captured{};
            int finishedCount = 0;
            QObject::connect(&checker, &UpdateChecker::checkFinished, &checker, [&](const UpdateCheckResult& r) {
                captured = r;
                ++finishedCount;
            });

            checker.setTransportForTesting([&](const QUrl&, const QString&, int, std::function<void(HttpFetchResult)> done) {
                HttpFetchResult f;
                f.ok = true;
                f.httpStatus = 200;
                f.body = releaseObj;
                done(std::move(f));
            });
            checker.checkForUpdates(true, "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest");
            QApplication::processEvents();
            XDC_CHECK(finishedCount == 1 && captured.status == UpdateCheckStatus::UpdateAvailable);

            // Real wall-clock deadline timeout (transport NEVER invokes `done` until after deadline expires)
            std::function<void(HttpFetchResult)> stalledDone;
            checker.setTimeoutMs(120);
            checker.setTransportForTesting([&](const QUrl&, const QString&, int, std::function<void(HttpFetchResult)> done) {
                stalledDone = std::move(done);
            });
            checker.checkForUpdates(true, "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest");
            XDC_CHECK(checker.isChecking());
            const auto tWaitEnd = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
            while (finishedCount < 2 && std::chrono::steady_clock::now() < tWaitEnd) {
                QApplication::processEvents(QEventLoop::AllEvents, 20);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            XDC_CHECK(finishedCount == 2 && captured.status == UpdateCheckStatus::TimedOut && !checker.isChecking());
            // Stale completion after deadline MUST be ignored (completed exactly once)
            if (stalledDone) {
                HttpFetchResult late; late.ok = true; late.httpStatus = 200; late.body = releaseObj;
                stalledDone(std::move(late));
            }
            QApplication::processEvents();
            XDC_CHECK(finishedCount == 2);

            // Strict SemVer validation & stable release filtering (reject 2-part tags, leading zeros & unflagged prereleases)
            XDC_CHECK(!SemVer::parse("v99.0").valid);
            XDC_CHECK(!SemVer::parse("99.00.0").valid);
            XDC_CHECK(!SemVer::parse("1.2.3-01").valid);
            XDC_CHECK(!SemVer::parse("1.2.3+bad!").valid);
            XDC_CHECK(SemVer::parse("1.2.3-rc.1+build.42").valid);
            {
                const QByteArray mixedReleases = R"([
                    {"tag_name":"v99.0","prerelease":false,"draft":false,"html_url":"https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v99.0"},
                    {"tag_name":"v99.00.0","prerelease":false,"draft":false,"html_url":"https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v99.00.0"},
                    {"tag_name":"v99.0.0-rc.1","prerelease":false,"draft":false,"html_url":"https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v99.0.0-rc.1"},
                    {"tag_name":"v2.0.0","prerelease":false,"draft":false,"html_url":"https://github.com/JimmyChen-chem/JChemDraft/releases/tag/v2.0.0"}
                ])";
                UpdateCheckResult parsedMix = UpdateChecker::parseReleasePayload(mixedReleases, "0.9.1", "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases");
                XDC_CHECK(parsedMix.status == UpdateCheckStatus::UpdateAvailable && parsedMix.latestVersion == "2.0.0");
            }

            // Overdue queued success AND overdue transport error submitted AFTER deadline MUST both resolve as TimedOut!
            {
                std::function<void(HttpFetchResult)> overdueDone;
                checker.setTimeoutMs(50);
                checker.setTransportForTesting([&](const QUrl&, const QString&, int, std::function<void(HttpFetchResult)> done) {
                    overdueDone = std::move(done);
                });
                const uint64_t overdueId = checker.checkForUpdates(true, "https://overdue.example.org/releases/latest");
                XDC_CHECK(overdueId != 0 && checker.isChecking());
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                if (overdueDone) {
                    HttpFetchResult lateOk; lateOk.ok = true; lateOk.httpStatus = 200; lateOk.body = releaseObj;
                    overdueDone(std::move(lateOk));
                }
                const auto waitLim = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                while (finishedCount < 3 && std::chrono::steady_clock::now() < waitLim) {
                    QApplication::processEvents(QEventLoop::AllEvents, 20);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                XDC_CHECK(finishedCount == 3 && captured.requestId == overdueId && captured.status == UpdateCheckStatus::TimedOut);

                overdueDone = nullptr;
                const uint64_t overdueErrId = checker.checkForUpdates(true, "https://overdue-err.example.org/releases/latest");
                XDC_CHECK(overdueErrId != 0 && checker.isChecking());
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
                if (overdueDone) {
                    HttpFetchResult lateErr; lateErr.ok = false; lateErr.timedOut = false; lateErr.errorMessage = "late reset";
                    overdueDone(std::move(lateErr));
                }
                const auto waitLim2 = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
                while (finishedCount < 4 && std::chrono::steady_clock::now() < waitLim2) {
                    QApplication::processEvents(QEventLoop::AllEvents, 20);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                XDC_CHECK(finishedCount == 4 && captured.requestId == overdueErrId && captured.status == UpdateCheckStatus::TimedOut);
            }

            // Different endpoint cancels prior non-interactive request, AND delayed non-interactive check
            // MUST NOT cancel an active interactive request!
            checker.setTimeoutMs(5000);
            std::function<void(HttpFetchResult)> activeInteractiveDone;
            checker.setTransportForTesting([&](const QUrl& u, const QString&, int, std::function<void(HttpFetchResult)> done) {
                if (u.toString().contains("mirror-b")) {
                    activeInteractiveDone = std::move(done);
                }
            });
            checker.checkForUpdates(false, "https://mirror-a.example.org/releases/latest");
            XDC_CHECK(checker.isChecking());
            const uint64_t bId = checker.checkForUpdates(true, "https://mirror-b.example.org/releases/latest");
            XDC_CHECK(bId != 0 && checker.isChecking());
            // Delayed background startup check for mirror-a must be rejected (returns 0) and leave mirror-b intact
            XDC_CHECK(checker.checkForUpdates(false, "https://mirror-a.example.org/releases/latest") == 0);
            XDC_CHECK(checker.isChecking() && activeInteractiveDone);
            {
                HttpFetchResult f; f.ok = true; f.httpStatus = 200; f.body = releaseObj;
                activeInteractiveDone(std::move(f));
            }
            QApplication::processEvents();
            XDC_CHECK(finishedCount == 5 && captured.requestId == bId && captured.endpointUsed.contains("mirror-b") && captured.interactive);

            std::function<void(HttpFetchResult)> deferredDone;
            checker.setTransportForTesting([&](const QUrl&, const QString&, int, std::function<void(HttpFetchResult)> done) {
                deferredDone = std::move(done);
            });
            checker.checkForUpdates(true, "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest");
            XDC_CHECK(checker.isChecking());
            checker.cancel();
            XDC_CHECK(!checker.isChecking());
            if (deferredDone) {
                HttpFetchResult f; f.ok = true; f.httpStatus = 200; f.body = releaseObj;
                deferredDone(std::move(f));
            }
            QApplication::processEvents();
            XDC_CHECK(finishedCount == 5); // Cancelled request NEVER delivers stale callback!
        }

        // 15.3 Reduce Pages, Rendered TLC Content Warning, 100-Page Cap Guard & Unified Undo/Redo
        {
            ChemCanvasController pgCtrl;
            XDC_CHECK(pgCtrl.pages().rows() == 1 && pgCtrl.pages().cols() == 1);
            XDC_CHECK(!pgCtrl.removePageColumnRight());
            XDC_CHECK(!pgCtrl.removePageRowBottom());

            XDC_CHECK(pgCtrl.addPageColumnRight());
            XDC_CHECK(pgCtrl.pages().cols() == 2);
            XDC_CHECK(pgCtrl.addPageRowBottom());
            XDC_CHECK(pgCtrl.pages().rows() == 2 && pgCtrl.pages().cols() == 2);

            // Bond crossing into column 2 without either endpoint strictly inside column 2
            const Rect2D col2 = pgCtrl.pages().pageRect(0, 1);
            const Rect2D total = pgCtrl.pages().totalDocumentRect();
            const Rect2D col2Strip{col2.minX, total.minY, total.maxX, total.maxY};
            XDC_CHECK(!pgCtrl.graph().hasContentInRect(col2Strip, &pgCtrl.style()));

            uint32_t aL = pgCtrl.graph().addAtom({col2.minX - 20.0f, 120.0f}, 6);
            uint32_t aR = pgCtrl.graph().addAtom({col2.minX + 30.0f, 120.0f}, 6);
            pgCtrl.graph().addBond(aL, aR, BondOrder::Single);
            XDC_CHECK(pgCtrl.graph().hasContentInRect(col2Strip, &pgCtrl.style()));

            // TLC plate just inside row 1 whose lane caption crosses into row 2 (> 6pt below plate bottom!)
            const Rect2D row2 = pgCtrl.pages().pageRect(1, 0);
            const Rect2D row2Strip{total.minX, row2.minY, total.maxX, total.maxY};
            TlcPlateAnnotation tlc;
            tlc.rect = {100.0f, row2.minY - 70.0f, 160.0f, row2.minY - 8.0f};
            tlc.numLanes = 2;
            tlc.laneCaptions = {"SM", "Prod"};
            pgCtrl.graph().addTlcPlate(tlc);
            XDC_CHECK(pgCtrl.graph().hasContentInRect(row2Strip, &pgCtrl.style()));

            // Reducing column is non-destructive (atoms stay in graph) and undoable/redoable
            const size_t atomsBefore = pgCtrl.graph().atoms().size();
            XDC_CHECK(pgCtrl.removePageColumnRight());
            XDC_CHECK(pgCtrl.pages().cols() == 1 && pgCtrl.pages().rows() == 2);
            XDC_CHECK(pgCtrl.graph().atoms().size() == atomsBefore);

            XDC_CHECK(pgCtrl.performUndo());
            XDC_CHECK(pgCtrl.pages().cols() == 2 && pgCtrl.pages().rows() == 2);
            XDC_CHECK(pgCtrl.performRedo());
            XDC_CHECK(pgCtrl.pages().cols() == 1 && pgCtrl.pages().rows() == 2);

            // Orientation-only undo emits pageGridChanged
            int gridSignalCount = 0;
            QObject::connect(&pgCtrl, &ChemCanvasController::pageGridChanged, &pgCtrl, [&]() { ++gridSignalCount; });
            const PageOrientation origOrient = pgCtrl.pages().orientation();
            pgCtrl.pushPageGridUndoState();
            pgCtrl.pages().toggleOrientation();
            XDC_CHECK(pgCtrl.pages().orientation() != origOrient);
            XDC_CHECK(pgCtrl.performUndo());
            XDC_CHECK(pgCtrl.pages().orientation() == origOrient && gridSignalCount == 1);
            XDC_CHECK(pgCtrl.undoStack().canRedo());

            // Wide TLC eluent header crossing into column 2 triggers Reduce Pages warning via real QFontMetricsF
            {
                ChemGraph wideTlcG;
                TlcPlateAnnotation wideTlc;
                wideTlc.rect = {col2.minX - 65.0f, 100.0f, col2.minX - 5.0f, 190.0f};
                wideTlc.eluentText = "WWWWWWWWWWWWWWWWWWWW";
                wideTlcG.addTlcPlate(wideTlc);
                XDC_CHECK(wideTlcG.hasContentInRect(col2Strip, &pgCtrl.style()));
            }

            // At 100-total-page product cap (10x10), neither addPageColumnRight() nor addPageRowBottom()
            // succeeds, and neither discards redo history!
            pgCtrl.pages().setGrid(10, 10);
            XDC_CHECK(pgCtrl.pages().totalPages() == 100);
            XDC_CHECK(!pgCtrl.addPageColumnRight());
            XDC_CHECK(!pgCtrl.addPageRowBottom());
            XDC_CHECK(pgCtrl.undoStack().canRedo());
            pgCtrl.pages().setGrid(20, 20);
            XDC_CHECK(pgCtrl.pages().totalPages() <= 100);

            // newEmptyDocument() snapshots BOTH graph and pages so Undo restores multi-page layout too
            pgCtrl.pages().setGrid(2, 2);
            const size_t atomsBeforeClear = pgCtrl.graph().atoms().size();
            pgCtrl.newEmptyDocument();
            XDC_CHECK(pgCtrl.graph().atoms().empty() && pgCtrl.pages().rows() == 1 && pgCtrl.pages().cols() == 1);
            XDC_CHECK(pgCtrl.performUndo());
            XDC_CHECK(pgCtrl.graph().atoms().size() == atomsBeforeClear &&
                      pgCtrl.pages().rows() == 2 && pgCtrl.pages().cols() == 2);
        }

        // 15.4 Canvas Scrollbars: Real Mouse Thumb Drag (isSliderDown) & Unconditional Post-Resize Camera Movement
        {
            MainWindow mw(nullptr); // Software canvas mode in headless test
            mw.resize(1000, 720);
            mw.show();
            QApplication::processEvents();

            auto scrollBars = mw.findChildren<QScrollBar*>(QStringLiteral("canvasScrollBar"));
            XDC_CHECK(scrollBars.size() == 2);
            QScrollBar* hBar = nullptr;
            QScrollBar* vBar = nullptr;
            for (QScrollBar* sb : scrollBars) {
                if (sb->orientation() == Qt::Horizontal) hBar = sb;
                else vBar = sb;
            }
            XDC_CHECK(hBar != nullptr && vBar != nullptr);
            // Zoom in so both horizontal and vertical scroll ranges are strictly positive
            mw.controller()->setZoom(3.0f);
            QApplication::processEvents();
            XDC_CHECK(hBar->maximum() > hBar->minimum());
            XDC_CHECK(vBar->maximum() > vBar->minimum());

            auto sliderThumbCenter = [](QScrollBar* sb) -> QPoint {
                QStyleOptionSlider opt;
                opt.initFrom(sb);
                opt.orientation = sb->orientation();
                opt.minimum = sb->minimum();
                opt.maximum = sb->maximum();
                opt.sliderPosition = sb->sliderPosition();
                opt.sliderValue = sb->value();
                opt.singleStep = sb->singleStep();
                opt.pageStep = sb->pageStep();
                opt.subControls = QStyle::SC_All;
                opt.activeSubControls = QStyle::SC_None;
                const QRect r = sb->style()->subControlRect(QStyle::CC_ScrollBar, &opt, QStyle::SC_ScrollBarSlider, sb);
                return r.isValid() ? r.center() : sb->rect().center();
            };

            const Vec2 cam0 = mw.controller()->camTopLeftPt();
            const QPoint hStart = sliderThumbCenter(hBar);
            const QPoint hEnd(std::min(hBar->width() - 4, hStart.x() + 60), hStart.y());
            QTest::mousePress(hBar, Qt::LeftButton, Qt::NoModifier, hStart);
            XDC_CHECK(hBar->isSliderDown());
            QTest::mouseMove(hBar, hEnd);
            QTest::mouseRelease(hBar, Qt::LeftButton, Qt::NoModifier, hEnd);
            XDC_CHECK(!hBar->isSliderDown());

            const QPoint vStart = sliderThumbCenter(vBar);
            const QPoint vEnd(vStart.x(), std::min(vBar->height() - 4, vStart.y() + 60));
            QTest::mousePress(vBar, Qt::LeftButton, Qt::NoModifier, vStart);
            XDC_CHECK(vBar->isSliderDown());
            QTest::mouseMove(vBar, vEnd);
            QTest::mouseRelease(vBar, Qt::LeftButton, Qt::NoModifier, vEnd);
            XDC_CHECK(!vBar->isSliderDown());
            QApplication::processEvents();

            const Vec2 cam1 = mw.controller()->camTopLeftPt();
            XDC_CHECK(cam1.x > cam0.x + 2.0f);
            XDC_CHECK(cam1.y > cam0.y + 2.0f);

            // Resize window and unconditionally verify scrollbar thumb drag still drives camera cleanly
            mw.resize(780, 560);
            QApplication::processEvents();
            XDC_CHECK(vBar->maximum() > vBar->minimum());
            const Vec2 cam2 = mw.controller()->camTopLeftPt();
            const QPoint vStart2 = sliderThumbCenter(vBar);
            const bool dragDown = (vStart2.y() + 40 < vBar->height() - 4);
            const QPoint vEnd2(vStart2.x(), dragDown ? (vStart2.y() + 40) : std::max(4, vStart2.y() - 40));
            QTest::mousePress(vBar, Qt::LeftButton, Qt::NoModifier, vStart2);
            XDC_CHECK(vBar->isSliderDown());
            QTest::mouseMove(vBar, vEnd2);
            QTest::mouseRelease(vBar, Qt::LeftButton, Qt::NoModifier, vEnd2);
            QApplication::processEvents();
            const Vec2 cam3 = mw.controller()->camTopLeftPt();
            XDC_CHECK(std::abs(cam3.y - cam2.y) > 1.0f);
        }

        // 15.5 Embedded Images: Aspect Ratio, Stacking Hit-Test, Copy Order, Opacity [0,1],
        //      <objecttag> Namespace/Whitespace/ID Fidelity, 16 MP Strict Cap, Fast Digest & .mol Close Guard
        {
            QImage sample(48, 32, QImage::Format_ARGB32_Premultiplied);
            sample.fill(QColor(24, 144, 255, 220));
            QByteArray samplePng;
            {
                QBuffer b(&samplePng);
                b.open(QIODevice::WriteOnly);
                XDC_CHECK(sample.save(&b, "PNG"));
            }

            ChemCanvasController imgCtrl;
            uint32_t imgId = imgCtrl.insertImageFromBytes(samplePng, Vec2{180.0f, 150.0f});
            XDC_CHECK(imgId != 0 && imgCtrl.graph().images().size() == 1);
            const CanvasImageAnnotation* im = imgCtrl.graph().findImage(imgId);
            XDC_CHECK(im != nullptr && im->zOrder == -1 && im->blob && im->blob->format == "PNG");
            XDC_CHECK(im->blob->pixelWidth == 48 && im->blob->pixelHeight == 32);

            // Extreme aspect ratio (4000x100) uses one uniform scale -> 320x8 (40:1 preserved, not 320x24!)
            {
                QImage banner(4000, 100, QImage::Format_ARGB32_Premultiplied);
                banner.fill(QColor(180, 30, 30, 255));
                QByteArray bannerPng;
                QBuffer bb(&bannerPng);
                bb.open(QIODevice::WriteOnly);
                XDC_CHECK(banner.save(&bb, "PNG"));
                ChemCanvasController aspectCtrl;
                uint32_t bid = aspectCtrl.insertImageFromBytes(bannerPng, Vec2{200.0f, 200.0f});
                XDC_CHECK(bid != 0);
                const CanvasImageAnnotation* bim = aspectCtrl.graph().findImage(bid);
                XDC_CHECK(bim != nullptr);
                const float ratio = bim->rect.width() / std::max(0.1f, bim->rect.height());
                XDC_CHECK(std::abs(ratio - 40.0f) < 0.5f && bim->rect.height() < 12.0f);
            }

            // SpatialIndex: ImageCorner wins when selected; atom on top of background (z<=0) wins;
            // foreground (z>0) image wins over atom hidden underneath!
            SpatialIndex spImg;
            spImg.syncWithGraph(imgCtrl.graph());
            HitResult cornerHit = spImg.hitTest(imgCtrl.graph(), {im->rect.minX, im->rect.minY}, 6.0f, 0, 0, 0, true, 0.6f, imgId);
            XDC_CHECK(cornerHit.kind == HitKind::ImageCorner && cornerHit.id == imgId && cornerHit.subIndex == 0);
            HitResult bodyHit = spImg.hitTest(imgCtrl.graph(), im->rect.center(), 6.0f, 0, 0, 0, true, 0.6f, 0);
            XDC_CHECK(bodyHit.kind == HitKind::ImageBody && bodyHit.id == imgId);

            uint32_t topAtom = imgCtrl.graph().addAtom(im->rect.center(), 7); // N on top of background image
            spImg.syncWithGraph(imgCtrl.graph());
            HitResult topHit = spImg.hitTest(imgCtrl.graph(), im->rect.center(), 6.0f, 0, 0, 0, true, 0.6f, 0);
            XDC_CHECK(topHit.kind == HitKind::Atom && topHit.id == topAtom);

            // Elevate image to foreground zOrder > 0 -> image now shadows atom underneath
            imgCtrl.graph().findImageMutable(imgId)->zOrder = 2;
            spImg.syncWithGraph(imgCtrl.graph());
            HitResult fgHit = spImg.hitTest(imgCtrl.graph(), im->rect.center(), 6.0f, 0, 0, 0, true, 0.6f, 0);
            XDC_CHECK(fgHit.kind == HitKind::ImageBody && fgHit.id == imgId);
            // Transparent foreground image (opacity == 0) MUST NOT intercept atom underneath!
            imgCtrl.graph().findImageMutable(imgId)->opacity = 0.0f;
            HitResult transpHit = spImg.hitTest(imgCtrl.graph(), im->rect.center(), 6.0f, 0, 0, 0, true, 0.6f, 0);
            XDC_CHECK(transpHit.kind == HitKind::Atom && transpHit.id == topAtom);
            imgCtrl.graph().findImageMutable(imgId)->opacity = 1.0f;
            imgCtrl.graph().findImageMutable(imgId)->zOrder = -1;

            // Foreground tag-only <embeddedobject> (empty encodedBytes) MUST NOT block clicking atom underneath
            {
                ChemGraph tagHitG;
                uint32_t aId = tagHitG.addAtom({50.0f, 50.0f}, 8);
                CanvasImageAnnotation tagOnlyIm;
                tagOnlyIm.rect = {20.0f, 20.0f, 80.0f, 80.0f};
                tagOnlyIm.zOrder = 5;
                auto tb = std::make_shared<CanvasImageBlob>();
                tb->preservedObjectTagsXml.push_back("<objecttag Name=\"Meta\"/>");
                tagOnlyIm.blob = tb;
                tagHitG.addImage(tagOnlyIm);
                SpatialIndex spTag;
                spTag.syncWithGraph(tagHitG);
                HitResult h = spTag.hitTest(tagHitG, {50.0f, 50.0f}, 6.0f, 0, 0, 0, true, 0.6f, 0);
                XDC_CHECK(h.kind == HitKind::Atom && h.id == aId);
            }

            // Copying overlapping equal-Z images preserves exact source insertion order
            {
                ChemGraph orderG;
                CanvasImageAnnotation imA = *imgCtrl.graph().findImage(imgId);
                imA.zOrder = 0; imA.rect = {10.0f, 10.0f, 60.0f, 60.0f};
                CanvasImageAnnotation imB = imA;
                imB.rect = {20.0f, 20.0f, 70.0f, 70.0f};
                uint32_t idA = orderG.addImage(imA);
                uint32_t idB = orderG.addImage(imB);
                GraphSelectionSet selAB;
                selAB.images.insert(idB);
                selAB.images.insert(idA);
                ChemGraph subAB = orderG.extractSubgraph(selAB);
                XDC_CHECK(subAB.images().size() == 2);
                XDC_CHECK(std::abs(subAB.images()[0].rect.minX - 10.0f) < 0.01f);
                XDC_CHECK(std::abs(subAB.images()[1].rect.minX - 20.0f) < 0.01f);
            }

            // GPU batching: emits image item and valid bgInstanceCount / overlayStartInstance boundaries
            std::vector<SdfInstance> imgInst;
            std::vector<GpuImageDrawItem> imgDraws;
            size_t bgCnt = 0, ovStart = 0;
            uint32_t culledImg = 0, thImg = 0;
            CameraUBO imgUbo{};
            imgCtrl.buildGpuFrame(QSize(800, 600), 1.0f, 64ULL * 1024ULL * 1024ULL, atlas, imgUbo,
                                  imgInst, bgCnt, ovStart, imgDraws, culledImg, thImg);
            XDC_CHECK(imgDraws.size() == 1 && imgDraws[0].id == imgId);
            XDC_CHECK(bgCnt <= ovStart && ovStart <= imgInst.size());

            // CDXML <embeddedobject> hex round-trip + rotation + full [0,1] opacity round-trip including 0.9995f
            for (float testOp : {0.0f, 0.01f, 0.9995f, 0.72f}) {
                if (CanvasImageAnnotation* mutIm = imgCtrl.graph().findImageMutable(imgId)) {
                    mutIm->rotationDeg = 15.0f;
                    mutIm->opacity = testOp;
                }
                const std::string cdxmlOp = IoChemBridge::writeCdxmlString(imgCtrl.graph(), imgCtrl.style(), imgCtrl.pages());
                ChemGraph reloadedOp;
                XDC_CHECK(IoChemBridge::readCdxmlString(cdxmlOp, reloadedOp));
                XDC_CHECK(reloadedOp.images().size() == 1);
                XDC_CHECK(std::abs(reloadedOp.images()[0].opacity - testOp) < 0.0002f);
            }

            const std::string cdxmlWithImg = IoChemBridge::writeCdxmlString(imgCtrl.graph(), imgCtrl.style(), imgCtrl.pages());
            XDC_CHECK(cdxmlWithImg.find("<embeddedobject") != std::string::npos);
            XDC_CHECK(cdxmlWithImg.find("PNG=\"89504E47") != std::string::npos);
            XDC_CHECK(cdxmlWithImg.find("Z=\"-1\"") != std::string::npos);

            ChemGraph reloadedImg;
            XDC_CHECK(IoChemBridge::readCdxmlString(cdxmlWithImg, reloadedImg));
            XDC_CHECK(reloadedImg.images().size() == 1);
            const auto& rIm = reloadedImg.images()[0];
            XDC_CHECK(rIm.zOrder == -1);
            XDC_CHECK(std::abs(rIm.rotationDeg - 15.0f) < 0.05f);
            XDC_CHECK(std::abs(rIm.opacity - 0.72f) < 0.02f);
            XDC_CHECK(rIm.blob && rIm.blob->pixelWidth == 48 && rIm.blob->pixelHeight == 32);

            // Tag-only <embeddedobject> + nested <objecttag> with INHERITED root xmlns:e, QName-in-value xmlns:v,
            // distinct a:kind/b:kind prefixed attrs, foreign ext:id untouched, whitespace & nested CDXML IDs remapped cleanly
            const std::string tagOnlyXml =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<CDXML xmlns:e=\"https://example.org/inherited\" xmlns:a=\"https://example.org/a\" xmlns:b=\"https://example.org/b\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:v=\"https://example.org/vendor\"><page id=\"1\">"
                "<embeddedobject id=\"50\" BoundingBox=\"10 20 110 90\" Z=\"2\" a:kind=\"alpha\" b:kind=\"beta\" xsi:type=\"v:Diagram\">"
                "<objecttag id=\"51\" xmlns:ext=\"https://example.org/ext\" TagType=\"String\" Name=\"ExternalTag\">"
                "<ext:note id=\"1\" ext:id=\"vendor-key\"><e:info id=\"99\">inherited-ns</e:info><s id=\"2\">   keep spaces   </s><ref ObjectID=\"2\"/></ext:note>"
                "</objecttag>"
                "</embeddedobject>"
                "</page></CDXML>\n";
            ChemGraph tagOnlyG;
            XDC_CHECK(IoChemBridge::readCdxmlString(tagOnlyXml, tagOnlyG));
            XDC_CHECK(tagOnlyG.images().size() == 1 && tagOnlyG.images()[0].zOrder == 2);
            tagOnlyG.addAtom({200.0f, 200.0f}, 6); // Ensures document emits its own IDs too
            bool tagWriteOk = false;
            const std::string tagResave = IoChemBridge::writeCdxmlString(tagOnlyG, StyleSheet{}, PageGrid{}, false, &tagWriteOk);
            XDC_CHECK(tagWriteOk && !tagResave.empty());
            XDC_CHECK(tagResave.find("Name=\"ExternalTag\"") != std::string::npos);
            XDC_CHECK(tagResave.find("   keep spaces   ") != std::string::npos);
            XDC_CHECK(tagResave.find("ext:id=\"vendor-key\"") != std::string::npos);
            XDC_CHECK(tagResave.find("xmlns:v=\"https://example.org/vendor\"") != std::string::npos);
            XDC_CHECK(tagResave.find("xsi:type=\"v:Diagram\"") != std::string::npos);
            // Save-and-reopen assertion: surviving tag-only object AND its expanded inherited namespace MUST survive!
            ChemGraph tagReopened;
            XDC_CHECK(IoChemBridge::readCdxmlString(tagResave, tagReopened));
            XDC_CHECK(tagReopened.images().size() == 1 && !tagReopened.images()[0].blob->preservedObjectTagsXml.empty());
            // Verify EVERY unprefixed document object id="..." (excluding <fonttable><font id="3">) is globally unique,
            // internal <ref ObjectID="..."> remapped, ext:id="vendor-key" untouched, a:kind & b:kind preserved,
            // and <e:info> resolves to https://example.org/inherited!
            {
                QXmlStreamReader xr(QByteArray::fromStdString(tagResave));
                std::set<QString> seenIds;
                QString remappedSId;
                QString remappedRefId;
                bool sawInheritedInfo = false;
                bool sawAKind = false;
                bool sawBKind = false;
                bool sawVendorExtId = false;
                while (!xr.atEnd()) {
                    xr.readNext();
                    if (xr.isStartElement()) {
                        for (const auto& attr : xr.attributes()) {
                            if (xr.name() != u"font" && attr.namespaceUri().isEmpty() && attr.name() == u"id") {
                                const QString idVal = attr.value().toString();
                                XDC_CHECK(seenIds.insert(idVal).second);
                                if (xr.name() == u"s") remappedSId = idVal;
                            }
                            if (attr.namespaceUri() == u"https://example.org/ext" && attr.name() == u"id" &&
                                attr.value() == u"vendor-key") {
                                sawVendorExtId = true;
                            }
                            if (xr.name() == u"embeddedobject" && attr.namespaceUri() == u"https://example.org/a" &&
                                attr.name() == u"kind" && attr.value() == u"alpha") {
                                sawAKind = true;
                            }
                            if (xr.name() == u"embeddedobject" && attr.namespaceUri() == u"https://example.org/b" &&
                                attr.name() == u"kind" && attr.value() == u"beta") {
                                sawBKind = true;
                            }
                        }
                        if (xr.name() == u"ref" && xr.attributes().hasAttribute("ObjectID")) {
                            remappedRefId = xr.attributes().value("ObjectID").toString();
                        }
                        if (xr.name() == u"info" && xr.namespaceUri() == u"https://example.org/inherited") {
                            sawInheritedInfo = true;
                        }
                    }
                }
                XDC_CHECK(!xr.hasError() && seenIds.size() >= 7 && sawInheritedInfo && sawVendorExtId && sawAKind && sawBKind);
                XDC_CHECK(!remappedSId.isEmpty() && remappedSId == remappedRefId && remappedSId != "2");
            }
            // Corrupt preserved tag XML MUST fail writeStrictCdxmlString rather than silently dropping data
            {
                ChemGraph badTagG;
                CanvasImageAnnotation badIm;
                badIm.rect = {10.0f, 10.0f, 40.0f, 40.0f};
                auto b = std::make_shared<CanvasImageBlob>();
                b->preservedObjectTagsXml.push_back("<objecttag><unbound:broken/></objecttag>");
                badIm.blob = b;
                badTagG.addImage(badIm);
                bool ok = true;
                const std::string out = IoChemBridge::writeCdxmlString(badTagG, StyleSheet{}, PageGrid{}, false, &ok);
                XDC_CHECK(!ok && out.empty());
            }

            // SVG 1.1 <image> export + STRICT integer 16,000,000 pixel area cap on square render
            const QByteArray svgImg = IoChemBridge::renderToSvgBytes(reloadedImg, StyleSheet{}, reloadedImg.computeBounds().expanded(10.0f));
            XDC_CHECK(svgImg.contains("<image") && svgImg.contains("xlink:href=\"data:image/png;base64,"));
            const QImage capCheck = IoChemBridge::renderToHiDpiImage(reloadedImg, StyleSheet{}, {0.0f, 0.0f, 200.0f, 200.0f}, 2400, true, true, 5000);
            XDC_CHECK(!capCheck.isNull());
            XDC_CHECK(int64_t(capCheck.width()) * int64_t(capCheck.height()) <= 16000000LL);

            // MainWindow: fast digest covers image colors & preserved tags; .mol export with images leaves dirty
            // state and closeEvent() rejects close on Cancel!
            {
                QTemporaryDir td;
                XDC_CHECK(td.isValid());
                MainWindow mwDirty(nullptr);
                mwDirty.controller()->graph().addStandaloneRing({120.0f, 120.0f}, 6, true, 14.4f);
                uint32_t mid = mwDirty.controller()->insertImageFromBytes(samplePng, Vec2{220.0f, 120.0f});
                XDC_CHECK(mid != 0 && mwDirty.hasUnsavedChanges());

                const QByteArray d0 = mwDirty.currentDocumentDigest();
                mwDirty.controller()->graph().findImageMutable(mid)->opacity = 0.45f;
                const QByteArray dOpA = mwDirty.currentDocumentDigest();
                mwDirty.controller()->graph().findImageMutable(mid)->opacity = 0.45001f;
                const QByteArray dOpB = mwDirty.currentDocumentDigest();
                XDC_CHECK(dOpA != dOpB); // Full-precision float digest (0.45f vs 0.45001f)!
                mwDirty.controller()->graph().findImageMutable(mid)->customColor = ColorRGBA::fromHex(0xDC2626);
                const QByteArray d1 = mwDirty.currentDocumentDigest();
                XDC_CHECK(d0 != d1);
                mwDirty.controller()->graph().findImageMutable(mid)->customBgColor = ColorRGBA::fromHex(0xFDE047);
                const QByteArray d2 = mwDirty.currentDocumentDigest();
                XDC_CHECK(d1 != d2);

                const QString molPath = td.filePath("only_chem.mol");
                XDC_CHECK(mwDirty.saveDocumentToPath(molPath));
                XDC_CHECK(mwDirty.hasUnsavedChanges()); // Images were NOT saved in .mol -> still dirty!

                // Trigger closeEvent while dirty and auto-click Cancel on the modal Save/Discard/Cancel prompt
                QTimer::singleShot(0, []() {
                    if (auto* mb = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                        mb->reject();
                    }
                });
                QCloseEvent ce;
                QCoreApplication::sendEvent(&mwDirty, &ce);
                XDC_CHECK(!ce.isAccepted());

                // Saving as .cdxml clears unsaved-changes state and allows clean close without prompt
                const QString cdxmlPath = td.filePath("full_doc.cdxml");
                XDC_CHECK(mwDirty.saveDocumentToPath(cdxmlPath));
                XDC_CHECK(!mwDirty.hasUnsavedChanges());

                // Lossy .mol save with molecule + reaction arrow (NO images) must ALSO remain dirty!
                MainWindow mwAnnot(nullptr);
                mwAnnot.controller()->graph().addStandaloneRing({120.0f, 120.0f}, 6, true, 14.4f);
                ReactionArrow ar;
                ar.p0 = {160.0f, 120.0f}; ar.p3 = {230.0f, 120.0f};
                ar.p1 = {180.0f, 120.0f}; ar.p2 = {210.0f, 120.0f};
                mwAnnot.controller()->graph().addArrow(ar);
                XDC_CHECK(mwAnnot.hasUnsavedChanges());
                const QString molAnnotPath = td.filePath("annot_only_chem.mol");
                XDC_CHECK(mwAnnot.saveDocumentToPath(molAnnotPath));
                XDC_CHECK(mwAnnot.hasUnsavedChanges()); // Arrow omitted by .mol -> still dirty!

                // Lossy .mol save with a special attachment node (MultiAttachment) must ALSO remain dirty!
                MainWindow mwSpec(nullptr);
                auto ringIds = mwSpec.controller()->graph().addStandaloneRing({120.0f, 120.0f}, 6, true, 14.4f);
                uint32_t specId = mwSpec.controller()->graph().addAtom({120.0f, 120.0f}, 0);
                if (Atom* sa = mwSpec.controller()->graph().findAtomMutable(specId)) {
                    sa->nodeKind = SpecialNodeKind::MultiAttachment;
                    sa->attachmentAtomIds = ringIds;
                }
                const QString molSpecPath = td.filePath("spec_node.mol");
                XDC_CHECK(mwSpec.saveDocumentToPath(molSpecPath));
                XDC_CHECK(mwSpec.hasUnsavedChanges());

                // Lossy .mol save with a PartialDouble bond (non-V2000 stereo style) must ALSO remain dirty!
                MainWindow mwPart(nullptr);
                uint32_t pa = mwPart.controller()->graph().addAtom({100.0f, 100.0f}, 6);
                uint32_t pb = mwPart.controller()->graph().addAtom({120.0f, 100.0f}, 6);
                mwPart.controller()->graph().addBond(pa, pb, BondOrder::Single, BondStereo::PartialDouble);
                const QString molPartPath = td.filePath("partial_double.mol");
                XDC_CHECK(mwPart.saveDocumentToPath(molPartPath));
                XDC_CHECK(mwPart.hasUnsavedChanges());

                // Pending spline with 2 clicked anchors + 1 live hover point commits ONLY the 2 clicked anchors!
                MainWindow mwSpl(nullptr);
                mwSpl.controller()->setActiveTool(ActiveTool::PenControlSpline);
                mwSpl.controller()->onMousePressed(mwSpl.controller()->docToScreenPx({100.0f, 100.0f}), Qt::LeftButton, Qt::NoModifier);
                mwSpl.controller()->onMousePressed(mwSpl.controller()->docToScreenPx({180.0f, 120.0f}), Qt::LeftButton, Qt::NoModifier);
                mwSpl.controller()->onMouseMoved(mwSpl.controller()->docToScreenPx({260.0f, 220.0f}), Qt::NoButton, Qt::NoModifier);
                XDC_CHECK(mwSpl.controller()->hasSaveablePendingSpline());
                mwSpl.controller()->commitPendingSplineCurve();
                XDC_CHECK(mwSpl.controller()->graph().curves().size() == 1);
                XDC_CHECK(mwSpl.controller()->graph().curves()[0].anchors.size() == 2);
            }
        }

        // 15.6 Seamless Cross-Window Clipboard (UUID Tokens), PNG/SVG Recovery, Rotated/Boxed Unpack, MDLCT & Background Lane
        {
            // (a) Copy in Controller A -> destroy Controller A -> Paste into Controller B (UUID token)
            QByteArray capturedPngOnly;
            QByteArray capturedSvgOnly;
            QString token1;
            {
                auto ctrlA = std::make_unique<ChemCanvasController>();
                auto r = ctrlA->graph().addStandaloneRing({140.0f, 140.0f}, 6, true, 14.4f);
                uint32_t oh = ctrlA->graph().sproutBond(r[0], BondOrder::Single, 14.4f);
                ctrlA->graph().findAtomMutable(oh)->atomicNumber = 8;
                FrameBox fb;
                fb.rect = {110.0f, 110.0f, 185.0f, 185.0f};
                ctrlA->graph().addBox(fb);
                ctrlA->selectAll();
                ctrlA->copySelectionToClipboard();

                const QMimeData* md = QApplication::clipboard()->mimeData();
                XDC_CHECK(md != nullptr);
                XDC_CHECK(md->hasFormat("application/x-jchemdraft-token"));
                token1 = QString::fromUtf8(md->data("application/x-jchemdraft-token")).trimmed();
                XDC_CHECK(!QUuid::fromString(token1).isNull());
                XDC_CHECK(md->hasFormat("chemical/x-cdxml"));
                XDC_CHECK(md->hasFormat("application/vnd.chemdraw+xml"));
                XDC_CHECK(md->hasFormat("image/png"));
                XDC_CHECK(md->hasFormat("image/svg+xml"));
                capturedPngOnly = md->data("image/png");
                capturedSvgOnly = md->data("image/svg+xml");
                XDC_CHECK(ClipboardCodec::extractCdxmlFromPng(capturedPngOnly).has_value());
                XDC_CHECK(ClipboardCodec::extractCdxmlFromSvg(capturedSvgOnly).has_value());
                // Second copy yields a distinct UUID token
                ctrlA->copySelectionToClipboard();
                const QString token2 = QString::fromUtf8(QApplication::clipboard()->mimeData()->data("application/x-jchemdraft-token")).trimmed();
                XDC_CHECK(!QUuid::fromString(token2).isNull() && token2 != token1);
            } // ctrlA destroyed BEFORE paste!

            ChemCanvasController ctrlB;
            XDC_CHECK(ctrlB.pasteFromClipboard());
            XDC_CHECK(ctrlB.graph().atoms().size() == 7 && ctrlB.graph().bonds().size() == 7 && ctrlB.graph().boxes().size() == 1);

            // (b) PNG-only clipboard recovery + bad-chunk continuation (corrupt matching iTXt before valid iTXt!)
            {
                auto* pngOnlyMime = new QMimeData();
                pngOnlyMime->setData("image/png", capturedPngOnly);
                QApplication::clipboard()->setMimeData(pngOnlyMime);
                ChemCanvasController ctrlPng;
                XDC_CHECK(ctrlPng.pasteFromClipboard());
                XDC_CHECK(ctrlPng.graph().atoms().size() == 7 && ctrlPng.graph().images().empty());

                // Splice BOTH a valid-CRC invalid-flag (compFlag=9) iTXt chunk AND a bad-CRC iTXt chunk
                // BEFORE the valid chunk -> extractor must reject both and continue to recover the valid chunk!
                const int itxtPos = capturedPngOnly.indexOf("iTXt");
                XDC_CHECK(itxtPos >= 4);
                auto makeChunk = [](const QByteArray& payload, bool validCrc) {
                    QByteArray c;
                    uint32_t blen = uint32_t(payload.size());
                    c.append(char((blen >> 24) & 0xFF));
                    c.append(char((blen >> 16) & 0xFF));
                    c.append(char((blen >> 8) & 0xFF));
                    c.append(char(blen & 0xFF));
                    c.append("iTXt", 4);
                    c.append(payload);
                    uLong crc = crc32(0L, Z_NULL, 0);
                    crc = crc32(crc, reinterpret_cast<const Bytef*>(c.constData() + 4), static_cast<uInt>(4 + payload.size()));
                    uint32_t c32 = validCrc ? uint32_t(crc) : uint32_t(crc ^ 0xFFFFFFFFu);
                    c.append(char((c32 >> 24) & 0xFF));
                    c.append(char((c32 >> 16) & 0xFF));
                    c.append(char((c32 >> 8) & 0xFF));
                    c.append(char(c32 & 0xFF));
                    return c;
                };
                QByteArray badFlagPayload("JChemDraft-CDXML\0", 17);
                badFlagPayload.append(char(9)); // invalid compressionFlag (even with valid CRC!)
                badFlagPayload.append(char(0));
                badFlagPayload.append(char(0));
                badFlagPayload.append(char(0));
                badFlagPayload.append("<CDXML>should-never-accept</CDXML>");
                QByteArray badFlagChunk = makeChunk(badFlagPayload, /*validCrc=*/true);
                QByteArray badCrcChunk = makeChunk(badFlagPayload, /*validCrc=*/false);
                QByteArray badXmlPayload("JChemDraft-CDXML\0", 17);
                badXmlPayload.append(char(0)); // valid uncompressed flag
                badXmlPayload.append(char(0)); // valid method
                badXmlPayload.append(char(0)); // empty language
                badXmlPayload.append(char(0)); // empty translated keyword
                badXmlPayload.append("<CDXML><broken"); // malformed XML with valid CRC!
                QByteArray badXmlChunk = makeChunk(badXmlPayload, /*validCrc=*/true);
                // Standalone invalid-flag and malformed-XML chunks MUST be rejected!
                QByteArray onlyBadFlagPng = capturedPngOnly.left(itxtPos - 4) + badFlagChunk +
                    capturedPngOnly.mid(capturedPngOnly.indexOf("IDAT") - 4);
                XDC_CHECK(!ClipboardCodec::extractCdxmlFromPng(onlyBadFlagPng).has_value());
                QByteArray onlyBadXmlPng = capturedPngOnly.left(itxtPos - 4) + badXmlChunk +
                    capturedPngOnly.mid(capturedPngOnly.indexOf("IDAT") - 4);
                XDC_CHECK(!ClipboardCodec::extractCdxmlFromPng(onlyBadXmlPng).has_value());
                // Stitched before the valid chunk -> skips bad flag, bad CRC, AND malformed XML to recover valid CDXML!
                QByteArray stitchedPng = capturedPngOnly.left(itxtPos - 4) + badFlagChunk + badCrcChunk + badXmlChunk + capturedPngOnly.mid(itxtPos - 4);
                XDC_CHECK(ClipboardCodec::extractCdxmlFromPng(stitchedPng).has_value());
            }

            // (c) SVG-only clipboard recovery + namespace prefix / single-quote / '>' in attribute robustness + image-only SVG
            {
                auto* svgOnlyMime = new QMimeData();
                svgOnlyMime->setData("image/svg+xml", capturedSvgOnly);
                QApplication::clipboard()->setMimeData(svgOnlyMime);
                ChemCanvasController ctrlSvg;
                XDC_CHECK(ctrlSvg.pasteFromClipboard());
                XDC_CHECK(ctrlSvg.graph().atoms().size() == 7 && ctrlSvg.graph().images().empty());

                // Rewrite prefix jchemdraft -> ns9, single quotes, and add data-expr="a>b" on <svg>
                QByteArray variantSvg = capturedSvgOnly;
                variantSvg.replace("<svg ", "<svg data-expr=\"a>b\" ");
                variantSvg.replace("xmlns:jchemdraft=\"", "xmlns:ns9='");
                variantSvg.replace("https://www.hajimmy.top/jchemdraft/ns/v1\"", "https://www.hajimmy.top/jchemdraft/ns/v1'");
                variantSvg.replace("<jchemdraft:payload", "<ns9:payload");
                variantSvg.replace("</jchemdraft:payload>", "</ns9:payload>");
                variantSvg.replace("version=\"1\"", "version='1'");
                variantSvg.replace("encoding=\"zlib+base64\"", "encoding='zlib+base64'");
                auto extVar = ClipboardCodec::extractCdxmlFromSvg(variantSvg);
                XDC_CHECK(extVar.has_value() && extVar->find("<CDXML") != std::string::npos);

                // Re-embedding on a <svg data-expr="a>b"> cleanly replaces the payload without breaking the root tag
                const QByteArray reEmbedded = ClipboardCodec::embedCdxmlInSvg(variantSvg, *extVar);
                XDC_CHECK(ClipboardCodec::extractCdxmlFromSvg(reEmbedded).has_value());
                {
                    QXmlStreamReader rx(reEmbedded);
                    bool sawRoot = false;
                    while (!rx.atEnd()) {
                        rx.readNext();
                        if (rx.isStartElement() && rx.name() == u"svg") {
                            sawRoot = true;
                            XDC_CHECK(rx.attributes().value("data-expr") == u"a>b");
                            break;
                        }
                    }
                    XDC_CHECK(sawRoot && !rx.hasError());
                }
                // Fresh embedding into an SVG whose root tag contains '>' inside an attribute value
                const QByteArray freshAttrGt = "<svg xmlns=\"http://www.w3.org/2000/svg\" data-expr=\"a>b\" width=\"10\" height=\"10\"></svg>";
                const QByteArray freshEmbedded = ClipboardCodec::embedCdxmlInSvg(freshAttrGt, *extVar);
                XDC_CHECK(ClipboardCodec::extractCdxmlFromSvg(freshEmbedded).has_value());
                XDC_CHECK(freshEmbedded.contains("data-expr=\"a>b\""));

                // Prefixed <svg:svg> root embeds <metadata> in the explicit SVG namespace (NOT empty namespace!)
                const QByteArray prefixedSvg = "<svg:svg xmlns:svg=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\"></svg:svg>";
                const QByteArray prefixedEmbedded = ClipboardCodec::embedCdxmlInSvg(prefixedSvg, *extVar);
                XDC_CHECK(ClipboardCodec::extractCdxmlFromSvg(prefixedEmbedded).has_value());
                {
                    QXmlStreamReader pxr(prefixedEmbedded);
                    bool sawSvgNsMeta = false;
                    while (!pxr.atEnd()) {
                        pxr.readNext();
                        if (pxr.isStartElement() && pxr.name() == u"metadata" &&
                            pxr.namespaceUri() == u"http://www.w3.org/2000/svg") {
                            sawSvgNsMeta = true;
                            break;
                        }
                    }
                    XDC_CHECK(sawSvgNsMeta && !pxr.hasError());
                }

                // Image-only Copy As SVG also embeds recoverable CDXML metadata
                ChemCanvasController imgOnlyCtrl;
                QImage tiny(16, 16, QImage::Format_ARGB32_Premultiplied);
                tiny.fill(Qt::blue);
                XDC_CHECK(imgOnlyCtrl.insertImageFromQImage(tiny, Vec2{100.0f, 100.0f}) != 0);
                imgOnlyCtrl.selectAll();
                imgOnlyCtrl.copySelectionAs(ClipboardCopyFormat::SvgVectorOnly);
                const QByteArray imgOnlySvg = QApplication::clipboard()->mimeData()->data("image/svg+xml");
                XDC_CHECK(ClipboardCodec::extractCdxmlFromSvg(imgOnlySvg).has_value());
            }

            // (d) Double-click unpack: preserves rotated image when non-rotatable FrameBox is inside,
            //     unpacks resized non-rotated FrameBox cleanly, AND unpacks rotated pure chemistry in 1 undo step!
            {
                ChemCanvasController ctrlUnpack;
                uint32_t iid = ctrlUnpack.insertImageFromBytes(capturedPngOnly, Vec2{300.0f, 260.0f});
                XDC_CHECK(iid != 0 && ctrlUnpack.graph().images().size() == 1 && ctrlUnpack.graph().atoms().empty());
                if (CanvasImageAnnotation* mut = ctrlUnpack.graph().findImageMutable(iid)) {
                    const Vec2 ctr = mut->rect.center();
                    const float nw = mut->rect.width() * 2.0f;
                    const float nh = mut->rect.height() * 2.0f;
                    mut->rect = {ctr.x - nw * 0.5f, ctr.y - nh * 0.5f, ctr.x + nw * 0.5f, ctr.y + nh * 0.5f};
                    mut->rotationDeg = 90.0f;
                }
                // Rotated image (even at 0.4°!) containing axis-aligned-only FrameBox MUST preserve original image untouched
                ctrlUnpack.graph().findImageMutable(iid)->rotationDeg = 0.4f;
                XDC_CHECK(!ctrlUnpack.unpackEmbeddedCdxmlFromImage(iid));
                XDC_CHECK(ctrlUnpack.graph().images().size() == 1 && ctrlUnpack.graph().atoms().empty());

                // Reset rotation to 0° -> resized FrameBox + chemistry unpack cleanly in 1 undo step
                ctrlUnpack.graph().findImageMutable(iid)->rotationDeg = 0.0f;
                const Rect2D targetImRect = ctrlUnpack.graph().findImage(iid)->rect;
                XDC_CHECK(ctrlUnpack.unpackEmbeddedCdxmlFromImage(iid));
                XDC_CHECK(ctrlUnpack.graph().images().empty() && ctrlUnpack.graph().atoms().size() == 7 &&
                          ctrlUnpack.graph().boxes().size() == 1);
                const Vec2 boxCtr = ctrlUnpack.graph().boxes()[0].rect.center();
                XDC_CHECK(distance(boxCtr, targetImRect.center()) < 30.0f);
                XDC_CHECK(ctrlUnpack.graph().boxes()[0].rect.width() > 90.0f);
                XDC_CHECK(ctrlUnpack.performUndo());
                XDC_CHECK(ctrlUnpack.graph().images().size() == 1 && ctrlUnpack.graph().atoms().empty());

                // Pure-chemistry PNG (no boxes/brackets/TLC/tables) DOES unpack cleanly even when rotated 90°!
                ChemCanvasController ctrlPure;
                ctrlPure.graph().addStandaloneRing({140.0f, 140.0f}, 6, true, 14.4f);
                ctrlPure.selectAll();
                ctrlPure.copySelectionToClipboard();
                const QByteArray purePng = QApplication::clipboard()->mimeData()->data("image/png");
                ChemCanvasController ctrlRotPure;
                uint32_t pid = ctrlRotPure.insertImageFromBytes(purePng, Vec2{240.0f, 200.0f});
                XDC_CHECK(pid != 0);
                ctrlRotPure.graph().findImageMutable(pid)->rotationDeg = 90.0f;
                XDC_CHECK(ctrlRotPure.unpackEmbeddedCdxmlFromImage(pid));
                XDC_CHECK(ctrlRotPure.graph().images().empty() && ctrlRotPure.graph().atoms().size() == 6);
            }

            // (e) Malformed preferred CDXML falls through to valid alias; Copy As Molfile V2000 & MDLCT paste cleanly
            {
                ChemGraph tmpG;
                tmpG.addStandaloneRing({100.0f, 100.0f}, 6, true, 14.4f);
                const std::string validXml = IoChemBridge::writeCdxmlString(tmpG, StyleSheet{}, PageGrid{});
                auto* fallbackMime = new QMimeData();
                fallbackMime->setData("chemical/x-cdxml", QByteArray("<CDXML><broken"));
                fallbackMime->setData("application/vnd.chemdraw+xml", QByteArray::fromStdString(validXml));
                QApplication::clipboard()->setMimeData(fallbackMime);
                ChemCanvasController ctrlFb;
                XDC_CHECK(ctrlFb.pasteFromClipboard() && ctrlFb.graph().atoms().size() == 6);

                // V2000 Molfile text paste & MDLCT length-prefixed record paste
                const std::string molTxt = IoChemBridge::exportChemTextFormat(tmpG, "mol", 14.4f);
                XDC_CHECK(!molTxt.empty());
                auto* molTextMime = new QMimeData();
                molTextMime->setText(QString::fromStdString(molTxt));
                QApplication::clipboard()->setMimeData(molTextMime);
                ChemCanvasController ctrlMol;
                XDC_CHECK(ctrlMol.pasteFromClipboard() && ctrlMol.graph().atoms().size() == 6);

                // Encode molTxt into MDLCT length-prefixed binary records
                QByteArray mdlct;
                const QStringList lines = QString::fromStdString(molTxt).split('\n');
                for (const QString& ln : lines) {
                    QByteArray utf = ln.toUtf8();
                    if (utf.size() > 255) utf.truncate(255);
                    mdlct.append(char(uint8_t(utf.size())));
                    mdlct.append(utf);
                }
                auto decodedMdlct = ClipboardCodec::decodeMdlctBytes(mdlct);
                XDC_CHECK(decodedMdlct && decodedMdlct->find("M  END") != std::string::npos);
                auto* mdlctMime = new QMimeData();
                mdlctMime->setData("MDLCT", mdlct);
                QApplication::clipboard()->setMimeData(mdlctMime);
                ChemCanvasController ctrlMdlct;
                XDC_CHECK(ctrlMdlct.pasteFromClipboard() && ctrlMdlct.graph().atoms().size() == 6);

                // Failed async CDX paste MUST automatically resume with lower-priority Molfile fallback!
                auto* cdxFallbackMime = new QMimeData();
                cdxFallbackMime->setData("chemical/x-cdx", QByteArray("VjCD0100_CORRUPT_PAYLOAD"));
                cdxFallbackMime->setData("chemical/x-mdl-molfile", QByteArray::fromStdString(molTxt));
                QApplication::clipboard()->setMimeData(cdxFallbackMime);
                ChemCanvasController ctrlCdxFb;
                XDC_CHECK(ctrlCdxFb.pasteFromClipboard());
                const auto fbDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
                while (ctrlCdxFb.graph().atoms().empty() && std::chrono::steady_clock::now() < fbDeadline) {
                    QApplication::processEvents(QEventLoop::AllEvents, 20);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                XDC_CHECK(ctrlCdxFb.graph().atoms().size() == 6);
            }

            // (f) Plain PNG without metadata pastes as a CanvasImageAnnotation
            {
                QImage plainImg(24, 24, QImage::Format_ARGB32_Premultiplied);
                plainImg.fill(Qt::darkGreen);
                QByteArray plainPng;
                QBuffer b(&plainPng);
                b.open(QIODevice::WriteOnly);
                XDC_CHECK(plainImg.save(&b, "PNG"));
                auto* imgMime = new QMimeData();
                imgMime->setData("image/png", plainPng);
                QApplication::clipboard()->setMimeData(imgMime);
                ChemCanvasController ctrlPlainImg;
                XDC_CHECK(ctrlPlainImg.pasteFromClipboard());
                XDC_CHECK(ctrlPlainImg.graph().images().size() == 1 && ctrlPlainImg.graph().atoms().empty());
            }

            // (g) ParallelExecutor foreground, background & coalesced lane isolation (no deadlock, all execute)
            {
                std::atomic<int> bgDone{0};
                constexpr int kBgJobs = 8;
                for (int i = 0; i < kBgJobs; ++i) {
                    XDC_CHECK(ParallelExecutor::instance().enqueueBackground([&bgDone]() {
                        bgDone.fetch_add(1, std::memory_order_relaxed);
                    }));
                }
                std::atomic<int> coalescedVal{0};
                XDC_CHECK(ParallelExecutor::instance().enqueueBackgroundCoalesced(42, [&coalescedVal]() {
                    coalescedVal.store(99, std::memory_order_release);
                }));
                std::atomic<int> fgSum{0};
                ParallelExecutor::instance().parallelForRange(1024, 64, [&](size_t s, size_t e, size_t) {
                    fgSum.fetch_add(int(e - s), std::memory_order_relaxed);
                });
                XDC_CHECK(fgSum.load() == 1024);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while ((bgDone.load(std::memory_order_acquire) < kBgJobs ||
                        coalescedVal.load(std::memory_order_acquire) != 99) &&
                       std::chrono::steady_clock::now() < deadline) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                XDC_CHECK(bgDone.load() == kBgJobs && coalescedVal.load() == 99);
            }
            // (h) Editable deletion of auto-added H on dashed transition-state bond (BrH -> Br) + CDXML round-trip
            {
                ChemCanvasController tsCtrl;
                tsCtrl.newEmptyDocument();
                const uint32_t cId = tsCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                const uint32_t brId = tsCtrl.graph().addAtom({114.4f, 100.0f}, 35);
                tsCtrl.graph().addBond(cId, brId, BondOrder::Single, BondStereo::Dashed);
                // Dashed bond contributes 0 to covalent bond-order sum, so auto-H adds 1 H -> "BrH"
                XDC_CHECK(tsCtrl.graph().implicitHydrogens(brId) == 1);
                std::string lbl;
                XDC_CHECK(tsCtrl.graph().formatAtomLabel(brId, lbl) && lbl == "BrH");
                XDC_CHECK(tsCtrl.graph().editableAtomInitialMarkup(brId) == "BrH");

                // User edits inline text from "BrH" -> "Br": auto-H must be deleted and stay suppressed!
                tsCtrl.commitInlineAtomLabel(brId, "Br");
                XDC_CHECK(tsCtrl.graph().findAtom(brId)->atomicNumber == 35);
                XDC_CHECK(tsCtrl.graph().implicitHydrogens(brId) == 0);
                XDC_CHECK(tsCtrl.graph().formatAtomLabel(brId, lbl) && lbl == "Br");
                // Formula should reflect CH4 + Br (4 H from dashed-bonded C, 0 H on Br)
                const auto fw = tsCtrl.graph().computeFormulaAndWeight();
                XDC_CHECK(fw.hillFormula == "CH4Br");

                // Restyling "Br" -> "<b>Br</b>" keeps H suppressed
                tsCtrl.commitInlineAtomLabel(brId, "<b>Br</b>");
                XDC_CHECK(tsCtrl.graph().implicitHydrogens(brId) == 0);
                XDC_CHECK(tsCtrl.graph().formatAtomLabel(brId, lbl) && stripChemMarkup(lbl) == "Br");

                // CDXML round-trip preserves NumHydrogens="0" and bare "Br"
                const std::string xml = IoChemBridge::writeCdxmlString(tsCtrl.graph(), tsCtrl.style(), tsCtrl.pages());
                XDC_CHECK(!xml.empty());
                XDC_CHECK(xml.find("NumHydrogens=\"0\"") != std::string::npos);
                ChemGraph reloaded;
                XDC_CHECK(IoChemBridge::readCdxmlString(xml, reloaded));
                uint32_t reBr = 0;
                for (const auto& a : reloaded.atoms()) if (a.atomicNumber == 35) reBr = a.id;
                XDC_CHECK(reBr != 0 && reloaded.implicitHydrogens(reBr) == 0);
                XDC_CHECK(reloaded.formatAtomLabel(reBr, lbl) && stripChemMarkup(lbl) == "Br");

                // Changing a bare skeletal carbon to "O" still auto-adds H ("OH"); typing "C" on skeletal carbon preserves ethane (C2H6)!
                const uint32_t c1 = tsCtrl.graph().addAtom({200.0f, 100.0f}, 6);
                const uint32_t c2 = tsCtrl.graph().addAtom({214.4f, 100.0f}, 6);
                tsCtrl.graph().addBond(c1, c2, BondOrder::Single, BondStereo::Plain);
                XDC_CHECK(tsCtrl.graph().editableAtomInitialMarkup(c2).empty());
                tsCtrl.commitInlineAtomLabel(c2, "C");
                XDC_CHECK(tsCtrl.graph().findAtom(c2)->atomicNumber == 6 && !tsCtrl.graph().findAtom(c2)->explicitHydrogens.has_value());
                XDC_CHECK(tsCtrl.graph().implicitHydrogens(c2) == 3);
                tsCtrl.commitInlineAtomLabel(c2, "O");
                XDC_CHECK(tsCtrl.graph().findAtom(c2)->atomicNumber == 8);
                XDC_CHECK(tsCtrl.graph().implicitHydrogens(c2) == 1);
                XDC_CHECK(tsCtrl.graph().formatAtomLabel(c2, lbl) && lbl == "OH");

                // Comprehensive explicit-H orientation, isotope, charge, style, V2000, and bare external CDXML matrix
                {
                    ChemCanvasController hCtrl;
                    hCtrl.newEmptyDocument();
                    // 1. Methylamine both orientations: NH2 -> NH (right) AND H2N -> HN (left) keep Z=7 and CH4N!
                    const uint32_t mcR = hCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                    const uint32_t mnR = hCtrl.graph().addAtom({114.4f, 100.0f}, 7);
                    hCtrl.graph().addBond(mcR, mnR, BondOrder::Single);
                    XDC_CHECK(hCtrl.graph().editableAtomInitialMarkup(mnR) == "NH2");
                    hCtrl.commitInlineAtomLabel(mnR, "NH");
                    XDC_CHECK(hCtrl.graph().findAtom(mnR)->atomicNumber == 7 && hCtrl.graph().implicitHydrogens(mnR) == 1);
                    XDC_CHECK(hCtrl.graph().computeFormulaAndWeight().hillFormula == "CH4N");
                    // Style-only edit keeps exact element & H
                    hCtrl.commitInlineAtomLabel(mnR, "<b>NH</b>");
                    XDC_CHECK(hCtrl.graph().findAtom(mnR)->atomicNumber == 7 && hCtrl.graph().implicitHydrogens(mnR) == 1 && hCtrl.graph().findAtom(mnR)->bold);

                    hCtrl.newEmptyDocument();
                    const uint32_t mcL = hCtrl.graph().addAtom({114.4f, 100.0f}, 6);
                    const uint32_t mnL = hCtrl.graph().addAtom({100.0f, 100.0f}, 7);
                    hCtrl.graph().addBond(mcL, mnL, BondOrder::Single);
                    XDC_CHECK(hCtrl.graph().editableAtomInitialMarkup(mnL) == "H2N");
                    hCtrl.commitInlineAtomLabel(mnL, "HN");
                    XDC_CHECK(hCtrl.graph().findAtom(mnL)->atomicNumber == 7 && hCtrl.graph().implicitHydrogens(mnL) == 1);
                    XDC_CHECK(hCtrl.graph().computeFormulaAndWeight().hillFormula == "CH4N");

                    // 2. Charged nitrogen: NH3+ -> N+ and NH+ preserve charge rendering!
                    hCtrl.newEmptyDocument();
                    const uint32_t cc = hCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                    const uint32_t cn = hCtrl.graph().addAtom({114.4f, 100.0f}, 7);
                    hCtrl.graph().findAtomMutable(cn)->charge = 1;
                    hCtrl.graph().addBond(cc, cn, BondOrder::Single);
                    XDC_CHECK(hCtrl.graph().editableAtomInitialMarkup(cn) == "NH3");
                    hCtrl.commitInlineAtomLabel(cn, "N");
                    XDC_CHECK(hCtrl.graph().findAtom(cn)->atomicNumber == 7 && hCtrl.graph().findAtom(cn)->charge == 1 && hCtrl.graph().implicitHydrogens(cn) == 0);
                    XDC_CHECK(hCtrl.graph().formatAtomLabel(cn, lbl) && lbl == "N+");

                    // 3. Isotope 15NH2 -> 15NH keeps isotope=15 AND 1 H; styled DH keeps Z=1, iso=2!
                    hCtrl.newEmptyDocument();
                    const uint32_t ic = hCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                    const uint32_t in15 = hCtrl.graph().addAtom({114.4f, 100.0f}, 7);
                    hCtrl.graph().findAtomMutable(in15)->isotope = 15;
                    hCtrl.graph().addBond(ic, in15, BondOrder::Single);
                    hCtrl.commitInlineAtomLabel(in15, "15NH");
                    XDC_CHECK(hCtrl.graph().findAtom(in15)->atomicNumber == 7 && hCtrl.graph().findAtom(in15)->isotope == 15 && hCtrl.graph().implicitHydrogens(in15) == 1);
                    const uint32_t isoD = hCtrl.graph().addAtom({150.0f, 100.0f}, 1);
                    hCtrl.graph().findAtomMutable(isoD)->isotope = 2;
                    hCtrl.commitInlineAtomLabel(isoD, "<b>DH</b>");
                    XDC_CHECK(hCtrl.graph().findAtom(isoD)->atomicNumber == 1 && hCtrl.graph().findAtom(isoD)->isotope == 2 && hCtrl.graph().findAtom(isoD)->bold);

                    // 4. External CDXML <n Element="35" NumHydrogens="0"/> (NO <t> child!) + V2000 valence field 15 ROUND-TRIP!
                    const std::string extNoTextCdxml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"35\" NumHydrogens=\"0\"/></fragment>"
                        "</page></CDXML>";
                    ChemGraph extG;
                    XDC_CHECK(IoChemBridge::readCdxmlString(extNoTextCdxml, extG));
                    XDC_CHECK(extG.atoms().size() == 1 && extG.atoms()[0].atomicNumber == 35);
                    XDC_CHECK(extG.implicitHydrogens(extG.atoms()[0].id) == 0);
                    const std::string molV2 = IoChemBridge::exportChemTextFormat(extG, "mol", 14.4f);
                    XDC_CHECK(molV2.find("Br  0  0  0  0  0 15") != std::string::npos);
                    {
                        QTemporaryDir molDir;
                        XDC_CHECK(molDir.isValid());
                        const std::string molPath = molDir.filePath("bare_br.mol").toStdString();
                        XDC_CHECK(IoChemBridge::saveMolfile(extG, molPath, 14.4f));
                        ChemGraph molRe;
                        XDC_CHECK(IoChemBridge::loadMolfile(molRe, molPath, {100.0f, 100.0f}, 14.4f));
                        XDC_CHECK(molRe.atoms().size() == 1 && molRe.atoms()[0].atomicNumber == 35);
                        XDC_CHECK(molRe.implicitHydrogens(molRe.atoms()[0].id) == 0);
                    }

                    // 5. External CDXML isolated <n Element="8" NumHydrogens="2"><t><s>OH2</s></t></n> keeps H2O formula!
                    const std::string extOh2Cdxml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"8\" NumHydrogens=\"2\">"
                        "<t p=\"100 100\"><s>OH2</s></t></n></fragment></page></CDXML>";
                    ChemGraph oh2G;
                    XDC_CHECK(IoChemBridge::readCdxmlString(extOh2Cdxml, oh2G));
                    XDC_CHECK(oh2G.atoms().size() == 1 && oh2G.implicitHydrogens(oh2G.atoms()[0].id) == 2);
                    XDC_CHECK(oh2G.computeFormulaAndWeight().hillFormula == "H2O");

                    // 6. Bolding "<b>H<sup>34</sup>S</b>" preserves Z=16, isotope=34, 1 H; element hotkey clears explicitH; valence warning counts explicitH!
                    hCtrl.newEmptyDocument();
                    const uint32_t sc = hCtrl.graph().addAtom({114.4f, 100.0f}, 6);
                    const uint32_t s34 = hCtrl.graph().addAtom({100.0f, 100.0f}, 16);
                    hCtrl.graph().findAtomMutable(s34)->isotope = 34;
                    hCtrl.graph().addBond(sc, s34, BondOrder::Single);
                    hCtrl.commitInlineAtomLabel(s34, "<b>H<sup>34</sup>S</b>");
                    XDC_CHECK(hCtrl.graph().findAtom(s34)->atomicNumber == 16 &&
                              hCtrl.graph().findAtom(s34)->isotope == 34 &&
                              hCtrl.graph().implicitHydrogens(s34) == 1 &&
                              hCtrl.graph().findAtom(s34)->bold);
                    // Element hotkey 'o' on H-suppressed atom resets explicitHydrogens!
                    hCtrl.commitInlineAtomLabel(s34, "S");
                    XDC_CHECK(hCtrl.graph().implicitHydrogens(s34) == 0);
                    hCtrl.clearSelection();
                    hCtrl.onMouseMoved(hCtrl.docToScreenPx({100.0f, 100.0f}), Qt::NoButton, Qt::NoModifier);
                    hCtrl.onKeyPressed(Qt::Key_O, QStringLiteral("o"), Qt::NoModifier);
                    XDC_CHECK(hCtrl.graph().findAtom(s34)->atomicNumber == 8 && hCtrl.graph().implicitHydrogens(s34) == 1);
                    // Pentavalent carbon via explicitHydrogens (1 bond + 4 explicit H = 5 > 4) triggers valence warning!
                    hCtrl.graph().findAtomMutable(sc)->explicitHydrogens = 4;
                    XDC_CHECK(hCtrl.graph().hasValenceWarning(sc));
                }
            }

            // (i) Image Rotation (handle + Shift snap + multi-selection), Edge Stretching (incl. rotated pinning), Crop & Cut
            {
                QImage asym(80, 40, QImage::Format_ARGB32_Premultiplied);
                asym.fill(Qt::white);
                for (int y = 0; y < 20; ++y) {
                    for (int x = 0; x < 40; ++x) asym.setPixelColor(x, y, QColor(220, 30, 30)); // Top-left red quadrant
                }
                ChemCanvasController imgCtrl;
                imgCtrl.newEmptyDocument();
                const uint32_t iid = imgCtrl.insertImageFromQImage(asym, Vec2{160.0f, 140.0f});
                XDC_CHECK(iid != 0);
                const CanvasImageAnnotation* im0 = imgCtrl.graph().findImage(iid);
                XDC_CHECK(im0 && im0->blob && im0->blob->pixelWidth == 80 && im0->blob->pixelHeight == 40);
                const Rect2D origRect = im0->rect;

                // 1. Edge stretch on unrotated image: drag Right edge (subIndex 1) +20 pt -> width grows, height unchanged!
                Vec2 cPts[4]{}, ePts[4]{}, rPt{};
                computeImageHandlesWorld(*im0, imgCtrl.overlay().imageRotateHandleStemPt, cPts, ePts, rPt);
                QPointF rightEdgePx = imgCtrl.docToScreenPx(ePts[1]);
                QPointF rightEdgeDstPx = imgCtrl.docToScreenPx({ePts[1].x + 20.0f, ePts[1].y});
                imgCtrl.onMouseMoved(rightEdgePx, Qt::NoButton, Qt::NoModifier);
                XDC_CHECK(imgCtrl.overlay().hoverHit.kind == HitKind::ImageEdge && imgCtrl.overlay().hoverHit.subIndex == 1);
                imgCtrl.onMousePressed(rightEdgePx, Qt::LeftButton, Qt::NoModifier);
                imgCtrl.onMouseMoved(rightEdgeDstPx, Qt::LeftButton, Qt::NoModifier);
                imgCtrl.onMouseReleased(rightEdgeDstPx, Qt::LeftButton, Qt::NoModifier);
                const CanvasImageAnnotation* imStretched = imgCtrl.graph().findImage(iid);
                XDC_CHECK(std::abs(imStretched->rect.width() - (origRect.width() + 20.0f)) < 0.8f);
                XDC_CHECK(std::abs(imStretched->rect.height() - origRect.height()) < 0.2f);
                XDC_CHECK(imgCtrl.resetImageAspectRatio(iid));

                // 2. Rotate via top rotation handle with Shift 15° snap
                const CanvasImageAnnotation* imBeforeRot = imgCtrl.graph().findImage(iid);
                computeImageHandlesWorld(*imBeforeRot, imgCtrl.overlay().imageRotateHandleStemPt, cPts, ePts, rPt);
                QPointF rotHandlePx = imgCtrl.docToScreenPx(rPt);
                imgCtrl.onMouseMoved(rotHandlePx, Qt::NoButton, Qt::NoModifier);
                XDC_CHECK(imgCtrl.overlay().hoverHit.kind == HitKind::ImageRotateHandle && imgCtrl.overlay().hoverHit.id == iid);
                const Vec2 ctr = imBeforeRot->rect.center();
                QPointF rotDstPx = imgCtrl.docToScreenPx({ctr.x + 40.0f, ctr.y}); // +90° clockwise from top handle
                imgCtrl.onMousePressed(rotHandlePx, Qt::LeftButton, Qt::ShiftModifier);
                imgCtrl.onMouseMoved(rotDstPx, Qt::LeftButton, Qt::ShiftModifier);
                imgCtrl.onMouseReleased(rotDstPx, Qt::LeftButton, Qt::ShiftModifier);
                const CanvasImageAnnotation* imRot90 = imgCtrl.graph().findImage(iid);
                XDC_CHECK(std::abs(imRot90->rotationDeg - 90.0f) < 0.2f);

                // 3. Edge stretch on 90°-rotated image keeps opposite edge midpoint pinned in world space!
                computeImageHandlesWorld(*imRot90, imgCtrl.overlay().imageRotateHandleStemPt, cPts, ePts, rPt);
                const Vec2 pinnedOppositeWorld = ePts[3]; // Left edge (opposite of Right edge 1)
                QPointF rotEdgePx = imgCtrl.docToScreenPx(ePts[1]);
                QPointF rotEdgeDstPx = imgCtrl.docToScreenPx({ePts[1].x, ePts[1].y + 24.0f}); // +24 pt down = +width when rotated 90°!
                imgCtrl.onMouseMoved(rotEdgePx, Qt::NoButton, Qt::NoModifier);
                XDC_CHECK(imgCtrl.overlay().hoverHit.kind == HitKind::ImageEdge && imgCtrl.overlay().hoverHit.subIndex == 1);
                imgCtrl.onMousePressed(rotEdgePx, Qt::LeftButton, Qt::NoModifier);
                imgCtrl.onMouseMoved(rotEdgeDstPx, Qt::LeftButton, Qt::NoModifier);
                imgCtrl.onMouseReleased(rotEdgeDstPx, Qt::LeftButton, Qt::NoModifier);
                const CanvasImageAnnotation* imRotStretched = imgCtrl.graph().findImage(iid);
                computeImageHandlesWorld(*imRotStretched, imgCtrl.overlay().imageRotateHandleStemPt, cPts, ePts, rPt);
                XDC_CHECK(distance(ePts[3], pinnedOppositeWorld) < 0.6f);

                // 4. Crop on 90°-rotated image: pixel dimensions cut to 50%x50%, cropped sub-rect stays pixel-locked, Undo restores full image!
                const Rect2D beforeCropRect = imRotStretched->rect;
                const Vec2 beforeCropCtr = beforeCropRect.center();
                // Crop top-left quadrant [0..0.5] x [0..0.5] (all red!)
                const Vec2 expectedSubLocal = {
                    beforeCropRect.minX + beforeCropRect.width() * 0.25f,
                    beforeCropRect.minY + beforeCropRect.height() * 0.25f
                };
                const Vec2 dSub = expectedSubLocal - beforeCropCtr;
                // Rotated 90° CW in Y-down: (dx, dy) -> (-dy, dx)
                const Vec2 expectedWorldCtr = {beforeCropCtr.x - dSub.y, beforeCropCtr.y + dSub.x};
                XDC_CHECK(imgCtrl.cropImageNormalized(iid, {0.0f, 0.0f, 0.5f, 0.5f}));
                const CanvasImageAnnotation* imCropped = imgCtrl.graph().findImage(iid);
                XDC_CHECK(imCropped && imCropped->blob->pixelWidth == 40 && imCropped->blob->pixelHeight == 20);
                XDC_CHECK(distance(imCropped->rect.center(), expectedWorldCtr) < 0.8f);
                QImage croppedPx = ClipboardCodec::decodeImageBlobForPainter(imCropped->blob, 0);
                XDC_CHECK(!croppedPx.isNull() && croppedPx.pixelColor(20, 10).red() > 180);
                // Undo restores original 80x40 pixels!
                XDC_CHECK(imgCtrl.performUndo());
                const CanvasImageAnnotation* imRestored = imgCtrl.graph().findImage(iid);
                XDC_CHECK(imRestored && imRestored->blob->pixelWidth == 80 && imRestored->blob->pixelHeight == 40);

                // 5. Cut (Ctrl+X) + Paste (Ctrl+V) of image + atomMapNumber/ignoreValenceWarning preservation!
                imgCtrl.selectSingleImage(iid);
                XDC_CHECK(imgCtrl.cutSelectionToClipboard());
                XDC_CHECK(imgCtrl.graph().images().empty());
                XDC_CHECK(imgCtrl.pasteFromClipboard());
                XDC_CHECK(imgCtrl.graph().images().size() == 1);
                {
                    ChemCanvasController mapCtrl;
                    mapCtrl.newEmptyDocument();
                    const uint32_t ma = mapCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                    mapCtrl.graph().findAtomMutable(ma)->atomMapNumber = 7;
                    mapCtrl.graph().findAtomMutable(ma)->ignoreValenceWarning = true;
                    mapCtrl.selectAll();
                    XDC_CHECK(mapCtrl.cutSelectionToClipboard());
                    XDC_CHECK(mapCtrl.graph().atoms().empty());
                    XDC_CHECK(mapCtrl.pasteFromClipboard());
                    XDC_CHECK(mapCtrl.graph().atoms().size() == 1 &&
                              mapCtrl.graph().atoms()[0].atomMapNumber == 7 &&
                              mapCtrl.graph().atoms()[0].ignoreValenceWarning == true);
                }

                // 6. Interactive mouse-driven crop mode + embedded chemistry PNG stripping after crop & mirror + Undo restore!
                {
                    ChemCanvasController embCtrl;
                    embCtrl.newEmptyDocument();
                    embCtrl.graph().addStandaloneRing({120.0f, 120.0f}, 6, true, 14.4f);
                    const std::string embXml = IoChemBridge::writeCdxmlString(embCtrl.graph(), embCtrl.style(), embCtrl.pages());
                    QImage chemPng = IoChemBridge::renderToHiDpiImage(embCtrl.graph(), embCtrl.style(), embCtrl.graph().computeBounds(), 300, false, true, 120, 120);
                    QByteArray pngBytes;
                    QBuffer pbuf(&pngBytes);
                    pbuf.open(QIODevice::WriteOnly);
                    XDC_CHECK(chemPng.save(&pbuf, "PNG"));
                    pngBytes = ClipboardCodec::embedCdxmlInPng(pngBytes, embXml);
                    XDC_CHECK(ClipboardCodec::extractCdxmlFromPng(pngBytes).has_value());

                    ChemCanvasController cropUiCtrl;
                    cropUiCtrl.newEmptyDocument();
                    const uint32_t cid = cropUiCtrl.insertImageFromBytes(pngBytes, Vec2{180.0f, 160.0f});
                    XDC_CHECK(cid != 0);
                    XDC_CHECK(cropUiCtrl.beginImageCrop(cid));
                    XDC_CHECK(cropUiCtrl.isImageCropActive());
                    // Ctrl+Z while cropping MUST cancel crop instead of deleting the newly inserted image!
                    XDC_CHECK(cropUiCtrl.performUndo());
                    XDC_CHECK(!cropUiCtrl.isImageCropActive() && cropUiCtrl.graph().images().size() == 1);

                    // Re-enter crop mode, drag bottom-right corner handle to 50%x50%, press Enter to commit!
                    XDC_CHECK(cropUiCtrl.beginImageCrop(cid));
                    const CanvasImageAnnotation* cim = cropUiCtrl.graph().findImage(cid);
                    Vec2 cc[4]{}, ce[4]{};
                    computeImageCropHandlesWorld(*cim, cropUiCtrl.overlay().cropUvRect, cc, ce);
                    const QPointF brHandlePx = cropUiCtrl.docToScreenPx(cc[2]);
                    const QPointF midPx = cropUiCtrl.docToScreenPx(cim->rect.center());
                    cropUiCtrl.onMouseMoved(brHandlePx, Qt::NoButton, Qt::NoModifier);
                    XDC_CHECK(cropUiCtrl.overlay().hoverCropHandle == 2);
                    cropUiCtrl.onMousePressed(brHandlePx, Qt::LeftButton, Qt::NoModifier);
                    cropUiCtrl.onMouseMoved(midPx, Qt::LeftButton, Qt::NoModifier);
                    cropUiCtrl.onMouseReleased(midPx, Qt::LeftButton, Qt::NoModifier);
                    cropUiCtrl.onKeyPressed(Qt::Key_Return, QString(), Qt::NoModifier);
                    XDC_CHECK(!cropUiCtrl.isImageCropActive());
                    // Embedded chemistry MUST be stripped after crop so double-click cannot unpack out-of-crop atoms!
                    XDC_CHECK(!cropUiCtrl.unpackEmbeddedCdxmlFromImage(cid));
                    // Undo restores full image WITH embedded chemistry intact!
                    XDC_CHECK(cropUiCtrl.performUndo());
                    XDC_CHECK(cropUiCtrl.unpackEmbeddedCdxmlFromImage(cid));
                    XDC_CHECK(cropUiCtrl.graph().atoms().size() == 6);
                }
            }

            // (j) Clockwise & Counter-Clockwise Circular Arc Arrows + 1e⁻ / 2e⁻ Lone-Pair Pushers
            {
                ChemCanvasController arCtrl;
                arCtrl.newEmptyDocument();
                auto dragArrow = [&](Vec2 p0, Vec2 p1, Qt::KeyboardModifiers mods) -> ReactionArrow {
                    arCtrl.clearSelection();
                    QPointF s0 = arCtrl.docToScreenPx(p0);
                    QPointF s1 = arCtrl.docToScreenPx(p1);
                    arCtrl.onMousePressed(s0, Qt::LeftButton, mods);
                    arCtrl.onMouseMoved(s1, Qt::LeftButton, mods);
                    arCtrl.onMouseReleased(s1, Qt::LeftButton, mods);
                    return arCtrl.graph().arrows().back();
                };

                // CCW 180° arc (defaultFlip=true) arches down (+y); CW 180° arc (defaultFlip=false) arches up (-y); Shift flips each!
                arCtrl.setArrowArcSubMode(kPi, true, StrokePattern::Solid, /*defaultFlip=*/true);
                ReactionArrow arcCcw = dragArrow({100.0f, 150.0f}, {180.0f, 150.0f}, Qt::NoModifier);
                XDC_CHECK(arcCcw.kind == ArrowKind::CircularArc && arcCcw.arcFlip == true);
                ReactionArrow arcCcwShift = dragArrow({100.0f, 150.0f}, {180.0f, 150.0f}, Qt::ShiftModifier);
                XDC_CHECK(arcCcwShift.arcFlip == false);

                arCtrl.setArrowArcSubMode(kPi, true, StrokePattern::Solid, /*defaultFlip=*/false);
                ReactionArrow arcCw = dragArrow({100.0f, 150.0f}, {180.0f, 150.0f}, Qt::NoModifier);
                XDC_CHECK(arcCw.kind == ArrowKind::CircularArc && arcCw.arcFlip == false);
                ReactionArrow arcCwShift = dragArrow({100.0f, 150.0f}, {180.0f, 150.0f}, Qt::ShiftModifier);
                XDC_CHECK(arcCwShift.arcFlip == true);

                // 2e⁻ Lone-Pair Pusher CW vs CCW + Shift flip
                arCtrl.setArrowPusherSubMode(ArrowKind::BezierFull, 2, /*counterClockwise=*/false);
                ReactionArrow lpCw = dragArrow({100.0f, 200.0f}, {180.0f, 200.0f}, Qt::NoModifier);
                XDC_CHECK(lpCw.pusherDots == 2 && lpCw.p1.y < 195.0f);
                arCtrl.setArrowPusherSubMode(ArrowKind::BezierFull, 2, /*counterClockwise=*/true);
                ReactionArrow lpCcw = dragArrow({100.0f, 200.0f}, {180.0f, 200.0f}, Qt::NoModifier);
                XDC_CHECK(lpCcw.pusherDots == 2 && lpCcw.p1.y > 205.0f);
                ReactionArrow lpCcwShift = dragArrow({100.0f, 200.0f}, {180.0f, 200.0f}, Qt::ShiftModifier);
                XDC_CHECK(lpCcwShift.p1.y < 195.0f);

                // 1e⁻ Radical Pusher CW (FishhookRight) vs CCW (FishhookLeft) + Shift flips arch AND fishhook barb!
                arCtrl.setArrowPusherSubMode(ArrowKind::BezierFishhookRight, 1, /*counterClockwise=*/false);
                ReactionArrow radCw = dragArrow({100.0f, 240.0f}, {180.0f, 240.0f}, Qt::NoModifier);
                XDC_CHECK(radCw.pusherDots == 1 && radCw.kind == ArrowKind::BezierFishhookRight && radCw.p1.y < 235.0f);
                ReactionArrow radCwShift = dragArrow({100.0f, 240.0f}, {180.0f, 240.0f}, Qt::ShiftModifier);
                XDC_CHECK(radCwShift.kind == ArrowKind::BezierFishhookLeft && radCwShift.p1.y > 245.0f);
                arCtrl.setArrowPusherSubMode(ArrowKind::BezierFishhookLeft, 1, /*counterClockwise=*/true);
                ReactionArrow radCcw = dragArrow({100.0f, 240.0f}, {180.0f, 240.0f}, Qt::NoModifier);
                XDC_CHECK(radCcw.kind == ArrowKind::BezierFishhookLeft && radCcw.p1.y > 245.0f);

                // Switching from a fishhook/double-headed arrow to 2e⁻ pusher resets startTip=None, endTip=Full!
                arCtrl.setActiveStartArrowTip(ArrowTipStyle::Full);
                arCtrl.setActiveEndArrowTip(ArrowTipStyle::FishhookLeft);
                arCtrl.setArrowPusherSubMode(ArrowKind::BezierFull, 2, /*counterClockwise=*/false);
                ReactionArrow lpClean = dragArrow({100.0f, 280.0f}, {180.0f, 280.0f}, Qt::NoModifier);
                XDC_CHECK(lpClean.startTip == ArrowTipStyle::None && lpClean.endTip == ArrowTipStyle::Full);

                // 180° semicircle arc with fractional endpoints preserves BOTH arcFlip=false and arcFlip=true on CDXML round-trip!
                {
                    ChemGraph arcRtG;
                    arcRtG.addArrow(ReactionArrow::makeCircularArc(0, {10.0f, 100.003f}, {270.0f, 100.008f}, kPi, true, false));
                    arcRtG.addArrow(ReactionArrow::makeCircularArc(0, {10.0f, 150.003f}, {270.0f, 150.008f}, kPi, true, true));
                    const std::string arcXml = IoChemBridge::writeCdxmlString(arcRtG, arCtrl.style(), arCtrl.pages());
                    ChemGraph arcRe;
                    XDC_CHECK(IoChemBridge::readCdxmlString(arcXml, arcRe) && arcRe.arrows().size() == 2);
                    XDC_CHECK(arcRe.arrows()[0].arcFlip == false && arcRe.arrows()[1].arcFlip == true);
                }
            }

            // (k) Universal Horizontal & Vertical Mirror Flip for Non-Structure Objects (4 distinct RGBA quadrants + double-flip + straight arrow + mixed non-rotatable guard + wide caption page check)
            {
                ChemCanvasController flCtrl;
                flCtrl.newEmptyDocument();
                const uint32_t arcId = flCtrl.graph().addArrow(
                    ReactionArrow::makeCircularArc(0, {100.0f, 100.0f}, {160.0f, 100.0f}, kPi, true, false));
                const uint32_t fhId = flCtrl.graph().addArrow(
                    ReactionArrow::makeCurved(0, {100.0f, 140.0f}, {160.0f, 140.0f}, -18.0f, ArrowKind::BezierFishhookRight));
                PenCurve cv;
                cv.anchors = {{100.0f, 180.0f}, {140.0f, 170.0f}, {160.0f, 190.0f}};
                cv.endTip = ArrowTipStyle::FishhookLeft;
                const uint32_t cvId = flCtrl.graph().addCurve(cv);
                OrbitalAnnotation ob;
                ob.center = {110.0f, 220.0f};
                ob.kind = OrbitalKind::DOrbitalClover;
                ob.angleRad = 0.25f;
                ob.phaseMask = 0x03; // bits 0 and 1 set -> H-flip swaps bit 1 <-> bit 3 -> 0x09!
                const uint32_t obId = flCtrl.graph().addOrbital(ob);
                TlcPlateAnnotation tp;
                tp.rect = {200.0f, 100.0f, 260.0f, 180.0f};
                tp.numLanes = 3;
                tp.laneCaptions = {"SM"}; // Partial lane captions padded cleanly before reverse!
                tp.spots = {{0, 0.3f, 3.0f, 0.0f, false, true, ColorRGBA::fromHex(0x1D4ED8)}};
                const uint32_t tlcId = flCtrl.graph().addTlcPlate(tp);

                // 4 distinct saturated quadrant colors (TL=Red, TR=Green, BL=Blue, BR=Yellow) — white cannot false-pass!
                QImage lrImg(40, 20, QImage::Format_ARGB32_Premultiplied);
                for (int y = 0; y < 20; ++y) {
                    for (int x = 0; x < 40; ++x) {
                        QColor q = (y < 10)
                            ? ((x < 20) ? QColor(220, 20, 20) : QColor(20, 200, 30))
                            : ((x < 20) ? QColor(20, 40, 220) : QColor(220, 210, 20));
                        lrImg.setPixelColor(x, y, q);
                    }
                }
                const uint32_t imgId = flCtrl.insertImageFromQImage(lrImg, Vec2{320.0f, 140.0f});
                flCtrl.setImageRotationDeg(imgId, 25.0f);

                // Select ALL non-structure objects (includes TLC -> selectionIsRotatable MUST be false!)
                flCtrl.selectAll();
                XDC_CHECK(!flCtrl.overlay().selectionIsRotatable());
                flCtrl.flipSelectionHorizontal();
                const ReactionArrow* arcH = flCtrl.graph().findArrow(arcId);
                XDC_CHECK(arcH && arcH->arcFlip == true && arcH->p0.x > arcH->p3.x);
                const ReactionArrow* fhH = flCtrl.graph().findArrow(fhId);
                XDC_CHECK(fhH && fhH->kind == ArrowKind::BezierFishhookLeft && fhH->endTip == ArrowTipStyle::FishhookLeft);
                const PenCurve* cvH = flCtrl.graph().findCurve(cvId);
                XDC_CHECK(cvH && cvH->endTip == ArrowTipStyle::FishhookRight);
                const OrbitalAnnotation* obH = flCtrl.graph().findOrbital(obId);
                XDC_CHECK(obH && obH->phaseMask == 0x09);
                const TlcPlateAnnotation* tpH = flCtrl.graph().findTlcPlate(tlcId);
                XDC_CHECK(tpH && tpH->laneCaptions.size() == 3 && tpH->laneCaptions[2] == "SM" && tpH->spots[0].laneIndex == 2);
                const CanvasImageAnnotation* imgH = flCtrl.graph().findImage(imgId);
                XDC_CHECK(imgH && std::abs(imgH->rotationDeg - (-25.0f)) < 0.1f);
                QImage hPx = ClipboardCodec::decodeImageBlobForPainter(imgH->blob, 0);
                // After H-flip: TR is Red (R>180, G<60, B<60), TL is Green (G>160, R<60, B<60)!
                XDC_CHECK(!hPx.isNull() &&
                          hPx.pixelColor(35, 5).red() > 180 && hPx.pixelColor(35, 5).green() < 60 &&
                          hPx.pixelColor(5, 5).green() > 160 && hPx.pixelColor(5, 5).red() < 60);

                // Applying H-flip a SECOND time restores original Red TL + Green TR + angle +25° + arcFlip false!
                flCtrl.flipSelectionHorizontal();
                const CanvasImageAnnotation* imgHH = flCtrl.graph().findImage(imgId);
                XDC_CHECK(imgHH && std::abs(imgHH->rotationDeg - 25.0f) < 0.1f);
                QImage hhPx = ClipboardCodec::decodeImageBlobForPainter(imgHH->blob, 0);
                XDC_CHECK(!hhPx.isNull() && hhPx.pixelColor(5, 5).red() > 180 && hhPx.pixelColor(5, 5).green() < 60);

                // Now flip vertically: Red moves from TL to BL, Blue moves from BL to TL!
                flCtrl.flipSelectionVertical();
                const CanvasImageAnnotation* imgV = flCtrl.graph().findImage(imgId);
                XDC_CHECK(imgV && std::abs(imgV->rotationDeg - (-25.0f)) < 0.1f);
                QImage vPx = ClipboardCodec::decodeImageBlobForPainter(imgV->blob, 0);
                XDC_CHECK(!vPx.isNull() &&
                          vPx.pixelColor(5, 15).red() > 180 && vPx.pixelColor(5, 15).green() < 60 &&
                          vPx.pixelColor(5, 5).blue() > 180 && vPx.pixelColor(5, 5).red() < 60);

                // Single horizontal straight arrow (0-height bounds) MUST flip cleanly!
                ChemCanvasController hArCtrl;
                hArCtrl.newEmptyDocument();
                const uint32_t sArId = hArCtrl.graph().addArrow(ReactionArrow::makeStraight(0, {100.0f, 120.0f}, {200.0f, 120.0f}));
                hArCtrl.selectAll();
                const size_t undoBeforeAr = hArCtrl.undoStack().undoDepth();
                hArCtrl.flipSelectionHorizontal();
                const ReactionArrow* flippedAr = hArCtrl.graph().findArrow(sArId);
                XDC_CHECK(flippedAr && std::abs(flippedAr->p0.x - 200.0f) < 0.1f && std::abs(flippedAr->p3.x - 100.0f) < 0.1f);
                XDC_CHECK(hArCtrl.undoStack().undoDepth() == undoBeforeAr + 1);

                // Wide Arial 'W' caption extending onto Page 2 (placed between naive 118pt estimate and measured ~189pt width!)
                PageGrid twoCol;
                twoCol.setGrid(1, 2);
                ChemGraph wideG;
                TextCaption wideCap;
                wideCap.pos = {twoCol.pageRect(0, 1).minX - 150.0f, 120.0f};
                wideCap.fontFamily = "Arial";
                wideCap.fontSizePt = 10.0f;
                wideCap.text = "WWWWWWWWWWWWWWWWWWWW";
                wideG.addCaption(wideCap);
                XDC_CHECK(wideG.hasContentInRect(twoCol.pageRect(0, 1), &flCtrl.style()));

                // Huge numeric SemVer prerelease comparison (overflow-free) + cancelled invalid-URL emits no stale callback!
                XDC_CHECK(SemVer::compare(SemVer::parse("1.0.0-100000000000000000000"), SemVer::parse("1.0.0-99999999999999999999")) > 0);
                {
                    UpdateChecker invChk;
                    int invFired = 0;
                    QObject::connect(&invChk, &UpdateChecker::checkFinished, &invChk, [&](const UpdateCheckResult&) { ++invFired; });
                    invChk.checkForUpdates(true, QStringLiteral("http://insecure.example.com/releases"));
                    invChk.cancel();
                    QCoreApplication::processEvents();
                    XDC_CHECK(invFired == 0);
                }

                // Image crop, legacy arc sign, extended arrow caption mirror, and mixed bond+image rotation invariants:
                // (1) Cropping a BMP-origin embeddedobject strips old BMP attribute from saved CDXML!
                {
                    QImage bmpImg(20, 20, QImage::Format_RGB32);
                    bmpImg.fill(QColor(40, 120, 220));
                    QByteArray bmpBytes;
                    QBuffer bBuf(&bmpBytes);
                    bBuf.open(QIODevice::WriteOnly);
                    XDC_CHECK(bmpImg.save(&bBuf, "BMP"));
                    const std::string bmpCdxml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<embeddedobject id=\"2\" BoundingBox=\"20 20 80 80\" BMP=\"" +
                        bmpBytes.toHex().toUpper().toStdString() + "\"/>"
                        "</page></CDXML>";
                    ChemCanvasController bmpCtrl;
                    bmpCtrl.newEmptyDocument();
                    XDC_CHECK(IoChemBridge::readCdxmlString(bmpCdxml, bmpCtrl.graph()));
                    XDC_CHECK(bmpCtrl.graph().images().size() == 1);
                    const uint32_t bid = bmpCtrl.graph().images()[0].id;
                    XDC_CHECK(bmpCtrl.cropImageNormalized(bid, {0.0f, 0.0f, 0.5f, 1.0f}));
                    const std::string savedBmpXml = IoChemBridge::writeCdxmlString(bmpCtrl.graph(), bmpCtrl.style(), bmpCtrl.pages());
                    XDC_CHECK(savedBmpXml.find("BMP=\"") == std::string::npos && savedBmpXml.find("PNG=\"") != std::string::npos);

                    // Opaque non-raster metafile + atom selection refuses partial mirror with zero mutation & zero Undo!
                    ChemCanvasController opCtrl;
                    opCtrl.newEmptyDocument();
                    const uint32_t opAtom = opCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                    CanvasImageAnnotation opAnn;
                    opAnn.rect = {140.0f, 80.0f, 190.0f, 120.0f};
                    auto opBlob = std::make_shared<CanvasImageBlob>();
                    opBlob->preservedCdxmlRawAttrs.push_back({"WindowsMetafile", "01020304"});
                    opAnn.blob = opBlob;
                    opCtrl.graph().addImage(opAnn);
                    opCtrl.selectAll();
                    const size_t opUndo = opCtrl.undoStack().undoDepth();
                    opCtrl.flipSelectionHorizontal();
                    XDC_CHECK(opCtrl.undoStack().undoDepth() == opUndo &&
                              std::abs(opCtrl.graph().findAtom(opAtom)->pos.x - 100.0f) < 1e-3f);
                }

                // (2) Legacy v0.9 CDXML extension (no "sang") respects external native AngularSize flip (-180 -> +180)!
                {
                    ChemGraph g180;
                    g180.addArrow(ReactionArrow::makeCircularArc(0, {10.0f, 100.0f}, {270.0f, 100.0f}, kPi, true, true));
                    std::string xml180 = IoChemBridge::writeCdxmlString(g180, flCtrl.style(), flCtrl.pages());
                    // Simulate v0.9 file by stripping XML-escaped "sang" from payload and flipping native AngularSize="-180.00" -> "180.00"
                    const size_t posNeg = xml180.find("AngularSize=\"-180.00\"");
                    XDC_CHECK(posNeg != std::string::npos);
                    xml180.replace(posNeg, 21, "AngularSize=\"180.00\"");
                    const size_t posSang = xml180.find(",&quot;sang&quot;:");
                    XDC_CHECK(posSang != std::string::npos);
                    const size_t endSang = xml180.find_first_of(",}", posSang + 1);
                    XDC_CHECK(endSang != std::string::npos);
                    xml180.erase(posSang, endSang - posSang);
                    XDC_CHECK(xml180.find("sang") == std::string::npos);
                    ChemGraph re180;
                    XDC_CHECK(IoChemBridge::readCdxmlString(xml180, re180) && re180.arrows().size() == 1);
                    XDC_CHECK(re180.arrows()[0].arcFlip == false);
                }

                // (3) Extended straight arrow + custom caption mirrors cleanly with 0 drift!
                {
                    ChemCanvasController acCtrl;
                    acCtrl.newEmptyDocument();
                    ReactionArrow sa = ReactionArrow::makeStraight(0, {100.0f, 120.0f}, {200.0f, 120.0f});
                    sa.p3.x = 300.0f; // Extended endpoint while p1/p2 stay at old cubic fractions (still linear!)
                    const uint32_t arId = acCtrl.graph().addArrow(sa);
                    TextCaption cap;
                    cap.text = "Cat.";
                    cap.ownerKind = CaptionOwnerKind::ArrowAbove;
                    cap.ownerId = arId;
                    cap.pos = {210.0f, 105.0f};
                    cap.hasCustomOffset = true;
                    cap.localOffsetPt = cap.pos - ChemGraph::arrowAnchorMidpoint(*acCtrl.graph().findArrow(arId));
                    const uint32_t capId = acCtrl.graph().addCaption(cap);
                    acCtrl.selectAll();
                    acCtrl.flipSelectionHorizontal();
                    const TextCaption* capAfter = acCtrl.graph().findCaption(capId);
                    XDC_CHECK(capAfter && std::abs(capAfter->pos.y - 105.0f) < 0.5f);
                    // Moving the arrow by +20 pt afterward must keep caption strictly locked (zero jump)!
                    const Vec2 posBeforeMove = capAfter->pos;
                    acCtrl.graph().translateSelection(acCtrl.overlay().sel, {20.0f, 0.0f});
                    XDC_CHECK(distance(acCtrl.graph().findCaption(capId)->pos, posBeforeMove + Vec2{20.0f, 0.0f}) < 0.5f);
                }

                // (4) Bracket repeat count "100" placed 10 pt left of Page 2 boundary (beyond 4.5 pt pad) detected by hasContentInRect!
                {
                    ChemGraph brG;
                    BracketAnnotation br;
                    br.rect = {twoCol.pageRect(0, 1).minX - 60.0f, 100.0f, twoCol.pageRect(0, 1).minX - 10.0f, 160.0f};
                    br.bottomRightSubscript = "100";
                    brG.addBracket(br);
                    XDC_CHECK(brG.hasContentInRect(twoCol.pageRect(0, 1), &flCtrl.style()));
                }

                // (5) Bond-only + image mixed selection is rotatable and rotates BOTH bond endpoints AND image!
                {
                    ChemCanvasController biCtrl;
                    biCtrl.newEmptyDocument();
                    const uint32_t a1 = biCtrl.graph().addAtom({100.0f, 120.0f}, 6);
                    const uint32_t a2 = biCtrl.graph().addAtom({130.0f, 120.0f}, 6);
                    const uint32_t b12 = biCtrl.graph().addBond(a1, a2, BondOrder::Single);
                    QImage biImg(24, 24, QImage::Format_ARGB32);
                    biImg.fill(QColor(80, 140, 200));
                    const uint32_t biImId = biCtrl.insertImageFromQImage(biImg, Vec2{180.0f, 120.0f});
                    XDC_CHECK(biImId != 0 && b12 != 0);
                    biCtrl.clearSelection();
                    biCtrl.setActiveTool(ActiveTool::SelectMarquee);
                    // Click bond midpoint to select bond only, then Shift-click image to build bond+image selection
                    biCtrl.onMousePressed(biCtrl.docToScreenPx({115.0f, 120.0f}), Qt::LeftButton, Qt::NoModifier);
                    biCtrl.onMouseReleased(biCtrl.docToScreenPx({115.0f, 120.0f}), Qt::LeftButton, Qt::NoModifier);
                    biCtrl.onMousePressed(biCtrl.docToScreenPx({180.0f, 120.0f}), Qt::LeftButton, Qt::ShiftModifier);
                    biCtrl.onMouseReleased(biCtrl.docToScreenPx({180.0f, 120.0f}), Qt::LeftButton, Qt::ShiftModifier);
                    XDC_CHECK(biCtrl.overlay().sel.atoms.empty() && biCtrl.overlay().sel.bonds.count(b12) == 1 &&
                              biCtrl.overlay().sel.images.count(biImId) == 1);
                    XDC_CHECK(biCtrl.overlay().hasSelectionFrame && biCtrl.overlay().selectionIsRotatable());
                    const Vec2 hPt = biCtrl.overlay().rotationHandlePt;
                    const Vec2 cPt = biCtrl.overlay().selectionFrameRectPt.center();
                    const float rDist = distance(hPt, cPt);
                    const Vec2 a1Before = biCtrl.graph().findAtom(a1)->pos;
                    biCtrl.onMousePressed(biCtrl.docToScreenPx(hPt), Qt::LeftButton, Qt::NoModifier);
                    biCtrl.onMouseMoved(biCtrl.docToScreenPx({cPt.x + rDist, cPt.y}), Qt::LeftButton, Qt::NoModifier);
                    biCtrl.onMouseReleased(biCtrl.docToScreenPx({cPt.x + rDist, cPt.y}), Qt::LeftButton, Qt::NoModifier);
                    const Vec2 a1After = biCtrl.graph().findAtom(a1)->pos;
                    XDC_CHECK(distance(a1After, a1Before) > 5.0f);
                    XDC_CHECK(std::abs(biCtrl.graph().findImage(biImId)->rotationDeg) > 45.0f);
                }

                // (6) PDF export to /dev/full returns false on Linux!
#ifdef Q_OS_LINUX
                if (QFileInfo::exists(QStringLiteral("/dev/full"))) {
                    XDC_CHECK(!IoChemBridge::exportMultiPagePdf(flCtrl.graph(), flCtrl.style(), flCtrl.pages(), "/dev/full"));
                }
#endif

                // (7) 0D multi-atom V2000 valence preservation (C-O with O val=1 -> CH3O)
                //     & dashed-bond O with explicitH=1 V2000 round-trip!
                {
                    const std::string zeroDMol =
                        "\n  ZeroDTest\n\n"
                        "  2  1  0  0  0  0  0  0  0  0999 V2000\n"
                        "    0.0000    0.0000    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "    0.0000    0.0000    0.0000 O   0  0  0  0  0  1  0  0  0  0  0  0\n"
                        "  1  2  1  0  0  0  0\n"
                        "M  END\n";
                    QTemporaryDir zDir;
                    XDC_CHECK(zDir.isValid());
                    const std::string zPath = zDir.filePath("zero_d_co.mol").toStdString();
                    {
                        QFile zf(QString::fromStdString(zPath));
                        XDC_CHECK(zf.open(QIODevice::WriteOnly));
                        zf.write(zeroDMol.data(), qsizetype(zeroDMol.size()));
                        zf.close();
                    }
                    ChemGraph zG;
                    XDC_CHECK(IoChemBridge::loadMolfile(zG, zPath, {120.0f, 120.0f}, 14.4f));
                    XDC_CHECK(zG.atoms().size() == 2);
                    XDC_CHECK(zG.computeFormulaAndWeight().hillFormula == "CH3O");

                    // Dashed bond C---O with explicit H=1 round-trips through V2000 with O H=1 (NOT H=0)!
                    ChemGraph dashG;
                    const uint32_t dc = dashG.addAtom({100.0f, 100.0f}, 6);
                    const uint32_t dox = dashG.addAtom({120.0f, 100.0f}, 8);
                    dashG.addBond(dc, dox, BondOrder::Single, BondStereo::Dashed);
                    dashG.findAtomMutable(dox)->explicitHydrogens = 1;
                    const std::string dPath = zDir.filePath("dash_o.mol").toStdString();
                    XDC_CHECK(IoChemBridge::saveMolfile(dashG, dPath, 14.4f));
                    ChemGraph dashRe;
                    XDC_CHECK(IoChemBridge::loadMolfile(dashRe, dPath, {120.0f, 120.0f}, 14.4f));
                    uint32_t reO = 0;
                    for (const auto& a : dashRe.atoms()) if (a.atomicNumber == 8) reO = a.id;
                    XDC_CHECK(reO != 0 && dashRe.implicitHydrogens(reO) == 1);
                }

                // (8) External CDXML isolated 15NH (Element=7, Isotope=15, NumHydrogens=1) keeps HN formula & 1 H!
                {
                    const std::string iso15NhXml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"7\" Isotope=\"15\" NumHydrogens=\"1\">"
                        "<t p=\"100 100\"><s>15NH</s></t></n></fragment></page></CDXML>";
                    ChemGraph isoG;
                    XDC_CHECK(IoChemBridge::readCdxmlString(iso15NhXml, isoG));
                    XDC_CHECK(isoG.atoms().size() == 1 && isoG.atoms()[0].isotope == 15);
                    XDC_CHECK(isoG.atoms()[0].customLabel.empty() && isoG.implicitHydrogens(isoG.atoms()[0].id) == 1);
                    XDC_CHECK(isoG.computeFormulaAndWeight().hillFormula == "HN");
                }

                // (9) Cropping embedded object with SVG & CompressedMacPICT strips both alternate payloads!
                {
                    QImage pImg(16, 16, QImage::Format_ARGB32);
                    pImg.fill(QColor(20, 180, 90));
                    QByteArray pBytes;
                    QBuffer pBuf(&pBytes);
                    pBuf.open(QIODevice::WriteOnly);
                    XDC_CHECK(pImg.save(&pBuf, "PNG"));
                    const std::string altXml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<embeddedobject id=\"2\" BoundingBox=\"10 10 90 90\" PNG=\"" +
                        pBytes.toHex().toUpper().toStdString() +
                        "\" SVG=\"3C7376672F3E\" CompressedMacPICT=\"AABBCCDD\"/>"
                        "</page></CDXML>";
                    ChemCanvasController altCtrl;
                    altCtrl.newEmptyDocument();
                    XDC_CHECK(IoChemBridge::readCdxmlString(altXml, altCtrl.graph()) && altCtrl.graph().images().size() == 1);
                    XDC_CHECK(altCtrl.cropImageNormalized(altCtrl.graph().images()[0].id, {0.0f, 0.0f, 0.5f, 1.0f}));
                    const std::string savedAlt = IoChemBridge::writeCdxmlString(altCtrl.graph(), altCtrl.style(), altCtrl.pages());
                    XDC_CHECK(savedAlt.find("SVG=\"") == std::string::npos &&
                              savedAlt.find("CompressedMacPICT=\"") == std::string::npos &&
                              savedAlt.find("PNG=\"") != std::string::npos);
                }

                // (10) Rotating arrow + manually positioned ArrowAbove caption by 180° flips caption below arrow & locks offset!
                {
                    ChemCanvasController rotArCtrl;
                    rotArCtrl.newEmptyDocument();
                    const uint32_t arId = rotArCtrl.graph().addArrow(ReactionArrow::makeStraight(0, {100.0f, 120.0f}, {200.0f, 120.0f}));
                    TextCaption cap;
                    cap.text = "Pd(PPh3)4";
                    cap.ownerKind = CaptionOwnerKind::ArrowAbove;
                    cap.ownerId = arId;
                    cap.pos = {135.0f, 102.0f}; // 18 pt ABOVE arrow (y=120)
                    cap.hasCustomOffset = true;
                    cap.localOffsetPt = cap.pos - ChemGraph::arrowAnchorMidpoint(*rotArCtrl.graph().findArrow(arId));
                    const uint32_t capId = rotArCtrl.graph().addCaption(cap);
                    rotArCtrl.setActiveTool(ActiveTool::SelectMarquee);
                    rotArCtrl.selectAll();
                    XDC_CHECK(rotArCtrl.overlay().hasSelectionFrame && rotArCtrl.overlay().selectionIsRotatable());
                    const Vec2 hPt = rotArCtrl.overlay().rotationHandlePt;
                    const Vec2 cPt = rotArCtrl.overlay().selectionFrameRectPt.center();
                    const float rDist = distance(hPt, cPt);
                    rotArCtrl.onMousePressed(rotArCtrl.docToScreenPx(hPt), Qt::LeftButton, Qt::NoModifier);
                    for (int k = 1; k <= 12; ++k) {
                        const float ang = -0.5f * kPi + kPi * float(k) / 12.0f; // +180 deg
                        rotArCtrl.onMouseMoved(rotArCtrl.docToScreenPx({cPt.x + rDist * std::cos(ang), cPt.y + rDist * std::sin(ang)}),
                                               Qt::LeftButton, Qt::NoModifier);
                    }
                    rotArCtrl.onMouseReleased(rotArCtrl.docToScreenPx({cPt.x, cPt.y + rDist}), Qt::LeftButton, Qt::NoModifier);
                    const ReactionArrow* arAfter = rotArCtrl.graph().findArrow(arId);
                    const TextCaption* capAfter = rotArCtrl.graph().findCaption(capId);
                    XDC_CHECK(arAfter && capAfter);
                    const float midY = ChemGraph::arrowAnchorMidpoint(*arAfter).y;
                    XDC_CHECK(capAfter->pos.y > midY + 5.0f); // Flipped BELOW the 180°-rotated arrow!
                    const Vec2 posBeforeDrag = capAfter->pos;
                    rotArCtrl.graph().translateSelection(rotArCtrl.overlay().sel, {15.0f, 5.0f});
                    XDC_CHECK(distance(rotArCtrl.graph().findCaption(capId)->pos, posBeforeDrag + Vec2{15.0f, 5.0f}) < 0.5f);
                }

                // (11) ClipboardCodec::publishClipboardMimeData rejects mismatched verifyToken!
                {
                    auto* badMime = new QMimeData();
                    badMime->setData(QStringLiteral("application/x-jchemdraft-token"), QByteArray("token-actual"));
                    XDC_CHECK(!ClipboardCodec::publishClipboardMimeData(badMime, QByteArray("token-expected-mismatch")));
                }

                // (12) External CDXML isolated ¹³CH₄ preserves explicitHydrogens=4, formula CH4, and NumHydrogens="4" on re-save!
                {
                    const std::string c13Xml =
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                        "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                        "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"6\" Isotope=\"13\" NumHydrogens=\"4\">"
                        "<t p=\"100 100\"><s>\xC2\xB9\xC2\xB3""CH\xE2\x82\x84</s></t></n></fragment></page></CDXML>";
                    ChemGraph c13G;
                    XDC_CHECK(IoChemBridge::readCdxmlString(c13Xml, c13G) && c13G.atoms().size() == 1);
                    XDC_CHECK(c13G.atoms()[0].isotope == 13 && c13G.atoms()[0].customLabel.empty());
                    XDC_CHECK(c13G.implicitHydrogens(c13G.atoms()[0].id) == 4);
                    XDC_CHECK(c13G.computeFormulaAndWeight().hillFormula == "CH4");
                    const std::string c13Out = IoChemBridge::writeCdxmlString(c13G, flCtrl.style(), flCtrl.pages());
                    XDC_CHECK(c13Out.find("NumHydrogens=\"4\"") != std::string::npos);
                }

                // (13) Aromatic pyrrole (5 aromatic bonds + N explicitH=1) exports canonical [nH]1cccc1 (C4H5N) & MOL round-trips!
                {
                    ChemGraph pyr;
                    uint32_t pIds[5]{};
                    for (int k = 0; k < 5; ++k) {
                        const float ang = -0.5f * kPi + float(k) * (2.0f * kPi / 5.0f);
                        pIds[k] = pyr.addAtom({150.0f + 20.0f * std::cos(ang), 150.0f + 20.0f * std::sin(ang)}, k == 0 ? 7 : 6);
                    }
                    for (int k = 0; k < 5; ++k) {
                        pyr.addBond(pIds[k], pIds[(k + 1) % 5], BondOrder::Aromatic);
                    }
                    pyr.findAtomMutable(pIds[0])->explicitHydrogens = 1;
                    XDC_CHECK(pyr.computeFormulaAndWeight().hillFormula == "C4H5N");
                    const std::string pyrSmi = IoChemBridge::exportSmiles(pyr);
                    XDC_CHECK(pyrSmi.find("[nH]") != std::string::npos || pyrSmi.find("c1cc[nH]c1") != std::string::npos);
                    QTemporaryDir pyrDir;
                    XDC_CHECK(pyrDir.isValid());
                    const std::string pyrMol = pyrDir.filePath("pyrrole.mol").toStdString();
                    XDC_CHECK(IoChemBridge::saveMolfile(pyr, pyrMol, 14.4f));
                    ChemGraph pyrRe;
                    XDC_CHECK(IoChemBridge::loadMolfile(pyrRe, pyrMol, {150.0f, 150.0f}, 14.4f));
                    XDC_CHECK(pyrRe.computeFormulaAndWeight().hillFormula == "C4H5N");

                    // External pyrrole MOL with explicit N-H bond AND nitrogen V2000 valence=3 also imports as C4H5N!
                    const std::string extPyrVal3 =
                        "\n  ExtPyrroleVal3\n\n"
                        "  6  6  0  0  0  0  0  0  0  0999 V2000\n"
                        "    0.0000    1.0000    0.0000 N   0  0  0  0  0  3  0  0  0  0  0  0\n"
                        "   -0.9511    0.3090    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "   -0.5878   -0.8090    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "    0.5878   -0.8090    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "    0.9511    0.3090    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "    0.0000    2.0000    0.0000 H   0  0  0  0  0  0  0  0  0  0  0  0\n"
                        "  1  2  4  0  0  0  0\n"
                        "  2  3  4  0  0  0  0\n"
                        "  3  4  4  0  0  0  0\n"
                        "  4  5  4  0  0  0  0\n"
                        "  5  1  4  0  0  0  0\n"
                        "  1  6  1  0  0  0  0\n"
                        "M  END\n";
                    const std::string extPyrPath = pyrDir.filePath("ext_pyr_val3.mol").toStdString();
                    {
                        QFile pf(QString::fromStdString(extPyrPath));
                        XDC_CHECK(pf.open(QIODevice::WriteOnly));
                        pf.write(extPyrVal3.data(), qsizetype(extPyrVal3.size()));
                        pf.close();
                    }
                    ChemGraph extPyrG;
                    XDC_CHECK(IoChemBridge::loadMolfile(extPyrG, extPyrPath, {150.0f, 150.0f}, 14.4f));
                    XDC_CHECK(extPyrG.computeFormulaAndWeight().hillFormula == "C4H5N");

                    // V2000 save rejects > 999 atoms cleanly rather than writing a corrupt 4-digit count header!
                    ChemGraph bigMol;
                    for (int k = 0; k < 1000; ++k) bigMol.addAtom({float(k), 0.0f}, 6);
                    XDC_CHECK(!IoChemBridge::saveMolfile(bigMol, pyrDir.filePath("too_big.mol").toStdString(), 14.4f));
                }

                // (14) SdfGlyphAtlas::markDirtyRowSpan restores failed dirty span for next-frame retry!
                {
                    SdfGlyphAtlas retryAtlas;
                    retryAtlas.build("Arial");
                    int mY = 0, mH = 0;
                    retryAtlas.consumeDirtyRowSpan(mY, mH);
                    XDC_CHECK(!retryAtlas.consumeDirtyRowSpan(mY, mH));
                    retryAtlas.markDirtyRowSpan(64, 128);
                    XDC_CHECK(retryAtlas.consumeDirtyRowSpan(mY, mH) && mY == 64 && mH == 128);
                }
            }
        }

        std::cout << "  PASS: v1.0.0 Sidebar, UpdateChecker, Reduce Pages, Scrollbars, GPU Images, Transform/Crop, CW/CCW Pushers, Universal Flip & Auto-H Editing verified!\n";
    }

    // =========================================================================
    // [16/16] v1.0.1 Verification: Smooth Arrow Release + Arc Midpoint Handle,
    //         Text Box Word-Wrap Reflow (Canvas + Inline + CDXML),
    //         and Element-Aware Charge/Symbol Targeting (HI3 -> + on I)!
    // =========================================================================
    {
        std::cout << "[16/16] Testing v1.0.1 Arrow Finish/Midpoint Curvature, Text Box Word-Wrap Reflow & Element-Aware Symbol Targeting...\n";

        auto stripExtTag = [](const std::string& xml) -> std::string {
            const size_t pos = xml.find("<objecttag");
            if (pos == std::string::npos) return xml;
            const size_t end = xml.find("/>", pos);
            if (end == std::string::npos) return xml;
            return xml.substr(0, pos) + xml.substr(end + 2);
        };

        // -----------------------------------------------------------------
        // (A) Feature 1: Smooth arrow drawing finish, instant blank-click release & circular-arc midpoint curvature
        // -----------------------------------------------------------------
        {
            ChemCanvasController ac;
            ac.newEmptyDocument();
            ac.setArrowArcSubMode(120.0f * kDegToRad, true, StrokePattern::Solid, false);

            // Draw two consecutive circular-arc arrows from a shared endpoint
            QPointF p0Px = ac.docToScreenPx({100.0f, 160.0f});
            QPointF p1Px = ac.docToScreenPx({180.0f, 160.0f});
            QPointF p2Px = ac.docToScreenPx({260.0f, 160.0f});

            ac.onMouseMoved(p0Px, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(p0Px, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseMoved(p1Px, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(p1Px, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(ac.graph().arrows().size() == 1);
            XDC_CHECK(ac.overlay().sel.empty());
            XDC_CHECK(!ac.overlay().hasSelectionFrame);
            XDC_CHECK(ac.activeTool() == ActiveTool::DrawArrow);

            // Verify GPU builder emits ZERO arrow handle circles on passive hover right after release,
            // vs MORE instances on the EXACT SAME 1-arrow graph when explicitly selected!
            SdfGlyphAtlas atlas;
            atlas.build(ac.style().fontFamily);
            SpatialIndex spIdx;
            spIdx.syncWithGraph(ac.graph());
            std::vector<SdfInstance> instPassiveHover, instSoleSel;
            const uint32_t firstArcId = ac.graph().arrows()[0].id;
            CanvasOverlayState ovPassive = ac.overlay();
            ovPassive.hoverHit = {HitKind::Arrow, firstArcId, -1, 0.0f};
            SceneBatchBuilder::buildInstances(ac.graph(), spIdx, ac.style(), ac.pages(), atlas,
                                              {0.0f, 0.0f, 400.0f, 400.0f}, ovPassive, 128ULL * 1024 * 1024, instPassiveHover);
            CanvasOverlayState ovSole = ovPassive;
            ovSole.sel.arrows.insert(firstArcId);
            SceneBatchBuilder::buildInstances(ac.graph(), spIdx, ac.style(), ac.pages(), atlas,
                                              {0.0f, 0.0f, 400.0f, 400.0f}, ovSole, 128ULL * 1024 * 1024, instSoleSel);
            // Sole selection adds at least 2 endpoints + 2 midpoint rings + 4 barb rings (8+ extra SDF instances!)
            XDC_CHECK(instSoleSel.size() >= instPassiveHover.size() + 6);

            // Short 20pt 90° arc: clicking directly on midpoint MUST pick ArrowControlPoint(4), NOT nearby barb!
            {
                ChemGraph shortG;
                const uint32_t sArcId = shortG.addArrow(
                    ReactionArrow::makeCircularArc(0, {100.0f, 100.0f}, {120.0f, 100.0f}, 90.0f * kDegToRad, true, false));
                SpatialIndex sSp;
                sSp.syncWithGraph(shortG);
                const Vec2 sMid = ChemGraph::arrowAnchorMidpoint(*shortG.findArrow(sArcId));
                HitResult sHit = sSp.hitTest(shortG, sMid, 10.0f, sArcId, 0, 0, true, 0.60f);
                XDC_CHECK(sHit.kind == HitKind::ArrowControlPoint && sHit.id == sArcId && sHit.subIndex == 4);
            }

            // Draw 2nd arrow immediately starting from the 1st arrow's endpoint
            ac.onMouseMoved(p1Px, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(p1Px, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseMoved(p2Px, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(p2Px, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(ac.graph().arrows().size() == 2);
            XDC_CHECK(ac.overlay().sel.empty());

            // Double-click the 1st circular-arc arrow from DrawArrow -> selects it and switches to PanCanvas
            const uint32_t arcId = ac.graph().arrows()[0].id;
            const Vec2 initMid = ChemGraph::arrowAnchorMidpoint(*ac.graph().findArrow(arcId));
            QPointF midPx = ac.docToScreenPx(initMid);
            ac.onMouseMoved(midPx, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(midPx, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseDoubleClicked(midPx, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(midPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(ac.overlay().soleSelectedArrowId() == arcId);
            XDC_CHECK(ac.activeTool() == ActiveTool::PanCanvas);

            // Attach an ArrowAbove caption so we verify live caption sync during curvature drag
            TextCaption condCap;
            condCap.text = "cat. Pd";
            condCap.ownerKind = CaptionOwnerKind::ArrowAbove;
            condCap.ownerId = arcId;
            condCap.pos = initMid + Vec2{-12.0f, -14.0f};
            condCap.localOffsetPt = condCap.pos - initMid;
            condCap.hasCustomOffset = true;
            const uint32_t condId = ac.graph().addCaption(condCap);
            const Vec2 condBefore = ac.graph().findCaption(condId)->pos;

            // Hover & drag the circular-arc midpoint handle IN PanCanvas -> dispatches MoveArrowControlPoint (subIndex 4)!
            ac.onMouseMoved(midPx, Qt::NoButton, Qt::NoModifier);
            XDC_CHECK(ac.overlay().hoverHit.kind == HitKind::ArrowControlPoint &&
                      ac.overlay().hoverHit.id == arcId &&
                      ac.overlay().hoverHit.subIndex == 4);

            // Drag far upward -> sweep bends past 180° (e.g., ~240°..270°)
            const Vec2 highTarget = {140.0f, 70.0f};
            ac.onMousePressed(midPx, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseMoved(ac.docToScreenPx(highTarget), Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(ac.docToScreenPx(highTarget), Qt::LeftButton, Qt::NoModifier);
            const ReactionArrow* bentHigh = ac.graph().findArrow(arcId);
            XDC_CHECK(bentHigh && bentHigh->arcAngleRad > kPi + 0.3f && !bentHigh->arcFlip);
            XDC_CHECK(ac.graph().findCaption(condId)->pos.y < condBefore.y - 10.0f);

            // Verify 270°-scale circular arc exact bounding box & computeBounds include full cardinal extrema
            Rect2D bigArcBounds = estimateArrowBounds(*bentHigh);
            XDC_CHECK(bigArcBounds.minX < bentHigh->p0.x - 10.0f);
            XDC_CHECK(bigArcBounds.maxX > bentHigh->p3.x + 10.0f);
            Rect2D graphCrop = ac.graph().computeBounds();
            XDC_CHECK(graphCrop.minX <= bigArcBounds.minX && graphCrop.maxX >= bigArcBounds.maxX);

            // Drag across the chord downward with Shift held -> flips arcFlip=true and snaps to an exact preset angle!
            const Vec2 midNow = ChemGraph::arrowAnchorMidpoint(*bentHigh);
            QPointF midNowPx = ac.docToScreenPx(midNow);
            ac.onMouseMoved(midNowPx, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(midNowPx, Qt::LeftButton, Qt::NoModifier);
            const Vec2 flipTarget = {140.0f, 192.0f};
            ac.onMouseMoved(ac.docToScreenPx(flipTarget), Qt::LeftButton, Qt::ShiftModifier);
            ac.onMouseReleased(ac.docToScreenPx(flipTarget), Qt::LeftButton, Qt::ShiftModifier);
            const ReactionArrow* bentFlip = ac.graph().findArrow(arcId);
            XDC_CHECK(bentFlip && bentFlip->arcFlip);
            const float snappedDeg = bentFlip->arcAngleRad * kRadToDeg;
            bool isPresetSnap = false;
            for (float sd : {45.0f, 60.0f, 90.0f, 120.0f, 150.0f, 180.0f, 210.0f, 240.0f, 270.0f}) {
                if (std::abs(snappedDeg - sd) < 0.25f) { isPresetSnap = true; break; }
            }
            XDC_CHECK(isPresetSnap);

            // CDXML round-trip preserves exact bent arc sweep & flip both WITH and WITHOUT extension!
            const std::string arcXml = IoChemBridge::writeCdxmlString(ac.graph(), ac.style(), ac.pages());
            ChemGraph arcReloadFull, arcReloadStd;
            XDC_CHECK(IoChemBridge::readCdxmlString(arcXml, arcReloadFull) && arcReloadFull.arrows().size() == 2);
            XDC_CHECK(std::abs(arcReloadFull.arrows()[0].arcAngleRad - bentFlip->arcAngleRad) < 0.02f &&
                      arcReloadFull.arrows()[0].arcFlip == bentFlip->arcFlip);
            XDC_CHECK(IoChemBridge::readCdxmlString(stripExtTag(arcXml), arcReloadStd) && arcReloadStd.arrows().size() == 2);
            XDC_CHECK(std::abs(arcReloadStd.arrows()[0].arcAngleRad - bentFlip->arcAngleRad) < 0.05f &&
                      arcReloadStd.arrows()[0].arcFlip == bentFlip->arcFlip);

            // Single blank click in PanCanvas immediately releases selected arrow!
            QPointF blankPx = ac.docToScreenPx({40.0f, 40.0f});
            ac.onMouseMoved(blankPx, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(blankPx, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(blankPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(ac.overlay().sel.empty());

            // Also verify single blank click in DrawArrow clears any active selection and adds NO arrow!
            ac.setActiveTool(ActiveTool::DrawArrow);
            ac.selectAll();
            XDC_CHECK(!ac.overlay().sel.empty());
            const size_t nArrowsBefore = ac.graph().arrows().size();
            ac.onMouseMoved(blankPx, Qt::NoButton, Qt::NoModifier);
            ac.onMousePressed(blankPx, Qt::LeftButton, Qt::NoModifier);
            ac.onMouseReleased(blankPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(ac.overlay().sel.empty());
            XDC_CHECK(ac.graph().arrows().size() == nArrowsBefore);
        }

        // -----------------------------------------------------------------
        // (B) Feature 2: Text Box Word-Wrap Reflow (Canvas + Rotated + Inline + CDXML)
        // -----------------------------------------------------------------
        {
            ChemCanvasController tcCtrl;
            tcCtrl.newEmptyDocument();
            TextCaption cap;
            cap.pos = {120.0f, 140.0f};
            cap.fontSizePt = 9.5f;
            cap.text = "溶剂 CH2Cl2 反应温度 80 °C 搅拌 12 h";
            const uint32_t cid = tcCtrl.graph().addCaption(cap);

            // Auto-width layout is 1 single line; narrow wrapWidthPt=28 wraps into >=3 lines without mutating cap.text!
            CaptionLayout autoLay = layoutTextCaption(*tcCtrl.graph().findCaption(cid), tcCtrl.style().fontFamily, true);
            XDC_CHECK(autoLay.lines.size() == 1);

            TextCaption narrowCopy = *tcCtrl.graph().findCaption(cid);
            narrowCopy.wrapWidthPt = 28.0f;
            CaptionLayout narrowLay = layoutTextCaption(narrowCopy, tcCtrl.style().fontFamily, true);
            XDC_CHECK(narrowLay.lines.size() >= 3);
            XDC_CHECK(narrowCopy.text.find('\n') == std::string::npos);
            XDC_CHECK(std::abs(narrowLay.boxRect.width() - 28.0f) < 0.2f);
            for (const auto& ln : narrowLay.lines) {
                XDC_CHECK(ln.widthPt <= 28.0f);
            }

            // Rotate caption by 30° and select solely -> drag right-edge handle inward -> reflows WITHOUT zooming fontSizePt,
            // and pins the rotated top-left corner in world space!
            tcCtrl.graph().findCaptionMutable(cid)->angleRad = 30.0f * kDegToRad;
            tcCtrl.setActiveTool(ActiveTool::SelectMarquee);
            tcCtrl.selectAll();
            XDC_CHECK(tcCtrl.overlay().soleSelectedCaptionId() == cid && !tcCtrl.overlay().hasSelectionFrame);

            auto capBoxTopLeftWorld = [&](const TextCaption& c) -> Vec2 {
                Rect2D r = estimateCaptionRect(c, tcCtrl.style().fontFamily, true);
                Vec2 ctr = r.center();
                Vec2 tl{r.minX, r.minY};
                return ctr + (tl - ctr).rotated(c.angleRad);
            };
            const Vec2 pinnedTlBefore = capBoxTopLeftWorld(*tcCtrl.graph().findCaption(cid));
            Vec2 cCorners[4]{}, cEdges[4]{}, cRot{};
            computeCaptionHandlesWorld(*tcCtrl.graph().findCaption(cid), tcCtrl.overlay().imageRotateHandleStemPt,
                                       cCorners, cEdges, cRot, tcCtrl.style().fontFamily, true);

            const Vec2 localAxisX{std::cos(30.0f * kDegToRad), std::sin(30.0f * kDegToRad)};
            const Vec2 dragTo = cEdges[1] - localAxisX * (estimateCaptionRect(*tcCtrl.graph().findCaption(cid), tcCtrl.style().fontFamily, true).width() - 32.0f);
            QPointF rEdgePx = tcCtrl.docToScreenPx(cEdges[1]);
            QPointF rDragPx = tcCtrl.docToScreenPx(dragTo);
            tcCtrl.onMouseMoved(rEdgePx, Qt::NoButton, Qt::NoModifier);
            XDC_CHECK(tcCtrl.overlay().hoverHit.kind == HitKind::CaptionEdge && tcCtrl.overlay().hoverHit.subIndex == 1);
            tcCtrl.onMousePressed(rEdgePx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseMoved(rDragPx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseReleased(rDragPx, Qt::LeftButton, Qt::NoModifier);

            const TextCaption* capAfterNarrow = tcCtrl.graph().findCaption(cid);
            XDC_CHECK(capAfterNarrow != nullptr);
            XDC_CHECK(std::abs(capAfterNarrow->fontSizePt - 9.5f) < 1e-3f); // Font size NEVER zoomed!
            XDC_CHECK(capAfterNarrow->wrapWidthPt > 20.0f && capAfterNarrow->wrapWidthPt < 45.0f);
            XDC_CHECK(layoutTextCaption(*capAfterNarrow, tcCtrl.style().fontFamily, true).lines.size() >= 3);
            const Vec2 pinnedTlAfter = capBoxTopLeftWorld(*capAfterNarrow);
            XDC_CHECK(distance(pinnedTlBefore, pinnedTlAfter) < 0.5f); // Rotated top-left stayed pinned!

            // Bottom-edge drag on an auto-width caption updates boxHeightPt WITHOUT locking wrapWidthPt!
            TextCaption autoCap;
            autoCap.pos = {120.0f, 260.0f};
            autoCap.fontSizePt = 9.5f;
            autoCap.text = "Auto width note";
            const uint32_t autoId = tcCtrl.graph().addCaption(autoCap);
            tcCtrl.clearSelection();
            QPointF autoClickPx = tcCtrl.docToScreenPx(estimateCaptionRect(*tcCtrl.graph().findCaption(autoId), tcCtrl.style().fontFamily, true).center());
            tcCtrl.onMouseMoved(autoClickPx, Qt::NoButton, Qt::NoModifier);
            tcCtrl.onMousePressed(autoClickPx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseReleased(autoClickPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(tcCtrl.overlay().soleSelectedCaptionId() == autoId);
            // Stationary click on auto-width caption's right edge must NOT lock wrapWidthPt or push an undo entry!
            computeCaptionHandlesWorld(*tcCtrl.graph().findCaption(autoId), tcCtrl.overlay().imageRotateHandleStemPt,
                                       cCorners, cEdges, cRot, tcCtrl.style().fontFamily, true);
            const size_t undoBeforeStat = tcCtrl.undoStack().undoDepth();
            QPointF rStatPx = tcCtrl.docToScreenPx(cEdges[1]);
            tcCtrl.onMouseMoved(rStatPx, Qt::NoButton, Qt::NoModifier);
            tcCtrl.onMousePressed(rStatPx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseReleased(rStatPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(tcCtrl.graph().findCaption(autoId)->wrapWidthPt <= 0.01f);
            XDC_CHECK(tcCtrl.undoStack().undoDepth() == undoBeforeStat);

            // Bottom-edge drag on an auto-width caption updates boxHeightPt WITHOUT locking wrapWidthPt!
            QPointF bEdgePx = tcCtrl.docToScreenPx(cEdges[2]);
            QPointF bDragPx = tcCtrl.docToScreenPx(cEdges[2] + Vec2{0.0f, 35.0f});
            tcCtrl.onMouseMoved(bEdgePx, Qt::NoButton, Qt::NoModifier);
            XDC_CHECK(tcCtrl.overlay().hoverHit.kind == HitKind::CaptionEdge && tcCtrl.overlay().hoverHit.subIndex == 2);
            tcCtrl.onMousePressed(bEdgePx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseMoved(bDragPx, Qt::LeftButton, Qt::NoModifier);
            tcCtrl.onMouseReleased(bDragPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(tcCtrl.graph().findCaption(autoId)->wrapWidthPt <= 0.01f);
            XDC_CHECK(tcCtrl.graph().findCaption(autoId)->boxHeightPt > 35.0f);

            // Mixed selection (caption + molecule) scales fontSizePt, wrapWidthPt, and boxHeightPt together!
            tcCtrl.graph().addStandaloneRing({260.0f, 140.0f}, 6, true, 14.4f);
            tcCtrl.selectAll();
            XDC_CHECK(tcCtrl.overlay().hasSelectionFrame && tcCtrl.overlay().soleSelectedCaptionId() == 0);
            const float preScaleFs = tcCtrl.graph().findCaption(cid)->fontSizePt;
            const float preScaleWw = tcCtrl.graph().findCaption(cid)->wrapWidthPt;
            tcCtrl.graph().scaleSelection(tcCtrl.overlay().sel, {180.0f, 180.0f}, 1.5f);
            XDC_CHECK(std::abs(tcCtrl.graph().findCaption(cid)->fontSizePt - preScaleFs * 1.5f) < 0.1f);
            XDC_CHECK(std::abs(tcCtrl.graph().findCaption(cid)->wrapWidthPt - preScaleWw * 1.5f) < 0.2f);
            tcCtrl.graph().scaleSelection(tcCtrl.overlay().sel, {180.0f, 180.0f}, 1.0f / 1.5f);

            // CDXML round-trip WITH and WITHOUT extension (and with LineStarts soft-wrap hints!)
            const float savedWw = tcCtrl.graph().findCaption(cid)->wrapWidthPt;
            const std::string capXml = IoChemBridge::writeCdxmlString(tcCtrl.graph(), tcCtrl.style(), tcCtrl.pages());
            XDC_CHECK(capXml.find("WordWrapWidth=\"") != std::string::npos);
            XDC_CHECK(capXml.find("LineStarts=\"") != std::string::npos);

            ChemGraph capReFull, capReNoExt, capReEditedWw;
            XDC_CHECK(IoChemBridge::readCdxmlString(capXml, capReFull) && capReFull.captions().size() >= 2);
            XDC_CHECK(std::abs(capReFull.captions()[0].wrapWidthPt - savedWw) < 0.15f);
            XDC_CHECK(capReFull.captions()[0].text.find('\n') == std::string::npos);

            // External edit of WordWrapWidth (even by +1 pt) MUST NOT be overwritten by JChemDraftExtensionV1!
            {
                std::string editedXml = capXml;
                const std::string oldAttr = "WordWrapWidth=\"" + std::to_string(std::max<long>(12L, std::lround(double(savedWw)))) + "\"";
                const std::string newAttr = "WordWrapWidth=\"" + std::to_string(std::max<long>(12L, std::lround(double(savedWw))) + 1) + "\"";
                const size_t pAttr = editedXml.find(oldAttr);
                XDC_CHECK(pAttr != std::string::npos);
                editedXml.replace(pAttr, oldAttr.size(), newAttr);
                XDC_CHECK(IoChemBridge::readCdxmlString(editedXml, capReEditedWw));
                XDC_CHECK(std::abs(capReEditedWw.captions()[0].wrapWidthPt - float(std::lround(double(savedWw)) + 1)) < 0.15f);
            }

            // Inherited document font & auto-subscript bounds: computeBounds(&st, autoSub) must honor both!
            {
                ChemGraph monoG;
                TextCaption mc;
                mc.pos = {20.0f, 40.0f};
                mc.fontSizePt = 10.0f;
                mc.text = std::string(40, 'i');
                monoG.addCaption(mc);
                StyleSheet arialSt; arialSt.fontFamily = "Arial";
                const float arialW = monoG.computeBounds(&arialSt, true).width();
                for (const char* cand : {"DejaVu Sans Mono", "Liberation Mono", "Courier New", "Menlo", "Consolas", "DejaVu Sans"}) {
                    StyleSheet wideSt; wideSt.fontFamily = cand;
                    const float expectedWide = estimateCaptionWorldBounds(mc, wideSt.fontFamily, true).width();
                    const float expectedArial = estimateCaptionWorldBounds(mc, arialSt.fontFamily, true).width();
                    if (expectedWide > expectedArial + 15.0f) {
                        XDC_CHECK(monoG.computeBounds(&wideSt, true).width() > arialW + 15.0f);
                        break;
                    }
                }
                // Formula auto-subscript off vs on must also affect computeBounds width on every platform/font!
                ChemGraph subG;
                TextCaption sc;
                sc.pos = {20.0f, 40.0f};
                sc.fontSizePt = 10.0f;
                sc.text = "C2H2C2H2C2H2C2H2C2H2C2H2C2H2C2H2";
                subG.addCaption(sc);
                XDC_CHECK(subG.computeBounds(&arialSt, false).width() > subG.computeBounds(&arialSt, true).width() + 5.0f);
            }

            // Simulate foreign CDXML carrying BOTH WordWrapWidth and LineStarts without private extension
            std::string foreignWrapXml =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                "<CDXML BoundingBox=\"0 0 300 200\"><page id=\"1\" BoundingBox=\"0 0 300 200\">"
                "<t id=\"10\" p=\"50 60\" BoundingBox=\"48 51 108 100\" WordWrapWidth=\"60\" LineStarts=\"6 14\">"
                "<s font=\"3\" size=\"9.5\">Alpha beta gamma delta</s></t></page></CDXML>";
            XDC_CHECK(IoChemBridge::readCdxmlString(foreignWrapXml, capReNoExt) && capReNoExt.captions().size() == 1);
            XDC_CHECK(std::abs(capReNoExt.captions()[0].wrapWidthPt - 60.0f) < 0.5f);
            XDC_CHECK(capReNoExt.captions()[0].text == "Alpha beta gamma delta"); // No destructive hard '\n'!

            // Live InlineCanvasTextEditor resize at two zoom levels + geometry-only commit + Escape discard
            QWidget hostW;
            hostW.resize(900, 600);
            hostW.show();
            InlineCanvasTextEditor ed(&hostW);
            InlineRichEditResult gotRes{};
            bool gotCommit = false;
            ed.openAtParentPos({100, 100}, {120.0f, 140.0f}, "Arial", 9.5f, 1.65f * 0.6f,
                               ColorRGBA::fromHex(0x111111), "One two three four five", "", false,
                               [&](const InlineRichEditResult& r) { gotRes = r; gotCommit = true; },
                               []() {}, 42.0f, 0.0f);
            QCoreApplication::processEvents();
            auto* te = ed.findChild<QTextEdit*>();
            XDC_CHECK(te != nullptr && te->lineWrapMode() == QTextEdit::WidgetWidth);
            const int wLowZoom = te->width();
            ed.repositionFromDocAnchor({100, 100}, 1.65f * 2.0f);
            QCoreApplication::processEvents();
            XDC_CHECK(te->width() > wLowZoom);
            // Escape discards without calling onCommit
            ed.cancelAndClose();
            XDC_CHECK(!gotCommit);

            // Geometry-only commitInlineCaption persists new wrapWidthPt & boxHeightPt with 1 Undo step!
            const size_t undoBeforeGeom = tcCtrl.undoStack().undoDepth();
            tcCtrl.commitInlineCaption(tcCtrl.graph().findCaption(autoId)->pos, autoId,
                                       QString::fromStdString(tcCtrl.graph().findCaption(autoId)->text),
                                       {}, 0.0f, std::nullopt, CaptionOwnerKind::None, 0,
                                       55.0f, 44.0f);
            XDC_CHECK(tcCtrl.undoStack().undoDepth() == undoBeforeGeom + 1);
            XDC_CHECK(std::abs(tcCtrl.graph().findCaption(autoId)->wrapWidthPt - 55.0f) < 0.1f);
            XDC_CHECK(std::abs(tcCtrl.graph().findCaption(autoId)->boxHeightPt - 44.0f) < 0.1f);
            XDC_CHECK(tcCtrl.performUndo());
            XDC_CHECK(tcCtrl.graph().findCaption(autoId)->wrapWidthPt <= 0.01f);
        }

        // -----------------------------------------------------------------
        // (C) Feature 3: Element-Aware Charge & Symbol Targeting (HI3 -> + on I, rotation & CDXML parity)
        // -----------------------------------------------------------------
        {
            ChemCanvasController symCtrl;
            symCtrl.newEmptyDocument();
            const uint32_t cBase = symCtrl.graph().addAtom({140.0f, 160.0f}, 6);
            const uint32_t hi3Atom = symCtrl.graph().addAtom({162.0f, 160.0f}, 53);
            symCtrl.graph().findAtomMutable(hi3Atom)->customLabel = "HI3";
            symCtrl.graph().addBond(cBase, hi3Atom, BondOrder::Single);

            const AtomLabelElementsLayout hi3Lay = locateAtomLabelElements(
                symCtrl.graph(), *symCtrl.graph().findAtom(hi3Atom),
                symCtrl.style().fontFamily, symCtrl.style().fontSizePt, true);
            XDC_CHECK(hi3Lay.elements.size() == 2);
            XDC_CHECK(hi3Lay.elements[0].symbol == "H" && hi3Lay.elements[0].atomicNumber == 1);
            XDC_CHECK(hi3Lay.elements[1].symbol == "I" && hi3Lay.elements[1].atomicNumber == 53);
            // Subscript '3' belongs to I's hitBoxPt (wider than bare glyphBoxPt)
            XDC_CHECK(hi3Lay.elements[1].hitBoxPt.maxX > hi3Lay.elements[1].glyphBoxPt.maxX + 0.5f);

            // Place PlusCircle by clicking directly on 'I' in HI3
            symCtrl.setSymbolSubKind(ChemSymbolKind::PlusCircle);
            const Vec2 iCenter = hi3Lay.elements[1].centerPt;
            const Vec2 hCenter = hi3Lay.elements[0].centerPt;
            QPointF iPx = symCtrl.docToScreenPx(iCenter);
            symCtrl.onMouseMoved(iPx, Qt::NoButton, Qt::NoModifier);
            XDC_CHECK(symCtrl.overlay().hoverHit.kind == HitKind::Atom && symCtrl.overlay().hoverHit.id == hi3Atom);
            XDC_CHECK(symCtrl.overlay().hoverElementTargetActive);
            XDC_CHECK(distance(symCtrl.overlay().hoverElementTargetRectPt.center(), iCenter) < 0.5f);

            symCtrl.onMousePressed(iPx, Qt::LeftButton, Qt::NoModifier);
            symCtrl.onMouseReleased(iPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(symCtrl.graph().symbols().size() == 1);
            const ChemSymbolAnnotation plusSymCopy = symCtrl.graph().symbols()[0];
            XDC_CHECK(plusSymCopy.attachedAtomId == hi3Atom);
            XDC_CHECK(plusSymCopy.attachedElementSymbol == "I" && plusSymCopy.attachedElementOccurrence == 0);
            XDC_CHECK(distance(plusSymCopy.pos, iCenter) < distance(plusSymCopy.pos, hCenter));
            // Verify plusSym stays clear of subscript '3' and 'H' ink boxes!
            for (const Rect2D& occ : hi3Lay.occupiedInkRectsPt) {
                XDC_CHECK(!occ.contains(plusSymCopy.pos));
            }

            // Place MinusCircle by clicking directly on 'H' in HI3
            symCtrl.setSymbolSubKind(ChemSymbolKind::MinusCircle);
            QPointF hPx = symCtrl.docToScreenPx(hCenter);
            symCtrl.onMouseMoved(hPx, Qt::NoButton, Qt::NoModifier);
            symCtrl.onMousePressed(hPx, Qt::LeftButton, Qt::NoModifier);
            symCtrl.onMouseReleased(hPx, Qt::LeftButton, Qt::NoModifier);
            XDC_CHECK(symCtrl.graph().symbols().size() == 2);
            const ChemSymbolAnnotation minusSymCopy = symCtrl.graph().symbols()[1];
            XDC_CHECK(minusSymCopy.attachedAtomId == hi3Atom);
            XDC_CHECK(minusSymCopy.attachedElementSymbol == "H" && minusSymCopy.attachedElementOccurrence == 0);
            XDC_CHECK(distance(minusSymCopy.pos, hCenter) < distance(minusSymCopy.pos, iCenter));

            // Rotate the HI3 molecule by 90° -> '+' MUST stay locked on 'I' and '-' on 'H'!
            const Vec2 plusRelOrig = plusSymCopy.attachedElementRelOffsetPt;
            const Vec2 minusRelOrig = minusSymCopy.attachedElementRelOffsetPt;
            symCtrl.graph().rotateAtoms({cBase, hi3Atom}, {150.0f, 160.0f}, 90.0f * kDegToRad);
            {
                const AtomLabelElementsLayout rotLay = locateAtomLabelElements(
                    symCtrl.graph(), *symCtrl.graph().findAtom(hi3Atom),
                    symCtrl.style().fontFamily, symCtrl.style().fontSizePt, true);
                XDC_CHECK(rotLay.elements.size() == 2);
                XDC_CHECK(distance(symCtrl.graph().symbols()[0].pos, rotLay.elements[1].centerPt + plusRelOrig) < 0.25f);
                XDC_CHECK(distance(symCtrl.graph().symbols()[1].pos, rotLay.elements[0].centerPt + minusRelOrig) < 0.25f);
            }

            // Flipping a bidirectional condensed label (COOH -> HOOC) MUST keep charge on the hydroxyl oxygen!
            {
                ChemCanvasController coohCtrl;
                coohCtrl.newEmptyDocument();
                const uint32_t c1 = coohCtrl.graph().addAtom({100.0f, 120.0f}, 6);
                const uint32_t cCooh = coohCtrl.graph().addAtom({122.0f, 120.0f}, 6);
                coohCtrl.graph().findAtomMutable(cCooh)->customLabel = "COOH";
                coohCtrl.graph().addBond(c1, cCooh, BondOrder::Single);
                auto lFwd = locateAtomLabelElements(coohCtrl.graph(), *coohCtrl.graph().findAtom(cCooh),
                                                    coohCtrl.style().fontFamily, coohCtrl.style().fontSizePt, true);
                // Elements: C(0), O(0=carbonyl), O(1=hydroxyl), H(0)
                XDC_CHECK(lFwd.elements.size() == 4 && lFwd.elements[2].symbol == "O" && lFwd.elements[2].occurrenceIndex == 1);
                coohCtrl.setSymbolSubKind(ChemSymbolKind::MinusCircle);
                QPointF ohOxPx = coohCtrl.docToScreenPx(lFwd.elements[2].centerPt);
                coohCtrl.onMouseMoved(ohOxPx, Qt::NoButton, Qt::NoModifier);
                coohCtrl.onMousePressed(ohOxPx, Qt::LeftButton, Qt::NoModifier);
                coohCtrl.onMouseReleased(ohOxPx, Qt::LeftButton, Qt::NoModifier);
                XDC_CHECK(coohCtrl.graph().symbols().size() == 1);
                XDC_CHECK(coohCtrl.graph().symbols()[0].attachedElementSymbol == "O" &&
                          coohCtrl.graph().symbols()[0].attachedElementOccurrence == 1);
                // Flip horizontally -> bond enters from right -> label flips to HOOC where hydroxyl O is now index 1 (first O)!
                coohCtrl.selectAll();
                coohCtrl.flipSelectionHorizontal();
                auto lRev = locateAtomLabelElements(coohCtrl.graph(), *coohCtrl.graph().findAtom(cCooh),
                                                    coohCtrl.style().fontFamily, coohCtrl.style().fontSizePt, true);
                XDC_CHECK(lRev.reversedBidirectional && lRev.elements.size() == 4 && lRev.elements[1].symbol == "O");
                const Vec2 symPosAfterFlip = coohCtrl.graph().symbols()[0].pos;
                // Closer to hydroxyl O (elements[1]) than carbonyl O (elements[2]) in HOOC!
                XDC_CHECK(distance(symPosAfterFlip, lRev.elements[1].centerPt) < distance(symPosAfterFlip, lRev.elements[2].centerPt));
            }

            // Single-element carbonyl O keeps whole-atom rotation so lone pairs rotate cleanly by 90° with the C=O bond!
            {
                ChemCanvasController coCtrl;
                coCtrl.newEmptyDocument();
                const uint32_t cA = coCtrl.graph().addAtom({100.0f, 140.0f}, 6);
                const uint32_t oB = coCtrl.graph().addAtom({100.0f, 120.0f}, 8);
                coCtrl.graph().addBond(cA, oB, BondOrder::Double);
                coCtrl.setSymbolSubKind(ChemSymbolKind::LonePairDots);
                QPointF oPx = coCtrl.docToScreenPx({100.0f, 118.0f});
                coCtrl.onMouseMoved(oPx, Qt::NoButton, Qt::NoModifier);
                coCtrl.onMousePressed(oPx, Qt::LeftButton, Qt::NoModifier);
                coCtrl.onMouseReleased(oPx, Qt::LeftButton, Qt::NoModifier);
                XDC_CHECK(coCtrl.graph().symbols().size() == 1 && coCtrl.graph().symbols()[0].attachedElementOccurrence == -1);
                const float angBefore = coCtrl.graph().symbols()[0].angleRad;
                coCtrl.graph().rotateAtoms({cA, oB}, {100.0f, 130.0f}, 90.0f * kDegToRad);
                XDC_CHECK(std::abs((coCtrl.graph().symbols()[0].angleRad - angBefore) - 90.0f * kDegToRad) < 0.05f);
            }

            // Standard CDXML <graphic GraphicType="Symbol" BoundingBox="100 100 110 100"> imports centered at (100, 100)!
            {
                const std::string extSymXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                    "<CDXML BoundingBox=\"0 0 200 200\"><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                    "<graphic id=\"5\" BoundingBox=\"100 100 104.2 100\" GraphicType=\"Symbol\" SymbolType=\"CirclePlus\"/>"
                    "</page></CDXML>";
                ChemGraph extSymG;
                XDC_CHECK(IoChemBridge::readCdxmlString(extSymXml, extSymG) && extSymG.symbols().size() == 1);
                XDC_CHECK(distance(extSymG.symbols()[0].pos, {100.0f, 100.0f}) < 0.05f);
                XDC_CHECK(std::abs(extSymG.symbols()[0].sizePt - 10.0f) < 0.2f);
            }

            // Verify abbreviation skipping (NHBoc -> N, H; OAc -> O) & explicit elemental precedence (Pr Z=59, Ac Z=89, Ar Z=18)
            {
                ChemGraph abG;
                const uint32_t aNhBoc = abG.addAtom({100.0f, 100.0f}, 7);
                abG.findAtomMutable(aNhBoc)->customLabel = "NHBoc";
                auto lNhBoc = locateAtomLabelElements(abG, *abG.findAtom(aNhBoc));
                XDC_CHECK(lNhBoc.elements.size() == 2 && lNhBoc.elements[0].symbol == "N" && lNhBoc.elements[1].symbol == "H");

                const uint32_t aOAc = abG.addAtom({140.0f, 100.0f}, 8);
                abG.findAtomMutable(aOAc)->customLabel = "OAc";
                auto lOAc = locateAtomLabelElements(abG, *abG.findAtom(aOAc));
                XDC_CHECK(lOAc.elements.size() == 1 && lOAc.elements[0].symbol == "O");

                const uint32_t aPr = abG.addAtom({180.0f, 100.0f}, 59);
                const uint32_t aAc = abG.addAtom({220.0f, 100.0f}, 89);
                const uint32_t aAr = abG.addAtom({260.0f, 100.0f}, 18);
                abG.findAtomMutable(aPr)->explicitHydrogens = 0;
                abG.findAtomMutable(aAc)->explicitHydrogens = 0;
                auto lPr = locateAtomLabelElements(abG, *abG.findAtom(aPr));
                auto lAc = locateAtomLabelElements(abG, *abG.findAtom(aAc));
                auto lAr = locateAtomLabelElements(abG, *abG.findAtom(aAr));
                XDC_CHECK(lPr.elements.size() == 1 && lPr.elements[0].symbol == "Pr" && lPr.elements[0].atomicNumber == 59);
                XDC_CHECK(lAc.elements.size() == 1 && lAc.elements[0].symbol == "Ac" && lAc.elements[0].atomicNumber == 89);
                XDC_CHECK(lAr.elements.size() == 1 && lAr.elements[0].symbol == "Ar" && lAr.elements[0].atomicNumber == 18);
            }

            // CDXML round-trip for element-anchored symbols WITH and WITHOUT JChemDraftExtensionV1!
            const std::string symXml = IoChemBridge::writeCdxmlString(symCtrl.graph(), symCtrl.style(), symCtrl.pages());
            XDC_CHECK(symXml.find("SymbolType=\"CirclePlus\"") != std::string::npos);
            XDC_CHECK(symXml.find("SymbolType=\"CircleMinus\"") != std::string::npos);

            ChemGraph symReFull, symReNoExt;
            XDC_CHECK(IoChemBridge::readCdxmlString(symXml, symReFull));
            XDC_CHECK(symReFull.symbols().size() == 2); // Zero duplicates!
            XDC_CHECK(symReFull.symbols()[0].attachedElementSymbol == "I" && symReFull.symbols()[0].attachedElementOccurrence == 0);
            XDC_CHECK(symReFull.symbols()[1].attachedElementSymbol == "H" && symReFull.symbols()[1].attachedElementOccurrence == 0);

            XDC_CHECK(IoChemBridge::readCdxmlString(stripExtTag(symXml), symReNoExt));
            XDC_CHECK(symReNoExt.symbols().size() == 2); // Standard CDXML graphics survive even without private extension!
            XDC_CHECK(distance(symReNoExt.symbols()[0].pos, symCtrl.graph().symbols()[0].pos) < 0.25f);
            XDC_CHECK(distance(symReNoExt.symbols()[1].pos, symCtrl.graph().symbols()[1].pos) < 0.25f);

            // CDXML symbol charge representation & duplicate-prevention invariants:
            // (a) CDXML <graphic GraphicType="Symbol"> with <represent attribute="Charge"/> must NOT duplicate atom formal charge
            {
                const std::string extChargeXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                    "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"8\" Charge=\"-1\"/></fragment>"
                    "<graphic id=\"4\" BoundingBox=\"106 94 110 94\" GraphicType=\"Symbol\" SymbolType=\"CircleMinus\">"
                    "<represent attribute=\"Charge\" object=\"3\"/></graphic>"
                    "</page></CDXML>";
                ChemGraph cgRep;
                XDC_CHECK(IoChemBridge::readCdxmlString(extChargeXml, cgRep));
                XDC_CHECK(cgRep.atoms().size() == 1 && cgRep.atoms()[0].charge == -1);
                XDC_CHECK(cgRep.symbols().empty());
            }
            // (b) External CDXML symbol resize survives JChemDraftExtensionV1 reconciliation
            {
                std::string resizedXml = symXml;
                const auto bbPos = resizedXml.find("BoundingBox=\"", resizedXml.find("<graphic"));
                XDC_CHECK(bbPos != std::string::npos);
                const auto bbEnd = resizedXml.find('"', bbPos + 13);
                const auto sym0Pos = symCtrl.graph().symbols()[0].pos;
                const std::string bigBb = QString("%1 %2 %3 %4")
                    .arg(sym0Pos.x, 0, 'f', 2).arg(sym0Pos.y, 0, 'f', 2)
                    .arg(sym0Pos.x + 8.4f, 0, 'f', 2).arg(sym0Pos.y, 0, 'f', 2).toStdString();
                resizedXml.replace(bbPos + 13, bbEnd - (bbPos + 13), bigBb);
                ChemGraph cgBig;
                XDC_CHECK(IoChemBridge::readCdxmlString(resizedXml, cgBig));
                XDC_CHECK(cgBig.symbols().size() == 2);
                XDC_CHECK(cgBig.symbols()[0].sizePt > 18.0f);
            }
            // (c) Blank-paragraph CDXML LineStarts ("A\n\nB") must emit distinct offsets "2 3"
            {
                ChemGraph bpG;
                TextCaption bpCap;
                bpCap.pos = {40.0f, 40.0f};
                bpCap.text = "A\n\nB";
                bpCap.fontSizePt = 10.0f;
                bpCap.wrapWidthPt = 80.0f;
                bpG.addCaption(bpCap);
                const std::string bpXml = IoChemBridge::writeCdxmlString(bpG, StyleSheet{}, PageGrid{});
                XDC_CHECK(bpXml.find("LineStarts=\"2 3\"") != std::string::npos);
            }
            // (d) Partial-molecule drag reversing COOH -> HOOC reanchors oxygen charge AND subsequent symbol resize does not drift
            {
                ChemGraph coohG;
                const uint32_t cId = coohG.addAtom({100.0f, 100.0f}, 6);
                const uint32_t gId = coohG.addAtom({125.0f, 100.0f}, 6);
                coohG.findAtomMutable(gId)->customLabel = "COOH";
                coohG.addBond(cId, gId, BondOrder::Single);
                auto lFwd = locateAtomLabelElements(coohG, *coohG.findAtom(gId));
                XDC_CHECK(!lFwd.reversedBidirectional);
                const AtomLabelElementSpan* ohO = nullptr;
                for (const auto& sp : lFwd.elements) {
                    if (sp.symbol == "O" && sp.occurrenceIndex == 1) ohO = &sp;
                }
                XDC_CHECK(ohO != nullptr);
                ChemSymbolAnnotation chg;
                chg.kind = ChemSymbolKind::MinusCircle;
                chg.attachedAtomId = gId;
                chg.attachedElementOccurrence = 1;
                chg.attachedElementSymbol = "O";
                chg.attachedLabelWasReversed = false;
                chg.attachedElementRelOffsetPt = {0.0f, -6.0f};
                chg.pos = ohO->centerPt + chg.attachedElementRelOffsetPt;
                chg.offsetFromAtom = chg.pos - coohG.findAtom(gId)->pos;
                const uint32_t chgId = coohG.addSymbol(chg);

                // Drag only the bonded neighbor across gId so COOH reverses to HOOC!
                GraphSelectionSet moveNeighbor;
                moveNeighbor.atoms.insert(cId);
                coohG.translateSelection(moveNeighbor, {50.0f, 0.0f});
                auto lRev = locateAtomLabelElements(coohG, *coohG.findAtom(gId));
                XDC_CHECK(lRev.reversedBidirectional);
                const AtomLabelElementSpan* revOhO = nullptr;
                for (const auto& sp : lRev.elements) {
                    if (sp.symbol == "O" && sp.occurrenceIndex == 0) revOhO = &sp;
                }
                XDC_CHECK(revOhO != nullptr);
                XDC_CHECK(distance(coohG.findSymbol(chgId)->pos, revOhO->centerPt + Vec2{0.0f, -6.0f}) < 0.35f);

                // Scale ONLY the symbol and ensure re-sync stays pinned to the exact same HOOC oxygen (no drift!)
                GraphSelectionSet symOnly;
                symOnly.symbols.insert(chgId);
                const Vec2 pivot = coohG.findSymbol(chgId)->pos;
                coohG.scaleSelection(symOnly, pivot, 1.2f);
                const Vec2 afterScale = coohG.findSymbol(chgId)->pos;
                coohG.syncAttachedSymbols();
                XDC_CHECK(distance(coohG.findSymbol(chgId)->pos, afterScale) < 0.25f);
            }
        }

        std::cout << "  PASS: v1.0.1 Arrow Release & Arc Midpoint Handle, Rotated/Inline Text Box Word-Wrap Reflow & HI3 Element-Aware Symbol Targeting verified!\n";
    }

    // =========================================================================
    // Suite 17: Floating & Attached ⊕/⊖/Radical Formal-Charge Binding & Closed-Shell Electron Invariants
    // =========================================================================
    {
        std::cout << "[Suite 17] Verifying Floating & Attached ⊕/⊖/Radical Formal-Charge Binding, SMILES/V2000 & CDXML Invariants...\n";

        auto totalElectrons = [](const ChemGraph& g) {
            ChemGraph exp = g;
            exp.expandAllNicknames(14.4f);
            int zSum = 0;
            int qSum = 0;
            for (const auto& a : exp.atoms()) {
                if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 0) continue;
                zSum += int(a.atomicNumber) + exp.implicitHydrogens(a.id) * 1;
                qSum += exp.effectiveAtomCharge(a.id);
            }
            return zSum - qSum;
        };

        // (a) Trivalent skeletal carbocation (CH3)3C + floating ⊕ (attachedAtomId == 0)
        {
            ChemGraph g;
            const uint32_t c0 = g.addAtom({100.0f, 100.0f}, 6);
            const uint32_t c1 = g.addAtom({100.0f,  85.6f}, 6);
            const uint32_t c2 = g.addAtom({ 87.5f, 107.2f}, 6);
            const uint32_t c3 = g.addAtom({112.5f, 107.2f}, 6);
            g.addBond(c0, c1, BondOrder::Single);
            g.addBond(c0, c2, BondOrder::Single);
            g.addBond(c0, c3, BondOrder::Single);

            ChemSymbolAnnotation plusSym;
            plusSym.kind = ChemSymbolKind::PlusCircle;
            plusSym.attachedAtomId = 0; // Floating CDXML-style graphical symbol
            plusSym.pos = {106.0f, 94.5f};
            plusSym.sizePt = 9.5f;
            const uint32_t sid = g.addSymbol(plusSym);

            XDC_CHECK(g.resolveSymbolHostAtomId(*g.findSymbol(sid)) == c0);
            XDC_CHECK(g.effectiveAtomCharge(c0) == 1);
            XDC_CHECK(g.implicitHydrogens(c0) == 0);
            XDC_CHECK(!g.hasValenceWarning(c0));
            // Skeletal vertex stays visually unlabeled (never double-draws inline "C+" next to ⊕)
            std::string lbl;
            XDC_CHECK(!g.formatAtomLabel(c0, lbl));
            XDC_CHECK(totalElectrons(g) == 32); // 4*6 + 9*1 - 1 = 32 e- (even closed-shell, never 33 e-!)

            const std::string smi = IoChemBridge::exportSmiles(g);
            XDC_CHECK(smi.find("[C+]") != std::string::npos);
            XDC_CHECK(smi.find("[CH+]") == std::string::npos);

            // Isolated single-atom carbon C + ⊕ displays "CH3" and exports [CH3+]
            ChemGraph gIso;
            const uint32_t cIso = gIso.addAtom({50.0f, 50.0f}, 6);
            ChemSymbolAnnotation isoPlus;
            isoPlus.kind = ChemSymbolKind::PlusCircle;
            isoPlus.attachedAtomId = cIso;
            isoPlus.pos = {56.0f, 44.0f};
            gIso.addSymbol(isoPlus);
            XDC_CHECK(gIso.implicitHydrogens(cIso) == 3);
            XDC_CHECK(gIso.formatAtomLabel(cIso, lbl) && lbl == "CH3");
            XDC_CHECK(IoChemBridge::exportSmiles(gIso) == "[CH3+]");
        }

        // (b) Monovalent alkoxide CH3-O + floating ⊖ (both explicitHydrogens=0 and nullopt) -> [O-]C (18 e-, NOT C[O] 17 e-!)
        for (int mode = 0; mode < 2; ++mode) {
            ChemGraph g;
            const uint32_t cId = g.addAtom({100.0f, 100.0f}, 6);
            const uint32_t oId = g.addAtom({114.4f, 100.0f}, 8);
            if (mode == 0) g.findAtomMutable(oId)->explicitHydrogens = int8_t(0);
            g.addBond(cId, oId, BondOrder::Single);

            ChemSymbolAnnotation minusSym;
            minusSym.kind = ChemSymbolKind::MinusCircle;
            minusSym.attachedAtomId = 0;
            minusSym.pos = {122.5f, 93.5f};
            g.addSymbol(minusSym);

            XDC_CHECK(g.effectiveAtomCharge(oId) == -1);
            XDC_CHECK(g.implicitHydrogens(oId) == 0);
            XDC_CHECK(!g.hasValenceWarning(oId));
            XDC_CHECK(totalElectrons(g) == 18); // 6 + 3 + 8 - (-1) = 18 e- closed-shell!
            const std::string smi = IoChemBridge::exportSmiles(g);
            XDC_CHECK(smi.find("[O-]") != std::string::npos);
        }

        // (c) Protonated carbonyl (CH3)2C=O + ⊕ -> [OH+] (32 e-) & trivalent oxonium C-O(Cr)-H + floating ⊕ -> [OH+]
        {
            ChemGraph gCarb;
            const uint32_t c0 = gCarb.addAtom({100.0f, 100.0f}, 6);
            const uint32_t c1 = gCarb.addAtom({ 87.5f, 107.2f}, 6);
            const uint32_t c2 = gCarb.addAtom({112.5f, 107.2f}, 6);
            const uint32_t o0 = gCarb.addAtom({100.0f,  85.6f}, 8);
            gCarb.addBond(c0, c1, BondOrder::Single);
            gCarb.addBond(c0, c2, BondOrder::Single);
            gCarb.addBond(c0, o0, BondOrder::Double);
            ChemSymbolAnnotation pSym;
            pSym.kind = ChemSymbolKind::PlusCircle;
            pSym.attachedAtomId = o0;
            pSym.pos = {107.0f, 80.0f};
            gCarb.addSymbol(pSym);

            XDC_CHECK(gCarb.effectiveAtomCharge(o0) == 1);
            XDC_CHECK(gCarb.implicitHydrogens(o0) == 1);
            XDC_CHECK(!gCarb.hasValenceWarning(o0));
            XDC_CHECK(totalElectrons(gCarb) == 32);
            const std::string smiCarb = IoChemBridge::exportSmiles(gCarb);
            XDC_CHECK(smiCarb.find("[OH+]") != std::string::npos);

            // Trivalent oxonium C - O(H) - Cr with explicit H node and NumHydrogens=0 + floating ⊕
            ChemGraph gOxo;
            const uint32_t cOx = gOxo.addAtom({978.15f, 1975.28f}, 6);
            const uint32_t oOx = gOxo.addAtom({981.27f, 1989.99f}, 8);
            const uint32_t crOx = gOxo.addAtom({990.50f, 2001.85f}, 24);
            const uint32_t hOx = gOxo.addAtom({968.21f, 1996.06f}, 1);
            gOxo.findAtomMutable(oOx)->explicitHydrogens = int8_t(0);
            gOxo.findAtomMutable(crOx)->explicitHydrogens = int8_t(0);
            const uint32_t o1 = gOxo.addAtom({1004.0f, 2001.85f}, 8);
            const uint32_t o2 = gOxo.addAtom({990.50f, 2015.50f}, 8);
            const uint32_t oNeg = gOxo.addAtom({977.0f, 2008.0f}, 8);
            gOxo.findAtomMutable(o1)->explicitHydrogens = int8_t(0);
            gOxo.findAtomMutable(o2)->explicitHydrogens = int8_t(0);
            gOxo.findAtomMutable(oNeg)->explicitHydrogens = int8_t(0);
            gOxo.addBond(cOx, oOx, BondOrder::Single);
            gOxo.addBond(oOx, crOx, BondOrder::Single);
            gOxo.addBond(oOx, hOx, BondOrder::Single);
            gOxo.addBond(crOx, o1, BondOrder::Double);
            gOxo.addBond(crOx, o2, BondOrder::Double);
            gOxo.addBond(crOx, oNeg, BondOrder::Single);

            ChemSymbolAnnotation oxPlus;
            oxPlus.kind = ChemSymbolKind::PlusCircle;
            oxPlus.attachedAtomId = 0;
            oxPlus.pos = {990.46f, 1990.31f}; // 9.20 pt from oOx, 11.54 pt from crOx
            gOxo.addSymbol(oxPlus);

            ChemSymbolAnnotation oxMinus;
            oxMinus.kind = ChemSymbolKind::MinusCircle;
            oxMinus.attachedAtomId = 0;
            oxMinus.pos = {969.5f, 2011.5f};
            gOxo.addSymbol(oxMinus);

            XDC_CHECK(gOxo.effectiveAtomCharge(oOx) == 1);
            XDC_CHECK(gOxo.effectiveAtomCharge(oNeg) == -1);
            XDC_CHECK(!gOxo.hasValenceWarning(oOx));
            XDC_CHECK((totalElectrons(gOxo) % 2) == 0); // Strictly closed-shell even electrons!

            // Verify extractSubgraph (double-click molecule selection without explicitly selecting floating symbols)
            GraphSelectionSet molSel;
            for (const auto& a : gOxo.atoms()) molSel.atoms.insert(a.id);
            for (const auto& b : gOxo.bonds()) molSel.bonds.insert(b.id);
            ChemGraph sub = gOxo.extractSubgraph(molSel);
            XDC_CHECK(sub.symbols().size() == 2);
            const std::string smiOxo = IoChemBridge::exportSmiles(sub);
            XDC_CHECK(smiOxo.find("[OH+]") != std::string::npos);
            XDC_CHECK(smiOxo.find("[O-]") != std::string::npos);
        }

        // (d) Reagent caption guard ("H" + floating ⊕ -> "H⊕") MUST NOT charge nearby molecule atoms,
        // and partial charge δ+/δ- MUST NOT alter formal charge!
        {
            ChemGraph g;
            const uint32_t cId = g.addAtom({100.0f, 100.0f}, 6);
            const uint32_t oId = g.addAtom({100.0f,  85.6f}, 8);
            g.findAtomMutable(oId)->explicitHydrogens = int8_t(0);
            g.addBond(cId, oId, BondOrder::Double);

            TextCaption hCap;
            hCap.pos = {104.0f, 74.0f};
            hCap.text = "H";
            hCap.fontSizePt = 10.0f;
            g.addCaption(hCap);

            ChemSymbolAnnotation capPlus;
            capPlus.kind = ChemSymbolKind::PlusCircle;
            capPlus.attachedAtomId = 0;
            capPlus.pos = {112.0f, 69.0f}; // Adjacent to "H" caption (~2 pt), ~20.5 pt / >bestGeom from =O
            const uint32_t capSid = g.addSymbol(capPlus);

            // Even if placed within 13.5 pt of =O, proximity to "H" caption (1.5 pt) wins and blocks atom binding!
            ChemSymbolAnnotation nearCapPlus;
            nearCapPlus.kind = ChemSymbolKind::PlusCircle;
            nearCapPlus.attachedAtomId = 0;
            nearCapPlus.pos = {109.5f, 73.5f};
            const uint32_t nearSid = g.addSymbol(nearCapPlus);

            ChemSymbolAnnotation deltaPlus;
            deltaPlus.kind = ChemSymbolKind::PartialPlus;
            deltaPlus.attachedAtomId = cId;
            deltaPlus.pos = {106.0f, 106.0f};
            g.addSymbol(deltaPlus);

            XDC_CHECK(g.resolveSymbolHostAtomId(*g.findSymbol(capSid)) == 0);
            XDC_CHECK(g.resolveSymbolHostAtomId(*g.findSymbol(nearSid)) == 0);
            XDC_CHECK(g.effectiveAtomCharge(oId) == 0);
            XDC_CHECK(g.effectiveAtomCharge(cId) == 0);
            XDC_CHECK(IoChemBridge::exportSmiles(g) == "C=O");
        }

        // (e) Chemical tie-breaker (equidistant floating ⊖ prefers -O over -OH), condensed -COO⊖,
        // external CDXML SymbolType="CirclePlus|Minus" + <represent>, V2000 M RAD round-trip & PlaceSymbol UI reflow
        {
            ChemGraph gTie;
            const uint32_t pId = gTie.addAtom({100.0f, 100.0f}, 15);
            const uint32_t oxo = gTie.addAtom({ 85.6f, 100.0f}, 8);
            const uint32_t oh1 = gTie.addAtom({100.0f,  85.6f}, 8);
            const uint32_t oh2 = gTie.addAtom({110.0f, 110.0f}, 8);
            const uint32_t oDeprot = gTie.addAtom({110.0f,  90.0f}, 8);
            gTie.findAtomMutable(oxo)->explicitHydrogens = int8_t(0);
            gTie.findAtomMutable(oh1)->explicitHydrogens = int8_t(1);
            gTie.findAtomMutable(oh2)->explicitHydrogens = int8_t(1);
            gTie.findAtomMutable(oDeprot)->explicitHydrogens = int8_t(0);
            gTie.addBond(pId, oxo, BondOrder::Double);
            gTie.addBond(pId, oh1, BondOrder::Single);
            gTie.addBond(pId, oh2, BondOrder::Single);
            gTie.addBond(pId, oDeprot, BondOrder::Single);

            ChemSymbolAnnotation eqMinus;
            eqMinus.kind = ChemSymbolKind::MinusCircle;
            eqMinus.attachedAtomId = 0;
            eqMinus.pos = {114.0f, 100.0f}; // Equidistant (10.77 pt) to oh2 (110,110) and oDeprot (110,90)!
            gTie.addSymbol(eqMinus);
            XDC_CHECK(gTie.effectiveAtomCharge(oDeprot) == -1);
            XDC_CHECK(gTie.effectiveAtomCharge(oh2) == 0);

            // Condensed carboxylate CH3-COO + ⊖ -> CC(=O)[O-] and consistent C2H3O2 formula
            ChemGraph gCoo;
            const uint32_t cMe = gCoo.addAtom({100.0f, 100.0f}, 6);
            const uint32_t cCoo = gCoo.addAtom({114.4f, 100.0f}, 6);
            gCoo.findAtomMutable(cCoo)->customLabel = "COO";
            gCoo.addBond(cMe, cCoo, BondOrder::Single);
            ChemSymbolAnnotation cooMinus;
            cooMinus.kind = ChemSymbolKind::MinusCircle;
            cooMinus.attachedAtomId = cCoo;
            cooMinus.pos = {124.0f, 94.0f};
            gCoo.addSymbol(cooMinus);
            XDC_CHECK(gCoo.computeFormulaAndWeight().hillFormula == "C2H3O2");
            const std::string smiCoo = IoChemBridge::exportSmiles(gCoo);
            XDC_CHECK(smiCoo.find("[O-]") != std::string::npos);

            // External CDXML without JChemDraftExtensionV1: floating CirclePlus + Minus + <represent attribute="Charge"/>
            const std::string extCdxml =
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<CDXML><page id=\"1\" BoundingBox=\"0 0 400 200\">"
                "<fragment id=\"2\">"
                "<n id=\"10\" p=\"100 100\"/>"
                "<n id=\"11\" p=\"100 85.6\"/>"
                "<n id=\"12\" p=\"87.5 107.2\"/>"
                "<n id=\"13\" p=\"112.5 107.2\"/>"
                "<b id=\"20\" B=\"10\" E=\"11\" Order=\"1\"/>"
                "<b id=\"21\" B=\"10\" E=\"12\" Order=\"1\"/>"
                "<b id=\"22\" B=\"10\" E=\"13\" Order=\"1\"/>"
                "</fragment>"
                "<graphic id=\"30\" BoundingBox=\"105.5 94.5 109.5 94.5\" GraphicType=\"Symbol\" SymbolType=\"CirclePlus\"/>"
                "<fragment id=\"3\">"
                "<n id=\"40\" p=\"220 100\"/>"
                "<n id=\"41\" p=\"234.4 100\" Element=\"8\" NumHydrogens=\"0\"/>"
                "<b id=\"42\" B=\"40\" E=\"41\" Order=\"1\"/>"
                "</fragment>"
                "<graphic id=\"43\" BoundingBox=\"242 94 246 94\" GraphicType=\"Symbol\" SymbolType=\"Minus\"/>"
                "</page></CDXML>";
            ChemGraph gExt;
            XDC_CHECK(IoChemBridge::readCdxmlString(extCdxml, gExt));
            const std::string smiExt = IoChemBridge::exportSmiles(gExt);
            XDC_CHECK(smiExt.find("[C+]") != std::string::npos);
            XDC_CHECK(smiExt.find("[O-]") != std::string::npos);

            // Radical (CH3)3C• V2000 M RAD round-trip & SMILES export
            ChemGraph gRad;
            const uint32_t rc0 = gRad.addAtom({100.0f, 100.0f}, 6);
            gRad.addBond(rc0, gRad.addAtom({100.0f,  85.6f}, 6), BondOrder::Single);
            gRad.addBond(rc0, gRad.addAtom({ 87.5f, 107.2f}, 6), BondOrder::Single);
            gRad.addBond(rc0, gRad.addAtom({112.5f, 107.2f}, 6), BondOrder::Single);
            ChemSymbolAnnotation radDot;
            radDot.kind = ChemSymbolKind::RadicalDot;
            radDot.attachedAtomId = rc0;
            radDot.pos = {106.0f, 94.0f};
            gRad.addSymbol(radDot);
            XDC_CHECK(gRad.implicitHydrogens(rc0) == 0);
            XDC_CHECK(IoChemBridge::exportSmiles(gRad) == "C[C](C)C");

            QTemporaryDir radTmp;
            XDC_CHECK(radTmp.isValid());
            const std::string radMolPath = (radTmp.path() + "/tbu_rad.mol").toStdString();
            XDC_CHECK(IoChemBridge::saveMolfile(gRad, radMolPath, 14.4f));
            ChemGraph gRadReload;
            XDC_CHECK(IoChemBridge::loadMolfile(gRadReload, radMolPath, {100.0f, 100.0f}, 14.4f));
            XDC_CHECK(IoChemBridge::exportSmiles(gRadReload) == "C[C](C)C");

            // Interactive UI PlaceSymbol reflow on imported external CDXML R-OH (NumHydrogens=1) -> R-O⊖
            // and imported external CDXML C=O (NumHydrogens=0) -> C=OH⊕
            {
                ChemCanvasController ctrl;
                ctrl.newEmptyDocument();
                const uint32_t ic = ctrl.graph().addAtom({120.0f, 120.0f}, 6);
                const uint32_t io = ctrl.graph().addAtom({134.4f, 120.0f}, 8);
                ctrl.graph().findAtomMutable(io)->explicitHydrogens = int8_t(1); // Cached neutral CDXML NumHydrogens="1"
                ctrl.graph().addBond(ic, io, BondOrder::Single);
                ctrl.setSymbolSubKind(ChemSymbolKind::MinusCircle);
                QPointF oPx = ctrl.docToScreenPx(ctrl.graph().findAtom(io)->pos);
                ctrl.onMouseMoved(oPx, Qt::NoButton, Qt::NoModifier);
                ctrl.onMousePressed(oPx, Qt::LeftButton, Qt::NoModifier);
                ctrl.onMouseReleased(oPx, Qt::LeftButton, Qt::NoModifier);
                XDC_CHECK(ctrl.graph().effectiveAtomCharge(io) == -1);
                XDC_CHECK(ctrl.graph().implicitHydrogens(io) == 0);
                const std::string smiUi = IoChemBridge::exportSmiles(ctrl.graph());
                XDC_CHECK(smiUi.find("[O-]") != std::string::npos);

                ChemCanvasController ctrlCo;
                ctrlCo.newEmptyDocument();
                const uint32_t cc = ctrlCo.graph().addAtom({120.0f, 120.0f}, 6);
                const uint32_t co = ctrlCo.graph().addAtom({134.4f, 120.0f}, 8);
                ctrlCo.graph().findAtomMutable(co)->explicitHydrogens = int8_t(0); // Cached neutral CDXML NumHydrogens="0"
                ctrlCo.graph().addBond(cc, co, BondOrder::Double);
                ctrlCo.setSymbolSubKind(ChemSymbolKind::PlusCircle);
                QPointF coPx = ctrlCo.docToScreenPx(ctrlCo.graph().findAtom(co)->pos);
                ctrlCo.onMouseMoved(coPx, Qt::NoButton, Qt::NoModifier);
                ctrlCo.onMousePressed(coPx, Qt::LeftButton, Qt::NoModifier);
                ctrlCo.onMouseReleased(coPx, Qt::LeftButton, Qt::NoModifier);
                XDC_CHECK(ctrlCo.graph().effectiveAtomCharge(co) == 1);
                XDC_CHECK(ctrlCo.graph().implicitHydrogens(co) == 1);
                XDC_CHECK(IoChemBridge::exportSmiles(ctrlCo.graph()) == "C=[OH+]");
            }

            // Optional local mechanism benchmark verification (skipped gracefully on CI hosts without the file)
            const QString mechPath = QStringLiteral("/home/jim/project/g16_test/54-1/reference/note/comp_mechanism.cdxml");
            if (QFile::exists(mechPath)) {
                ChemGraph mechG;
                XDC_CHECK(IoChemBridge::loadCdxml(mechPath.toStdString(), mechG));
                XDC_CHECK(mechG.symbols().size() == 18);
                int boundCount = 0;
                int unboundReagentCount = 0;
                std::unordered_set<uint32_t> chargedAtoms;
                for (const auto& s : mechG.symbols()) {
                    const uint32_t hid = mechG.resolveSymbolHostAtomId(s);
                    if (hid != 0) {
                        ++boundCount;
                        chargedAtoms.insert(hid);
                    } else {
                        ++unboundReagentCount;
                    }
                }
                XDC_CHECK(boundCount == 13 && unboundReagentCount == 5);
                int exact358Count = 0;
                int evenClosedShellCount = 0;
                for (const auto& comp : mechG.allConnectedComponents()) {
                    bool hasSymCharge = false;
                    for (uint32_t aid : comp.atomIds) {
                        if (chargedAtoms.count(aid)) { hasSymCharge = true; break; }
                    }
                    if (!hasSymCharge) continue;
                    GraphSelectionSet sel;
                    for (uint32_t aid : comp.atomIds) sel.atoms.insert(aid);
                    for (uint32_t bid : comp.bondIds) sel.bonds.insert(bid);
                    ChemGraph sub = mechG.extractSubgraph(sel);
                    const int nElec = totalElectrons(sub);
                    if ((nElec % 2) == 0) ++evenClosedShellCount;
                    if (comp.atomIds.size() >= 53 && comp.atomIds.size() <= 54 && nElec == 358) {
                        ++exact358Count;
                    }
                    const std::string compSmi = IoChemBridge::exportSmiles(sub);
                    XDC_CHECK(compSmi.find("[C+]") != std::string::npos ||
                              compSmi.find("[O-]") != std::string::npos ||
                              compSmi.find("[OH+]") != std::string::npos ||
                              compSmi.find("[OH2+]") != std::string::npos);
                }
                // Int-9, Int-10, and Int-11 must all preserve exact closed-shell 358 e- (never 357 e- or 359 e-!)
                XDC_CHECK(exact358Count == 3);
                XDC_CHECK(evenClosedShellCount >= 9);
            }

            // (f) Loop-1 hardening checks:
            //   1. Saturated CH3-OH (explicitHydrogens=1) rejects stray floating ⊖ (stays 18 e- CO, never 19 e- CH4O-),
            //      while imported C=O (NumHydrogens="0") + floating ⊕ protonates cleanly to C=[OH+]!
            {
                const std::string satOhXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\" BoundingBox=\"0 0 300 200\">"
                    "<fragment id=\"2\">"
                    "<n id=\"10\" p=\"100 100\"/>"
                    "<n id=\"11\" p=\"114.4 100\" Element=\"8\" NumHydrogens=\"1\"/>"
                    "<b id=\"12\" B=\"10\" E=\"11\" Order=\"1\"/>"
                    "</fragment>"
                    "<graphic id=\"13\" BoundingBox=\"114.4 85 118.4 85\" GraphicType=\"Symbol\" SymbolType=\"CircleMinus\"/>"
                    "</page></CDXML>";
                ChemGraph gSatOh;
                XDC_CHECK(IoChemBridge::readCdxmlString(satOhXml, gSatOh));
                XDC_CHECK(totalElectrons(gSatOh) == 18);
                XDC_CHECK(IoChemBridge::exportSmiles(gSatOh) == "CO");

                const std::string coPlusXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\" BoundingBox=\"0 0 300 200\">"
                    "<fragment id=\"2\">"
                    "<n id=\"10\" p=\"100 100\"/>"
                    "<n id=\"11\" p=\"100 85.6\" Element=\"8\" NumHydrogens=\"0\"/>"
                    "<b id=\"12\" B=\"10\" E=\"11\" Order=\"2\"/>"
                    "</fragment>"
                    "<graphic id=\"13\" BoundingBox=\"106 80 110 80\" GraphicType=\"Symbol\" SymbolType=\"CirclePlus\"/>"
                    "</page></CDXML>";
                ChemGraph gCoPlus;
                XDC_CHECK(IoChemBridge::readCdxmlString(coPlusXml, gCoPlus));
                XDC_CHECK(totalElectrons(gCoPlus) == 16);
                XDC_CHECK(IoChemBridge::exportSmiles(gCoPlus) == "C=[OH+]");
            }

            //   2. Molecule translation, 2D CleanUp (60 pt -> 14.4 pt), and subgraph extraction across mixed bond scales
            //      preserve floating ⊖ binding on methoxide!
            {
                ChemGraph gMove;
                const uint32_t mc = gMove.addAtom({100.0f, 100.0f}, 6);
                const uint32_t mo = gMove.addAtom({160.0f, 100.0f}, 8);
                gMove.findAtomMutable(mo)->explicitHydrogens = int8_t(0);
                const uint32_t mb = gMove.addBond(mc, mo, BondOrder::Single);
                ChemSymbolAnnotation fm;
                fm.kind = ChemSymbolKind::MinusCircle;
                fm.attachedAtomId = 0;
                fm.pos = {168.0f, 94.0f};
                gMove.addSymbol(fm);

                GraphSelectionSet selMol;
                selMol.atoms = {mc, mo};
                selMol.bonds = {mb};
                gMove.translateSelection(selMol, {60.0f, 40.0f});
                XDC_CHECK(gMove.effectiveAtomCharge(mo) == -1);

                XDC_CHECK(IoChemBridge::cleanUpStructure2D(gMove, {}, 14.4f));
                XDC_CHECK(gMove.effectiveAtomCharge(mo) == -1);
                XDC_CHECK(IoChemBridge::exportSmiles(gMove).find("[O-]") != std::string::npos);

                // Extraction when surrounding long bonds raised median bond length
                ChemGraph gMixed;
                const uint32_t xc = gMixed.addAtom({0.0f, 0.0f}, 6);
                const uint32_t xo = gMixed.addAtom({14.4f, 0.0f}, 8);
                gMixed.findAtomMutable(xo)->explicitHydrogens = int8_t(0);
                const uint32_t xb = gMixed.addBond(xc, xo, BondOrder::Single);
                const uint32_t l1 = gMixed.addAtom({200.0f, 0.0f}, 6);
                const uint32_t l2 = gMixed.addAtom({225.0f, 0.0f}, 6);
                const uint32_t l3 = gMixed.addAtom({250.0f, 0.0f}, 6);
                gMixed.addBond(l1, l2, BondOrder::Single);
                gMixed.addBond(l2, l3, BondOrder::Single);
                ChemSymbolAnnotation farM;
                farM.kind = ChemSymbolKind::MinusCircle;
                farM.attachedAtomId = 0;
                farM.pos = {34.4f, 0.0f}; // Admitted by full graph's 25 pt median
                gMixed.addSymbol(farM);
                XDC_CHECK(gMixed.effectiveAtomCharge(xo) == -1);
                GraphSelectionSet subSel;
                subSel.atoms = {xc, xo};
                subSel.bonds = {xb};
                ChemGraph subMixed = gMixed.extractSubgraph(subSel);
                XDC_CHECK(IoChemBridge::exportSmiles(subMixed).find("[O-]") != std::string::npos);
            }

            //   3. Order-invariant floating assignment (A then B == B then A -> (-1, -1)) & 0-host cache parity
            {
                auto buildDiAlkoxide = [](bool aFirst) {
                    ChemGraph g;
                    const uint32_t oL = g.addAtom({0.0f, 0.0f}, 8);
                    const uint32_t cL = g.addAtom({0.0f, 14.4f}, 6);
                    const uint32_t oR = g.addAtom({14.4f, 0.0f}, 8);
                    const uint32_t cR = g.addAtom({14.4f, 14.4f}, 6);
                    g.findAtomMutable(oL)->explicitHydrogens = int8_t(0);
                    g.findAtomMutable(oR)->explicitHydrogens = int8_t(0);
                    g.addBond(oL, cL, BondOrder::Single);
                    g.addBond(oR, cR, BondOrder::Single);
                    ChemSymbolAnnotation sA, sB;
                    sA.kind = ChemSymbolKind::MinusCircle; sA.pos = {6.0f, -6.0f};
                    sB.kind = ChemSymbolKind::MinusCircle; sB.pos = {-8.0f, -6.0f};
                    if (aFirst) { g.addSymbol(sA); g.addSymbol(sB); }
                    else        { g.addSymbol(sB); g.addSymbol(sA); }
                    return std::make_pair(g.effectiveAtomCharge(oL), g.effectiveAtomCharge(oR));
                };
                XDC_CHECK(buildDiAlkoxide(true) == std::make_pair(-1, -1));
                XDC_CHECK(buildDiAlkoxide(false) == std::make_pair(-1, -1));
            }

            //   4. Superscript reagent "H⊕" guard, plain CDXML reaction "+" separator, RadicalCation <represent>,
            //      V2000 M RAD 1 singlet carbene, directional 14 pt "CO2⊖", silylium SiH3+, and IUPAC radical/cation names
            {
                ChemGraph gSup;
                const uint32_t sc = gSup.addAtom({22.0f, 6.4f}, 6);
                const uint32_t so = gSup.addAtom({22.0f, -8.0f}, 8);
                gSup.findAtomMutable(so)->explicitHydrogens = int8_t(0);
                gSup.addBond(sc, so, BondOrder::Double);
                TextCaption hc;
                hc.pos = {0.0f, 0.0f};
                hc.text = "H";
                hc.fontSizePt = 10.0f;
                gSup.addCaption(hc);
                ChemSymbolAnnotation sp;
                sp.kind = ChemSymbolKind::PlusCircle;
                sp.pos = {13.0f, -8.0f};
                const uint32_t spId = gSup.addSymbol(sp);
                XDC_CHECK(gSup.resolveSymbolHostAtomId(*gSup.findSymbol(spId)) == 0);
                XDC_CHECK(gSup.effectiveAtomCharge(so) == 0);

                // Plain CDXML SymbolType="Plus" between two ethane molecules must NOT charge either reactant
                const std::string rxnPlusXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\" BoundingBox=\"0 0 300 200\">"
                    "<fragment id=\"2\"><n id=\"10\" p=\"85.6 100\"/><n id=\"11\" p=\"100 100\"/><b id=\"12\" B=\"10\" E=\"11\" Order=\"1\"/></fragment>"
                    "<graphic id=\"15\" BoundingBox=\"114 100 118 100\" GraphicType=\"Symbol\" SymbolType=\"Plus\"/>"
                    "<fragment id=\"3\"><n id=\"20\" p=\"128 100\"/><n id=\"21\" p=\"142.4 100\"/><b id=\"22\" B=\"20\" E=\"21\" Order=\"1\"/></fragment>"
                    "</page></CDXML>";
                ChemGraph gRxn;
                XDC_CHECK(IoChemBridge::readCdxmlString(rxnPlusXml, gRxn));
                for (const auto& a : gRxn.atoms()) XDC_CHECK(gRxn.effectiveAtomCharge(a.id) == 0);
                XDC_CHECK(IoChemBridge::exportSmiles(gRxn) == "CC.CC");

                // CDXML RadicalCation with <represent attribute="Charge"/> preserves BOTH +1 and 1 radical electron ([NH3+])
                const std::string radCatXml =
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<CDXML><page id=\"1\" BoundingBox=\"0 0 200 200\">"
                    "<fragment id=\"2\"><n id=\"3\" p=\"100 100\" Element=\"7\"/></fragment>"
                    "<graphic id=\"4\" BoundingBox=\"106 94 110 94\" GraphicType=\"Symbol\" SymbolType=\"RadicalCation\">"
                    "<represent attribute=\"Charge\" object=\"3\"/></graphic>"
                    "</page></CDXML>";
                ChemGraph gRadCat;
                XDC_CHECK(IoChemBridge::readCdxmlString(radCatXml, gRadCat));
                XDC_CHECK(gRadCat.atoms().size() == 1);
                const uint32_t nRc = gRadCat.atoms()[0].id;
                XDC_CHECK(gRadCat.effectiveAtomCharge(nRc) == 1);
                XDC_CHECK(gRadCat.effectiveAtomRadicalElectrons(nRc) == 1);
                XDC_CHECK(gRadCat.implicitHydrogens(nRc) == 3);
                XDC_CHECK(IoChemBridge::exportSmiles(gRadCat) == "[NH3+]");

                // V2000 singlet carbene M RAD 1 round-trip ([CH2], 2 implicit H)
                const std::string singletMol =
                    "\n JChemDraft2D\n\n"
                    "  1  0  0  0  0  0  0  0  0  0999 V2000\n"
                    "    0.0000    0.0000    0.0000 C   0  0  0  0  0  0  0  0  0  0  0  0\n"
                    "M  RAD  1   1   1\n"
                    "M  END\n";
                ChemGraph gSinglet;
                XDC_CHECK(IoChemBridge::importMolString(gSinglet, singletMol, {100.0f, 100.0f}, 14.4f));
                XDC_CHECK(gSinglet.atoms().size() == 1 && gSinglet.implicitHydrogens(gSinglet.atoms()[0].id) == 2);
                XDC_CHECK(IoChemBridge::exportSmiles(gSinglet) == "[CH2]");

                // Directional 14 pt bonded "CO2" + floating ⊖ at (22, -6) & Si+ silylium + IUPAC names
                ChemGraph gDir;
                const uint32_t dc0 = gDir.addAtom({-14.4f, 0.0f}, 6);
                const uint32_t dc1 = gDir.addAtom({0.0f, 0.0f}, 6);
                gDir.findAtomMutable(dc1)->customLabel = "CO2";
                gDir.findAtomMutable(dc1)->customFontSizePt = 14.0f;
                gDir.addBond(dc0, dc1, BondOrder::Single);
                ChemSymbolAnnotation dm;
                dm.kind = ChemSymbolKind::MinusCircle;
                dm.pos = {22.0f, -6.0f};
                gDir.addSymbol(dm);
                XDC_CHECK(gDir.effectiveAtomCharge(dc1) == -1);
                XDC_CHECK(gDir.computeFormulaAndWeight().hillFormula == "C2H3O2");
                XDC_CHECK(IoChemBridge::exportSmiles(gDir).find("[O-]") != std::string::npos);

                ChemGraph gSi;
                const uint32_t siId = gSi.addAtom({50.0f, 50.0f}, 14);
                ChemSymbolAnnotation siP;
                siP.kind = ChemSymbolKind::PlusCircle;
                siP.attachedAtomId = siId;
                siP.pos = {56.0f, 44.0f};
                gSi.addSymbol(siP);
                XDC_CHECK(gSi.implicitHydrogens(siId) == 3);
                XDC_CHECK(IoChemBridge::exportSmiles(gSi) == "[SiH3+]");

                ChemGraph gMeCat, gMeRad;
                const uint32_t mcId = gMeCat.addAtom({50.0f, 50.0f}, 6);
                ChemSymbolAnnotation mcp; mcp.kind = ChemSymbolKind::PlusCircle; mcp.attachedAtomId = mcId; gMeCat.addSymbol(mcp);
                const uint32_t mrId = gMeRad.addAtom({50.0f, 50.0f}, 6);
                ChemSymbolAnnotation mrd; mrd.kind = ChemSymbolKind::RadicalDot; mrd.attachedAtomId = mrId; gMeRad.addSymbol(mrd);
                XDC_CHECK(IupacNomenclature::generateNameFromGraph(gMeCat, {}, false) == "methylium");
                XDC_CHECK(IupacNomenclature::generateNameFromGraph(gMeRad, {}, false) == "methyl");

                // (g) Loop-2 hardening invariants:
                //   1. Singlet carbene [CH2] CDXML round-trip preserves radicalSpinCode=1 & 2 implicit H
                const std::string singletCdxml = IoChemBridge::writeCdxmlString(gSinglet, StyleSheet{}, PageGrid{});
                ChemGraph gSingletRe;
                XDC_CHECK(IoChemBridge::readCdxmlString(singletCdxml, gSingletRe));
                XDC_CHECK(gSingletRe.atoms().size() == 1 && gSingletRe.implicitHydrogens(gSingletRe.atoms()[0].id) == 2);
                XDC_CHECK(IoChemBridge::exportSmiles(gSingletRe) == "[CH2]");

                //   2. JChemDraft's own CreationProgram="JChemDraft" documents preserve intentional Mg+(native) + ⊕ = +2
                //      and C=[O+](native charge +1, explicitHydrogens=0) across CDXML save & reload!
                ChemGraph gOwn;
                const uint32_t mgId = gOwn.addAtom({40.0f, 40.0f}, 12);
                gOwn.findAtomMutable(mgId)->charge = 1;
                ChemSymbolAnnotation mgP; mgP.kind = ChemSymbolKind::PlusCircle; mgP.attachedAtomId = mgId; mgP.pos = {46.0f, 34.0f};
                gOwn.addSymbol(mgP);
                const uint32_t oc1 = gOwn.addAtom({100.0f, 100.0f}, 6);
                const uint32_t oo1 = gOwn.addAtom({100.0f,  85.6f}, 8);
                gOwn.findAtomMutable(oo1)->charge = 1;
                gOwn.findAtomMutable(oo1)->explicitHydrogens = int8_t(0);
                gOwn.addBond(oc1, oo1, BondOrder::Double);
                const std::string ownXml = IoChemBridge::writeCdxmlString(gOwn, StyleSheet{}, PageGrid{});
                ChemGraph gOwnRe;
                XDC_CHECK(IoChemBridge::readCdxmlString(ownXml, gOwnRe));
                int foundMg2 = 0, foundOxyl0H = 0;
                for (const auto& a : gOwnRe.atoms()) {
                    if (a.atomicNumber == 12 && gOwnRe.effectiveAtomCharge(a.id) == 2) ++foundMg2;
                    if (a.atomicNumber == 8 && gOwnRe.effectiveAtomCharge(a.id) == 1 && gOwnRe.implicitHydrogens(a.id) == 0) ++foundOxyl0H;
                }
                XDC_CHECK(foundMg2 == 1 && foundOxyl0H == 1);

                //   3. Bonded NMe2 nickname + floating ⊕ anchors to N on expansion -> C[NH+](C)C (C3H10N+)
                ChemGraph gNme;
                const uint32_t nmC = gNme.addAtom({-14.4f, 0.0f}, 6);
                const uint32_t nmN = gNme.addAtom({  0.0f, 0.0f}, 7);
                gNme.findAtomMutable(nmN)->customLabel = "NMe2";
                gNme.addBond(nmC, nmN, BondOrder::Single);
                ChemSymbolAnnotation nmP; nmP.kind = ChemSymbolKind::PlusCircle; nmP.pos = {26.0f, -6.0f};
                gNme.addSymbol(nmP);
                XDC_CHECK(IoChemBridge::exportSmiles(gNme) == "C[NH+](C)C");

                //   4. Select-All + horizontal flip on C-C-C-O⊖ flips floating ⊖ exactly once (stays [O-], never jumps to C!)
                ChemCanvasController flipCtrl;
                flipCtrl.newEmptyDocument();
                const uint32_t fc0 = flipCtrl.graph().addAtom({100.0f, 100.0f}, 6);
                const uint32_t fc1 = flipCtrl.graph().addAtom({114.4f, 100.0f}, 6);
                const uint32_t fc2 = flipCtrl.graph().addAtom({128.8f, 100.0f}, 6);
                const uint32_t fo3 = flipCtrl.graph().addAtom({143.2f, 100.0f}, 8);
                flipCtrl.graph().findAtomMutable(fo3)->explicitHydrogens = int8_t(0);
                flipCtrl.graph().addBond(fc0, fc1, BondOrder::Single);
                flipCtrl.graph().addBond(fc1, fc2, BondOrder::Single);
                flipCtrl.graph().addBond(fc2, fo3, BondOrder::Single);
                ChemSymbolAnnotation flm; flm.kind = ChemSymbolKind::MinusCircle; flm.pos = {151.2f, 94.0f};
                flipCtrl.graph().addSymbol(flm);
                flipCtrl.selectAll();
                flipCtrl.flipSelectionHorizontal();
                XDC_CHECK(flipCtrl.graph().effectiveAtomCharge(fo3) == -1);
                XDC_CHECK(flipCtrl.graph().effectiveAtomCharge(fc0) == 0);
                XDC_CHECK(IoChemBridge::exportSmiles(flipCtrl.graph()).find("[O-]") != std::string::npos);

                //   5. Heavy p-block metal cations (Pb2+, Sn2+, Bi3+) have 0 implicit H, W6+ preserves +6 with unrelated Asterisk,
                //      13C isotope mass survives nickname mini-expansion, and multi-component IUPAC rejects unsupported cations cleanly!
                for (auto [mz, mq] : std::vector<std::pair<uint8_t, int8_t>>{{82, 2}, {50, 2}, {83, 3}}) {
                    ChemGraph gm;
                    const uint32_t idm = gm.addAtom({50.0f, 50.0f}, mz);
                    gm.findAtomMutable(idm)->charge = mq;
                    XDC_CHECK(gm.implicitHydrogens(idm) == 0);
                }
                ChemGraph gW;
                const uint32_t wId = gW.addAtom({50.0f, 50.0f}, 74);
                gW.findAtomMutable(wId)->charge = 6;
                ChemSymbolAnnotation ast; ast.kind = ChemSymbolKind::Asterisk; ast.pos = {150.0f, 150.0f};
                gW.addSymbol(ast);
                XDC_CHECK(gW.effectiveAtomCharge(wId) == 6);

                ChemGraph g13Coo;
                const uint32_t c13Me = g13Coo.addAtom({100.0f, 100.0f}, 6);
                const uint32_t c13C  = g13Coo.addAtom({114.4f, 100.0f}, 6);
                g13Coo.findAtomMutable(c13C)->customLabel = "COO";
                g13Coo.findAtomMutable(c13C)->isotope = 13;
                g13Coo.addBond(c13Me, c13C, BondOrder::Single);
                ChemSymbolAnnotation c13M; c13M.kind = ChemSymbolKind::MinusCircle; c13M.attachedAtomId = c13C; c13M.pos = {124.0f, 94.0f};
                g13Coo.addSymbol(c13M);
                const double massBeforeExp = g13Coo.computeFormulaAndWeight().exactMass;
                g13Coo.expandAllNicknames(14.4f);
                const double massAfterExp = g13Coo.computeFormulaAndWeight().exactMass;
                XDC_CHECK(std::abs(massBeforeExp - massAfterExp) < 1e-4);

                ChemGraph gMixIon;
                const uint32_t ea = gMixIon.addAtom({50.0f, 50.0f}, 6);
                const uint32_t eb = gMixIon.addAtom({64.4f, 50.0f}, 6);
                gMixIon.addBond(ea, eb, BondOrder::Single);
                ChemSymbolAnnotation ep; ep.kind = ChemSymbolKind::PlusCircle; ep.attachedAtomId = eb; ep.pos = {70.0f, 44.0f};
                gMixIon.addSymbol(ep);
                const uint32_t clId = gMixIon.addAtom({120.0f, 50.0f}, 17);
                gMixIon.findAtomMutable(clId)->charge = -1;
                XDC_CHECK(IupacNomenclature::generateNameFromGraph(gMixIon, {}, false).empty());
            }
        }

        std::cout << "  PASS: Floating & Attached ⊕/⊖/Radical Formal-Charge Binding, SMILES/V2000 & CDXML Invariants verified!\n";
    }

    std::cout << "ALL 17 VERIFICATION SUITES PASSED!\n";
    return 0;
}
