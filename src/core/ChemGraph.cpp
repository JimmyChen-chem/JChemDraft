// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ChemGraph.hpp"
#include "Stoichiometry.hpp"
#include "StyleSheet.hpp"
#include "SpatialIndex.hpp"
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <map>
#include <queue>
#include <sstream>
#include <unordered_set>

namespace xdc {

uint64_t ChemGraph::nextMonotonicRevision() {
    static std::atomic<uint64_t> s_rev{10};
    return s_rev.fetch_add(1, std::memory_order_relaxed);
}

void ChemGraph::bumpRevision() {
    revision_ = nextMonotonicRevision();
}

bool isPointInsidePolygon(Vec2 pt, const std::vector<Vec2>& poly) {
    if (poly.size() < 3) return false;
    bool inside = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec2& pi = poly[i];
        const Vec2& pj = poly[j];
        bool intersect = ((pi.y > pt.y) != (pj.y > pt.y)) &&
                         (pt.x < (pj.x - pi.x) * (pt.y - pi.y) / ((pj.y - pi.y) + 1e-9f) + pi.x);
        if (intersect) inside = !inside;
    }
    return inside;
}

namespace {

bool isChemSymbolPrefixBeforeDigits(std::string_view plainSeg, size_t digitPos) {
    if (digitPos == 0) return false;
    char prev = plainSeg[digitPos - 1];
    if (prev == ')' || prev == ']') return true;
    auto isUpper = [](char c) { return c >= 'A' && c <= 'Z'; };
    auto isLower = [](char c) { return c >= 'a' && c <= 'z'; };
    if (!isUpper(prev) && !isLower(prev)) return false;

    // Extract contiguous ASCII letter token right before `digitPos`
    size_t tokStart = digitPos;
    while (tokStart > 0 && (isUpper(plainSeg[tokStart - 1]) || isLower(plainSeg[tokStart - 1]))) {
        --tokStart;
    }
    std::string_view tok = plainSeg.substr(tokStart, digitPos - tokStart);
    if (tok.empty()) return false;

    // Check trailing 2-letter chemical symbol/group (e.g. Cl, Br, Si, Pd, Li, Na, Mg, Fe, Cu, Zn, Ph, Me, Et, Pr, Bu, Ac, Cy, Cp, Py, Bn, Ts)
    if (tok.size() >= 2) {
        std::string_view tail2 = tok.substr(tok.size() - 2);
        static const std::unordered_set<std::string_view> kValid2 = {
            "He","Li","Be","Ne","Na","Mg","Al","Si","Cl","Ar","Ca","Sc","Ti","Cr","Mn","Fe","Co","Ni","Cu","Zn",
            "Ga","Ge","As","Se","Br","Kr","Rb","Sr","Zr","Nb","Mo","Ru","Rh","Pd","Ag","Cd","In","Sn","Sb","Te",
            "Xe","Cs","Ba","La","Ce","Sm","Eu","Gd","Yb","Hf","Ta","Re","Os","Ir","Pt","Au","Hg","Tl","Pb","Bi",
            "Me","Et","Pr","Bu","Ph","Ac","Bn","Bz","Ts","Tf","Ms","Cy","Cp","Py","Ad"
        };
        if (kValid2.count(tail2)) return true;
    }
    // Check trailing 3-letter ligand (e.g. bpy, cod, dba, dpp, OAc)
    if (tok.size() >= 3) {
        std::string_view tail3 = tok.substr(tok.size() - 3);
        if (tail3 == "bpy" || tail3 == "cod" || tail3 == "dba" || tail3 == "acac" || tail3 == "phen") return true;
    }
    // Check trailing 1-letter IUPAC element symbol (excludes 'R' / 'M' / 'X' generic labels unless part of CH2/NH2 etc.!)
    char lastCh = tok.back();
    static const std::string_view kValid1 = "HBCNOFPSKVYIWUD";
    return kValid1.find(lastCh) != std::string_view::npos;
}

void appendPlainSegmentRuns(std::string_view seg,
                            bool bold,
                            bool italic,
                            TextScriptMode script,
                            bool autoSub,
                            std::vector<ChemTextRun>& out) {
    if (seg.empty()) return;
    auto pushRun = [&](std::string_view s, TextScriptMode sc) {
        if (s.empty()) return;
        if (!out.empty() && out.back().bold == bold && out.back().italic == italic && out.back().script == sc) {
            out.back().utf8Text.append(s.data(), s.size());
        } else {
            out.push_back(ChemTextRun{std::string(s), bold, italic, sc});
        }
    };

    if (!autoSub || script != TextScriptMode::Normal) {
        pushRun(seg, script);
        return;
    }

    size_t n = seg.size();
    size_t i = 0;
    size_t plainStart = 0;
    while (i < n) {
        if (seg[i] >= '0' && seg[i] <= '9') {
            size_t dStart = i;
            while (i < n && seg[i] >= '0' && seg[i] <= '9') ++i;
            size_t dEnd = i;
            bool decimalAdjacent = (dStart > 0 && seg[dStart - 1] == '.') || (dEnd < n && seg[dEnd] == '.');
            if (!decimalAdjacent && isChemSymbolPrefixBeforeDigits(seg, dStart)) {
                pushRun(seg.substr(plainStart, dStart - plainStart), TextScriptMode::Normal);
                pushRun(seg.substr(dStart, dEnd - dStart), TextScriptMode::Subscript);
                plainStart = dEnd;
                continue;
            }
        } else {
            ++i;
        }
    }
    if (plainStart < n) {
        pushRun(seg.substr(plainStart), TextScriptMode::Normal);
    }
}

} // namespace

std::string stripChemMarkup(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '<') {
            size_t close = text.find('>', i + 1);
            if (close != std::string_view::npos && close - i <= 9) {
                std::string_view tag = text.substr(i, close - i + 1);
                if (tag == "<b>" || tag == "</b>" || tag == "<i>" || tag == "</i>" ||
                    tag == "<sub>" || tag == "</sub>" || tag == "<sup>" || tag == "</sup>" ||
                    tag == "<nosub>" || tag == "</nosub>") {
                    i = close + 1;
                    continue;
                }
            }
        }
        out.push_back(text[i++]);
    }
    return out;
}

std::vector<ChemTextRun> parseChemRichTextLine(std::string_view line,
                                               bool baseBold,
                                               bool baseItalic,
                                               TextScriptMode baseScript,
                                               bool autoFormulaSubscript) {
    std::vector<ChemTextRun> out;
    bool curBold = baseBold;
    bool curItalic = baseItalic;
    TextScriptMode curScript = baseScript;
    bool curNoSub = false;

    size_t segStart = 0;
    size_t i = 0;
    while (i < line.size()) {
        if (line[i] == '<') {
            size_t close = line.find('>', i + 1);
            if (close != std::string_view::npos && close - i <= 9) {
                std::string_view tag = line.substr(i, close - i + 1);
                bool recognized = true;
                bool nextBold = curBold;
                bool nextItalic = curItalic;
                TextScriptMode nextScript = curScript;
                bool nextNoSub = curNoSub;

                if (tag == "<b>") nextBold = true;
                else if (tag == "</b>") nextBold = baseBold;
                else if (tag == "<i>") nextItalic = true;
                else if (tag == "</i>") nextItalic = baseItalic;
                else if (tag == "<sub>") nextScript = TextScriptMode::Subscript;
                else if (tag == "</sub>") nextScript = baseScript;
                else if (tag == "<sup>") nextScript = TextScriptMode::Superscript;
                else if (tag == "</sup>") nextScript = baseScript;
                else if (tag == "<nosub>") nextNoSub = true;
                else if (tag == "</nosub>") nextNoSub = false;
                else recognized = false;

                if (recognized) {
                    appendPlainSegmentRuns(line.substr(segStart, i - segStart),
                                           curBold, curItalic, curScript,
                                           autoFormulaSubscript && !curNoSub, out);
                    curBold = nextBold;
                    curItalic = nextItalic;
                    curScript = nextScript;
                    curNoSub = nextNoSub;
                    i = close + 1;
                    segStart = i;
                    continue;
                }
            }
        }
        ++i;
    }
    if (segStart < line.size()) {
        appendPlainSegmentRuns(line.substr(segStart), curBold, curItalic, curScript,
                               autoFormulaSubscript && !curNoSub, out);
    }
    return out;
}

namespace {

void rdpRecursive(const std::vector<Vec2>& pts, size_t first, size_t last, float eps, std::vector<uint8_t>& keep) {
    if (last <= first + 1) return;
    float maxDist = -1.0f;
    size_t bestIdx = first;
    for (size_t i = first + 1; i < last; ++i) {
        float d = distPointToSegment(pts[i], pts[first], pts[last]);
        if (d > maxDist) {
            maxDist = d;
            bestIdx = i;
        }
    }
    if (maxDist > eps) {
        keep[bestIdx] = 1;
        rdpRecursive(pts, first, bestIdx, eps, keep);
        rdpRecursive(pts, bestIdx, last, eps, keep);
    }
}

float polygonSignedArea(const std::vector<Vec2>& poly) {
    float area = 0.0f;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        area += (poly[j].x * poly[i].y - poly[i].x * poly[j].y);
    }
    return 0.5f * area;
}

bool sameRingSet(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    if (a.size() != b.size()) return false;
    std::vector<uint32_t> sa = a, sb = b;
    std::sort(sa.begin(), sa.end());
    std::sort(sb.begin(), sb.end());
    return sa == sb;
}

double standardAtomicWeight(uint8_t z) {
    switch (z) {
        case 0:  return 0.0;
        case 1:  return 1.008;
        case 2:  return 4.0026;
        case 3:  return 6.94;
        case 4:  return 9.0122;
        case 5:  return 10.81;
        case 6:  return 12.011;
        case 7:  return 14.007;
        case 8:  return 15.999;
        case 9:  return 18.998;
        case 10: return 20.180;
        case 11: return 22.990;
        case 12: return 24.305;
        case 13: return 26.982;
        case 14: return 28.085;
        case 15: return 30.974;
        case 16: return 32.06;
        case 17: return 35.45;
        case 18: return 39.948;
        case 19: return 39.098;
        case 20: return 40.078;
        case 21: return 44.956;
        case 22: return 47.867;
        case 23: return 50.942;
        case 24: return 51.996;
        case 25: return 54.938;
        case 26: return 55.845;
        case 27: return 58.933;
        case 28: return 58.693;
        case 29: return 63.546;
        case 30: return 65.38;
        case 31: return 69.723;
        case 32: return 72.630;
        case 33: return 74.922;
        case 34: return 78.971;
        case 35: return 79.904;
        case 36: return 83.798;
        case 37: return 85.468;
        case 38: return 87.62;
        case 39: return 88.906;
        case 40: return 91.224;
        case 41: return 92.906;
        case 42: return 95.95;
        case 43: return 98.0;
        case 44: return 101.07;
        case 45: return 102.91;
        case 46: return 106.42;
        case 47: return 107.87;
        case 48: return 112.41;
        case 49: return 114.82;
        case 50: return 118.71;
        case 51: return 121.76;
        case 52: return 127.60;
        case 53: return 126.904;
        case 54: return 131.29;
        case 55: return 132.91;
        case 56: return 137.33;
        case 57: return 138.91;
        case 58: return 140.12;
        case 59: return 140.908;
        case 60: return 144.242;
        case 61: return 145.0;
        case 62: return 150.36;
        case 63: return 151.96;
        case 64: return 157.25;
        case 65: return 158.925;
        case 66: return 162.500;
        case 67: return 164.930;
        case 68: return 167.259;
        case 69: return 168.934;
        case 70: return 173.05;
        case 71: return 174.967;
        case 72: return 178.49;
        case 73: return 180.95;
        case 74: return 183.84;
        case 75: return 186.21;
        case 76: return 190.23;
        case 77: return 192.22;
        case 78: return 195.08;
        case 79: return 196.97;
        case 80: return 200.59;
        case 81: return 204.38;
        case 82: return 207.2;
        case 83: return 208.98;
        case 84: return 209.0;
        case 85: return 210.0;
        case 86: return 222.0;
        case 87: return 223.0;
        case 88: return 226.0;
        case 89: return 227.0;
        case 90: return 232.04;
        case 91: return 231.036;
        case 92: return 238.03;
        default: return 12.011;
    }
}

double monoisotopicExactMass(uint8_t z) {
    switch (z) {
        case 0:  return 0.0;
        case 1:  return 1.007825032;
        case 2:  return 4.002603254;
        case 3:  return 7.016003437;
        case 4:  return 9.01218307;
        case 5:  return 11.00930536;
        case 6:  return 12.000000000;
        case 7:  return 14.003074004;
        case 8:  return 15.994914620;
        case 9:  return 18.998403163;
        case 10: return 19.99244018;
        case 11: return 22.989769282;
        case 12: return 23.985041697;
        case 13: return 26.98153853;
        case 14: return 27.976926535;
        case 15: return 30.973761998;
        case 16: return 31.972071174;
        case 17: return 34.968852682;
        case 18: return 39.96238312;
        case 19: return 38.963706486;
        case 20: return 39.96259086;
        case 21: return 44.95590828;
        case 22: return 47.94794198;
        case 23: return 50.94395704;
        case 24: return 51.94050623;
        case 25: return 54.93804391;
        case 26: return 55.9349363;
        case 27: return 58.93319429;
        case 28: return 57.93534241;
        case 29: return 62.9295977;
        case 30: return 63.9291420;
        case 31: return 68.9255735;
        case 32: return 73.92117776;
        case 33: return 74.92159457;
        case 34: return 79.9165218;
        case 35: return 78.9183376;
        case 36: return 83.91149773;
        case 37: return 84.91178974;
        case 38: return 87.9056125;
        case 39: return 88.9058403;
        case 40: return 89.9046977;
        case 41: return 92.9063730;
        case 42: return 97.9054048;
        case 44: return 101.9043441;
        case 45: return 102.9054980;
        case 46: return 105.9034804;
        case 47: return 106.9050916;
        case 48: return 113.9033650;
        case 49: return 114.9038788;
        case 50: return 119.9022016;
        case 51: return 120.9038120;
        case 52: return 129.9062228;
        case 53: return 126.9044719;
        case 54: return 131.9041551;
        case 55: return 132.90545196;
        case 56: return 137.9052470;
        case 57: return 138.9063563;
        case 58: return 139.9054431;
        case 62: return 151.9197397;
        case 63: return 152.9212380;
        case 64: return 157.9241123;
        case 70: return 173.9388664;
        case 72: return 179.9465570;
        case 73: return 180.9479958;
        case 74: return 183.9509309;
        case 75: return 186.9557501;
        case 76: return 191.9614770;
        case 77: return 192.9629216;
        case 78: return 194.9647917;
        case 79: return 196.9665687;
        case 80: return 201.9706434;
        case 81: return 204.9744278;
        case 82: return 207.9766525;
        case 83: return 208.9803991;
        case 90: return 232.0380558;
        case 92: return 238.0507884;
        default: return standardAtomicWeight(z);
    }
}

double nuclideExactMass(uint8_t z, uint8_t isotope) {
    if (isotope == 0) return monoisotopicExactMass(z);
    switch ((int(z) << 8) | int(isotope)) {
        case (1 << 8) | 1:  return 1.007825032;
        case (1 << 8) | 2:  return 2.014101778;
        case (1 << 8) | 3:  return 3.016049278;
        case (5 << 8) | 10: return 10.01293695;
        case (5 << 8) | 11: return 11.00930536;
        case (6 << 8) | 12: return 12.000000000;
        case (6 << 8) | 13: return 13.003354835;
        case (6 << 8) | 14: return 14.003241988;
        case (7 << 8) | 14: return 14.003074004;
        case (7 << 8) | 15: return 15.000108898;
        case (8 << 8) | 16: return 15.994914620;
        case (8 << 8) | 17: return 16.999131757;
        case (8 << 8) | 18: return 17.999159613;
        case (9 << 8) | 18: return 18.0009376;
        case (9 << 8) | 19: return 18.998403163;
        case (14 << 8) | 28: return 27.976926535;
        case (14 << 8) | 29: return 28.976494665;
        case (15 << 8) | 31: return 30.973761998;
        case (16 << 8) | 32: return 31.972071174;
        case (16 << 8) | 34: return 33.96786700;
        case (17 << 8) | 35: return 34.968852682;
        case (17 << 8) | 37: return 36.965902602;
        case (35 << 8) | 79: return 78.9183376;
        case (35 << 8) | 81: return 80.9162897;
        default: {
            double base = monoisotopicExactMass(z);
            int nominal = static_cast<int>(std::round(base));
            return base + double(int(isotope) - nominal) * 1.003355;
        }
    }
}

bool lookupNicknameComposition(const std::string& rawLbl, std::map<uint8_t, int>& outElemCounts) {
    outElemCounts.clear();
    std::string lbl = stripChemMarkup(rawLbl);
    if (lbl == "OH" || lbl == "HO")      { outElemCounts = {{8, 1}, {1, 1}}; return true; }
    if (lbl == "NH2" || lbl == "H2N")    { outElemCounts = {{7, 1}, {1, 2}}; return true; }
    if (lbl == "SH" || lbl == "HS")      { outElemCounts = {{16, 1}, {1, 1}}; return true; }
    if (lbl == "B(OH)2" || lbl == "(HO)2B") { outElemCounts = {{5, 1}, {8, 2}, {1, 2}}; return true; }
    if (lbl == "Bpin" || lbl == "pinB")  { outElemCounts = {{5, 1}, {8, 2}, {6, 6}, {1, 12}}; return true; }
    if (lbl == "Me" || lbl == "CH3" || lbl == "H3C") { outElemCounts = {{6, 1}, {1, 3}}; return true; }
    if (lbl == "Et" || lbl == "C2H5" || lbl == "H5C2") { outElemCounts = {{6, 2}, {1, 5}}; return true; }
    if (lbl == "Pr" || lbl == "nPr" || lbl == "iPr") { outElemCounts = {{6, 3}, {1, 7}}; return true; }
    if (lbl == "Bu" || lbl == "nBu" || lbl == "iBu" || lbl == "sBu" || lbl == "tBu") { outElemCounts = {{6, 4}, {1, 9}}; return true; }
    if (lbl == "Ph" || lbl == "C6H5")    { outElemCounts = {{6, 6}, {1, 5}}; return true; }
    if (lbl == "Bn")                     { outElemCounts = {{6, 7}, {1, 7}}; return true; }
    if (lbl == "Ac")                     { outElemCounts = {{6, 2}, {1, 3}, {8, 1}}; return true; }
    if (lbl == "Piv")                    { outElemCounts = {{6, 5}, {1, 9}, {8, 1}}; return true; }
    if (lbl == "Bz")                     { outElemCounts = {{6, 7}, {1, 5}, {8, 1}}; return true; }
    if (lbl == "PMB")                    { outElemCounts = {{6, 8}, {1, 9}, {8, 1}}; return true; }
    if (lbl == "MOM")                    { outElemCounts = {{6, 2}, {1, 5}, {8, 1}}; return true; }
    if (lbl == "Boc")                    { outElemCounts = {{6, 5}, {1, 9}, {8, 2}}; return true; }
    if (lbl == "Cbz")                    { outElemCounts = {{6, 8}, {1, 7}, {8, 2}}; return true; }
    if (lbl == "Fmoc")                   { outElemCounts = {{6, 15}, {1, 11}, {8, 2}}; return true; }
    if (lbl == "Ts")                     { outElemCounts = {{6, 7}, {1, 7}, {16, 1}, {8, 2}}; return true; }
    if (lbl == "Ms")                     { outElemCounts = {{6, 1}, {1, 3}, {16, 1}, {8, 2}}; return true; }
    if (lbl == "Tf")                     { outElemCounts = {{6, 1}, {9, 3}, {16, 1}, {8, 2}}; return true; }
    if (lbl == "CF3" || lbl == "F3C")    { outElemCounts = {{6, 1}, {9, 3}}; return true; }
    if (lbl == "CCl3" || lbl == "Cl3C")  { outElemCounts = {{6, 1}, {17, 3}}; return true; }
    if (lbl == "CH2OH" || lbl == "HOCH2"){ outElemCounts = {{6, 1}, {1, 3}, {8, 1}}; return true; }
    if (lbl == "OMe" || lbl == "MeO")    { outElemCounts = {{6, 1}, {1, 3}, {8, 1}}; return true; }
    if (lbl == "OEt" || lbl == "EtO")    { outElemCounts = {{6, 2}, {1, 5}, {8, 1}}; return true; }
    if (lbl == "OiPr" || lbl == "iPrO")  { outElemCounts = {{6, 3}, {1, 7}, {8, 1}}; return true; }
    if (lbl == "OtBu" || lbl == "tBuO")  { outElemCounts = {{6, 4}, {1, 9}, {8, 1}}; return true; }
    if (lbl == "OBn" || lbl == "BnO")    { outElemCounts = {{6, 7}, {1, 7}, {8, 1}}; return true; }
    if (lbl == "OBz" || lbl == "BzO")    { outElemCounts = {{6, 7}, {1, 5}, {8, 2}}; return true; }
    if (lbl == "OAc" || lbl == "AcO")    { outElemCounts = {{6, 2}, {1, 3}, {8, 2}}; return true; }
    if (lbl == "OTf" || lbl == "TfO")    { outElemCounts = {{6, 1}, {9, 3}, {16, 1}, {8, 3}}; return true; }
    if (lbl == "OTs" || lbl == "TsO")    { outElemCounts = {{6, 7}, {1, 7}, {16, 1}, {8, 3}}; return true; }
    if (lbl == "OMs" || lbl == "MsO")    { outElemCounts = {{6, 1}, {1, 3}, {16, 1}, {8, 3}}; return true; }
    if (lbl == "OPMB" || lbl == "PMBO")  { outElemCounts = {{6, 8}, {1, 9}, {8, 2}}; return true; }
    if (lbl == "OMOM" || lbl == "MOMO")  { outElemCounts = {{6, 2}, {1, 5}, {8, 2}}; return true; }
    if (lbl == "CO2Me" || lbl == "COOMe" || lbl == "MeO2C" || lbl == "MeOOC") { outElemCounts = {{6, 2}, {1, 3}, {8, 2}}; return true; }
    if (lbl == "CO2Et" || lbl == "COOEt" || lbl == "EtO2C" || lbl == "EtOOC") { outElemCounts = {{6, 3}, {1, 5}, {8, 2}}; return true; }
    if (lbl == "COOH" || lbl == "CO2H" || lbl == "HOOC" || lbl == "HO2C") { outElemCounts = {{6, 1}, {1, 1}, {8, 2}}; return true; }
    if (lbl == "COO" || lbl == "OOC" || lbl == "CO2" || lbl == "O2C")    { outElemCounts = {{6, 1}, {8, 2}}; return true; }
    if (lbl == "CONH2" || lbl == "H2NOC"){ outElemCounts = {{6, 1}, {1, 2}, {7, 1}, {8, 1}}; return true; }
    if (lbl == "CHO" || lbl == "OHC")    { outElemCounts = {{6, 1}, {1, 1}, {8, 1}}; return true; }
    if (lbl == "CN" || lbl == "NC")      { outElemCounts = {{6, 1}, {7, 1}}; return true; }
    if (lbl == "NO2" || lbl == "O2N")    { outElemCounts = {{7, 1}, {8, 2}}; return true; }
    if (lbl == "N3")                     { outElemCounts = {{7, 3}}; return true; }
    if (lbl == "NMe2" || lbl == "Me2N")  { outElemCounts = {{7, 1}, {6, 2}, {1, 6}}; return true; }
    if (lbl == "NHAc" || lbl == "AcHN")  { outElemCounts = {{7, 1}, {6, 2}, {1, 4}, {8, 1}}; return true; }
    if (lbl == "NHTs" || lbl == "TsHN")  { outElemCounts = {{7, 1}, {6, 7}, {1, 8}, {16, 1}, {8, 2}}; return true; }
    if (lbl == "NHCbz" || lbl == "CbzHN"){ outElemCounts = {{7, 1}, {6, 8}, {1, 8}, {8, 2}}; return true; }
    if (lbl == "NHFmoc" || lbl == "FmocHN") { outElemCounts = {{7, 1}, {6, 15}, {1, 12}, {8, 2}}; return true; }
    if (lbl == "NHBoc" || lbl == "BocHN"){ outElemCounts = {{6, 5}, {1, 10}, {7, 1}, {8, 2}}; return true; }
    if (lbl == "SMe" || lbl == "MeS")    { outElemCounts = {{16, 1}, {6, 1}, {1, 3}}; return true; }
    if (lbl == "SPh" || lbl == "PhS")    { outElemCounts = {{16, 1}, {6, 6}, {1, 5}}; return true; }
    if (lbl == "SO2Me" || lbl == "MeO2S"){ outElemCounts = {{16, 1}, {8, 2}, {6, 1}, {1, 3}}; return true; }
    if (lbl == "SO3H" || lbl == "HO3S")  { outElemCounts = {{16, 1}, {8, 3}, {1, 1}}; return true; }
    if (lbl == "SO3" || lbl == "O3S")    { outElemCounts = {{16, 1}, {8, 3}}; return true; }
    if (lbl == "OTBS" || lbl == "TBSO" || lbl == "OTBDMS" || lbl == "TBDMSO")  { outElemCounts = {{6, 6}, {1, 15}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "OTBDPS" || lbl == "TBDPSO") { outElemCounts = {{6, 16}, {1, 19}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "OTES" || lbl == "TESO")     { outElemCounts = {{6, 6}, {1, 15}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "OTMS" || lbl == "TMSO")  { outElemCounts = {{6, 3}, {1, 9}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "OTIPS" || lbl == "TIPSO"){ outElemCounts = {{6, 9}, {1, 21}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "TBS" || lbl == "TBDMS")  { outElemCounts = {{6, 6}, {1, 15}, {14, 1}}; return true; }
    if (lbl == "TBDPS")                  { outElemCounts = {{6, 16}, {1, 19}, {14, 1}}; return true; }
    if (lbl == "TIPS")                   { outElemCounts = {{6, 9}, {1, 21}, {14, 1}}; return true; }
    if (lbl == "TES")                    { outElemCounts = {{6, 6}, {1, 15}, {14, 1}}; return true; }
    if (lbl == "THP")                    { outElemCounts = {{6, 5}, {1, 9}, {8, 1}}; return true; }
    if (lbl == "SEM")                    { outElemCounts = {{6, 6}, {1, 15}, {8, 1}, {14, 1}}; return true; }
    if (lbl == "MEM")                    { outElemCounts = {{6, 4}, {1, 9}, {8, 2}}; return true; }
    if (lbl == "Tr" || lbl == "Trt")     { outElemCounts = {{6, 19}, {1, 15}}; return true; }
    if (lbl == "Cy")                     { outElemCounts = {{6, 6}, {1, 11}}; return true; }
    if (lbl == "TMS" || lbl == "SiMe3" || lbl == "Me3Si") { outElemCounts = {{6, 3}, {1, 9}, {14, 1}}; return true; }
    if (lbl == "SiEt3" || lbl == "Et3Si"){ outElemCounts = {{6, 6}, {1, 15}, {14, 1}}; return true; }
    if (lbl == "SnBu3" || lbl == "Bu3Sn"){ outElemCounts = {{50, 1}, {6, 12}, {1, 27}}; return true; }
    if (lbl == "PPh2" || lbl == "Ph2P")  { outElemCounts = {{15, 1}, {6, 12}, {1, 10}}; return true; }
    if (lbl == "PO(OEt)2" || lbl == "(EtO)2OP") { outElemCounts = {{15, 1}, {8, 3}, {6, 4}, {1, 10}}; return true; }
    if (lbl == "MgBr" || lbl == "BrMg")  { outElemCounts = {{12, 1}, {35, 1}}; return true; }
    if (lbl == "ZnBr" || lbl == "BrZn")  { outElemCounts = {{30, 1}, {35, 1}}; return true; }
    return false;
}

} // namespace

std::vector<Vec2> simplifyPolylineRDP(const std::vector<Vec2>& rawPts, float epsilonPt) {
    if (rawPts.size() <= 2) return rawPts;
    std::vector<uint8_t> keep(rawPts.size(), 0);
    keep.front() = 1;
    keep.back() = 1;
    rdpRecursive(rawPts, 0, rawPts.size() - 1, epsilonPt, keep);
    std::vector<Vec2> out;
    for (size_t i = 0; i < rawPts.size(); ++i) {
        if (keep[i]) out.push_back(rawPts[i]);
    }
    return out;
}

bool pointInPolygon(const std::vector<Vec2>& poly, Vec2 p) {
    bool inside = false;
    const size_t n = poly.size();
    if (n < 3) return false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2& a = poly[i];
        const Vec2& b = poly[j];
        if (((a.y > p.y) != (b.y > p.y)) && (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y + 1e-12f) + a.x)) inside = !inside;
    }
    return inside;
}

std::vector<Vec2> penCurveFillOutline(const PenCurve& curve) {
    PenCurve closedCv = curve;
    closedCv.closed = true;
    std::vector<Vec2> poly = samplePenCurvePolyline(closedCv, 16);
    // Remove near-coincident neighbors and the repeated closing vertex from the sampled outline.
    std::vector<Vec2> out;
    out.reserve(poly.size());
    for (const Vec2& p : poly) {
        if (!out.empty() && (p - out.back()).length() < 0.05f) continue;
        out.push_back(p);
    }
    while (out.size() > 2 && (out.front() - out.back()).length() < 0.05f) out.pop_back();
    return out;
}

std::vector<ShadeLayer> buildShadedFillLayers(const std::vector<Vec2>& outline, ColorRGBA base, FillStyle style, int layers) {
    std::vector<ShadeLayer> out;
    if (outline.size() < 3 || (style != FillStyle::Shaded && style != FillStyle::Faded)) return out;
    layers = std::clamp(layers, 4, 64);

    float minX = outline[0].x, maxX = outline[0].x, minY = outline[0].y, maxY = outline[0].y;
    Vec2 centroid{0.0f, 0.0f};
    for (const Vec2& p : outline) {
        minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
        centroid = centroid + p;
    }
    centroid = centroid * (1.0f / float(outline.size()));
    Vec2 focal = centroid;
    if (style == FillStyle::Shaded) {
        // Place the highlight toward the upper-left, falling back toward the centroid when it falls outside.
        Vec2 hl{minX + (maxX - minX) * 0.36f, minY + (maxY - minY) * 0.32f};
        focal = pointInPolygon(outline, hl) ? hl : (centroid * 0.5f + hl * 0.5f);
        if (!pointInPolygon(outline, focal)) focal = centroid;
    }

    // Limit the blend strength for dark inks so their highlights and shadows remain distinct.
    const float lum = 0.2126f * base.r + 0.7152f * base.g + 0.0722f * base.b;
    const float maxStrength = (lum < 0.25f) ? 0.55f : 1.0f;
    auto mixWhite = [&](float s) {
        s = std::clamp(s, 0.0f, 1.0f) * maxStrength;
        return ColorRGBA{1.0f + (base.r - 1.0f) * s, 1.0f + (base.g - 1.0f) * s, 1.0f + (base.b - 1.0f) * s, 1.0f};
    };
    // Circular iso-lines (a true radial gradient) clipped to the outline: scaling the outline itself left visible
    // creases running from the focal point to every corner.
    float maxR = 0.0f;
    for (const Vec2& p : outline) maxR = std::max(maxR, (p - focal).length());
    if (maxR < 0.5f) return out;
    // Sutherland-Hodgman: clip the (possibly concave) outline against a convex disk polygon
    auto clipToDisk = [&](float radius) {
        constexpr int kSeg = 56;
        std::vector<Vec2> poly = outline;
        for (int e = 0; e < kSeg && !poly.empty(); ++e) {
            const float a0 = 6.2831853f * float(e) / float(kSeg), a1 = 6.2831853f * float(e + 1) / float(kSeg);
            const Vec2 c0 = focal + Vec2{std::cos(a0), std::sin(a0)} * radius;
            const Vec2 c1 = focal + Vec2{std::cos(a1), std::sin(a1)} * radius;
            const Vec2 ed = c1 - c0;
            auto side = [&](Vec2 q) { return ed.x * (q.y - c0.y) - ed.y * (q.x - c0.x); }; // >= 0: inside (CCW)
            std::vector<Vec2> next;
            next.reserve(poly.size() + 4);
            for (size_t i = 0; i < poly.size(); ++i) {
                const Vec2 P = poly[i], Q = poly[(i + 1) % poly.size()];
                const float sp = side(P), sq = side(Q);
                if (sp >= 0.0f) next.push_back(P);
                if ((sp >= 0.0f) != (sq >= 0.0f)) {
                    const float tt = sp / (sp - sq);
                    next.push_back(P + (Q - P) * tt);
                }
            }
            poly.swap(next);
        }
        return poly;
    };
    out.reserve(size_t(layers));
    for (int k = 0; k < layers; ++k) {
        // t: 1 at the rim -> ~0 at the focal point
        const float t = 1.0f - float(k) / float(layers);
        float strength;
        if (style == FillStyle::Shaded) strength = std::pow(t, 1.35f);
        else strength = std::pow(t, 2.4f);
        ShadeLayer L;
        L.color = mixWhite(strength);
        L.poly = (k == 0) ? outline : clipToDisk(maxR * t);
        if (L.poly.size() >= 3) out.push_back(std::move(L));
    }
    return out;
}

std::vector<Vec2> samplePenCurvePolyline(const PenCurve& curve, int subdivisionsPerSpan) {
    std::vector<Vec2> out;
    const auto& pts = curve.anchors;
    if (pts.size() < 2) return pts;

    if (!curve.smoothSpline || pts.size() == 2) {
        out = pts;
        if (curve.closed && pts.size() >= 3) out.push_back(pts.front());
        return out;
    }

    const size_t n = pts.size();
    const size_t spans = curve.closed ? n : (n - 1);
    const int minSteps = std::max(8, subdivisionsPerSpan);
    out.reserve(spans * size_t(minSteps) + 1);

    auto getPt = [&](int idx) -> Vec2 {
        if (curve.closed) {
            int wrapped = ((idx % int(n)) + int(n)) % int(n);
            return pts[size_t(wrapped)];
        }
        if (idx < 0) return pts[0] * 2.0f - pts[1];
        if (idx >= int(n)) return pts[n - 1] * 2.0f - pts[n - 2];
        return pts[size_t(idx)];
    };

    out.push_back(pts[0]);
    for (size_t s = 0; s < spans; ++s) {
        Vec2 p0 = getPt(int(s) - 1);
        Vec2 p1 = getPt(int(s));
        Vec2 p2 = getPt(int(s) + 1);
        Vec2 p3 = getPt(int(s) + 2);
        float spanEst = distance(p1, p2) + 0.2f * (distance(p0, p1) + distance(p2, p3));
        int spanSteps = std::clamp(int(std::ceil(spanEst / 1.2f)), minSteps, 256);
        for (int k = 1; k <= spanSteps; ++k) {
            float t = float(k) / float(spanSteps);
            out.push_back(evalCatmullRom(p0, p1, p2, p3, t));
        }
    }
    return out;
}

std::vector<Vec2> trimPolylineForArrowTips(const std::vector<Vec2>& poly,
                                           float trimStartLenPt,
                                           float trimEndLenPt,
                                           Vec2* outStartOutwardDir,
                                           Vec2* outEndOutwardDir) {
    if (poly.size() < 2) return poly;

    std::vector<float> cumLen(poly.size(), 0.0f);
    for (size_t i = 1; i < poly.size(); ++i) {
        cumLen[i] = cumLen[i - 1] + distance(poly[i - 1], poly[i]);
    }
    float totalLen = cumLen.back();
    if (totalLen < 1e-4f) return poly;

    auto sampleAtArc = [&](float s) -> Vec2 {
        s = std::clamp(s, 0.0f, totalLen);
        auto it = std::lower_bound(cumLen.begin(), cumLen.end(), s);
        if (it == cumLen.begin()) return poly.front();
        if (it == cumLen.end()) return poly.back();
        size_t idx = size_t(it - cumLen.begin());
        float l0 = cumLen[idx - 1], l1 = cumLen[idx];
        float t = (l1 > l0 + 1e-6f) ? ((s - l0) / (l1 - l0)) : 0.0f;
        return poly[idx - 1] + (poly[idx] - poly[idx - 1]) * t;
    };

    float dirS0 = std::min(std::max(0.0f, trimStartLenPt), totalLen * 0.46f);
    float dirS1 = std::max(std::min(totalLen, totalLen - trimEndLenPt), totalLen * 0.54f);
    if (outStartOutwardDir) {
        Vec2 ref = sampleAtArc(std::min(totalLen, std::max(dirS0, 2.5f)));
        *outStartOutwardDir = (poly.front() - ref).normalized();
    }
    if (outEndOutwardDir) {
        Vec2 ref = sampleAtArc(std::max(0.0f, std::min(dirS1, totalLen - 2.5f)));
        *outEndOutwardDir = (poly.back() - ref).normalized();
    }

    if (trimStartLenPt <= 1e-4f && trimEndLenPt <= 1e-4f) return poly;
    if (trimStartLenPt + trimEndLenPt >= totalLen - 0.15f) return {};

    float s0 = std::max(0.0f, trimStartLenPt);
    float s1 = std::min(totalLen, totalLen - trimEndLenPt);

    std::vector<Vec2> trimmed;
    trimmed.push_back(sampleAtArc(s0));
    for (size_t i = 1; i + 1 < poly.size(); ++i) {
        if (cumLen[i] > s0 + 1e-3f && cumLen[i] < s1 - 1e-3f) {
            trimmed.push_back(poly[i]);
        }
    }
    trimmed.push_back(sampleAtArc(s1));
    return trimmed;
}

DashedCurvePieces computeArcLengthPatternPieces(const std::vector<Vec2>& poly,
                                                bool closedLoop,
                                                StrokePattern pattern,
                                                float lineWidthPt) {
    DashedCurvePieces res;
    if (poly.size() < 2) return res;

    std::vector<Vec2> pts;
    pts.reserve(poly.size() + 1);
    for (const Vec2& p : poly) {
        if (pts.empty() || distance(pts.back(), p) > 1e-5f) {
            pts.push_back(p);
        }
    }
    if (closedLoop && pts.size() >= 3 && distance(pts.front(), pts.back()) > 1e-4f) {
        pts.push_back(pts.front());
    }
    if (pts.size() < 2) return res;

    std::vector<double> cum(pts.size(), 0.0);
    for (size_t i = 1; i < pts.size(); ++i) {
        cum[i] = cum[i - 1] + double(distance(pts[i - 1], pts[i]));
    }
    const double totalLen = cum.back();
    if (totalLen < 1e-4) return res;

    auto sampleAt = [&](double s) -> Vec2 {
        s = std::clamp(s, 0.0, totalLen);
        auto it = std::lower_bound(cum.begin(), cum.end(), s);
        if (it == cum.begin()) return pts.front();
        if (it == cum.end()) return pts.back();
        size_t idx = size_t(it - cum.begin());
        double l0 = cum[idx - 1], l1 = cum[idx];
        float t = (l1 > l0 + 1e-9) ? float((s - l0) / (l1 - l0)) : 0.0f;
        return pts[idx - 1] + (pts[idx] - pts[idx - 1]) * t;
    };

    auto extractSubPolyline = [&](double s0, double s1) -> std::vector<Vec2> {
        s0 = std::clamp(s0, 0.0, totalLen);
        s1 = std::clamp(s1, 0.0, totalLen);
        if (s1 <= s0 + 1e-4) return {};
        std::vector<Vec2> sub;
        sub.push_back(sampleAt(s0));
        auto itStart = std::upper_bound(cum.begin(), cum.end(), s0 + 1e-4);
        for (auto it = itStart; it != cum.end(); ++it) {
            if (*it >= s1 - 1e-4) break;
            size_t idx = size_t(it - cum.begin());
            if (idx > 0 && idx + 1 < pts.size()) {
                sub.push_back(pts[idx]);
            }
        }
        sub.push_back(sampleAt(s1));
        return sub;
    };

    const double lw = std::max(0.2, double(lineWidthPt));
    if (pattern == StrokePattern::Dashed) {
        const double duty = 0.54;
        const double pitchNom = std::max(4.0, lw * 6.0);
        const double gapNom = pitchNom * (1.0 - duty);

        if (closedLoop) {
            int nCycles = std::max(1, int(std::llround(totalLen / pitchNom)));
            double pitchEff = totalLen / double(nCycles);
            double dashEff = pitchEff * duty;
            res.dashes.reserve(size_t(nCycles));
            for (int k = 0; k < nCycles; ++k) {
                auto sub = extractSubPolyline(double(k) * pitchEff, double(k) * pitchEff + dashEff);
                if (sub.size() >= 2) res.dashes.push_back(std::move(sub));
            }
        } else {
            if (totalLen <= pitchNom * 0.85) {
                res.dashes.push_back(pts);
            } else {
                int nDashes = std::max(2, int(std::llround((totalLen + gapNom) / pitchNom)));
                double pitchEff = totalLen / (double(nDashes - 1) + duty);
                double dashEff = pitchEff * duty;
                res.dashes.reserve(size_t(nDashes));
                for (int k = 0; k < nDashes; ++k) {
                    double s0 = double(k) * pitchEff;
                    double s1 = (k + 1 == nDashes) ? totalLen : (s0 + dashEff);
                    auto sub = extractSubPolyline(s0, s1);
                    if (sub.size() >= 2) res.dashes.push_back(std::move(sub));
                }
            }
        }
    } else if (pattern == StrokePattern::Dotted) {
        const double stepNom = std::max(2.2, lw * 3.4);
        if (closedLoop) {
            int nDots = std::max(3, int(std::llround(totalLen / stepNom)));
            double stepEff = totalLen / double(nDots);
            res.dots.reserve(size_t(nDots));
            for (int k = 0; k < nDots; ++k) {
                res.dots.push_back(sampleAt(double(k) * stepEff));
            }
        } else {
            if (totalLen < stepNom * 0.65) {
                res.dots.push_back(sampleAt(totalLen * 0.5));
            } else {
                int nIntervals = std::max(1, int(std::llround(totalLen / stepNom)));
                double stepEff = totalLen / double(nIntervals);
                res.dots.reserve(size_t(nIntervals + 1));
                for (int k = 0; k <= nIntervals; ++k) {
                    res.dots.push_back(sampleAt(double(k) * stepEff));
                }
            }
        }
    }
    return res;
}

BracketMetrics computeBracketMetrics(const BracketAnnotation& br) {
    BracketMetrics m;
    m.x0 = std::min(br.rect.minX, br.rect.maxX);
    m.x1 = std::max(br.rect.minX, br.rect.maxX);
    m.y0 = std::min(br.rect.minY, br.rect.maxY);
    m.y1 = std::max(br.rect.minY, br.rect.maxY);
    m.ym = 0.5f * (m.y0 + m.y1);
    float w = std::max(1.0f, m.x1 - m.x0);
    float h = std::max(1.0f, m.y1 - m.y0);
    m.squareLipPt = std::clamp(std::min(h * 0.12f, w * 0.35f), 2.5f, 8.5f);
    m.roundBowPt = std::clamp(std::min(h * 0.14f, w * 0.28f), 2.2f, 10.5f);
    m.curlHalfDepthPt = std::clamp(std::min(h * 0.075f, w * 0.22f), 2.0f, 7.0f);
    m.curlCornerRadiusPt = std::min(m.curlHalfDepthPt * 1.18f, h * 0.23f);
    return m;
}

BracketContours buildBracketContours(const BracketAnnotation& br, int curveSegments) {
    BracketContours out;
    const BracketMetrics m = computeBracketMetrics(br);
    const int segs = std::clamp(curveSegments, 4, 48);

    auto appendQuad = [](std::vector<Vec2>& poly, Vec2 q0, Vec2 qc, Vec2 q2, int nSegs) {
        if (poly.empty() || distance(poly.back(), q0) > 1e-4f) {
            poly.push_back(q0);
        }
        for (int i = 1; i <= nSegs; ++i) {
            float t = float(i) / float(nSegs);
            float u = 1.0f - t;
            Vec2 pt = q0 * (u * u) + qc * (2.0f * u * t) + q2 * (t * t);
            poly.push_back(pt);
        }
    };

    if (br.style == BracketStyle::Round) {
        const float bow = m.roundBowPt;
        appendQuad(out.leftPoly,  {m.x0 + bow, m.y0}, {m.x0 - bow, m.ym}, {m.x0 + bow, m.y1}, segs * 2);
        appendQuad(out.rightPoly, {m.x1 - bow, m.y0}, {m.x1 + bow, m.ym}, {m.x1 - bow, m.y1}, segs * 2);
    } else if (br.style == BracketStyle::Curly) {
        const float d = m.curlHalfDepthPt;
        const float r = m.curlCornerRadiusPt;
        const float xL = m.x0 + d;
        const float xR = m.x1 - d;

        // The left brace uses quadratic segments tangent to the vertical stems (reference geometry: xU.java, lines 98–104).
        appendQuad(out.leftPoly, {xL + d, m.y0}, {xL, m.y0}, {xL, m.y0 + r}, segs);
        if (m.ym - r > m.y0 + r + 1e-3f) out.leftPoly.push_back({xL, m.ym - r});
        appendQuad(out.leftPoly, {xL, m.ym - r}, {xL, m.ym}, {xL - d, m.ym}, segs);
        appendQuad(out.leftPoly, {xL - d, m.ym}, {xL, m.ym}, {xL, m.ym + r}, segs);
        if (m.y1 - r > m.ym + r + 1e-3f) out.leftPoly.push_back({xL, m.y1 - r});
        appendQuad(out.leftPoly, {xL, m.y1 - r}, {xL, m.y1}, {xL + d, m.y1}, segs);

        // Right curly brace }
        appendQuad(out.rightPoly, {xR - d, m.y0}, {xR, m.y0}, {xR, m.y0 + r}, segs);
        if (m.ym - r > m.y0 + r + 1e-3f) out.rightPoly.push_back({xR, m.ym - r});
        appendQuad(out.rightPoly, {xR, m.ym - r}, {xR, m.ym}, {xR + d, m.ym}, segs);
        appendQuad(out.rightPoly, {xR + d, m.ym}, {xR, m.ym}, {xR, m.ym + r}, segs);
        if (m.y1 - r > m.ym + r + 1e-3f) out.rightPoly.push_back({xR, m.y1 - r});
        appendQuad(out.rightPoly, {xR, m.y1 - r}, {xR, m.y1}, {xR - d, m.y1}, segs);
    } else {
        // Default BracketStyle::Square [ ]
        const float lip = m.squareLipPt;
        out.leftPoly = {
            {m.x0 + lip, m.y0},
            {m.x0, m.y0},
            {m.x0, m.y1},
            {m.x0 + lip, m.y1}
        };
        out.rightPoly = {
            {m.x1 - lip, m.y0},
            {m.x1, m.y0},
            {m.x1, m.y1},
            {m.x1 - lip, m.y1}
        };
    }
    return out;
}

void ChemGraph::clear() {
    atoms_.clear();
    bonds_.clear();
    arrows_.clear();
    curves_.clear();
    boxes_.clear();
    brackets_.clear();
    symbols_.clear();
    captions_.clear();
    ringFills_.clear();
    orbitals_.clear();
    tlcPlates_.clear();
    stoichiometryTables_.clear();
    images_.clear();
    atomIndexById_.clear();
    bondIndexById_.clear();
    arrowIndexById_.clear();
    curveIndexById_.clear();
    boxIndexById_.clear();
    bracketIndexById_.clear();
    symbolIndexById_.clear();
    captionIndexById_.clear();
    ringFillIndexById_.clear();
    orbitalIndexById_.clear();
    tlcPlateIndexById_.clear();
    stoichiometryTableIndexById_.clear();
    imageIndexById_.clear();
    adjBonds_.clear();
    nextId_ = 1;
    bumpRevision();
}

void ChemGraph::reserve(size_t numAtoms, size_t numBonds) {
    atoms_.reserve(numAtoms);
    bonds_.reserve(numBonds);
    atomIndexById_.reserve(numAtoms);
    bondIndexById_.reserve(numBonds);
    adjBonds_.reserve(numAtoms);
}

#define XDC_DEFINE_FINDERS(Type, GetterName, MutGetterName, VecMember, MapMember) \
    const Type* ChemGraph::GetterName(uint32_t id) const {                        \
        auto it = MapMember.find(id);                                             \
        return (it != MapMember.end()) ? &VecMember[it->second] : nullptr;        \
    }                                                                             \
    Type* ChemGraph::MutGetterName(uint32_t id) {                                 \
        auto it = MapMember.find(id);                                             \
        if (it == MapMember.end()) return nullptr;                                \
        bumpRevision();                                                           \
        return &VecMember[it->second];                                            \
    }

XDC_DEFINE_FINDERS(Atom, findAtom, findAtomMutable, atoms_, atomIndexById_)
XDC_DEFINE_FINDERS(Bond, findBond, findBondMutable, bonds_, bondIndexById_)
XDC_DEFINE_FINDERS(ReactionArrow, findArrow, findArrowMutable, arrows_, arrowIndexById_)
XDC_DEFINE_FINDERS(PenCurve, findCurve, findCurveMutable, curves_, curveIndexById_)
XDC_DEFINE_FINDERS(FrameBox, findBox, findBoxMutable, boxes_, boxIndexById_)
XDC_DEFINE_FINDERS(BracketAnnotation, findBracket, findBracketMutable, brackets_, bracketIndexById_)
XDC_DEFINE_FINDERS(ChemSymbolAnnotation, findSymbol, findSymbolMutable, symbols_, symbolIndexById_)
XDC_DEFINE_FINDERS(TextCaption, findCaption, findCaptionMutable, captions_, captionIndexById_)
XDC_DEFINE_FINDERS(RingFill, findRingFill, findRingFillMutable, ringFills_, ringFillIndexById_)
XDC_DEFINE_FINDERS(OrbitalAnnotation, findOrbital, findOrbitalMutable, orbitals_, orbitalIndexById_)
XDC_DEFINE_FINDERS(TlcPlateAnnotation, findTlcPlate, findTlcPlateMutable, tlcPlates_, tlcPlateIndexById_)
XDC_DEFINE_FINDERS(StoichiometryTableAnnotation, findStoichiometryTable, findStoichiometryTableMutable, stoichiometryTables_, stoichiometryTableIndexById_)
XDC_DEFINE_FINDERS(CanvasImageAnnotation, findImage, findImageMutable, images_, imageIndexById_)

#undef XDC_DEFINE_FINDERS

const Bond* ChemGraph::findBondBetween(uint32_t atomA, uint32_t atomB) const {
    auto it = adjBonds_.find(atomA);
    if (it == adjBonds_.end()) return nullptr;
    for (uint32_t bid : it->second) {
        const Bond* b = findBond(bid);
        if (b && ((b->atomA == atomA && b->atomB == atomB) ||
                  (b->atomA == atomB && b->atomB == atomA))) {
            return b;
        }
    }
    return nullptr;
}

Bond* ChemGraph::findBondBetweenMutable(uint32_t atomA, uint32_t atomB) {
    const Bond* cb = findBondBetween(atomA, atomB);
    return cb ? findBondMutable(cb->id) : nullptr;
}

uint32_t ChemGraph::addAtom(Vec2 pos, uint8_t atomicNumber) {
    Atom a;
    a.id = nextId_++;
    a.pos = pos;
    a.atomicNumber = atomicNumber;
    atomIndexById_[a.id] = atoms_.size();
    atoms_.push_back(std::move(a));
    adjBonds_[atoms_.back().id] = {};
    bumpRevision();
    return atoms_.back().id;
}

uint32_t ChemGraph::addOrMergeAtom(Vec2 pos, float mergeRadiusPt, uint8_t atomicNumber) {
    float rSq = mergeRadiusPt * mergeRadiusPt;
    uint32_t bestId = 0;
    float bestDistSq = rSq;
    for (const auto& a : atoms_) {
        if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 0) continue;
        float dSq = distanceSq(a.pos, pos);
        if (dSq <= bestDistSq) {
            bestDistSq = dSq;
            bestId = a.id;
        }
    }
    if (bestId != 0) return bestId;
    return addAtom(pos, atomicNumber);
}

uint32_t ChemGraph::addBond(uint32_t atomA, uint32_t atomB, BondOrder order, BondStereo stereo) {
    if (atomA == atomB || !findAtom(atomA) || !findAtom(atomB)) return 0;
    if (Bond* existing = findBondBetweenMutable(atomA, atomB)) {
        existing->order = order;
        existing->stereo = stereo;
        bumpRevision();
        return existing->id;
    }
    Bond b;
    b.id = nextId_++;
    b.atomA = atomA;
    b.atomB = atomB;
    b.order = order;
    b.stereo = stereo;
    bondIndexById_[b.id] = bonds_.size();
    bonds_.push_back(b);
    adjBonds_[atomA].push_back(b.id);
    adjBonds_[atomB].push_back(b.id);
    bumpRevision();
    return b.id;
}

uint32_t ChemGraph::addArrow(const ReactionArrow& arrowTemplate) {
    ReactionArrow a = arrowTemplate;
    a.id = nextId_++;
    arrowIndexById_[a.id] = arrows_.size();
    arrows_.push_back(a);
    bumpRevision();
    return a.id;
}

uint32_t ChemGraph::addCurve(const PenCurve& curveTemplate) {
    PenCurve c = curveTemplate;
    c.id = nextId_++;
    curveIndexById_[c.id] = curves_.size();
    curves_.push_back(std::move(c));
    bumpRevision();
    return curves_.back().id;
}

uint32_t ChemGraph::addBox(const FrameBox& boxTemplate) {
    FrameBox bx = boxTemplate;
    bx.id = nextId_++;
    if (bx.rect.minX > bx.rect.maxX) std::swap(bx.rect.minX, bx.rect.maxX);
    if (bx.rect.minY > bx.rect.maxY) std::swap(bx.rect.minY, bx.rect.maxY);
    boxIndexById_[bx.id] = boxes_.size();
    boxes_.push_back(bx);
    bumpRevision();
    return bx.id;
}

uint32_t ChemGraph::addBracket(const BracketAnnotation& bracketTemplate) {
    BracketAnnotation br = bracketTemplate;
    br.id = nextId_++;
    if (br.rect.minX > br.rect.maxX) std::swap(br.rect.minX, br.rect.maxX);
    if (br.rect.minY > br.rect.maxY) std::swap(br.rect.minY, br.rect.maxY);
    bracketIndexById_[br.id] = brackets_.size();
    brackets_.push_back(std::move(br));
    bumpRevision();
    return brackets_.back().id;
}

uint32_t ChemGraph::addSymbol(const ChemSymbolAnnotation& symTemplate) {
    ChemSymbolAnnotation s = symTemplate;
    s.id = nextId_++;
    if (s.attachedAtomId != 0) {
        if (const Atom* a = findAtom(s.attachedAtomId)) {
            s.offsetFromAtom = s.pos - a->pos;
        }
    }
    symbolIndexById_[s.id] = symbols_.size();
    symbols_.push_back(s);
    bumpRevision();
    return s.id;
}

uint32_t ChemGraph::addCaption(const TextCaption& capTemplate) {
    TextCaption tc = capTemplate;
    tc.id = nextId_++;
    captionIndexById_[tc.id] = captions_.size();
    captions_.push_back(std::move(tc));
    bumpRevision();
    return captions_.back().id;
}

uint32_t ChemGraph::setOrUpdateRingFill(const std::vector<uint32_t>& ringAtoms, ColorRGBA color, std::optional<FillStyle> style) {
    if (ringAtoms.size() < 3) return 0;
    for (auto& rf : ringFills_) {
        if (sameRingSet(rf.atomIds, ringAtoms)) {
            rf.color = color;
            if (style) rf.style = (*style == FillStyle::None) ? FillStyle::Solid : *style;
            bumpRevision();
            return rf.id;
        }
    }
    RingFill rf;
    rf.id = nextId_++;
    rf.atomIds = ringAtoms;
    rf.color = color;
    if (style && *style != FillStyle::None) rf.style = *style;
    ringFillIndexById_[rf.id] = ringFills_.size();
    ringFills_.push_back(std::move(rf));
    bumpRevision();
    return ringFills_.back().id;
}

uint32_t ChemGraph::addOrbital(const OrbitalAnnotation& orbTemplate) {
    OrbitalAnnotation ob = orbTemplate;
    ob.id = nextId_++;
    orbitalIndexById_[ob.id] = orbitals_.size();
    orbitals_.push_back(ob);
    bumpRevision();
    return ob.id;
}

uint32_t ChemGraph::addTlcPlate(const TlcPlateAnnotation& tlcTemplate) {
    TlcPlateAnnotation tp = tlcTemplate;
    tp.id = nextId_++;
    if (tp.rect.minX > tp.rect.maxX) std::swap(tp.rect.minX, tp.rect.maxX);
    if (tp.rect.minY > tp.rect.maxY) std::swap(tp.rect.minY, tp.rect.maxY);
    for (auto& sp : tp.spots) {
        if (sp.id == 0) sp.id = allocateTlcSpotId();
        else nextTlcSpotId_ = std::max(nextTlcSpotId_, sp.id + 1);
    }
    tlcPlateIndexById_[tp.id] = tlcPlates_.size();
    tlcPlates_.push_back(std::move(tp));
    bumpRevision();
    return tlcPlates_.back().id;
}

uint32_t ChemGraph::addStoichiometryTable(const StoichiometryTableAnnotation& tableTemplate) {
    StoichiometryTableAnnotation st = tableTemplate;
    st.id = nextId_++;
    if (st.rect.minX > st.rect.maxX) std::swap(st.rect.minX, st.rect.maxX);
    if (st.rect.minY > st.rect.maxY) std::swap(st.rect.minY, st.rect.maxY);
    stoichiometryTableIndexById_[st.id] = stoichiometryTables_.size();
    stoichiometryTables_.push_back(std::move(st));
    bumpRevision();
    return stoichiometryTables_.back().id;
}

uint32_t ChemGraph::addImage(const CanvasImageAnnotation& imageTemplate) {
    CanvasImageAnnotation im = imageTemplate;
    im.id = nextId_++;
    if (im.rect.minX > im.rect.maxX) std::swap(im.rect.minX, im.rect.maxX);
    if (im.rect.minY > im.rect.maxY) std::swap(im.rect.minY, im.rect.maxY);
    im.opacity = std::clamp(im.opacity, 0.0f, 1.0f);
    imageIndexById_[im.id] = images_.size();
    images_.push_back(std::move(im));
    bumpRevision();
    return images_.back().id;
}

void ChemGraph::rebuildLookupTables() {
    atomIndexById_.clear();
    bondIndexById_.clear();
    arrowIndexById_.clear();
    curveIndexById_.clear();
    boxIndexById_.clear();
    bracketIndexById_.clear();
    symbolIndexById_.clear();
    captionIndexById_.clear();
    ringFillIndexById_.clear();
    orbitalIndexById_.clear();
    tlcPlateIndexById_.clear();
    stoichiometryTableIndexById_.clear();
    imageIndexById_.clear();
    adjBonds_.clear();

    for (size_t i = 0; i < atoms_.size(); ++i) {
        atomIndexById_[atoms_[i].id] = i;
        adjBonds_[atoms_[i].id] = {};
    }
    for (size_t i = 0; i < bonds_.size(); ++i) {
        bondIndexById_[bonds_[i].id] = i;
        adjBonds_[bonds_[i].atomA].push_back(bonds_[i].id);
        adjBonds_[bonds_[i].atomB].push_back(bonds_[i].id);
    }
    for (size_t i = 0; i < arrows_.size(); ++i) arrowIndexById_[arrows_[i].id] = i;
    for (size_t i = 0; i < curves_.size(); ++i) curveIndexById_[curves_[i].id] = i;
    for (size_t i = 0; i < boxes_.size(); ++i) boxIndexById_[boxes_[i].id] = i;
    for (size_t i = 0; i < brackets_.size(); ++i) bracketIndexById_[brackets_[i].id] = i;
    for (size_t i = 0; i < symbols_.size(); ++i) symbolIndexById_[symbols_[i].id] = i;
    for (size_t i = 0; i < captions_.size(); ++i) captionIndexById_[captions_[i].id] = i;
    for (size_t i = 0; i < ringFills_.size(); ++i) ringFillIndexById_[ringFills_[i].id] = i;
    for (size_t i = 0; i < orbitals_.size(); ++i) orbitalIndexById_[orbitals_[i].id] = i;
    for (size_t i = 0; i < tlcPlates_.size(); ++i) tlcPlateIndexById_[tlcPlates_[i].id] = i;
    for (size_t i = 0; i < stoichiometryTables_.size(); ++i) stoichiometryTableIndexById_[stoichiometryTables_[i].id] = i;
    for (size_t i = 0; i < images_.size(); ++i) imageIndexById_[images_[i].id] = i;
}

namespace {
const AtomLabelElementSpan* findAttachedElementSpan(const AtomLabelElementsLayout& lay,
                                                    const ChemSymbolAnnotation& s) {
    if (s.attachedElementOccurrence < 0 || s.attachedElementSymbol.empty()) return nullptr;
    int sameSymTotal = 0;
    for (const auto& sp : lay.elements) {
        if (sp.symbol == s.attachedElementSymbol) ++sameSymTotal;
    }
    int targetOcc = int(s.attachedElementOccurrence);
    if (lay.reversedBidirectional != s.attachedLabelWasReversed && sameSymTotal > 1) {
        targetOcc = sameSymTotal - 1 - targetOcc;
    }
    for (const auto& sp : lay.elements) {
        if (sp.symbol == s.attachedElementSymbol && sp.occurrenceIndex == targetOcc) {
            return &sp;
        }
    }
    for (const auto& sp : lay.elements) {
        if (sp.symbol == s.attachedElementSymbol) {
            return &sp;
        }
    }
    return nullptr;
}
} // namespace

void ChemGraph::syncAttachedSymbols(const std::string& defaultFontFamily,
                                    float defaultFontSizePt,
                                    bool globalAutoSubscript,
                                    bool reanchorElements,
                                    const std::unordered_set<uint32_t>* reanchorOnlyAtoms) {
    for (auto& s : symbols_) {
        if (s.attachedAtomId != 0) {
            if (const Atom* a = findAtom(s.attachedAtomId)) {
                const bool allowReanchor = reanchorElements &&
                    (!reanchorOnlyAtoms || reanchorOnlyAtoms->count(a->id) > 0);
                if (allowReanchor && s.attachedElementOccurrence >= 0 && !s.attachedElementSymbol.empty()) {
                    const AtomLabelElementsLayout lay = locateAtomLabelElements(
                        *this, *a, defaultFontFamily, defaultFontSizePt, globalAutoSubscript);
                    if (const AtomLabelElementSpan* matched = findAttachedElementSpan(lay, s)) {
                        s.pos = matched->centerPt + s.attachedElementRelOffsetPt;
                        s.offsetFromAtom = s.pos - a->pos;
                        continue;
                    }
                }
                s.pos = a->pos + s.offsetFromAtom;
            }
        }
    }
}

bool ChemGraph::removeBond(uint32_t bondId) {
    auto it = bondIndexById_.find(bondId);
    if (it == bondIndexById_.end()) return false;
    uint32_t u = bonds_[it->second].atomA;
    uint32_t v = bonds_[it->second].atomB;
    bonds_.erase(bonds_.begin() + static_cast<std::ptrdiff_t>(it->second));

    ringFills_.erase(std::remove_if(ringFills_.begin(), ringFills_.end(),
                                    [u, v](const RingFill& rf) {
                                        for (size_t i = 0; i < rf.atomIds.size(); ++i) {
                                            uint32_t a = rf.atomIds[i];
                                            uint32_t b = rf.atomIds[(i + 1) % rf.atomIds.size()];
                                            if ((a == u && b == v) || (a == v && b == u)) return true;
                                        }
                                        return false;
                                    }),
                     ringFills_.end());
    captions_.erase(std::remove_if(captions_.begin(), captions_.end(),
                                   [bondId](const TextCaption& tc) {
                                       return tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId == bondId;
                                   }),
                    captions_.end());
    rebuildLookupTables();
    bumpRevision();
    return true;
}

bool ChemGraph::removeAtom(uint32_t atomId) {
    auto it = atomIndexById_.find(atomId);
    if (it == atomIndexById_.end()) return false;
    std::unordered_set<uint32_t> removedBondIds;
    for (const auto& b : bonds_) {
        if (b.atomA == atomId || b.atomB == atomId) removedBondIds.insert(b.id);
    }
    bonds_.erase(std::remove_if(bonds_.begin(), bonds_.end(),
                                [atomId](const Bond& b) {
                                    return b.atomA == atomId || b.atomB == atomId;
                                }),
                 bonds_.end());
    ringFills_.erase(std::remove_if(ringFills_.begin(), ringFills_.end(),
                                    [atomId](const RingFill& rf) {
                                        return std::find(rf.atomIds.begin(), rf.atomIds.end(), atomId) != rf.atomIds.end();
                                    }),
                     ringFills_.end());
    symbols_.erase(std::remove_if(symbols_.begin(), symbols_.end(),
                                  [atomId](const ChemSymbolAnnotation& s) {
                                      return s.attachedAtomId == atomId;
                                  }),
                   symbols_.end());
    captions_.erase(std::remove_if(captions_.begin(), captions_.end(),
                                   [atomId, &removedBondIds](const TextCaption& tc) {
                                       if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId == atomId) return true;
                                       if (tc.ownerKind == CaptionOwnerKind::StereoBond && removedBondIds.count(tc.ownerId)) return true;
                                       return false;
                                   }),
                    captions_.end());
    atoms_.erase(atoms_.begin() + static_cast<std::ptrdiff_t>(it->second));
    for (auto& remA : atoms_) {
        if (!remA.attachmentAtomIds.empty()) {
            remA.attachmentAtomIds.erase(
                std::remove(remA.attachmentAtomIds.begin(), remA.attachmentAtomIds.end(), atomId),
                remA.attachmentAtomIds.end());
        }
    }
    rebuildLookupTables();
    syncMultiAttachmentNodes();
    bumpRevision();
    return true;
}

bool ChemGraph::removeArrow(uint32_t id) {
    auto it = arrowIndexById_.find(id);
    if (it == arrowIndexById_.end()) return false;
    for (auto& tc : captions_) {
        if ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) && tc.ownerId == id) {
            tc.ownerKind = CaptionOwnerKind::None;
            tc.ownerId = 0;
        }
    }
    arrows_.erase(arrows_.begin() + static_cast<std::ptrdiff_t>(it->second));
    rebuildLookupTables();
    bumpRevision();
    return true;
}

bool ChemGraph::removeCaption(uint32_t id) {
    auto it = captionIndexById_.find(id);
    if (it == captionIndexById_.end()) return false;
    const TextCaption& tc = captions_[it->second];
    if (tc.ownerKind == CaptionOwnerKind::StereoAtom) {
        if (Atom* a = findAtomMutable(tc.ownerId)) a->hideAutoStereo = true;
    } else if (tc.ownerKind == CaptionOwnerKind::StereoBond) {
        if (Bond* b = findBondMutable(tc.ownerId)) b->hideAutoStereo = true;
    }
    captions_.erase(captions_.begin() + static_cast<std::ptrdiff_t>(it->second));
    rebuildLookupTables();
    bumpRevision();
    return true;
}

#define XDC_DEFINE_REMOVE(MethodName, VecMember, MapMember)                             \
    bool ChemGraph::MethodName(uint32_t id) {                                           \
        auto it = MapMember.find(id);                                                   \
        if (it == MapMember.end()) return false;                                        \
        VecMember.erase(VecMember.begin() + static_cast<std::ptrdiff_t>(it->second));   \
        rebuildLookupTables();                                                          \
        bumpRevision();                                                                 \
        return true;                                                                    \
    }

XDC_DEFINE_REMOVE(removeCurve, curves_, curveIndexById_)
XDC_DEFINE_REMOVE(removeBox, boxes_, boxIndexById_)
XDC_DEFINE_REMOVE(removeBracket, brackets_, bracketIndexById_)
XDC_DEFINE_REMOVE(removeRingFill, ringFills_, ringFillIndexById_)
XDC_DEFINE_REMOVE(removeOrbital, orbitals_, orbitalIndexById_)
XDC_DEFINE_REMOVE(removeTlcPlate, tlcPlates_, tlcPlateIndexById_)
XDC_DEFINE_REMOVE(removeStoichiometryTable, stoichiometryTables_, stoichiometryTableIndexById_)
XDC_DEFINE_REMOVE(removeImage, images_, imageIndexById_)

#undef XDC_DEFINE_REMOVE

bool ChemGraph::removeSymbol(uint32_t id) {
    auto it = symbolIndexById_.find(id);
    if (it == symbolIndexById_.end()) return false;
    const ChemSymbolAnnotation removed = symbols_[it->second];
    symbols_.erase(symbols_.begin() + static_cast<std::ptrdiff_t>(it->second));
    rebuildLookupTables();
    // Clear imported V2000 singlet/triplet spin hints when a defining radical/lone-pair symbol on that atom is deleted!
    if (removed.attachedAtomId != 0 &&
        (removed.kind == ChemSymbolKind::LonePairDots || chemSymbolRadicalElectrons(removed.kind) > 0)) {
        if (Atom* ha = findAtomMutable(removed.attachedAtomId)) {
            ha->radicalSpinCode = 0;
        }
    }
    bumpRevision();
    return true;
}

std::vector<uint32_t> ChemGraph::incidentBonds(uint32_t atomId) const {
    auto it = adjBonds_.find(atomId);
    return (it != adjBonds_.end()) ? it->second : std::vector<uint32_t>{};
}

std::vector<uint32_t> ChemGraph::neighborAtoms(uint32_t atomId) const {
    std::vector<uint32_t> res;
    auto it = adjBonds_.find(atomId);
    if (it == adjBonds_.end()) return res;
    res.reserve(it->second.size());
    for (uint32_t bid : it->second) {
        const Bond* b = findBond(bid);
        if (!b) continue;
        res.push_back((b->atomA == atomId) ? b->atomB : b->atomA);
    }
    return res;
}

int ChemGraph::bondOrderSum(uint32_t atomId) const {
    int sum = 0;
    int aromCount = 0;
    for (uint32_t bid : incidentBonds(atomId)) {
        const Bond* b = findBond(bid);
        if (!b) continue;
        uint32_t otherId = (b->atomA == atomId) ? b->atomB : b->atomA;
        if (const Atom* oa = findAtom(otherId); oa && (oa->atomicNumber == 0 || oa->nodeKind != SpecialNodeKind::StandardAtom)) {
            continue;
        }
        if (b->order == BondOrder::Zero ||
            b->stereo == BondStereo::Dashed ||
            b->stereo == BondStereo::Dative ||
            b->stereo == BondStereo::DativeRev) {
            continue; // Zero-order / H-bond / coordinate dative bond doesn't deduct covalent implicit H
        }
        if (b->stereo == BondStereo::PartialDouble || b->stereo == BondStereo::DoubleResonance) {
            ++aromCount;
            continue;
        }
        if (b->stereo == BondStereo::BoldAndThinDouble || b->stereo == BondStereo::CrossedDouble) {
            sum += 2;
            continue;
        }
        if (b->order == BondOrder::Single) sum += 1;
        else if (b->order == BondOrder::Double) sum += 2;
        else if (b->order == BondOrder::Triple) sum += 3;
        else if (b->order == BondOrder::Aromatic) ++aromCount;
        else if (b->order == BondOrder::Quadruple) sum += 4;
        else if (b->order == BondOrder::Quintuple) sum += 5;
        else if (b->order == BondOrder::Sextuple) sum += 6;
    }
    if (aromCount >= 3) sum += 4;      // Fused aromatic bridgehead carbon (e.g. Naphthalene, Indole) = 4 valence (0 H)!
    else if (aromCount == 2) sum += 3; // Standard sp2 aromatic / 1.5-resonance atom = 3 valence!
    else if (aromCount == 1) sum += 2; // Single 1.5-order resonance bond rounds up to 2 so allyl/enolate doesn't over-protonate
    return sum;
}

namespace {

float approxPointToRectDist(Vec2 p, const Rect2D& r) noexcept {
    float dx = 0.0f;
    if (p.x < r.minX) dx = r.minX - p.x;
    else if (p.x > r.maxX) dx = p.x - r.maxX;
    float dy = 0.0f;
    if (p.y < r.minY) dy = r.minY - p.y;
    else if (p.y > r.maxY) dy = p.y - r.maxY;
    return std::sqrt(dx * dx + dy * dy);
}

float approxPointToCaptionDistPt(Vec2 pt, const TextCaption& cap, bool* outInSuperscriptZone = nullptr) {
    if (outInSuperscriptZone) *outInSuperscriptZone = false;
    const std::string plain = stripChemMarkup(cap.text);
    if (plain.empty()) return 1e9f;
    // Pure-digit stoichiometric coefficients (e.g. "2" placed by reaction balancing before "H⊕")
    // never carry ionic superscripts and must not suppress an adjacent reactant's formal charge!
    bool hasAlphaOrChem = false;
    for (unsigned char c : plain) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c >= 0x80) {
            hasAlphaOrChem = true;
            break;
        }
    }
    if (!hasAlphaOrChem) return 1e9f;
    const float fs = std::max(5.0f, cap.fontSizePt);
    int numLines = 1;
    int curCols = 0;
    int maxCols = 1;
    for (unsigned char c : plain) {
        if (c == '\n') {
            ++numLines;
            curCols = 0;
        } else if ((c & 0xC0) != 0x80) {
            ++curCols;
            if (curCols > maxCols) maxCols = curCols;
        }
    }
    const float rawW = std::max(fs * 0.95f, float(maxCols) * fs * 0.64f);
    const float estW = (cap.wrapWidthPt > 1.0f) ? std::min(cap.wrapWidthPt, rawW) : rawW;
    const float lineStep = fs * 1.24f;
    const float estH = std::max(cap.boxHeightPt, float(numLines) * lineStep);
    const float topY = cap.pos.y - fs * 0.92f;
    const Rect2D localBox{cap.pos.x - 2.0f, topY, cap.pos.x + estW + 2.5f, topY + estH};
    Vec2 testPt = pt;
    if (std::abs(cap.angleRad) > 1e-4f) {
        const Vec2 piv = localBox.center();
        testPt = piv + (pt - piv).rotated(-cap.angleRad);
    }
    if (outInSuperscriptZone && numLines == 1 && maxCols <= 8) {
        const Rect2D supZone{cap.pos.x + estW * 0.45f, topY - fs * 0.55f,
                             cap.pos.x + estW + fs * 1.05f, topY + estH * 0.78f};
        if (supZone.contains(testPt)) *outInSuperscriptZone = true;
    }
    return approxPointToRectDist(testPt, localBox);
}

} // namespace

float ChemGraph::medianStandardBondLengthPt() const {
    std::vector<float> lens;
    lens.reserve(std::min<size_t>(bonds_.size(), 128));
    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if (!a0 || !a1 || a0->nodeKind != SpecialNodeKind::StandardAtom || a1->nodeKind != SpecialNodeKind::StandardAtom) continue;
        const float d = distance(a0->pos, a1->pos);
        if (d > 2.0f && d < 120.0f) {
            lens.push_back(d);
            if (lens.size() >= 128) break;
        }
    }
    if (lens.empty()) return 14.4f;
    std::sort(lens.begin(), lens.end());
    return std::clamp(lens[lens.size() / 2], 8.0f, 36.0f);
}

uint32_t ChemGraph::resolveFloatingSymbolHostUncached(
    const ChemSymbolAnnotation& sym,
    float refBondPt,
    const std::unordered_map<uint32_t, LazySymbolBindingCache::AtomElectronicDelta>* accumByAtom,
    float* outBestScore,
    float* outSecondBestScore) const {
    if (outBestScore) *outBestScore = 1e9f;
    if (outSecondBestScore) *outSecondBestScore = 1e9f;
    if (!chemSymbolBindsToAtom(sym.kind) || atoms_.empty()) return 0;

    float minNonAtomDist = 1e9f;
    bool inCaptionSuperscriptZone = false;
    for (const auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom || tc.ownerKind == CaptionOwnerKind::StereoBond) continue;
        bool inSup = false;
        const float dCap = approxPointToCaptionDistPt(sym.pos, tc, &inSup);
        if (dCap < minNonAtomDist) minNonAtomDist = dCap;
        if (inSup) inCaptionSuperscriptZone = true;
    }
    for (const auto& br : brackets_) {
        minNonAtomDist = std::min(minNonAtomDist, distance(sym.pos, {br.rect.maxX, br.rect.minY}));
    }

    const float maxCenterDist = std::max(15.0f, refBondPt * 1.15f);
    const float maxEdgeGap = std::max(11.0f, refBondPt * 0.85f);
    bool hasNearbyHeavy = false;
    for (const auto& a : atoms_) {
        if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber <= 1) continue;
        if (distance(sym.pos, a.pos) <= maxCenterDist * 1.2f) {
            hasNearbyHeavy = true;
            break;
        }
    }

    const int qDelta = chemSymbolFormalChargeDelta(sym.kind);
    const int radCnt = chemSymbolRadicalElectrons(sym.kind);
    uint32_t bestId = 0;
    float bestScore = 1e9f;
    float secondBestScore = 1e9f;
    float bestGeom = 1e9f;
    uint32_t nearestAnyAtomId = 0;
    float nearestAnyAtomGeom = 1e9f;

    for (const auto& a : atoms_) {
        if (a.nodeKind != SpecialNodeKind::StandardAtom || a.atomicNumber == 0) continue;
        const auto incBonds = incidentBonds(a.id);
        if (a.atomicNumber == 1 && hasNearbyHeavy && !incBonds.empty()) continue;

        const float dCenter = distance(sym.pos, a.pos);
        Rect2D approxBox{a.pos.x - 3.2f, a.pos.y - 4.2f, a.pos.x + 3.2f, a.pos.y + 4.2f};
        if (!a.customLabel.empty()) {
            const std::string pl = stripChemMarkup(a.customLabel);
            const float fs = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : 10.0f;
            int glyphCols = 0;
            for (unsigned char c : pl) {
                if ((c & 0xC0) != 0x80) ++glyphCols;
            }
            const float textW = std::max(fs * 0.70f, float(std::max(1, glyphCols)) * fs * 0.62f);
            const float halfH = std::max(4.2f, fs * 0.52f);
            float sumDx = 0.0f;
            for (uint32_t bid : incBonds) {
                if (const Bond* b = findBond(bid)) {
                    const uint32_t nbId = (b->atomA == a.id) ? b->atomB : b->atomA;
                    if (const Atom* nb = findAtom(nbId)) sumDx += (nb->pos.x - a.pos.x);
                }
            }
            if (!incBonds.empty() && sumDx < -1.0f) {
                // Bond enters from left -> condensed label extends right from anchor (e.g. R-COO⊖)
                approxBox = {a.pos.x - fs * 0.35f, a.pos.y - halfH, a.pos.x + textW + 2.0f, a.pos.y + halfH};
            } else if (!incBonds.empty() && sumDx > 1.0f) {
                // Bond enters from right -> condensed label extends left from anchor (e.g. ⊖OOC-R)
                approxBox = {a.pos.x - textW - 2.0f, a.pos.y - halfH, a.pos.x + fs * 0.35f, a.pos.y + halfH};
            } else {
                approxBox = {a.pos.x - textW * 0.5f, a.pos.y - halfH, a.pos.x + textW * 0.5f, a.pos.y + halfH};
            }
        } else if (a.atomicNumber != 6) {
            approxBox = {a.pos.x - 5.5f, a.pos.y - 4.2f, a.pos.x + 5.5f, a.pos.y + 4.2f};
        }
        const float dBox = approxPointToRectDist(sym.pos, approxBox);
        if (dCenter > maxCenterDist && dBox > maxEdgeGap) continue;

        const float dGeom = std::min(dCenter, dBox + 3.5f);
        if (dGeom < nearestAnyAtomGeom) {
            nearestAnyAtomGeom = dGeom;
            nearestAnyAtomId = a.id;
        }
        float bias = 0.0f;
        if ((qDelta != 0 || radCnt > 0) && a.customLabel.empty()) {
            const int bo = bondOrderSum(a.id);
            const int explicitH = a.explicitHydrogens.has_value() ? std::max(0, int(*a.explicitHydrogens)) : -1;
            const int usedVal = bo + std::max(0, explicitH);
            const uint8_t z = a.atomicNumber;
            int curAccumQ = int(a.charge);
            int curAccumRad = 0;
            if (accumByAtom) {
                if (auto itQ = accumByAtom->find(a.id); itQ != accumByAtom->end()) {
                    curAccumQ += itQ->second.chargeSum;
                    curAccumRad += itQ->second.radicalElectrons;
                }
            }
            // Reject already valence-saturated atoms that cannot host an additional formal charge or radical
            if (z == 6 && (usedVal + curAccumRad) >= 4) continue;
            if (z == 8 && qDelta < 0 && usedVal >= 2) continue;
            if (z == 8 && qDelta == 0 && radCnt > 0 && (usedVal + curAccumRad) >= 2) continue;
            if (z == 8 && qDelta > 0 && (usedVal + curAccumRad + radCnt) >= 4) continue;
            if (z == 7 && qDelta < 0 && usedVal >= 3) continue;
            if (z == 7 && qDelta == 0 && radCnt > 0 && (usedVal + curAccumRad) >= 3) continue;
            if (z == 7 && qDelta > 0 && (usedVal + curAccumRad + radCnt) >= 5) continue;
            if ((z == 9 || z == 17 || z == 35 || z == 53) && (qDelta < 0 || (qDelta == 0 && radCnt > 0)) && usedVal >= 1) continue;

            if (z == 8 && qDelta < 0 && bo == 1 && curAccumQ <= -1) bias += 6.5f;
            else if (curAccumQ == 0) {
                if (z == 8 && qDelta > 0 && usedVal == 3) bias -= 3.5f;
                else if (z == 8 && qDelta < 0 && bo == 1 && explicitH == 0) bias -= 3.5f;
                else if (z == 7 && qDelta > 0 && usedVal == 4) bias -= 3.5f;
                else if (z == 7 && qDelta < 0 && bo == 2 && explicitH == 0) bias -= 3.5f;
                else if (z == 5 && qDelta < 0 && usedVal == 4) bias -= 3.5f;
                else if (z == 6 && bo == 3 && explicitH < 0) bias -= 2.0f;
            }
        }
        const float score = dGeom + bias;
        if (score < bestScore) {
            secondBestScore = bestScore;
            bestScore = score;
            bestGeom = dGeom;
            bestId = a.id;
        } else if (score < secondBestScore) {
            secondBestScore = score;
        }
    }

    if (bestId == 0) return 0;
    // Do not redirect a stray charge/radical parked next to a saturated atom onto a much farther neighboring atom!
    if (nearestAnyAtomId != 0 && nearestAnyAtomId != bestId && nearestAnyAtomGeom + 3.0f < bestGeom) {
        return 0;
    }
    const float capGuardThresh = std::max(7.5f, sym.sizePt * 0.85f);
    if ((minNonAtomDist < capGuardThresh && minNonAtomDist + 2.5f < bestGeom) ||
        (inCaptionSuperscriptZone && minNonAtomDist <= bestGeom + 1.0f)) {
        return 0;
    }
    if (outBestScore) *outBestScore = bestScore;
    if (outSecondBestScore) *outSecondBestScore = secondBestScore;
    return bestId;
}

std::vector<std::pair<uint32_t, uint32_t>> ChemGraph::collectResolvedFloatingSymbolsForAtoms(
    const std::unordered_set<uint32_t>& atomSet,
    const std::unordered_set<uint32_t>* excludeSymbolIds) const {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    if (atomSet.empty() || symbols_.empty()) return out;
    for (const auto& s : symbols_) {
        if (s.attachedAtomId != 0) continue;
        if (excludeSymbolIds && excludeSymbolIds->count(s.id)) continue;
        const uint32_t hid = resolveSymbolHostAtomId(s);
        if (hid != 0 && atomSet.count(hid)) {
            out.emplace_back(s.id, hid);
        }
    }
    return out;
}

uint32_t ChemGraph::resolveSymbolHostAtomId(const ChemSymbolAnnotation& sym) const {
    if (sym.attachedAtomId != 0) {
        if (const Atom* a = findAtom(sym.attachedAtomId);
            a && a->nodeKind == SpecialNodeKind::StandardAtom && a->atomicNumber > 0) {
            return a->id;
        }
        return 0;
    }
    if (!chemSymbolBindsToAtom(sym.kind) || atoms_.empty()) {
        return 0;
    }
    ensureSymbolBindingCache();
    if (const auto* snap = symbolBindingCache_.snapshot.get()) {
        auto it = snap->hostBySymbol.find(sym.id);
        if (it != snap->hostBySymbol.end()) {
            return it->second;
        }
    }
    return resolveFloatingSymbolHostUncached(sym, medianStandardBondLengthPt(), nullptr);
}

void ChemGraph::ensureSymbolBindingCache() const {
    const uint64_t curRev = revision_;
    if (symbolBindingCache_.readyRev.load(std::memory_order_acquire) == curRev) {
        return;
    }
    std::lock_guard<std::mutex> lk(symbolBindingCache_.mtx);
    if (symbolBindingCache_.readyRev.load(std::memory_order_relaxed) == curRev) {
        return;
    }

    auto snap = std::make_shared<LazySymbolBindingCache::Snapshot>();
    if (symbols_.empty() || atoms_.empty()) {
        symbolBindingCache_.snapshot = std::move(snap);
        symbolBindingCache_.readyRev.store(curRev, std::memory_order_release);
        return;
    }

    // Pass 1: explicitly attached symbols (`attachedAtomId != 0`)
    std::vector<size_t> floatingIndices;
    for (size_t i = 0; i < symbols_.size(); ++i) {
        const auto& s = symbols_[i];
        if (s.attachedAtomId != 0) {
            if (const Atom* a = findAtom(s.attachedAtomId);
                a && a->nodeKind == SpecialNodeKind::StandardAtom && a->atomicNumber > 0) {
                snap->hostBySymbol[s.id] = a->id;
                auto& d = snap->byAtom[a->id];
                d.chargeSum += chemSymbolFormalChargeDelta(s.kind);
                d.radicalElectrons += chemSymbolRadicalElectrons(s.kind);
            } else {
                snap->hostBySymbol[s.id] = 0;
            }
        } else if (chemSymbolBindsToAtom(s.kind)) {
            floatingIndices.push_back(i);
        }
    }

    // Pass 2: floating unattached symbols (`attachedAtomId == 0`) ordered deterministically
    // from most-constrained (largest secondBest - best margin) to least-constrained!
    if (!floatingIndices.empty()) {
        const float refBondPt = medianStandardBondLengthPt();
        if (floatingIndices.size() > 1) {
            struct RankedFloating {
                size_t idx = 0;
                float margin = 0.0f;
                float best = 1e9f;
            };
            std::vector<RankedFloating> ranked;
            ranked.reserve(floatingIndices.size());
            for (size_t idx : floatingIndices) {
                float s1 = 1e9f, s2 = 1e9f;
                resolveFloatingSymbolHostUncached(symbols_[idx], refBondPt, &snap->byAtom, &s1, &s2);
                const float effS2 = std::min(s2, 1e5f);
                ranked.push_back({idx, (s1 < 1e8f) ? (effS2 - s1) : -1e9f, s1});
            }
            std::sort(ranked.begin(), ranked.end(), [&](const RankedFloating& a, const RankedFloating& b) {
                if (std::abs(a.margin - b.margin) > 1e-3f) return a.margin > b.margin;
                if (std::abs(a.best - b.best) > 1e-3f) return a.best < b.best;
                const auto& sa = symbols_[a.idx];
                const auto& sb = symbols_[b.idx];
                if (std::abs(sa.pos.x - sb.pos.x) > 1e-4f) return sa.pos.x < sb.pos.x;
                if (std::abs(sa.pos.y - sb.pos.y) > 1e-4f) return sa.pos.y < sb.pos.y;
                if (sa.kind != sb.kind) return int(sa.kind) < int(sb.kind);
                return sa.id < sb.id;
            });
            for (size_t k = 0; k < ranked.size(); ++k) floatingIndices[k] = ranked[k].idx;
        }

        for (size_t idx : floatingIndices) {
            const auto& sym = symbols_[idx];
            const uint32_t bestId = resolveFloatingSymbolHostUncached(sym, refBondPt, &snap->byAtom);
            snap->hostBySymbol[sym.id] = bestId; // Cache 0-host rejections too so resolveSymbolHostAtomId agrees!
            if (bestId == 0) continue;
            auto& d = snap->byAtom[bestId];
            d.chargeSum += chemSymbolFormalChargeDelta(sym.kind);
            d.radicalElectrons += chemSymbolRadicalElectrons(sym.kind);
        }
    }

    symbolBindingCache_.snapshot = std::move(snap);
    symbolBindingCache_.readyRev.store(curRev, std::memory_order_release);
}

int ChemGraph::effectiveAtomCharge(uint32_t atomId) const {
    const Atom* a = findAtom(atomId);
    if (!a) return 0;
    const int baseQ = int(a->charge);
    if (symbols_.empty()) return baseQ;
    ensureSymbolBindingCache();
    int symQ = 0;
    if (const auto* snap = symbolBindingCache_.snapshot.get()) {
        auto it = snap->byAtom.find(atomId);
        if (it != snap->byAtom.end()) symQ = it->second.chargeSum;
    }
    if (symQ == 0) return baseQ;
    return std::clamp(baseQ + symQ, -8, 8);
}

int ChemGraph::effectiveAtomRadicalElectrons(uint32_t atomId) const {
    const Atom* a = findAtom(atomId);
    if (!a) return 0;
    int symRad = 0;
    if (!symbols_.empty()) {
        ensureSymbolBindingCache();
        if (const auto* snap = symbolBindingCache_.snapshot.get()) {
            auto it = snap->byAtom.find(atomId);
            if (it != snap->byAtom.end()) symRad = it->second.radicalElectrons;
        }
    }
    if (symRad == 0 && (a->radicalSpinCode == 1 || a->radicalSpinCode == 3)) {
        return 2;
    }
    return std::clamp(symRad, 0, 3);
}

int ChemGraph::implicitHydrogens(uint32_t atomId) const {
    const Atom* a = findAtom(atomId);
    if (!a || a->atomicNumber == 0 || a->nodeKind != SpecialNodeKind::StandardAtom ||
        !a->customLabel.empty()) {
        return 0;
    }
    if (a->explicitHydrogens.has_value()) {
        return std::max(0, int(*a->explicitHydrogens));
    }
    const uint8_t z = a->atomicNumber;
    const int q = effectiveAtomCharge(atomId);
    const int rad = effectiveAtomRadicalElectrons(atomId);
    ElementInfo info = elementInfo(z);
    int val = int(info.defaultValence);
    if (q != 0) {
        if (z == 1) {
            val = 0; // H+ and H- never carry extra implicit hydrogens
        } else if (z == 5) {
            val = (q < 0) ? (3 - q) : std::max(0, 3 - q); // Boron: BH4- = 4
        } else if (z == 6 || z == 14 || z == 32) {
            val = std::max(0, 4 - std::abs(q)); // C, Si, Ge: carbocation/carbanion/silylium SiH3+ = 3
        } else if (z == 7 || z == 15 || z == 33) {
            val = std::max(0, 3 + q); // N, P, As: NH4+ / PH4+ = 4; R2N- = 2
        } else if (z == 8 || z == 16 || z == 34 || z == 52) {
            val = std::max(0, 2 + q); // O, S, Se, Te: RO- / RS- = 1; O2- = 0; H3O+ = 3
        } else if (z == 9 || z == 17 || z == 35 || z == 53 || z == 85) {
            val = (q < 0) ? 0 : (1 + q); // Halogens: F-, Cl-, Br-, I- = 0; R2I+ = 2
        } else {
            // Charged metal / noble-gas ions (Na+, K+, Mg2+, Al3+, Sn2+, Pb2+, Bi3+, Fe3+, etc.) carry 0 implicit H
            val = 0;
        }
    }
    if (rad > 0 && val > 0) {
        val = std::max(0, val - rad);
    }
    int h = val - bondOrderSum(atomId);
    return std::max(0, h);
}

bool ChemGraph::hasValenceWarning(uint32_t atomId) const {
    const Atom* a = findAtom(atomId);
    if (!a || a->atomicNumber == 0 || a->nodeKind != SpecialNodeKind::StandardAtom ||
        a->ignoreValenceWarning || a->newmanRingRadiusPt > 0.1f) {
        return false;
    }
    int boSum = bondOrderSum(atomId);
    if (!a->customLabel.empty()) {
        std::map<uint8_t, int> nick;
        if (lookupNicknameComposition(a->customLabel, nick)) {
            return boSum > 1; // Monovalent substituent nickname attached to >1 bond!
        }
        return false;
    }
    const uint8_t z = a->atomicNumber;
    const int q = effectiveAtomCharge(atomId);
    const int rad = effectiveAtomRadicalElectrons(atomId);
    int maxVal = maxAllowedNeutralValence(z);
    if ((z == 6 || z == 14 || z == 32) && q != 0) maxVal = 3;
    else if ((z == 8 || z == 16 || z == 34 || z == 52) && q < 0) maxVal = 1;
    else if ((z == 8 || z == 16 || z == 34 || z == 52) && q > 0) maxVal = std::max(maxVal, 3);
    else if ((z == 7 || z == 15 || z == 33) && q > 0) maxVal = std::max(maxVal, 4);
    else if ((z == 7 || z == 15 || z == 33) && q < 0) maxVal = 2;
    else if ((z == 5 || z == 13 || z == 31) && q < 0) maxVal = 4;
    else if ((z == 9 || z == 17 || z == 35 || z == 53) && q > 0) {
        maxVal = std::max(maxVal, 1 + q);
    }
    const int totalVal = boSum + (a->explicitHydrogens.has_value() ? std::max(0, int(*a->explicitHydrogens)) : 0) + rad;
    return totalVal > maxVal;
}

std::string ChemGraph::editableAtomInitialMarkup(uint32_t atomId) const {
    const Atom* a = findAtom(atomId);
    if (!a) return {};
    if (!a->customLabel.empty()) return a->customLabel;

    // Bonded neutral skeletal carbon displays no label unless explicit H override was set.
    if (a->atomicNumber == 6 && a->isotope == 0 && a->charge == 0 &&
        !a->explicitHydrogens.has_value() && !incidentBonds(atomId).empty()) {
        return {};
    }

    // Open with the actual rendered atom text (including auto-added hydrogens such as BrH / OH / NH2 / CH4)
    // so the user can directly edit or delete auto-added hydrogens in the inline text editor.
    std::string shown;
    AtomAnchorLayout anc;
    if (formatAtomLabel(atomId, shown, nullptr, &anc)) {
        if (a->charge != 0) {
            std::string chargePart;
            if (a->charge == 1) chargePart = "+";
            else if (a->charge == -1) chargePart = "-";
            else if (a->charge > 1) chargePart = std::to_string(a->charge) + "+";
            else if (a->charge < -1) chargePart = std::to_string(-a->charge) + "-";
            if (!chargePart.empty() && shown.size() > chargePart.size() && shown.ends_with(chargePart)) {
                shown.erase(shown.size() - chargePart.size());
            }
        }
        if (anc.stackedHydrogenSide != 0) {
            const int nH = implicitHydrogens(atomId);
            if (nH == 1) shown += "H";
            else if (nH > 1) shown += "H" + std::to_string(nH);
        }
        if (a->italic) shown = "<i>" + shown + "</i>";
        if (a->bold) shown = "<b>" + shown + "</b>";
        return shown;
    }

    std::string core;
    if (a->atomicNumber == 1 && a->isotope == 2) {
        core = "D";
    } else if (a->atomicNumber == 1 && a->isotope == 3) {
        core = "T";
    } else if (a->isotope > 0) {
        core = "<sup>" + std::to_string(a->isotope) + "</sup>" + elementInfo(a->atomicNumber).symbol;
    } else if (a->atomicNumber != 6) {
        core = elementInfo(a->atomicNumber).symbol;
    } else {
        return {};
    }
    if (a->italic) core = "<i>" + core + "</i>";
    if (a->bold) core = "<b>" + core + "</b>";
    return core;
}

namespace {

size_t utf8CodepointLen(std::string_view sv) {
    size_t n = 0;
    for (unsigned char c : sv) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

struct ReversedGroupSpec {
    const char* forward;
    const char* reversed;
    int forwardAnchorLen;  // Bonded element length at start of `forward`
    int reversedAnchorLen; // Bonded element length at end of `reversed`
};

constexpr ReversedGroupSpec kBidirectionalGroups[] = {
    {"B(OH)2",    "(HO)2B",   1, 1},
    {"Bpin",      "pinB",     1, 1},
    {"OMe",       "MeO",      1, 1},
    {"OEt",       "EtO",      1, 1},
    {"OiPr",      "iPrO",     1, 1},
    {"OtBu",      "tBuO",     1, 1},
    {"OAc",       "AcO",      1, 1},
    {"OBn",       "BnO",      1, 1},
    {"OBz",       "BzO",      1, 1},
    {"OTBS",      "TBSO",     1, 1},
    {"OTMS",      "TMSO",     1, 1},
    {"OTIPS",     "TIPSO",    1, 1},
    {"OTf",       "TfO",      1, 1},
    {"OTs",       "TsO",      1, 1},
    {"OMs",       "MsO",      1, 1},
    {"OPMB",      "PMBO",     1, 1},
    {"OMOM",      "MOMO",     1, 1},
    {"OH",        "HO",       1, 1},
    {"SH",        "HS",       1, 1},
    {"SMe",       "MeS",      1, 1},
    {"SPh",       "PhS",      1, 1},
    {"SO2Me",     "MeO2S",    1, 1},
    {"SO3H",      "HO3S",     1, 1},
    {"NO2",       "O2N",      1, 1},
    {"NH2",       "H2N",      1, 1},
    {"NMe2",      "Me2N",     1, 1},
    {"NHBoc",     "BocHN",    1, 1},
    {"NHCbz",     "CbzHN",    1, 1},
    {"NHFmoc",    "FmocHN",   1, 1},
    {"NHAc",      "AcHN",     1, 1},
    {"NHTs",      "TsHN",     1, 1},
    {"CF3",       "F3C",      1, 1},
    {"CCl3",      "Cl3C",     1, 1},
    {"CH3",       "H3C",      1, 1},
    {"C2H5",      "H5C2",     1, 1},
    {"CH2OH",     "HOCH2",    1, 1},
    {"CHO",       "OHC",      1, 1},
    {"CN",        "NC",       1, 1},
    {"COOH",      "HOOC",     1, 1},
    {"CO2H",      "HO2C",     1, 1},
    {"COO",       "OOC",      1, 1},
    {"CO2Me",     "MeO2C",    1, 1},
    {"COOMe",     "MeOOC",    1, 1},
    {"CO2Et",     "EtO2C",    1, 1},
    {"COOEt",     "EtOOC",    1, 1},
    {"CONH2",     "H2NOC",    1, 1},
    {"SiMe3",     "Me3Si",    2, 2},
    {"SiEt3",     "Et3Si",    2, 2},
    {"SnBu3",     "Bu3Sn",    2, 2},
    {"MgBr",      "BrMg",     2, 2},
    {"ZnBr",      "BrZn",     2, 2},
    {"PPh2",      "Ph2P",     1, 1},
    {"PO(OEt)2",  "(EtO)2OP", 1, 1},
};

// Strips outer `<b>...</b>` / `<i>...</i>` tags while recording whether inner text was pure plain text
bool unwrapSimpleOuterStyleTags(const std::string& raw, std::string& outInner, bool& outBold, bool& outItalic) {
    outBold = false;
    outItalic = false;
    std::string s = raw;
    bool changed = true;
    while (changed) {
        changed = false;
        if (s.size() >= 7 && s.rfind("<b>", 0) == 0 && s.compare(s.size() - 4, 4, "</b>") == 0) {
            outBold = true;
            s = s.substr(3, s.size() - 7);
            changed = true;
        } else if (s.size() >= 7 && s.rfind("<i>", 0) == 0 && s.compare(s.size() - 4, 4, "</i>") == 0) {
            outItalic = true;
            s = s.substr(3, s.size() - 7);
            changed = true;
        }
    }
    outInner = s;
    return stripChemMarkup(s) == s;
}

std::string rewrapSimpleOuterStyleTags(const std::string& inner, bool bold, bool italic) {
    std::string res = inner;
    if (italic) res = "<i>" + res + "</i>";
    if (bold) res = "<b>" + res + "</b>";
    return res;
}

// Detects leading covalently bonded element symbol length (`1` or `2` chars) after optional isotope digits
bool detectLeadingBondedElement(const std::string& plain, int& outIsoDigits, int& outElemLen) {
    outIsoDigits = 0;
    outElemLen = 0;
    // Pure word-abbreviations (no explicit heteroatom symbol at index 0) center on vertical bonds
    static const char* const kWordNicknames[] = {
        "Me", "Et", "Pr", "nPr", "iPr", "Bu", "nBu", "iBu", "sBu", "tBu",
        "Ph", "Bn", "Bz", "Boc", "Fmoc", "Cbz", "Ac", "Piv", "PMB", "MOM", "Ts", "Ms", "Tf", "TMS", "R", "X", "Ar"
    };
    for (const char* w : kWordNicknames) {
        if (plain == w) return false;
    }

    size_t pos = 0;
    while (pos < plain.size() && pos < 3 && plain[pos] >= '0' && plain[pos] <= '9') ++pos;
    if (pos >= plain.size()) return false;

    uint8_t z = 6, iso = 0;
    if (plain.compare(pos, 4, "Bpin") == 0) {
        outIsoDigits = int(pos);
        outElemLen = 1;
        return true;
    }
    if (pos + 2 <= plain.size() &&
        std::isupper(static_cast<unsigned char>(plain[pos])) &&
        std::islower(static_cast<unsigned char>(plain[pos + 1])) &&
        parseElementOrHydrogenIsotope(std::string_view(plain).substr(pos, 2), z, iso) && iso == 0) {
        outIsoDigits = int(pos);
        outElemLen = 2;
        return true;
    }
    if (std::isupper(static_cast<unsigned char>(plain[pos])) &&
        (pos + 1 >= plain.size() || !std::islower(static_cast<unsigned char>(plain[pos + 1]))) &&
        parseElementOrHydrogenIsotope(std::string_view(plain).substr(pos, 1), z, iso) &&
        (iso == 0 || plain.size() == pos + 1)) {
        outIsoDigits = int(pos);
        outElemLen = 1;
        return true;
    }
    return false;
}

} // namespace

bool ChemGraph::formatAtomLabel(uint32_t atomId,
                                std::string& outText,
                                AtomLabelAlign* outAlign,
                                AtomAnchorLayout* outAnchor) const {
    if (outAlign) *outAlign = AtomLabelAlign::Center;
    if (outAnchor) *outAnchor = AtomAnchorLayout{};
    const Atom* a = findAtom(atomId);
    if (!a || a->atomicNumber == 0 || a->nodeKind != SpecialNodeKind::StandardAtom) return false;

    auto setAnchor = [&](AtomLabelAlign al, int startCp, int lenCp) {
        if (outAlign) *outAlign = al;
        if (outAnchor) {
            outAnchor->align = al;
            outAnchor->anchorPlainStart = startCp;
            outAnchor->anchorPlainLen = std::max(1, lenCp);
        }
    };

    const auto nbs = neighborAtoms(atomId);
    float singleNbDx = 0.0f;
    float singleNbDy = 0.0f;
    if (nbs.size() == 1) {
        if (const Atom* nb = findAtom(nbs[0])) {
            singleNbDx = nb->pos.x - a->pos.x;
            singleNbDy = nb->pos.y - a->pos.y;
        }
    }

    if (!a->customLabel.empty()) {
        std::string inner;
        bool outerBold = false, outerItalic = false;
        bool pureInner = unwrapSimpleOuterStyleTags(a->customLabel, inner, outerBold, outerItalic);
        const std::string plain = stripChemMarkup(a->customLabel);

        bool enteredFromRight = (nbs.size() == 1 && singleNbDx > 2.2f && std::abs(singleNbDx) >= std::abs(singleNbDy) * 0.45f);
        bool enteredFromLeft  = (nbs.size() == 1 && singleNbDx < -2.2f && std::abs(singleNbDx) >= std::abs(singleNbDy) * 0.45f);

        // 1. Check bidirectional condensed functional group table (works even with outer <b>/<i> markup!)
        for (const auto& spec : kBidirectionalGroups) {
            if (plain == spec.forward) {
                if (enteredFromRight && pureInner) {
                    std::string rev = spec.reversed;
                    outText = rewrapSimpleOuterStyleTags(rev, outerBold, outerItalic);
                    int revCpLen = int(utf8CodepointLen(rev));
                    setAnchor(AtomLabelAlign::LastAtomAnchor,
                              std::max(0, revCpLen - spec.reversedAnchorLen),
                              spec.reversedAnchorLen);
                    if (outAnchor) outAnchor->reversedBidirectional = true;
                    return true;
                }
                // ANY other angle (including vertical 12/6 o'clock `Ph-B(OH)2`, left, oblique, or styled):
                // Anchor directly on the bonded leading element token (`B`, `C`, `N`, `O`, `S`, `Si`, `Mg`)!
                outText = a->customLabel;
                setAnchor(AtomLabelAlign::FirstAtomAnchor, 0, spec.forwardAnchorLen);
                if (outAnchor) outAnchor->reversedBidirectional = false;
                return true;
            }
            if (plain == spec.reversed) {
                if (enteredFromLeft && pureInner) {
                    std::string fwd = spec.forward;
                    outText = rewrapSimpleOuterStyleTags(fwd, outerBold, outerItalic);
                    setAnchor(AtomLabelAlign::FirstAtomAnchor, 0, spec.forwardAnchorLen);
                    if (outAnchor) outAnchor->reversedBidirectional = false;
                    return true;
                }
                outText = a->customLabel;
                int plainCpLen = int(utf8CodepointLen(plain));
                setAnchor(AtomLabelAlign::LastAtomAnchor,
                          std::max(0, plainCpLen - spec.reversedAnchorLen),
                          spec.reversedAnchorLen);
                if (outAnchor) outAnchor->reversedBidirectional = true;
                return true;
            }
        }

        // 2. General condensed formula starting with a real element symbol (e.g. `CH2CH2OH`, `C6H4Cl`, `13CH3`, `SiPh3`)
        outText = a->customLabel;
        if (!nbs.empty() && plain.size() >= 2) {
            int isoDigits = 0, elemLen = 0;
            if (detectLeadingBondedElement(plain, isoDigits, elemLen)) {
                setAnchor(AtomLabelAlign::FirstAtomAnchor, isoDigits, elemLen);
                return true;
            }
            // Word abbreviations (`Boc`, `Ph`, `Me`, `Et`, `Fmoc`, `Cbz`): anchor first/last char on left/right bonds, center on vertical!
            int plainCpLen = int(utf8CodepointLen(plain));
            if (enteredFromLeft) {
                setAnchor(AtomLabelAlign::FirstAtomAnchor, 0, 1);
            } else if (enteredFromRight) {
                setAnchor(AtomLabelAlign::LastAtomAnchor, std::max(0, plainCpLen - 1), 1);
            }
        }
        return true;
    }

    const auto inc = incidentBonds(atomId);
    if (a->atomicNumber == 6 && a->isotope == 0 && a->charge == 0 && !a->explicitHydrogens.has_value()) {
        if (inc.empty()) {
            const int nHIso = implicitHydrogens(atomId);
            if (nHIso == 4) outText = "CH4";
            else if (nHIso > 1) outText = "CH" + std::to_string(nHIso);
            else if (nHIso == 1) outText = "CH";
            else outText = "C";
            return true;
        }
        if (inc.size() == 2) {
            const Bond* b0 = findBond(inc[0]);
            const Bond* b1 = findBond(inc[1]);
            if (b0 && b1 && b0->order == BondOrder::Double && b1->order == BondOrder::Double) {
                outText = "C";
                setAnchor(AtomLabelAlign::Center, 0, 1);
                return true;
            }
        }
        return false;
    }

    std::string elemSym = elementInfo(a->atomicNumber).symbol;
    std::string isoMarkup;
    int isoDigits = 0;
    if (a->atomicNumber == 1 && a->isotope == 2) {
        elemSym = "D";
    } else if (a->atomicNumber == 1 && a->isotope == 3) {
        elemSym = "T";
    } else if (a->isotope > 0) {
        std::string ds = std::to_string(a->isotope);
        isoDigits = int(ds.size());
        isoMarkup = "<sup>" + ds + "</sup>";
    }

    int nH = implicitHydrogens(atomId);

    bool hydrogensFirst = false;
    int8_t stackedSide = 0;
    if (nH > 0 && !nbs.empty()) {
        double sumX = 0.0, sumY = 0.0;
        bool left = false, right = false, up = false, down = false;
        int upperCount = 0, lowerCount = 0;
        // A bond within about 53 degrees of an axis blocks label placement on that side.
        constexpr float sectorThreshold = 0.60f;
        for (uint32_t nbId : nbs) {
            if (const Atom* nb = findAtom(nbId)) {
                Vec2 delta = nb->pos - a->pos;
                float length = delta.length();
                if (length <= 1e-6f) continue;
                Vec2 dir = delta / length;
                sumX += dir.x;
                sumY += dir.y;
                left  |= dir.x < -sectorThreshold;
                right |= dir.x >  sectorThreshold;
                up    |= dir.y < -sectorThreshold;
                down  |= dir.y >  sectorThreshold;
                upperCount += dir.y < -1e-5f;
                lowerCount += dir.y >  1e-5f;
            }
        }
        if (left && right && !(up && down)) {
            if (std::abs(sumY) < 0.05)
                stackedSide = upperCount <= lowerCount ? -1 : 1;
            else
                stackedSide = sumY > 0.0 ? -1 : 1;
        } else if (nbs.size() > 1 && left != right) {
            hydrogensFirst = right;
        } else if (a->atomicNumber == 8 || a->atomicNumber == 7 || a->atomicNumber == 16 || a->atomicNumber == 15 || a->atomicNumber == 34) {
            hydrogensFirst = sumX > 0.25 && std::abs(sumX) >= std::abs(sumY) * 0.55f;
        }
    }

    std::string hPart;
    if (nH == 1) hPart = "H";
    else if (nH > 1) hPart = "H" + std::to_string(nH);

    std::string chargePart;
    if (a->charge == 1) chargePart = "+";
    else if (a->charge == -1) chargePart = "-";
    else if (a->charge > 1) chargePart = std::to_string(a->charge) + "+";
    else if (a->charge < -1) chargePart = std::to_string(-a->charge) + "-";

    if (stackedSide != 0) {
        outText = isoMarkup + elemSym + chargePart;
        setAnchor(AtomLabelAlign::Center, isoDigits, int(elemSym.size()));
        if (outAnchor) {
            outAnchor->stackedHydrogenSide = stackedSide;
            outAnchor->stackedHydrogenMarkup = nH == 1 ? "H" : "H<sub>" + std::to_string(nH) + "</sub>";
        }
        return true;
    }

    outText = hydrogensFirst ? (hPart + isoMarkup + elemSym + chargePart)
                             : (isoMarkup + elemSym + hPart + chargePart);

    // Anchor ANY bonded heteroatom / isotopic atom directly on `elemSym` across ALL angles (vertical OH/NH2, left, right, oblique)!
    if (!inc.empty() && (!hPart.empty() || isoDigits > 0 || !chargePart.empty() || elemSym.size() > 1)) {
        if (hydrogensFirst) {
            setAnchor(AtomLabelAlign::LastAtomAnchor, int(hPart.size()) + isoDigits, int(elemSym.size()));
        } else {
            setAnchor(AtomLabelAlign::FirstAtomAnchor, isoDigits, int(elemSym.size()));
        }
    }
    return true;
}

std::string ChemGraph::formatCipRichMarkup(const std::string& plainCip) {
    std::string out;
    out.reserve(plainCip.size() + 8);
    for (char c : plainCip) {
        if (c == 'R' || c == 'S' || c == 'E' || c == 'Z') {
            out += "<i>";
            out.push_back(c);
            out += "</i>";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

const TextCaption* ChemGraph::findStereoCaptionForAtom(uint32_t atomId) const {
    for (const auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId == atomId) return &tc;
    }
    return nullptr;
}

TextCaption* ChemGraph::findStereoCaptionForAtomMutable(uint32_t atomId) {
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId == atomId) {
            bumpRevision();
            return &tc;
        }
    }
    return nullptr;
}

const TextCaption* ChemGraph::findStereoCaptionForBond(uint32_t bondId) const {
    for (const auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId == bondId) return &tc;
    }
    return nullptr;
}

TextCaption* ChemGraph::findStereoCaptionForBondMutable(uint32_t bondId) {
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId == bondId) {
            bumpRevision();
            return &tc;
        }
    }
    return nullptr;
}

Vec2 ChemGraph::defaultStereoAtomCaptionPos(uint32_t atomId, float fontSizePt, std::string_view markupText) const {
    const Atom* a = findAtom(atomId);
    if (!a) return {};
    Vec2 openDir = computeSproutDirection(atomId);
    float dist = std::max(10.6f, fontSizePt * 1.25f);
    Vec2 centerPt = a->pos + openDir * dist;
    std::string clean = stripChemMarkup(markupText);
    float estWidth = std::max(1.2f, float(clean.size()) * 0.52f) * fontSizePt;
    return {centerPt.x - estWidth * 0.5f, centerPt.y + fontSizePt * 0.35f};
}

Vec2 ChemGraph::defaultStereoBondCaptionPos(uint32_t bondId, float fontSizePt, std::string_view markupText) const {
    const Bond* b = findBond(bondId);
    if (!b) return {};
    const Atom* a0 = findAtom(b->atomA);
    const Atom* a1 = findAtom(b->atomB);
    if (!a0 || !a1) return {};
    Vec2 mid = (a0->pos + a1->pos) * 0.5f;
    Vec2 nrm = (a1->pos - a0->pos).normalized().perp();
    Vec2 centerPt = mid - nrm * std::max(9.5f, fontSizePt * 1.12f);
    std::string clean = stripChemMarkup(markupText);
    float estWidth = std::max(1.2f, float(clean.size()) * 0.52f) * fontSizePt;
    return {centerPt.x - estWidth * 0.5f, centerPt.y + fontSizePt * 0.35f};
}

uint32_t ChemGraph::setAtomStereoCaption(uint32_t atomId, const std::string& plainCip, float fontSizePt, ColorRGBA defaultColor) {
    Atom* a = findAtomMutable(atomId);
    if (!a) return 0;
    a->stereoLabel.clear();
    if (plainCip.empty()) {
        captions_.erase(std::remove_if(captions_.begin(), captions_.end(),
                                       [atomId](const TextCaption& tc) {
                                           return tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId == atomId;
                                       }),
                        captions_.end());
        rebuildLookupTables();
        bumpRevision();
        return 0;
    }
    a->hideAutoStereo = false;
    std::string rich = formatCipRichMarkup(plainCip);
    if (TextCaption* existing = findStereoCaptionForAtomMutable(atomId)) {
        existing->text = rich;
        existing->isAutoText = true;
        if (!existing->hasCustomOffset) {
            existing->pos = defaultStereoAtomCaptionPos(atomId, existing->fontSizePt, rich);
            existing->localOffsetPt = existing->pos - a->pos;
        }
        bumpRevision();
        return existing->id;
    }
    TextCaption tc;
    tc.fontSizePt = std::max(6.0f, fontSizePt * 0.84f);
    tc.text = rich;
    tc.autoFormulaSubscript = false;
    tc.color = defaultColor;
    tc.ownerKind = CaptionOwnerKind::StereoAtom;
    tc.ownerId = atomId;
    tc.isAutoText = true;
    tc.hasCustomOffset = false;
    tc.pos = defaultStereoAtomCaptionPos(atomId, tc.fontSizePt, rich);
    tc.localOffsetPt = tc.pos - a->pos;
    return addCaption(tc);
}

uint32_t ChemGraph::setBondStereoCaption(uint32_t bondId, const std::string& plainCip, float fontSizePt, ColorRGBA defaultColor) {
    Bond* b = findBondMutable(bondId);
    if (!b) return 0;
    b->stereoLabel.clear();
    const Atom* a0 = findAtom(b->atomA);
    const Atom* a1 = findAtom(b->atomB);
    if (!a0 || !a1) return 0;
    Vec2 mid = (a0->pos + a1->pos) * 0.5f;

    if (plainCip.empty()) {
        captions_.erase(std::remove_if(captions_.begin(), captions_.end(),
                                       [bondId](const TextCaption& tc) {
                                           return tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId == bondId;
                                       }),
                        captions_.end());
        rebuildLookupTables();
        bumpRevision();
        return 0;
    }
    b->hideAutoStereo = false;
    std::string rich = formatCipRichMarkup(plainCip);
    if (TextCaption* existing = findStereoCaptionForBondMutable(bondId)) {
        existing->text = rich;
        existing->isAutoText = true;
        if (!existing->hasCustomOffset) {
            existing->pos = defaultStereoBondCaptionPos(bondId, existing->fontSizePt, rich);
            existing->localOffsetPt = existing->pos - mid;
        }
        bumpRevision();
        return existing->id;
    }
    TextCaption tc;
    tc.fontSizePt = std::max(6.0f, fontSizePt * 0.82f);
    tc.text = rich;
    tc.autoFormulaSubscript = false;
    tc.color = defaultColor;
    tc.ownerKind = CaptionOwnerKind::StereoBond;
    tc.ownerId = bondId;
    tc.isAutoText = true;
    tc.hasCustomOffset = false;
    tc.pos = defaultStereoBondCaptionPos(bondId, tc.fontSizePt, rich);
    tc.localOffsetPt = tc.pos - mid;
    return addCaption(tc);
}

void ChemGraph::syncOwnedCaptions(const std::unordered_set<uint32_t>& movedAtomIds,
                                  const std::unordered_set<uint32_t>& movedArrowIds,
                                  const std::unordered_set<uint32_t>& alreadyMovedCaptionIds) {
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && tc.ownerId != 0) {
            const Atom* a = findAtom(tc.ownerId);
            if (!a) continue;
            bool ownerMoved = movedAtomIds.empty() || movedAtomIds.count(tc.ownerId) > 0;
            bool capExplicitlyMoved = alreadyMovedCaptionIds.count(tc.id) > 0;
            if (capExplicitlyMoved && !movedAtomIds.count(tc.ownerId)) {
                tc.localOffsetPt = tc.pos - a->pos;
                tc.hasCustomOffset = true;
            } else if (ownerMoved && !capExplicitlyMoved) {
                if (tc.hasCustomOffset) {
                    tc.pos = a->pos + tc.localOffsetPt;
                } else {
                    tc.pos = defaultStereoAtomCaptionPos(tc.ownerId, tc.fontSizePt, tc.text);
                    tc.localOffsetPt = tc.pos - a->pos;
                }
            }
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.ownerId != 0) {
            const Bond* b = findBond(tc.ownerId);
            if (!b) continue;
            const Atom* a0 = findAtom(b->atomA);
            const Atom* a1 = findAtom(b->atomB);
            if (!a0 || !a1) continue;
            Vec2 mid = (a0->pos + a1->pos) * 0.5f;
            bool ownerMoved = movedAtomIds.empty() || movedAtomIds.count(b->atomA) > 0 || movedAtomIds.count(b->atomB) > 0;
            bool capExplicitlyMoved = alreadyMovedCaptionIds.count(tc.id) > 0;
            if (capExplicitlyMoved && !movedAtomIds.count(b->atomA) && !movedAtomIds.count(b->atomB)) {
                tc.localOffsetPt = tc.pos - mid;
                tc.hasCustomOffset = true;
            } else if (ownerMoved && !capExplicitlyMoved) {
                if (tc.hasCustomOffset) {
                    tc.pos = mid + tc.localOffsetPt;
                } else {
                    tc.pos = defaultStereoBondCaptionPos(tc.ownerId, tc.fontSizePt, tc.text);
                    tc.localOffsetPt = tc.pos - mid;
                }
            }
        } else if ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) && tc.ownerId != 0) {
            const ReactionArrow* ar = findArrow(tc.ownerId);
            if (!ar) continue;
            Vec2 mid = arrowAnchorMidpoint(*ar);
            bool ownerMoved = movedArrowIds.empty() || movedArrowIds.count(tc.ownerId) > 0;
            bool capExplicitlyMoved = alreadyMovedCaptionIds.count(tc.id) > 0;
            if (capExplicitlyMoved && !movedArrowIds.count(tc.ownerId)) {
                tc.localOffsetPt = tc.pos - mid;
                tc.hasCustomOffset = true;
            } else if (ownerMoved && !capExplicitlyMoved) {
                if (tc.hasCustomOffset) {
                    tc.pos = mid + tc.localOffsetPt;
                } else {
                    Rect2D est = estimateCaptionRect(tc);
                    tc.pos.x = mid.x - est.width() * 0.5f;
                    tc.pos.y = (tc.ownerKind == CaptionOwnerKind::ArrowAbove)
                        ? (mid.y - est.height() - 4.0f)
                        : (mid.y + 5.0f + tc.fontSizePt * 0.72f);
                    tc.localOffsetPt = tc.pos - mid;
                }
            }
        }
    }
}

FormulaStats ChemGraph::computeFormulaAndWeight(const std::unordered_set<uint32_t>& subsetAtoms) const {
    FormulaStats fs;
    if (atoms_.empty()) return fs;

    std::map<std::string, int> counts;
    std::map<std::string, double> elemMassTotals;
    int totalH = 0;
    bool useAll = subsetAtoms.empty();

    auto addElemCount = [&](uint8_t z, int n) {
        if (n <= 0) return;
        if (z == 1) {
            totalH += n;
            fs.molecularWeight += standardAtomicWeight(1) * double(n);
            fs.exactMass += monoisotopicExactMass(1) * double(n);
            elemMassTotals["H"] += standardAtomicWeight(1) * double(n);
        } else {
            ElementInfo ei = elementInfo(z);
            counts[ei.symbol] += n;
            double mwAdd = standardAtomicWeight(z) * double(n);
            fs.molecularWeight += mwAdd;
            fs.exactMass += monoisotopicExactMass(z) * double(n);
            elemMassTotals[ei.symbol] += mwAdd;
        }
    };

    for (const auto& a : atoms_) {
        if (a.atomicNumber == 0 || a.nodeKind != SpecialNodeKind::StandardAtom) continue;
        if (!useAll && !subsetAtoms.count(a.id)) continue;
        ++fs.atomCount;
        std::map<uint8_t, int> nickElems;
        if (!a.customLabel.empty() &&
            (a.charge != 0 || effectiveAtomCharge(a.id) != 0 || effectiveAtomRadicalElectrons(a.id) > 0)) {
            // Evaluate electronically modified nicknames via mini-expansion so formula/stoichiometry/balancing
            // always match expanded SMILES/V2000/3D atom-for-atom!
            ChemGraph miniG;
            const uint32_t rootId = miniG.addAtom(a.pos, a.atomicNumber);
            if (Atom* mr = miniG.findAtomMutable(rootId)) {
                mr->customLabel = a.customLabel;
                mr->charge = a.charge;
                mr->radicalSpinCode = a.radicalSpinCode;
                mr->isotope = a.isotope;
            }
            std::unordered_set<uint32_t> stubIds;
            for (uint32_t bid : incidentBonds(a.id)) {
                const Bond* b = findBond(bid);
                if (!b) continue;
                const uint32_t nbId = (b->atomA == a.id) ? b->atomB : b->atomA;
                const Atom* nb = findAtom(nbId);
                if (!nb || nb->nodeKind != SpecialNodeKind::StandardAtom || nb->atomicNumber == 0) continue;
                const uint32_t sid = miniG.addAtom(nb->pos, 6);
                stubIds.insert(sid);
                miniG.addBond(rootId, sid, b->order, b->stereo);
            }
            for (const auto& s : symbols_) {
                if (s.attachedAtomId == a.id || (s.attachedAtomId == 0 && resolveSymbolHostAtomId(s) == a.id)) {
                    ChemSymbolAnnotation cs = s;
                    cs.attachedAtomId = rootId;
                    miniG.addSymbol(cs);
                }
            }
            if (miniG.expandAllNicknames(14.4f) > 0) {
                for (const auto& ma : miniG.atoms()) {
                    if (stubIds.count(ma.id) || ma.atomicNumber == 0 || ma.nodeKind != SpecialNodeKind::StandardAtom) continue;
                    if (ma.atomicNumber == 1 && ma.isotope == 2) {
                        counts["D"] += 1;
                        fs.molecularWeight += 2.014102;
                        fs.exactMass += 2.014101778;
                        elemMassTotals["H"] += 2.014102;
                    } else if (ma.atomicNumber == 1 && ma.isotope == 3) {
                        counts["T"] += 1;
                        fs.molecularWeight += 3.016049;
                        fs.exactMass += 3.016049278;
                        elemMassTotals["H"] += 3.016049;
                    } else if (ma.isotope > 0) {
                        const double isoMass = nuclideExactMass(ma.atomicNumber, ma.isotope);
                        if (ma.atomicNumber == 1) {
                            totalH += 1;
                            fs.molecularWeight += isoMass;
                            fs.exactMass += isoMass;
                            elemMassTotals["H"] += isoMass;
                        } else {
                            ElementInfo ei = elementInfo(ma.atomicNumber);
                            counts[ei.symbol] += 1;
                            fs.molecularWeight += isoMass;
                            fs.exactMass += isoMass;
                            elemMassTotals[ei.symbol] += isoMass;
                        }
                    } else {
                        addElemCount(ma.atomicNumber, 1);
                    }
                    const int nh = miniG.implicitHydrogens(ma.id);
                    if (nh > 0) addElemCount(1, nh);
                }
                continue;
            }
        }
        if (!a.customLabel.empty() && lookupNicknameComposition(a.customLabel, nickElems)) {
            int extraBonds = std::max(0, bondOrderSum(a.id) - 1);
            for (const auto& [z, cnt] : nickElems) {
                int adjCnt = (z == 1) ? std::max(0, cnt - extraBonds) : cnt;
                addElemCount(z, adjCnt);
            }
            continue;
        }
        if (a.atomicNumber == 1 && a.isotope == 2) {
            counts["D"] += 1;
            fs.molecularWeight += 2.014102;
            fs.exactMass += 2.014101778;
            elemMassTotals["H"] += 2.014102;
        } else if (a.atomicNumber == 1 && a.isotope == 3) {
            counts["T"] += 1;
            fs.molecularWeight += 3.016049;
            fs.exactMass += 3.016049278;
            elemMassTotals["H"] += 3.016049;
        } else if (a.isotope > 0) {
            double isoMass = nuclideExactMass(a.atomicNumber, a.isotope);
            if (a.atomicNumber == 1) {
                totalH += 1;
                fs.molecularWeight += isoMass;
                fs.exactMass += isoMass;
                elemMassTotals["H"] += isoMass;
            } else {
                ElementInfo ei = elementInfo(a.atomicNumber);
                counts[ei.symbol] += 1;
                fs.molecularWeight += isoMass;
                fs.exactMass += isoMass;
                elemMassTotals[ei.symbol] += isoMass;
            }
        } else {
            addElemCount(a.atomicNumber, 1);
        }
        int nh = implicitHydrogens(a.id);
        if (nh > 0) addElemCount(1, nh);
    }
    if (fs.atomCount == 0) return fs;

    std::map<std::string, int> hillCounts = counts;
    int remH = totalH;
    auto appendSym = [&](const std::string& sym, int n) {
        if (n <= 0) return;
        fs.hillFormula += sym;
        if (n > 1) fs.hillFormula += std::to_string(n);
    };
    if (hillCounts.count("C")) {
        appendSym("C", hillCounts["C"]);
        hillCounts.erase("C");
        appendSym("H", remH);
        remH = 0;
    }
    for (const auto& [sym, n] : hillCounts) {
        if (remH > 0 && sym > "H") {
            appendSym("H", remH);
            remH = 0;
        }
        appendSym(sym, n);
    }
    if (remH > 0) appendSym("H", remH);

    // Build publication Elemental Analysis string ("C, 79.97; H, 6.71; O, 13.32")
    if (fs.molecularWeight > 0.1) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2);
        bool first = true;
        auto emitPct = [&](const std::string& sym) {
            auto it = elemMassTotals.find(sym);
            if (it == elemMassTotals.end() || it->second <= 0.0) return;
            if (!first) oss << "; ";
            first = false;
            oss << sym << ", " << (it->second * 100.0 / fs.molecularWeight);
        };
        emitPct("C");
        emitPct("H");
        for (const auto& [sym, m] : elemMassTotals) {
            if (sym == "C" || sym == "H" || m <= 0.0) continue;
            if (!first) oss << "; ";
            first = false;
            oss << sym << ", " << (m * 100.0 / fs.molecularWeight);
        }
        fs.elementalAnalysis = oss.str();
    }
    return fs;
}

MoleculeComponent ChemGraph::connectedComponent(uint32_t seedAtomId) const {
    MoleculeComponent comp;
    if (!findAtom(seedAtomId)) return comp;

    std::unordered_set<uint32_t> visitedAtoms;
    std::unordered_set<uint32_t> visitedBonds;
    std::queue<uint32_t> q;

    visitedAtoms.insert(seedAtomId);
    q.push(seedAtomId);

    Vec2 sumPos{0.0f, 0.0f};
    while (!q.empty()) {
        uint32_t cur = q.front();
        q.pop();
        comp.atomIds.push_back(cur);
        if (const Atom* a = findAtom(cur)) sumPos += a->pos;
        for (uint32_t bid : incidentBonds(cur)) {
            if (visitedBonds.insert(bid).second) comp.bondIds.push_back(bid);
            const Bond* b = findBond(bid);
            if (!b) continue;
            uint32_t other = (b->atomA == cur) ? b->atomB : b->atomA;
            if (visitedAtoms.insert(other).second) q.push(other);
        }
    }
    if (!comp.atomIds.empty()) {
        comp.centroid = sumPos / float(comp.atomIds.size());
    }
    return comp;
}

std::vector<MoleculeComponent> ChemGraph::allConnectedComponents() const {
    std::vector<MoleculeComponent> out;
    std::unordered_set<uint32_t> seen;
    for (const auto& a : atoms_) {
        if (seen.count(a.id)) continue;
        MoleculeComponent c = connectedComponent(a.id);
        for (uint32_t id : c.atomIds) seen.insert(id);
        out.push_back(std::move(c));
    }
    return out;
}

// ============================================================================
// Choose a rotation pivot from the bonds crossing the selection boundary.
// Track boundary atoms that must stay fixed while the selected atoms rotate.
// ============================================================================
ChemicalRotationPlan ChemGraph::computeChemicalRotationPlan(const std::unordered_set<uint32_t>& selectedAtoms) const {
    ChemicalRotationPlan plan;
    if (selectedAtoms.empty()) return plan;

    std::unordered_set<uint32_t> externalAnchorAtoms;
    std::unordered_set<uint32_t> internalBoundaryAtoms;

    for (uint32_t aid : selectedAtoms) {
        for (uint32_t nb : neighborAtoms(aid)) {
            if (!selectedAtoms.count(nb)) {
                externalAnchorAtoms.insert(nb);
                internalBoundaryAtoms.insert(aid);
            }
        }
    }

    // When every boundary bond meets the same external atom, use that atom as the pivot.
    // Rotation then preserves each bond length to that external atom.
    if (externalAnchorAtoms.size() == 1) {
        uint32_t anchorId = *externalAnchorAtoms.begin();
        if (const Atom* anchor = findAtom(anchorId)) {
            plan.pivotPt = anchor->pos;
            plan.hingeAtomId = anchorId;
            plan.movingAtoms.assign(selectedAtoms.begin(), selectedAtoms.end());
            return plan;
        }
    }

    // Subcase 2 (Lasso clipped the bridgehead/attachment atom of an unselected ring!):
    // Exactly ONE selected atom `u_in` touches unselected atoms -> `u_in` itself is the stationary hinge!
    if (internalBoundaryAtoms.size() == 1 && !externalAnchorAtoms.empty()) {
        uint32_t hingeId = *internalBoundaryAtoms.begin();
        if (const Atom* hinge = findAtom(hingeId)) {
            plan.pivotPt = hinge->pos;
            plan.hingeAtomId = hingeId;
            for (uint32_t aid : selectedAtoms) {
                if (aid != hingeId) plan.movingAtoms.push_back(aid);
            }
            return plan;
        }
    }

    // Subcase 3: Whole disconnected molecule(s) -> rotate cleanly around selection centroid!
    Vec2 sum{0.0f, 0.0f};
    for (uint32_t aid : selectedAtoms) {
        if (const Atom* a = findAtom(aid)) sum += a->pos;
        plan.movingAtoms.push_back(aid);
    }
    plan.pivotPt = sum / float(selectedAtoms.size());
    return plan;
}

void ChemGraph::translateAtoms(const std::vector<uint32_t>& atomIds, Vec2 delta) {
    if (atomIds.empty()) return;
    std::unordered_set<uint32_t> movedSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(movedSet);
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) a->pos += delta;
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) s->pos += delta;
    }
    syncMultiAttachmentNodes();
    // Rigidly translated fragments keep pure offset (zero font-style jitter), while partial-molecule drags
    // that change an atom's bond directions (e.g. COOH <-> HOOC) reanchor element-targeted symbols!
    std::unordered_set<uint32_t> partialAtoms;
    for (const auto& s : symbols_) {
        if (s.attachedAtomId == 0 || s.attachedElementOccurrence < 0) continue;
        const bool selfMoved = movedSet.count(s.attachedAtomId) > 0;
        for (uint32_t nb : neighborAtoms(s.attachedAtomId)) {
            if ((movedSet.count(nb) > 0) != selfMoved) {
                partialAtoms.insert(s.attachedAtomId);
                break;
            }
        }
    }
    syncAttachedSymbols("Arial", 10.0f, true, !partialAtoms.empty(), partialAtoms.empty() ? nullptr : &partialAtoms);
    syncOwnedCaptions(movedSet, {}, {});
    bumpRevision();
}

void ChemGraph::rotateAtoms(const std::vector<uint32_t>& atomIds, Vec2 pivot, float radians,
                            const std::unordered_set<uint32_t>* excludeSymbolIds) {
    if (atomIds.empty()) return;
    std::unordered_set<uint32_t> rotSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(rotSet, excludeSymbolIds);
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) {
            a->pos = pivot + (a->pos - pivot).rotated(radians);
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos = pivot + (s->pos - pivot).rotated(radians);
            s->angleRad += radians;
        }
    }
    syncMultiAttachmentNodes();
    for (auto& s : symbols_) {
        if (s.attachedAtomId != 0 && rotSet.count(s.attachedAtomId)) {
            if (s.attachedElementOccurrence < 0) {
                s.offsetFromAtom = s.offsetFromAtom.rotated(radians);
                s.angleRad += radians;
            }
        }
    }
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && rotSet.count(tc.ownerId) && tc.hasCustomOffset) {
            tc.localOffsetPt = tc.localOffsetPt.rotated(radians);
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.hasCustomOffset) {
            if (const Bond* b = findBond(tc.ownerId); b && rotSet.count(b->atomA) && rotSet.count(b->atomB)) {
                tc.localOffsetPt = tc.localOffsetPt.rotated(radians);
            }
        }
    }
    std::unordered_set<uint32_t> affectedAtoms = rotSet;
    for (uint32_t id : rotSet) {
        for (uint32_t nb : neighborAtoms(id)) affectedAtoms.insert(nb);
    }
    syncAttachedSymbols("Arial", 10.0f, true, true, &affectedAtoms);
    syncOwnedCaptions(rotSet, {}, {});
    bumpRevision();
}

void ChemGraph::scaleAtoms(const std::vector<uint32_t>& atomIds, Vec2 pivot, float scaleFactor,
                           const std::unordered_set<uint32_t>* excludeSymbolIds) {
    if (atomIds.empty() || scaleFactor < 0.05f) return;
    std::unordered_set<uint32_t> scSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(scSet, excludeSymbolIds);
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) {
            a->pos = pivot + (a->pos - pivot) * scaleFactor;
            a->posZ *= scaleFactor;
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos = pivot + (s->pos - pivot) * scaleFactor;
            s->sizePt = std::clamp(s->sizePt * scaleFactor, 4.0f, 48.0f);
            s->lineWidthPt = std::clamp(s->lineWidthPt * scaleFactor, 0.25f, 4.0f);
            if (const Atom* ha = findAtom(hid)) {
                s->attachedAtomId = hid;
                s->offsetFromAtom = s->pos - ha->pos;
            }
        }
    }
    syncMultiAttachmentNodes();
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && scSet.count(tc.ownerId) && tc.hasCustomOffset) {
            tc.localOffsetPt = tc.localOffsetPt * scaleFactor;
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.hasCustomOffset) {
            if (const Bond* b = findBond(tc.ownerId); b && scSet.count(b->atomA) && scSet.count(b->atomB)) {
                tc.localOffsetPt = tc.localOffsetPt * scaleFactor;
            }
        }
    }
    std::unordered_set<uint32_t> affectedAtoms = scSet;
    for (uint32_t id : scSet) {
        for (uint32_t nb : neighborAtoms(id)) affectedAtoms.insert(nb);
    }
    syncAttachedSymbols("Arial", 10.0f, true, true, &affectedAtoms);
    syncOwnedCaptions(scSet, {}, {});
    bumpRevision();
}

void ChemGraph::tiltPerspectiveY(const std::vector<uint32_t>& atomIds, float yScaleFactor,
                                 const std::unordered_set<uint32_t>* excludeSymbolIds) {
    if (atomIds.empty()) return;
    std::unordered_set<uint32_t> tSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(tSet, excludeSymbolIds);
    float minY = 1e9f, maxY = -1e9f;
    for (uint32_t id : atomIds) {
        if (const Atom* a = findAtom(id)) { minY = std::min(minY, a->pos.y); maxY = std::max(maxY, a->pos.y); }
    }
    float midY = (minY + maxY) * 0.5f;
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) {
            a->pos.y = midY + (a->pos.y - midY) * yScaleFactor;
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos.y = midY + (s->pos.y - midY) * yScaleFactor;
        }
    }
    std::unordered_set<uint32_t> affectedAtoms = tSet;
    for (uint32_t id : tSet) {
        for (uint32_t nb : neighborAtoms(id)) affectedAtoms.insert(nb);
    }
    syncAttachedSymbols("Arial", 10.0f, true, true, &affectedAtoms);
    syncOwnedCaptions(tSet, {}, {});
    bumpRevision();
}

void ChemGraph::translateSelection(const GraphSelectionSet& sel, Vec2 delta) {
    if (sel.empty() || delta.lengthSq() < 1e-8f) return;
    std::unordered_set<uint32_t> effAtoms = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = findBond(bid)) {
            effAtoms.insert(b->atomA);
            effAtoms.insert(b->atomB);
        }
    }
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(effAtoms, &sel.symbols);
    for (uint32_t aid : effAtoms) {
        if (Atom* a = findAtomMutable(aid)) a->pos += delta;
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) s->pos += delta;
    }
    syncMultiAttachmentNodes();
    std::unordered_set<uint32_t> partialAtoms;
    for (const auto& s : symbols_) {
        if (s.attachedAtomId == 0 || s.attachedElementOccurrence < 0) continue;
        const bool selfMoved = effAtoms.count(s.attachedAtomId) > 0;
        for (uint32_t nb : neighborAtoms(s.attachedAtomId)) {
            if ((effAtoms.count(nb) > 0) != selfMoved) {
                partialAtoms.insert(s.attachedAtomId);
                break;
            }
        }
    }
    syncAttachedSymbols("Arial", 10.0f, true, !partialAtoms.empty(), partialAtoms.empty() ? nullptr : &partialAtoms);
    for (uint32_t arid : sel.arrows) {
        if (ReactionArrow* ar = findArrowMutable(arid)) {
            ar->p0 += delta; ar->p1 += delta; ar->p2 += delta; ar->p3 += delta;
        }
    }
    for (uint32_t cvid : sel.curves) {
        if (PenCurve* cv = findCurveMutable(cvid)) {
            for (auto& pt : cv->anchors) pt += delta;
        }
    }
    for (uint32_t bxid : sel.boxes) {
        if (FrameBox* bx = findBoxMutable(bxid)) {
            bx->rect.minX += delta.x; bx->rect.maxX += delta.x;
            bx->rect.minY += delta.y; bx->rect.maxY += delta.y;
        }
    }
    for (uint32_t brid : sel.brackets) {
        if (BracketAnnotation* br = findBracketMutable(brid)) {
            br->rect.minX += delta.x; br->rect.maxX += delta.x;
            br->rect.minY += delta.y; br->rect.maxY += delta.y;
        }
    }
    for (uint32_t tcid : sel.captions) {
        if (TextCaption* tc = findCaptionMutable(tcid)) tc->pos += delta;
    }
    for (uint32_t sid : sel.symbols) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            if (s->attachedAtomId == 0 || !effAtoms.count(s->attachedAtomId)) {
                s->pos += delta;
                if (s->attachedAtomId != 0) {
                    if (const Atom* a = findAtom(s->attachedAtomId)) {
                        s->offsetFromAtom = s->pos - a->pos;
                        if (s->attachedElementOccurrence >= 0 && !s->attachedElementSymbol.empty()) {
                            s->attachedElementRelOffsetPt += delta;
                        }
                    }
                }
            }
        }
    }
    for (uint32_t obid : sel.orbitals) {
        if (OrbitalAnnotation* ob = findOrbitalMutable(obid)) ob->center += delta;
    }
    for (uint32_t tlcid : sel.tlcPlates) {
        if (TlcPlateAnnotation* tp = findTlcPlateMutable(tlcid)) {
            tp->rect.minX += delta.x; tp->rect.maxX += delta.x;
            tp->rect.minY += delta.y; tp->rect.maxY += delta.y;
        }
    }
    for (uint32_t stid : sel.stoichiometryTables) {
        if (StoichiometryTableAnnotation* st = findStoichiometryTableMutable(stid)) {
            st->rect.minX += delta.x; st->rect.maxX += delta.x;
            st->rect.minY += delta.y; st->rect.maxY += delta.y;
        }
    }
    for (uint32_t imid : sel.images) {
        if (CanvasImageAnnotation* im = findImageMutable(imid)) {
            im->rect.minX += delta.x; im->rect.maxX += delta.x;
            im->rect.minY += delta.y; im->rect.maxY += delta.y;
        }
    }
    syncOwnedCaptions(effAtoms, sel.arrows, sel.captions);
    bumpRevision();
}

void ChemGraph::scaleSelection(const GraphSelectionSet& sel, Vec2 pivot, float scaleFactor) {
    scaleFactor = std::clamp(scaleFactor, 0.35f, 3.5f);
    if (sel.empty() || std::abs(scaleFactor - 1.0f) < 1e-4f) return;

    auto scalePt = [&](Vec2 p) -> Vec2 { return pivot + (p - pivot) * scaleFactor; };
    auto scaleRect = [&](Rect2D& r) {
        Vec2 a = scalePt({r.minX, r.minY});
        Vec2 b = scalePt({r.maxX, r.maxY});
        r.minX = std::min(a.x, b.x); r.maxX = std::max(a.x, b.x);
        r.minY = std::min(a.y, b.y); r.maxY = std::max(a.y, b.y);
    };

    std::unordered_set<uint32_t> effAtoms = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = findBond(bid)) {
            effAtoms.insert(b->atomA);
            effAtoms.insert(b->atomB);
        }
    }
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(effAtoms, &sel.symbols);

    for (uint32_t aid : effAtoms) {
        if (Atom* a = findAtomMutable(aid)) {
            a->pos = scalePt(a->pos);
            a->posZ *= scaleFactor;
            if (a->newmanRingRadiusPt > 0.1f) a->newmanRingRadiusPt = std::clamp(a->newmanRingRadiusPt * scaleFactor, 3.0f, 36.0f);
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos = scalePt(s->pos);
            s->sizePt = std::clamp(s->sizePt * scaleFactor, 4.0f, 48.0f);
            s->lineWidthPt = std::clamp(s->lineWidthPt * scaleFactor, 0.25f, 4.0f);
            if (const Atom* ha = findAtom(hid)) {
                s->attachedAtomId = hid;
                s->offsetFromAtom = s->pos - ha->pos;
            }
        }
    }
    syncMultiAttachmentNodes();
    std::unordered_set<uint32_t> affectedAtoms = effAtoms;
    for (uint32_t aid : effAtoms) {
        for (uint32_t nb : neighborAtoms(aid)) affectedAtoms.insert(nb);
    }
    if (!affectedAtoms.empty()) {
        syncAttachedSymbols("Arial", 10.0f, true, true, &affectedAtoms);
    }

    for (uint32_t sid : sel.symbols) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            if (s->attachedAtomId == 0 || !effAtoms.count(s->attachedAtomId)) {
                s->pos = scalePt(s->pos);
                if (s->attachedAtomId != 0) {
                    if (const Atom* a = findAtom(s->attachedAtomId)) {
                        s->offsetFromAtom = s->pos - a->pos;
                        if (s->attachedElementOccurrence >= 0 && !s->attachedElementSymbol.empty()) {
                            const AtomLabelElementsLayout lay = locateAtomLabelElements(*this, *a);
                            if (const AtomLabelElementSpan* matched = findAttachedElementSpan(lay, *s)) {
                                s->attachedElementRelOffsetPt = s->pos - matched->centerPt;
                            }
                        }
                    }
                }
            } else {
                s->offsetFromAtom = s->offsetFromAtom * scaleFactor;
                if (s->attachedElementOccurrence >= 0) {
                    s->attachedElementRelOffsetPt = s->attachedElementRelOffsetPt * scaleFactor;
                }
                std::unordered_set<uint32_t> singleAtom{s->attachedAtomId};
                syncAttachedSymbols("Arial", 10.0f, true, true, &singleAtom);
            }
            s->sizePt = std::clamp(s->sizePt * scaleFactor, 4.0f, 48.0f);
            s->lineWidthPt = std::clamp(s->lineWidthPt * scaleFactor, 0.25f, 4.0f);
        }
    }
    for (uint32_t obid : sel.orbitals) {
        if (OrbitalAnnotation* ob = findOrbitalMutable(obid)) {
            ob->center = scalePt(ob->center);
            ob->lengthPt = std::clamp(ob->lengthPt * scaleFactor, 6.0f, 96.0f);
        }
    }
    for (uint32_t tcid : sel.captions) {
        if (TextCaption* tc = findCaptionMutable(tcid)) {
            tc->pos = scalePt(tc->pos);
            tc->fontSizePt = std::clamp(tc->fontSizePt * scaleFactor, 4.5f, 48.0f);
            if (tc->wrapWidthPt > 0.5f) tc->wrapWidthPt = std::clamp(tc->wrapWidthPt * scaleFactor, 16.0f, 2000.0f);
            if (tc->boxHeightPt > 0.5f) tc->boxHeightPt = std::clamp(tc->boxHeightPt * scaleFactor, 10.0f, 2000.0f);
            tc->localOffsetPt = tc->localOffsetPt * scaleFactor;
        }
    }
    for (uint32_t arid : sel.arrows) {
        if (ReactionArrow* ar = findArrowMutable(arid)) {
            ar->p0 = scalePt(ar->p0); ar->p1 = scalePt(ar->p1);
            ar->p2 = scalePt(ar->p2); ar->p3 = scalePt(ar->p3);
        }
    }
    for (uint32_t cvid : sel.curves) {
        if (PenCurve* cv = findCurveMutable(cvid)) {
            for (auto& pt : cv->anchors) pt = scalePt(pt);
        }
    }
    for (uint32_t bxid : sel.boxes)     if (FrameBox* bx = findBoxMutable(bxid)) scaleRect(bx->rect);
    for (uint32_t brid : sel.brackets)  if (BracketAnnotation* br = findBracketMutable(brid)) scaleRect(br->rect);
    for (uint32_t tlcid : sel.tlcPlates) {
        if (TlcPlateAnnotation* tp = findTlcPlateMutable(tlcid)) {
            scaleRect(tp->rect);
            for (auto& sp : tp->spots) sp.radiusPt = std::clamp(sp.radiusPt * scaleFactor, 1.5f, 12.0f);
        }
    }
    for (uint32_t stid : sel.stoichiometryTables) {
        if (StoichiometryTableAnnotation* st = findStoichiometryTableMutable(stid)) {
            scaleRect(st->rect);
        }
    }
    for (uint32_t imid : sel.images) {
        if (CanvasImageAnnotation* im = findImageMutable(imid)) {
            scaleRect(im->rect);
        }
    }
    for (auto& tc : captions_) {
        if (!sel.captions.count(tc.id) && tc.hasCustomOffset) {
            bool stereoBondScaled = false;
            if (tc.ownerKind == CaptionOwnerKind::StereoBond) {
                if (const Bond* b = findBond(tc.ownerId)) {
                    stereoBondScaled = effAtoms.count(b->atomA) && effAtoms.count(b->atomB);
                }
            }
            if ((tc.ownerKind == CaptionOwnerKind::StereoAtom && effAtoms.count(tc.ownerId)) ||
                stereoBondScaled ||
                ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) && sel.arrows.count(tc.ownerId))) {
                tc.localOffsetPt = tc.localOffsetPt * scaleFactor;
            }
        }
    }
    syncOwnedCaptions(effAtoms, sel.arrows, sel.captions);
    bumpRevision();
}

void ChemGraph::flipAtomsHorizontal(const std::vector<uint32_t>& atomIds, float mirrorX,
                                    const std::unordered_set<uint32_t>* excludeSymbolIds) {
    std::unordered_set<uint32_t> fSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(fSet, excludeSymbolIds);
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) {
            a->pos.x = 2.0f * mirrorX - a->pos.x;
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos.x = 2.0f * mirrorX - s->pos.x;
            s->angleRad = kPi - s->angleRad;
        }
    }
    for (auto& s : symbols_) {
        if (s.attachedAtomId != 0 && fSet.count(s.attachedAtomId)) {
            if (s.attachedElementOccurrence < 0) {
                s.offsetFromAtom.x = -s.offsetFromAtom.x;
                s.angleRad = kPi - s.angleRad;
            }
        }
    }
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && fSet.count(tc.ownerId) && tc.hasCustomOffset) {
            tc.localOffsetPt.x = -tc.localOffsetPt.x;
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.hasCustomOffset) {
            if (const Bond* b = findBond(tc.ownerId); b && fSet.count(b->atomA) && fSet.count(b->atomB)) {
                tc.localOffsetPt.x = -tc.localOffsetPt.x;
            }
        }
    }
    for (auto& b : bonds_) {
        if (b.order == BondOrder::Double && fSet.count(b.atomA) && fSet.count(b.atomB)) {
            if (b.doubleAlign == DoubleBondAlign::Left) b.doubleAlign = DoubleBondAlign::Right;
            else if (b.doubleAlign == DoubleBondAlign::Right) b.doubleAlign = DoubleBondAlign::Left;
        }
    }
    syncAttachedSymbols();
    syncOwnedCaptions(fSet, {}, {});
    bumpRevision();
}

void ChemGraph::flipAtomsVertical(const std::vector<uint32_t>& atomIds, float mirrorY,
                                  const std::unordered_set<uint32_t>* excludeSymbolIds) {
    std::unordered_set<uint32_t> fSet(atomIds.begin(), atomIds.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(fSet, excludeSymbolIds);
    for (uint32_t id : atomIds) {
        if (Atom* a = findAtomMutable(id)) {
            a->pos.y = 2.0f * mirrorY - a->pos.y;
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        (void)hid;
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos.y = 2.0f * mirrorY - s->pos.y;
            s->angleRad = -s->angleRad;
        }
    }
    for (auto& s : symbols_) {
        if (s.attachedAtomId != 0 && fSet.count(s.attachedAtomId)) {
            if (s.attachedElementOccurrence < 0) {
                s.offsetFromAtom.y = -s.offsetFromAtom.y;
                s.angleRad = -s.angleRad;
            }
        }
    }
    for (auto& tc : captions_) {
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && fSet.count(tc.ownerId) && tc.hasCustomOffset) {
            tc.localOffsetPt.y = -tc.localOffsetPt.y;
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && tc.hasCustomOffset) {
            if (const Bond* b = findBond(tc.ownerId); b && fSet.count(b->atomA) && fSet.count(b->atomB)) {
                tc.localOffsetPt.y = -tc.localOffsetPt.y;
            }
        }
    }
    for (auto& b : bonds_) {
        if (b.order == BondOrder::Double && fSet.count(b.atomA) && fSet.count(b.atomB)) {
            if (b.doubleAlign == DoubleBondAlign::Left) b.doubleAlign = DoubleBondAlign::Right;
            else if (b.doubleAlign == DoubleBondAlign::Right) b.doubleAlign = DoubleBondAlign::Left;
        }
    }
    syncAttachedSymbols();
    syncOwnedCaptions(fSet, {}, {});
    bumpRevision();
}

static void copyAtomProperties(const Atom& src, Atom& dst) {
    dst.posZ = src.posZ;
    dst.isotope = src.isotope;
    dst.charge = src.charge;
    dst.radicalSpinCode = src.radicalSpinCode;
    dst.explicitHydrogens = src.explicitHydrogens;
    dst.nodeKind = src.nodeKind;
    dst.customLabel = src.customLabel;
    dst.stereoLabel = src.stereoLabel;
    dst.customFontFamily = src.customFontFamily;
    dst.customFontSizePt = src.customFontSizePt;
    dst.bold = src.bold;
    dst.italic = src.italic;
    dst.scriptMode = src.scriptMode;
    dst.autoSubscriptOverride = src.autoSubscriptOverride;
    dst.customColor = src.customColor;
    dst.highlightColor = src.highlightColor;
    dst.newmanRingRadiusPt = src.newmanRingRadiusPt;
    dst.atomMapNumber = src.atomMapNumber;
    dst.depthShade3D = src.depthShade3D;
    dst.ignoreValenceWarning = src.ignoreValenceWarning;
    dst.hideAutoStereo = src.hideAutoStereo;
}

ChemGraph ChemGraph::extractSubgraph(const GraphSelectionSet& sel) const {
    if (sel.empty()) return *this;

    ChemGraph sub;
    std::unordered_map<uint32_t, uint32_t> atomMap;
    std::unordered_map<uint32_t, uint32_t> bondMap;
    std::unordered_map<uint32_t, uint32_t> arrowMap;
    std::unordered_set<uint32_t> selAtomSet = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = findBond(bid)) {
            selAtomSet.insert(b->atomA);
            selAtomSet.insert(b->atomB);
        }
    }
    // Member closure: if a MultiAttachment / VariableAttachment node is selected, include its host attachment atoms!
    {
        std::vector<uint32_t> extraHosts;
        for (uint32_t aid : selAtomSet) {
            if (const Atom* a = findAtom(aid); a && a->nodeKind != SpecialNodeKind::StandardAtom) {
                for (uint32_t hid : a->attachmentAtomIds) {
                    if (findAtom(hid)) extraHosts.push_back(hid);
                }
            }
        }
        for (uint32_t hid : extraHosts) selAtomSet.insert(hid);
    }

    for (uint32_t oldId : selAtomSet) {
        if (const Atom* a = findAtom(oldId)) {
            uint32_t nid = sub.addAtom(a->pos, a->atomicNumber);
            if (Atom* ma = sub.findAtomMutable(nid)) {
                copyAtomProperties(*a, *ma);
            }
            atomMap[oldId] = nid;
        }
    }
    for (uint32_t oldId : selAtomSet) {
        const Atom* a = findAtom(oldId);
        if (!a || a->attachmentAtomIds.empty()) continue;
        if (Atom* ma = sub.findAtomMutable(atomMap[oldId])) {
            for (uint32_t hid : a->attachmentAtomIds) {
                if (atomMap.count(hid)) ma->attachmentAtomIds.push_back(atomMap[hid]);
            }
        }
    }
    for (const auto& b : bonds_) {
        if (selAtomSet.count(b.atomA) && selAtomSet.count(b.atomB)) {
            uint32_t nbid = sub.addBond(atomMap[b.atomA], atomMap[b.atomB], b.order, b.stereo);
            if (Bond* mb = sub.findBondMutable(nbid)) {
                mb->doubleAlign = b.doubleAlign;
                mb->stereoLabel = b.stereoLabel;
                mb->customLineWidthPt = b.customLineWidthPt;
                mb->customColor = b.customColor;
                mb->highlightColor = b.highlightColor;
                mb->zLayer = b.zLayer;
                mb->hideAutoStereo = b.hideAutoStereo;
            }
            bondMap[b.id] = nbid;
        }
    }
    for (const auto& rf : ringFills_) {
        bool allIn = !rf.atomIds.empty();
        std::vector<uint32_t> mapped;
        for (uint32_t aid : rf.atomIds) {
            if (!selAtomSet.count(aid)) { allIn = false; break; }
            mapped.push_back(atomMap[aid]);
        }
        if (allIn) sub.setOrUpdateRingFill(mapped, rf.color, rf.style);
    }
    for (const auto& sym : symbols_) {
        const uint32_t hostId = (sym.attachedAtomId != 0)
            ? sym.attachedAtomId
            : (!selAtomSet.empty() ? resolveSymbolHostAtomId(sym) : 0u);
        if ((hostId != 0 && selAtomSet.count(hostId)) || sel.symbols.count(sym.id)) {
            ChemSymbolAnnotation cs = sym;
            if (hostId != 0 && atomMap.count(hostId)) {
                // Anchor resolved host across subgraph extraction so Copy / Copy As SMILES / Paste
                // never loses or redirects formal charge when surrounding bond-length statistics change!
                cs.attachedAtomId = atomMap[hostId];
                if (sym.attachedAtomId == 0) {
                    if (const Atom* ha = findAtom(hostId)) {
                        cs.offsetFromAtom = sym.pos - ha->pos;
                    }
                    cs.attachedElementOccurrence = -1;
                    cs.attachedElementSymbol.clear();
                }
            } else {
                cs.attachedAtomId = 0;
            }
            sub.addSymbol(cs);
        }
    }
    for (uint32_t id : sel.arrows) {
        if (const auto* x = findArrow(id)) {
            arrowMap[id] = sub.addArrow(*x);
        }
    }
    std::unordered_map<uint32_t, uint32_t> curveMap;
    std::unordered_map<uint32_t, uint32_t> captionMap;
    for (uint32_t id : sel.curves)    if (const auto* x = findCurve(id))    curveMap[id] = sub.addCurve(*x);
    for (uint32_t id : sel.boxes)     if (const auto* x = findBox(id))      sub.addBox(*x);
    for (uint32_t id : sel.brackets)  if (const auto* x = findBracket(id))  sub.addBracket(*x);
    for (const auto& tc : captions_) {
        bool explicitSel = sel.captions.count(tc.id) > 0;
        bool ownerIncluded =
            (tc.ownerKind == CaptionOwnerKind::StereoAtom && atomMap.count(tc.ownerId)) ||
            (tc.ownerKind == CaptionOwnerKind::StereoBond && bondMap.count(tc.ownerId)) ||
            ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) && arrowMap.count(tc.ownerId));
        if (!explicitSel && !ownerIncluded) continue;
        TextCaption cp = tc;
        if (tc.ownerKind == CaptionOwnerKind::StereoAtom && atomMap.count(tc.ownerId)) {
            cp.ownerId = atomMap[tc.ownerId];
        } else if (tc.ownerKind == CaptionOwnerKind::StereoBond && bondMap.count(tc.ownerId)) {
            cp.ownerId = bondMap[tc.ownerId];
        } else if ((tc.ownerKind == CaptionOwnerKind::ArrowAbove || tc.ownerKind == CaptionOwnerKind::ArrowBelow) && arrowMap.count(tc.ownerId)) {
            cp.ownerId = arrowMap[tc.ownerId];
        } else {
            // Standalone copy of a caption without its owner -> paste as normal independent caption!
            cp.ownerKind = CaptionOwnerKind::None;
            cp.ownerId = 0;
            cp.isAutoText = false;
        }
        captionMap[tc.id] = sub.addCaption(cp);
    }
    for (uint32_t id : sel.orbitals)  if (const auto* x = findOrbital(id))  sub.addOrbital(*x);
    for (uint32_t id : sel.tlcPlates) if (const auto* x = findTlcPlate(id)) sub.addTlcPlate(*x);
    for (uint32_t id : sel.stoichiometryTables) {
        if (const auto* x = findStoichiometryTable(id)) {
            StoichiometryTableAnnotation cp = *x;
            auto remapArrowSrc = [&](uint32_t srcId, ReactionArrowSourceKind kind) -> uint32_t {
                if (srcId == 0) return 0;
                if (kind == ReactionArrowSourceKind::PenCurve) return curveMap.count(srcId) ? curveMap[srcId] : 0;
                if (kind == ReactionArrowSourceKind::TextCaption) return captionMap.count(srcId) ? captionMap[srcId] : 0;
                return arrowMap.count(srcId) ? arrowMap[srcId] : 0;
            };
            cp.sourceArrowId = remapArrowSrc(cp.sourceArrowId, cp.sourceArrowKind);
            if (cp.sourceArrowId == 0) cp.sourceArrowKind = ReactionArrowSourceKind::None;
            for (auto& r : cp.reactants) {
                std::vector<uint32_t> mapped;
                for (uint32_t aid : r.sourceAtomIds) if (atomMap.count(aid)) mapped.push_back(atomMap[aid]);
                r.sourceAtomIds = std::move(mapped);
            }
            for (auto& p : cp.products) {
                std::vector<uint32_t> mapped;
                for (uint32_t aid : p.sourceAtomIds) if (atomMap.count(aid)) mapped.push_back(atomMap[aid]);
                p.sourceAtomIds = std::move(mapped);
            }
            sub.addStoichiometryTable(std::move(cp));
        }
    }
    // Preserve source insertion order so overlapping equal-Z images keep exact visual stacking.
    for (const auto& im : images_) {
        if (sel.images.count(im.id)) {
            sub.addImage(im);
        }
    }
    return sub;
}

void ChemGraph::transformAllObjects(Vec2 srcCenter, float scaleX, float scaleY, float rotRad, Vec2 dstCenter) {
    if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || !std::isfinite(rotRad)) return;
    if (std::abs(scaleX) < 1e-4f || std::abs(scaleY) < 1e-4f) return;

    const float cs = std::cos(rotRad);
    const float sn = std::sin(rotRad);
    const float rotDeg = rotRad * (180.0f / kPi);
    const float avgScale = std::sqrt(std::abs(scaleX) * std::abs(scaleY));

    auto xformVec = [&](Vec2 v) -> Vec2 {
        const float sx = v.x * scaleX;
        const float sy = v.y * scaleY;
        return {sx * cs - sy * sn, sx * sn + sy * cs};
    };
    auto xformPt = [&](Vec2 p) -> Vec2 {
        return dstCenter + xformVec(p - srcCenter);
    };
    auto xformAxisAlignedRect = [&](const Rect2D& r) -> Rect2D {
        const Vec2 corners[4] = {
            xformPt({r.minX, r.minY}),
            xformPt({r.maxX, r.minY}),
            xformPt({r.maxX, r.maxY}),
            xformPt({r.minX, r.maxY})
        };
        Rect2D out{corners[0].x, corners[0].y, corners[0].x, corners[0].y};
        for (int i = 1; i < 4; ++i) out.include(corners[i]);
        return out;
    };

    for (auto& a : atoms_) {
        a.pos = xformPt(a.pos);
        a.posZ *= avgScale;
        if (a.customFontSizePt > 1.0f) a.customFontSizePt = std::max(2.0f, a.customFontSizePt * avgScale);
        if (a.newmanRingRadiusPt > 0.0f) a.newmanRingRadiusPt *= avgScale;
    }
    for (auto& b : bonds_) {
        if (b.customLineWidthPt) *b.customLineWidthPt = std::max(0.15f, *b.customLineWidthPt * avgScale);
    }
    for (auto& ar : arrows_) {
        ar.p0 = xformPt(ar.p0);
        ar.p1 = xformPt(ar.p1);
        ar.p2 = xformPt(ar.p2);
        ar.p3 = xformPt(ar.p3);
        if (ar.customLineWidthPt) *ar.customLineWidthPt = std::max(0.15f, *ar.customLineWidthPt * avgScale);
    }
    for (auto& cv : curves_) {
        for (auto& pt : cv.anchors) pt = xformPt(pt);
        cv.lineWidthPt = std::max(0.15f, cv.lineWidthPt * avgScale);
    }
    for (auto& bx : boxes_) {
        bx.rect = xformAxisAlignedRect(bx.rect);
        bx.lineWidthPt = std::max(0.15f, bx.lineWidthPt * avgScale);
    }
    for (auto& br : brackets_) {
        br.rect = xformAxisAlignedRect(br.rect);
        br.lineWidthPt = std::max(0.15f, br.lineWidthPt * avgScale);
    }
    for (auto& tc : captions_) {
        tc.pos = xformPt(tc.pos);
        tc.localOffsetPt = xformVec(tc.localOffsetPt);
        tc.fontSizePt = std::max(2.0f, tc.fontSizePt * avgScale);
        if (tc.wrapWidthPt > 0.5f) tc.wrapWidthPt = std::max(12.0f, tc.wrapWidthPt * avgScale);
        if (tc.boxHeightPt > 0.5f) tc.boxHeightPt = std::max(8.0f, tc.boxHeightPt * avgScale);
        tc.angleRad += rotRad;
    }
    for (auto& sym : symbols_) {
        sym.pos = xformPt(sym.pos);
        if (sym.attachedElementOccurrence >= 0) {
            sym.attachedElementRelOffsetPt = sym.attachedElementRelOffsetPt * avgScale;
        } else {
            sym.offsetFromAtom = xformVec(sym.offsetFromAtom);
            sym.angleRad += rotRad;
        }
        sym.sizePt = std::max(1.5f, sym.sizePt * avgScale);
        sym.lineWidthPt = std::max(0.15f, sym.lineWidthPt * avgScale);
    }
    syncAttachedSymbols();
    for (auto& ob : orbitals_) {
        ob.center = xformPt(ob.center);
        ob.angleRad += rotRad;
        ob.lengthPt = std::max(2.0f, ob.lengthPt * avgScale);
    }
    for (auto& tp : tlcPlates_) {
        tp.rect = xformAxisAlignedRect(tp.rect);
        for (auto& sp : tp.spots) sp.radiusPt = std::max(0.8f, sp.radiusPt * avgScale);
    }
    for (auto& st : stoichiometryTables_) {
        st.rect = xformAxisAlignedRect(st.rect);
        st.fontSizePt = std::max(2.0f, st.fontSizePt * avgScale);
        st.borderWidthPt = std::max(0.15f, st.borderWidthPt * avgScale);
    }
    for (auto& im : images_) {
        const Vec2 newCtr = xformPt(im.rect.center());
        const float hw = std::max(1.0f, im.rect.width() * 0.5f * std::abs(scaleX));
        const float hh = std::max(1.0f, im.rect.height() * 0.5f * std::abs(scaleY));
        im.rect = {newCtr.x - hw, newCtr.y - hh, newCtr.x + hw, newCtr.y + hh};
        im.rotationDeg = std::fmod(im.rotationDeg + rotDeg, 360.0f);
    }
    bumpRevision();
}

ChemGraph ChemGraph::extractSubgraph(const std::vector<uint32_t>& selectedAtoms,
                                     uint32_t selectedArrowId,
                                     uint32_t selectedBoxId,
                                     uint32_t selectedCurveId) const {
    GraphSelectionSet sel;
    sel.atoms.insert(selectedAtoms.begin(), selectedAtoms.end());
    if (selectedArrowId != 0) sel.arrows.insert(selectedArrowId);
    if (selectedBoxId != 0) sel.boxes.insert(selectedBoxId);
    if (selectedCurveId != 0) sel.curves.insert(selectedCurveId);
    return extractSubgraph(sel);
}

GraphSelectionSet ChemGraph::mergeSubgraphWithSelection(const ChemGraph& sub, Vec2 offsetPt) {
    GraphSelectionSet addedSel;
    std::unordered_map<uint32_t, uint32_t> atomMap;
    std::unordered_map<uint32_t, uint32_t> bondMap;
    std::unordered_map<uint32_t, uint32_t> arrowMap;
    for (const auto& a : sub.atoms()) {
        uint32_t nid = addAtom(a.pos + offsetPt, a.atomicNumber);
        if (Atom* ma = findAtomMutable(nid)) {
            copyAtomProperties(a, *ma);
        }
        atomMap[a.id] = nid;
        addedSel.atoms.insert(nid);
    }
    for (const auto& a : sub.atoms()) {
        if (a.attachmentAtomIds.empty()) continue;
        if (Atom* ma = findAtomMutable(atomMap[a.id])) {
            for (uint32_t hid : a.attachmentAtomIds) {
                if (atomMap.count(hid)) ma->attachmentAtomIds.push_back(atomMap[hid]);
            }
        }
    }
    for (const auto& b : sub.bonds()) {
        auto i0 = atomMap.find(b.atomA);
        auto i1 = atomMap.find(b.atomB);
        if (i0 != atomMap.end() && i1 != atomMap.end()) {
            uint32_t nbid = addBond(i0->second, i1->second, b.order, b.stereo);
            if (Bond* mb = findBondMutable(nbid)) {
                mb->doubleAlign = b.doubleAlign;
                mb->stereoLabel = b.stereoLabel;
                mb->customLineWidthPt = b.customLineWidthPt;
                mb->customColor = b.customColor;
                mb->highlightColor = b.highlightColor;
                mb->zLayer = b.zLayer;
                mb->hideAutoStereo = b.hideAutoStereo;
            }
            bondMap[b.id] = nbid;
            addedSel.bonds.insert(nbid);
        }
    }
    for (const auto& rf : sub.ringFills()) {
        std::vector<uint32_t> mapped;
        bool ok = true;
        for (uint32_t aid : rf.atomIds) {
            auto it = atomMap.find(aid);
            if (it == atomMap.end()) { ok = false; break; }
            mapped.push_back(it->second);
        }
        if (ok) setOrUpdateRingFill(mapped, rf.color, rf.style);
    }
    for (const auto& sym : sub.symbols()) {
        ChemSymbolAnnotation cs = sym;
        cs.pos += offsetPt;
        if (cs.attachedAtomId != 0 && atomMap.count(cs.attachedAtomId)) {
            cs.attachedAtomId = atomMap[cs.attachedAtomId];
        } else {
            cs.attachedAtomId = 0;
        }
        uint32_t nsid = addSymbol(cs);
        if (cs.attachedAtomId == 0) addedSel.symbols.insert(nsid);
    }
    for (const auto& ar : sub.arrows()) {
        ReactionArrow cp = ar;
        cp.p0 += offsetPt; cp.p1 += offsetPt; cp.p2 += offsetPt; cp.p3 += offsetPt;
        uint32_t narid = addArrow(cp);
        arrowMap[ar.id] = narid;
        addedSel.arrows.insert(narid);
    }
    std::unordered_map<uint32_t, uint32_t> curveMap;
    std::unordered_map<uint32_t, uint32_t> captionMap;
    for (const auto& cv : sub.curves()) {
        PenCurve cp = cv;
        for (auto& pt : cp.anchors) pt += offsetPt;
        uint32_t ncid = addCurve(cp);
        curveMap[cv.id] = ncid;
        addedSel.curves.insert(ncid);
    }
    for (const auto& bx : sub.boxes()) {
        FrameBox cp = bx;
        cp.rect.minX += offsetPt.x; cp.rect.maxX += offsetPt.x;
        cp.rect.minY += offsetPt.y; cp.rect.maxY += offsetPt.y;
        addedSel.boxes.insert(addBox(cp));
    }
    for (const auto& br : sub.brackets()) {
        BracketAnnotation cp = br;
        cp.rect.minX += offsetPt.x; cp.rect.maxX += offsetPt.x;
        cp.rect.minY += offsetPt.y; cp.rect.maxY += offsetPt.y;
        addedSel.brackets.insert(addBracket(cp));
    }
    for (const auto& tc : sub.captions()) {
        TextCaption cp = tc;
        cp.pos += offsetPt;
        if (cp.ownerKind == CaptionOwnerKind::StereoAtom) {
            if (atomMap.count(cp.ownerId)) cp.ownerId = atomMap[cp.ownerId];
            else { cp.ownerKind = CaptionOwnerKind::None; cp.ownerId = 0; }
        } else if (cp.ownerKind == CaptionOwnerKind::StereoBond) {
            if (bondMap.count(cp.ownerId)) cp.ownerId = bondMap[cp.ownerId];
            else { cp.ownerKind = CaptionOwnerKind::None; cp.ownerId = 0; }
        } else if (cp.ownerKind == CaptionOwnerKind::ArrowAbove || cp.ownerKind == CaptionOwnerKind::ArrowBelow) {
            if (arrowMap.count(cp.ownerId)) cp.ownerId = arrowMap[cp.ownerId];
            else { cp.ownerKind = CaptionOwnerKind::None; cp.ownerId = 0; }
        }
        uint32_t ncid = addCaption(cp);
        captionMap[tc.id] = ncid;
        if (cp.ownerKind == CaptionOwnerKind::None) addedSel.captions.insert(ncid);
    }
    for (const auto& ob : sub.orbitals()) {
        OrbitalAnnotation cp = ob;
        cp.center += offsetPt;
        addedSel.orbitals.insert(addOrbital(cp));
    }
    for (const auto& tp : sub.tlcPlates()) {
        TlcPlateAnnotation cp = tp;
        cp.rect.minX += offsetPt.x; cp.rect.maxX += offsetPt.x;
        cp.rect.minY += offsetPt.y; cp.rect.maxY += offsetPt.y;
        for (auto& sp : cp.spots) sp.id = 0;
        addedSel.tlcPlates.insert(addTlcPlate(cp));
    }
    for (const auto& st : sub.stoichiometryTables()) {
        StoichiometryTableAnnotation cp = st;
        cp.rect.minX += offsetPt.x; cp.rect.maxX += offsetPt.x;
        cp.rect.minY += offsetPt.y; cp.rect.maxY += offsetPt.y;
        if (cp.sourceArrowId != 0) {
            if (cp.sourceArrowKind == ReactionArrowSourceKind::PenCurve) {
                cp.sourceArrowId = curveMap.count(cp.sourceArrowId) ? curveMap[cp.sourceArrowId] : 0;
            } else if (cp.sourceArrowKind == ReactionArrowSourceKind::TextCaption) {
                cp.sourceArrowId = captionMap.count(cp.sourceArrowId) ? captionMap[cp.sourceArrowId] : 0;
            } else {
                cp.sourceArrowId = arrowMap.count(cp.sourceArrowId) ? arrowMap[cp.sourceArrowId] : 0;
            }
            if (cp.sourceArrowId == 0) cp.sourceArrowKind = ReactionArrowSourceKind::None;
        }
        for (auto& r : cp.reactants) {
            std::vector<uint32_t> mapped;
            for (uint32_t aid : r.sourceAtomIds) if (atomMap.count(aid)) mapped.push_back(atomMap[aid]);
            r.sourceAtomIds = std::move(mapped);
        }
        for (auto& p : cp.products) {
            std::vector<uint32_t> mapped;
            for (uint32_t aid : p.sourceAtomIds) if (atomMap.count(aid)) mapped.push_back(atomMap[aid]);
            p.sourceAtomIds = std::move(mapped);
        }
        addedSel.stoichiometryTables.insert(addStoichiometryTable(cp));
    }
    for (const auto& im : sub.images()) {
        CanvasImageAnnotation cp = im;
        cp.rect.minX += offsetPt.x; cp.rect.maxX += offsetPt.x;
        cp.rect.minY += offsetPt.y; cp.rect.maxY += offsetPt.y;
        addedSel.images.insert(addImage(cp));
    }
    return addedSel;
}

std::vector<uint32_t> ChemGraph::mergeSubgraph(const ChemGraph& sub, Vec2 offsetPt) {
    GraphSelectionSet sel = mergeSubgraphWithSelection(sub, offsetPt);
    return std::vector<uint32_t>(sel.atoms.begin(), sel.atoms.end());
}

Rect2D ChemGraph::computeBounds(const StyleSheet* style, bool globalAutoSubscript) const {
    bool init = false;
    Rect2D r{};
    const std::string defaultFontFam = (style && !style->fontFamily.empty()) ? style->fontFamily : "Arial";
    auto addPt = [&](Vec2 p) {
        if (!init) { r = {p.x, p.y, p.x, p.y}; init = true; }
        else r.include(p);
    };
    for (const auto& a : atoms_) {
        addPt(a.pos);
        std::string lbl;
        AtomAnchorLayout anchor;
        if (formatAtomLabel(a.id, lbl, nullptr, &anchor) && !lbl.empty()) {
            if (anchor.stackedHydrogenSide != 0) {
                Rect2D box = estimateAtomLabelRect(*this, a);
                addPt({box.minX, box.minY});
                addPt({box.maxX, box.maxY});
                continue;
            }
            float fs = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : 10.0f;
            float w = float(stripChemMarkup(lbl).size()) * fs * 0.62f;
            addPt({a.pos.x - w, a.pos.y - fs * 0.7f});
            addPt({a.pos.x + w, a.pos.y + fs * 0.7f});
        }
    }
    for (const auto& ar : arrows_) {
        Rect2D ab = estimateArrowBounds(ar);
        addPt({ab.minX, ab.minY});
        addPt({ab.maxX, ab.maxY});
    }
    for (const auto& cv : curves_) { for (const auto& p : cv.anchors) addPt(p); }
    for (const auto& bx : boxes_) { addPt({bx.rect.minX, bx.rect.minY}); addPt({bx.rect.maxX, bx.rect.maxY}); }
    for (const auto& br : brackets_) { addPt({br.rect.minX, br.rect.minY}); addPt({br.rect.maxX + 10.0f, br.rect.maxY}); }
    for (const auto& s : symbols_) {
        float sr = std::max(4.5f, s.sizePt * 0.55f);
        addPt({s.pos.x - sr, s.pos.y - sr});
        addPt({s.pos.x + sr, s.pos.y + sr});
    }
    for (const auto& tc : captions_) {
        Rect2D cb = estimateCaptionWorldBounds(tc, defaultFontFam, globalAutoSubscript);
        addPt({cb.minX - 2.0f, cb.minY - 2.0f});
        addPt({cb.maxX + 2.0f, cb.maxY + 2.0f});
    }
    for (const auto& ob : orbitals_) {
        addPt({ob.center.x - ob.lengthPt, ob.center.y - ob.lengthPt});
        addPt({ob.center.x + ob.lengthPt, ob.center.y + ob.lengthPt});
    }
    for (const auto& tp : tlcPlates_) {
        addPt({tp.rect.minX - 6.0f, tp.rect.minY - (tp.eluentText.empty() ? 4.0f : 14.0f)});
        addPt({tp.rect.maxX + 28.0f, tp.rect.maxY + 14.0f});
    }
    for (const auto& st : stoichiometryTables_) {
        Rect2D tb = computeStoichiometryTableLayout(st, "Arial").totalBoundsWithHeaders;
        addPt({tb.minX - 4.0f, tb.minY - 2.0f});
        addPt({tb.maxX + 4.0f, tb.maxY + 4.0f});
    }
    for (const auto& im : images_) {
        Rect2D ib = im.rotatedWorldBounds();
        if (ib.isValid()) {
            addPt({ib.minX, ib.minY});
            addPt({ib.maxX, ib.maxY});
        }
    }
    if (!init) return {0.0f, 0.0f, 200.0f, 150.0f};
    return r.expanded(16.0f);
}

bool ChemGraph::hasAnyDrawableContent() const {
    return !atoms_.empty() || !bonds_.empty() || !arrows_.empty() || !curves_.empty() ||
           !boxes_.empty() || !brackets_.empty() || !captions_.empty() || !symbols_.empty() ||
           !orbitals_.empty() || !tlcPlates_.empty() || !stoichiometryTables_.empty() ||
           !ringFills_.empty() || !images_.empty();
}

bool ChemGraph::hasContentInRect(const Rect2D& rect, const StyleSheet* style) const {
    if (!rect.isValid()) return false;
    auto ptIn = [&](Vec2 p) { return rect.contains(p); };
    auto boxHits = [&](const Rect2D& b) { return b.isValid() && b.intersects(rect); };
    const float defaultFontSizePt = (style && style->fontSizePt > 1.0f) ? style->fontSizePt : 10.0f;
    const std::string defaultFontFam = (style && !style->fontFamily.empty()) ? style->fontFamily : "Arial";
    auto measureTextWidthPt = [&](const std::string& markup,
                                  float fontSizePt,
                                  bool autoSub = true,
                                  const std::string& famOverride = {},
                                  bool baseBold = false,
                                  bool baseItalic = false,
                                  int* outLineCount = nullptr) -> float {
        if (outLineCount) *outLineCount = 0;
        if (markup.empty()) return 0.0f;
        const QString rawQ = QString::fromUtf8(markup.data(), static_cast<qsizetype>(markup.size()));
        const QStringList lines = rawQ.split(QLatin1Char('\n'));
        if (outLineCount) *outLineCount = std::max(1, int(lines.size()));
        if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr) {
            constexpr double kScale = 8.0;
            const QString qFam = QString::fromStdString(famOverride.empty() ? defaultFontFam : famOverride);
            double maxW = 0.0;
            for (const QString& ln : lines) {
                const auto runs = parseChemRichTextLine(ln.toStdString(), baseBold, baseItalic, TextScriptMode::Normal, autoSub);
                double lineW = 0.0;
                for (const auto& r : runs) {
                    const QString qstr = QString::fromUtf8(r.utf8Text.data(), static_cast<qsizetype>(r.utf8Text.size()));
                    if (qstr.isEmpty()) continue;
                    const float sc = (r.script == TextScriptMode::Normal) ? 1.0f : 0.72f;
                    QFont f(qFam);
                    f.setPixelSize(std::max(12, int(std::round(double(fontSizePt) * double(sc) * kScale))));
                    f.setBold(r.bold);
                    f.setItalic(r.italic);
                    QFontMetricsF fm(f);
                    const double pxSz = double(fontSizePt) * double(sc) * kScale;
                    double unkernedW = 0.0;
                    for (const uint cp : qstr.toUcs4()) {
                        const char32_t c32 = static_cast<char32_t>(cp);
                        const QString g = QString::fromUcs4(&c32, 1);
                        const double adv = fm.horizontalAdvance(g);
                        const double defAdv = ((cp >= 0x2E80u) ? 1.0 : 0.55) * pxSz;
                        unkernedW += (adv > 0.05 * pxSz) ? adv : defAdv;
                    }
                    const double runW = std::max({fm.horizontalAdvance(qstr), fm.tightBoundingRect(qstr).width(), unkernedW});
                    lineW += runW / kScale;
                }
                maxW = std::max(maxW, lineW);
            }
            return float(maxW);
        }
        const std::string clean = stripChemMarkup(markup);
        if (clean.empty()) return 0.0f;
        float maxEm = 0.0f, curEm = 0.0f;
        for (unsigned char uch : clean) {
            if (uch == '\n') { maxEm = std::max(maxEm, curEm); curEm = 0.0f; continue; }
            if (uch < 0x80) curEm += 0.98f;
            else if ((uch & 0xC0) != 0x80) curEm += (uch >= 0xE0) ? 1.08f : 0.92f;
        }
        maxEm = std::max(maxEm, curEm);
        return std::max(maxEm, 1.0f) * fontSizePt;
    };
    auto segmentHitsRect = [&](Vec2 a, Vec2 b, float pad) {
        const Rect2D expanded = rect.expanded(pad);
        if (expanded.contains(a) || expanded.contains(b)) return true;
        Rect2D segBox{std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)};
        if (!segBox.intersects(expanded)) return false;
        // Liang-Barsky segment vs axis-aligned rectangle intersection
        float t0 = 0.0f, t1 = 1.0f;
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float p[4] = {-dx, dx, -dy, dy};
        const float q[4] = {a.x - expanded.minX, expanded.maxX - a.x,
                            a.y - expanded.minY, expanded.maxY - a.y};
        for (int i = 0; i < 4; ++i) {
            if (std::abs(p[i]) < 1e-6f) {
                if (q[i] < 0.0f) return false;
            } else {
                const float r = q[i] / p[i];
                if (p[i] < 0.0f) {
                    if (r > t1) return false;
                    if (r > t0) t0 = r;
                } else {
                    if (r < t0) return false;
                    if (r < t1) t1 = r;
                }
            }
        }
        return t0 <= t1;
    };

    for (const auto& a : atoms_) {
        if (ptIn(a.pos)) return true;
        Rect2D lblBox = estimateAtomLabelRect(*this, a, defaultFontSizePt);
        std::string lblText;
        AtomLabelAlign al = AtomLabelAlign::Center;
        AtomAnchorLayout anc;
        if (formatAtomLabel(a.id, lblText, &al, &anc)) {
            const float atomFs = (a.customFontSizePt > 1.0f) ? a.customFontSizePt : defaultFontSizePt;
            const std::string& atomFam = a.customFontFamily.empty() ? defaultFontFam : a.customFontFamily;
            const float measuredW = measureTextWidthPt(
                lblText, atomFs, a.autoSubscriptOverride.value_or(true), atomFam, a.bold, a.italic);
            const float hh = atomFs * 0.65f + 1.5f;
            Rect2D measBox{};
            if (al == AtomLabelAlign::FirstAtomAnchor) {
                measBox = {a.pos.x - atomFs * 0.45f, a.pos.y - hh, a.pos.x + measuredW + 1.5f, a.pos.y + hh};
            } else if (al == AtomLabelAlign::LastAtomAnchor) {
                measBox = {a.pos.x - measuredW - 1.5f, a.pos.y - hh, a.pos.x + atomFs * 0.45f, a.pos.y + hh};
            } else {
                const float hw = measuredW * 0.5f + 1.5f;
                measBox = {a.pos.x - hw, a.pos.y - hh, a.pos.x + hw, a.pos.y + hh};
            }
            if (anc.stackedHydrogenSide != 0) {
                if (anc.stackedHydrogenSide < 0) measBox.minY -= atomFs * 1.15f;
                else measBox.maxY += atomFs * 1.15f;
            }
            if (lblBox.isValid()) {
                lblBox.include({measBox.minX, measBox.minY});
                lblBox.include({measBox.maxX, measBox.maxY});
            } else {
                lblBox = measBox;
            }
        }
        if (boxHits(lblBox)) return true;
    }
    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        const float bw = b.customLineWidthPt.value_or(style ? style->lineWidthPt : 0.6f);
        if (a0 && a1 && segmentHitsRect(a0->pos, a1->pos, std::max(2.5f, bw * 1.5f))) return true;
    }
    for (const auto& ar : arrows_) {
        const float pad = std::max(2.0f, ar.customLineWidthPt.value_or(style ? style->lineWidthPt : 0.6f) * 0.5f + 2.0f);
        if (boxHits(estimateArrowBounds(ar).expanded(pad))) return true;
    }
    for (const auto& cv : curves_) {
        if (cv.anchors.empty()) continue;
        Rect2D b{cv.anchors[0].x, cv.anchors[0].y, cv.anchors[0].x, cv.anchors[0].y};
        for (const auto& p : cv.anchors) b.include(p);
        if (boxHits(b.expanded(std::max(1.5f, cv.lineWidthPt * 0.5f)))) return true;
    }
    for (const auto& bx : boxes_) {
        if (boxHits(bx.rect.expanded(std::max(1.5f, bx.lineWidthPt * 0.5f)))) return true;
    }
    for (const auto& br : brackets_) {
        Rect2D brBox = br.rect.expanded(std::max(2.0f, br.lineWidthPt * 0.5f));
        const float subFs = std::max(8.5f, defaultFontSizePt * 0.92f);
        if (!br.topRightSuperscript.empty()) {
            const float wSup = measureTextWidthPt(br.topRightSuperscript, subFs, false);
            brBox.include({br.rect.maxX + 2.5f + wSup + 2.0f, br.rect.minY - subFs * 0.6f});
            brBox.include({br.rect.maxX + 2.5f + wSup + 2.0f, br.rect.minY + 5.0f + subFs * 0.4f});
        }
        if (!br.bottomRightSubscript.empty()) {
            const float wSub = measureTextWidthPt(br.bottomRightSubscript, subFs, false);
            brBox.include({br.rect.maxX + 2.5f + wSub + 2.0f, br.rect.maxY - subFs * 0.8f});
            brBox.include({br.rect.maxX + 2.5f + wSub + 2.0f, br.rect.maxY + 1.0f + subFs * 0.5f});
        }
        if (boxHits(brBox)) return true;
    }
    for (const auto& s : symbols_) {
        float sr = std::max(4.5f, s.sizePt * 0.55f);
        if (boxHits({s.pos.x - sr, s.pos.y - sr, s.pos.x + sr, s.pos.y + sr})) return true;
    }
    for (const auto& tc : captions_) {
        Rect2D capWorld = estimateCaptionWorldBounds(tc, defaultFontFam, true);
        if (boxHits(capWorld.expanded(1.5f))) return true;
    }
    for (const auto& ob : orbitals_) {
        if (boxHits({ob.center.x - ob.lengthPt, ob.center.y - ob.lengthPt,
                     ob.center.x + ob.lengthPt, ob.center.y + ob.lengthPt})) return true;
    }
    for (const auto& tp : tlcPlates_) {
        // Compute full rendered TLC plate bounds using exact QFontMetricsF and spot capsule end radii.
        Rect2D tb = tp.rect.expanded(1.5f);
        if (!tp.eluentText.empty()) {
            const float hw = measureTextWidthPt(tp.eluentText, 7.0f) * 0.5f + 2.0f;
            const float cx = tp.rect.center().x;
            tb.include({cx - hw, tp.rect.minY - 12.8f});
            tb.include({cx + hw, tp.rect.minY});
        }
        const int lanes = std::max(1, tp.numLanes);
        for (int li = 0; li < lanes && li < int(tp.laneCaptions.size()); ++li) {
            if (tp.laneCaptions[size_t(li)].empty()) continue;
            const float xLane = tp.rect.minX + tp.rect.width() * (float(li) + 0.5f) / float(lanes);
            const float hw = measureTextWidthPt(tp.laneCaptions[size_t(li)], 7.2f) * 0.5f + 2.0f;
            tb.include({xLane - hw, tp.rect.maxY + 2.0f});
            tb.include({xLane + hw, tp.rect.maxY + 13.8f});
        }
        const float yBase = tp.rect.minY + tp.rect.height() * tp.baselineRatio;
        const float yFront = tp.rect.minY + tp.rect.height() * tp.solventFrontRatio;
        for (const auto& sp : tp.spots) {
            const int li = std::clamp(sp.laneIndex, 0, lanes - 1);
            const float x = tp.rect.minX + tp.rect.width() * (float(li) + 0.5f) / float(lanes);
            const float y = yBase - std::clamp(sp.rf, 0.0f, 1.0f) * (yBase - yFront);
            const float strokePad = sp.hollowUv ? 0.5f : 0.0f;
            const float tailDown = (sp.tailing > 0.05f)
                ? (sp.radiusPt * (1.5f + sp.tailing * 2.2f) + sp.radiusPt * 0.25f + strokePad)
                : (sp.radiusPt + strokePad);
            tb.include({x - sp.radiusPt - strokePad - 1.0f, y - sp.radiusPt - strokePad - 1.0f});
            tb.include({x + sp.radiusPt + strokePad + 1.0f, y + tailDown + 1.0f});
            if (tp.showRfLabels && sp.showRf) {
                std::ostringstream oss;
                oss << std::fixed << std::setprecision(std::clamp(sp.rfDecimals, 2, 4)) << "<i>R</i><sub>f</sub>=" << sp.rf;
                const float rfW = measureTextWidthPt(oss.str(), 6.6f, false) + 2.0f;
                tb.include({x + sp.radiusPt + 2.2f, y - 4.0f});
                tb.include({x + sp.radiusPt + 2.2f + rfW, y + 6.8f});
            }
        }
        if (boxHits(tb)) return true;
    }
    for (const auto& st : stoichiometryTables_) {
        const std::string& fam = st.fontFamily.empty() ? defaultFontFam : st.fontFamily;
        Rect2D tb = computeStoichiometryTableLayout(st, fam).totalBoundsWithHeaders;
        if (boxHits(tb)) return true;
    }
    for (const auto& im : images_) {
        if (boxHits(im.rotatedWorldBounds())) return true;
    }
    for (const auto& rf : ringFills_) {
        if (rf.atomIds.empty()) continue;
        Rect2D b{1e9f, 1e9f, -1e9f, -1e9f};
        for (uint32_t aid : rf.atomIds) {
            if (const Atom* a = findAtom(aid)) b.include(a->pos);
        }
        if (boxHits(b)) return true;
    }
    return false;
}

std::vector<uint32_t> ChemGraph::findSmallestRingForBond(uint32_t bondId) const {
    const Bond* b = findBond(bondId);
    if (!b) return {};

    std::unordered_map<uint32_t, uint32_t> parent;
    std::unordered_map<uint32_t, int> depth;
    std::queue<uint32_t> q;
    parent[b->atomA] = 0;
    depth[b->atomA] = 0;
    q.push(b->atomA);

    bool found = false;
    while (!q.empty()) {
        uint32_t cur = q.front();
        q.pop();
        if (cur == b->atomB) { found = true; break; }
        if (depth[cur] >= 9) continue;
        for (uint32_t incId : incidentBonds(cur)) {
            if (incId == bondId) continue;
            const Bond* eb = findBond(incId);
            if (!eb) continue;
            uint32_t nxt = (eb->atomA == cur) ? eb->atomB : eb->atomA;
            if (parent.find(nxt) == parent.end()) {
                parent[nxt] = cur;
                depth[nxt] = depth[cur] + 1;
                q.push(nxt);
            }
        }
    }
    if (!found) return {};

    std::vector<uint32_t> cycle;
    uint32_t cur = b->atomB;
    while (cur != 0) {
        cycle.push_back(cur);
        cur = parent[cur];
    }
    return (cycle.size() >= 3) ? cycle : std::vector<uint32_t>{};
}

std::vector<uint32_t> ChemGraph::findSmallestRingContainingPoint(Vec2 posPt) const {
    std::vector<uint32_t> bestRing;
    float bestAbsArea = 1e30f;

    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        if (!a0 || distanceSq(a0->pos, posPt) > 120.0f * 120.0f) continue;

        std::vector<uint32_t> cyc = findSmallestRingForBond(b.id);
        if (cyc.size() < 3) continue;

        std::vector<Vec2> poly;
        poly.reserve(cyc.size());
        for (uint32_t aid : cyc) {
            if (const Atom* a = findAtom(aid)) poly.push_back(a->pos);
        }
        if (poly.size() == cyc.size() && isPointInsidePolygon(posPt, poly)) {
            float area = std::abs(polygonSignedArea(poly));
            if (area > 1.0f && area < bestAbsArea) {
                bestAbsArea = area;
                bestRing = std::move(cyc);
            }
        }
    }
    return bestRing;
}

std::vector<std::vector<uint32_t>> ChemGraph::findAromaticSixRings() const {
    std::vector<std::vector<uint32_t>> out;
    for (const auto& b : bonds_) {
        if (b.order != BondOrder::Aromatic) continue;
        auto cyc = findSmallestRingForBond(b.id);
        if (cyc.size() != 6) continue;
        bool allArom = true;
        for (size_t i = 0; i < 6; ++i) {
            const Bond* rb = findBondBetween(cyc[i], cyc[(i + 1) % 6]);
            if (!rb || rb->order != BondOrder::Aromatic) { allArom = false; break; }
        }
        if (!allArom) continue;
        bool dup = false;
        for (const auto& ex : out) {
            if (sameRingSet(ex, cyc)) { dup = true; break; }
        }
        if (!dup) out.push_back(std::move(cyc));
    }
    return out;
}

bool ChemGraph::toggleAromaticCircleForRing(const std::vector<uint32_t>& ringAtoms) {
    if (ringAtoms.size() != 6) return false;
    int aromCount = 0;
    int doubleCount = 0;
    int singleCount = 0;
    for (size_t i = 0; i < 6; ++i) {
        const Bond* rb = findBondBetween(ringAtoms[i], ringAtoms[(i + 1) % 6]);
        if (!rb) return false;
        if (rb->order == BondOrder::Aromatic) ++aromCount;
        else if (rb->order == BondOrder::Double) ++doubleCount;
        else if (rb->order == BondOrder::Single) ++singleCount;
    }
    // Only toggle between Kekule benzene (3 double + 3 single) and Thiele aromatic circle (6 aromatic);
    // NEVER convert saturated cyclohexane (6 single) into benzene!
    const bool currentlyCircle = (aromCount == 6);
    const bool isKekuleBenzene = (doubleCount == 3 && singleCount == 3);
    if (!currentlyCircle && !isKekuleBenzene) return false;

    for (size_t i = 0; i < 6; ++i) {
        Bond* rb = findBondBetweenMutable(ringAtoms[i], ringAtoms[(i + 1) % 6]);
        if (!rb) continue;
        rb->stereo = BondStereo::Plain;
        if (currentlyCircle) {
            rb->order = (i % 2 == 0) ? BondOrder::Double : BondOrder::Single;
        } else {
            rb->order = BondOrder::Aromatic;
        }
    }
    bumpRevision();
    return true;
}

std::vector<Vec2> ChemGraph::preferredSproutDirections(uint32_t fromAtomId, BondOrder newOrder) const {
    std::vector<Vec2> dirs;
    const Atom* a = findAtom(fromAtomId);
    if (!a) {
        dirs.push_back({std::cos(-30.0f * kDegToRad), std::sin(-30.0f * kDegToRad)});
        return dirs;
    }

    auto nbs = neighborAtoms(fromAtomId);
    if (nbs.empty()) {
        dirs.push_back({std::cos(-30.0f * kDegToRad), std::sin(-30.0f * kDegToRad)});
        for (int k = 1; k < 12; ++k) {
            float deg = -30.0f + float(k) * 30.0f;
            dirs.push_back({std::cos(deg * kDegToRad), std::sin(deg * kDegToRad)});
        }
        return dirs;
    }

    if (nbs.size() == 1) {
        const Atom* nb = findAtom(nbs[0]);
        Vec2 incoming = (a->pos - nb->pos).normalized();
        const Bond* incBond = findBondBetween(fromAtomId, nbs[0]);

        if (incBond && (incBond->order == BondOrder::Triple ||
                        (incBond->order == BondOrder::Double && newOrder == BondOrder::Double))) {
            dirs.push_back(incoming);
            dirs.push_back(incoming.rotated(+60.0f * kDegToRad));
            dirs.push_back(incoming.rotated(-60.0f * kDegToRad));
            return dirs;
        }

        Vec2 cand1 = incoming.rotated(+60.0f * kDegToRad);
        Vec2 cand2 = incoming.rotated(-60.0f * kDegToRad);

        bool hasGrandparent = false;
        for (uint32_t gId : neighborAtoms(nbs[0])) {
            if (gId == fromAtomId) continue;
            if (const Atom* gp = findAtom(gId)) {
                hasGrandparent = true;
                Vec2 prevVec = (nb->pos - gp->pos).normalized();
                if (cand1.dot(prevVec) >= cand2.dot(prevVec)) {
                    dirs.push_back(cand1); dirs.push_back(cand2);
                } else {
                    dirs.push_back(cand2); dirs.push_back(cand1);
                }
                break;
            }
        }

        if (!hasGrandparent) {
            float absX1 = std::abs(cand1.x);
            float absX2 = std::abs(cand2.x);
            bool pick1 = (std::abs(absX1 - absX2) > 0.08f)
                ? (absX1 > absX2)
                : ((cand1.x > cand2.x) || (std::abs(cand1.x - cand2.x) <= 0.05f && cand1.y < cand2.y));
            if (pick1) { dirs.push_back(cand1); dirs.push_back(cand2); }
            else { dirs.push_back(cand2); dirs.push_back(cand1); }
        }
        dirs.push_back(incoming);
        return dirs;
    }

    if (nbs.size() == 2) {
        const Atom* nb0 = findAtom(nbs[0]);
        const Atom* nb1 = findAtom(nbs[1]);
        if (nb0 && nb1) {
            Vec2 u0 = (nb0->pos - a->pos).normalized();
            Vec2 u1 = (nb1->pos - a->pos).normalized();
            Vec2 sum = u0 + u1;
            Vec2 outwardBisector = (sum.lengthSq() > 1e-4f) ? (sum * -1.0f).normalized() : u0.perp();
            dirs.push_back(outwardBisector);
            dirs.push_back(outwardBisector.rotated(-30.0f * kDegToRad));
            dirs.push_back(outwardBisector.rotated(+30.0f * kDegToRad));
            return dirs;
        }
    }

    std::vector<float> angles;
    for (uint32_t nbId : nbs) {
        if (const Atom* nb = findAtom(nbId)) {
            Vec2 d = nb->pos - a->pos;
            angles.push_back(std::atan2(d.y, d.x));
        }
    }
    std::sort(angles.begin(), angles.end());

    // "Crowding" vector: where the second shell (neighbours of neighbours, e.g. the rest of a ring) lies.
    // Used to break ties between equal angular gaps so a new bond never points into a ring.
    Vec2 crowd{0.0f, 0.0f};
    for (uint32_t nbId : nbs) {
        for (uint32_t nn : neighborAtoms(nbId)) {
            if (nn == fromAtomId) continue;
            if (const Atom* q = findAtom(nn)) {
                Vec2 d = q->pos - a->pos;
                float l = d.length();
                if (l > 1e-3f) crowd = crowd + d / l;
            }
        }
    }

    // Gaps are bucketed to 2 degrees: three "equal" 120-degree gaps differ only by float noise, and that
    // noise is platform-dependent (ARM64 clang contracts to FMA, x86 GCC does not). Sorting raw floats with
    // the unstable std::sort therefore picked a different direction on macOS than on Linux.
    struct GapCand { int gapKey; float crowdDot; Vec2 dir; };
    constexpr float kGapBucketRad = 2.0f * kDegToRad;
    std::vector<GapCand> cands;
    for (size_t i = 0; i < angles.size(); ++i) {
        float a0 = angles[i];
        float a1 = (i + 1 < angles.size()) ? angles[i + 1] : (angles[0] + 2.0f * kPi);
        float gap = a1 - a0;
        float mid = a0 + gap * 0.5f;
        Vec2 dir{std::cos(mid), std::sin(mid)};
        cands.push_back({int(std::lround(gap / kGapBucketRad)), dir.dot(crowd), dir});
    }
    std::sort(cands.begin(), cands.end(), [](const GapCand& x, const GapCand& y) {
        if (x.gapKey != y.gapKey) return x.gapKey > y.gapKey; // widest gap first
        return x.crowdDot < y.crowdDot;                       // then away from the crowded side
    });
    for (const auto& c : cands) dirs.push_back(c.dir);
    return dirs;
}

Vec2 ChemGraph::computeSproutDirection(uint32_t fromAtomId,
                                       std::optional<Vec2> cursorHintPt,
                                       BondOrder newOrder) const {
    auto cands = preferredSproutDirections(fromAtomId, newOrder);
    if (cands.empty()) return {std::cos(-30.0f * kDegToRad), std::sin(-30.0f * kDegToRad)};

    const Atom* a = findAtom(fromAtomId);
    if (!a || !cursorHintPt.has_value()) return cands[0];

    Vec2 offset = *cursorHintPt - a->pos;
    float dist = offset.length();
    if (dist < 3.2f) return cands[0];

    Vec2 cursorDir = offset / dist;
    Vec2 best = cands[0];
    float bestDot = -2.0f;
    for (size_t i = 0; i < cands.size(); ++i) {
        float score = cands[i].dot(cursorDir) + ((i == 0) ? 0.14f : 0.0f);
        if (score > bestDot) {
            bestDot = score;
            best = cands[i];
        }
    }
    return best;
}

uint32_t ChemGraph::sproutBond(uint32_t fromAtomId,
                               BondOrder order,
                               float bondLengthPt,
                               BondStereo stereo,
                               std::optional<Vec2> cursorHintPt) {
    const Atom* a = findAtom(fromAtomId);
    if (!a) return 0;

    auto nbs = neighborAtoms(fromAtomId);
    if (nbs.size() == 3 && order == BondOrder::Single) {
        for (int i = 0; i < 3; ++i) {
            const Bond* b = findBondBetween(fromAtomId, nbs[size_t(i)]);
            if (b && b->order == BondOrder::Single && neighborAtoms(nbs[size_t(i)]).size() == 1) {
                int i1 = (i + 1) % 3;
                int i2 = (i + 2) % 3;
                const Atom* nbT = findAtom(nbs[size_t(i)]);
                const Atom* nb1 = findAtom(nbs[size_t(i1)]);
                const Atom* nb2 = findAtom(nbs[size_t(i2)]);
                if (nbT && nb1 && nb2) {
                    Vec2 u1 = (nb1->pos - a->pos).normalized();
                    Vec2 u2 = (nb2->pos - a->pos).normalized();
                    Vec2 sum = u1 + u2;
                    if (sum.lengthSq() > 0.08f) {
                        Vec2 bisector = (sum * -1.0f).normalized();
                        Vec2 uT = (nbT->pos - a->pos).normalized();
                        if (uT.dot(bisector) > 0.94f) {
                            float existingLen = distance(a->pos, nbT->pos);
                            Vec2 forkA = bisector.rotated(-30.0f * kDegToRad);
                            Vec2 forkB = bisector.rotated(+30.0f * kDegToRad);
                            if (Atom* mutTerm = findAtomMutable(nbs[size_t(i)])) {
                                mutTerm->pos = a->pos + forkA * existingLen;
                            }
                            uint32_t newId = addOrMergeAtom(a->pos + forkB * bondLengthPt, bondLengthPt * 0.25f, 6);
                            if (newId != fromAtomId) {
                                addBond(fromAtomId, newId, order, stereo);
                                return newId;
                            }
                        }
                    }
                }
            }
        }
    }

    Vec2 dir = computeSproutDirection(fromAtomId, cursorHintPt, order);
    Vec2 targetPos = a->pos + dir * bondLengthPt;
    uint32_t dstAtom = addOrMergeAtom(targetPos, bondLengthPt * 0.28f, 6);
    if (dstAtom == fromAtomId) return 0;
    addBond(fromAtomId, dstAtom, order, stereo);
    return dstAtom;
}

void ChemGraph::addRingBonds(const std::vector<uint32_t>& ring, bool aromatic) {
    const size_t n = ring.size();
    std::vector<uint32_t> newBonds(n);
    for (size_t i = 0; i < n; ++i) {
        uint32_t u = ring[i], v = ring[(i + 1) % n];
        if (!findBondBetween(u, v))
            newBonds[i] = addBond(u, v, BondOrder::Single, BondStereo::Plain);
    }
    if (!aromatic || (n != 5 && n != 6)) return;

    // Complete the sigma skeleton first. Each available atom can contribute to one
    // new double bond. Shared bonds and atoms already carrying a pi bond are fixed.
    std::vector<bool> available(n);
    for (size_t i = 0; i < n; ++i) {
        auto incident = incidentBonds(ring[i]);
        available[i] = implicitHydrogens(ring[i]) > 0 &&
            std::all_of(incident.begin(), incident.end(), [&](uint32_t id) {
                const Bond& b = *findBond(id);
                return b.order <= BondOrder::Single && b.stereo != BondStereo::BoldAndThinDouble &&
                       b.stereo != BondStereo::CrossedDouble && b.stereo != BondStereo::PartialDouble &&
                       b.stereo != BondStereo::DoubleResonance;
            });
    }
    // A blocked edge breaks the cycle into paths. Pairing from a path endpoint
    // gives a maximum matching, independent of the shared edge's Kekulé phase.
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!newBonds[i] || !available[i] || !available[(i + 1) % n]) {
            start = (i + 1) % n;
            break;
        }
    }
    for (size_t k = 0; k < n; ++k) {
        size_t i = (start + k) % n, j = (i + 1) % n;
        if (newBonds[i] && available[i] && available[j]) {
            findBondMutable(newBonds[i])->order = BondOrder::Double;
            available[i] = available[j] = false;
        }
    }
}

std::vector<uint32_t> ChemGraph::addStandaloneRing(Vec2 center, int ringSize, bool aromatic, float bondLengthPt) {
    ringSize = std::clamp(ringSize, 3, 10);
    float radius = bondLengthPt / (2.0f * std::sin(kPi / float(ringSize)));
    float startAngle = (ringSize == 4) ? (-kPi * 0.25f) : (-kPi * 0.5f);

    std::vector<uint32_t> ringAtoms;
    ringAtoms.reserve(ringSize);
    for (int i = 0; i < ringSize; ++i) {
        float theta = startAngle + float(i) * (2.0f * kPi / float(ringSize));
        Vec2 p = center + Vec2{std::cos(theta), std::sin(theta)} * radius;
        ringAtoms.push_back(addOrMergeAtom(p, bondLengthPt * 0.28f, 6));
    }

    addRingBonds(ringAtoms, aromatic);
    return ringAtoms;
}

// Build either orientation of a chair cyclohexane template.
// Opposite bonds are strictly parallel so axial (vertical) and equatorial bonds look publication-perfect!
std::vector<uint32_t> ChemGraph::addChairCyclohexane(Vec2 center, bool flipOrientation, float bondLengthPt) {
    const float L = bondLengthPt;
    const float sx = flipOrientation ? -1.0f : 1.0f;
    // Classic textbook chair proportions (normalized to bond length L):
    const Vec2 offsets[6] = {
        { sx * (-1.18f * L),  -0.30f * L }, // C1 (leftmost flap tip)
        { sx * (-0.34f * L),  -0.55f * L }, // C2 (top-left)
        { sx * (+0.48f * L),  -0.12f * L }, // C3 (top-right inner)
        { sx * (+1.18f * L),  +0.30f * L }, // C4 (rightmost flap tip)
        { sx * (+0.34f * L),  +0.55f * L }, // C5 (bottom-right)
        { sx * (-0.48f * L),  +0.12f * L }  // C6 (bottom-left inner)
    };
    std::vector<uint32_t> ringAtoms;
    ringAtoms.reserve(6);
    for (int i = 0; i < 6; ++i) {
        ringAtoms.push_back(addOrMergeAtom(center + offsets[i], L * 0.22f, 6));
    }
    for (int i = 0; i < 6; ++i) {
        addBond(ringAtoms[i], ringAtoms[(i + 1) % 6], BondOrder::Single, BondStereo::Plain);
    }
    return ringAtoms;
}

std::vector<uint32_t> ChemGraph::sproutRingFromAtom(uint32_t fromAtomId, int ringSize, bool aromatic, float bondLengthPt) {
    const Atom* a = findAtom(fromAtomId);
    if (!a) return {};
    ringSize = std::clamp(ringSize, 3, 10);
    Vec2 dir = computeSproutDirection(fromAtomId);

    auto nbs = neighborAtoms(fromAtomId);
    uint32_t anchorId = fromAtomId;
    if (nbs.size() >= 2 && aromatic) {
        Vec2 origin = a->pos;
        anchorId = sproutBond(fromAtomId, BondOrder::Single, bondLengthPt);
        const Atom* anchorAtom = findAtom(anchorId);
        if (!anchorAtom) return {};
        dir = (anchorAtom->pos - origin).normalized();
    }

    const Atom* anchor = findAtom(anchorId);
    float radius = bondLengthPt / (2.0f * std::sin(kPi / float(ringSize)));
    Vec2 center = anchor->pos + dir * radius;
    float baseAngle = std::atan2(anchor->pos.y - center.y, anchor->pos.x - center.x);

    std::vector<uint32_t> ringAtoms;
    ringAtoms.reserve(ringSize);
    ringAtoms.push_back(anchorId);
    for (int i = 1; i < ringSize; ++i) {
        float theta = baseAngle + float(i) * (2.0f * kPi / float(ringSize));
        Vec2 p = center + Vec2{std::cos(theta), std::sin(theta)} * radius;
        ringAtoms.push_back(addOrMergeAtom(p, bondLengthPt * 0.28f, 6));
    }

    addRingBonds(ringAtoms, aromatic);
    return ringAtoms;
}

std::vector<uint32_t> ChemGraph::fuseRingOnBond(uint32_t bondId, int ringSize, bool aromatic) {
    const Bond* b = findBond(bondId);
    if (!b) return {};
    const Atom* a0 = findAtom(b->atomA);
    const Atom* a1 = findAtom(b->atomB);
    if (!a0 || !a1) return {};

    ringSize = std::clamp(ringSize, 3, 10);
    Vec2 p0 = a0->pos;
    Vec2 p1 = a1->pos;
    float len = distance(p0, p1);
    if (len < 1e-3f) return {};

    Vec2 axis = (p1 - p0) / len;
    Vec2 nLeft = axis.perp();
    Vec2 mid = (p0 + p1) * 0.5f;

    float sideScore = 0.0f;
    for (uint32_t nbId : neighborAtoms(b->atomA)) {
        if (nbId == b->atomB) continue;
        if (const Atom* nb = findAtom(nbId)) sideScore += (nb->pos - mid).dot(nLeft);
    }
    for (uint32_t nbId : neighborAtoms(b->atomB)) {
        if (nbId == b->atomA) continue;
        if (const Atom* nb = findAtom(nbId)) sideScore += (nb->pos - mid).dot(nLeft);
    }
    Vec2 outwardNormal = (sideScore <= 0.0f) ? nLeft : (nLeft * -1.0f);

    float apothem = len / (2.0f * std::tan(kPi / float(ringSize)));
    float radius = len / (2.0f * std::sin(kPi / float(ringSize)));
    Vec2 center = mid + outwardNormal * apothem;

    float ang0 = std::atan2(p0.y - center.y, p0.x - center.x);
    float ang1 = std::atan2(p1.y - center.y, p1.x - center.x);
    float diff = ang1 - ang0;
    while (diff > kPi) diff -= 2.0f * kPi;
    while (diff < -kPi) diff += 2.0f * kPi;
    float step = (diff >= 0.0f) ? (2.0f * kPi / float(ringSize)) : (-2.0f * kPi / float(ringSize));

    std::vector<uint32_t> ringAtoms;
    ringAtoms.reserve(ringSize);
    ringAtoms.push_back(b->atomA);
    ringAtoms.push_back(b->atomB);
    for (int i = 2; i < ringSize; ++i) {
        float theta = ang0 + float(i) * step;
        Vec2 p = center + Vec2{std::cos(theta), std::sin(theta)} * radius;
        ringAtoms.push_back(addOrMergeAtom(p, len * 0.28f, 6));
    }

    addRingBonds(ringAtoms, aromatic);
    bumpRevision();
    return ringAtoms;
}

float ChemGraph::computeDoubleBondSide(uint32_t bondId) const {
    const Bond* b = findBond(bondId);
    if (!b) return 0.0f;
    if (b->doubleAlign == DoubleBondAlign::Centered) return 0.0f;
    if (b->doubleAlign == DoubleBondAlign::Left) return 1.0f;
    if (b->doubleAlign == DoubleBondAlign::Right) return -1.0f;

    const Atom* a0 = findAtom(b->atomA);
    const Atom* a1 = findAtom(b->atomB);
    if (!a0 || !a1) return 0.0f;

    auto nbs0 = neighborAtoms(b->atomA);
    auto nbs1 = neighborAtoms(b->atomB);
    if (nbs0.size() <= 1 || nbs1.size() <= 1) {
        if (a0->atomicNumber != 6 || a1->atomicNumber != 6 || nbs0.size() + nbs1.size() <= 3) {
            return 0.0f;
        }
    }

    Vec2 axis = (a1->pos - a0->pos).normalized();
    Vec2 nLeft = axis.perp();
    Vec2 mid = (a0->pos + a1->pos) * 0.5f;

    auto cyc = findSmallestRingForBond(bondId);
    if (cyc.size() >= 3) {
        Vec2 ringSum{0.0f, 0.0f};
        for (uint32_t aid : cyc) {
            if (const Atom* ra = findAtom(aid)) ringSum += ra->pos;
        }
        Vec2 ringCentroid = ringSum / float(cyc.size());
        return ((ringCentroid - mid).dot(nLeft) >= 0.0f) ? 1.0f : -1.0f;
    }

    float sideVote = 0.0f;
    for (uint32_t nbId : nbs0) {
        if (nbId == b->atomB) continue;
        if (const Atom* nb = findAtom(nbId)) sideVote += (nb->pos - mid).dot(nLeft);
    }
    for (uint32_t nbId : nbs1) {
        if (nbId == b->atomA) continue;
        if (const Atom* nb = findAtom(nbId)) sideVote += (nb->pos - mid).dot(nLeft);
    }
    return (sideVote >= 0.0f) ? 1.0f : -1.0f;
}

SolidBondGeometry ChemGraph::solidBondGeometry(const Bond& bond, const StyleSheet& style,
                                               float clipA, float clipB, float lineWidth) const {
    SolidBondGeometry result;
    const Atom* a = findAtom(bond.atomA);
    const Atom* b = findAtom(bond.atomB);
    if (!a || !b || !bond.hasSolidWideStroke()) return result;
    const float length = distance(a->pos, b->pos);
    if (length - clipA - clipB < 0.01f) return result;
    const Vec2 axis = (b->pos - a->pos) / length;
    const Vec2 start = a->pos + axis * clipA, end = b->pos - axis * clipB;

    auto halfWidth = [&](const Bond& stroke, uint32_t atom, float thin) {
        bool narrow = stroke.stereo == BondStereo::Plain ||
                      (stroke.stereo == BondStereo::SolidWedge && atom == stroke.atomA) ||
                      (stroke.stereo == BondStereo::SolidWedgeRev && atom == stroke.atomB);
        return 0.5f * (narrow ? thin : std::max(thin, style.boldWidthPt));
    };
    const float hA = halfWidth(bond, a->id, lineWidth), hB = halfWidth(bond, b->id, lineWidth);
    auto widthAt = [&](Vec2 p) { return hA + (hB - hA) * ((p - a->pos).dot(axis) / length); };
    for (const auto& [p, q] : computeBondVisibleSegmentsWithCrossingGaps(bond.id, start, end, 3.4f))
        result.strips.push_back({p, q, widthAt(p), widthAt(q)});

    // Fill the exterior gap between two butt caps. The miter follows the actual sloping
    // side of a wedge. The short overlap with both strokes hides antialiased cap seams.
    auto joinAt = [&](const Atom& vertex, Vec2 dir, float h, float farH) {
        const Bond* adjacent = nullptr;
        const auto incident = incidentBonds(vertex.id);
        for (uint32_t id : incident) {
            if (id == bond.id) continue;
            const Bond* candidate = findBond(id);
            if (!candidate) continue;
            if (!candidate->hasSolidWideStroke() &&
                !(incident.size() == 2 && candidate->stereo == BondStereo::Plain &&
                  (candidate->order == BondOrder::Single ||
                   (candidate->order == BondOrder::Double && std::abs(computeDoubleBondSide(id)) > 0.1f)))) continue;
            if (adjacent) return;  // A branched collection of wide strokes has no unique continuation.
            adjacent = candidate;
        }
        if (!adjacent || (adjacent->hasSolidWideStroke() && adjacent->id < bond.id)) return;
        const Atom* neighbor = findAtom(adjacent->atomA == vertex.id ? adjacent->atomB : adjacent->atomA);
        if (!neighbor) return;
        const float nLen = distance(vertex.pos, neighbor->pos);
        if (nLen < 0.1f) return;
        const Vec2 nd = (neighbor->pos - vertex.pos) / nLen;
        const float thin = adjacent->customLineWidthPt.value_or(style.lineWidthPt);
        const float nh = halfWidth(*adjacent, vertex.id, thin);
        const float nf = halfWidth(*adjacent, neighbor->id, thin);
        const float inset = std::min({h, nh, length * 0.15f, nLen * 0.15f});
        const float turn = dir.cross(nd);
        if (std::abs(turn) < 0.0001f) {
            if (dir.dot(nd) < 0.0f) {
                // Collinear caps share an entire edge, so overlap across its full width.
                const Vec2 normal = dir.perp() * std::min(h, nh);
                result.joins.push_back({vertex.pos + dir * inset + normal, vertex.pos + nd * inset + normal,
                                        vertex.pos + nd * inset - normal, vertex.pos + dir * inset - normal});
            }
            return;
        }
        const float side = turn > 0.0f ? -1.0f : 1.0f;
        const Vec2 normal = dir.perp() * side, nNormal = nd.perp() * -side;
        const Vec2 cap = vertex.pos + normal * h, nCap = vertex.pos + nNormal * nh;
        const Vec2 edge = dir + normal * ((farH - h) / length);
        const Vec2 nEdge = nd + nNormal * ((nf - nh) / nLen);
        const Vec2 inside = cap + edge * inset, nInside = nCap + nEdge * inset;
        const float det = edge.cross(nEdge);
        if (std::abs(det) > 0.0001f) {
            const Vec2 corner = cap + edge * ((nCap - cap).cross(nEdge) / det);
            const float limit = std::min(4.0f * std::max(h, nh), 0.45f * std::min(length, nLen));
            if (distance(corner, vertex.pos) <= limit &&
                (corner - inside).dot(dir) <= 0.0f && (corner - nInside).dot(nd) <= 0.0f) {
                result.joins.push_back({inside, corner, nInside, vertex.pos});
                return;
            }
        }
        result.joins.push_back({inside, cap, nCap, nInside, vertex.pos});
    };
    if (clipA < 0.001f && !result.strips.empty() && distance(result.strips.front().a, a->pos) < 0.001f)
        joinAt(*a, axis, hA, hB);
    if (clipB < 0.001f && !result.strips.empty() && distance(result.strips.back().b, b->pos) < 0.001f)
        joinAt(*b, axis * -1.0f, hB, hA);

    if (bond.stereo == BondStereo::BoldAndThinDouble) {
        float side = computeDoubleBondSide(bond.id);
        if (std::abs(side) < 0.1f) side = 1.0f;
        const float spacing = std::max(style.doubleBondOffsetPt() * 1.15f, hA + lineWidth);
        const float trim = std::min(style.doubleBondOffsetPt() * 0.85f, distance(start, end) * 0.22f);
        const Vec2 offset = axis.perp() * (spacing * side);
        const Vec2 p = start + offset + axis * (clipA > 0.1f ? 0.0f : trim);
        const Vec2 q = end + offset - axis * (clipB > 0.1f ? 0.0f : trim);
        result.companion = computeBondVisibleSegmentsWithCrossingGaps(bond.id, p, q, 3.2f);
    }
    return result;
}

Vec2 ChemGraph::adjustSingleBondEndpointForCenteredDouble(uint32_t singleBondId,
                                                          uint32_t atAtomId,
                                                          Vec2 basePos,
                                                          float doubleBondSpacingPt) const {
    const Bond* sb = findBond(singleBondId);
    const Atom* cAtom = findAtom(atAtomId);
    if (!sb || !cAtom || sb->order != BondOrder::Single || sb->stereo != BondStereo::Plain) return basePos;

    std::string dummyLbl;
    if (formatAtomLabel(atAtomId, dummyLbl)) return basePos;

    uint32_t centeredDblId = 0;
    int nonDashedCount = 0;
    for (uint32_t incId : incidentBonds(atAtomId)) {
        const Bond* ib = findBond(incId);
        if (!ib || ib->stereo == BondStereo::Dashed) continue;
        ++nonDashedCount;
        if (incId != singleBondId && ib->order == BondOrder::Double &&
            std::abs(computeDoubleBondSide(incId)) < 0.1f) {
            centeredDblId = incId;
        }
    }
    if (nonDashedCount != 2 || centeredDblId == 0) return basePos;

    const Bond* db = findBond(centeredDblId);
    uint32_t otherSId = (sb->atomA == atAtomId) ? sb->atomB : sb->atomA;
    uint32_t otherDId = (db->atomA == atAtomId) ? db->atomB : db->atomA;
    const Atom* aOtherS = findAtom(otherSId);
    const Atom* aOtherD = findAtom(otherDId);
    if (!aOtherS || !aOtherD) return basePos;

    Vec2 uIn = (cAtom->pos - aOtherS->pos).normalized();
    Vec2 dDbl = (aOtherD->pos - cAtom->pos).normalized();
    Vec2 nDbl = dDbl.perp();
    float sn = uIn.dot(nDbl);
    if (std::abs(sn) <= 0.25f) return basePos;

    float delta = (0.5f * doubleBondSpacingPt) / std::abs(sn);
    if (delta > 1.35f * doubleBondSpacingPt) return basePos;
    return cAtom->pos + uIn * delta;
}

void ChemGraph::computeCenteredDoubleBondEndpoints(uint32_t bondId,
                                                   Vec2 pA, Vec2 pB,
                                                   float clipA, float clipB,
                                                   float doubleBondSpacingPt,
                                                   Vec2& outPlusA, Vec2& outPlusB,
                                                   Vec2& outMinusA, Vec2& outMinusB) const {
    Vec2 diff = pB - pA;
    float len = diff.length();
    if (len < 1e-4f) {
        outPlusA = outMinusA = pA;
        outPlusB = outMinusB = pB;
        return;
    }
    Vec2 d = diff / len;
    Vec2 n = d.perp();
    float halfSp = 0.5f * doubleBondSpacingPt;

    const Bond* db = findBond(bondId);
    float tPlusA = clipA, tMinusA = clipA;
    float tPlusB = clipB, tMinusB = clipB;

    auto solveEnd = [&](uint32_t endAtomId, Vec2 pEnd, Vec2 dirOut, float clipEnd,
                        float& ioTPlus, float& ioTMinus) {
        if (!db || endAtomId == 0 || clipEnd > 0.05f) return;
        std::string dummyLbl;
        if (formatAtomLabel(endAtomId, dummyLbl)) return;

        std::vector<const Bond*> others;
        for (uint32_t incId : incidentBonds(endAtomId)) {
            if (incId == bondId) continue;
            const Bond* ob = findBond(incId);
            if (!ob || ob->stereo == BondStereo::Dashed) continue;
            others.push_back(ob);
        }
        if (others.size() == 1 && others[0]->order == BondOrder::Single && others[0]->stereo == BondStereo::Plain) {
            uint32_t nbId = (others[0]->atomA == endAtomId) ? others[0]->atomB : others[0]->atomA;
            const Atom* nb = findAtom(nbId);
            if (!nb) return;
            Vec2 uIn = (pEnd - nb->pos).normalized();
            float sn = uIn.dot(n);
            if (std::abs(sn) > 0.25f) {
                float delta = halfSp / std::abs(sn);
                if (delta <= 1.35f * doubleBondSpacingPt) {
                    float tAlong = delta * uIn.dot(dirOut);
                    if (sn > 0.0f) {
                        ioTPlus  =  tAlong;
                        ioTMinus = -tAlong;
                    } else {
                        ioTMinus =  tAlong;
                        ioTPlus  = -tAlong;
                    }
                }
            }
        } else if (others.size() >= 2) {
            for (const Bond* ob : others) {
                uint32_t nbId = (ob->atomA == endAtomId) ? ob->atomB : ob->atomA;
                const Atom* nb = findAtom(nbId);
                if (!nb) continue;
                Vec2 vOut = (nb->pos - pEnd).normalized();
                float proj = vOut.dot(n);
                if (proj > 0.25f) {
                    float alpha = halfSp / proj;
                    if (alpha <= 1.35f * doubleBondSpacingPt) ioTPlus = alpha * vOut.dot(dirOut);
                } else if (proj < -0.25f) {
                    float alpha = halfSp / (-proj);
                    if (alpha <= 1.35f * doubleBondSpacingPt) ioTMinus = alpha * vOut.dot(dirOut);
                }
            }
        }
    };

    if (db) {
        solveEnd(db->atomA, pA, d,        clipA, tPlusA, tMinusA);
        solveEnd(db->atomB, pB, d * -1.0f, clipB, tPlusB, tMinusB);
    }

    outPlusA  = pA + n * halfSp + d * tPlusA;
    outMinusA = pA - n * halfSp + d * tMinusA;
    outPlusB  = pB + n * halfSp - d * tPlusB;
    outMinusB = pB - n * halfSp - d * tMinusB;
}

void ChemGraph::rescaleBondLengths(const std::vector<uint32_t>& selectedAtoms, float targetBondLengthPt) {
    if (targetBondLengthPt < 2.0f || bonds_.empty()) return;

    std::unordered_set<uint32_t> targetSet(selectedAtoms.begin(), selectedAtoms.end());
    bool globalMode = targetSet.empty();

    std::unordered_set<uint32_t> processedAtoms;
    for (const auto& seed : atoms_) {
        if (!globalMode && targetSet.find(seed.id) == targetSet.end()) continue;
        if (processedAtoms.find(seed.id) != processedAtoms.end()) continue;

        MoleculeComponent comp = connectedComponent(seed.id);
        for (uint32_t aid : comp.atomIds) processedAtoms.insert(aid);
        if (comp.bondIds.empty()) continue;

        std::vector<float> lengths;
        lengths.reserve(comp.bondIds.size());
        for (uint32_t bid : comp.bondIds) {
            const Bond* b = findBond(bid);
            if (!b) continue;
            const Atom* a0 = findAtom(b->atomA);
            const Atom* a1 = findAtom(b->atomB);
            if (a0 && a1) {
                float l = distance(a0->pos, a1->pos);
                if (l > 1e-3f) lengths.push_back(l);
            }
        }
        if (lengths.empty()) continue;
        std::sort(lengths.begin(), lengths.end());
        float medianLen = lengths[lengths.size() / 2];
        if (medianLen < 1e-3f) continue;

        float scale = targetBondLengthPt / medianLen;
        const std::unordered_set<uint32_t> compSet(comp.atomIds.begin(), comp.atomIds.end());
        const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(compSet);
        for (uint32_t aid : comp.atomIds) {
            if (Atom* a = findAtomMutable(aid)) {
                a->pos = comp.centroid + (a->pos - comp.centroid) * scale;
            }
        }
        for (const auto& [sid, hid] : floatingSyms) {
            if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
                s->pos = comp.centroid + (s->pos - comp.centroid) * scale;
                if (const Atom* ha = findAtom(hid)) {
                    s->attachedAtomId = hid;
                    s->offsetFromAtom = s->pos - ha->pos;
                }
            }
        }
    }
    syncAttachedSymbols();
    bumpRevision();
}

bool ChemGraph::setSingleBondLength(uint32_t bondId, float targetLengthPt) {
    const Bond* b = findBond(bondId);
    if (!b || targetLengthPt < 2.0f) return false;
    const Atom* a0 = findAtom(b->atomA);
    const Atom* a1 = findAtom(b->atomB);
    if (!a0 || !a1) return false;

    Vec2 diff = a1->pos - a0->pos;
    float curLen = diff.length();
    if (curLen < 1e-4f) return false;
    Vec2 unitAB = diff / curLen;
    float dLen = targetLengthPt - curLen;

    auto bfsHalf = [&](uint32_t seed, uint32_t otherEnd, bool& outLoop) {
        std::unordered_set<uint32_t> vis;
        std::queue<uint32_t> q;
        vis.insert(seed);
        q.push(seed);
        outLoop = false;
        while (!q.empty()) {
            uint32_t cur = q.front();
            q.pop();
            for (uint32_t incId : incidentBonds(cur)) {
                if (incId == bondId) continue;
                const Bond* eb = findBond(incId);
                if (!eb) continue;
                uint32_t nxt = (eb->atomA == cur) ? eb->atomB : eb->atomA;
                if (nxt == otherEnd) { outLoop = true; break; }
                if (vis.insert(nxt).second) q.push(nxt);
            }
            if (outLoop) break;
        }
        return vis;
    };

    bool inRing = false;
    auto sideB = bfsHalf(b->atomB, b->atomA, inRing);
    std::unordered_set<uint32_t> movedSet;
    Vec2 appliedDelta{0.0f, 0.0f};
    std::vector<std::pair<uint32_t, uint32_t>> floatingSyms;

    if (inRing) {
        uint32_t movId = (neighborAtoms(b->atomA).size() < neighborAtoms(b->atomB).size()) ? b->atomA : b->atomB;
        appliedDelta = (movId == b->atomB) ? (unitAB * dLen) : (unitAB * (-dLen));
        movedSet.insert(movId);
        floatingSyms = collectResolvedFloatingSymbolsForAtoms(movedSet);
        if (Atom* mutA = findAtomMutable(movId)) mutA->pos += appliedDelta;
    } else {
        bool dummyLoop = false;
        auto sideA = bfsHalf(b->atomA, b->atomB, dummyLoop);
        // Scaffold-Preserving Rule: move ONLY the smaller substituent side; larger core moves 0.000 pt!
        if (sideB.size() <= sideA.size()) {
            appliedDelta = unitAB * dLen;
            floatingSyms = collectResolvedFloatingSymbolsForAtoms(sideB);
            for (uint32_t aid : sideB) {
                if (Atom* mutA = findAtomMutable(aid)) mutA->pos += appliedDelta;
            }
            movedSet = std::move(sideB);
        } else {
            appliedDelta = unitAB * (-dLen);
            floatingSyms = collectResolvedFloatingSymbolsForAtoms(sideA);
            for (uint32_t aid : sideA) {
                if (Atom* mutA = findAtomMutable(aid)) mutA->pos += appliedDelta;
            }
            movedSet = std::move(sideA);
        }
    }
    for (const auto& [sid, hid] : floatingSyms) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            s->pos += appliedDelta;
            if (const Atom* ha = findAtom(hid)) {
                s->attachedAtomId = hid;
                s->offsetFromAtom = s->pos - ha->pos;
            }
        }
    }
    syncMultiAttachmentNodes();
    syncAttachedSymbols();
    syncOwnedCaptions(movedSet, {}, {});
    bumpRevision();
    return true;
}

// ============================================================================
// #33 Acyclic Zig-Zag Carbon Chain Dragging Tool (C1 .. C30)
// ============================================================================
std::vector<Vec2> ChemGraph::previewAcyclicChainPoints(Vec2 startPt, Vec2 endPt, float bondLengthPt) {
    std::vector<Vec2> pts;
    pts.push_back(startPt);
    float L = std::max(4.0f, bondLengthPt);
    Vec2 diff = endPt - startPt;
    float dist = diff.length();
    if (dist < L * 0.45f) return pts;

    Vec2 axis = diff / dist;
    Vec2 perp = axis.perp();
    float stepAlong = L * 0.8660254f; // cos(30 deg)
    float zigAmp = L * 0.50f;         // sin(30 deg)
    int nBonds = std::clamp(int(std::round(dist / stepAlong)), 1, 32);

    Vec2 cur = startPt;
    for (int i = 0; i < nBonds; ++i) {
        float sign = ((i % 2) == 0) ? -1.0f : 1.0f;
        cur = cur + axis * stepAlong + perp * (zigAmp * sign);
        pts.push_back(cur);
    }
    return pts;
}

std::vector<uint32_t> ChemGraph::addAcyclicChain(uint32_t startAtomId, Vec2 startPt, Vec2 endPt, float bondLengthPt) {
    auto pts = previewAcyclicChainPoints(startPt, endPt, bondLengthPt);
    std::vector<uint32_t> ids;
    if (pts.size() < 2) return ids;

    uint32_t prev = (startAtomId != 0 && findAtom(startAtomId))
        ? startAtomId
        : addOrMergeAtom(pts[0], bondLengthPt * 0.25f, 6);
    ids.push_back(prev);
    for (size_t i = 1; i < pts.size(); ++i) {
        uint32_t cur = addOrMergeAtom(pts[i], bondLengthPt * 0.25f, 6);
        if (cur != prev) addBond(prev, cur, BondOrder::Single, BondStereo::Plain);
        ids.push_back(cur);
        prev = cur;
    }
    return ids;
}

// ============================================================================
// #35 Newman (Staggered / Eclipsed with Back-Disc Occlusion), Sawhorse, Norbornane & Indole!
// ============================================================================
std::vector<uint32_t> ChemGraph::addNewmanProjection(Vec2 center, bool eclipsed, float bondLengthPt) {
    float L = std::max(10.0f, bondLengthPt * 1.35f);
    float discR = L * 0.50f;

    // Back carbon sits slightly offset microscopically so graph edges stay distinct while centered visually!
    uint32_t cBack = addAtom(center + Vec2{0.02f, 0.02f}, 6);
    if (Atom* ab = findAtomMutable(cBack)) ab->newmanRingRadiusPt = discR;

    uint32_t cFront = addAtom(center, 6);
    if (Atom* af = findAtomMutable(cFront)) af->ignoreValenceWarning = true;
    if (Atom* ab = findAtomMutable(cBack))  ab->ignoreValenceWarning = true;
    // Real viewing-axis C(front)—C(back) covalent bond (0.028 pt projected length -> invisible on 2D canvas, exact C8H18 chemistry!)
    addBond(cBack, cFront, BondOrder::Single, BondStereo::Plain);

    std::vector<uint32_t> out = {cBack, cFront};
    const float backOffsetDeg = eclipsed ? 16.0f : 60.0f;

    // 1. Back carbon's 3 bonds (zLayer = -1 -> occluded inside `discR` by Newman disc!)
    for (int i = 0; i < 3; ++i) {
        float ang = (-90.0f + backOffsetDeg + float(i) * 120.0f) * kDegToRad;
        uint32_t sub = addAtom(center + Vec2{std::cos(ang), std::sin(ang)} * L, 6);
        uint32_t bid = addBond(cBack, sub, BondOrder::Single, BondStereo::Plain);
        if (Bond* mb = findBondMutable(bid)) mb->zLayer = -2;
        out.push_back(sub);
    }

    // 2. Front carbon's 3 bonds meeting cleanly at center (zLayer = +2 -> drawn on top of Newman disc!)
    for (int i = 0; i < 3; ++i) {
        float ang = (-90.0f + float(i) * 120.0f) * kDegToRad;
        uint32_t sub = addAtom(center + Vec2{std::cos(ang), std::sin(ang)} * L, 6);
        uint32_t bid = addBond(cFront, sub, BondOrder::Single, BondStereo::Plain);
        if (Bond* mb = findBondMutable(bid)) mb->zLayer = 2;
        out.push_back(sub);
    }
    return out;
}

std::vector<uint32_t> ChemGraph::addSawhorseProjection(Vec2 center, float bondLengthPt) {
    float L = std::max(10.0f, bondLengthPt);
    Vec2 pFront = center + Vec2{-L * 0.72f, L * 0.42f};
    Vec2 pBack  = center + Vec2{ L * 0.72f, -L * 0.42f};
    uint32_t cF = addAtom(pFront, 6);
    uint32_t cB = addAtom(pBack, 6);
    addBond(cF, cB, BondOrder::Single, BondStereo::Plain);

    std::vector<uint32_t> out = {cF, cB};
    const float frontAngs[3] = {90.0f, -150.0f, -30.0f};
    const float backAngs[3]  = {-90.0f, 30.0f, 150.0f};
    for (int i = 0; i < 3; ++i) {
        float aF = frontAngs[i] * kDegToRad;
        uint32_t sf = addAtom(pFront + Vec2{std::cos(aF), std::sin(aF)} * (L * 0.92f), 6);
        addBond(cF, sf, BondOrder::Single, BondStereo::Plain);
        out.push_back(sf);

        float aB = backAngs[i] * kDegToRad;
        uint32_t sb = addAtom(pBack + Vec2{std::cos(aB), std::sin(aB)} * (L * 0.92f), 6);
        addBond(cB, sb, BondOrder::Single, BondStereo::Plain);
        out.push_back(sb);
    }
    return out;
}

std::vector<uint32_t> ChemGraph::addNorbornaneTemplate(Vec2 center, float bondLengthPt) {
    float s = bondLengthPt / 14.4f;
    // Textbook 3D bicyclo[2.2.1]heptane boat-bridge perspective:
    // Front C1-C7 bridge crosses cleanly at t=0.45 in front of the back C6-C5 bond!
    const Vec2 offs[7] = {
        {-10.0f * s,   6.0f * s}, // 0: C1 front-left bridgehead
        { 16.0f * s,   0.0f * s}, // 1: C4 right bridgehead
        { -4.0f * s,  15.0f * s}, // 2: C2 front-bottom-left
        { 12.0f * s,  12.0f * s}, // 3: C3 front-bottom-right
        {-13.0f * s,  -5.0f * s}, // 4: C6 back-left
        {  5.0f * s,  -8.0f * s}, // 5: C5 back-right
        {  1.0f * s, -21.0f * s}  // 6: C7 apex methylene bridge
    };
    std::vector<uint32_t> ids;
    for (auto v : offs) ids.push_back(addAtom(center + v, 6));

    // Back C6-C5 bond added FIRST (zLayer = 0 -> gets automatic 3D crossing gap behind C1-C7!)
    addBond(ids[4], ids[5], BondOrder::Single, BondStereo::Plain);
    addBond(ids[0], ids[4], BondOrder::Single, BondStereo::Plain);
    addBond(ids[1], ids[5], BondOrder::Single, BondStereo::Plain);
    addBond(ids[0], ids[2], BondOrder::Single, BondStereo::Plain);
    addBond(ids[2], ids[3], BondOrder::Single, BondStereo::Plain);
    addBond(ids[3], ids[1], BondOrder::Single, BondStereo::Plain);

    // Front C1-C7-C4 methylene bridge (zLayer = +1 -> stays continuous in front of back C6-C5 bond!)
    uint32_t b1 = addBond(ids[0], ids[6], BondOrder::Single, BondStereo::Plain);
    uint32_t b2 = addBond(ids[1], ids[6], BondOrder::Single, BondStereo::Plain);
    if (Bond* mb1 = findBondMutable(b1)) mb1->zLayer = 1;
    if (Bond* mb2 = findBondMutable(b2)) mb2->zLayer = 1;
    return ids;
}

std::vector<uint32_t> ChemGraph::addIndoleTemplate(Vec2 center, float bondLengthPt) {
    auto benz = addStandaloneRing(center + Vec2{-bondLengthPt * 0.6f, 0.0f}, 6, true, bondLengthPt);
    if (benz.size() < 6) return benz;
    const Bond* shared = findBondBetween(benz[0], benz[1]);
    if (!shared) shared = &bonds_.back();
    auto pyr = fuseRingOnBond(shared->id, 5, true);
    if (pyr.size() == 5) {
        if (Atom* nAtom = findAtomMutable(pyr[4])) nAtom->atomicNumber = 7;
    }
    return benz;
}

// ============================================================================
// #36 Automatic 3D Bond Crossing Gap Solver (Front-Back Bridgehead Occlusion!)
// ============================================================================
void ChemGraph::ensureBondSpatialGrid() const {
    if (bondGrid_.readyRev.load(std::memory_order_acquire) == revision_) return;
    std::lock_guard<std::mutex> lk(bondGrid_.mtx);
    if (bondGrid_.readyRev.load(std::memory_order_relaxed) == revision_) return;

    bondGrid_.cells.clear();
    bondGrid_.cells.reserve(bonds_.size() / 4 + 16);
    constexpr float invCell = 1.0f / LazyBondSpatialGrid::kCellSizePt;
    for (size_t j = 0; j < bonds_.size(); ++j) {
        const Bond& b = bonds_[j];
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if (!a0 || !a1) continue;
        const float minX = std::min(a0->pos.x, a1->pos.x) - 0.5f;
        const float minY = std::min(a0->pos.y, a1->pos.y) - 0.5f;
        const float maxX = std::max(a0->pos.x, a1->pos.x) + 0.5f;
        const float maxY = std::max(a0->pos.y, a1->pos.y) + 0.5f;
        const int32_t cx0 = static_cast<int32_t>(std::floor(minX * invCell));
        const int32_t cy0 = static_cast<int32_t>(std::floor(minY * invCell));
        const int32_t cx1 = static_cast<int32_t>(std::floor(maxX * invCell));
        const int32_t cy1 = static_cast<int32_t>(std::floor(maxY * invCell));
        for (int32_t cy = cy0; cy <= cy1; ++cy) {
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                bondGrid_.cells[{cx, cy}].push_back(j);
            }
        }
    }
    bondGrid_.readyRev.store(revision_, std::memory_order_release);
}

std::vector<std::pair<Vec2, Vec2>> ChemGraph::computeBondVisibleSegmentsWithCrossingGaps(
    uint32_t bondId, Vec2 clippedStart, Vec2 clippedEnd, float gapRadiusPt) const {
    std::vector<std::pair<Vec2, Vec2>> out;
    const Bond* b = findBond(bondId);
    if (!b) return {{clippedStart, clippedEnd}};
    Vec2 segVec = clippedEnd - clippedStart;
    float segLen = segVec.length();
    if (segLen < 2.0f * gapRadiusPt + 1.0f) {
        return {{clippedStart, clippedEnd}};
    }

    const Atom* ba0 = findAtom(b->atomA);
    const Atom* ba1 = findAtom(b->atomB);
    if ((ba0 && ba0->newmanRingRadiusPt > 0.1f) || (ba1 && ba1->newmanRingRadiusPt > 0.1f)) {
        return {{clippedStart, clippedEnd}};
    }
    // VariableAttachment bonds deliberately pierce across a host ring edge without cutting the host ring bond!
    if ((ba0 && ba0->nodeKind == SpecialNodeKind::VariableAttachment) ||
        (ba1 && ba1->nodeKind == SpecialNodeKind::VariableAttachment)) {
        return {{clippedStart, clippedEnd}};
    }

    auto bIdxIt = bondIndexById_.find(bondId);
    size_t myIdx = (bIdxIt != bondIndexById_.end()) ? bIdxIt->second : 0;

    std::vector<std::pair<float, float>> cutIntervalsT;

    auto evaluateCandidate = [&](size_t j) {
        if (j == myIdx || j >= bonds_.size()) return;
        const Bond& other = bonds_[j];
        if (other.atomA == b->atomA || other.atomA == b->atomB ||
            other.atomB == b->atomA || other.atomB == b->atomB) {
            return;
        }
        const Atom* oa0 = findAtom(other.atomA);
        const Atom* oa1 = findAtom(other.atomB);
        if (!oa0 || !oa1) return;
        if (oa0->newmanRingRadiusPt > 0.1f || oa1->newmanRingRadiusPt > 0.1f) return;
        if (oa0->nodeKind == SpecialNodeKind::VariableAttachment || oa1->nodeKind == SpecialNodeKind::VariableAttachment) return;

        // Exact 3D projective crossing-point depth when either bond carries 3D perspective Z (`|posZ| > 1e-3`):
        // Evaluate `z(t)` right at the 2D intersection `(tFullB, uFullOther)` so skew 3D bonds NEVER mis-order!
        bool otherInFront = false;
        float tFullB = 0.0f, uFullOther = 0.0f;
        Vec2 dFullB = ba1->pos - ba0->pos;
        Vec2 dFullO = oa1->pos - oa0->pos;
        float rxsFull = dFullB.cross(dFullO);
        bool has3DCrossing = (std::abs(rxsFull) > 1e-5f) &&
                             (std::abs(ba0->posZ) > 1e-3f || std::abs(ba1->posZ) > 1e-3f ||
                              std::abs(oa0->posZ) > 1e-3f || std::abs(oa1->posZ) > 1e-3f);
        if (has3DCrossing) {
            Vec2 qp = oa0->pos - ba0->pos;
            tFullB     = std::clamp(qp.cross(dFullO) / rxsFull, 0.0f, 1.0f);
            uFullOther = std::clamp(qp.cross(dFullB) / rxsFull, 0.0f, 1.0f);
            float zAtB     = ba0->posZ + tFullB * (ba1->posZ - ba0->posZ);
            float zAtOther = oa0->posZ + uFullOther * (oa1->posZ - oa0->posZ);
            if (std::abs(zAtOther - zAtB) > 0.02f) {
                otherInFront = (zAtOther > zAtB);
            } else {
                otherInFront = (other.zLayer > b->zLayer) || (other.zLayer == b->zLayer && j > myIdx);
            }
        } else {
            otherInFront = (other.zLayer > b->zLayer) || (other.zLayer == b->zLayer && j > myIdx);
        }
        if (!otherInFront) return;

        float hitT = 0.0f;
        if (segmentIntersectionInterior(clippedStart, clippedEnd, oa0->pos, oa1->pos, 0.10f, &hitT, nullptr)) {
            float extraR = (other.order == BondOrder::Double || other.order == BondOrder::Triple ||
                            other.stereo == BondStereo::Bold || other.stereo == BondStereo::SolidWedge ||
                            other.stereo == BondStereo::SolidWedgeRev) ? 1.15f : 0.0f;
            float dt = (gapRadiusPt + extraR) / segLen;
            cutIntervalsT.push_back({std::max(0.0f, hitT - dt), std::min(1.0f, hitT + dt)});
        }
    };

    if (bonds_.size() <= 96) {
        for (size_t j = 0; j < bonds_.size(); ++j) {
            evaluateCandidate(j);
        }
    } else {
        ensureBondSpatialGrid();
        constexpr float invCell = 1.0f / LazyBondSpatialGrid::kCellSizePt;
        const float minX = std::min(clippedStart.x, clippedEnd.x) - 0.5f;
        const float minY = std::min(clippedStart.y, clippedEnd.y) - 0.5f;
        const float maxX = std::max(clippedStart.x, clippedEnd.x) + 0.5f;
        const float maxY = std::max(clippedStart.y, clippedEnd.y) + 0.5f;
        const int32_t cx0 = static_cast<int32_t>(std::floor(minX * invCell));
        const int32_t cy0 = static_cast<int32_t>(std::floor(minY * invCell));
        const int32_t cx1 = static_cast<int32_t>(std::floor(maxX * invCell));
        const int32_t cy1 = static_cast<int32_t>(std::floor(maxY * invCell));
        if (cx0 == cx1 && cy0 == cy1) {
            auto cit = bondGrid_.cells.find({cx0, cy0});
            if (cit != bondGrid_.cells.end()) {
                for (size_t j : cit->second) evaluateCandidate(j);
            }
        } else {
            std::vector<size_t> candIndices;
            candIndices.reserve(32);
            for (int32_t cy = cy0; cy <= cy1; ++cy) {
                for (int32_t cx = cx0; cx <= cx1; ++cx) {
                    auto cit = bondGrid_.cells.find({cx, cy});
                    if (cit != bondGrid_.cells.end()) {
                        candIndices.insert(candIndices.end(), cit->second.begin(), cit->second.end());
                    }
                }
            }
            std::sort(candIndices.begin(), candIndices.end());
            candIndices.erase(std::unique(candIndices.begin(), candIndices.end()), candIndices.end());
            for (size_t j : candIndices) evaluateCandidate(j);
        }
    }

    if (cutIntervalsT.empty()) return {{clippedStart, clippedEnd}};
    std::sort(cutIntervalsT.begin(), cutIntervalsT.end());

    float curT = 0.0f;
    for (const auto& [c0, c1] : cutIntervalsT) {
        if (c0 > curT + 0.03f) {
            out.push_back({clippedStart + segVec * curT, clippedStart + segVec * c0});
        }
        curT = std::max(curT, c1);
    }
    if (curT < 0.97f) {
        out.push_back({clippedStart + segVec * curT, clippedEnd});
    }
    if (out.empty()) out.push_back({clippedStart, clippedEnd});
    return out;
}

// ============================================================================
// #41 Mass Spec Fragmentation Slash Tool (Cleavage Line + Exact m/z of Both Sides!)
// ============================================================================
bool ChemGraph::applyMassFragmentationSlash(Vec2 slashStart, Vec2 slashEnd, std::string* outSummary) {
    uint32_t targetBondId = 0;
    Vec2 crossPt{};
    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if (!a0 || !a1) continue;
        if (segmentIntersectionInterior(slashStart, slashEnd, a0->pos, a1->pos, 0.05f, nullptr, &crossPt)) {
            targetBondId = b.id;
            break;
        }
    }
    if (targetBondId == 0) return false;
    const Bond* cb = findBond(targetBondId);
    const Atom* aA = findAtom(cb->atomA);
    const Atom* aB = findAtom(cb->atomB);
    if (!cb || !aA || !aB) return false;

    // BFS partition excluding `targetBondId` to collect Fragment A and Fragment B!
    auto bfsSide = [&](uint32_t seed) {
        std::unordered_set<uint32_t> vis;
        std::queue<uint32_t> q;
        vis.insert(seed);
        q.push(seed);
        while (!q.empty()) {
            uint32_t u = q.front();
            q.pop();
            for (uint32_t inc : incidentBonds(u)) {
                if (inc == targetBondId) continue;
                const Bond* eb = findBond(inc);
                if (!eb) continue;
                uint32_t v = (eb->atomA == u) ? eb->atomB : eb->atomA;
                if (vis.insert(v).second) q.push(v);
            }
        }
        return vis;
    };

    auto sideA = bfsSide(cb->atomA);
    auto sideB = bfsSide(cb->atomB);

    // Draw a wavy cleavage mark across the selected bond.
    Vec2 bondDir = (aB->pos - aA->pos).normalized();
    Vec2 slashDir = bondDir.perp();
    float halfSlash = 11.5f;
    Vec2 pTop = crossPt + slashDir * halfSlash;
    Vec2 pBot = crossPt - slashDir * halfSlash;

    PenCurve cleave;
    cleave.smoothSpline = false;
    cleave.pattern = StrokePattern::Dashed;
    cleave.lineWidthPt = 0.65f;
    cleave.color = ColorRGBA::fromHex(0xDC2626);
    cleave.anchors = {
        pTop - bondDir * 5.2f,
        pTop,
        pBot,
        pBot + bondDir * 5.2f
    };
    addCurve(cleave);

    // If cutting an endocyclic ring bond, the molecule does not split into two independent fragments!
    if (sideA.count(cb->atomB) > 0) {
        if (outSummary) {
            *outSummary = "已标注环内键断裂位点（单键开环不产生两个独立碎片，总离子式保持不变）";
        }
        return true;
    }

    // Because `targetBondId` is still present in `this`, `implicitHydrogens()` on `cb->atomA` and `cb->atomB`
    // ALREADY excludes the severed sigma bond! Thus `computeFormulaAndWeight(side)` gives the exact radical/cation mass!
    auto fragMz = [&](const std::unordered_set<uint32_t>& atomsSet) {
        FormulaStats st = computeFormulaAndWeight(atomsSet);
        return std::make_pair(st.hillFormula, std::max(1.0, st.exactMass));
    };

    auto [fA, mzA] = fragMz(sideA);
    auto [fB, mzB] = fragMz(sideB);

    std::ostringstream ossA, ossB;
    ossA << std::fixed << std::setprecision(2) << "m/z " << mzA;
    ossB << std::fixed << std::setprecision(2) << "m/z " << mzB;

    TextCaption capA;
    capA.pos = pTop - bondDir * 24.0f + Vec2{0.0f, -3.0f};
    capA.text = ossA.str();
    capA.fontSizePt = 7.8f;
    capA.color = ColorRGBA::fromHex(0xB91C1C);
    addCaption(capA);

    TextCaption capB;
    capB.pos = pBot + bondDir * 6.0f + Vec2{0.0f, 8.0f};
    capB.text = ossB.str();
    capB.fontSizePt = 7.8f;
    capB.color = ColorRGBA::fromHex(0x1D4ED8);
    addCaption(capB);

    if (outSummary) {
        *outSummary = "质谱断裂分析: 左/上碎片 " + ossA.str() + " | 右/下碎片 " + ossB.str();
    }
    return true;
}

// ============================================================================
// #42 Bidirectional Functional-Group Nickname Expansion & Contraction!
// ============================================================================
bool ChemGraph::expandNicknameAtom(uint32_t atomId, float bondLengthPt) {
    Atom* root = findAtomMutable(atomId);
    if (!root || root->customLabel.empty()) return false;

    const std::string origCustomLabel = root->customLabel;
    const std::string lbl = stripChemMarkup(origCustomLabel);
    const float L = std::max(8.0f, bondLengthPt);
    Vec2 p0 = root->pos;
    auto nbs = neighborAtoms(atomId);
    Vec2 outDir{1.0f, 0.0f};
    if (!nbs.empty()) {
        if (const Atom* nb = findAtom(nbs[0])) outDir = (p0 - nb->pos).normalized();
    }
    Vec2 dPlus60  = outDir.rotated( 60.0f * kDegToRad);
    Vec2 dMinus60 = outDir.rotated(-60.0f * kDegToRad);
    Vec2 dPlus90  = outDir.perp();

    // Snapshot all attached and spatially resolved symbols on this nickname atom BEFORE modifying topology!
    std::vector<uint32_t> boundSymIds;
    if (!symbols_.empty()) {
        for (const auto& s : symbols_) {
            if (s.attachedAtomId == atomId || (s.attachedAtomId == 0 && resolveSymbolHostAtomId(s) == atomId)) {
                boundSymIds.push_back(s.id);
            }
        }
    }
    struct BoundSymbolAnchorOnExpand {
        ChemGraph* g = nullptr;
        uint32_t rootAtomId = 0;
        std::string beforeLabel;
        Vec2 anchorPos{};
        Vec2 prefOutDir{};
        const std::vector<uint32_t>* symIds = nullptr;
        ~BoundSymbolAnchorOnExpand() {
            if (!g || !symIds || symIds->empty()) return;
            const Atom* afterRoot = g->findAtom(rootAtomId);
            if (!afterRoot || afterRoot->customLabel == beforeLabel) return; // Did not expand!
            for (uint32_t sid : *symIds) {
                ChemSymbolAnnotation* ms = g->findSymbolMutable(sid);
                if (!ms) continue;
                if (ms->attachedAtomId == 0) {
                    ms->attachedAtomId = rootAtomId;
                    ms->attachedElementOccurrence = -1;
                    ms->attachedElementSymbol.clear();
                    ms->offsetFromAtom = prefOutDir * (-ms->sizePt * 0.72f);
                    ms->pos = anchorPos + ms->offsetFromAtom;
                }
            }
        }
    } anchorGuard{this, atomId, origCustomLabel, p0, outDir, &boundSymIds};

    if (lbl == "OH" || lbl == "HO") {
        root->atomicNumber = 8; root->customLabel.clear();
        return true;
    }
    if (lbl == "NH2" || lbl == "H2N") {
        root->atomicNumber = 7; root->customLabel.clear();
        return true;
    }
    if (lbl == "SH" || lbl == "HS") {
        root->atomicNumber = 16; root->customLabel.clear();
        return true;
    }
    if (lbl == "B(OH)2" || lbl == "(HO)2B") {
        root->atomicNumber = 5; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + dPlus60 * L, 8), BondOrder::Single);
        addBond(atomId, addAtom(p0 + dMinus60 * L, 8), BondOrder::Single);
        return true;
    }
    if (lbl == "Me" || lbl == "CH3" || lbl == "H3C") {
        root->atomicNumber = 6;
        root->customLabel.clear();
        return true;
    }
    if (lbl == "Bpin" || lbl == "pinB") {
        root->atomicNumber = 5; root->customLabel.clear();
        uint32_t o1 = addAtom(p0 + dPlus60 * L, 8);
        uint32_t o2 = addAtom(p0 + dMinus60 * L, 8);
        uint32_t c1 = addAtom(p0 + dPlus60 * L + outDir * L, 6);
        uint32_t c2 = addAtom(p0 + dMinus60 * L + outDir * L, 6);
        addBond(atomId, o1, BondOrder::Single);
        addBond(atomId, o2, BondOrder::Single);
        addBond(o1, c1, BondOrder::Single);
        addBond(o2, c2, BondOrder::Single);
        addBond(c1, c2, BondOrder::Single);
        addBond(c1, addAtom(findAtom(c1)->pos + dPlus90 * (L * 0.85f), 6), BondOrder::Single);
        addBond(c1, addAtom(findAtom(c1)->pos + outDir * (L * 0.85f), 6), BondOrder::Single);
        addBond(c2, addAtom(findAtom(c2)->pos - dPlus90 * (L * 0.85f), 6), BondOrder::Single);
        addBond(c2, addAtom(findAtom(c2)->pos + outDir * (L * 0.85f), 6), BondOrder::Single);
        return true;
    }
    if (lbl == "Et" || lbl == "C2H5" || lbl == "H5C2") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t c2 = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, c2, BondOrder::Single);
        return true;
    }
    if (lbl == "Pr" || lbl == "nPr") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t c1 = addAtom(p0 + dPlus60 * L, 6);
        uint32_t c2 = addAtom(p0 + dPlus60 * L + outDir * L, 6);
        addBond(atomId, c1, BondOrder::Single);
        addBond(c1, c2, BondOrder::Single);
        return true;
    }
    if (lbl == "Bu" || lbl == "nBu") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t c1 = addAtom(p0 + dPlus60 * L, 6);
        uint32_t c2 = addAtom(p0 + dPlus60 * L + outDir * L, 6);
        uint32_t c3 = addAtom(p0 + dPlus60 * (L * 2.0f) + outDir * L, 6);
        addBond(atomId, c1, BondOrder::Single);
        addBond(c1, c2, BondOrder::Single);
        addBond(c2, c3, BondOrder::Single);
        return true;
    }
    if (lbl == "iBu") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t c1 = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, c1, BondOrder::Single);
        if (Atom* mc1 = findAtomMutable(c1)) mc1->customLabel = "iPr";
        expandNicknameAtom(c1, L);
        return true;
    }
    if (lbl == "sBu") {
        root->atomicNumber = 6; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + dMinus60 * L, 6), BondOrder::Single);
        uint32_t c1 = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, c1, BondOrder::Single);
        addBond(c1, addAtom(p0 + dPlus60 * L + outDir * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "CCl3" || lbl == "Cl3C") {
        root->atomicNumber = 6; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 17), BondOrder::Single);
        addBond(atomId, addAtom(p0 + dPlus90 * L, 17), BondOrder::Single);
        addBond(atomId, addAtom(p0 - dPlus90 * L, 17), BondOrder::Single);
        return true;
    }
    if (lbl == "CH2OH" || lbl == "HOCH2") {
        root->atomicNumber = 6; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + dPlus60 * L, 8), BondOrder::Single);
        return true;
    }
    if (lbl == "iPr") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t m1 = addAtom(p0 + dPlus60 * L, 6);
        uint32_t m2 = addAtom(p0 + dMinus60 * L, 6);
        addBond(atomId, m1, BondOrder::Single);
        addBond(atomId, m2, BondOrder::Single);
        return true;
    }
    if (lbl == "tBu") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t m1 = addAtom(p0 + outDir * L, 6);
        uint32_t m2 = addAtom(p0 + dPlus90 * L, 6);
        uint32_t m3 = addAtom(p0 - dPlus90 * L, 6);
        addBond(atomId, m1, BondOrder::Single);
        addBond(atomId, m2, BondOrder::Single);
        addBond(atomId, m3, BondOrder::Single);
        return true;
    }
    if (lbl == "CF3" || lbl == "F3C") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t f1 = addAtom(p0 + outDir * L, 9);
        uint32_t f2 = addAtom(p0 + dPlus90 * L, 9);
        uint32_t f3 = addAtom(p0 - dPlus90 * L, 9);
        addBond(atomId, f1, BondOrder::Single);
        addBond(atomId, f2, BondOrder::Single);
        addBond(atomId, f3, BondOrder::Single);
        return true;
    }
    if (lbl == "OMe" || lbl == "MeO") {
        root->atomicNumber = 8; root->customLabel.clear();
        uint32_t me = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, me, BondOrder::Single);
        return true;
    }
    if (lbl == "OEt" || lbl == "EtO") {
        root->atomicNumber = 8; root->customLabel.clear();
        uint32_t c1 = addAtom(p0 + dPlus60 * L, 6);
        uint32_t c2 = addAtom(p0 + dPlus60 * L + outDir * L, 6);
        addBond(atomId, c1, BondOrder::Single);
        addBond(c1, c2, BondOrder::Single);
        return true;
    }
    if (lbl == "CN" || lbl == "NC") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t n = addAtom(p0 + outDir * L, 7);
        addBond(atomId, n, BondOrder::Triple);
        for (uint32_t sid : boundSymIds) {
            if (ChemSymbolAnnotation* ms = findSymbolMutable(sid); ms && ms->attachedElementSymbol == "N") {
                ms->attachedAtomId = n;
                ms->attachedElementOccurrence = -1;
                ms->attachedElementSymbol.clear();
                if (const Atom* na = findAtom(n)) {
                    ms->offsetFromAtom = outDir * (ms->sizePt * 0.72f);
                    ms->pos = na->pos + ms->offsetFromAtom;
                }
            }
        }
        return true;
    }
    if (lbl == "N3") {
        root->atomicNumber = 7; root->customLabel.clear();
        uint32_t nMid = addAtom(p0 + outDir * L, 7);
        uint32_t nEnd = addAtom(p0 + outDir * (L * 2.0f), 7);
        if (Atom* m1 = findAtomMutable(nMid)) m1->charge = 1;
        if (Atom* m2 = findAtomMutable(nEnd)) m2->charge = -1;
        addBond(atomId, nMid, BondOrder::Double);
        addBond(nMid, nEnd, BondOrder::Double);
        return true;
    }
    if (lbl == "MgBr" || lbl == "BrMg") {
        root->atomicNumber = 12; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 35), BondOrder::Single);
        return true;
    }
    if (lbl == "ZnBr" || lbl == "BrZn") {
        root->atomicNumber = 30; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 35), BondOrder::Single);
        return true;
    }
    auto retargetDeprotonatedOxyAnionSymbols = [&](uint32_t oSingleId) {
        if (oSingleId == 0) return;
        for (uint32_t sid : boundSymIds) {
            ChemSymbolAnnotation* ms = findSymbolMutable(sid);
            if (!ms) continue;
            if (chemSymbolFormalChargeDelta(ms->kind) < 0) {
                ms->attachedAtomId = oSingleId;
                ms->attachedElementOccurrence = -1;
                ms->attachedElementSymbol.clear();
                if (const Atom* oa = findAtom(oSingleId)) {
                    ms->pos = oa->pos + outDir * (ms->sizePt * 0.72f);
                    ms->offsetFromAtom = ms->pos - oa->pos;
                }
            }
        }
    };
    auto retargetExplicitElementOxygenSymbols = [&](uint32_t oxoId, uint32_t oSingleId = 0) {
        for (uint32_t sid : boundSymIds) {
            ChemSymbolAnnotation* ms = findSymbolMutable(sid);
            if (!ms || ms->attachedElementSymbol != "O" || ms->attachedElementOccurrence < 0) continue;
            const uint32_t dstO = (oSingleId != 0 && ms->attachedElementOccurrence >= 1) ? oSingleId : oxoId;
            if (dstO == 0) continue;
            ms->attachedAtomId = dstO;
            ms->attachedElementOccurrence = -1;
            ms->attachedElementSymbol.clear();
            if (const Atom* oa = findAtom(dstO)) {
                const Vec2 d = (dstO == oxoId) ? dMinus60 : outDir;
                ms->offsetFromAtom = d * (ms->sizePt * 0.72f);
                ms->pos = oa->pos + ms->offsetFromAtom;
            }
        }
    };

    if (lbl == "Ac" || lbl == "Piv" || lbl == "Bz" || lbl == "CHO" || lbl == "OHC" ||
        lbl == "COOH" || lbl == "CO2H" || lbl == "HOOC" || lbl == "HO2C" ||
        lbl == "COO" || lbl == "OOC" || ((!nbs.empty()) && (lbl == "CO2" || lbl == "O2C")) ||
        lbl == "CONH2" || lbl == "H2NOC" ||
        lbl == "CO2Me" || lbl == "COOMe" || lbl == "MeO2C" || lbl == "MeOOC" ||
        lbl == "CO2Et" || lbl == "COOEt" || lbl == "EtO2C" || lbl == "EtOOC" ||
        lbl == "Boc" || lbl == "Cbz" || lbl == "Fmoc") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t oxo = addAtom(p0 + dMinus60 * L, 8);
        addBond(atomId, oxo, BondOrder::Double);
        if (lbl == "CHO" || lbl == "OHC") {
            retargetExplicitElementOxygenSymbols(oxo);
            return true;
        }
        if (lbl == "Ac") {
            addBond(atomId, addAtom(p0 + dPlus60 * L, 6), BondOrder::Single);
            retargetExplicitElementOxygenSymbols(oxo);
            return true;
        }
        if (lbl == "Piv") {
            uint32_t tb = addAtom(p0 + dPlus60 * L, 6);
            addBond(atomId, tb, BondOrder::Single);
            if (Atom* mtb = findAtomMutable(tb)) mtb->customLabel = "tBu";
            expandNicknameAtom(tb, L);
            retargetExplicitElementOxygenSymbols(oxo);
            return true;
        }
        if (lbl == "Bz") {
            uint32_t ph = addAtom(p0 + dPlus60 * L, 6);
            addBond(atomId, ph, BondOrder::Single);
            if (Atom* mph = findAtomMutable(ph)) mph->customLabel = "Ph";
            expandNicknameAtom(ph, L);
            retargetExplicitElementOxygenSymbols(oxo);
            return true;
        }
        if (lbl == "CONH2" || lbl == "H2NOC") {
            uint32_t nAmide = addAtom(p0 + dPlus60 * L, 7);
            addBond(atomId, nAmide, BondOrder::Single);
            for (uint32_t sid : boundSymIds) {
                if (ChemSymbolAnnotation* ms = findSymbolMutable(sid); ms && ms->attachedElementSymbol == "N") {
                    ms->attachedAtomId = nAmide;
                    ms->attachedElementOccurrence = -1;
                    ms->attachedElementSymbol.clear();
                    if (const Atom* na = findAtom(nAmide)) {
                        ms->pos = na->pos + dPlus60 * (ms->sizePt * 0.72f);
                        ms->offsetFromAtom = ms->pos - na->pos;
                    }
                }
            }
            retargetExplicitElementOxygenSymbols(oxo);
            return true;
        }
        uint32_t oSingle = addAtom(p0 + dPlus60 * L, 8);
        addBond(atomId, oSingle, BondOrder::Single);
        if (lbl == "COOH" || lbl == "CO2H" || lbl == "HOOC" || lbl == "HO2C") {
            for (uint32_t sid : boundSymIds) {
                ChemSymbolAnnotation* ms = findSymbolMutable(sid);
                if (ms && chemSymbolFormalChargeDelta(ms->kind) < 0 && ms->attachedElementSymbol == "O") {
                    ms->attachedAtomId = oSingle;
                    ms->attachedElementOccurrence = -1;
                    ms->attachedElementSymbol.clear();
                    if (const Atom* oa = findAtom(oSingle)) {
                        ms->pos = oa->pos + outDir * (ms->sizePt * 0.72f);
                        ms->offsetFromAtom = ms->pos - oa->pos;
                    }
                }
            }
            retargetExplicitElementOxygenSymbols(oxo, oSingle);
            return true;
        }
        if (lbl == "COO" || lbl == "OOC" || lbl == "CO2" || lbl == "O2C") {
            if (Atom* mr = findAtomMutable(atomId); mr && mr->charge < 0) {
                if (Atom* mo = findAtomMutable(oSingle)) {
                    mo->charge = static_cast<int8_t>(std::clamp(int(mo->charge) + int(mr->charge), -4, 4));
                }
                mr->charge = 0;
            }
            retargetDeprotonatedOxyAnionSymbols(oSingle);
            if (effectiveAtomCharge(oSingle) == 0) {
                if (Atom* mo = findAtomMutable(oSingle)) mo->explicitHydrogens = int8_t(0);
            }
            return true;
        }
        retargetExplicitElementOxygenSymbols(oxo, oSingle);
        Vec2 pNext = p0 + dPlus60 * L + outDir * L;
        uint32_t cAlk = addAtom(pNext, 6);
        addBond(oSingle, cAlk, BondOrder::Single);
        if (lbl == "CO2Et" || lbl == "COOEt" || lbl == "EtO2C" || lbl == "EtOOC") {
            addBond(cAlk, addAtom(pNext + dPlus60 * L, 6), BondOrder::Single);
        } else if (lbl == "Boc") {
            addBond(cAlk, addAtom(pNext + outDir * L, 6), BondOrder::Single);
            addBond(cAlk, addAtom(pNext + dPlus90 * L, 6), BondOrder::Single);
            addBond(cAlk, addAtom(pNext - dPlus90 * L, 6), BondOrder::Single);
        } else if (lbl == "Cbz") {
            uint32_t ph = addAtom(pNext + dPlus60 * L, 6);
            addBond(cAlk, ph, BondOrder::Single);
            if (Atom* mph = findAtomMutable(ph)) mph->customLabel = "Ph";
            expandNicknameAtom(ph, L);
        } else if (lbl == "Fmoc") {
            // 9-Fluorenylmethyl (CH2-CH-(C6H4-C6H4) -> C15H11O2)
            Vec2 pCh = pNext + outDir * L;
            uint32_t c9 = addAtom(pCh, 6);
            addBond(cAlk, c9, BondOrder::Single);
            uint32_t a1 = addAtom(pCh + outDir.rotated( 54.0f * kDegToRad) * L, 6);
            uint32_t a2 = addAtom(pCh + outDir.rotated(-54.0f * kDegToRad) * L, 6);
            uint32_t b1 = addAtom(pCh + outDir * (L * 1.62f) + dPlus90 * (L * 0.5f), 6);
            uint32_t b2 = addAtom(pCh + outDir * (L * 1.62f) - dPlus90 * (L * 0.5f), 6);
            addBond(c9, a1, BondOrder::Single);
            addBond(c9, a2, BondOrder::Single);
            addBond(b1, b2, BondOrder::Single);
            uint32_t ab1 = addBond(a1, b1, BondOrder::Double);
            uint32_t ab2 = addBond(a2, b2, BondOrder::Double);
            fuseRingOnBond(ab1, 6, true);
            fuseRingOnBond(ab2, 6, true);
        }
        return true;
    }
    if (lbl == "OAc" || lbl == "AcO" || lbl == "OBz" || lbl == "BzO" ||
        lbl == "OiPr" || lbl == "iPrO" || lbl == "OtBu" || lbl == "tBuO" ||
        lbl == "OBn" || lbl == "BnO" || lbl == "OPMB" || lbl == "PMBO" ||
        lbl == "OMOM" || lbl == "MOMO" || lbl == "OTf" || lbl == "TfO" ||
        lbl == "OTs" || lbl == "TsO" || lbl == "OMs" || lbl == "MsO") {
        root->atomicNumber = 8; root->customLabel.clear();
        uint32_t sub = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, sub, BondOrder::Single);
        std::string child = "Me";
        if (lbl == "OAc" || lbl == "AcO") child = "Ac";
        else if (lbl == "OBz" || lbl == "BzO") child = "Bz";
        else if (lbl == "OiPr" || lbl == "iPrO") child = "iPr";
        else if (lbl == "OtBu" || lbl == "tBuO") child = "tBu";
        else if (lbl == "OBn" || lbl == "BnO") child = "Bn";
        else if (lbl == "OPMB" || lbl == "PMBO") child = "PMB";
        else if (lbl == "OMOM" || lbl == "MOMO") child = "MOM";
        else if (lbl == "OTf" || lbl == "TfO") child = "Tf";
        else if (lbl == "OTs" || lbl == "TsO") child = "Ts";
        else if (lbl == "OMs" || lbl == "MsO") child = "Ms";
        if (Atom* m = findAtomMutable(sub)) m->customLabel = child;
        expandNicknameAtom(sub, L);
        return true;
    }
    if (lbl == "PMB") {
        root->atomicNumber = 6; root->customLabel.clear();
        Vec2 pIpso = p0 + dPlus60 * L;
        uint32_t ipso = addAtom(pIpso, 6);
        addBond(atomId, ipso, BondOrder::Single);
        Vec2 rc = pIpso + outDir * L;
        std::vector<uint32_t> ringIds = {ipso};
        float baseAng = std::atan2(-outDir.y, -outDir.x);
        for (int k = 1; k < 6; ++k) {
            float a = baseAng + float(k) * 60.0f * kDegToRad;
            ringIds.push_back(addAtom(rc + Vec2{std::cos(a), std::sin(a)} * L, 6));
        }
        for (int k = 0; k < 6; ++k) {
            addBond(ringIds[k], ringIds[(k + 1) % 6], (k % 2 == 0) ? BondOrder::Double : BondOrder::Single);
        }
        uint32_t ome = addAtom(findAtom(ringIds[3])->pos + outDir * L, 8);
        addBond(ringIds[3], ome, BondOrder::Single);
        addBond(ome, addAtom(findAtom(ome)->pos + dPlus60 * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "MOM") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t o = addAtom(p0 + dPlus60 * L, 8);
        addBond(atomId, o, BondOrder::Single);
        addBond(o, addAtom(p0 + dPlus60 * L + outDir * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "Ts" || lbl == "Ms" || lbl == "Tf" || lbl == "SO2Me" || lbl == "MeO2S" ||
        lbl == "SO3H" || lbl == "HO3S" || ((!nbs.empty()) && (lbl == "SO3" || lbl == "O3S"))) {
        root->atomicNumber = 16; root->customLabel.clear();
        uint32_t oxo1 = addAtom(p0 + dPlus90 * L, 8);
        addBond(atomId, oxo1, BondOrder::Double);
        addBond(atomId, addAtom(p0 - dPlus90 * L, 8), BondOrder::Double);
        if (lbl == "SO3H" || lbl == "HO3S" || lbl == "SO3" || lbl == "O3S") {
            uint32_t oSingle = addAtom(p0 + outDir * L, 8);
            addBond(atomId, oSingle, BondOrder::Single);
            if (lbl == "SO3H" || lbl == "HO3S") {
                for (uint32_t sid : boundSymIds) {
                    ChemSymbolAnnotation* ms = findSymbolMutable(sid);
                    if (ms && chemSymbolFormalChargeDelta(ms->kind) < 0 && ms->attachedElementSymbol == "O") {
                        ms->attachedAtomId = oSingle;
                        ms->attachedElementOccurrence = -1;
                        ms->attachedElementSymbol.clear();
                        if (const Atom* oa = findAtom(oSingle)) {
                            ms->pos = oa->pos + outDir * (ms->sizePt * 0.72f);
                            ms->offsetFromAtom = ms->pos - oa->pos;
                        }
                    }
                }
                return true;
            }
            if (lbl == "SO3" || lbl == "O3S") {
                if (Atom* mr = findAtomMutable(atomId); mr && mr->charge < 0) {
                    if (Atom* mo = findAtomMutable(oSingle)) {
                        mo->charge = static_cast<int8_t>(std::clamp(int(mo->charge) + int(mr->charge), -4, 4));
                    }
                    mr->charge = 0;
                }
                retargetDeprotonatedOxyAnionSymbols(oSingle);
                if (effectiveAtomCharge(oSingle) == 0) {
                    if (Atom* mo = findAtomMutable(oSingle)) mo->explicitHydrogens = int8_t(0);
                }
            }
            return true;
        }
        uint32_t tail = addAtom(p0 + outDir * L, 6);
        addBond(atomId, tail, BondOrder::Single);
        if (lbl == "Tf") {
            if (Atom* mt = findAtomMutable(tail)) mt->customLabel = "CF3";
            expandNicknameAtom(tail, L);
        } else if (lbl == "Ts") {
            Vec2 rc = (p0 + outDir * L) + outDir * L;
            std::vector<uint32_t> ringIds = {tail};
            float baseAng = std::atan2(-outDir.y, -outDir.x);
            for (int k = 1; k < 6; ++k) {
                float a = baseAng + float(k) * 60.0f * kDegToRad;
                ringIds.push_back(addAtom(rc + Vec2{std::cos(a), std::sin(a)} * L, 6));
            }
            for (int k = 0; k < 6; ++k) {
                addBond(ringIds[k], ringIds[(k + 1) % 6], (k % 2 == 0) ? BondOrder::Double : BondOrder::Single);
            }
            addBond(ringIds[3], addAtom(findAtom(ringIds[3])->pos + outDir * L, 6), BondOrder::Single);
        }
        return true;
    }
    if (lbl == "SMe" || lbl == "MeS" || lbl == "SPh" || lbl == "PhS") {
        root->atomicNumber = 16; root->customLabel.clear();
        uint32_t c = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, c, BondOrder::Single);
        if (lbl == "SPh" || lbl == "PhS") {
            if (Atom* mc = findAtomMutable(c)) mc->customLabel = "Ph";
            expandNicknameAtom(c, L);
        }
        return true;
    }
    if (lbl == "NMe2" || lbl == "Me2N") {
        root->atomicNumber = 7; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + dPlus60 * L, 6), BondOrder::Single);
        addBond(atomId, addAtom(p0 + dMinus60 * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "NHAc" || lbl == "AcHN" || lbl == "NHTs" || lbl == "TsHN" ||
        lbl == "NHCbz" || lbl == "CbzHN" || lbl == "NHFmoc" || lbl == "FmocHN") {
        root->atomicNumber = 7; root->customLabel.clear();
        uint32_t sub = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, sub, BondOrder::Single);
        std::string child = "Ac";
        if (lbl == "NHTs" || lbl == "TsHN") child = "Ts";
        else if (lbl == "NHCbz" || lbl == "CbzHN") child = "Cbz";
        else if (lbl == "NHFmoc" || lbl == "FmocHN") child = "Fmoc";
        if (Atom* m = findAtomMutable(sub)) m->customLabel = child;
        expandNicknameAtom(sub, L);
        return true;
    }
    if (lbl == "SiMe3" || lbl == "Me3Si") {
        root->atomicNumber = 14; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 6), BondOrder::Single);
        addBond(atomId, addAtom(p0 + dPlus90 * L, 6), BondOrder::Single);
        addBond(atomId, addAtom(p0 - dPlus90 * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "SiEt3" || lbl == "Et3Si") {
        root->atomicNumber = 14; root->customLabel.clear();
        for (Vec2 d : {outDir, dPlus90, Vec2{-dPlus90.x, -dPlus90.y}}) {
            uint32_t c1 = addAtom(p0 + d * L, 6);
            addBond(atomId, c1, BondOrder::Single);
            addBond(c1, addAtom(p0 + d * (L * 1.85f), 6), BondOrder::Single);
        }
        return true;
    }
    if (lbl == "SnBu3" || lbl == "Bu3Sn") {
        root->atomicNumber = 50; root->customLabel.clear();
        for (Vec2 d : {outDir, dPlus90, Vec2{-dPlus90.x, -dPlus90.y}}) {
            uint32_t c1 = addAtom(p0 + d * L, 6);
            addBond(atomId, c1, BondOrder::Single);
            if (Atom* mc = findAtomMutable(c1)) mc->customLabel = "nBu";
            expandNicknameAtom(c1, L);
        }
        return true;
    }
    if (lbl == "OTMS" || lbl == "TMSO" || lbl == "OTIPS" || lbl == "TIPSO") {
        root->atomicNumber = 8; root->customLabel.clear();
        Vec2 pSi = p0 + dPlus60 * L;
        uint32_t si = addAtom(pSi, 14);
        addBond(atomId, si, BondOrder::Single);
        bool tips = (lbl == "OTIPS" || lbl == "TIPSO");
        for (Vec2 d : {outDir, dPlus90, Vec2{-dPlus90.x, -dPlus90.y}}) {
            uint32_t c = addAtom(pSi + d * L, 6);
            addBond(si, c, BondOrder::Single);
            if (tips) {
                if (Atom* mc = findAtomMutable(c)) mc->customLabel = "iPr";
                expandNicknameAtom(c, L);
            }
        }
        return true;
    }
    if (lbl == "PPh2" || lbl == "Ph2P") {
        root->atomicNumber = 15; root->customLabel.clear();
        for (Vec2 d : {dPlus60, dMinus60}) {
            uint32_t ph = addAtom(p0 + d * L, 6);
            addBond(atomId, ph, BondOrder::Single);
            if (Atom* mph = findAtomMutable(ph)) mph->customLabel = "Ph";
            expandNicknameAtom(ph, L);
        }
        return true;
    }
    if (lbl == "PO(OEt)2" || lbl == "(EtO)2OP") {
        root->atomicNumber = 15; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 8), BondOrder::Double);
        for (Vec2 d : {dPlus90, Vec2{-dPlus90.x, -dPlus90.y}}) {
            uint32_t oet = addAtom(p0 + d * L, 8);
            addBond(atomId, oet, BondOrder::Single);
            if (Atom* moet = findAtomMutable(oet)) moet->customLabel = "OEt";
            expandNicknameAtom(oet, L);
        }
        return true;
    }
    if (lbl == "NO2" || lbl == "O2N") {
        root->atomicNumber = 7; root->charge = 1; root->customLabel.clear();
        uint32_t o1 = addAtom(p0 + dMinus60 * L, 8);
        uint32_t o2 = addAtom(p0 + dPlus60 * L, 8);
        if (Atom* mo2 = findAtomMutable(o2)) mo2->charge = -1;
        addBond(atomId, o1, BondOrder::Double);
        addBond(atomId, o2, BondOrder::Single);
        return true;
    }
    if (lbl == "Ph" || lbl == "C6H5") {
        root->atomicNumber = 6; root->customLabel.clear();
        Vec2 ringCenter = p0 + outDir * L;
        std::vector<uint32_t> ringIds = {atomId};
        float baseAng = std::atan2(-outDir.y, -outDir.x);
        for (int k = 1; k < 6; ++k) {
            float a = baseAng + float(k) * 60.0f * kDegToRad;
            ringIds.push_back(addAtom(ringCenter + Vec2{std::cos(a), std::sin(a)} * L, 6));
        }
        for (int k = 0; k < 6; ++k) {
            addBond(ringIds[k], ringIds[(k + 1) % 6], (k % 2 == 0) ? BondOrder::Double : BondOrder::Single);
        }
        return true;
    }
    if (lbl == "Bn") {
        root->atomicNumber = 6; root->customLabel.clear();
        uint32_t ipso = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, ipso, BondOrder::Single);
        Vec2 rc = (p0 + dPlus60 * L) + outDir * L;
        std::vector<uint32_t> ringIds = {ipso};
        float baseAng = std::atan2(-outDir.y, -outDir.x);
        for (int k = 1; k < 6; ++k) {
            float a = baseAng + float(k) * 60.0f * kDegToRad;
            ringIds.push_back(addAtom(rc + Vec2{std::cos(a), std::sin(a)} * L, 6));
        }
        for (int k = 0; k < 6; ++k) {
            addBond(ringIds[k], ringIds[(k + 1) % 6], (k % 2 == 0) ? BondOrder::Double : BondOrder::Single);
        }
        return true;
    }
    if (lbl == "NHBoc" || lbl == "BocHN") {
        root->atomicNumber = 7; root->customLabel.clear();
        uint32_t cCarb = addAtom(p0 + dPlus60 * L, 6);
        addBond(atomId, cCarb, BondOrder::Single);
        if (Atom* mc = findAtomMutable(cCarb)) mc->customLabel = "Boc";
        expandNicknameAtom(cCarb, L);
        return true;
    }
    if (lbl == "TMS") {
        root->atomicNumber = 14; root->customLabel.clear();
        addBond(atomId, addAtom(p0 + outDir * L, 6), BondOrder::Single);
        addBond(atomId, addAtom(p0 + dPlus90 * L, 6), BondOrder::Single);
        addBond(atomId, addAtom(p0 - dPlus90 * L, 6), BondOrder::Single);
        return true;
    }
    if (lbl == "OTBS" || lbl == "TBSO") {
        root->atomicNumber = 8; root->customLabel.clear();
        Vec2 pSi = p0 + dPlus60 * L;
        uint32_t si = addAtom(pSi, 14);
        addBond(atomId, si, BondOrder::Single);
        addBond(si, addAtom(pSi + dPlus90 * L, 6), BondOrder::Single);
        addBond(si, addAtom(pSi - dPlus90 * L, 6), BondOrder::Single);
        uint32_t tb = addAtom(pSi + outDir * L, 6);
        addBond(si, tb, BondOrder::Single);
        if (Atom* mtb = findAtomMutable(tb)) mtb->customLabel = "tBu";
        expandNicknameAtom(tb, L);
        return true;
    }
    return false;
}

size_t ChemGraph::expandAllNicknames(float bondLengthPt) {
    size_t count = 0;
    for (int pass = 0; pass < 4; ++pass) {
        std::vector<uint32_t> candIds;
        for (const auto& a : atoms_) {
            if (!a.customLabel.empty()) candIds.push_back(a.id);
        }
        if (candIds.empty()) break;
        bool expandedThisPass = false;
        for (uint32_t aid : candIds) {
            if (expandNicknameAtom(aid, bondLengthPt)) {
                ++count;
                expandedThisPass = true;
            }
        }
        if (!expandedThisPass) break;
    }
    return count;
}

bool ChemGraph::contractSelectionToNickname(const std::unordered_set<uint32_t>& selectedAtoms, const std::string& nickname) {
    if (selectedAtoms.size() < 2 || nickname.empty()) return false;

    // Verify selectedAtoms forms a single connected subgraph!
    std::unordered_set<uint32_t> visited;
    std::queue<uint32_t> q;
    uint32_t start = *selectedAtoms.begin();
    visited.insert(start);
    q.push(start);
    while (!q.empty()) {
        uint32_t u = q.front();
        q.pop();
        for (uint32_t nb : neighborAtoms(u)) {
            if (selectedAtoms.count(nb) && visited.insert(nb).second) q.push(nb);
        }
    }
    if (visited.size() != selectedAtoms.size()) return false;

    uint32_t attachAtomId = 0;
    int externalBondCount = 0;
    for (uint32_t aid : selectedAtoms) {
        for (uint32_t nb : neighborAtoms(aid)) {
            if (!selectedAtoms.count(nb)) {
                ++externalBondCount;
                if (attachAtomId != 0 && attachAtomId != aid) return false;
                attachAtomId = aid;
            }
        }
    }
    if (externalBondCount > 1) return false;
    if (attachAtomId == 0) attachAtomId = start;

    std::vector<uint32_t> toRemove;
    for (uint32_t aid : selectedAtoms) {
        if (aid != attachAtomId) toRemove.push_back(aid);
    }
    for (uint32_t rid : toRemove) removeAtom(rid);

    if (Atom* root = findAtomMutable(attachAtomId)) {
        root->atomicNumber = 6;
        root->isotope = 0;
        root->charge = 0;
        root->customLabel = nickname;
    }
    bumpRevision();
    return true;
}

// ============================================================================
// 3-Atom Bond Angle (`∠ABC`) Perception & Scaffold-Preserving Adjustment
// ============================================================================
bool ChemGraph::findSelectedBondAngleTriplet(const std::unordered_set<uint32_t>& selectedAtoms,
                                             uint32_t& outVertexB,
                                             uint32_t& outArmA,
                                             uint32_t& outArmC,
                                             float* outAngleDeg) const {
    outVertexB = outArmA = outArmC = 0;
    if (selectedAtoms.size() != 3) return false;
    std::vector<uint32_t> ids(selectedAtoms.begin(), selectedAtoms.end());
    std::sort(ids.begin(), ids.end());

    int pairBonds = (findBondBetween(ids[0], ids[1]) ? 1 : 0) +
                    (findBondBetween(ids[1], ids[2]) ? 1 : 0) +
                    (findBondBetween(ids[2], ids[0]) ? 1 : 0);
    // Reject 3-membered cyclopropane full-ring selection where all 3 vertices are symmetric (no unique ∠ABC vertex!)
    if (pairBonds != 2) return false;

    for (int i = 0; i < 3; ++i) {
        uint32_t bCand = ids[size_t(i)];
        uint32_t aCand = ids[size_t((i + 1) % 3)];
        uint32_t cCand = ids[size_t((i + 2) % 3)];
        if (findBondBetween(bCand, aCand) && findBondBetween(bCand, cCand)) {
            const Atom* pB = findAtom(bCand);
            const Atom* pA = findAtom(aCand);
            const Atom* pC = findAtom(cCand);
            if (!pB || !pA || !pC) return false;
            outVertexB = bCand;
            outArmA = std::min(aCand, cCand);
            outArmC = std::max(aCand, cCand);
            if (outAngleDeg) {
                const Atom* qA = findAtom(outArmA);
                const Atom* qC = findAtom(outArmC);
                Vec2 uA = (qA->pos - pB->pos).normalized();
                Vec2 uC = (qC->pos - pB->pos).normalized();
                float cs = std::clamp(uA.dot(uC), -1.0f, 1.0f);
                *outAngleDeg = std::acos(cs) * kRadToDeg;
            }
            return true;
        }
    }
    return false;
}

bool ChemGraph::setBondAngleDeg(uint32_t vertexB, uint32_t armA, uint32_t armC, float targetAngleDeg) {
    const Atom* pB = findAtom(vertexB);
    const Atom* pA = findAtom(armA);
    const Atom* pC = findAtom(armC);
    if (!pB || !pA || !pC || !findBondBetween(vertexB, armA) || !findBondBetween(vertexB, armC)) return false;

    targetAngleDeg = std::clamp(targetAngleDeg, 5.0f, 179.5f);

    auto bfsBranch = [&](uint32_t startArm, uint32_t otherArm, bool& touchesOtherArm) {
        std::unordered_set<uint32_t> vis;
        std::queue<uint32_t> q;
        vis.insert(startArm);
        q.push(startArm);
        touchesOtherArm = false;
        while (!q.empty()) {
            uint32_t u = q.front();
            q.pop();
            for (uint32_t nb : neighborAtoms(u)) {
                if (nb == vertexB) continue;
                if (nb == otherArm) touchesOtherArm = true;
                if (vis.insert(nb).second) q.push(nb);
            }
        }
        return vis;
    };

    bool sharedRing = false;
    auto branchA = bfsBranch(armA, armC, sharedRing);
    bool dummyRing = false;
    auto branchC = bfsBranch(armC, armA, dummyRing);

    uint32_t fixedArm = armA;
    uint32_t movArm   = armC;
    std::vector<uint32_t> movingIds;

    if (sharedRing) {
        // Endocyclic angle: move only the less-substituted arm atom itself so the rest of the ring stays anchored!
        if (neighborAtoms(armA).size() < neighborAtoms(armC).size()) {
            fixedArm = armC;
            movArm   = armA;
        }
        movingIds.push_back(movArm);
    } else {
        // Scaffold-Preserving Rule: keep LARGER scaffold 100% stationary (0.000 pt); rotate ONLY smaller substituent!
        if (branchC.size() <= branchA.size()) {
            fixedArm = armA;
            movArm   = armC;
            movingIds.assign(branchC.begin(), branchC.end());
        } else {
            fixedArm = armC;
            movArm   = armA;
            movingIds.assign(branchA.begin(), branchA.end());
        }
    }

    const Atom* fAtom = findAtom(fixedArm);
    const Atom* mAtom = findAtom(movArm);
    Vec2 uFixed = (fAtom->pos - pB->pos).normalized();
    Vec2 uMov   = (mAtom->pos - pB->pos).normalized();
    float curSigned = std::atan2(uFixed.cross(uMov), uFixed.dot(uMov)); // (-pi, pi]
    float signSide  = (curSigned >= -1e-4f) ? 1.0f : -1.0f;
    float desiredSigned = signSide * (targetAngleDeg * kDegToRad);
    float deltaRad = desiredSigned - curSigned;
    if (std::abs(deltaRad) < 1e-5f) return true;

    rotateAtoms(movingIds, pB->pos, deltaRad);
    return true;
}

// ============================================================================
// Front / Back Bond Layering (`置于前层 F2` / `置于后层 F3`)
// ============================================================================
void ChemGraph::bringBondsToFront(const std::vector<uint32_t>& bondIds) {
    if (bondIds.empty()) return;
    std::unordered_set<uint32_t> selSet(bondIds.begin(), bondIds.end());
    int maxOtherZ = 0;
    int minSelZ = INT32_MAX;
    bool anyOther = false;
    for (const auto& b : bonds_) {
        if (selSet.count(b.id)) {
            minSelZ = std::min(minSelZ, b.zLayer);
        } else {
            maxOtherZ = anyOther ? std::max(maxOtherZ, b.zLayer) : b.zLayer;
            anyOther = true;
        }
    }
    if (minSelZ == INT32_MAX) return;
    int shift = (anyOther ? maxOtherZ : 0) + 1 - minSelZ;
    if (shift <= 0) shift = 1;
    for (uint32_t bid : bondIds) {
        if (Bond* mb = findBondMutable(bid)) mb->zLayer += shift;
    }
    bumpRevision();
}

void ChemGraph::sendBondsToBack(const std::vector<uint32_t>& bondIds) {
    if (bondIds.empty()) return;
    std::unordered_set<uint32_t> selSet(bondIds.begin(), bondIds.end());
    int minOtherZ = 0;
    int maxSelZ = INT32_MIN;
    bool anyOther = false;
    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if ((a0 && a0->newmanRingRadiusPt > 0.1f) || (a1 && a1->newmanRingRadiusPt > 0.1f)) continue;
        if (selSet.count(b.id)) {
            maxSelZ = std::max(maxSelZ, b.zLayer);
        } else {
            minOtherZ = anyOther ? std::min(minOtherZ, b.zLayer) : b.zLayer;
            anyOther = true;
        }
    }
    if (maxSelZ == INT32_MIN) return;
    int shift = (anyOther ? minOtherZ : 0) - 1 - maxSelZ;
    if (shift >= 0) shift = -1;
    for (uint32_t bid : bondIds) {
        if (Bond* mb = findBondMutable(bid)) mb->zLayer += shift;
    }
    bumpRevision();
}

// ============================================================================
// Rotate a structure in 3D, rotate around a bond, or flatten its coordinates to the page.
// ============================================================================
void ChemGraph::syncMultiAttachmentNodes() {
    for (auto& a : atoms_) {
        if (a.nodeKind == SpecialNodeKind::StandardAtom || a.attachmentAtomIds.empty()) continue;
        Vec2 sumXY{0.0f, 0.0f};
        float sumZ = 0.0f;
        int nValid = 0;
        for (uint32_t hid : a.attachmentAtomIds) {
            if (const Atom* ha = findAtom(hid)) {
                sumXY += ha->pos;
                sumZ  += ha->posZ;
                ++nValid;
            }
        }
        if (nValid > 0) {
            Vec2 cXY = sumXY / float(nValid);
            float cZ = sumZ / float(nValid);
            if (a.nodeKind == SpecialNodeKind::MultiAttachment) {
                a.pos  = cXY;
                a.posZ = cZ;
            } else if (a.nodeKind == SpecialNodeKind::VariableAttachment) {
                // Keep VariableAttachment anchored gently near host ring interior toward its outgoing substituent
                Vec2 subDir{0.0f, 0.0f};
                for (uint32_t nb : neighborAtoms(a.id)) {
                    if (const Atom* na = findAtom(nb)) subDir += (na->pos - cXY).normalized();
                }
                a.pos  = cXY + subDir.normalized() * 2.2f;
                a.posZ = cZ;
            }
        }
    }
}

uint32_t ChemGraph::addMultiCenterAttachment(const std::vector<uint32_t>& hostAtomIds, bool variablePositional) {
    std::vector<uint32_t> cleanHosts;
    Vec2 sumXY{0.0f, 0.0f};
    float sumZ = 0.0f;
    for (uint32_t hid : hostAtomIds) {
        const Atom* ha = findAtom(hid);
        if (!ha || ha->nodeKind != SpecialNodeKind::StandardAtom || ha->atomicNumber == 0) continue;
        if (std::find(cleanHosts.begin(), cleanHosts.end(), hid) == cleanHosts.end()) {
            cleanHosts.push_back(hid);
            sumXY += ha->pos;
            sumZ  += ha->posZ;
        }
    }
    if (cleanHosts.size() < 2) return 0;

    uint32_t nid = addAtom(sumXY / float(cleanHosts.size()), 0);
    if (Atom* ma = findAtomMutable(nid)) {
        ma->posZ = sumZ / float(cleanHosts.size());
        ma->nodeKind = variablePositional ? SpecialNodeKind::VariableAttachment : SpecialNodeKind::MultiAttachment;
        ma->attachmentAtomIds = std::move(cleanHosts);
        ma->ignoreValenceWarning = true;
    }
    syncMultiAttachmentNodes();
    bumpRevision();
    return nid;
}

void ChemGraph::syncBondZLayersFrom3D(const std::unordered_set<uint32_t>& scopeAtoms) {
    bool any3D = false;
    for (const auto& a : atoms_) {
        if (!scopeAtoms.empty() && !scopeAtoms.count(a.id)) continue;
        if (std::abs(a.posZ) > 1e-3f) { any3D = true; break; }
    }
    if (!any3D) return;

    for (auto& b : bonds_) {
        if (!scopeAtoms.empty() && !scopeAtoms.count(b.atomA) && !scopeAtoms.count(b.atomB)) continue;
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if (!a0 || !a1) continue;
        if (a0->newmanRingRadiusPt > 0.1f || a1->newmanRingRadiusPt > 0.1f) continue;
        float zMid = 0.5f * (a0->posZ + a1->posZ);
        b.zLayer = int(std::round(zMid * 100.0f));
    }
}

void ChemGraph::rotate3DPerspective(const std::vector<uint32_t>& movingAtoms,
                                    Vec3 pivot3D,
                                    float rxRad,
                                    float ryRad,
                                    float rzRad,
                                    bool syncCrossingZLayers) {
    if (movingAtoms.empty()) return;
    std::unordered_set<uint32_t> mSet(movingAtoms.begin(), movingAtoms.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(mSet);
    for (uint32_t aid : movingAtoms) {
        Atom* a = findAtomMutable(aid);
        if (!a) continue;
        Vec3 rel{a->pos.x - pivot3D.x, a->pos.y - pivot3D.y, a->posZ - pivot3D.z};
        if (std::abs(ryRad) > 1e-6f) rel = rel.rotatedY(ryRad);
        if (std::abs(rxRad) > 1e-6f) rel = rel.rotatedX(rxRad);
        if (std::abs(rzRad) > 1e-6f) rel = rel.rotatedZ(rzRad);
        a->pos.x = pivot3D.x + rel.x;
        a->pos.y = pivot3D.y + rel.y;
        a->posZ  = pivot3D.z + rel.z;
    }
    for (const auto& [sid, hid] : floatingSyms) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            Vec3 rel{s->pos.x - pivot3D.x, s->pos.y - pivot3D.y, 0.0f};
            if (std::abs(ryRad) > 1e-6f) rel = rel.rotatedY(ryRad);
            if (std::abs(rxRad) > 1e-6f) rel = rel.rotatedX(rxRad);
            if (std::abs(rzRad) > 1e-6f) rel = rel.rotatedZ(rzRad);
            s->pos.x = pivot3D.x + rel.x;
            s->pos.y = pivot3D.y + rel.y;
            if (const Atom* ha = findAtom(hid)) {
                s->attachedAtomId = hid;
                s->offsetFromAtom = s->pos - ha->pos;
            }
        }
    }
    syncMultiAttachmentNodes();
    if (syncCrossingZLayers) syncBondZLayersFrom3D(mSet);
    syncAttachedSymbols();
    syncOwnedCaptions(mSet, {}, {});
    bumpRevision();
}

void ChemGraph::rotate3DAroundAxis(const std::vector<uint32_t>& movingAtoms,
                                   Vec3 pivot3D,
                                   Vec3 axisUnit,
                                   float angleRad,
                                   bool syncCrossingZLayers) {
    if (movingAtoms.empty() || std::abs(angleRad) < 1e-6f) return;
    std::unordered_set<uint32_t> mSet(movingAtoms.begin(), movingAtoms.end());
    const auto floatingSyms = collectResolvedFloatingSymbolsForAtoms(mSet);
    for (uint32_t aid : movingAtoms) {
        Atom* a = findAtomMutable(aid);
        if (!a) continue;
        Vec3 rel{a->pos.x - pivot3D.x, a->pos.y - pivot3D.y, a->posZ - pivot3D.z};
        rel = rel.rotatedAroundAxis(axisUnit, angleRad);
        a->pos.x = pivot3D.x + rel.x;
        a->pos.y = pivot3D.y + rel.y;
        a->posZ  = pivot3D.z + rel.z;
    }
    for (const auto& [sid, hid] : floatingSyms) {
        if (ChemSymbolAnnotation* s = findSymbolMutable(sid)) {
            Vec3 rel{s->pos.x - pivot3D.x, s->pos.y - pivot3D.y, 0.0f};
            rel = rel.rotatedAroundAxis(axisUnit, angleRad);
            s->pos.x = pivot3D.x + rel.x;
            s->pos.y = pivot3D.y + rel.y;
            if (const Atom* ha = findAtom(hid)) {
                s->attachedAtomId = hid;
                s->offsetFromAtom = s->pos - ha->pos;
            }
        }
    }
    syncMultiAttachmentNodes();
    if (syncCrossingZLayers) syncBondZLayersFrom3D(mSet);
    syncAttachedSymbols();
    syncOwnedCaptions(mSet, {}, {});
    bumpRevision();
}

void ChemGraph::flatten3DPerspective(const std::unordered_set<uint32_t>& scopeAtoms) {
    bool all = scopeAtoms.empty();
    for (auto& a : atoms_) {
        if (!all && !scopeAtoms.count(a.id)) continue;
        a.posZ = 0.0f;
        a.depthShade3D = false;
    }
    // Compress large 3D-derived zLayer integers cleanly to {-1, 0, +1} while keeping existing front/back crossings!
    for (auto& b : bonds_) {
        if (!all && !scopeAtoms.count(b.atomA) && !scopeAtoms.count(b.atomB)) continue;
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if ((a0 && a0->newmanRingRadiusPt > 0.1f) || (a1 && a1->newmanRingRadiusPt > 0.1f)) continue;
        if (b.zLayer > 4) b.zLayer = 1;
        else if (b.zLayer < -4) b.zLayer = -1;
    }
    syncMultiAttachmentNodes();
    bumpRevision();
}

// ============================================================================
// Template Attachment-Point Sprouting & Outward Bond-Fusion (`模板接点与并环交互`)
// ============================================================================
GraphSelectionSet ChemGraph::stampOrFuseTemplate(const ChemGraph& rawTpl,
                                                 uint32_t tplAttachAtomId,
                                                 uint32_t tplAttachBondId,
                                                 Vec2 targetCanvasPt,
                                                 uint32_t targetCanvasAtomId,
                                                 uint32_t targetCanvasBondId,
                                                 float targetBondLengthPt) {
    GraphSelectionSet resultSel;
    if (rawTpl.atoms().empty()) return resultSel;

    ChemGraph tpl = rawTpl;
    tpl.rescaleBondLengths({}, targetBondLengthPt);

    Vec2 tplCentroid{0.0f, 0.0f};
    int stdCount = 0;
    for (const auto& a : tpl.atoms()) {
        if (a.nodeKind == SpecialNodeKind::StandardAtom && a.atomicNumber != 0) {
            tplCentroid += a.pos;
            ++stdCount;
        }
    }
    if (stdCount > 0) tplCentroid = tplCentroid / float(stdCount);

    // 1. Bond-to-Bond Outward Ring Fusion!
    const Bond* canvasBond = (targetCanvasBondId != 0) ? findBond(targetCanvasBondId) : nullptr;
    if (canvasBond) {
        const Bond* tplBond = (tplAttachBondId != 0) ? tpl.findBond(tplAttachBondId) : nullptr;
        if (!tplBond && !tpl.bonds().empty()) {
            // Auto-pick the cleanest peripheral bond in `tpl` (farthest midpoint from tplCentroid, preferably single/aromatic)
            float bestScore = -1e9f;
            for (const auto& tb : tpl.bonds()) {
                const Atom* ta0 = tpl.findAtom(tb.atomA);
                const Atom* ta1 = tpl.findAtom(tb.atomB);
                if (!ta0 || !ta1) continue;
                Vec2 tMid = (ta0->pos + ta1->pos) * 0.5f;
                float distC = distance(tMid, tplCentroid);
                float degPen = float(tpl.neighborAtoms(tb.atomA).size() + tpl.neighborAtoms(tb.atomB).size()) * 1.5f;
                float sc = distC - degPen;
                if (sc > bestScore) { bestScore = sc; tplBond = &tb; }
            }
        }
        if (tplBond) {
            const Atom* cA = findAtom(canvasBond->atomA);
            const Atom* cB = findAtom(canvasBond->atomB);
            const Atom* tA = tpl.findAtom(tplBond->atomA);
            const Atom* tB = tpl.findAtom(tplBond->atomB);
            if (cA && cB && tA && tB) {
                float cLen = distance(cA->pos, cB->pos);
                float tLen = distance(tA->pos, tB->pos);
                if (cLen > 1e-3f && tLen > 1e-3f) {
                    Vec2 cMid  = (cA->pos + cB->pos) * 0.5f;
                    Vec2 cAxis = (cB->pos - cA->pos) / cLen;
                    Vec2 nLeft = cAxis.perp();
                    float sideScore = 0.0f;
                    for (uint32_t nb : neighborAtoms(canvasBond->atomA)) {
                        if (nb != canvasBond->atomB) {
                            if (const Atom* na = findAtom(nb)) sideScore += (na->pos - cMid).dot(nLeft);
                        }
                    }
                    for (uint32_t nb : neighborAtoms(canvasBond->atomB)) {
                        if (nb != canvasBond->atomA) {
                            if (const Atom* na = findAtom(nb)) sideScore += (na->pos - cMid).dot(nLeft);
                        }
                    }
                    Vec2 outwardNormal = (sideScore <= 0.0f) ? nLeft : (nLeft * -1.0f);

                    Vec2 restSum{0.0f, 0.0f};
                    int restN = 0;
                    auto tplSmallRing = tpl.findSmallestRingForBond(tplBond->id);
                    if (tplSmallRing.size() >= 3) {
                        for (uint32_t rid : tplSmallRing) {
                            if (rid == tplBond->atomA || rid == tplBond->atomB) continue;
                            if (const Atom* ra = tpl.findAtom(rid)) { restSum += ra->pos; ++restN; }
                        }
                    }
                    if (restN == 0) {
                        for (uint32_t nb : tpl.neighborAtoms(tplBond->atomA)) {
                            if (nb != tplBond->atomB) if (const Atom* na = tpl.findAtom(nb)) { restSum += na->pos; ++restN; }
                        }
                        for (uint32_t nb : tpl.neighborAtoms(tplBond->atomB)) {
                            if (nb != tplBond->atomA) if (const Atom* na = tpl.findAtom(nb)) { restSum += na->pos; ++restN; }
                        }
                    }
                    Vec2 tplRest = (restN > 0) ? (restSum / float(restN)) : tplCentroid;
                    float scale = cLen / tLen;

                    // Test BOTH proper SO(2) orientations (`tA->cA, tB->cB` vs `tA->cB, tB->cA`):
                    // Rotating 180° flips normal side while strictly preserving 2D chiral determinant (+1)!
                    auto evalOrientation = [&](Vec2 dstForTA, Vec2 dstForTB, float& outRotRad, float& outOutwardDot) {
                        Vec2 srcVec = tB->pos - tA->pos;
                        Vec2 dstVec = dstForTB - dstForTA;
                        outRotRad = std::atan2(dstVec.y, dstVec.x) - std::atan2(srcVec.y, srcVec.x);
                        Vec2 mappedRest = dstForTA + (tplRest - tA->pos).rotated(outRotRad) * scale;
                        outOutwardDot = (mappedRest - cMid).dot(outwardNormal);
                    };

                    float rot1 = 0.0f, dot1 = 0.0f;
                    float rot2 = 0.0f, dot2 = 0.0f;
                    evalOrientation(cA->pos, cB->pos, rot1, dot1);
                    evalOrientation(cB->pos, cA->pos, rot2, dot2);

                    bool useFirst = (dot1 >= dot2);
                    uint32_t mappedCA = useFirst ? canvasBond->atomA : canvasBond->atomB;
                    uint32_t mappedCB = useFirst ? canvasBond->atomB : canvasBond->atomA;
                    Vec2 anchorOrigin = findAtom(mappedCA)->pos;
                    float chosenRot   = useFirst ? rot1 : rot2;

                    std::unordered_map<uint32_t, uint32_t> atomMap;
                    atomMap[tplBond->atomA] = mappedCA;
                    atomMap[tplBond->atomB] = mappedCB;
                    resultSel.atoms.insert(mappedCA);
                    resultSel.atoms.insert(mappedCB);
                    resultSel.bonds.insert(canvasBond->id);

                    for (const auto& ta : tpl.atoms()) {
                        if (ta.id == tplBond->atomA || ta.id == tplBond->atomB) continue;
                        Vec2 newPos = anchorOrigin + (ta.pos - tA->pos).rotated(chosenRot) * scale;
                        // Strictly fuse ONLY the two shared bond endpoints (NEVER merge a 3rd nearby atom!)
                        uint32_t nid = addAtom(newPos, ta.atomicNumber);
                        if (Atom* ma = findAtomMutable(nid)) {
                            ma->posZ = ta.posZ * scale;
                            ma->isotope = ta.isotope;
                            ma->charge = ta.charge;
                            ma->radicalSpinCode = ta.radicalSpinCode;
                            ma->explicitHydrogens = ta.explicitHydrogens;
                            ma->nodeKind = ta.nodeKind;
                            if (!ta.customLabel.empty()) ma->customLabel = ta.customLabel;
                            if (ta.customColor) ma->customColor = ta.customColor;
                        }
                        atomMap[ta.id] = nid;
                        resultSel.atoms.insert(nid);
                    }
                    for (const auto& ta : tpl.atoms()) {
                        if (ta.attachmentAtomIds.empty() || !atomMap.count(ta.id)) continue;
                        if (Atom* ma = findAtomMutable(atomMap[ta.id])) {
                            for (uint32_t hid : ta.attachmentAtomIds) {
                                if (atomMap.count(hid)) ma->attachmentAtomIds.push_back(atomMap[hid]);
                            }
                        }
                    }
                    // A benzene template has the same two Kekulé phases as a ring drawn
                    // with the ring tool. Match it after the side chains have been copied.
                    std::unordered_set<uint32_t> aromaticEdges;
                    std::vector<uint32_t> mappedRing;
                    if (tplSmallRing.size() == 6) {
                        BondOrder previous = tplBond->order; // shared edge closes the cycle
                        for (size_t i = 0; i < 6; ++i) {
                            const Bond* edge = tpl.findBondBetween(tplSmallRing[i], tplSmallRing[(i + 1) % 6]);
                            bool alternating = (previous == BondOrder::Single && edge->order == BondOrder::Double) ||
                                               (previous == BondOrder::Double && edge->order == BondOrder::Single);
                            bool circle = previous == BondOrder::Aromatic && edge->order == BondOrder::Aromatic;
                            if (edge->stereo != BondStereo::Plain || (!alternating && !circle)) {
                                aromaticEdges.clear();
                                mappedRing.clear();
                                break;
                            }
                            previous = edge->order;
                            aromaticEdges.insert(edge->id);
                            mappedRing.push_back(atomMap.at(tplSmallRing[i]));
                        }
                    }

                    for (const auto& tb : tpl.bonds()) {
                        if (tb.id == tplBond->id || aromaticEdges.count(tb.id)) continue;
                        uint32_t u = atomMap[tb.atomA];
                        uint32_t v = atomMap[tb.atomB];
                        if (u == v || findBondBetween(u, v)) continue;
                        BondOrder ord = tb.order;
                        if (ord == BondOrder::Double && (bondOrderSum(u) >= 3 || bondOrderSum(v) >= 3)) {
                            ord = BondOrder::Single;
                        }
                        uint32_t nbid = addBond(u, v, ord, tb.stereo);
                        resultSel.bonds.insert(nbid);
                    }
                    if (!mappedRing.empty()) {
                        addRingBonds(mappedRing, true);
                        for (size_t i = 0; i < mappedRing.size(); ++i)
                            resultSel.bonds.insert(findBondBetween(mappedRing[i], mappedRing[(i + 1) % mappedRing.size()])->id);
                    }
                    for (const auto& ts : tpl.symbols()) {
                        const uint32_t th = (ts.attachedAtomId != 0) ? ts.attachedAtomId : tpl.resolveSymbolHostAtomId(ts);
                        if (th == 0 || !atomMap.count(th)) continue;
                        const Atom* dstHost = findAtom(atomMap[th]);
                        const Atom* srcHost = tpl.findAtom(th);
                        if (!dstHost || !srcHost) continue;
                        ChemSymbolAnnotation cs = ts;
                        cs.attachedAtomId = dstHost->id;
                        cs.offsetFromAtom = (ts.pos - srcHost->pos).rotated(chosenRot) * scale;
                        cs.pos = dstHost->pos + cs.offsetFromAtom;
                        cs.angleRad += chosenRot;
                        cs.sizePt = std::clamp(cs.sizePt * scale, 4.0f, 48.0f);
                        addSymbol(cs);
                    }
                    syncMultiAttachmentNodes();
                    bumpRevision();
                    return resultSel;
                }
            }
        }
    }

    // 2. Atom-to-Atom Sprout / Direct Terminal Attachment!
    const Atom* canvasAtom = (targetCanvasAtomId != 0) ? findAtom(targetCanvasAtomId) : nullptr;
    if (canvasAtom) {
        const Atom* tplAttach = (tplAttachAtomId != 0) ? tpl.findAtom(tplAttachAtomId) : nullptr;
        if (!tplAttach) {
            // Auto-pick peripheral lowest-degree standard atom in `tpl`
            float bestScore = -1e9f;
            for (const auto& ta : tpl.atoms()) {
                if (ta.nodeKind != SpecialNodeKind::StandardAtom || ta.atomicNumber == 0) continue;
                float distC = distance(ta.pos, tplCentroid);
                float degPen = float(tpl.neighborAtoms(ta.id).size()) * 8.0f;
                float sc = distC - degPen;
                if (sc > bestScore) { bestScore = sc; tplAttach = &ta; }
            }
        }
        if (tplAttach) {
            const uint32_t canvasAnchorId  = canvasAtom->id;
            const Vec2     canvasAnchorPos = canvasAtom->pos;
            const uint8_t  canvasAnchorZ   = canvasAtom->atomicNumber;
            const bool     canvasNoCustom  = canvasAtom->customLabel.empty();

            Vec2 outDir = computeSproutDirection(canvasAnchorId);
            Vec2 tplOutFromAttach = (tplCentroid - tplAttach->pos);
            float rotRad = 0.0f;
            if (tplOutFromAttach.lengthSq() > 1e-4f) {
                rotRad = std::atan2(outDir.y, outDir.x) - std::atan2(tplOutFromAttach.y, tplOutFromAttach.x);
            }

            // If clicking a terminal unsubstituted carbon stub (degree <= 1, e.g. end of a sprouted methyl),
            // merge `tplAttach` directly onto `canvasAnchorId`; otherwise sprout an exocyclic bond of length `targetBondLengthPt`!
            bool mergeDirectly = (neighborAtoms(canvasAnchorId).size() <= 1 &&
                                  canvasAnchorZ == 6 && canvasNoCustom &&
                                  bondOrderSum(canvasAnchorId) + tpl.bondOrderSum(tplAttach->id) <=
                                      maxAllowedNeutralValence(tplAttach->atomicNumber));

            Vec2 attachWorldPos = mergeDirectly
                ? canvasAnchorPos
                : (canvasAnchorPos + outDir * targetBondLengthPt);

            std::unordered_map<uint32_t, uint32_t> atomMap;
            if (mergeDirectly) {
                if (Atom* mc = findAtomMutable(canvasAnchorId)) {
                    mc->atomicNumber = tplAttach->atomicNumber;
                    mc->isotope = tplAttach->isotope;
                    mc->charge = tplAttach->charge;
                    mc->radicalSpinCode = tplAttach->radicalSpinCode;
                    mc->explicitHydrogens = tplAttach->explicitHydrogens;
                    mc->customLabel = tplAttach->customLabel;
                }
                atomMap[tplAttach->id] = canvasAnchorId;
                resultSel.atoms.insert(canvasAnchorId);
            }

            for (const auto& ta : tpl.atoms()) {
                if (mergeDirectly && ta.id == tplAttach->id) continue;
                Vec2 newPos = attachWorldPos + (ta.pos - tplAttach->pos).rotated(rotRad);
                uint32_t nid = addAtom(newPos, ta.atomicNumber);
                if (Atom* ma = findAtomMutable(nid)) {
                    ma->posZ = ta.posZ;
                    ma->isotope = ta.isotope;
                    ma->charge = ta.charge;
                    ma->radicalSpinCode = ta.radicalSpinCode;
                    ma->explicitHydrogens = ta.explicitHydrogens;
                    ma->nodeKind = ta.nodeKind;
                    ma->customLabel = ta.customLabel;
                    ma->customColor = ta.customColor;
                }
                atomMap[ta.id] = nid;
                resultSel.atoms.insert(nid);
            }
            if (!mergeDirectly) {
                uint32_t exoBond = addBond(canvasAnchorId, atomMap[tplAttach->id], BondOrder::Single, BondStereo::Plain);
                resultSel.bonds.insert(exoBond);
            }
            for (const auto& ta : tpl.atoms()) {
                if (ta.attachmentAtomIds.empty() || !atomMap.count(ta.id)) continue;
                if (Atom* ma = findAtomMutable(atomMap[ta.id])) {
                    for (uint32_t hid : ta.attachmentAtomIds) {
                        if (atomMap.count(hid)) ma->attachmentAtomIds.push_back(atomMap[hid]);
                    }
                }
            }
            for (const auto& tb : tpl.bonds()) {
                uint32_t u = atomMap[tb.atomA];
                uint32_t v = atomMap[tb.atomB];
                if (u != v && !findBondBetween(u, v)) {
                    resultSel.bonds.insert(addBond(u, v, tb.order, tb.stereo));
                }
            }
            for (const auto& ts : tpl.symbols()) {
                const uint32_t th = (ts.attachedAtomId != 0) ? ts.attachedAtomId : tpl.resolveSymbolHostAtomId(ts);
                if (th == 0 || !atomMap.count(th)) continue;
                const Atom* dstHost = findAtom(atomMap[th]);
                const Atom* srcHost = tpl.findAtom(th);
                if (!dstHost || !srcHost) continue;
                ChemSymbolAnnotation cs = ts;
                cs.attachedAtomId = dstHost->id;
                cs.offsetFromAtom = (ts.pos - srcHost->pos).rotated(rotRad);
                cs.pos = dstHost->pos + cs.offsetFromAtom;
                cs.angleRad += rotRad;
                addSymbol(cs);
            }
            syncMultiAttachmentNodes();
            bumpRevision();
            return resultSel;
        }
    }

    // 3. Standalone Placement at `targetCanvasPt`
    resultSel = mergeSubgraphWithSelection(tpl, targetCanvasPt - tplCentroid);
    syncMultiAttachmentNodes();
    return resultSel;
}

ChemGraph ChemGraph::previewStampedTemplate(const ChemGraph& canvas,
                                            const ChemGraph& tpl,
                                            uint32_t tplAttachAtomId,
                                            uint32_t tplAttachBondId,
                                            Vec2 targetCanvasPt,
                                            uint32_t targetCanvasAtomId,
                                            uint32_t targetCanvasBondId,
                                            float targetBondLengthPt) {
    ChemGraph sandbox = canvas;
    GraphSelectionSet added = sandbox.stampOrFuseTemplate(
        tpl, tplAttachAtomId, tplAttachBondId, targetCanvasPt, targetCanvasAtomId, targetCanvasBondId, targetBondLengthPt);
    return sandbox.extractSubgraph(added);
}

// ============================================================================
// Retrosynthetic Disconnection (`✂⇒`) & Stereodefined L/D Peptide Sequence Builder
// ============================================================================
bool ChemGraph::applyRetrosyntheticDisconnection(Vec2 slashStart, Vec2 slashEnd, std::string* outSummary) {
    uint32_t targetBondId = 0;
    Vec2 crossPt{};
    for (const auto& b : bonds_) {
        const Atom* a0 = findAtom(b.atomA);
        const Atom* a1 = findAtom(b.atomB);
        if (!a0 || !a1) continue;
        if (segmentIntersectionInterior(slashStart, slashEnd, a0->pos, a1->pos, 0.05f, nullptr, &crossPt)) {
            targetBondId = b.id;
            break;
        }
    }
    if (targetBondId == 0) return false;
    const Bond* cb = findBond(targetBondId);
    const Atom* aA = findAtom(cb->atomA);
    const Atom* aB = findAtom(cb->atomB);
    if (!cb || !aA || !aB) return false;

    Vec2 bondDir = (aB->pos - aA->pos).normalized();
    Vec2 perpDir = bondDir.perp();

    // Classic Corey retrosynthetic double-wavy/parallel disconnection ticks across the strategic bond!
    for (float sgn : {-1.1f, 1.1f}) {
        PenCurve tick;
        tick.smoothSpline = true;
        tick.pattern = StrokePattern::Wavy;
        tick.lineWidthPt = 0.65f;
        tick.color = ColorRGBA::fromHex(0x0284C7);
        Vec2 sh = bondDir * sgn;
        tick.anchors = {crossPt + sh + perpDir * 8.5f, crossPt + sh - perpDir * 8.5f};
        addCurve(tick);
    }

    Rect2D compBox{};
    MoleculeComponent comp = connectedComponent(cb->atomA);
    bool initB = false;
    for (uint32_t aid : comp.atomIds) {
        if (const Atom* a = findAtom(aid)) {
            if (!initB) { compBox = {a->pos.x, a->pos.y, a->pos.x, a->pos.y}; initB = true; }
            else compBox.include(a->pos);
        }
    }
    Vec2 arrowStart{compBox.maxX + 16.0f, compBox.center().y};
    Vec2 arrowEnd{compBox.maxX + 62.0f, compBox.center().y};
    ReactionArrow retro = ReactionArrow::makeStraight(0, arrowStart, arrowEnd, ArrowKind::Retrosynthetic);
    retro.customColor = ColorRGBA::fromHex(0x0284C7);
    addArrow(retro);

    // Clone target component to the right of `⇒` and sever `targetBondId` to produce actual precursor synthon(s)!
    std::string eA = elementInfo(aA->atomicNumber).symbol;
    std::string eB = elementInfo(aB->atomicNumber).symbol;
    GraphSelectionSet compSel;
    compSel.atoms.insert(comp.atomIds.begin(), comp.atomIds.end());
    compSel.bonds.insert(comp.bondIds.begin(), comp.bondIds.end());
    ChemGraph precursorSub;
    std::unordered_map<uint32_t, uint32_t> oldToSub;
    for (uint32_t aid : comp.atomIds) {
        if (const Atom* origA = findAtom(aid)) {
            uint32_t nid = precursorSub.addAtom(origA->pos, origA->atomicNumber);
            if (Atom* ma = precursorSub.findAtomMutable(nid)) {
                ma->isotope = origA->isotope;
                ma->charge = origA->charge;
                ma->radicalSpinCode = origA->radicalSpinCode;
                ma->explicitHydrogens = origA->explicitHydrogens;
                ma->customLabel = origA->customLabel;
                ma->customColor = origA->customColor;
            }
            oldToSub[aid] = nid;
        }
    }
    for (const auto& s : symbols_) {
        const uint32_t hid = (s.attachedAtomId != 0) ? s.attachedAtomId : resolveSymbolHostAtomId(s);
        if (hid != 0 && oldToSub.count(hid)) {
            ChemSymbolAnnotation cs = s;
            cs.attachedAtomId = oldToSub[hid];
            if (const Atom* ha = findAtom(hid)) cs.offsetFromAtom = s.pos - ha->pos;
            precursorSub.addSymbol(cs);
        }
    }
    for (uint32_t bid : comp.bondIds) {
        if (bid == targetBondId) continue; // Sever strategic bond!
        if (const Bond* origB = findBond(bid)) {
            precursorSub.addBond(oldToSub[origB->atomA], oldToSub[origB->atomB], origB->order, origB->stereo);
        }
    }
    auto precComps = precursorSub.allConnectedComponents();
    if (precComps.size() >= 2) {
        // Separate disconnected acyclic precursor fragments cleanly with a '+' caption between them!
        std::sort(precComps.begin(), precComps.end(), [](const MoleculeComponent& c1, const MoleculeComponent& c2) {
            return c1.centroid.x < c2.centroid.x;
        });
        float curLeftX = arrowEnd.x + 22.0f;
        for (size_t fi = 0; fi < precComps.size(); ++fi) {
            Rect2D fb{};
            bool fInit = false;
            for (uint32_t aid : precComps[fi].atomIds) {
                if (const Atom* pa = precursorSub.findAtom(aid)) {
                    if (!fInit) { fb = {pa->pos.x, pa->pos.y, pa->pos.x, pa->pos.y}; fInit = true; }
                    else fb.include(pa->pos);
                }
            }
            GraphSelectionSet fsel;
            fsel.atoms.insert(precComps[fi].atomIds.begin(), precComps[fi].atomIds.end());
            fsel.bonds.insert(precComps[fi].bondIds.begin(), precComps[fi].bondIds.end());
            ChemGraph fGraph = precursorSub.extractSubgraph(fsel);
            Vec2 shift{curLeftX - fb.minX, compBox.center().y - fb.center().y};
            mergeSubgraphWithSelection(fGraph, shift);
            curLeftX += fb.width() + 28.0f;
            if (fi + 1 < precComps.size()) {
                TextCaption plusCap;
                plusCap.pos = {curLeftX - 16.0f, compBox.center().y + 3.5f};
                plusCap.text = "+";
                plusCap.fontSizePt = 10.5f;
                plusCap.bold = true;
                addCaption(plusCap);
            }
        }
    } else {
        // Ring-opening disconnection -> single open-chain precursor to the right of `⇒`!
        Vec2 shift{(arrowEnd.x + 22.0f) - compBox.minX, 0.0f};
        mergeSubgraphWithSelection(precursorSub, shift);
    }

    if (outSummary) {
        *outSummary = "逆合成断键生成前体 (Corey Disconnection): 已切断 " + eA + "—" + eB + " 键并生成前体结构";
    }
    bumpRevision();
    return true;
}

GraphSelectionSet ChemGraph::addPeptideSequence(const std::string& sequenceText,
                                                Vec2 startCenter,
                                                float bondLengthPt,
                                                std::string* outError) {
    GraphSelectionSet sel;
    const float L = std::max(8.0f, bondLengthPt);

    struct ResidueSpec {
        std::string code3;
        bool isD = false;
    };

    // Trim whitespace
    std::string raw;
    for (char ch : sequenceText) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') raw.push_back(ch);
    }
    if (raw.empty()) {
        if (outError) *outError = "请输入多肽序列（如 Ac-Ala-Gly-Phe-NH2 或 AGFV）。";
        return sel;
    }

    std::string nTerm = "H";
    std::string cTerm = "OH";
    std::vector<ResidueSpec> residues;

    auto map1To3 = [](char c) -> std::string {
        switch (std::toupper(static_cast<unsigned char>(c))) {
            case 'A': return "Ala"; case 'G': return "Gly"; case 'V': return "Val";
            case 'L': return "Leu"; case 'I': return "Ile"; case 'F': return "Phe";
            case 'Y': return "Tyr"; case 'W': return "Trp"; case 'S': return "Ser";
            case 'T': return "Thr"; case 'C': return "Cys"; case 'M': return "Met";
            case 'D': return "Asp"; case 'E': return "Glu"; case 'N': return "Asn";
            case 'Q': return "Gln"; case 'K': return "Lys"; case 'R': return "Arg";
            case 'H': return "His"; case 'P': return "Pro";
            default:  return {};
        }
    };

    auto normalize3 = [](std::string tok, ResidueSpec& outSpec) -> bool {
        outSpec.isD = false;
        if (tok.size() >= 4 && (tok.rfind("D-", 0) == 0 || tok.rfind("d-", 0) == 0)) {
            outSpec.isD = true;
            tok = tok.substr(2);
        } else if (tok.size() >= 4 && (tok.rfind("L-", 0) == 0 || tok.rfind("l-", 0) == 0)) {
            outSpec.isD = false;
            tok = tok.substr(2);
        } else if (tok.size() == 4 && (tok[0] == 'd' || tok[0] == 'D') && std::isupper(static_cast<unsigned char>(tok[1]))) {
            outSpec.isD = true;
            tok = tok.substr(1);
        } else if (tok.size() == 4 && (tok[0] == 'l' || tok[0] == 'L') && std::isupper(static_cast<unsigned char>(tok[1]))) {
            outSpec.isD = false;
            tok = tok.substr(1);
        }
        if (tok.size() != 3) return false;
        tok[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(tok[0])));
        tok[1] = static_cast<char>(std::tolower(static_cast<unsigned char>(tok[1])));
        tok[2] = static_cast<char>(std::tolower(static_cast<unsigned char>(tok[2])));
        static const std::unordered_set<std::string> kValid3 = {
            "Ala","Gly","Val","Leu","Ile","Phe","Tyr","Trp","Ser","Thr",
            "Cys","Met","Asp","Glu","Asn","Gln","Lys","Arg","His","Pro"
        };
        if (!kValid3.count(tok)) return false;
        outSpec.code3 = tok;
        return true;
    };

    ResidueSpec single3Probe;
    if (raw.find('-') != std::string::npos || (raw.size() <= 4 && normalize3(raw, single3Probe))) {
        std::vector<std::string> parts;
        std::stringstream ss(raw);
        std::string item;
        while (std::getline(ss, item, '-')) {
            if (!item.empty()) parts.push_back(item);
        }
        for (size_t i = 0; i < parts.size(); ++i) {
            const std::string& p = parts[i];
            if (i == 0 && (p == "H" || p == "H2N" || p == "Ac" || p == "Boc" || p == "Fmoc" || p == "Cbz")) {
                nTerm = (p == "H2N") ? "H" : p;
                continue;
            }
            if (i + 1 == parts.size() && (p == "OH" || p == "NH2" || p == "OMe" || p == "OEt" || p == "OtBu")) {
                cTerm = p;
                continue;
            }
            if ((p == "D" || p == "d" || p == "L" || p == "l") && i + 1 < parts.size()) {
                ResidueSpec sp;
                if (normalize3(p + "-" + parts[i + 1], sp)) {
                    residues.push_back(sp);
                    ++i;
                    continue;
                }
            }
            ResidueSpec sp;
            if (normalize3(p, sp)) {
                residues.push_back(sp);
            } else if (p.size() == 1 && !map1To3(p[0]).empty()) {
                residues.push_back({map1To3(p[0]), std::islower(static_cast<unsigned char>(p[0])) != 0});
            } else {
                if (outError) *outError = "无法识别的氨基酸残基缩写: " + p;
                return sel;
            }
        }
    } else {
        for (char c : raw) {
            std::string c3 = map1To3(c);
            if (c3.empty()) {
                if (outError) *outError = std::string("无法识别的单字母氨基酸代码: ") + c;
                return sel;
            }
            residues.push_back({c3, std::islower(static_cast<unsigned char>(c)) != 0});
        }
    }

    if (residues.empty()) {
        if (outError) *outError = "序列中不包含有效氨基酸残基。";
        return sel;
    }

    // Build clean extended trans zig-zag peptide backbone from left to right!
    // Step along X: cos(30°) * L, alternating Y: ±0.5 * L
    const float dx = L * 0.8660254f;
    const float dy = L * 0.50f;
    const size_t totalBackboneNodes = residues.size() * 3 + 1;
    Vec2 origin{startCenter.x - float(totalBackboneNodes - 1) * dx * 0.5f, startCenter.y};

    auto backbonePos = [&](size_t k) -> Vec2 {
        // Peak (even k) has smaller Y (higher on screen); valley (odd k) has larger Y (lower on screen)!
        float yOff = (k % 2 == 0) ? (-dy * 0.5f) : (+dy * 0.5f);
        return {origin.x + float(k) * dx, origin.y + yOff};
    };
    auto outVerticalDir = [&](size_t k) -> Vec2 {
        return (k % 2 == 0) ? Vec2{0.0f, -1.0f} : Vec2{0.0f, 1.0f};
    };

    ChemGraph pep;
    uint32_t prevCarbonylId = 0;

    for (size_t ri = 0; ri < residues.size(); ++ri) {
        const auto& res = residues[ri];
        size_t kN  = ri * 3;
        size_t kCA = ri * 3 + 1;
        size_t kCO = ri * 3 + 2;

        uint32_t nId  = pep.addAtom(backbonePos(kN), 7);
        uint32_t caId = pep.addAtom(backbonePos(kCA), 6);
        uint32_t coId = pep.addAtom(backbonePos(kCO), 6);

        if (prevCarbonylId != 0) {
            pep.addBond(prevCarbonylId, nId, BondOrder::Single);
        } else if (nTerm != "H") {
            Vec2 pCap = pep.findAtom(nId)->pos + Vec2{-dx, (kN % 2 == 0) ? dy : -dy};
            uint32_t capId = pep.addAtom(pCap, 6);
            if (Atom* mc = pep.findAtomMutable(capId)) mc->customLabel = nTerm;
            pep.addBond(capId, nId, BondOrder::Single);
        }

        pep.addBond(nId, caId, BondOrder::Single);
        pep.addBond(caId, coId, BondOrder::Single);

        // Carbonyl =O along vertical apex
        Vec2 vCO = outVerticalDir(kCO);
        uint32_t oxoId = pep.addAtom(pep.findAtom(coId)->pos + vCO * L, 8);
        pep.addBond(coId, oxoId, BondOrder::Double);

        // Side-chain at Cα!
        // Verify exact IUPAC L-amino acid stereochemistry in zig-zag trans chain:
        // At odd kCA (valley, pointing DOWN +Y on screen, N at top-left, C=O at top-right):
        //   CIP priorities: 1 = -NH-, 2 = -C(=O)-, 3 = -R (or 2 = -CH2SH for Cys!), 4 = -H.
        //   In right-handed math coords (+X right, +Y up): N=(-cos30, +sin30), CO=(+cos30, +sin30), R=(0, -1).
        //   For L-(S) at valley kCA (odd): SolidWedge (+Z towards viewer) gives (S)!
        //   At peak kCA (even, pointing UP -Y on screen, N at bottom-left, C=O at bottom-right):
        //   HashedWedge (-Z away from viewer) gives (S)!
        if (res.code3 != "Gly") {
            Vec2 vCA = outVerticalDir(kCA);
            bool peakUp = (kCA % 2 == 0);
            // Follow the peptide backbone from the N terminus to the C terminus.
            // For an L residue, draw the side chain on a solid wedge at a peak and a hashed wedge at a valley.
            BondStereo st = peakUp ? BondStereo::SolidWedge : BondStereo::HashedWedge;
            if (res.isD) {
                st = (st == BondStereo::SolidWedge) ? BondStereo::HashedWedge : BondStereo::SolidWedge;
            }

            if (res.code3 == "Pro") {
                // Pyrrolidine 5-ring closing back to `nId`
                Vec2 pCB = pep.findAtom(caId)->pos + vCA * L;
                Vec2 pCD = pep.findAtom(nId)->pos  + vCA * L;
                Vec2 pCG = (pCB + pCD) * 0.5f + vCA * (L * 0.55f);
                uint32_t cb = pep.addAtom(pCB, 6);
                uint32_t cg = pep.addAtom(pCG, 6);
                uint32_t cd = pep.addAtom(pCD, 6);
                pep.addBond(caId, cb, BondOrder::Single, st);
                pep.addBond(cb, cg, BondOrder::Single);
                pep.addBond(cg, cd, BondOrder::Single);
                pep.addBond(cd, nId, BondOrder::Single);
            } else {
                Vec2 pCB = pep.findAtom(caId)->pos + vCA * L;
                uint32_t cb = pep.addAtom(pCB, 6);
                pep.addBond(caId, cb, BondOrder::Single, st);

                Vec2 lat = Vec2{dx, vCA.y * dy};
                Vec2 latOpp = Vec2{-dx, vCA.y * dy};
                if (res.code3 == "Ala") {
                    // -CH3 already complete
                } else if (res.code3 == "Val") {
                    pep.addBond(cb, pep.addAtom(pCB + lat, 6), BondOrder::Single);
                    pep.addBond(cb, pep.addAtom(pCB + latOpp, 6), BondOrder::Single);
                } else if (res.code3 == "Leu") {
                    Vec2 pCG = pCB + lat;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    pep.addBond(cg, pep.addAtom(pCG + vCA * L, 6), BondOrder::Single);
                    pep.addBond(cg, pep.addAtom(pCG + Vec2{dx, -vCA.y * dy}, 6), BondOrder::Single);
                } else if (res.code3 == "Ile") {
                    // Natural L-Ile is (2S, 3S): add stereodefined Cβ methyl wedge!
                    BondStereo cbSt = res.isD
                        ? (peakUp ? BondStereo::SolidWedge : BondStereo::HashedWedge)
                        : (peakUp ? BondStereo::HashedWedge : BondStereo::SolidWedge);
                    pep.addBond(cb, pep.addAtom(pCB + latOpp, 6), BondOrder::Single, cbSt);
                    Vec2 pCG = pCB + lat;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    pep.addBond(cg, pep.addAtom(pCG + vCA * L, 6), BondOrder::Single);
                } else if (res.code3 == "Ser") {
                    pep.addBond(cb, pep.addAtom(pCB + lat, 8), BondOrder::Single);
                } else if (res.code3 == "Thr") {
                    // Natural L-Thr is (2S, 3R): add stereodefined Cβ -OH wedge!
                    BondStereo cbSt = res.isD
                        ? (peakUp ? BondStereo::HashedWedge : BondStereo::SolidWedge)
                        : (peakUp ? BondStereo::SolidWedge : BondStereo::HashedWedge);
                    pep.addBond(cb, pep.addAtom(pCB + lat, 8), BondOrder::Single, cbSt);
                    pep.addBond(cb, pep.addAtom(pCB + latOpp, 6), BondOrder::Single);
                } else if (res.code3 == "Cys") {
                    pep.addBond(cb, pep.addAtom(pCB + lat, 16), BondOrder::Single);
                } else if (res.code3 == "Met") {
                    Vec2 pCG = pCB + lat;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    Vec2 pSD = pCG + vCA * L;
                    uint32_t sd = pep.addAtom(pSD, 16);
                    pep.addBond(cg, sd, BondOrder::Single);
                    pep.addBond(sd, pep.addAtom(pSD + lat, 6), BondOrder::Single);
                } else if (res.code3 == "Phe" || res.code3 == "Tyr") {
                    Vec2 pIpso = pCB + vCA * L;
                    Vec2 rCenter = pIpso + vCA * L;
                    std::vector<uint32_t> ringIds = {pep.addAtom(pIpso, 6)};
                    pep.addBond(cb, ringIds[0], BondOrder::Single);
                    float baseAng = std::atan2(-vCA.y, -vCA.x);
                    for (int k = 1; k < 6; ++k) {
                        float a = baseAng + float(k) * 60.0f * kDegToRad;
                        ringIds.push_back(pep.addAtom(rCenter + Vec2{std::cos(a), std::sin(a)} * L, 6));
                    }
                    for (int k = 0; k < 6; ++k) {
                        pep.addBond(ringIds[k], ringIds[(k + 1) % 6], (k % 2 == 0) ? BondOrder::Double : BondOrder::Single);
                    }
                    if (res.code3 == "Tyr") {
                        Vec2 pPara = pep.findAtom(ringIds[3])->pos;
                        pep.addBond(ringIds[3], pep.addAtom(pPara + vCA * L, 8), BondOrder::Single);
                    }
                } else if (res.code3 == "Asp" || res.code3 == "Asn") {
                    Vec2 pCG = pCB + vCA * L;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    pep.addBond(cg, pep.addAtom(pCG + latOpp, 8), BondOrder::Double);
                    pep.addBond(cg, pep.addAtom(pCG + lat, (res.code3 == "Asp") ? 8 : 7), BondOrder::Single);
                } else if (res.code3 == "Glu" || res.code3 == "Gln") {
                    Vec2 pCG = pCB + lat;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    Vec2 pCD = pCG + vCA * L;
                    uint32_t cd = pep.addAtom(pCD, 6);
                    pep.addBond(cg, cd, BondOrder::Single);
                    pep.addBond(cd, pep.addAtom(pCD + latOpp, 8), BondOrder::Double);
                    pep.addBond(cd, pep.addAtom(pCD + lat, (res.code3 == "Glu") ? 8 : 7), BondOrder::Single);
                } else if (res.code3 == "Lys") {
                    Vec2 cur = pCB;
                    uint32_t prev = cb;
                    for (int step = 0; step < 3; ++step) {
                        cur = cur + ((step % 2 == 0) ? lat : (vCA * L));
                        uint32_t nx = pep.addAtom(cur, 6);
                        pep.addBond(prev, nx, BondOrder::Single);
                        prev = nx;
                    }
                    pep.addBond(prev, pep.addAtom(cur + vCA * L, 7), BondOrder::Single);
                } else if (res.code3 == "Arg") {
                    Vec2 pCG = pCB + lat;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    Vec2 pCD = pCG + vCA * L;
                    uint32_t cd = pep.addAtom(pCD, 6);
                    pep.addBond(cg, cd, BondOrder::Single);
                    Vec2 pNE = pCD + lat;
                    uint32_t ne = pep.addAtom(pNE, 7);
                    pep.addBond(cd, ne, BondOrder::Single);
                    Vec2 pCZ = pNE + vCA * L;
                    uint32_t cz = pep.addAtom(pCZ, 6);
                    pep.addBond(ne, cz, BondOrder::Single);
                    pep.addBond(cz, pep.addAtom(pCZ + latOpp, 7), BondOrder::Double);
                    pep.addBond(cz, pep.addAtom(pCZ + lat, 7), BondOrder::Single);
                } else if (res.code3 == "His") {
                    Vec2 pCG = pCB + vCA * L;
                    uint32_t cg = pep.addAtom(pCG, 6);
                    pep.addBond(cb, cg, BondOrder::Single);
                    float r5 = L / (2.0f * std::sin(kPi / 5.0f));
                    Vec2 c5 = pCG + vCA * r5;
                    float bAng = std::atan2(pCG.y - c5.y, pCG.x - c5.x);
                    std::vector<uint32_t> rIds = {cg};
                    for (int k = 1; k < 5; ++k) {
                        float a = bAng + float(k) * (2.0f * kPi / 5.0f);
                        uint8_t z = (k == 1 || k == 3) ? 7 : 6;
                        rIds.push_back(pep.addAtom(c5 + Vec2{std::cos(a), std::sin(a)} * r5, z));
                    }
                    for (int k = 0; k < 5; ++k) {
                        BondOrder bo = (k == 0 || k == 2) ? BondOrder::Double : BondOrder::Single;
                        pep.addBond(rIds[size_t(k)], rIds[size_t((k + 1) % 5)], bo);
                    }
                } else if (res.code3 == "Trp") {
                    Vec2 pC3 = pCB + vCA * L;
                    float r5 = L / (2.0f * std::sin(kPi / 5.0f));
                    Vec2 c5 = pC3 + vCA * r5;
                    float bAng = std::atan2(pC3.y - c5.y, pC3.x - c5.x);
                    std::vector<uint32_t> r5Ids = {pep.addAtom(pC3, 6)};
                    pep.addBond(cb, r5Ids[0], BondOrder::Single);
                    for (int k = 1; k < 5; ++k) {
                        float a = bAng + float(k) * (2.0f * kPi / 5.0f);
                        r5Ids.push_back(pep.addAtom(c5 + Vec2{std::cos(a), std::sin(a)} * r5, (k == 2) ? 7 : 6));
                    }
                    for (int k = 0; k < 5; ++k) {
                        pep.addBond(r5Ids[size_t(k)], r5Ids[size_t((k + 1) % 5)], (k == 0) ? BondOrder::Double : BondOrder::Single);
                    }
                    if (const Bond* fuseB = pep.findBondBetween(r5Ids[3], r5Ids[4])) {
                        pep.fuseRingOnBond(fuseB->id, 6, true);
                    }
                }
            }
        }
        prevCarbonylId = coId;
    }

    // C-terminal group on `prevCarbonylId`
    size_t kTerm = residues.size() * 3;
    Vec2 pCTerm = backbonePos(kTerm);
    if (cTerm == "OH") {
        pep.addBond(prevCarbonylId, pep.addAtom(pCTerm, 8), BondOrder::Single);
    } else if (cTerm == "NH2") {
        pep.addBond(prevCarbonylId, pep.addAtom(pCTerm, 7), BondOrder::Single);
    } else {
        uint32_t ctId = pep.addAtom(pCTerm, 8);
        if (Atom* mc = pep.findAtomMutable(ctId)) mc->customLabel = cTerm;
        pep.addBond(prevCarbonylId, ctId, BondOrder::Single);
    }

    pep.expandAllNicknames(L);
    sel = mergeSubgraphWithSelection(pep, {0.0f, 0.0f});
    bumpRevision();
    return sel;
}

} // namespace xdc
