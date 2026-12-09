// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

#include "Stoichiometry.hpp"
#include "IupacNomenclature.hpp"
#include "SpatialIndex.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace xdc {
namespace {

double stoichAtomicWeight(uint8_t z) {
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

std::string trimStr(std::string_view sv) {
    size_t b = 0;
    size_t e = sv.size();
    while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string replaceAllStr(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string normalizeUnicodeSubSuper(std::string s) {
    // Normalize common Unicode subscripts, dashes, micro signs, and hydrate dots
    s = replaceAllStr(std::move(s), "\xE2\x82\x80", "0");
    s = replaceAllStr(std::move(s), "\xE2\x82\x81", "1");
    s = replaceAllStr(std::move(s), "\xE2\x82\x82", "2");
    s = replaceAllStr(std::move(s), "\xE2\x82\x83", "3");
    s = replaceAllStr(std::move(s), "\xE2\x82\x84", "4");
    s = replaceAllStr(std::move(s), "\xE2\x82\x85", "5");
    s = replaceAllStr(std::move(s), "\xE2\x82\x86", "6");
    s = replaceAllStr(std::move(s), "\xE2\x82\x87", "7");
    s = replaceAllStr(std::move(s), "\xE2\x82\x88", "8");
    s = replaceAllStr(std::move(s), "\xE2\x82\x89", "9");
    s = replaceAllStr(std::move(s), "\xE2\x80\x90", "-");
    s = replaceAllStr(std::move(s), "\xE2\x80\x91", "-");
    s = replaceAllStr(std::move(s), "\xE2\x80\x93", "-");
    s = replaceAllStr(std::move(s), "\xE2\x80\x94", "-");
    s = replaceAllStr(std::move(s), "\xE2\x88\x92", "-");
    s = replaceAllStr(std::move(s), "\xC2\xB7", ".");     // middle dot ·
    s = replaceAllStr(std::move(s), "\xE2\x80\xA2", "."); // bullet •
    s = replaceAllStr(std::move(s), "\xE2\x8B\x85", "."); // dot operator ⋅
    return s;
}

std::string normalizeAbbrevExactKey(std::string_view raw) {
    std::string s = normalizeUnicodeSubSuper(stripChemMarkup(raw));
    s = trimStr(s);
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '-' || c == '_') continue;
        out.push_back(c);
    }
    return out;
}

std::string normalizeAbbrevKey(std::string_view raw) {
    return toLowerAscii(normalizeAbbrevExactKey(raw));
}

// Parse leading numeric value and trailing unit string cleanly (both raw whitespace-preserving and compact lowercase).
bool splitNumericAndUnitRaw(std::string_view raw, double& outVal, std::string& outUnitRaw, std::string& outUnitLower) {
    std::string s = normalizeUnicodeSubSuper(stripChemMarkup(raw));
    s = trimStr(s);
    if (s.empty()) return false;

    // Normalize both Greek mu (U+03BC = \xCE\xBC) and micro sign (U+00B5 = \xC2\xB5) to ASCII 'u'
    s = replaceAllStr(std::move(s), "\xCE\xBC", "u");
    s = replaceAllStr(std::move(s), "\xC2\xB5", "u");

    size_t pos = 0;
    bool hasDigit = false;
    bool hasDot = false;
    if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) ++pos;
    while (pos < s.size()) {
        char c = s[pos];
        if (c >= '0' && c <= '9') { hasDigit = true; ++pos; }
        else if (c == '.' && !hasDot) { hasDot = true; ++pos; }
        else break;
    }
    if (!hasDigit) return false;

    // Optional scientific exponent (e.g. 1e-4, 2.5E-3) ONLY when followed by optional sign + digit
    if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
        size_t ep = pos + 1;
        if (ep < s.size() && (s[ep] == '+' || s[ep] == '-')) ++ep;
        if (ep < s.size() && s[ep] >= '0' && s[ep] <= '9') {
            pos = ep;
            while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
        }
    }

    try {
        outVal = std::stod(s.substr(0, pos));
    } catch (...) {
        return false;
    }
    if (!std::isfinite(outVal)) return false;

    outUnitRaw = trimStr(s.substr(pos));
    outUnitLower.clear();
    for (char c : outUnitRaw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            outUnitLower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return true;
}

bool splitNumericAndUnit(std::string_view raw, double& outVal, std::string& outUnitLower) {
    std::string rawUnit;
    return splitNumericAndUnitRaw(raw, outVal, rawUnit, outUnitLower);
}

// Formats numbers cleanly:
// - Normal values (|v| >= 0.01): standard 2 decimal places ("2.00", "10.52", "4.40")
// - Sub-0.01 values in [1e-6, 0.01): fixed decimal notation preserving significant figures (e.g. 0.0089 mmol)
// - Positive values < 1e-6: 3-significant-figure scientific notation so positive values NEVER display as 0!
std::string formatQuantityNumber(double val) {
    if (!std::isfinite(val)) return "";
    if (val == 0.0) return "0.00";
    double av = std::abs(val);

    if (av >= 0.01) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2) << val;
        return oss.str();
    }
    if (av < 1e-6) {
        std::ostringstream oss;
        oss << std::scientific << std::setprecision(2) << val;
        return oss.str();
    }

    // Small positive value in [1e-6, 0.01) in the lowest unit (e.g. 0.0089 mmol -> "0.0089")
    int leadZeroExp = static_cast<int>(std::floor(-std::log10(av)));
    int prec = std::clamp(leadZeroExp + 3, 3, 9);
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(prec) << val;
    std::string out = oss.str();
    if (out.find('.') != std::string::npos) {
        while (out.size() > 1 && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
    }
    return out;
}

// Functional-group superatom tokens recognized inside explicit chemical formulas (case-sensitive!)
struct SuperatomGroupDef {
    const char* token;
    std::vector<std::pair<uint8_t, int>> elems;
};

const std::vector<SuperatomGroupDef>& formulaSuperatomGroups() {
    // Ordered longest-first so "TBDPS" matches before "TB", "OAc" before "Ac", "iPr" before "Pr", etc.
    static const std::vector<SuperatomGroupDef> kGroups = {
        {"BINAP", {{6, 44}, {1, 32}, {15, 2}}},
        {"TBDMS", {{6, 6}, {1, 15}, {14, 1}}},
        {"TBDPS", {{6, 16}, {1, 19}, {14, 1}}},
        {"OTBDMS", {{6, 6}, {1, 15}, {8, 1}, {14, 1}}},
        {"OTBDPS", {{6, 16}, {1, 19}, {8, 1}, {14, 1}}},
        {"OTIPS", {{6, 9}, {1, 21}, {8, 1}, {14, 1}}},
        {"OTBS",  {{6, 6}, {1, 15}, {8, 1}, {14, 1}}},
        {"OTMS",  {{6, 3}, {1, 9}, {8, 1}, {14, 1}}},
        {"OTES",  {{6, 6}, {1, 15}, {8, 1}, {14, 1}}},
        {"OPMB",  {{6, 8}, {1, 9}, {8, 2}}},
        {"OMOM",  {{6, 2}, {1, 5}, {8, 2}}},
        {"Fmoc",  {{6, 15}, {1, 11}, {8, 2}}},
        {"Bpin",  {{5, 1}, {8, 2}, {6, 6}, {1, 12}}},
        {"PPh3",  {{15, 1}, {6, 18}, {1, 15}}},
        {"PPh2",  {{15, 1}, {6, 12}, {1, 10}}},
        {"PCy3",  {{15, 1}, {6, 18}, {1, 33}}},
        {"dppf",  {{6, 34}, {1, 28}, {26, 1}, {15, 2}}},
        {"dppe",  {{6, 26}, {1, 24}, {15, 2}}},
        {"dppp",  {{6, 27}, {1, 26}, {15, 2}}},
        {"TIPS",  {{6, 9}, {1, 21}, {14, 1}}},
        {"OtBu",  {{6, 4}, {1, 9}, {8, 1}}},
        {"OiPr",  {{6, 3}, {1, 7}, {8, 1}}},
        {"OAc",   {{6, 2}, {1, 3}, {8, 2}}},
        {"OBz",   {{6, 7}, {1, 5}, {8, 2}}},
        {"OBn",   {{6, 7}, {1, 7}, {8, 1}}},
        {"OMe",   {{6, 1}, {1, 3}, {8, 1}}},
        {"OEt",   {{6, 2}, {1, 5}, {8, 1}}},
        {"OPr",   {{6, 3}, {1, 7}, {8, 1}}},
        {"OBu",   {{6, 4}, {1, 9}, {8, 1}}},
        {"OPh",   {{6, 6}, {1, 5}, {8, 1}}},
        {"OTf",   {{6, 1}, {9, 3}, {16, 1}, {8, 3}}},
        {"OTs",   {{6, 7}, {1, 7}, {16, 1}, {8, 3}}},
        {"OMs",   {{6, 1}, {1, 3}, {16, 1}, {8, 3}}},
        {"Boc",   {{6, 5}, {1, 9}, {8, 2}}},
        {"Cbz",   {{6, 8}, {1, 7}, {8, 2}}},
        {"PMB",   {{6, 8}, {1, 9}, {8, 1}}},
        {"MOM",   {{6, 2}, {1, 5}, {8, 1}}},
        {"SEM",   {{6, 6}, {1, 15}, {8, 1}, {14, 1}}},
        {"MEM",   {{6, 4}, {1, 9}, {8, 2}}},
        {"TBS",   {{6, 6}, {1, 15}, {14, 1}}},
        {"TMS",   {{6, 3}, {1, 9}, {14, 1}}},
        {"TES",   {{6, 6}, {1, 15}, {14, 1}}},
        {"THP",   {{6, 5}, {1, 9}, {8, 1}}},
        {"Piv",   {{6, 5}, {1, 9}, {8, 1}}},
        {"Trt",   {{6, 19}, {1, 15}}},
        {"dba",   {{6, 17}, {1, 14}, {8, 1}}},
        {"cod",   {{6, 8}, {1, 12}}},
        {"n-Pr",  {{6, 3}, {1, 7}}},
        {"i-Pr",  {{6, 3}, {1, 7}}},
        {"n-Bu",  {{6, 4}, {1, 9}}},
        {"i-Bu",  {{6, 4}, {1, 9}}},
        {"s-Bu",  {{6, 4}, {1, 9}}},
        {"t-Bu",  {{6, 4}, {1, 9}}},
        {"nPr",   {{6, 3}, {1, 7}}},
        {"iPr",   {{6, 3}, {1, 7}}},
        {"nBu",   {{6, 4}, {1, 9}}},
        {"iBu",   {{6, 4}, {1, 9}}},
        {"sBu",   {{6, 4}, {1, 9}}},
        {"tBu",   {{6, 4}, {1, 9}}},
        {"Me",    {{6, 1}, {1, 3}}},
        {"Et",    {{6, 2}, {1, 5}}},
        {"Pr",    {{6, 3}, {1, 7}}},
        {"Bu",    {{6, 4}, {1, 9}}},
        {"Ph",    {{6, 6}, {1, 5}}},
        {"Bn",    {{6, 7}, {1, 7}}},
        {"Ac",    {{6, 2}, {1, 3}, {8, 1}}},
        {"Bz",    {{6, 7}, {1, 5}, {8, 1}}},
        {"Ts",    {{6, 7}, {1, 7}, {16, 1}, {8, 2}}},
        {"Ms",    {{6, 1}, {1, 3}, {16, 1}, {8, 2}}},
        {"Tf",    {{6, 1}, {9, 3}, {16, 1}, {8, 2}}},
        {"Cy",    {{6, 6}, {1, 11}}},
        {"Cp",    {{6, 5}, {1, 5}}},
        {"Py",    {{6, 5}, {1, 5}, {7, 1}}}
    };
    return kGroups;
}

struct FormulaComp {
    std::map<uint8_t, int64_t> counts; // Standard elements (excluding D/T/explicit isotopes)
    std::map<std::pair<uint8_t, uint16_t>, int64_t> isotopes; // {Z, massNumber} -> count (e.g. {6, 13} for 13C)
    int64_t deuterium = 0;
    int64_t tritium = 0;
    bool empty() const { return counts.empty() && isotopes.empty() && deuterium == 0 && tritium == 0; }
};

double exactIsotopeMass(uint8_t z, uint16_t massNum) {
    if (z == 1 && massNum == 1) return 1.007825;
    if (z == 1 && massNum == 2) return 2.014102;
    if (z == 1 && massNum == 3) return 3.016049;
    if (z == 3 && massNum == 6) return 6.015123;
    if (z == 3 && massNum == 7) return 7.016004;
    if (z == 5 && massNum == 10) return 10.012937;
    if (z == 5 && massNum == 11) return 11.009305;
    if (z == 6 && massNum == 12) return 12.000000;
    if (z == 6 && massNum == 13) return 13.003355;
    if (z == 6 && massNum == 14) return 14.003242;
    if (z == 7 && massNum == 14) return 14.003074;
    if (z == 7 && massNum == 15) return 15.000109;
    if (z == 8 && massNum == 16) return 15.994915;
    if (z == 8 && massNum == 17) return 16.999132;
    if (z == 8 && massNum == 18) return 17.999160;
    if (z == 9 && massNum == 18) return 18.000938;
    if (z == 9 && massNum == 19) return 18.998403;
    if (z == 14 && massNum == 29) return 28.976495;
    if (z == 14 && massNum == 30) return 29.973770;
    if (z == 15 && massNum == 31) return 30.973762;
    if (z == 15 && massNum == 32) return 31.973907;
    if (z == 16 && massNum == 33) return 32.971459;
    if (z == 16 && massNum == 34) return 33.967867;
    if (z == 16 && massNum == 35) return 34.969032;
    if (z == 17 && massNum == 35) return 34.968853;
    if (z == 17 && massNum == 37) return 36.965903;
    if (z == 35 && massNum == 79) return 78.918337;
    if (z == 35 && massNum == 81) return 80.916291;
    if (z == 53 && massNum == 125) return 124.904630;
    if (z == 53 && massNum == 131) return 130.906125;
    return double(massNum);
}

constexpr int64_t kMaxAtomCount = 1000000;

bool checkedAddCount(int64_t& dst, int64_t add) {
    if (add <= 0 || add > kMaxAtomCount) return false;
    if (dst > kMaxAtomCount - add) return false;
    dst += add;
    return true;
}

bool checkedMulCount(int64_t a, int64_t b, int64_t& out) {
    if (a <= 0 || b <= 0 || a > kMaxAtomCount || b > kMaxAtomCount) return false;
    if (a > kMaxAtomCount / b) return false;
    out = a * b;
    return true;
}

bool readOptionalPositiveMultiplier(std::string_view seg, size_t& i, int64_t& outMult) {
    if (i >= seg.size() || seg[i] < '0' || seg[i] > '9') {
        outMult = 1;
        return true;
    }
    int64_t val = 0;
    while (i < seg.size() && seg[i] >= '0' && seg[i] <= '9') {
        int d = seg[i] - '0';
        if (val > (kMaxAtomCount - d) / 10) return false;
        val = val * 10 + d;
        ++i;
    }
    if (val <= 0) return false; // Explicitly reject zero subscripts like C0H4, (OH)0, 0H2O!
    outMult = val;
    return true;
}

// Preserves <sup> charge/isotope semantics BEFORE stripping markup so SO<sub>4</sub><sup>2−</sup>
// becomes "SO4" (not "SO42-") and <sup>2</sup>H<sub>2</sub>O becomes "D2O"!
std::string preprocessFormulaMarkupAndScripts(std::string_view raw) {
    std::string s(raw);
    // Normalize dashes/minus inside markup first
    s = replaceAllStr(std::move(s), "\xE2\x88\x92", "-"); // Unicode minus −
    s = replaceAllStr(std::move(s), "\xE2\x80\x93", "-"); // en-dash –

    // Convert <sup>2</sup>H -> D and <sup>3</sup>H -> T, and strip charge <sup>...</sup> tags (e.g. <sup>2-</sup>, <sup>+</sup>)
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ) {
        if (i + 5 <= s.size() &&
            (s.compare(i, 5, "<sup>") == 0 || s.compare(i, 5, "<SUP>") == 0)) {
            size_t close = s.find("</sup>", i + 5);
            if (close == std::string::npos) close = s.find("</SUP>", i + 5);
            if (close != std::string::npos) {
                std::string inner = trimStr(std::string_view(s).substr(i + 5, close - (i + 5)));
                size_t after = close + 6;
                // Check leading isotope superscripts before H (2H -> D, 3H -> T)
                if (after < s.size() && s[after] == 'H' && (inner == "2" || inner == "3")) {
                    out.push_back(inner == "2" ? 'D' : 'T');
                    i = after + 1;
                    continue;
                }
                // Check if inner is a charge expression like "+", "-", "2+", "2-", "+2", "-2", "3-"
                bool isCharge = !inner.empty() &&
                                (inner.find('+') != std::string::npos || inner.find('-') != std::string::npos);
                if (isCharge) {
                    bool allChargeChars = true;
                    for (char cc : inner) {
                        if (!(std::isdigit(static_cast<unsigned char>(cc)) || cc == '+' || cc == '-' || cc == ' ')) {
                            allChargeChars = false;
                            break;
                        }
                    }
                    if (allChargeChars) {
                        i = after;
                        continue;
                    }
                }
                // Non-charge numeric isotope prefix (e.g. <sup>13</sup>C, <sup>15</sup>N, <sup>18</sup>O):
                // preserve mass number as internal marker "@{13}" immediately before an element letter!
                bool allDigits = !inner.empty();
                for (char cc : inner) {
                    if (!std::isdigit(static_cast<unsigned char>(cc))) { allDigits = false; break; }
                }
                if (allDigits && after < s.size() && s[after] >= 'A' && s[after] <= 'Z') {
                    out += "@{" + inner + "}";
                    i = after;
                    continue;
                }
                // Unknown superscript markup -> reject by keeping invalid marker
                out += "^{" + inner + "}";
                i = after;
                continue;
            }
        }
        out.push_back(s[i++]);
    }

    // Strip remaining HTML tags (<b>, <i>, <sub>, </sub>)
    out = stripChemMarkup(out);

    // Convert ²H / ³H BEFORE stripping Unicode superscript charges or converting isotope prefixes
    out = replaceAllStr(std::move(out), "\xC2\xB2H", "D");
    out = replaceAllStr(std::move(out), "\xC2\xB3H", "T");

    // Convert Unicode superscript digit prefixes directly before an element letter (e.g. ¹³CH4 -> @{13}CH4)
    {
        auto decodeSuperDigit = [](std::string_view sv, size_t pos, char& outDigit, size_t& outLen) -> bool {
            static const std::pair<const char*, char> kSupDigits[] = {
                {"\xE2\x81\xB0", '0'}, {"\xC2\xB9", '1'}, {"\xC2\xB2", '2'}, {"\xC2\xB3", '3'},
                {"\xE2\x81\xB4", '4'}, {"\xE2\x81\xB5", '5'}, {"\xE2\x81\xB6", '6'},
                {"\xE2\x81\xB7", '7'}, {"\xE2\x81\xB8", '8'}, {"\xE2\x81\xB9", '9'}
            };
            for (const auto& [tok, d] : kSupDigits) {
                size_t len = std::strlen(tok);
                if (pos + len <= sv.size() && sv.compare(pos, len, tok) == 0) {
                    outDigit = d;
                    outLen = len;
                    return true;
                }
            }
            return false;
        };
        std::string isoFixed;
        isoFixed.reserve(out.size() + 8);
        for (size_t k = 0; k < out.size(); ) {
            char d = 0;
            size_t dlen = 0;
            if (decodeSuperDigit(out, k, d, dlen)) {
                size_t scan = k;
                std::string numDigits;
                while (scan < out.size() && decodeSuperDigit(out, scan, d, dlen)) {
                    numDigits.push_back(d);
                    scan += dlen;
                }
                if (scan < out.size() && out[scan] >= 'A' && out[scan] <= 'Z') {
                    isoFixed += "@{" + numDigits + "}";
                    k = scan;
                    continue;
                }
            }
            isoFixed.push_back(out[k++]);
        }
        out = std::move(isoFixed);
    }

    // Strip trailing sequence of Unicode superscripts (charges like SO4²⁻ or Fe³⁺)
    static const char* kSuperTokens[] = {
        "\xE2\x81\xB0", "\xC2\xB9", "\xC2\xB2", "\xC2\xB3",
        "\xE2\x81\xB4", "\xE2\x81\xB5", "\xE2\x81\xB6", "\xE2\x81\xB7",
        "\xE2\x81\xB8", "\xE2\x81\xB9", "\xE2\x81\xBA", "\xE2\x81\xBB"
    };
    out = trimStr(out);
    bool strippedTail = true;
    while (strippedTail && !out.empty()) {
        strippedTail = false;
        for (const char* tok : kSuperTokens) {
            size_t len = std::strlen(tok);
            if (out.size() >= len && out.compare(out.size() - len, len, tok) == 0) {
                out.erase(out.size() - len);
                strippedTail = true;
                break;
            }
        }
    }
    return normalizeUnicodeSubSuper(std::move(out));
}

bool parseFormulaSegment(std::string_view seg, FormulaComp& outComp) {
    if (seg.empty()) return false;
    size_t i = 0;

    // Optional leading integer multiplier for hydrate/adduct segments (e.g., "5H2O", "2Et2O")
    int64_t segMult = 1;
    if (!readOptionalPositiveMultiplier(seg, i, segMult)) return false;
    if (i >= seg.size()) return false;

    std::vector<FormulaComp> stack(1);
    std::vector<char> bracketStack;
    const auto& superGroups = formulaSuperatomGroups();

    while (i < seg.size()) {
        char c = seg[i];
        if (c == '(' || c == '[') {
            stack.emplace_back();
            bracketStack.push_back(c);
            ++i;
        } else if (c == ')' || c == ']') {
            if (stack.size() < 2 || bracketStack.empty()) return false;
            char openBr = bracketStack.back();
            if ((openBr == '(' && c != ')') || (openBr == '[' && c != ']')) return false;
            bracketStack.pop_back();
            ++i;
            int64_t mult = 1;
            if (!readOptionalPositiveMultiplier(seg, i, mult)) return false;
            auto top = std::move(stack.back());
            stack.pop_back();
            if (top.empty()) return false;
            for (const auto& [z, cnt] : top.counts) {
                int64_t scaled = 0;
                if (!checkedMulCount(cnt, mult, scaled)) return false;
                if (!checkedAddCount(stack.back().counts[z], scaled)) return false;
            }
            for (const auto& [key, cnt] : top.isotopes) {
                int64_t scaled = 0;
                if (!checkedMulCount(cnt, mult, scaled)) return false;
                if (!checkedAddCount(stack.back().isotopes[key], scaled)) return false;
            }
            if (top.deuterium > 0) {
                int64_t scaled = 0;
                if (!checkedMulCount(top.deuterium, mult, scaled)) return false;
                if (!checkedAddCount(stack.back().deuterium, scaled)) return false;
            }
            if (top.tritium > 0) {
                int64_t scaled = 0;
                if (!checkedMulCount(top.tritium, mult, scaled)) return false;
                if (!checkedAddCount(stack.back().tritium, scaled)) return false;
            }
        } else if (c == '@' && i + 2 < seg.size() && seg[i + 1] == '{') {
            // Explicit isotope mass prefix "@{13}C" / "@{15}N" / "@{18}O"
            size_t closeB = seg.find('}', i + 2);
            if (closeB == std::string_view::npos || closeB == i + 2) return false;
            int64_t massNum = 0;
            for (size_t k = i + 2; k < closeB; ++k) {
                if (!std::isdigit(static_cast<unsigned char>(seg[k]))) return false;
                massNum = massNum * 10 + (seg[k] - '0');
                if (massNum > 400) return false;
            }
            i = closeB + 1;
            if (i >= seg.size() || !(seg[i] >= 'A' && seg[i] <= 'Z')) return false;
            uint8_t z = 0, isoDummy = 0;
            size_t symLen = 0;
            if (i + 1 < seg.size() && seg[i + 1] >= 'a' && seg[i + 1] <= 'z' &&
                parseElementOrHydrogenIsotope(seg.substr(i, 2), z, isoDummy)) {
                symLen = 2;
            } else if (parseElementOrHydrogenIsotope(seg.substr(i, 1), z, isoDummy)) {
                symLen = 1;
            }
            if (symLen == 0 || z == 0) return false;
            double stdAw = stoichAtomicWeight(z);
            if (massNum < int64_t(z) || double(massNum) > stdAw * 1.65 + 6.0) return false;
            i += symLen;
            int64_t cnt = 1;
            if (!readOptionalPositiveMultiplier(seg, i, cnt)) return false;
            if (z == 1 && massNum == 2) {
                if (!checkedAddCount(stack.back().deuterium, cnt)) return false;
            } else if (z == 1 && massNum == 3) {
                if (!checkedAddCount(stack.back().tritium, cnt)) return false;
            } else {
                if (!checkedAddCount(stack.back().isotopes[{z, uint16_t(massNum)}], cnt)) return false;
            }
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            // 1. Check superatom group abbreviations FIRST (case-sensitive!)
            //    Exception for element-colliding "Pr" (Propyl vs Praseodymium):
            //    Monovalent propyl cannot bind >= 2 halides or inorganic trivalent anions (PrCl3, PrBr3, Pr2O3, Pr(NO3)3)!
            bool skipPrSuperatom = false;
            if (i + 2 <= seg.size() && seg.substr(i, 2) == "Pr") {
                std::string_view tail = seg.substr(i + 2);
                auto startsInorgPolyHalide = [](std::string_view t) -> bool {
                    const char* hals[] = {"Cl", "Br", "F", "I"};
                    for (const char* h : hals) {
                        size_t hl = std::strlen(h);
                        if (t.size() > hl && t.substr(0, hl) == h &&
                            t[hl] >= '2' && t[hl] <= '9') {
                            return true;
                        }
                    }
                    return false;
                };
                if (startsInorgPolyHalide(tail) ||
                    tail == "2O3" || tail == "2S3" ||
                    tail.rfind("(NO3)3", 0) == 0 || tail.rfind("(ClO4)3", 0) == 0 ||
                    tail.rfind("(OTf)3", 0) == 0 || tail.rfind("(OAc)3", 0) == 0 ||
                    tail.rfind("(SO4)3", 0) == 0 || tail == "3+") {
                    skipPrSuperatom = true;
                }
            }

            bool matchedGroup = false;
            for (const auto& gd : superGroups) {
                std::string_view tok(gd.token);
                if (skipPrSuperatom && tok == "Pr") continue;
                if (i + tok.size() <= seg.size() && seg.substr(i, tok.size()) == tok) {
                    bool nextIsLower = (i + tok.size() < seg.size()) &&
                                       (seg[i + tok.size()] >= 'a' && seg[i + tok.size()] <= 'z');
                    if (nextIsLower) {
                        bool nextStartsGroup = false;
                        for (const auto& gd2 : superGroups) {
                            std::string_view t2(gd2.token);
                            if (t2[0] >= 'a' && t2[0] <= 'z' &&
                                i + tok.size() + t2.size() <= seg.size() &&
                                seg.substr(i + tok.size(), t2.size()) == t2) {
                                nextStartsGroup = true;
                                break;
                            }
                        }
                        if (!nextStartsGroup) continue;
                    }
                    i += tok.size();
                    int64_t cnt = 1;
                    if (!readOptionalPositiveMultiplier(seg, i, cnt)) return false;
                    for (const auto& [z, ec] : gd.elems) {
                        int64_t scaled = 0;
                        if (!checkedMulCount(ec, cnt, scaled)) return false;
                        if (!checkedAddCount(stack.back().counts[z], scaled)) return false;
                    }
                    matchedGroup = true;
                    break;
                }
            }
            if (matchedGroup) continue;

            // 2. Standard case-sensitive element symbol: Upper + optional lower (e.g. C, Cl, Pd, Na, Fe, Si, D, T, Pr)
            if (!(c >= 'A' && c <= 'Z')) return false;
            uint8_t z = 0;
            uint8_t iso = 0;
            size_t symLen = 0;
            if (i + 1 < seg.size() && seg[i + 1] >= 'a' && seg[i + 1] <= 'z') {
                if (parseElementOrHydrogenIsotope(seg.substr(i, 2), z, iso)) {
                    symLen = 2;
                }
            }
            if (symLen == 0) {
                if (parseElementOrHydrogenIsotope(seg.substr(i, 1), z, iso)) {
                    symLen = 1;
                }
            }
            if (symLen == 0) return false;
            i += symLen;

            // Disambiguate bare monatomic cation charge syntax like "Fe3+", "Cu2+", "Al3+", "Mg2+"
            // (trailing "<singleDigit>+" immediately at end of segment on a single metal/cationic element!)
            int64_t cnt = 1;
            const bool bareMonatomicCationCharge =
                (stack.size() == 1 && stack[0].empty() &&
                 i + 2 == seg.size() &&
                 seg[i] >= '2' && seg[i] <= '9' &&
                 seg[i + 1] == '+' &&
                 z != 1 && z != 7 && z != 8 && z != 9 && z != 17 && z != 35 && z != 53);
            if (bareMonatomicCationCharge) {
                i = seg.size(); // Consume "3+" as ionic charge, leaving atom count = 1
            } else {
                if (!readOptionalPositiveMultiplier(seg, i, cnt)) return false;
            }
            if (z == 1 && iso == 2) {
                if (!checkedAddCount(stack.back().deuterium, cnt)) return false;
            } else if (z == 1 && iso == 3) {
                if (!checkedAddCount(stack.back().tritium, cnt)) return false;
            } else {
                if (!checkedAddCount(stack.back().counts[z], cnt)) return false;
            }
        } else if (c == '+' || c == '-' || c == '^') {
            // Optional trailing charge annotation like "+","2+","-","^2-" at end of segment
            ++i;
            while (i < seg.size() && ((seg[i] >= '0' && seg[i] <= '9') || seg[i] == '+' || seg[i] == '-')) ++i;
            if (i != seg.size()) return false;
        } else {
            return false;
        }
    }

    if (stack.size() != 1 || !bracketStack.empty() || stack[0].empty()) return false;
    for (const auto& [z, cnt] : stack[0].counts) {
        int64_t scaled = 0;
        if (!checkedMulCount(cnt, segMult, scaled)) return false;
        if (!checkedAddCount(outComp.counts[z], scaled)) return false;
    }
    for (const auto& [key, cnt] : stack[0].isotopes) {
        int64_t scaled = 0;
        if (!checkedMulCount(cnt, segMult, scaled)) return false;
        if (!checkedAddCount(outComp.isotopes[key], scaled)) return false;
    }
    if (stack[0].deuterium > 0) {
        int64_t scaled = 0;
        if (!checkedMulCount(stack[0].deuterium, segMult, scaled)) return false;
        if (!checkedAddCount(outComp.deuterium, scaled)) return false;
    }
    if (stack[0].tritium > 0) {
        int64_t scaled = 0;
        if (!checkedMulCount(stack[0].tritium, segMult, scaled)) return false;
        if (!checkedAddCount(outComp.tritium, scaled)) return false;
    }
    return true;
}

struct ReagentLibraryStore {
    std::vector<ReagentCandidate> all;
    std::unordered_map<std::string, std::vector<size_t>> byExactKey;
    std::unordered_map<std::string, std::vector<size_t>> byKey;
};

const ReagentLibraryStore& reagentLibraryStore() {
    static const ReagentLibraryStore store = []() {
        ReagentLibraryStore st;
        auto add = [&](std::string abbrev,
                       std::string fullName,
                       std::string formula,
                       std::optional<double> density = std::nullopt,
                       bool isSolvent = false,
                       std::initializer_list<const char*> aliases = {}) {
            FormulaParseResult fp = parseChemicalFormula(formula);
            ReagentCandidate rc;
            rc.abbrev = std::move(abbrev);
            rc.fullName = std::move(fullName);
            rc.hillFormula = fp.valid ? fp.hillFormula : formula;
            rc.mw = fp.valid ? fp.mw : 0.0;
            rc.referenceDensityGPerMl = density;
            rc.isSolvent = isSolvent;
            size_t idx = st.all.size();
            st.all.push_back(std::move(rc));

            auto regKey = [&](std::string_view k) {
                std::string ek = normalizeAbbrevExactKey(k);
                if (!ek.empty()) {
                    auto& evec = st.byExactKey[ek];
                    if (std::find(evec.begin(), evec.end(), idx) == evec.end()) evec.push_back(idx);
                }
                std::string nk = normalizeAbbrevKey(k);
                if (!nk.empty()) {
                    auto& vec = st.byKey[nk];
                    if (std::find(vec.begin(), vec.end(), idx) == vec.end()) vec.push_back(idx);
                }
            };
            regKey(st.all[idx].abbrev);
            for (const char* al : aliases) regKey(al);
        };

        // ====================================================================
        // A. AMBIGUOUS ABBREVIATIONS (Multiple real chemical reagents!)
        //    Candidate [0] is the highest-prevalence organic-chemistry default.
        // ====================================================================
        add("TEA",  "Triethylamine", "C6H15N", 0.726, false, {"Et3N", "NEt3"});
        add("TEA",  "Triethanolamine", "C6H15NO3", 1.124, false, {"TEOA"});

        add("DMA",  "N,N-Dimethylacetamide", "C4H9NO", 0.937, true, {"DMAc"});
        add("DMA",  "Dimethylamine", "C2H7N", std::nullopt, false, {"Me2NH"});
        add("DMA",  "N,N-Dimethylaniline", "C8H11N", 0.956, false);

        add("DEA",  "Diethylamine", "C4H11N", 0.707, false, {"Et2NH"});
        add("DEA",  "Diethanolamine", "C4H11NO2", 1.097, false);
        add("DEA",  "N,N-Diethylaniline", "C10H15N", 0.938, false);

        add("EDC",  "1-Ethyl-3-(3-dimethylaminopropyl)carbodiimide hydrochloride (EDCI·HCl)", "C8H18ClN3", std::nullopt, false, {"EDCI", "EDC.HCl", "EDCI.HCl", "WSC"});
        add("EDC",  "1-Ethyl-3-(3-dimethylaminopropyl)carbodiimide (free base)", "C8H17N3", 0.877, false, {"EDCI"});
        add("EDC",  "1,2-Dichloroethane (Ethylene dichloride)", "C2H4Cl2", 1.253, true);

        add("DMP",  "Dess-Martin periodinane", "C13H13IO8", std::nullopt, false);
        add("DMP",  "2,2-Dimethoxypropane", "C5H12O2", 0.847, false);
        add("DMP",  "Dimethyl phthalate", "C10H10O4", 1.190, false);

        add("TFA",  "Trifluoroacetic acid", "C2HF3O2", 1.489, false, {"CF3COOH", "CF3CO2H"});
        add("TFA",  "Trifluoroacetic anhydride", "C4F6O3", 1.487, false);

        add("EA",   "Ethyl acetate", "C4H8O2", 0.902, true, {"EtOAc", "AcOEt"});
        add("EA",   "Ethylamine", "C2H7N", 0.689, false, {"EtNH2"});

        add("DME",  "1,2-Dimethoxyethane", "C4H10O2", 0.868, true, {"Glyme"});
        add("DME",  "Dimethyl ether", "C2H6O", std::nullopt, false);

        add("DCE",  "1,2-Dichloroethane", "C2H4Cl2", 1.253, true);
        add("DCE",  "1,1-Dichloroethane", "C2H4Cl2", 1.176, true);

        add("CSA",  "(±)-10-Camphorsulfonic acid", "C10H16O4S", std::nullopt, false);
        add("CSA",  "Chlorosulfonic acid", "ClHO3S", 1.753, false);

        add("MSA",  "Methanesulfonic acid", "CH4O3S", 1.481, false, {"MsOH", "MeSO3H"});
        add("MSA",  "Mercaptosuccinic acid", "C4H6O4S", std::nullopt, false);

        add("TsOH", "p-Toluenesulfonic acid monohydrate", "C7H10O4S", std::nullopt, false, {"p-TsOH", "pTsOH", "PTSA", "TsOH.H2O"});
        add("TsOH", "p-Toluenesulfonic acid (anhydrous)", "C7H8O3S", std::nullopt, false, {"p-TsOH", "pTsOH", "PTSA"});

        add("HOBt", "1-Hydroxybenzotriazole (anhydrous)", "C6H5N3O", std::nullopt, false);
        add("HOBt", "1-Hydroxybenzotriazole monohydrate", "C6H7N3O2", std::nullopt, false, {"HOBt.H2O"});

        add("TBAF", "Tetrabutylammonium fluoride (anhydrous)", "C16H36FN", std::nullopt, false);
        add("TBAF", "Tetrabutylammonium fluoride trihydrate", "C16H42FNO3", std::nullopt, false, {"TBAF.3H2O"});

        add("NMO",  "N-Methylmorpholine N-oxide (anhydrous)", "C5H11NO2", std::nullopt, false);
        add("NMO",  "N-Methylmorpholine N-oxide monohydrate", "C5H13NO3", std::nullopt, false, {"NMO.H2O"});

        add("IPA",  "Isopropanol (2-Propanol)", "C3H8O", 0.786, true, {"iPrOH", "i-PrOH"});
        add("IPA",  "Isophthalic acid", "C8H6O4", std::nullopt, false);

        add("TFE",  "2,2,2-Trifluoroethanol", "C2H3F3O", 1.383, true);
        add("TFE",  "Tetrafluoroethylene", "C2F4", std::nullopt, false);

        add("BSA",  "N,O-Bis(trimethylsilyl)acetamide", "C8H21NOSi2", 0.832, false);
        add("BSA",  "Benzenesulfonic acid", "C6H6O3S", std::nullopt, false);

        add("BOP",  "Benzotriazol-1-yloxytris(dimethylamino)phosphonium hexafluorophosphate", "C12H22F6N6OP2", std::nullopt, false);
        add("BOP",  "Benzoyl peroxide", "C14H10O4", std::nullopt, false, {"BPO"});

        add("LiOH", "Lithium hydroxide (anhydrous)", "HLiO", std::nullopt, false);
        add("LiOH", "Lithium hydroxide monohydrate", "H3LiO2", std::nullopt, false, {"LiOH.H2O"});

        add("CuSO4", "Copper(II) sulfate (anhydrous)", "CuO4S", std::nullopt, false);
        add("CuSO4", "Copper(II) sulfate pentahydrate", "CuH10O9S", std::nullopt, false, {"CuSO4.5H2O"});

        // ====================================================================
        // B. BASES, NUCLEOPHILES & ORGANOMETALLICS
        // ====================================================================
        add("DIPEA",   "N,N-Diisopropylethylamine (Hünig's base)", "C8H19N", 0.742, false, {"DIEA", "iPr2NEt", "i-Pr2NEt", "Hunigs base"});
        add("DMAP",    "4-(Dimethylamino)pyridine", "C7H10N2");
        add("DBU",     "1,8-Diazabicyclo[5.4.0]undec-7-ene", "C9H16N2", 1.018);
        add("DBN",     "1,5-Diazabicyclo[4.3.0]non-5-ene", "C7H12N2", 1.005);
        add("DABCO",   "1,4-Diazabicyclo[2.2.2]octane", "C6H12N2");
        add("Py",      "Pyridine", "C5H5N", 0.982, false, {"Pyr", "pyridine"});
        add("NMM",     "N-Methylmorpholine", "C5H11NO", 0.920);
        add("TMEDA",   "N,N,N',N'-Tetramethylethylenediamine", "C6H16N2", 0.775);
        add("2,6-lutidine", "2,6-Lutidine", "C7H9N", 0.925, false, {"lutidine"});
        add("Imidazole", "Imidazole", "C3H4N2", std::nullopt, false, {"Im", "ImH"});
        add("KOtBu",   "Potassium tert-butoxide", "C4H9KO", std::nullopt, false, {"t-BuOK", "tBuOK"});
        add("NaOtBu",  "Sodium tert-butoxide", "C4H9NaO", std::nullopt, false, {"t-BuONa", "tBuONa"});
        add("NaOMe",   "Sodium methoxide", "CH3NaO", std::nullopt, false, {"MeONa"});
        add("NaOEt",   "Sodium ethoxide", "C2H5NaO", std::nullopt, false, {"EtONa"});
        add("LDA",     "Lithium diisopropylamide", "C6H14LiN");
        add("LiHMDS",  "Lithium bis(trimethylsilyl)amide", "C6H18LiNSi2", std::nullopt, false, {"LHMDS"});
        add("NaHMDS",  "Sodium bis(trimethylsilyl)amide", "C6H18NNaSi2");
        add("KHMDS",   "Potassium bis(trimethylsilyl)amide", "C6H18KNSi2");
        add("n-BuLi",  "n-Butyllithium", "C4H9Li", std::nullopt, false, {"nBuLi", "BuLi"});
        add("s-BuLi",  "sec-Butyllithium", "C4H9Li", std::nullopt, false, {"sBuLi"});
        add("t-BuLi",  "tert-Butyllithium", "C4H9Li", std::nullopt, false, {"tBuLi"});
        add("MeLi",    "Methyllithium", "CH3Li");
        add("PhLi",    "Phenyllithium", "C6H5Li");
        add("HMDS",    "Hexamethyldisilazane", "C6H19NSi2", 0.774);

        // ====================================================================
        // C. AMIDE COUPLING, DEHYDRATION & MITSUNOBU REAGENTS
        // ====================================================================
        add("HATU",    "1-[Bis(dimethylamino)methylene]-1H-1,2,3-triazolo[4,5-b]pyridinium 3-oxide hexafluorophosphate", "C10H15F6N6OP");
        add("HBTU",    "N,N,N',N'-Tetramethyl-O-(1H-benzotriazol-1-yl)uronium hexafluorophosphate", "C11H16F6N5OP");
        add("TBTU",    "2-(1H-Benzotriazole-1-yl)-1,1,3,3-tetramethylaminium tetrafluoroborate", "C11H16BF4N5O");
        add("PyBOP",   "(Benzotriazol-1-yloxy)tripyrrolidinophosphonium hexafluorophosphate", "C18H28F6N6OP2");
        add("COMU",    "(1-Cyano-2-ethoxy-2-oxoethylidenaminooxy)dimethylamino-morpholino-carbenium hexafluorophosphate", "C12H19F6N4O4P");
        add("DCC",     "N,N'-Dicyclohexylcarbodiimide", "C13H22N2");
        add("DIC",     "N,N'-Diisopropylcarbodiimide", "C7H14N2", 0.815);
        add("CDI",     "1,1'-Carbonyldiimidazole", "C7H6N4O");
        add("HOAt",    "1-Hydroxy-7-azabenzotriazole", "C5H4N4O");
        add("Oxyma",   "Ethyl cyanohydroxyiminoacetate", "C5H6N2O3", std::nullopt, false, {"OxymaPure"});
        add("T3P",     "Propylphosphonic anhydride", "C9H21O6P3");
        add("TCFH",    "Chloro-N,N,N',N'-tetramethylformamidinium hexafluorophosphate", "C5H12ClF6N2P");
        add("NMI",     "1-Methylimidazole", "C4H6N2", 1.030);
        add("DIAD",    "Diisopropyl azodicarboxylate", "C8H14N2O4", 1.027);
        add("DEAD",    "Diethyl azodicarboxylate", "C6H10N2O4", 1.106);
        add("PPh3",    "Triphenylphosphine", "C18H15P", std::nullopt, false, {"TPP"});

        // ====================================================================
        // D. OXIDANTS, REDUCTANTS, HALOGENATING & FLUORINATING REAGENTS
        // ====================================================================
        add("mCPBA",   "meta-Chloroperoxybenzoic acid", "C7H5ClO3", std::nullopt, false, {"m-CPBA"});
        add("IBX",     "2-Iodoxybenzoic acid", "C7H5IO4");
        add("PCC",     "Pyridinium chlorochromate", "C5H6ClCrNO3");
        add("PDC",     "Pyridinium dichromate", "C10H12Cr2N2O7");
        add("TEMPO",   "(2,2,6,6-Tetramethylpiperidin-1-yl)oxyl", "C9H18NO");
        add("DDQ",     "2,3-Dichloro-5,6-dicyano-1,4-benzoquinone", "C8Cl2N2O2");
        add("CAN",     "Cerium(IV) ammonium nitrate", "CeH8N8O18");
        add("PIDA",    "(Diacetoxyiodo)benzene", "C10H11IO4", std::nullopt, false, {"BAIB", "PhI(OAc)2"});
        add("PIFA",    "[Bis(trifluoroacetoxy)iodo]benzene", "C10H5F6IO4");
        add("TPAP",    "Tetrapropylammonium perruthenate", "C12H28NO4Ru");
        add("TBHP",    "tert-Butyl hydroperoxide", "C4H10O2", 0.896);
        add("UHP",     "Urea hydrogen peroxide", "CH6N2O3");
        add("Oxone",   "Potassium peroxymonosulfate triple salt", "H3K5O18S4");
        add("LAH",     "Lithium aluminium hydride", "AlH4Li", std::nullopt, false, {"LiAlH4"});
        add("DIBAL-H", "Diisobutylaluminium hydride", "C8H19Al", std::nullopt, false, {"DIBAL", "DIBAH"});
        add("STAB",    "Sodium triacetoxyborohydride", "C6H10BNaO6", std::nullopt, false, {"NaBH(OAc)3"});
        add("NBS",     "N-Bromosuccinimide", "C4H4BrNO2");
        add("NCS",     "N-Chlorosuccinimide", "C4H4ClNO2");
        add("NIS",     "N-Iodosuccinimide", "C4H4INO2");
        add("Selectfluor", "1-Chloromethyl-4-fluoro-1,4-diazoniabicyclo[2.2.2]octane bis(tetrafluoroborate)", "C7H14B2ClF9N2");
        add("NFSI",    "N-Fluorobenzenesulfonimide", "C12H10FNO4S2");
        add("DAST",    "Diethylaminosulfur trifluoride", "C4H10F3NS", 1.316);
        add("AIBN",    "Azobisisobutyronitrile", "C8H12N4");
        add("DTT",     "DL-Dithiothreitol", "C4H10O2S2");
        add("TCEP",    "Tris(2-carboxyethyl)phosphine hydrochloride", "C9H16ClO6P", std::nullopt, false, {"TCEP.HCl"});
        add("Lawesson", "Lawesson's reagent", "C14H14O2P2S4", std::nullopt, false, {"Lawesson's reagent"});

        // ====================================================================
        // E. PROTECTING GROUP, SILYLATION, BORONATION & ACYLATION REAGENTS
        // ====================================================================
        add("Boc2O",   "Di-tert-butyl dicarbonate", "C10H18O5", 0.950, false, {"(Boc)2O"});
        add("TFAA",    "Trifluoroacetic anhydride", "C4F6O3", 1.487);
        add("Ac2O",    "Acetic anhydride", "C4H6O3", 1.082);
        add("Tf2O",    "Trifluoromethanesulfonic anhydride", "C2F6O5S2", 1.677);
        add("TsCl",    "p-Toluenesulfonyl chloride", "C7H7ClO2S");
        add("MsCl",    "Methanesulfonyl chloride", "CH3ClO2S", 1.480);
        add("PivCl",   "Pivaloyl chloride", "C5H9ClO", 0.979);
        add("BzCl",    "Benzoyl chloride", "C7H5ClO", 1.211);
        add("AcCl",    "Acetyl chloride", "C2H3ClO", 1.104);
        add("CbzCl",   "Benzyl chloroformate", "C8H7ClO2", 1.195);
        add("FmocCl",  "9-Fluorenylmethyl chloroformate", "C15H11ClO2");
        add("Fmoc-OSu","N-(9-Fluorenylmethoxycarbonyloxy)succinimide", "C19H15NO5");
        add("TBSCl",   "tert-Butyldimethylsilyl chloride", "C6H15ClSi", std::nullopt, false, {"TBDMSCl"});
        add("TMSCl",   "Trimethylsilyl chloride", "C3H9ClSi", 0.856);
        add("TESCl",   "Triethylsilyl chloride", "C6H15ClSi", 0.898);
        add("TIPSCl",  "Triisopropylsilyl chloride", "C9H21ClSi", 0.901);
        add("TBDPSCl", "tert-Butyldiphenylsilyl chloride", "C16H19ClSi", 1.057);
        add("TBSOTf",  "tert-Butyldimethylsilyl trifluoromethanesulfonate", "C7H15F3O3SSi", 1.151, false, {"TBDMSOTf"});
        add("TMSOTf",  "Trimethylsilyl trifluoromethanesulfonate", "C4H9F3O3SSi", 1.228);
        add("TMSCN",   "Trimethylsilyl cyanide", "C4H9NSi", 0.793);
        add("TMSN3",   "Trimethylsilyl azide", "C3H9N3Si", 0.868);
        add("MOMCl",   "Chloromethyl methyl ether", "C2H5ClO", 1.060);
        add("SEMCl",   "2-(Trimethylsilyl)ethoxymethyl chloride", "C6H15ClOSi", 0.942);
        add("BnBr",    "Benzyl bromide", "C7H7Br", 1.438);
        add("BnCl",    "Benzyl chloride", "C7H7Cl", 1.100);
        add("PMBCl",   "4-Methoxybenzyl chloride", "C8H9ClO", 1.155);
        add("MeI",     "Iodomethane", "CH3I", 2.280);
        add("EtI",     "Iodoethane", "C2H5I", 1.940);
        add("DHP",     "3,4-Dihydro-2H-pyran", "C5H8O", 0.922);
        add("PPTS",    "Pyridinium p-toluenesulfonate", "C12H13NO3S");
        add("B2pin2",  "Bis(pinacolato)diboron", "C12H24B2O4");
        add("HBpin",   "Pinacolborane", "C6H13BO2", 0.882);
        add("9-BBN",   "9-Borabicyclo[3.3.1]nonane", "C8H15B");
        add("TBAI",    "Tetrabutylammonium iodide", "C16H36IN");
        add("TBAB",    "Tetrabutylammonium bromide", "C16H36BrN");
        add("TBACl",   "Tetrabutylammonium chloride", "C16H36ClN");
        add("EDTA",    "Ethylenediaminetetraacetic acid", "C10H16N2O8");
        add("BHT",     "2,6-Di-tert-butyl-4-methylphenol", "C15H24O");

        // ====================================================================
        // F. CATALYSTS, LIGANDS & LEWIS ACIDS
        // ====================================================================
        add("Pd(PPh3)4",     "Tetrakis(triphenylphosphine)palladium(0)", "C72H60P4Pd");
        add("Pd(OAc)2",      "Palladium(II) acetate", "C4H6O4Pd");
        add("Pd2(dba)3",     "Tris(dibenzylideneacetone)dipalladium(0)", "C51H42O3Pd2");
        add("Pd(dppf)Cl2",   "[1,1'-Bis(diphenylphosphino)ferrocene]dichloropalladium(II)", "C34H28Cl2FeP2Pd", std::nullopt, false, {"PdCl2(dppf)"});
        add("PdCl2(PPh3)2",  "Bis(triphenylphosphine)palladium(II) dichloride", "C36H30Cl2P2Pd", std::nullopt, false, {"Pd(PPh3)2Cl2"});
        add("Pd/C",          "Palladium on carbon (active Pd basis)", "Pd");
        add("XPhos",         "2-Dicyclohexylphosphino-2',4',6'-triisopropylbiphenyl", "C33H49P");
        add("SPhos",         "2-Dicyclohexylphosphino-2',6'-dimethoxybiphenyl", "C26H35O2P");
        add("RuPhos",        "2-Dicyclohexylphosphino-2',6'-diisopropoxybiphenyl", "C30H43O2P");
        add("BrettPhos",     "2-(Dicyclohexylphosphino)-3,6-dimethoxy-2',4',6'-triisopropyl-1,1'-biphenyl", "C35H53O2P");
        add("Xantphos",      "4,5-Bis(diphenylphosphino)-9,9-dimethylxanthene", "C39H32OP2");
        add("BINAP",         "2,2'-Bis(diphenylphosphino)-1,1'-binaphthyl", "C44H32P2");
        add("dppf",          "1,1'-Bis(diphenylphosphino)ferrocene", "C34H28FeP2");
        add("dppe",          "1,2-Bis(diphenylphosphino)ethane", "C26H24P2");
        add("dppp",          "1,3-Bis(diphenylphosphino)propane", "C27H26P2");
        add("BF3·OEt2",      "Boron trifluoride diethyl etherate", "C4H10BF3O", 1.150, false, {"BF3.OEt2", "BF3·Et2O", "BF3.Et2O", "BF3OEt2"});
        add("BH3·THF",       "Borane tetrahydrofuran complex", "C4H11BO", std::nullopt, false, {"BH3.THF"});
        add("BH3·DMS",       "Borane dimethyl sulfide complex", "C2H9BS", 0.801, false, {"BH3.DMS", "BH3·SMe2", "BH3.SMe2"});
        add("Grubbs I",      "Grubbs catalyst 1st generation", "C43H72Cl2P2Ru");
        add("Grubbs II",     "Grubbs catalyst 2nd generation", "C46H65Cl2N2PRu");
        add("Hoveyda-Grubbs II", "Hoveyda-Grubbs catalyst 2nd generation", "C31H38Cl2N2ORu");

        // ====================================================================
        // G. COMMON SOLVENTS & ACIDS
        // ====================================================================
        add("DMF",     "N,N-Dimethylformamide", "C3H7NO", 0.944, true);
        add("DMSO",    "Dimethyl sulfoxide", "C2H6OS", 1.100, true);
        add("THF",     "Tetrahydrofuran", "C4H8O", 0.889, true);
        add("2-MeTHF", "2-Methyltetrahydrofuran", "C5H10O", 0.854, true, {"MeTHF"});
        add("DCM",     "Dichloromethane", "CH2Cl2", 1.326, true);
        add("MeCN",    "Acetonitrile", "C2H3N", 0.786, true, {"ACN", "CH3CN"});
        add("MeOH",    "Methanol", "CH4O", 0.792, true);
        add("EtOH",    "Ethanol", "C2H6O", 0.789, true);
        add("tBuOH",   "tert-Butanol", "C4H10O", 0.781, true, {"t-BuOH"});
        add("Et2O",    "Diethyl ether", "C4H10O", 0.713, true);
        add("MTBE",    "Methyl tert-butyl ether", "C5H12O", 0.740, true, {"TBME"});
        add("Dioxane", "1,4-Dioxane", "C4H8O2", 1.033, true, {"1,4-dioxane"});
        add("NMP",     "N-Methyl-2-pyrrolidone", "C5H9NO", 1.028, true);
        add("HMPA",    "Hexamethylphosphoramide", "C6H18N3OP", 1.030, true);
        add("DMPU",    "1,3-Dimethyl-3,4,5,6-tetrahydro-2(1H)-pyrimidinone", "C6H12N2O", 1.064, true);
        add("Toluene", "Toluene", "C7H8", 0.867, true, {"PhMe", "Tol"});
        add("Benzene", "Benzene", "C6H6", 0.874, true, {"PhH"});
        add("Hexane",  "n-Hexane", "C6H14", 0.659, true, {"Hexanes"});
        add("Heptane", "n-Heptane", "C7H16", 0.684, true);
        add("Pentane", "n-Pentane", "C5H12", 0.626, true);
        add("Cyclohexane", "Cyclohexane", "C6H12", 0.779, true);
        add("Acetone", "Acetone", "C3H6O", 0.784, true);
        add("AcOH",    "Acetic acid", "C2H4O2", 1.049, false, {"HOAc"});
        add("HCOOH",   "Formic acid", "CH2O2", 1.220, false, {"FA"});
        add("HFIP",    "1,1,1,3,3,3-Hexafluoroisopropanol", "C3H2F6O", 1.596, true);
        add("PhCl",    "Chlorobenzene", "C6H5Cl", 1.106, true);
        add("o-DCB",   "1,2-Dichlorobenzene", "C6H4Cl2", 1.306, true, {"DCB"});
        add("MeNO2",   "Nitromethane", "CH3NO2", 1.137, true);
        add("TfOH",    "Trifluoromethanesulfonic acid", "CHF3O3S", 1.696, false);

        return st;
    }();
    return store;
}

bool isPureNonChemicalConditionToken(std::string_view raw, bool isConditionZone = true) {
    std::string s = normalizeUnicodeSubSuper(stripChemMarkup(raw));
    s = trimStr(s);
    if (s.empty()) return true;
    std::string lo = toLowerAscii(s);

    // Universal non-stoichiometric descriptors (temperature, time, energy, workup markers)
    static const std::unordered_set<std::string> kIgnoreUniversal = {
        "+", "-", "=", "rt", "r.t.", "r.t", "room temp", "room temp.", "room temperature",
        "reflux", "heat", "heating", "warm", "cool", "cooling", "cold",
        "overnight", "o.n.", "o/n", "hv", "hν", "uv", "mw", "μw", "microwave",
        "sonication", "ultrasound", "dark", "in dark", "light", "blue led", "blue leds",
        "sealed tube", "pressure tube", "anhydrous", "anhyd.", "dry", "degassed",
        "cat", "cat.", "catalytic", "excess", "xs", "then", "followed by", "or", "and",
        "neat", "yield"
    };
    if (kIgnoreUniversal.count(lo)) return true;

    // Atmosphere & desiccant exclusions apply ONLY in the reaction conditions zone (so N2 reactant is preserved!)
    if (isConditionZone) {
        static const std::unordered_set<std::string> kIgnoreConditionOnly = {
            "air", "n2", "n2 atm", "ar", "ar atm", "argon", "balloon",
            "ms", "4a ms", "4 a ms", "4 å ms", "4å ms", "ms 4a", "ms 4å", "molecular sieves",
            "3a ms", "3å ms", "5a ms", "5å ms", "celite", "silica", "sio2"
        };
        if (kIgnoreConditionOnly.count(lo)) return true;
    }

    // Degree / temperature tokens ("25 °C", "0 ℃", "-78 °C to rt", "100 K", "80 C", "Δ")
    // Only reject pure temperature/heat expressions (not reagents with parenthetical temps like "DIPEA (0 °C)")!
    if (s == "\xCE\x94" || s == "\xE2\x88\x86") return true;
    if ((s.find("\xC2\xB0") != std::string::npos || s.find("\xE2\x84\x83") != std::string::npos) &&
        s.find('(') == std::string::npos) {
        return true;
    }

    if (lo.rfind("step ", 0) == 0 || lo.rfind("yield", 0) == 0 || lo.rfind("temp", 0) == 0) return true;

    // Starts with digit or minus+digit -> check if time/temp/yield/ratio/label
    size_t p = 0;
    if (p < lo.size() && (lo[p] == '-' || lo[p] == '+')) ++p;
    if (p < lo.size() && lo[p] >= '0' && lo[p] <= '9') {
        if (!lookupReagentAbbreviation(s).empty()) return false;
        while (p < lo.size() && (std::isdigit(static_cast<unsigned char>(lo[p])) ||
                                 lo[p] == '.' || lo[p] == '-' || lo[p] == '~' || lo[p] == ':' ||
                                 lo[p] == '/' || lo[p] == ' ')) {
            ++p;
        }
        std::string rest = trimStr(std::string_view(lo).substr(p));
        if (rest.empty()) return true;
        if (rest == "h" || rest == "hr" || rest == "hrs" || rest == "hour" || rest == "hours" ||
            rest == "min" || rest == "mins" || rest == "minute" || rest == "minutes" ||
            rest == "m" || rest == "s" || rest == "sec" || rest == "secs" ||
            rest == "d" || rest == "day" || rest == "days" || rest == "wk" || rest == "weeks" ||
            rest == "%" || rest == "% yield" || rest == "yield" || rest == "c" || rest == "k" ||
            rest == "f" || rest == "to rt" || rest == "to r.t." || rest == ")" ||
            rest == "atm" || rest == "bar" || rest == "psi" || rest == "torr" || rest == "w" ||
            rest == "nm" || rest == "a ms" || rest == "å ms" || rest == "ms") {
            return true;
        }
    }
    return false;
}

bool isCompoundIndexCaption(std::string_view raw) {
    std::string s = trimStr(stripChemMarkup(raw));
    if (s.empty() || s.size() > 16) return false;
    if (!lookupReagentAbbreviation(s).empty()) return false;
    std::string lo = toLowerAscii(s);
    if (lo == "sm" || lo == "prod" || lo == "product" || lo == "reactant" || lo == "substrate" ||
        lo == "int" || lo == "intermediate" || lo.rfind("cpd ", 0) == 0 || lo.rfind("compound ", 0) == 0) {
        return true;
    }
    // Classic organic paper compound identifiers: "4", "5", "6", "7", "1a", "2b", "12c", "3'", "(±)-4"
    if (s[0] >= '0' && s[0] <= '9') {
        size_t i = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        size_t tail = s.size() - i;
        if (tail == 0) return true;
        if (tail <= 2) {
            bool allLowerOrPrime = true;
            for (size_t j = i; j < s.size(); ++j) {
                char c = s[j];
                if (!((c >= 'a' && c <= 'z') || c == '\'')) { allLowerOrPrime = false; break; }
            }
            if (allLowerOrPrime) return true;
        }
    }
    return false;
}

// Extracts inline annotations like "(2 eq.)", "(5 mol%)", "(60% wt)", "(60% conv.)", "(2.5 M in THF)", "(30 min)",
// "(0 °C)", and leading assay prefixes like "10% Pd/C" / "5 wt% Pt/C".
std::string extractInlineStoichHints(std::string_view rawToken,
                                     std::optional<double>& outEq,
                                     std::optional<double>& outExplicitWtPct,
                                     std::optional<double>& outBarePct,
                                     std::optional<double>& outConvPct,
                                     std::optional<double>& outMolarity) {
    // Preserve <sup> charge/isotope scripts for explicit formulas while trimming whitespace
    std::string s = trimStr(rawToken);
    if (s.empty()) return {};

    // Strip leading step numbering like "1) " or "2. "
    if (s.size() >= 3 && s[0] >= '1' && s[0] <= '9' && (s[1] == ')' || s[1] == '.') && s[2] == ' ') {
        s = trimStr(s.substr(2));
    }

    auto splitWords = [](std::string_view sv) -> std::vector<std::string> {
        std::vector<std::string> words;
        std::string cur;
        for (char c : sv) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!cur.empty()) { words.push_back(std::move(cur)); cur.clear(); }
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty()) words.push_back(std::move(cur));
        return words;
    };

    auto parseHintInside = [&](std::string_view inner) -> bool {
        std::string trimmedInner = trimStr(normalizeUnicodeSubSuper(stripChemMarkup(inner)));
        std::string lo = toLowerAscii(trimmedInner);
        if (lo.empty()) return false;
        if (lo == "cat." || lo == "cat" || lo == "excess" || lo == "anhydrous" || lo == "aq" || lo == "aq." ||
            lo == "rt" || lo == "r.t." || lo == "reflux" || lo == "overnight" || lo == "o/n" || lo == "o.n.") {
            return true;
        }
        double v = 0.0;
        std::string rawUnit, compactUnit;
        if (!splitNumericAndUnitRaw(trimmedInner, v, rawUnit, compactUnit)) {
            return false;
        }

        auto words = splitWords(rawUnit);
        if (words.empty()) return false;
        std::string tok0Orig = words[0];
        std::string tok0 = toLowerAscii(tok0Orig);
        std::string tok1 = (words.size() >= 2) ? toLowerAscii(words[1]) : "";

        // Temperature descriptors allow 0 and negative values (e.g. "0 °C", "-78 °C", "25 °C", "300 K")!
        if (tok0 == "c" || tok0 == "\xC2\xB0" "c" || tok0 == "\xE2\x84\x83" || tok0 == "\xC2\xB0" ||
            tok0 == "k" || tok0 == "f" || tok0 == "\xC2\xB0" "f") {
            return true;
        }
        if (v < 0.0) return false;

        // Time / pressure descriptors (including lowercase "m" = minutes, NEVER molarity!)
        if (tok0 == "min" || tok0 == "mins" || tok0 == "minute" || tok0 == "minutes" ||
            tok0Orig == "m" ||
            tok0 == "h" || tok0 == "hr" || tok0 == "hrs" || tok0 == "hour" || tok0 == "hours" ||
            tok0 == "s" || tok0 == "sec" || tok0 == "secs" || tok0 == "d" || tok0 == "day" || tok0 == "days" ||
            tok0 == "atm" || tok0 == "bar" || tok0 == "psi" || tok0 == "torr") {
            return true;
        }

        if (tok0 == "eq" || tok0 == "eq." || tok0 == "equiv" || tok0 == "equiv." || tok0 == "equivalents") {
            if (v >= 1e-12 && std::isfinite(v)) outEq = v;
            return true;
        }
        if (tok0 == "mol%" || tok0 == "mol.%") {
            double eqV = v / 100.0;
            if (eqV >= 1e-12 && std::isfinite(eqV)) outEq = eqV;
            return true;
        }
        if (tok0 == "wt%" || tok0 == "w/w%" || tok0 == "%wt" || tok0 == "%w/w" ||
            (tok0 == "%" && (tok1 == "wt" || tok1 == "w/w" || tok1 == "wt." || tok1 == "purity"))) {
            if (v >= 1e-4 && v <= 100.0) outExplicitWtPct = v;
            return true;
        }
        if (tok0 == "%" && (tok1 == "conv" || tok1 == "conv." || tok1 == "conversion")) {
            if (v >= 1e-4 && v <= 100.0) outConvPct = v;
            return true;
        }
        if (tok0 == "%" && (words.size() == 1 || tok1 == "yield" || tok1 == "isolated")) {
            if (v >= 0.0 && v <= 200.0) outBarePct = v;
            return true;
        }
        // Molarity ONLY when case-sensitive uppercase "M" or "mol/L" (optionally followed by "in <solvent>")
        if ((tok0Orig == "M" || tok0 == "mol/l") && v > 0.0 && (words.size() == 1 || tok1 == "in")) {
            outMolarity = v;
            return true;
        }
        // Millimolar ONLY when case-sensitive "mM" or "mmol/L" (never millimeter "mm"!)
        if ((tok0Orig == "mM" || tok0 == "mmol/l") && v > 0.0 && (words.size() == 1 || tok1 == "in")) {
            outMolarity = v * 1e-3;
            return true;
        }
        return false;
    };

    // 1. Inspect trailing parenthetical groups "(...)" FIRST (so "10% Pd/C (5 mol%)" strips "(5 mol%)" before checking "10% Pd/C"!)
    while (!s.empty() && s.back() == ')') {
        size_t open = s.rfind('(');
        if (open == std::string::npos || open == 0) break;
        std::string inner = s.substr(open + 1, s.size() - open - 2);
        bool isRatio = (inner.find(':') != std::string::npos);
        if (parseHintInside(inner) || isRatio) {
            s = trimStr(s.substr(0, open));
        } else {
            break;
        }
    }

    // 2. Also handle unparenthesized trailing "2 eq." or "5 mol%" separated by space
    size_t sp = s.find(' ');
    if (sp != std::string::npos) {
        std::string head = trimStr(s.substr(0, sp));
        std::string tail = trimStr(s.substr(sp + 1));
        if (!head.empty() && !tail.empty() && parseHintInside(tail)) {
            s = head;
        }
    }

    // 3. NOW handle leading supported-catalyst / assay prefix like "10% Pd/C", "5 wt% Pt/C", "60% NaH"
    {
        std::string plainS = normalizeUnicodeSubSuper(stripChemMarkup(s));
        size_t p = 0;
        bool hasD = false, hasDot = false;
        while (p < plainS.size() && ((plainS[p] >= '0' && plainS[p] <= '9') || (plainS[p] == '.' && !hasDot))) {
            if (plainS[p] == '.') hasDot = true;
            else hasD = true;
            ++p;
        }
        if (hasD && p < plainS.size()) {
            size_t q = p;
            while (q < plainS.size() && plainS[q] == ' ') ++q;
            bool matchedPctPrefix = false;
            size_t afterPct = q;
            if (q < plainS.size() && plainS[q] == '%') {
                afterPct = q + 1;
                size_t q2 = afterPct;
                while (q2 < plainS.size() && plainS[q2] == ' ') ++q2;
                std::string tailLo = toLowerAscii(std::string_view(plainS).substr(q2));
                if (tailLo.rfind("wt ", 0) == 0) afterPct = q2 + 2;
                else if (tailLo.rfind("w/w ", 0) == 0) afterPct = q2 + 3;
                matchedPctPrefix = (afterPct < plainS.size() && plainS[afterPct] == ' ');
            } else {
                std::string tailLo = toLowerAscii(std::string_view(plainS).substr(q));
                if (tailLo.rfind("wt% ", 0) == 0) { afterPct = q + 3; matchedPctPrefix = true; }
                else if (tailLo.rfind("w/w% ", 0) == 0) { afterPct = q + 4; matchedPctPrefix = true; }
            }
            if (matchedPctPrefix) {
                std::string rem = trimStr(std::string_view(plainS).substr(afterPct));
                if (!rem.empty() && (!lookupReagentAbbreviation(rem).empty() || parseChemicalFormula(rem).valid)) {
                    try {
                        double pctV = std::stod(plainS.substr(0, p));
                        if (std::isfinite(pctV) && pctV >= 1e-4 && pctV <= 100.0) {
                            outExplicitWtPct = pctV;
                            s = rem;
                        }
                    } catch (...) {}
                }
            }
        }
    }

    return trimStr(s);
}

// Split a condition caption line by ',' / ';' (outside parentheses) while preserving IUPAC locant commas
// (e.g. "2,6-lutidine", "1,4-dioxane", "N,N-DMF", "N,N'-dimethylethylenediamine") and supported catalysts ("10% Pd/C").
std::vector<std::string> splitConditionTokens(std::string_view rawCaption) {
    // Keep <sub>/<sup> markup intact during splitting so SO<sub>4</sub><sup>2-</sup> survives tokenization!
    std::string raw = trimStr(rawCaption);
    std::vector<std::string> pieces;

    auto isLocantComma = [&](const std::string& str, size_t idx) -> bool {
        if (idx == 0 || idx + 1 >= str.size() || str[idx] != ',') return false;
        char prev = str[idx - 1];
        char next = str[idx + 1];
        // Numeric locants like "2,6-lutidine", "1,4-dioxane", "2,4,6-collidine"
        if (std::isdigit(static_cast<unsigned char>(prev)) && std::isdigit(static_cast<unsigned char>(next))) {
            size_t k = idx + 1;
            while (k < str.size() && (std::isdigit(static_cast<unsigned char>(str[k])) || str[k] == ',' || str[k] == '\'')) ++k;
            if (k < str.size() && str[k] == '-') return true;
        }
        // Heteroatom/letter locants like "N,N-DMF", "N,N'-dimethylethylenediamine", "N,N,N',N'-TMEDA", "O,O'-..."
        auto isLocLetter = [](char ch) { return ch == 'N' || ch == 'O' || ch == 'S' || ch == 'C'; };
        bool prevOk = isLocLetter(prev) || (prev == '\'' && idx >= 2 && isLocLetter(str[idx - 2]));
        if (prevOk && isLocLetter(next)) {
            size_t k = idx + 1;
            while (k < str.size() && (isLocLetter(str[k]) || str[k] == ',' || str[k] == '\'' ||
                                      std::isdigit(static_cast<unsigned char>(str[k])))) {
                ++k;
            }
            if (k < str.size() && str[k] == '-') return true;
        }
        return false;
    };

    int depth = 0;
    bool inTag = false;
    std::string cur;
    auto flushCur = [&]() {
        std::string t = trimStr(cur);
        if (!t.empty()) pieces.push_back(std::move(t));
        cur.clear();
    };
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '<') { inTag = true; cur.push_back(c); continue; }
        if (c == '>' && inTag) { inTag = false; cur.push_back(c); continue; }
        if (inTag) { cur.push_back(c); continue; }

        if (c == '(' || c == '[') { ++depth; cur.push_back(c); }
        else if (c == ')' || c == ']') { depth = std::max(0, depth - 1); cur.push_back(c); }
        else if (c == '\n' || c == '\r' || (depth == 0 && (c == ';' || (c == ',' && !isLocantComma(raw, i))))) {
            flushCur();
        } else {
            cur.push_back(c);
        }
    }
    flushCur();

    // Second pass: split "A/B" solvent/reagent pairs ONLY if the full token (after stripping hints/assay)
    // is NOT already a non-chemical descriptor (like "O/N") or a recognized reagent (like "Pd/C", "10% Pd/C (5 mol%)").
    std::vector<std::string> out;
    for (const auto& pc : pieces) {
        if (isPureNonChemicalConditionToken(pc, true)) {
            out.push_back(pc);
            continue;
        }
        std::optional<double> dummyEq, dummyWt, dummyBare, dummyConv, dummyM;
        std::string cleanedFull = extractInlineStoichHints(pc, dummyEq, dummyWt, dummyBare, dummyConv, dummyM);
        std::string plainCleaned = stripChemMarkup(cleanedFull);
        if (plainCleaned.find('/') == std::string::npos ||
            isPureNonChemicalConditionToken(plainCleaned, true) ||
            !lookupReagentAbbreviation(plainCleaned).empty()) {
            out.push_back(pc);
            continue;
        }
        int d = 0;
        bool tg = false;
        std::string sub;
        std::vector<std::string> slashParts;
        for (char c : pc) {
            if (c == '<') { tg = true; sub.push_back(c); continue; }
            if (c == '>' && tg) { tg = false; sub.push_back(c); continue; }
            if (tg) { sub.push_back(c); continue; }
            if (c == '(' || c == '[') { ++d; sub.push_back(c); }
            else if (c == ')' || c == ']') { d = std::max(0, d - 1); sub.push_back(c); }
            else if (d == 0 && c == '/') {
                std::string ts = trimStr(sub);
                if (!ts.empty()) slashParts.push_back(std::move(ts));
                sub.clear();
            } else {
                sub.push_back(c);
            }
        }
        std::string ts = trimStr(sub);
        if (!ts.empty()) slashParts.push_back(std::move(ts));
        if (slashParts.size() > 1) {
            for (auto& sp : slashParts) out.push_back(std::move(sp));
        } else {
            out.push_back(pc);
        }
    }
    return out;
}

bool isUnicodeResonanceArrowCaption(std::string_view raw) {
    std::string s = trimStr(stripChemMarkup(raw));
    return (s == "\xE2\x86\x94" || s == "\xE2\x9F\xB7" || s == "\xE2\x87\x94" ||
            s == "<->" || s == "<-->" || s == "<=>");
}

bool tryParseUnicodeArrowCaption(std::string_view raw, Vec2& outDirUnit) {
    std::string s = trimStr(stripChemMarkup(raw));
    if (s.empty() || s.size() > 12) return false;
    // Forward reaction arrows
    if (s == "\xE2\x86\x92" || s == "\xE2\x9F\xB6" ||
        s == "\xE2\x87\x8C" || s == "\xE2\x87\x84" || s == "->" || s == "-->") {
        outDirUnit = {1.0f, 0.0f};
        return true;
    }
    // Retrosynthetic double-shaft right arrow (Target ⇒ Precursors -> synthetic flow points left!)
    if (s == "\xE2\x87\x92" || s == "\xE2\x9F\xB9" || s == "==>" || s == "=>") {
        outDirUnit = {-1.0f, 0.0f};
        return true;
    }
    // Leftward forward reaction arrows
    if (s == "\xE2\x86\x90" || s == "\xE2\x9F\xB5" || s == "<-" || s == "<--") {
        outDirUnit = {-1.0f, 0.0f};
        return true;
    }
    // Retrosynthetic double-shaft left arrow (Precursors ⇐ Target -> synthetic flow points right!)
    if (s == "\xE2\x87\x90" || s == "<==") {
        outDirUnit = {1.0f, 0.0f};
        return true;
    }
    if (s == "\xE2\x86\x93") { outDirUnit = {0.0f, 1.0f}; return true; }
    if (s == "\xE2\x87\x93") { outDirUnit = {0.0f, -1.0f}; return true; }
    if (s == "\xE2\x86\x91") { outDirUnit = {0.0f, -1.0f}; return true; }
    if (s == "\xE2\x87\x91") { outDirUnit = {0.0f, 1.0f}; return true; }
    if (s == "\xE2\x86\x97") { outDirUnit = Vec2{1.0f, -1.0f}.normalized(); return true; }
    if (s == "\xE2\x86\x98") { outDirUnit = Vec2{1.0f, 1.0f}.normalized(); return true; }
    if (s == "\xE2\x86\x99") { outDirUnit = Vec2{-1.0f, 1.0f}.normalized(); return true; }
    if (s == "\xE2\x86\x96") { outDirUnit = Vec2{-1.0f, -1.0f}.normalized(); return true; }
    return false;
}

std::vector<ReagentCandidate> lookupReagentAbbreviationExact(std::string_view abbrev) {
    const auto& st = reagentLibraryStore();
    std::string ek = normalizeAbbrevExactKey(abbrev);
    auto it = st.byExactKey.find(ek);
    if (it == st.byExactKey.end()) return {};
    std::vector<ReagentCandidate> out;
    out.reserve(it->second.size());
    for (size_t idx : it->second) out.push_back(st.all[idx]);
    return out;
}

// Unified case-aware chemical text resolver used identically by BOTH detection AND manual Formula editing!
// Priority:
//   1. Exact case-sensitive abbreviation match (so "NBS" -> N-Bromosuccinimide, "NIS" -> N-Iodosuccinimide,
//      while "NiS" skips exact match and resolves cleanly as nickel sulfide!)
//   2. Case-sensitive chemical formula parser (e.g. "NiS", "D2O", "SO4^2-", "K2CO3", "Pd(OAc)2")
//   3. Case-insensitive reagent library match (e.g. "dipea", "hatu", "dmf")
//   4. Built-in IUPAC name parser (for full English names >= 4 chars)
//   5. Unresolved text
DetectedReactionSpecies resolveTextSpeciesToken(std::string_view rawToken,
                                                DetectedReactionRole role,
                                                Vec2 centroid,
                                                Rect2D bbox) {
    DetectedReactionSpecies sp;
    sp.role = role;
    sp.centroid = centroid;
    sp.bbox = bbox;

    std::optional<double> explicitWtPct, barePct, convPct;
    std::string cleaned = extractInlineStoichHints(
        rawToken, sp.hintedEquivalents, explicitWtPct, barePct, convPct, sp.hintedMolarityM);
    if (role == DetectedReactionRole::Product) {
        if (convPct) sp.hintedCompletionPercent = convPct;
        if (explicitWtPct) sp.hintedPurityPercent = explicitWtPct;
        if (barePct) sp.hintedYieldPercent = barePct;
    } else {
        if (explicitWtPct) sp.hintedWeightPercent = explicitWtPct;
        else if (barePct && *barePct >= 1e-4 && *barePct <= 100.0) sp.hintedWeightPercent = barePct;
    }

    std::string plainCleaned = trimStr(stripChemMarkup(cleaned));
    sp.rawText = plainCleaned;
    sp.label = plainCleaned;
    if (plainCleaned.empty()) {
        sp.source = DetectedSpeciesSource::UnresolvedText;
        sp.includeInTable = false;
        return sp;
    }

    auto applyReagentCandidates = [&](std::vector<ReagentCandidate> cands) {
        sp.candidates = std::move(cands);
        sp.selectedCandidateIdx = 0;
        const auto& def = sp.candidates[0];
        sp.hillFormula = def.hillFormula;
        sp.mw = def.mw;
        sp.resolvedFullName = def.fullName;
        sp.referenceDensityGPerMl = def.referenceDensityGPerMl;
        sp.isSolvent = def.isSolvent;
        FormulaParseResult fpExact = parseChemicalFormula(cleaned);
        bool looksLikePureFormula = fpExact.valid && (fpExact.hillFormula == def.hillFormula) &&
                                    (plainCleaned.find_first_of("0123456789") != std::string::npos) &&
                                    sp.candidates.size() == 1;
        if (sp.candidates.size() > 1) {
            sp.source = DetectedSpeciesSource::AmbiguousAbbreviation;
        } else if (looksLikePureFormula) {
            sp.source = DetectedSpeciesSource::ExplicitFormula;
        } else {
            sp.source = DetectedSpeciesSource::ReagentAbbreviation;
        }
        sp.includeInTable = true;
    };

    // 1. Exact case-sensitive reagent library match FIRST (prevents NBS -> BNS, HFIP/NIS misparse)
    std::vector<ReagentCandidate> exactCands = lookupReagentAbbreviationExact(plainCleaned);
    if (!exactCands.empty()) {
        applyReagentCandidates(std::move(exactCands));
        return sp;
    }

    // 2. Explicit case-sensitive chemical formula parser (preserves NiS != NIS, Co != CO, D2O, SO4^2-!)
    FormulaParseResult fp = parseChemicalFormula(cleaned);
    if (fp.valid && fp.mw > 0.5) {
        sp.source = DetectedSpeciesSource::ExplicitFormula;
        sp.hillFormula = fp.hillFormula;
        sp.mw = fp.mw;
        sp.includeInTable = true;
        return sp;
    }

    // 3. Case-insensitive reagent library match (e.g. "dipea", "hatu", "dmf", "et3n")
    std::vector<ReagentCandidate> ciCands = lookupReagentAbbreviation(plainCleaned);
    if (!ciCands.empty()) {
        applyReagentCandidates(std::move(ciCands));
        return sp;
    }

    // 4. Local built-in IUPAC name resolver
    if (plainCleaned.size() >= 4) {
        ChemGraph nameGraph;
        if (IupacNomenclature::parseNameToGraph(nameGraph, plainCleaned, {0.0f, 0.0f}, 14.4f) && !nameGraph.atoms().empty()) {
            FormulaStats fs = nameGraph.computeFormulaAndWeight();
            if (!fs.hillFormula.empty() && fs.molecularWeight > 0.5) {
                sp.source = DetectedSpeciesSource::IupacName;
                sp.hillFormula = fs.hillFormula;
                sp.mw = fs.molecularWeight;
                sp.resolvedFullName = plainCleaned;
                sp.includeInTable = true;
                return sp;
            }
        }
    }

    // 5. Unresolved abbreviation -> user will be prompted to enter molecular formula manually!
    sp.source = DetectedSpeciesSource::UnresolvedText;
    sp.includeInTable = true;
    return sp;
}

float estimateTextWidthPt(std::string_view plainText, float fontSizePt, bool bold) {
    float w = 0.0f;
    const float boldMul = bold ? 1.06f : 1.0f;
    for (size_t i = 0; i < plainText.size(); ) {
        unsigned char c = static_cast<unsigned char>(plainText[i]);
        if ((c & 0x80u) == 0) {
            float adv = 0.56f;
            if (c == ' ') adv = 0.28f;
            else if (c == 'i' || c == 'l' || c == 'I' || c == '.' || c == ',' || c == '!' || c == ':') adv = 0.27f;
            else if (c == 'f' || c == 't' || c == 'r' || c == 'j' || c == '(' || c == ')') adv = 0.34f;
            else if (c == 'm' || c == 'w' || c == 'M' || c == 'W' || c == '%') adv = 0.84f;
            else if (c >= 'A' && c <= 'Z') adv = 0.67f;
            else if (c >= '0' && c <= '9') adv = 0.56f;
            w += adv * fontSizePt * boldMul;
            ++i;
        } else if ((c & 0xE0u) == 0xC0u) {
            // 2-byte UTF-8 (e.g. Greek μ)
            w += 0.58f * fontSizePt * boldMul;
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u) {
            // 3-byte UTF-8 (CJK or symbols)
            w += 0.96f * fontSizePt * boldMul;
            i += 3;
        } else {
            w += 0.96f * fontSizePt * boldMul;
            i += 4;
        }
    }
    return w;
}

constexpr double kMinPercentDomain = 1e-4;
constexpr double kMinEquivDomain = 1e-6;       // Direct user-entered equivalents validation domain
constexpr double kMinInternalEquiv = 1e-12;    // Internal positive ratio floor (preserves rebased catalysts without clamping!)

double findLimitingBasisMoles(const StoichiometryTableAnnotation& table) {
    if (table.limitingBasisMoles > 0.0 && std::isfinite(table.limitingBasisMoles)) {
        return table.limitingBasisMoles;
    }
    // If an explicit anchor exists but limitingBasisMoles is 0, the anchor is currently underdetermined —
    // NEVER resurrect a stale cached reactantMoles!
    if (table.anchorQuantityValue.has_value()) {
        return 0.0;
    }
    for (const auto& r : table.reactants) {
        if (r.isLimiting && r.reactantMoles && *r.reactantMoles > 0.0 && r.equivalents >= kMinInternalEquiv) {
            return *r.reactantMoles / r.equivalents;
        }
    }
    for (const auto& r : table.reactants) {
        if (r.reactantMoles && *r.reactantMoles > 0.0 && r.equivalents >= kMinInternalEquiv) {
            return *r.reactantMoles / r.equivalents;
        }
    }
    return 0.0;
}

double safeWeightFrac(const StoichiometryReactant& r) {
    if (r.weightPercent && std::isfinite(*r.weightPercent) && *r.weightPercent >= kMinPercentDomain && *r.weightPercent <= 100.0) {
        return (*r.weightPercent) / 100.0;
    }
    return 1.0;
}

int findLimitingIndex(const StoichiometryTableAnnotation& table) {
    for (size_t i = 0; i < table.reactants.size(); ++i) {
        if (table.reactants[i].isLimiting) return int(i);
    }
    return table.reactants.empty() ? -1 : 0;
}

void ensureSingleLimitingReactant(StoichiometryTableAnnotation& table) {
    if (table.reactants.empty()) return;
    int limIdx = -1;
    for (size_t i = 0; i < table.reactants.size(); ++i) {
        if (table.reactants[i].isLimiting) {
            if (limIdx < 0) limIdx = int(i);
            else table.reactants[i].isLimiting = false;
        }
    }
    if (limIdx < 0) {
        table.reactants[0].isLimiting = true;
        if (table.reactants[0].equivalents < kMinInternalEquiv || !std::isfinite(table.reactants[0].equivalents)) {
            table.reactants[0].equivalents = 1.0;
        }
    }
}

void clearAllScaledQuantities(StoichiometryTableAnnotation& table, bool preserveIndependentUnscaled = false) {
    table.limitingBasisMoles = 0.0;
    for (auto& rr : table.reactants) {
        if (preserveIndependentUnscaled && rr.unscaledEntryValue.has_value()) {
            continue; // Keep another row's user-entered pending quantity intact!
        }
        rr.sampleMassG.reset();
        rr.reactantMassG.reset();
        rr.reactantMoles.reset();
        rr.volumeMl.reset();
        rr.unscaledEntryValue.reset();
    }
    for (auto& pp : table.products) {
        pp.expectedMoles.reset();
        pp.expectedMassG.reset();
        if (pp.yieldSource == ProductYieldSource::TargetYield) {
            pp.measuredMassG.reset();
            pp.productMassG.reset();
            pp.productMoles.reset();
        } else {
            pp.yieldPercent.reset();
        }
    }
}

// Recompute single unscaled reactant when table.limitingBasisMoles == 0 (e.g., MW not known yet)
void recomputeUnscaledReactant(StoichiometryReactant& r) {
    if (!r.unscaledEntryValue || !std::isfinite(*r.unscaledEntryValue) || *r.unscaledEntryValue <= 0.0) return;
    const double val = *r.unscaledEntryValue;
    const double wf = safeWeightFrac(r);
    const bool hasM = (r.molarityM && std::isfinite(*r.molarityM) && *r.molarityM > 0.0);
    const bool hasD = (r.densityGPerMl && std::isfinite(*r.densityGPerMl) && *r.densityGPerMl > 0.0);

    switch (r.unscaledEntryKind) {
        case StoichiometryBasisAnchor::SampleMass: {
            r.sampleMassG = val;
            if (hasM) {
                if (hasD) {
                    double vol = val / (*r.densityGPerMl);
                    if (std::isfinite(vol)) r.volumeMl = vol;
                } else {
                    r.volumeMl.reset();
                }
                if (r.weightPercent && !hasD) {
                    r.reactantMassG = val * wf;
                } else {
                    r.reactantMassG.reset();
                }
            } else {
                r.reactantMassG = val * wf;
                if (hasD) {
                    double vol = val / (*r.densityGPerMl);
                    if (std::isfinite(vol)) r.volumeMl = vol;
                } else {
                    r.volumeMl.reset();
                }
            }
            r.reactantMoles.reset();
            break;
        }
        case StoichiometryBasisAnchor::ActiveMass: {
            r.reactantMassG = val;
            if (!hasM) {
                double sm = val / wf;
                if (std::isfinite(sm)) r.sampleMassG = sm;
                if (hasD && r.sampleMassG) {
                    double vol = (*r.sampleMassG) / (*r.densityGPerMl);
                    if (std::isfinite(vol)) r.volumeMl = vol;
                } else {
                    r.volumeMl.reset();
                }
            } else {
                if (r.weightPercent) {
                    double sm = val / wf;
                    if (std::isfinite(sm)) r.sampleMassG = sm;
                } else {
                    r.sampleMassG.reset();
                }
                r.volumeMl.reset();
            }
            r.reactantMoles.reset();
            break;
        }
        case StoichiometryBasisAnchor::Volume: {
            r.volumeMl = val;
            if (hasD) {
                double sm = val * (*r.densityGPerMl);
                if (std::isfinite(sm)) {
                    r.sampleMassG = sm;
                    if (!hasM || r.weightPercent) r.reactantMassG = sm * wf;
                    else r.reactantMassG.reset();
                }
            } else {
                r.sampleMassG.reset();
                r.reactantMassG.reset();
            }
            r.reactantMoles.reset();
            break;
        }
        case StoichiometryBasisAnchor::ActiveMoles:
            r.reactantMoles = val;
            break;
    }
}

// Derive pure moles for reactant `r` from a given anchor quantity (returns nullopt if underdetermined, e.g. missing MW or density).
std::optional<double> solveMolesFromReactantEntry(const StoichiometryReactant& r,
                                                  StoichiometryBasisAnchor kind,
                                                  double val) {
    if (!std::isfinite(val) || val <= 0.0) return std::nullopt;
    const double wf = safeWeightFrac(r);
    const bool hasMw = (r.mw > 0.0 && std::isfinite(r.mw));
    const bool hasM = (r.molarityM && std::isfinite(*r.molarityM) && *r.molarityM > 0.0);
    const bool hasD = (r.densityGPerMl && std::isfinite(*r.densityGPerMl) && *r.densityGPerMl > 0.0);

    double moles = 0.0;
    switch (kind) {
        case StoichiometryBasisAnchor::SampleMass: {
            if (hasM) {
                // Solution reagent! Gross mass converts via solution density -> volume -> molarity (NOT grams / solute MW!)
                if (hasD) {
                    double volMl = val / (*r.densityGPerMl);
                    moles = (volMl / 1000.0) * (*r.molarityM);
                } else if (r.weightPercent && hasMw) {
                    moles = (val * wf) / r.mw;
                } else {
                    return std::nullopt; // Underdetermined solution gross mass without density or %Weight
                }
            } else {
                if (!hasMw) return std::nullopt;
                moles = (val * wf) / r.mw;
            }
            break;
        }
        case StoichiometryBasisAnchor::Volume: {
            if (hasM) {
                moles = (val / 1000.0) * (*r.molarityM);
            } else if (hasD && hasMw) {
                double sampleG = val * (*r.densityGPerMl);
                moles = (sampleG * wf) / r.mw;
            } else {
                return std::nullopt;
            }
            break;
        }
        case StoichiometryBasisAnchor::ActiveMoles: {
            moles = val;
            break;
        }
        case StoichiometryBasisAnchor::ActiveMass: {
            if (!hasMw) return std::nullopt;
            moles = val / r.mw;
            break;
        }
    }
    if (moles > 0.0 && std::isfinite(moles)) return moles;
    return std::nullopt;
}

// Recompute table.limitingBasisMoles from the stored limiting anchor whenever a limiting property changes!
void recomputeLimitingBasisFromAnchor(StoichiometryTableAnnotation& table) {
    ensureSingleLimitingReactant(table);
    int limIdx = findLimitingIndex(table);
    if (limIdx < 0) {
        table.limitingBasisMoles = 0.0;
        table.anchorQuantityValue.reset();
        return;
    }
    auto& lim = table.reactants[size_t(limIdx)];
    if (!table.anchorQuantityValue || !std::isfinite(*table.anchorQuantityValue) || *table.anchorQuantityValue <= 0.0) {
        return;
    }
    double eq = (lim.equivalents >= kMinInternalEquiv && std::isfinite(lim.equivalents)) ? lim.equivalents : 1.0;
    auto solved = solveMolesFromReactantEntry(lim, table.basisAnchor, *table.anchorQuantityValue);
    if (solved && std::isfinite(*solved / eq) && (*solved / eq) > 0.0) {
        table.limitingBasisMoles = (*solved) / eq;
    } else {
        // Anchor is currently underdetermined (e.g. density or MW was cleared!):
        // Invalidate the reaction scale and clear limiter's stale cached moles while preserving its entered anchor!
        table.limitingBasisMoles = 0.0;
        lim.reactantMoles.reset();
        lim.sampleMassG.reset();
        lim.reactantMassG.reset();
        lim.volumeMl.reset();
        lim.unscaledEntryKind = table.basisAnchor;
        lim.unscaledEntryValue = table.anchorQuantityValue;
        recomputeUnscaledReactant(lim);
        for (size_t i = 0; i < table.reactants.size(); ++i) {
            if (int(i) == limIdx) continue;
            if (table.reactants[i].unscaledEntryValue.has_value()) continue; // Preserve independent pending entries!
            table.reactants[i].sampleMassG.reset();
            table.reactants[i].reactantMassG.reset();
            table.reactants[i].reactantMoles.reset();
            table.reactants[i].volumeMl.reset();
        }
    }
}

void recomputeSingleReactantFromMoles(StoichiometryReactant& r, double targetMoles) {
    if (targetMoles <= 0.0 || !std::isfinite(targetMoles)) {
        r.reactantMoles.reset();
        r.reactantMassG.reset();
        r.sampleMassG.reset();
        if (r.molarityM || r.densityGPerMl) r.volumeMl.reset();
        return;
    }
    r.reactantMoles = targetMoles;
    const double wf = safeWeightFrac(r);
    const bool hasMw = (r.mw > 0.0 && std::isfinite(r.mw));
    const bool hasM = (r.molarityM && std::isfinite(*r.molarityM) && *r.molarityM > 0.0);
    const bool hasD = (r.densityGPerMl && std::isfinite(*r.densityGPerMl) && *r.densityGPerMl > 0.0);

    if (hasMw) {
        double rm = targetMoles * r.mw;
        r.reactantMassG = std::isfinite(rm) ? std::optional<double>(rm) : std::nullopt;
    } else {
        r.reactantMassG.reset();
    }

    if (hasM) {
        // Solution molarity directly gives required volume in mL: V(mL) = (n / M) * 1000
        double vol = (targetMoles / (*r.molarityM)) * 1000.0;
        r.volumeMl = std::isfinite(vol) ? std::optional<double>(vol) : std::nullopt;
        // Gross solution mass ONLY when solution density or explicit %Weight assay is known (never print solute mass as gross solution mass!)
        if (hasD && r.volumeMl) {
            double sm = (*r.volumeMl) * (*r.densityGPerMl);
            r.sampleMassG = std::isfinite(sm) ? std::optional<double>(sm) : std::nullopt;
        } else if (r.weightPercent && r.reactantMassG) {
            double sm = (*r.reactantMassG) / wf;
            r.sampleMassG = std::isfinite(sm) ? std::optional<double>(sm) : std::nullopt;
        } else {
            r.sampleMassG.reset();
        }
    } else {
        if (r.reactantMassG) {
            double sm = (*r.reactantMassG) / wf;
            r.sampleMassG = std::isfinite(sm) ? std::optional<double>(sm) : std::nullopt;
        } else {
            r.sampleMassG.reset();
        }
        if (hasD && r.sampleMassG) {
            double vol = (*r.sampleMassG) / (*r.densityGPerMl);
            r.volumeMl = std::isfinite(vol) ? std::optional<double>(vol) : std::nullopt;
        } else if (!hasD && !hasM) {
            // Preserve standalone volume (e.g. solvent volume) when neither density nor molarity is specified
        } else {
            r.volumeMl.reset();
        }
    }
}

void recomputeSingleProduct(StoichiometryProduct& p, double basisMoles) {
    const double eq = (p.equivalents >= kMinEquivDomain && std::isfinite(p.equivalents)) ? p.equivalents : 1.0;
    const double compFrac = (p.completionPercent && std::isfinite(*p.completionPercent) &&
                             *p.completionPercent >= kMinPercentDomain && *p.completionPercent <= 100.0)
        ? (*p.completionPercent) / 100.0
        : 1.0;
    const double purityFrac = (p.purityPercent && std::isfinite(*p.purityPercent) &&
                               *p.purityPercent >= kMinPercentDomain && *p.purityPercent <= 100.0)
        ? (*p.purityPercent) / 100.0
        : 1.0;
    const bool hasMw = (p.mw > 0.0 && std::isfinite(p.mw));

    if (basisMoles > 0.0 && std::isfinite(basisMoles)) {
        double em = basisMoles * eq * compFrac;
        p.expectedMoles = (em > 0.0 && std::isfinite(em)) ? std::optional<double>(em) : std::nullopt;
        if (hasMw && p.expectedMoles) {
            double eg = (*p.expectedMoles) * p.mw;
            p.expectedMassG = std::isfinite(eg) ? std::optional<double>(eg) : std::nullopt;
        } else {
            p.expectedMassG.reset();
        }
    } else {
        p.expectedMoles.reset();
        p.expectedMassG.reset();
    }

    // If user specified a target %Yield, derive measuredMassG when expectedMoles & MW exist
    if (p.yieldSource == ProductYieldSource::TargetYield && p.yieldPercent &&
        std::isfinite(*p.yieldPercent) && *p.yieldPercent >= 0.0) {
        if (p.expectedMoles && *p.expectedMoles > 0.0 && hasMw) {
            double prodMoles = (*p.expectedMoles) * (*p.yieldPercent / 100.0);
            double prodMass = prodMoles * p.mw;
            double measMass = prodMass / purityFrac;
            if (std::isfinite(prodMoles) && std::isfinite(prodMass) && std::isfinite(measMass)) {
                p.productMoles = prodMoles;
                p.productMassG = prodMass;
                p.measuredMassG = measMass;
                return;
            }
        }
        p.measuredMassG.reset();
        p.productMassG.reset();
        p.productMoles.reset();
        return;
    }

    if (p.measuredMassG && *p.measuredMassG >= 0.0 && std::isfinite(*p.measuredMassG)) {
        double pm = (*p.measuredMassG) * purityFrac;
        p.productMassG = std::isfinite(pm) ? std::optional<double>(pm) : std::nullopt;
        if (hasMw && p.productMassG) {
            double pmol = (*p.productMassG) / p.mw;
            p.productMoles = std::isfinite(pmol) ? std::optional<double>(pmol) : std::nullopt;
        } else {
            p.productMoles.reset();
        }
        if (p.productMoles && p.expectedMoles && *p.expectedMoles > 0.0) {
            double y = ((*p.productMoles) / (*p.expectedMoles)) * 100.0;
            p.yieldPercent = std::isfinite(y) ? std::optional<double>(y) : std::nullopt;
        } else {
            p.yieldPercent.reset();
        }
    } else {
        p.productMassG.reset();
        p.productMoles.reset();
        p.yieldPercent.reset();
    }
}

std::string htmlEscape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

std::optional<double> checkedFiniteScaled(double v, double scale) {
    double r = v * scale;
    if (!std::isfinite(r)) return std::nullopt;
    return r;
}

} // namespace

// ============================================================================
// 1. Progressive Lab Unit Parsing & Formatting
// ============================================================================
std::optional<double> parseMassToGrams(std::string_view input) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u) || val < 0.0) return std::nullopt;
    if (u.empty() || u == "g" || u == "gm" || u == "gms" || u == "gram" || u == "grams") return checkedFiniteScaled(val, 1.0);
    if (u == "kg" || u == "kilogram" || u == "kilograms") return checkedFiniteScaled(val, 1000.0);
    if (u == "mg" || u == "milligram" || u == "milligrams") return checkedFiniteScaled(val, 1e-3);
    if (u == "ug" || u == "mcg") return checkedFiniteScaled(val, 1e-6);
    return std::nullopt;
}

std::optional<double> parseMolesToMol(std::string_view input) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u) || val < 0.0) return std::nullopt;
    if (u.empty() || u == "mol" || u == "mole" || u == "moles") return checkedFiniteScaled(val, 1.0);
    if (u == "mmol" || u == "mmole" || u == "mmoles") return checkedFiniteScaled(val, 1e-3);
    if (u == "umol" || u == "umole" || u == "umoles") return checkedFiniteScaled(val, 1e-6);
    if (u == "kmol") return checkedFiniteScaled(val, 1000.0);
    return std::nullopt;
}

std::optional<double> parseVolumeToMl(std::string_view input) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u) || val < 0.0) return std::nullopt;
    if (u.empty() || u == "ml" || u == "cc" || u == "cm3" || u == "cm^3") return checkedFiniteScaled(val, 1.0);
    if (u == "l" || u == "liter" || u == "liters" || u == "litre" || u == "litres") return checkedFiniteScaled(val, 1000.0);
    if (u == "ul" || u == "microliter" || u == "microliters") return checkedFiniteScaled(val, 1e-3);
    return std::nullopt;
}

std::optional<double> parseDensityToGPerMl(std::string_view input) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u) || val <= 0.0) return std::nullopt;
    if (u.empty() || u == "g/ml" || u == "g/cm3" || u == "g/cm^3" || u == "g/cm\xC2\xB3" ||
        u == "g/cc" || u == "kg/l" || u == "mg/ul") {
        return checkedFiniteScaled(val, 1.0);
    }
    if (u == "kg/m3" || u == "kg/m^3" || u == "mg/ml" || u == "g/l") return checkedFiniteScaled(val, 1e-3);
    return std::nullopt;
}

std::optional<double> parseMolarityToM(std::string_view input) {
    double val = 0.0;
    std::string rawUnit, u;
    if (!splitNumericAndUnitRaw(input, val, rawUnit, u) || val <= 0.0) return std::nullopt;
    if (u.empty() || u == "m" || u == "mol/l" || u == "mmol/ml") return checkedFiniteScaled(val, 1.0);
    if (u == "mm" || u == "mmol/l") return checkedFiniteScaled(val, 1e-3);
    if (u == "um" || u == "umol/l") return checkedFiniteScaled(val, 1e-6);
    return std::nullopt;
}

std::optional<double> parsePercentValue(std::string_view input, bool allowOver100, bool allowZero) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u)) return std::nullopt;
    if (!u.empty() && u != "%" && u != "wt%" && u != "%wt" && u != "w/w%") return std::nullopt;
    if (allowZero) {
        if (val < 0.0) return std::nullopt;
    } else {
        if (val < kMinPercentDomain) return std::nullopt;
    }
    if (!allowOver100 && val > 100.0) return std::nullopt;
    return val;
}

std::optional<double> parsePositiveDouble(std::string_view input) {
    double val = 0.0;
    std::string u;
    if (!splitNumericAndUnit(input, val, u) || val < kMinEquivDomain) return std::nullopt;
    if (!u.empty() && u != "eq" && u != "eq." && u != "equiv" && u != "equiv." && u != "g/mol") return std::nullopt;
    return val;
}

std::string formatMassSmart(double grams) {
    if (!std::isfinite(grams) || grams < 0.0) return "";
    if (grams == 0.0) return "0.00 g";
    // Ladder strictly bounded to [mg, g, kg]
    if (grams >= 999.995) {
        return formatQuantityNumber(grams / 1000.0) + " kg";
    }
    if (grams >= 0.999995) {
        return formatQuantityNumber(grams) + " g";
    }
    return formatQuantityNumber(grams * 1000.0) + " mg";
}

std::string formatMolesSmart(double moles) {
    if (!std::isfinite(moles) || moles < 0.0) return "";
    if (moles == 0.0) return "0.00 mol";
    // Ladder strictly bounded to [mmol, mol]
    if (moles >= 0.999995) {
        return formatQuantityNumber(moles) + " mol";
    }
    return formatQuantityNumber(moles * 1000.0) + " mmol";
}

std::string formatVolumeSmart(double ml) {
    if (!std::isfinite(ml) || ml < 0.0) return "";
    if (ml == 0.0) return "0.00 mL";
    // Ladder strictly bounded to [μL, mL, L] using Greek lowercase mu (U+03BC = \xCE\xBC)
    if (ml >= 999.995) {
        return formatQuantityNumber(ml / 1000.0) + " L";
    }
    if (ml >= 0.999995) {
        return formatQuantityNumber(ml) + " mL";
    }
    return formatQuantityNumber(ml * 1000.0) + " \xCE\xBC" "L";
}

std::string formatDensity(double gPerMl) {
    if (!std::isfinite(gPerMl) || gPerMl <= 0.0) return "";
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3) << gPerMl;
    std::string num = oss.str();
    // Trim a single trailing zero if 3rd decimal is 0 (e.g. 1.150 -> 1.15, keep 0.742 -> 0.742)
    if (num.size() > 4 && num.back() == '0') num.pop_back();
    return num + " g/mL";
}

std::string formatMolarity(double molarityM) {
    if (!std::isfinite(molarityM) || molarityM <= 0.0) return "";
    return formatQuantityNumber(molarityM) + " M";
}

std::string formatPercent(double pct) {
    if (!std::isfinite(pct) || pct < 0.0) return "";
    if (pct > 0.0 && pct < 0.01) {
        return formatQuantityNumber(pct) + " %";
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << pct << " %";
    return oss.str();
}

std::string formatEquivalents(double eq) {
    if (!std::isfinite(eq) || eq <= 0.0) return "";
    if (eq < 0.1) return formatQuantityNumber(eq);
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << eq;
    return oss.str();
}

std::string formatMW(double mw) {
    if (!std::isfinite(mw) || mw <= 0.0) return "";
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << mw;
    return oss.str();
}

// ============================================================================
// 2. Chemical Formula Parser & Local Reagent Abbreviation Library
// ============================================================================
std::string formatHillFormulaFromCounts(const std::map<uint8_t, int>& elemCounts, double* outMw) {
    double mw = 0.0;
    std::map<std::string, int> symCounts;
    for (const auto& [z, cnt] : elemCounts) {
        if (cnt <= 0 || z == 0) continue;
        mw += stoichAtomicWeight(z) * double(cnt);
        symCounts[elementInfo(z).symbol] += cnt;
    }
    if (outMw) *outMw = mw;
    if (symCounts.empty()) return {};

    std::string hill;
    auto appendSym = [&](const std::string& sym, int n) {
        if (n <= 0) return;
        hill += sym;
        if (n > 1) hill += std::to_string(n);
    };
    if (auto itC = symCounts.find("C"); itC != symCounts.end()) {
        appendSym("C", itC->second);
        symCounts.erase(itC);
        if (auto itH = symCounts.find("H"); itH != symCounts.end()) {
            appendSym("H", itH->second);
            symCounts.erase(itH);
        }
    }
    for (const auto& [sym, cnt] : symCounts) {
        appendSym(sym, cnt);
    }
    return hill;
}

FormulaParseResult parseChemicalFormula(std::string_view rawFormula) {
    FormulaParseResult res;
    std::string s = preprocessFormulaMarkupAndScripts(rawFormula);
    std::string compact;
    compact.reserve(s.size());
    for (char c : s) {
        if (!std::isspace(static_cast<unsigned char>(c))) compact.push_back(c);
    }
    if (compact.empty()) return res;

    // Split by hydrate / adduct dots '.' (e.g. CuSO4.5H2O, BF3.OEt2)
    FormulaComp total;
    size_t start = 0;
    for (size_t i = 0; i <= compact.size(); ++i) {
        if (i == compact.size() || compact[i] == '.') {
            std::string_view part(compact.data() + start, i - start);
            if (!parseFormulaSegment(part, total)) return res;
            start = i + 1;
        }
    }
    if (total.empty()) return res;

    // Build Hill formula (preserving D/T and computing exact isotopic MW for 2H, 3H, 13C, 15N, 18O, etc.!)
    std::map<std::string, int64_t> symCounts;
    double mw = 0.0;
    for (const auto& [z, cnt] : total.counts) {
        if (cnt <= 0) continue;
        res.elementCounts[z] += int(cnt);
        symCounts[elementInfo(z).symbol] += cnt;
        mw += double(cnt) * stoichAtomicWeight(z);
    }
    for (const auto& [key, cnt] : total.isotopes) {
        if (cnt <= 0) continue;
        res.elementCounts[key.first] += int(cnt);
        symCounts[elementInfo(key.first).symbol] += cnt;
        mw += double(cnt) * exactIsotopeMass(key.first, key.second);
    }
    if (total.deuterium > 0) {
        res.elementCounts[1] += int(total.deuterium);
        symCounts["D"] += total.deuterium;
        mw += double(total.deuterium) * 2.014102;
    }
    if (total.tritium > 0) {
        res.elementCounts[1] += int(total.tritium);
        symCounts["T"] += total.tritium;
        mw += double(total.tritium) * 3.016049;
    }

    std::string hill;
    auto appendSym = [&](const std::string& sym, int64_t cnt) {
        hill += sym;
        if (cnt > 1) hill += std::to_string(cnt);
    };
    if (auto itC = symCounts.find("C"); itC != symCounts.end()) {
        appendSym("C", itC->second);
        symCounts.erase(itC);
        if (auto itH = symCounts.find("H"); itH != symCounts.end()) {
            appendSym("H", itH->second);
            symCounts.erase(itH);
        }
        if (auto itD = symCounts.find("D"); itD != symCounts.end()) {
            appendSym("D", itD->second);
            symCounts.erase(itD);
        }
        if (auto itT = symCounts.find("T"); itT != symCounts.end()) {
            appendSym("T", itT->second);
            symCounts.erase(itT);
        }
    }
    for (const auto& [sym, cnt] : symCounts) {
        appendSym(sym, cnt);
    }

    res.hillFormula = std::move(hill);
    res.mw = mw;
    res.valid = !res.hillFormula.empty() && res.mw > 0.0 && std::isfinite(res.mw);
    return res;
}

std::string formatFormulaRichMarkup(std::string_view hillFormula) {
    std::string out;
    out.reserve(hillFormula.size() + 24);
    for (size_t i = 0; i < hillFormula.size(); ) {
        if (hillFormula[i] >= '0' && hillFormula[i] <= '9') {
            out += "<sub>";
            while (i < hillFormula.size() && hillFormula[i] >= '0' && hillFormula[i] <= '9') {
                out.push_back(hillFormula[i++]);
            }
            out += "</sub>";
        } else {
            out.push_back(hillFormula[i++]);
        }
    }
    return out;
}

std::vector<ReagentCandidate> lookupReagentAbbreviation(std::string_view abbrev) {
    const auto& st = reagentLibraryStore();
    std::string key = normalizeAbbrevKey(abbrev);
    auto it = st.byKey.find(key);
    if (it == st.byKey.end()) return {};
    std::vector<ReagentCandidate> out;
    out.reserve(it->second.size());
    for (size_t idx : it->second) out.push_back(st.all[idx]);
    return out;
}

const std::vector<ReagentCandidate>& allBuiltinReagents() {
    return reagentLibraryStore().all;
}

// ============================================================================
// 3. Reaction Scheme Perception Engine (Arrow-Direction & Thickness Agnostic)
// ============================================================================
bool ReactionDetectionResult::needsAbbreviationConfirmation() const {
    auto checkList = [](const std::vector<DetectedReactionSpecies>& list) {
        for (const auto& sp : list) {
            if (sp.source == DetectedSpeciesSource::ReagentAbbreviation ||
                sp.source == DetectedSpeciesSource::AmbiguousAbbreviation ||
                sp.source == DetectedSpeciesSource::UnresolvedText) {
                return true;
            }
        }
        return false;
    };
    return checkList(reactants) || checkList(products);
}

namespace {

struct ArrowCandidate {
    uint32_t id = 0;
    bool fromPenCurve = false;
    bool fromTextCaption = false;
    Vec2 tail{};
    Vec2 head{};
    Vec2 mid{};
    Rect2D bbox{};
    float length = 0.0f;
    float kindBonus = 0.0f;
    bool isMechanismPusher = false;
};

struct DrawnMolEntry {
    std::vector<uint32_t> atomIds;
    Vec2 centroid{};
    Rect2D bbox{};
    int netCharge = 0;
    std::string label;
    std::optional<double> hintedYieldPercent;
    std::optional<double> hintedCompletionPercent;
    bool consumed = false;
};

Rect2D computeAtomsBounds(const ChemGraph& graph, const std::vector<uint32_t>& atomIds, float padPt = 5.0f) {
    Rect2D r{1e9f, 1e9f, -1e9f, -1e9f};
    for (uint32_t aid : atomIds) {
        if (const Atom* a = graph.findAtom(aid)) {
            r.include(a->pos);
        }
    }
    if (r.minX > r.maxX) return {};
    return r.expanded(padPt);
}

float rectGapDistance(const Rect2D& a, const Rect2D& b) {
    float dx = std::max(0.0f, std::max(a.minX - b.maxX, b.minX - a.maxX));
    float dy = std::max(0.0f, std::max(a.minY - b.maxY, b.minY - a.maxY));
    return std::sqrt(dx * dx + dy * dy);
}

bool hasPlusCaptionBetween(const Rect2D& a, const Rect2D& b, const std::vector<Vec2>& plusPts) {
    Vec2 ca = a.center();
    Vec2 cb = b.center();
    Vec2 ab = cb - ca;
    float len = ab.length();
    if (len < 1e-3f) return false;
    Vec2 dir = ab / len;
    Vec2 nrm = dir.perp();
    for (const Vec2& p : plusPts) {
        float proj = (p - ca).dot(dir);
        float perp = std::abs((p - ca).dot(nrm));
        if (proj > 0.05f * len && proj < 0.95f * len && perp < std::max(24.0f, 0.45f * len)) {
            return true;
        }
    }
    return false;
}

ReactionDetectionResult analyzeReactionCore(const ChemGraph& graph,
                                            const std::vector<MoleculeComponent>& rawComps,
                                            const std::vector<const ReactionArrow*>& rawArrows,
                                            const std::vector<const PenCurve*>& rawCurves,
                                            const std::vector<const TextCaption*>& rawCaptions,
                                            float bondLengthPt) {
    ReactionDetectionResult res;

    // 1. Build drawn molecule entries
    std::vector<DrawnMolEntry> mols;
    mols.reserve(rawComps.size());
    for (const auto& c : rawComps) {
        if (c.atomIds.empty()) continue;
        DrawnMolEntry e;
        e.atomIds = c.atomIds;
        e.centroid = c.centroid;
        e.bbox = computeAtomsBounds(graph, c.atomIds, std::max(4.0f, bondLengthPt * 0.35f));
        for (uint32_t aid : c.atomIds) {
            if (const Atom* a = graph.findAtom(aid)) e.netCharge += int(a->charge);
        }
        mols.push_back(std::move(e));
    }

    // 2. Separate standalone '+' signs, arrow-glyph captions, and regular text captions
    std::vector<Vec2> plusPositions;
    std::vector<const TextCaption*> chemicalCaptions;
    std::vector<ArrowCandidate> arrowCands;

    for (const ReactionArrow* ar : rawArrows) {
        if (!ar) continue;
        // Hard-exclude resonance arrows (including double-headed straight arrows!) and electron-pushing arrows!
        if (ar->kind == ArrowKind::Resonance ||
            ar->kind == ArrowKind::BezierFishhookLeft ||
            ar->kind == ArrowKind::BezierFishhookRight ||
            ar->pusherDots > 0) {
            continue;
        }
        if (ar->kind == ArrowKind::Straight &&
            ar->startTip != ArrowTipStyle::None && ar->endTip != ArrowTipStyle::None) {
            continue; // Single-shaft arrow with heads at BOTH ends is a resonance arrow ↔
        }
        if (ar->startTip == ArrowTipStyle::FishhookLeft || ar->startTip == ArrowTipStyle::FishhookRight ||
            ar->endTip == ArrowTipStyle::FishhookLeft || ar->endTip == ArrowTipStyle::FishhookRight) {
            continue;
        }
        bool hasAnyHead = (ar->startTip != ArrowTipStyle::None) || (ar->endTip != ArrowTipStyle::None) ||
                          ar->kind == ArrowKind::Equilibrium || ar->kind == ArrowKind::Retrosynthetic ||
                          ar->kind == ArrowKind::HollowBlock;
        if (!hasAnyHead) continue;

        ArrowCandidate ac;
        ac.id = ar->id;
        ac.fromPenCurve = false;
        ac.bbox = estimateArrowBounds(*ar);

        // Determine true synthetic material flow (reactants -> products) independent of thickness/orientation:
        // - Retrosynthetic (Target ⇒ Precursors): precursors at p3 are reactants, target at p0 is product!
        // - Start-tip-only arrow: head is at p0, tail is at p3!
        bool reversed = (ar->kind == ArrowKind::Retrosynthetic) ||
                        (ar->kind != ArrowKind::Equilibrium &&
                         ar->kind != ArrowKind::HollowBlock &&
                         ar->startTip != ArrowTipStyle::None &&
                         ar->endTip == ArrowTipStyle::None);
        ac.tail = reversed ? ar->p3 : ar->p0;
        ac.head = reversed ? ar->p0 : ar->p3;
        ac.mid = ChemGraph::arrowAnchorMidpoint(*ar);
        ac.length = distance(ac.tail, ac.head);
        if (ac.length < 3.0f) continue;

        // Hard-exclude curved arrows whose endpoints both sit inside the same molecule (intramolecular mechanism arrows!)
        bool isCurvedArrow = (ar->kind == ArrowKind::CircularArc || ar->kind == ArrowKind::BezierFull);
        if (isCurvedArrow) {
            bool intraMolecular = false;
            for (const auto& m : mols) {
                Rect2D expBox = m.bbox.expanded(4.0f);
                if (expBox.contains(ac.tail) && expBox.contains(ac.head)) {
                    intraMolecular = true;
                    break;
                }
            }
            if (intraMolecular) continue;
        }

        if (ar->kind == ArrowKind::Straight || ar->kind == ArrowKind::Equilibrium ||
            ar->kind == ArrowKind::HollowBlock || ar->kind == ArrowKind::Retrosynthetic) {
            ac.kindBonus = 100.0f;
        } else if (isCurvedArrow) {
            ac.kindBonus = 35.0f;
        } else {
            ac.kindBonus = 20.0f;
        }
        arrowCands.push_back(ac);
    }

    // Also detect PenCurve arrows (arbitrary stroke width, freehand or spline, excluding fishhook electron pushers!)
    for (const PenCurve* cv : rawCurves) {
        if (!cv || cv->closed || cv->anchors.size() < 2) continue;
        if (cv->startTip == ArrowTipStyle::None && cv->endTip == ArrowTipStyle::None) continue;
        if (cv->startTip == ArrowTipStyle::FishhookLeft || cv->startTip == ArrowTipStyle::FishhookRight ||
            cv->endTip == ArrowTipStyle::FishhookLeft || cv->endTip == ArrowTipStyle::FishhookRight) {
            continue;
        }
        bool reversed = (cv->startTip != ArrowTipStyle::None && cv->endTip == ArrowTipStyle::None);
        ArrowCandidate ac;
        ac.id = cv->id;
        ac.fromPenCurve = true;
        ac.tail = reversed ? cv->anchors.back() : cv->anchors.front();
        ac.head = reversed ? cv->anchors.front() : cv->anchors.back();
        ac.length = distance(ac.tail, ac.head);
        if (ac.length < 3.0f) continue;

        bool intraMolecular = false;
        for (const auto& m : mols) {
            Rect2D expBox = m.bbox.expanded(4.0f);
            if (expBox.contains(ac.tail) && expBox.contains(ac.head)) {
                intraMolecular = true;
                break;
            }
        }
        if (intraMolecular) continue;

        ac.bbox = {ac.tail.x, ac.tail.y, ac.tail.x, ac.tail.y};
        for (const Vec2& p : cv->anchors) ac.bbox.include(p);
        ac.mid = cv->anchors[cv->anchors.size() / 2];
        ac.kindBonus = 50.0f;
        arrowCands.push_back(ac);
    }

    for (const TextCaption* tc : rawCaptions) {
        if (!tc) continue;
        if (tc->ownerKind == CaptionOwnerKind::StereoAtom || tc->ownerKind == CaptionOwnerKind::StereoBond) continue;
        std::string plain = trimStr(stripChemMarkup(tc->text));
        if (plain.empty()) continue;

        Rect2D cb = estimateCaptionWorldBounds(*tc);
        if (plain == "+") {
            plusPositions.push_back(cb.center());
            continue;
        }
        if (isUnicodeResonanceArrowCaption(plain)) {
            continue; // Exclude standalone resonance arrow ↔ from both reaction arrows and reagents!
        }
        Vec2 arrowDir{};
        if (tryParseUnicodeArrowCaption(plain, arrowDir)) {
            // Respect caption angleRad (clockwise positive in Y-down coordinates)
            if (std::abs(tc->angleRad) > 1e-4f) {
                float cs = std::cos(tc->angleRad);
                float sn = std::sin(tc->angleRad);
                arrowDir = Vec2{arrowDir.x * cs - arrowDir.y * sn, arrowDir.x * sn + arrowDir.y * cs}.normalized();
            }
            ArrowCandidate ac;
            ac.id = tc->id;
            ac.fromTextCaption = true;
            ac.bbox = cb;
            ac.mid = cb.center();
            float halfSpan = std::max(8.0f, std::max(cb.width(), cb.height()) * 0.5f);
            ac.tail = ac.mid - arrowDir * halfSpan;
            ac.head = ac.mid + arrowDir * halfSpan;
            ac.length = halfSpan * 2.0f;
            ac.kindBonus = 10.0f;
            arrowCands.push_back(ac);
            continue;
        }
        chemicalCaptions.push_back(tc);
    }

    // 3. Pick primary reaction arrow by geometric & chemical separation score
    bool arrowlessSplitValid = false;
    if (!arrowCands.empty()) {
        auto scoreArrow = [&](const ArrowCandidate& ac) -> float {
            Vec2 dir = (ac.head - ac.tail).normalized();
            Vec2 chordMid = (ac.tail + ac.head) * 0.5f;
            float halfL = ac.length * 0.5f;

            int beforeCount = 0;
            int afterCount = 0;
            for (const auto& m : mols) {
                float s = (m.centroid - chordMid).dot(dir);
                if (s < -halfL * 0.35f) ++beforeCount;
                else if (s > halfL * 0.35f) ++afterCount;
            }
            for (const TextCaption* tc : chemicalCaptions) {
                if (tc->ownerKind == CaptionOwnerKind::ArrowAbove || tc->ownerKind == CaptionOwnerKind::ArrowBelow) continue;
                Rect2D cb = estimateCaptionWorldBounds(*tc);
                float s = (cb.center() - chordMid).dot(dir);
                if (s < -halfL * 0.5f) ++beforeCount;
                else if (s > halfL * 0.5f) ++afterCount;
            }

            float score = ac.kindBonus + std::min(ac.length, 160.0f) * 0.5f;
            if (beforeCount > 0 && afterCount > 0) score += 120.0f;
            else if (beforeCount > 0 || afterCount > 0) score += 30.0f;
            return score;
        };

        const ArrowCandidate* best = &arrowCands[0];
        float bestScore = scoreArrow(*best);
        for (size_t i = 1; i < arrowCands.size(); ++i) {
            float sc = scoreArrow(arrowCands[i]);
            if (sc > bestScore) {
                best = &arrowCands[i];
                bestScore = sc;
            }
        }
        res.foundArrow = true;
        res.primaryArrowId = best->id;
        res.arrowFromPenCurve = best->fromPenCurve;
        res.arrowSourceKind = best->fromPenCurve ? ReactionArrowSourceKind::PenCurve
                            : (best->fromTextCaption ? ReactionArrowSourceKind::TextCaption
                                                     : ReactionArrowSourceKind::ReactionArrow);
        res.arrowTailPt = best->tail;
        res.arrowHeadPt = best->head;
        res.arrowDirUnit = (best->head - best->tail).normalized();
    } else {
        // Translation-invariant arrowless fallback:
        // First pre-merge adjacent opposite-charge ion pairs (e.g. Na+ + Cl- -> ClNa) so a drawn salt
        // is NOT split across the arrowless median X line into Reactant vs Product!
        const float preMergeGap = std::max(32.0f, bondLengthPt * 2.8f);
        bool preMerged = true;
        while (preMerged) {
            preMerged = false;
            float bestGap = preMergeGap;
            size_t bi = 0, bj = 0;
            for (size_t i = 0; i < mols.size(); ++i) {
                if (mols[i].consumed || mols[i].netCharge == 0) continue;
                for (size_t j = i + 1; j < mols.size(); ++j) {
                    if (mols[j].consumed || mols[j].netCharge == 0) continue;
                    if (mols[i].netCharge * mols[j].netCharge >= 0) continue;
                    float gap = rectGapDistance(mols[i].bbox, mols[j].bbox);
                    if (gap <= bestGap && !hasPlusCaptionBetween(mols[i].bbox, mols[j].bbox, plusPositions)) {
                        bestGap = gap; bi = i; bj = j; preMerged = true;
                    }
                }
            }
            if (preMerged) {
                auto& dst = mols[bi];
                const auto& src = mols[bj];
                float w1 = float(dst.atomIds.size()), w2 = float(src.atomIds.size());
                dst.centroid = (dst.centroid * w1 + src.centroid * w2) / std::max(1.0f, w1 + w2);
                dst.atomIds.insert(dst.atomIds.end(), src.atomIds.begin(), src.atomIds.end());
                dst.bbox.include({src.bbox.minX, src.bbox.minY});
                dst.bbox.include({src.bbox.maxX, src.bbox.maxY});
                dst.netCharge += src.netCharge;
                mols[bj].consumed = true;
            }
        }

        // - Single species (molecule or caption): ALWAYS classified as Reactant (never flips across x = 0!)
        // - >= 2 species: median X across BOTH active molecules and non-label chemical captions
        res.foundArrow = false;
        res.arrowSourceKind = ReactionArrowSourceKind::None;
        res.arrowDirUnit = {1.0f, 0.0f};
        std::vector<float> xs;
        float sumY = 0.0f;
        for (const auto& m : mols) {
            if (m.consumed) continue;
            xs.push_back(m.centroid.x);
            sumY += m.centroid.y;
        }
        for (const TextCaption* tc : chemicalCaptions) {
            if (isCompoundIndexCaption(tc->text)) continue;
            Vec2 c = estimateCaptionWorldBounds(*tc).center();
            xs.push_back(c.x);
            sumY += c.y;
        }
        if (xs.size() >= 2) {
            std::sort(xs.begin(), xs.end());
            float midX = 0.5f * (xs[xs.size() / 2 - 1] + xs[xs.size() / 2]);
            float avgY = sumY / float(xs.size());
            res.arrowTailPt = {midX - 10.0f, avgY};
            res.arrowHeadPt = {midX + 10.0f, avgY};
            arrowlessSplitValid = true;
        }
    }

    const Vec2 u = res.arrowDirUnit.normalized();
    const Vec2 v = {-u.y, u.x};
    const Vec2 chordMid = (res.arrowTailPt + res.arrowHeadPt) * 0.5f;
    const float arrowLen = std::max(1.0f, distance(res.arrowTailPt, res.arrowHeadPt));
    const float halfL = arrowLen * 0.5f;

    auto classifyZone = [&](Vec2 center, Rect2D bbox, bool isCaption, CaptionOwnerKind ownerKind, uint32_t ownerId) -> DetectedReactionRole {
        if (res.foundArrow && res.arrowSourceKind == ReactionArrowSourceKind::ReactionArrow && ownerId == res.primaryArrowId) {
            if (ownerKind == CaptionOwnerKind::ArrowAbove) return DetectedReactionRole::ConditionAbove;
            if (ownerKind == CaptionOwnerKind::ArrowBelow) return DetectedReactionRole::ConditionBelow;
        }
        if (!res.foundArrow) {
            if (!arrowlessSplitValid) return DetectedReactionRole::Reactant;
            float s = (center - chordMid).dot(u);
            return (s > 0.0f) ? DetectedReactionRole::Product : DetectedReactionRole::Reactant;
        }

        float s = (center - chordMid).dot(u);
        float t = (center - chordMid).dot(v);
        float sPad = isCaption ? std::min(16.0f, halfL * 0.25f) : std::min(8.0f, halfL * 0.10f);
        float condBand = halfL + sPad;
        float maxCondPerp = std::max(95.0f, arrowLen * 1.4f);

        if (s >= -condBand && s <= +condBand && std::abs(t) <= maxCondPerp) {
            bool isAbove = (u.x >= 0.0f) ? (t <= 0.0f) : (t >= 0.0f);
            if (std::abs(u.x) < 0.35f) {
                isAbove = (t <= 0.0f);
            }
            if (isCaption) {
                return isAbove ? DetectedReactionRole::ConditionAbove : DetectedReactionRole::ConditionBelow;
            }
            float minTransverse = std::min(bbox.width(), bbox.height()) * 0.25f;
            if (std::abs(t) >= std::max(10.0f, minTransverse)) {
                return isAbove ? DetectedReactionRole::ConditionAbove : DetectedReactionRole::ConditionBelow;
            }
        }
        return (s > 0.0f) ? DetectedReactionRole::Product : DetectedReactionRole::Reactant;
    };

    // 4. Attach nearby compound index captions ("4", "5", "6", "7", "1a", "SM") to their molecules
    std::unordered_set<uint32_t> consumedCaptions;
    for (const TextCaption* tc : chemicalCaptions) {
        if (tc->ownerKind == CaptionOwnerKind::ArrowAbove || tc->ownerKind == CaptionOwnerKind::ArrowBelow) continue;
        if (!isCompoundIndexCaption(tc->text)) continue;
        Rect2D cb = estimateCaptionWorldBounds(*tc);
        Vec2 cc = cb.center();

        int bestMolIdx = -1;
        float bestDist = 1e9f;
        for (size_t mi = 0; mi < mols.size(); ++mi) {
            const Rect2D& mb = mols[mi].bbox;
            bool horizNear = (cc.x >= mb.minX - 14.0f && cc.x <= mb.maxX + 14.0f);
            bool belowNear = (cb.minY >= mb.minY - 6.0f && cb.minY <= mb.maxY + std::max(26.0f, bondLengthPt * 2.2f));
            if (horizNear && belowNear) {
                float d = distance(cc, {mb.center().x, mb.maxY});
                if (d < bestDist) {
                    bestDist = d;
                    bestMolIdx = int(mi);
                }
            }
        }
        if (bestMolIdx >= 0) {
            if (mols[size_t(bestMolIdx)].label.empty()) {
                mols[size_t(bestMolIdx)].label = trimStr(stripChemMarkup(tc->text));
            }
            consumedCaptions.insert(tc->id);
        }
    }

    // 5. Classify molecule roles FIRST, then merge adjacent opposite-charge ion pairs ONLY within the SAME role
    //    (prevents merging an ion above the arrow shaft with one below it, and respects distinct compound labels!)
    std::vector<DetectedReactionRole> molRoles(mols.size(), DetectedReactionRole::Reactant);
    for (size_t i = 0; i < mols.size(); ++i) {
        molRoles[i] = classifyZone(mols[i].centroid, mols[i].bbox, false, CaptionOwnerKind::None, 0);
    }

    const float maxIonGapPt = std::max(32.0f, bondLengthPt * 2.8f);
    bool mergedAny = true;
    while (mergedAny) {
        mergedAny = false;
        float bestGap = maxIonGapPt;
        size_t bestI = 0, bestJ = 0;
        for (size_t i = 0; i < mols.size(); ++i) {
            if (mols[i].consumed || mols[i].netCharge == 0) continue;
            for (size_t j = i + 1; j < mols.size(); ++j) {
                if (mols[j].consumed || mols[j].netCharge == 0) continue;
                if (mols[i].netCharge * mols[j].netCharge >= 0) continue;
                if (molRoles[i] != molRoles[j]) continue;
                if (!mols[i].label.empty() && !mols[j].label.empty() && mols[i].label != mols[j].label) continue;
                float gap = rectGapDistance(mols[i].bbox, mols[j].bbox);
                if (gap <= bestGap && !hasPlusCaptionBetween(mols[i].bbox, mols[j].bbox, plusPositions)) {
                    bestGap = gap;
                    bestI = i;
                    bestJ = j;
                    mergedAny = true;
                }
            }
        }
        if (mergedAny) {
            auto& dst = mols[bestI];
            const auto& src = mols[bestJ];
            float w1 = float(dst.atomIds.size());
            float w2 = float(src.atomIds.size());
            dst.centroid = (dst.centroid * w1 + src.centroid * w2) / std::max(1.0f, w1 + w2);
            dst.atomIds.insert(dst.atomIds.end(), src.atomIds.begin(), src.atomIds.end());
            dst.bbox.include({src.bbox.minX, src.bbox.minY});
            dst.bbox.include({src.bbox.maxX, src.bbox.maxY});
            dst.netCharge += src.netCharge;
            if (dst.label.empty() && !src.label.empty()) dst.label = src.label;
            mols[bestJ].consumed = true;
        }
    }

    // Re-check any still-unconsumed compound labels & product yield/conversion annotations (e.g. "(60%)", "7 (60%)", "60% conv.")
    auto parseStandaloneProductPctCaption = [](const std::string& rawTxt,
                                               std::string& outCompLabel,
                                               double& outPctVal,
                                               bool& outIsConversion) -> bool {
        outIsConversion = false;
        std::string plain = trimStr(stripChemMarkup(rawTxt));
        if (plain.empty() || plain.find('%') == std::string::npos) return false;
        auto tryPurePct = [&](std::string s) -> bool {
            s = trimStr(s);
            if (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
                s = trimStr(s.substr(1, s.size() - 2));
            }
            size_t pctPos = s.find('%');
            if (pctPos == std::string::npos) return false;
            std::string numPart = trimStr(s.substr(0, pctPos));
            std::string tailPart = toLowerAscii(trimStr(s.substr(pctPos + 1)));
            if (tailPart == "conv" || tailPart == "conv." || tailPart == "conversion") {
                auto v = parsePercentValue(numPart, false, false);
                if (!v) return false;
                outPctVal = *v;
                outIsConversion = true;
                return true;
            }
            if (!tailPart.empty() && tailPart != "yield" && tailPart != "isolated") {
                return false;
            }
            auto v = parsePercentValue(numPart, true, true);
            if (!v) return false;
            outPctVal = *v;
            outIsConversion = false;
            return true;
        };
        if (tryPurePct(plain)) {
            outCompLabel.clear();
            return true;
        }
        size_t lp = plain.find('(');
        size_t comma = plain.find(',');
        size_t splitAt = (lp != std::string::npos) ? lp : comma;
        if (splitAt != std::string::npos && splitAt > 0) {
            std::string prefix = trimStr(plain.substr(0, splitAt));
            std::string suffix = trimStr(plain.substr(splitAt + (splitAt == comma ? 1 : 0)));
            if (isCompoundIndexCaption(prefix) && tryPurePct(suffix)) {
                outCompLabel = prefix;
                return true;
            }
        }
        return false;
    };

    for (const TextCaption* tc : chemicalCaptions) {
        if (consumedCaptions.count(tc->id)) continue;
        if (tc->ownerKind == CaptionOwnerKind::ArrowAbove || tc->ownerKind == CaptionOwnerKind::ArrowBelow) continue;
        const bool isCompLbl = isCompoundIndexCaption(tc->text);
        std::string pctLabel;
        double pctVal = 0.0;
        bool isConv = false;
        const bool isProdPct = !isCompLbl && parseStandaloneProductPctCaption(tc->text, pctLabel, pctVal, isConv);
        if (!isCompLbl && !isProdPct) continue;
        Rect2D cb = estimateCaptionWorldBounds(*tc);
        Vec2 cc = cb.center();
        for (size_t mi = 0; mi < mols.size(); ++mi) {
            auto& m = mols[mi];
            if (m.consumed) continue;
            if (isProdPct && molRoles[mi] != DetectedReactionRole::Product) continue;
            bool horizNear = (cc.x >= m.bbox.minX - 18.0f && cc.x <= m.bbox.maxX + 18.0f);
            bool belowNear = (cb.minY >= m.bbox.minY - 6.0f && cb.minY <= m.bbox.maxY + std::max(32.0f, bondLengthPt * 2.6f));
            if (horizNear && belowNear) {
                if (isCompLbl) {
                    if (m.label.empty()) m.label = trimStr(stripChemMarkup(tc->text));
                } else {
                    if (isConv) m.hintedCompletionPercent = pctVal;
                    else m.hintedYieldPercent = pctVal;
                    if (m.label.empty() && !pctLabel.empty()) m.label = pctLabel;
                }
                consumedCaptions.insert(tc->id);
                break;
            }
        }
    }

    // 6. Populate Reactants, Conditions (Above / Below), and Products
    std::vector<DetectedReactionSpecies> tailReactants;
    std::vector<DetectedReactionSpecies> condAbove;
    std::vector<DetectedReactionSpecies> condBelow;
    std::vector<DetectedReactionSpecies> headProducts;

    Rect2D allBounds{1e9f, 1e9f, -1e9f, -1e9f};
    auto includeRect = [&](const Rect2D& r) {
        if (r.minX <= r.maxX && r.minY <= r.maxY) {
            allBounds.include({r.minX, r.minY});
            allBounds.include({r.maxX, r.maxY});
        }
    };
    if (res.foundArrow) {
        allBounds.include(res.arrowTailPt);
        allBounds.include(res.arrowHeadPt);
    }

    for (size_t mi = 0; mi < mols.size(); ++mi) {
        const auto& m = mols[mi];
        if (m.consumed) continue;
        includeRect(m.bbox);
        std::unordered_set<uint32_t> aset(m.atomIds.begin(), m.atomIds.end());
        FormulaStats fs = graph.computeFormulaAndWeight(aset);
        if (fs.atomCount == 0 || fs.hillFormula.empty()) continue;

        DetectedReactionSpecies sp;
        sp.role = molRoles[mi];
        sp.source = DetectedSpeciesSource::DrawnStructure;
        sp.rawText = m.label.empty() ? fs.hillFormula : m.label;
        sp.label = m.label;
        sp.hillFormula = fs.hillFormula;
        sp.mw = fs.molecularWeight;
        sp.hintedYieldPercent = m.hintedYieldPercent;
        sp.hintedCompletionPercent = m.hintedCompletionPercent;
        sp.centroid = m.centroid;
        sp.bbox = m.bbox;
        sp.atomIds = m.atomIds;
        sp.includeInTable = true;

        if (sp.role == DetectedReactionRole::Product) headProducts.push_back(std::move(sp));
        else if (sp.role == DetectedReactionRole::ConditionAbove) condAbove.push_back(std::move(sp));
        else if (sp.role == DetectedReactionRole::ConditionBelow) condBelow.push_back(std::move(sp));
        else tailReactants.push_back(std::move(sp));
    }

    for (const TextCaption* tc : chemicalCaptions) {
        if (consumedCaptions.count(tc->id)) continue;
        Rect2D cb = estimateCaptionWorldBounds(*tc);
        includeRect(cb);
        DetectedReactionRole role = classifyZone(cb.center(), cb, true, tc->ownerKind, tc->ownerId);
        const bool isCondZone = (role == DetectedReactionRole::ConditionAbove || role == DetectedReactionRole::ConditionBelow);
        auto tokens = splitConditionTokens(tc->text);
        int tokIdx = 0;
        for (const auto& tok : tokens) {
            if (isPureNonChemicalConditionToken(tok, isCondZone)) continue;
            Vec2 tokPos = cb.center() + u * (float(tokIdx++) * 0.5f);
            DetectedReactionSpecies sp = resolveTextSpeciesToken(tok, role, tokPos, cb);
            if (sp.rawText.empty() || isPureNonChemicalConditionToken(sp.rawText, isCondZone)) continue;

            if (role == DetectedReactionRole::Product) headProducts.push_back(std::move(sp));
            else if (role == DetectedReactionRole::ConditionAbove) condAbove.push_back(std::move(sp));
            else if (role == DetectedReactionRole::ConditionBelow) condBelow.push_back(std::move(sp));
            else tailReactants.push_back(std::move(sp));
        }
    }

    // 7. Strict weak ordering (100% transitive!) using precomputed 1D clusters along primary axis
    //    Break ties along arrow-direction projection `s` (NOT world X!) so leftward arrows preserve inline token order!
    auto sortWithStrictClusters = [&](std::vector<DetectedReactionSpecies>& list, bool conditionMode) {
        if (list.size() <= 1) return;
        struct SortItem {
            DetectedReactionSpecies sp;
            float primary = 0.0f;
            float secondary = 0.0f;
            float arrowProj = 0.0f;
            size_t origIdx = 0;
            int cluster = 0;
        };
        std::vector<SortItem> items;
        items.reserve(list.size());
        for (size_t idx = 0; idx < list.size(); ++idx) {
            auto& sp = list[idx];
            float s = (sp.centroid - chordMid).dot(u);
            SortItem it;
            it.sp = std::move(sp);
            it.arrowProj = s;
            it.origIdx = idx;
            if (conditionMode) {
                it.primary = it.sp.centroid.y;
                it.secondary = s;
            } else {
                it.primary = s;
                it.secondary = it.sp.centroid.y;
            }
            items.push_back(std::move(it));
        }
        // Step 1: exact strict sort on primary axis
        std::sort(items.begin(), items.end(), [](const SortItem& a, const SortItem& b) {
            if (a.primary != b.primary) return a.primary < b.primary;
            return a.origIdx < b.origIdx;
        });
        // Step 2: assign fixed monotonic cluster IDs (single-linkage band tolerance)
        const float clusterTol = conditionMode ? 8.0f : 12.0f;
        int curCluster = 0;
        float clusterAnchor = items[0].primary;
        items[0].cluster = 0;
        for (size_t i = 1; i < items.size(); ++i) {
            if (items[i].primary - clusterAnchor > clusterTol) {
                ++curCluster;
                clusterAnchor = items[i].primary;
            }
            items[i].cluster = curCluster;
        }
        // Step 3: strict lexicographic tuple sort (100% transitive, arrow-direction consistent!)
        std::sort(items.begin(), items.end(), [](const SortItem& a, const SortItem& b) {
            if (a.cluster != b.cluster) return a.cluster < b.cluster;
            if (a.secondary != b.secondary) return a.secondary < b.secondary;
            if (a.arrowProj != b.arrowProj) return a.arrowProj < b.arrowProj;
            return a.origIdx < b.origIdx;
        });
        list.clear();
        list.reserve(items.size());
        for (auto& it : items) list.push_back(std::move(it.sp));
    };

    sortWithStrictClusters(tailReactants, false);
    sortWithStrictClusters(condAbove, true);
    sortWithStrictClusters(condBelow, true);
    sortWithStrictClusters(headProducts, false);

    // Requirement 2: Arrow conditions (above then below) are placed uniformly on the Reactants side!
    res.reactants.reserve(tailReactants.size() + condAbove.size() + condBelow.size());
    for (auto& sp : tailReactants) res.reactants.push_back(std::move(sp));
    for (auto& sp : condAbove) res.reactants.push_back(std::move(sp));
    for (auto& sp : condBelow) res.reactants.push_back(std::move(sp));
    res.products = std::move(headProducts);

    if (allBounds.minX <= allBounds.maxX) {
        res.reactionBounds = allBounds;
    }
    return res;
}

} // namespace

ReactionDetectionResult analyzeReactionInRect(const ChemGraph& graph,
                                              const Rect2D& marqueeRectPt,
                                              float bondLengthPt) {
    Rect2D normRect{
        std::min(marqueeRectPt.minX, marqueeRectPt.maxX),
        std::min(marqueeRectPt.minY, marqueeRectPt.maxY),
        std::max(marqueeRectPt.minX, marqueeRectPt.maxX),
        std::max(marqueeRectPt.minY, marqueeRectPt.maxY)
    };

    auto allComps = graph.allConnectedComponents();
    std::vector<MoleculeComponent> compsInRect;
    for (const auto& c : allComps) {
        bool hit = false;
        for (uint32_t aid : c.atomIds) {
            if (const Atom* a = graph.findAtom(aid)) {
                if (normRect.contains(a->pos)) { hit = true; break; }
            }
        }
        if (hit) compsInRect.push_back(c);
    }

    std::vector<const ReactionArrow*> arrowsInRect;
    std::unordered_set<uint32_t> arrowIdsInRect;
    for (const auto& ar : graph.arrows()) {
        if (estimateArrowBounds(ar).intersects(normRect)) {
            arrowsInRect.push_back(&ar);
            arrowIdsInRect.insert(ar.id);
        }
    }

    std::vector<const PenCurve*> curvesInRect;
    for (const auto& cv : graph.curves()) {
        if (cv.anchors.size() < 2) continue;
        Rect2D r{cv.anchors[0].x, cv.anchors[0].y, cv.anchors[0].x, cv.anchors[0].y};
        for (const Vec2& p : cv.anchors) r.include(p);
        if (r.intersects(normRect)) curvesInRect.push_back(&cv);
    }

    std::vector<const TextCaption*> captionsInRect;
    for (const auto& tc : graph.captions()) {
        bool ownedByIncludedArrow = (tc.ownerKind == CaptionOwnerKind::ArrowAbove ||
                                     tc.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                                    arrowIdsInRect.count(tc.ownerId) > 0;
        if (ownedByIncludedArrow || estimateCaptionWorldBounds(tc).intersects(normRect)) {
            captionsInRect.push_back(&tc);
        }
    }

    return analyzeReactionCore(graph, compsInRect, arrowsInRect, curvesInRect, captionsInRect, bondLengthPt);
}

ReactionDetectionResult analyzeReactionFromSelection(const ChemGraph& graph,
                                                     const GraphSelectionSet& sel,
                                                     float bondLengthPt) {
    if (sel.empty()) {
        Rect2D full = graph.computeBounds().expanded(24.0f);
        return analyzeReactionInRect(graph, full, bondLengthPt);
    }

    // Expand bond selection to include their incident atoms!
    std::unordered_set<uint32_t> effectiveAtoms = sel.atoms;
    for (uint32_t bid : sel.bonds) {
        if (const Bond* b = graph.findBond(bid)) {
            effectiveAtoms.insert(b->atomA);
            effectiveAtoms.insert(b->atomB);
        }
    }

    // Check if the user selected ONLY arrow object(s) (ReactionArrow, arrow PenCurve, or Unicode arrow TextCaption)
    // with no drawn atoms/bonds and no non-arrow chemical captions -> collect nearby species around ONLY the selected arrow(s)!
    std::vector<const ReactionArrow*> selArrowsOnly;
    std::unordered_set<uint32_t> selArrowIdsOnly;
    for (uint32_t aid : sel.arrows) {
        if (const ReactionArrow* ar = graph.findArrow(aid)) {
            selArrowsOnly.push_back(ar);
            selArrowIdsOnly.insert(aid);
        }
    }
    std::vector<const PenCurve*> selCurveArrowsOnly;
    for (uint32_t cid : sel.curves) {
        if (const PenCurve* cv = graph.findCurve(cid)) {
            if (!cv->closed && cv->anchors.size() >= 2 &&
                (cv->startTip != ArrowTipStyle::None || cv->endTip != ArrowTipStyle::None)) {
                selCurveArrowsOnly.push_back(cv);
            }
        }
    }
    std::vector<const TextCaption*> selCapArrowsOnly;
    bool hasNonArrowCaptionSelected = false;
    for (uint32_t tid : sel.captions) {
        if (const TextCaption* tc = graph.findCaption(tid)) {
            Vec2 dummyDir{};
            if (tryParseUnicodeArrowCaption(tc->text, dummyDir)) {
                selCapArrowsOnly.push_back(tc);
            } else {
                hasNonArrowCaptionSelected = true;
            }
        }
    }

    if (effectiveAtoms.empty() && !hasNonArrowCaptionSelected &&
        (!selArrowsOnly.empty() || !selCurveArrowsOnly.empty() || !selCapArrowsOnly.empty())) {
        Rect2D ab{1e9f, 1e9f, -1e9f, -1e9f};
        for (const ReactionArrow* ar : selArrowsOnly) {
            Rect2D rb = estimateArrowBounds(*ar);
            ab.include({rb.minX, rb.minY});
            ab.include({rb.maxX, rb.maxY});
        }
        for (const PenCurve* cv : selCurveArrowsOnly) {
            for (const Vec2& p : cv->anchors) ab.include(p);
        }
        for (const TextCaption* tc : selCapArrowsOnly) {
            Rect2D rb = estimateCaptionWorldBounds(*tc);
            ab.include({rb.minX, rb.minY});
            ab.include({rb.maxX, rb.maxY});
        }
        if (ab.minX <= ab.maxX) {
            const float w = std::max(40.0f, ab.width());
            const float h = std::max(40.0f, ab.height());
            const bool mostlyHoriz = (ab.width() >= ab.height());
            Rect2D rxnBox = mostlyHoriz
                ? Rect2D{ab.minX - std::max(140.0f, w * 2.8f), ab.minY - std::max(55.0f, w * 0.75f),
                         ab.maxX + std::max(140.0f, w * 2.8f), ab.maxY + std::max(55.0f, w * 0.75f)}
                : Rect2D{ab.minX - std::max(55.0f, h * 0.75f), ab.minY - std::max(140.0f, h * 2.8f),
                         ab.maxX + std::max(55.0f, h * 0.75f), ab.maxY + std::max(140.0f, h * 2.8f)};

            auto allComps = graph.allConnectedComponents();
            std::vector<MoleculeComponent> nearComps;
            for (const auto& c : allComps) {
                for (uint32_t aid : c.atomIds) {
                    if (const Atom* a = graph.findAtom(aid)) {
                        if (rxnBox.contains(a->pos)) { nearComps.push_back(c); break; }
                    }
                }
            }
            std::vector<const TextCaption*> nearCaps = selCapArrowsOnly;
            std::unordered_set<uint32_t> addedCapIds;
            for (const TextCaption* tc : selCapArrowsOnly) addedCapIds.insert(tc->id);
            for (const auto& tc : graph.captions()) {
                if (addedCapIds.count(tc.id)) continue;
                Vec2 dummyDir{};
                if (tryParseUnicodeArrowCaption(tc.text, dummyDir)) continue; // Do NOT pull in unselected arrows!
                bool ownedBySelArrow = (tc.ownerKind == CaptionOwnerKind::ArrowAbove ||
                                        tc.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                                       selArrowIdsOnly.count(tc.ownerId) > 0;
                if (ownedBySelArrow || estimateCaptionWorldBounds(tc).intersects(rxnBox)) {
                    nearCaps.push_back(&tc);
                }
            }
            // Pass ONLY the user-selected arrow(s) so an adjacent row's longer arrow can NEVER hijack the selection!
            return analyzeReactionCore(graph, nearComps, selArrowsOnly, selCurveArrowsOnly, nearCaps, bondLengthPt);
        }
    }

    auto allComps = graph.allConnectedComponents();
    std::vector<MoleculeComponent> selComps;
    for (const auto& c : allComps) {
        for (uint32_t aid : c.atomIds) {
            if (effectiveAtoms.count(aid)) {
                selComps.push_back(c);
                break;
            }
        }
    }

    std::vector<const ReactionArrow*> selArrows;
    std::unordered_set<uint32_t> selArrowIds;
    for (uint32_t aid : sel.arrows) {
        if (const ReactionArrow* ar = graph.findArrow(aid)) {
            selArrows.push_back(ar);
            selArrowIds.insert(aid);
        }
    }

    std::vector<const PenCurve*> selCurves;
    for (uint32_t cid : sel.curves) {
        if (const PenCurve* cv = graph.findCurve(cid)) selCurves.push_back(cv);
    }

    std::vector<const TextCaption*> selCaptions;
    for (const auto& tc : graph.captions()) {
        bool ownedBySelArrow = (tc.ownerKind == CaptionOwnerKind::ArrowAbove ||
                                tc.ownerKind == CaptionOwnerKind::ArrowBelow) &&
                               selArrowIds.count(tc.ownerId) > 0;
        if (sel.captions.count(tc.id) || ownedBySelArrow) {
            selCaptions.push_back(&tc);
        }
    }

    return analyzeReactionCore(graph, selComps, selArrows, selCurves, selCaptions, bondLengthPt);
}

StoichiometryTableAnnotation buildStoichiometryTableFromDetection(const ReactionDetectionResult& det,
                                                                  const StyleSheet& style) {
    StoichiometryTableAnnotation tbl;
    tbl.fontFamily = "Arial";
    tbl.fontSizePt = 8.5f;
    tbl.borderWidthPt = std::clamp(style.lineWidthPt, 0.55f, 0.90f);
    tbl.borderColor = style.defaultInkColor;
    tbl.textColor = style.defaultInkColor;
    tbl.sourceArrowId = det.foundArrow ? det.primaryArrowId : 0;
    tbl.sourceArrowKind = det.foundArrow ? det.arrowSourceKind : ReactionArrowSourceKind::None;

    bool hasLimiting = false;
    for (const auto& sp : det.reactants) {
        if (!sp.includeInTable) continue;
        StoichiometryReactant r;
        r.label = sp.label;
        r.formula = sp.hillFormula;
        r.resolvedFullName = sp.resolvedFullName;
        r.fromCondition = (sp.role == DetectedReactionRole::ConditionAbove || sp.role == DetectedReactionRole::ConditionBelow);
        r.fromAbbreviation = (sp.source == DetectedSpeciesSource::ReagentAbbreviation ||
                              sp.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        r.wasAmbiguous = (sp.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        r.unresolved = (sp.source == DetectedSpeciesSource::UnresolvedText && sp.hillFormula.empty() && sp.mw <= 0.0);
        if (r.fromAbbreviation || r.unresolved) r.sourceAbbrev = sp.rawText;
        r.sourceAtomIds = sp.atomIds;
        r.mw = sp.mw;
        r.weightPercent = sp.hintedWeightPercent;
        r.molarityM = sp.hintedMolarityM;
        if (sp.acceptedDensityGPerMl && std::isfinite(*sp.acceptedDensityGPerMl) && *sp.acceptedDensityGPerMl > 0.0) {
            r.densityGPerMl = *sp.acceptedDensityGPerMl;
            r.acceptedReferenceDensityGPerMl = *sp.acceptedDensityGPerMl;
        }

        if (!hasLimiting && !r.fromCondition) {
            r.isLimiting = true;
            r.equivalents = sp.hintedEquivalents.value_or(1.0);
            r.showEquivalents = (std::abs(r.equivalents - 1.0) > 1e-4);
            hasLimiting = true;
        } else {
            r.isLimiting = false;
            r.equivalents = sp.hintedEquivalents.value_or(1.0);
            r.showEquivalents = true;
        }
        tbl.reactants.push_back(std::move(r));
    }
    ensureSingleLimitingReactant(tbl);

    for (const auto& sp : det.products) {
        if (!sp.includeInTable) continue;
        StoichiometryProduct p;
        p.label = sp.label;
        p.formula = sp.hillFormula;
        p.resolvedFullName = sp.resolvedFullName;
        p.fromAbbreviation = (sp.source == DetectedSpeciesSource::ReagentAbbreviation ||
                              sp.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        p.wasAmbiguous = (sp.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        p.unresolved = (sp.source == DetectedSpeciesSource::UnresolvedText && sp.hillFormula.empty() && sp.mw <= 0.0);
        if (p.fromAbbreviation || p.unresolved) p.sourceAbbrev = sp.rawText;
        p.sourceAtomIds = sp.atomIds;
        p.mw = sp.mw;
        p.equivalents = sp.hintedEquivalents.value_or(1.0);
        p.showEquivalents = (std::abs(p.equivalents - 1.0) > 1e-4);
        if (sp.hintedCompletionPercent && std::isfinite(*sp.hintedCompletionPercent) &&
            *sp.hintedCompletionPercent >= kMinPercentDomain && *sp.hintedCompletionPercent <= 100.0) {
            p.completionPercent = *sp.hintedCompletionPercent;
        }
        if (sp.hintedPurityPercent && std::isfinite(*sp.hintedPurityPercent) &&
            *sp.hintedPurityPercent >= kMinPercentDomain && *sp.hintedPurityPercent <= 100.0) {
            p.purityPercent = *sp.hintedPurityPercent;
        }
        if (sp.hintedYieldPercent && std::isfinite(*sp.hintedYieldPercent) && *sp.hintedYieldPercent >= 0.0) {
            p.yieldPercent = *sp.hintedYieldPercent;
            p.yieldSource = ProductYieldSource::TargetYield;
        }
        tbl.products.push_back(std::move(p));
    }

    Vec2 anchorTopLeft{40.0f, 120.0f};
    if (det.reactionBounds.minX <= det.reactionBounds.maxX) {
        autoSizeStoichiometryTableRect(tbl, {0.0f, 0.0f}, tbl.fontFamily);
        float rxMidX = det.reactionBounds.center().x;
        anchorTopLeft.x = std::max(12.0f, rxMidX - tbl.rect.width() * 0.5f);
        anchorTopLeft.y = det.reactionBounds.maxY + 26.0f;
    }
    autoSizeStoichiometryTableRect(tbl, anchorTopLeft, tbl.fontFamily);
    return tbl;
}

// ============================================================================
// 4. Reactive Global Stoichiometry Calculator Engine
// ============================================================================
namespace {

bool tryCommitBasisFromReactantMoles(StoichiometryTableAnnotation& table,
                                     StoichiometryReactant& r,
                                     double solvedMoles,
                                     bool setAnchorAsMolesIfNonLimiting) {
    if (!std::isfinite(solvedMoles) || solvedMoles <= 0.0) return false;
    const double eq = (r.equivalents >= kMinInternalEquiv && std::isfinite(r.equivalents)) ? r.equivalents : 1.0;
    const double newBasis = solvedMoles / eq;
    if (!std::isfinite(newBasis) || newBasis <= 0.0) return false;

    int limIdx = findLimitingIndex(table);
    double limEq = 1.0;
    if (limIdx >= 0 && table.reactants[size_t(limIdx)].equivalents >= kMinInternalEquiv &&
        std::isfinite(table.reactants[size_t(limIdx)].equivalents)) {
        limEq = table.reactants[size_t(limIdx)].equivalents;
    }
    const double limMoles = newBasis * limEq;
    if (!std::isfinite(limMoles) || limMoles <= 0.0) return false; // Prevent +inf anchor overflow!

    table.limitingBasisMoles = newBasis;
    if (!r.isLimiting && setAnchorAsMolesIfNonLimiting) {
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMoles;
        table.anchorQuantityValue = limMoles;
    }
    return true;
}

void tryResolvePendingNonLimitingEntry(StoichiometryTableAnnotation& table, StoichiometryReactant& r) {
    if (r.isLimiting || !r.unscaledEntryValue) return;
    if (auto m = solveMolesFromReactantEntry(r, r.unscaledEntryKind, *r.unscaledEntryValue)) {
        if (tryCommitBasisFromReactantMoles(table, r, *m, true)) {
            r.unscaledEntryValue.reset();
        }
    }
}

} // namespace

void recalculateStoichiometryTable(StoichiometryTableAnnotation& table) {
    if (table.reactants.empty()) {
        table.limitingBasisMoles = 0.0;
        table.anchorQuantityValue.reset();
        for (auto& p : table.products) {
            if (p.equivalents < kMinInternalEquiv || !std::isfinite(p.equivalents)) p.equivalents = 1.0;
            recomputeSingleProduct(p, 0.0);
        }
        return;
    }

    ensureSingleLimitingReactant(table);
    double basis = findLimitingBasisMoles(table);
    table.limitingBasisMoles = (basis > 0.0 && std::isfinite(basis)) ? basis : 0.0;

    for (auto& r : table.reactants) {
        if (r.equivalents < kMinInternalEquiv || !std::isfinite(r.equivalents)) r.equivalents = 1.0;
        if (table.limitingBasisMoles > 0.0) {
            // Preserve a non-limiting row's pending underdetermined entry (e.g., 10 g on a 1 M solution lacking density)
            // until the user supplies the missing property or clears it!
            const bool keepPending = (!r.isLimiting && r.unscaledEntryValue.has_value() &&
                                      !solveMolesFromReactantEntry(r, r.unscaledEntryKind, *r.unscaledEntryValue).has_value());
            if (!keepPending) r.unscaledEntryValue.reset();
            double target = table.limitingBasisMoles * r.equivalents;
            recomputeSingleReactantFromMoles(r, std::isfinite(target) ? target : 0.0);
            if (keepPending && r.unscaledEntryValue) {
                switch (r.unscaledEntryKind) {
                    case StoichiometryBasisAnchor::SampleMass: r.sampleMassG = *r.unscaledEntryValue; break;
                    case StoichiometryBasisAnchor::ActiveMass: r.reactantMassG = *r.unscaledEntryValue; break;
                    case StoichiometryBasisAnchor::Volume:     r.volumeMl = *r.unscaledEntryValue; break;
                    case StoichiometryBasisAnchor::ActiveMoles: break;
                }
            }
        } else {
            recomputeUnscaledReactant(r);
        }
    }

    for (auto& p : table.products) {
        if (p.equivalents < kMinInternalEquiv || !std::isfinite(p.equivalents)) p.equivalents = 1.0;
        recomputeSingleProduct(p, table.limitingBasisMoles);
    }
}

void setStoichiometryLimitingReactant(StoichiometryTableAnnotation& table, size_t idx) {
    if (idx >= table.reactants.size()) return;
    // Clicking the already-limiting reactant (with eq == 1.0) is a no-op so its volume/mass anchor stays intact!
    if (table.reactants[idx].isLimiting && std::abs(table.reactants[idx].equivalents - 1.0) < 1e-12) {
        ensureSingleLimitingReactant(table);
        return;
    }

    const double oldEq = (table.reactants[idx].equivalents >= kMinInternalEquiv &&
                          std::isfinite(table.reactants[idx].equivalents))
        ? table.reactants[idx].equivalents : 1.0;

    for (size_t i = 0; i < table.reactants.size(); ++i) {
        table.reactants[i].isLimiting = (i == idx);
        if (i == idx) {
            table.reactants[i].equivalents = 1.0;
            table.reactants[i].showEquivalents = false;
        } else {
            double rebased = table.reactants[i].equivalents / oldEq;
            table.reactants[i].equivalents = (std::isfinite(rebased) && rebased >= kMinInternalEquiv)
                ? rebased : kMinInternalEquiv;
            table.reactants[i].showEquivalents = true;
        }
    }

    // Rebase ALL product stoichiometric equivalents atomically without clamping valid small ratios!
    for (auto& p : table.products) {
        double rebased = p.equivalents / oldEq;
        p.equivalents = (std::isfinite(rebased) && rebased >= kMinInternalEquiv) ? rebased : kMinInternalEquiv;
        p.showEquivalents = (std::abs(p.equivalents - 1.0) > 1e-4);
    }

    if (table.reactants[idx].reactantMoles && *table.reactants[idx].reactantMoles > 0.0 &&
        std::isfinite(*table.reactants[idx].reactantMoles)) {
        table.limitingBasisMoles = *table.reactants[idx].reactantMoles;
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMoles;
        table.anchorQuantityValue = table.limitingBasisMoles;
    } else if (table.limitingBasisMoles > 0.0) {
        double newBasis = table.limitingBasisMoles * oldEq;
        table.limitingBasisMoles = (std::isfinite(newBasis) && newBasis > 0.0) ? newBasis : 0.0;
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMoles;
        table.anchorQuantityValue = (table.limitingBasisMoles > 0.0)
            ? std::optional<double>(table.limitingBasisMoles) : std::nullopt;
    } else {
        // Unscaled table: transfer anchor only if the newly selected limiting reactant already holds an unscaled entry
        if (table.reactants[idx].unscaledEntryValue) {
            table.basisAnchor = table.reactants[idx].unscaledEntryKind;
            table.anchorQuantityValue = table.reactants[idx].unscaledEntryValue;
        } else {
            table.anchorQuantityValue.reset();
        }
    }
    recalculateStoichiometryTable(table);
}

void removeStoichiometryReactant(StoichiometryTableAnnotation& table, size_t idx) {
    if (idx >= table.reactants.size()) return;
    const bool wasLimiting = table.reactants[idx].isLimiting;
    table.reactants.erase(table.reactants.begin() + static_cast<std::ptrdiff_t>(idx));

    if (table.reactants.empty()) {
        clearAllScaledQuantities(table, false);
        table.anchorQuantityValue.reset();
        recalculateStoichiometryTable(table);
        return;
    }

    if (wasLimiting) {
        // Promote the first remaining reactant to limiting while rebasing ALL remaining coefficients cleanly!
        setStoichiometryLimitingReactant(table, 0);
    } else {
        recalculateStoichiometryTable(table);
    }
}

void removeStoichiometryProduct(StoichiometryTableAnnotation& table, size_t idx) {
    if (idx >= table.products.size()) return;
    table.products.erase(table.products.begin() + static_cast<std::ptrdiff_t>(idx));
    recalculateStoichiometryTable(table);
}

void editReactantFormula(StoichiometryTableAnnotation& table, size_t idx, std::string_view formulaOrAbbrev) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    const std::string prevFormula = r.formula;
    std::string trimmed = trimStr(formulaOrAbbrev);

    auto invalidateAcceptedRefDensityIfIdentityChanged = [&]() {
        if (r.formula != prevFormula && r.acceptedReferenceDensityGPerMl) {
            if (r.densityGPerMl && std::abs(*r.densityGPerMl - *r.acceptedReferenceDensityGPerMl) < 1e-6) {
                r.densityGPerMl.reset();
            }
            r.acceptedReferenceDensityGPerMl.reset();
        }
    };

    if (trimmed.empty()) {
        r.formula.clear();
        r.resolvedFullName.clear();
        r.sourceAbbrev.clear();
        r.mw = 0.0;
        r.fromAbbreviation = false;
        r.wasAmbiguous = false;
        r.unresolved = true;
        invalidateAcceptedRefDensityIfIdentityChanged();
        if (r.isLimiting) recomputeLimitingBasisFromAnchor(table);
        recalculateStoichiometryTable(table);
        return;
    }

    // Use the exact SAME unified case-aware resolver as reaction perception!
    DetectedReactionSpecies resolved = resolveTextSpeciesToken(trimmed, DetectedReactionRole::Reactant, {}, {});
    r.resolvedFullName.clear();
    r.sourceAbbrev.clear();
    r.fromAbbreviation = false;
    r.wasAmbiguous = false;

    if (resolved.source == DetectedSpeciesSource::ExplicitFormula ||
        resolved.source == DetectedSpeciesSource::IupacName) {
        r.formula = resolved.hillFormula;
        r.mw = resolved.mw;
        r.resolvedFullName = resolved.resolvedFullName;
        r.unresolved = false;
    } else if (resolved.source == DetectedSpeciesSource::ReagentAbbreviation ||
               resolved.source == DetectedSpeciesSource::AmbiguousAbbreviation) {
        r.formula = resolved.hillFormula;
        r.mw = resolved.mw;
        r.resolvedFullName = resolved.resolvedFullName;
        r.sourceAbbrev = resolved.rawText;
        r.fromAbbreviation = true;
        r.wasAmbiguous = (resolved.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        r.unresolved = false;
    } else {
        // Unrecognized manual text: NEVER retain stale MW or identity from the previous reagent!
        r.formula = trimmed;
        r.sourceAbbrev = trimmed;
        r.mw = 0.0;
        r.unresolved = true;
    }
    invalidateAcceptedRefDensityIfIdentityChanged();

    if (r.isLimiting) {
        recomputeLimitingBasisFromAnchor(table);
    } else {
        tryResolvePendingNonLimitingEntry(table, r);
    }
    recalculateStoichiometryTable(table);
}

void editReactantMW(StoichiometryTableAnnotation& table, size_t idx, double mw) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    r.mw = (std::isfinite(mw) && mw > 0.0) ? mw : 0.0;
    if (r.mw > 0.0) r.unresolved = false;
    if (r.isLimiting) {
        recomputeLimitingBasisFromAnchor(table);
    } else {
        tryResolvePendingNonLimitingEntry(table, r);
    }
    recalculateStoichiometryTable(table);
}

void editReactantEquivalents(StoichiometryTableAnnotation& table, size_t idx, double eq) {
    if (idx >= table.reactants.size() || !std::isfinite(eq) || eq < kMinEquivDomain) return;
    auto& r = table.reactants[idx];
    double oldEq = (r.equivalents >= kMinInternalEquiv && std::isfinite(r.equivalents)) ? r.equivalents : 1.0;
    r.equivalents = eq;
    r.showEquivalents = !r.isLimiting || (std::abs(eq - 1.0) > 1e-4);

    if (r.isLimiting) {
        if (table.anchorQuantityValue) {
            recomputeLimitingBasisFromAnchor(table);
        } else if (table.limitingBasisMoles > 0.0) {
            double limMoles = table.limitingBasisMoles * oldEq;
            if (std::isfinite(limMoles / eq) && (limMoles / eq) > 0.0) {
                table.limitingBasisMoles = limMoles / eq;
            }
        }
    }
    recalculateStoichiometryTable(table);
}

void editReactantSampleMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> grams) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!grams || !std::isfinite(*grams) || *grams <= 0.0) {
        if (r.isLimiting) {
            // Only erase reaction scale if SampleMass IS the active anchor (or no anchor is set);
            // clearing a derived gross mass on an ActiveMoles/Volume anchor keeps the valid scale!
            if (table.basisAnchor == StoichiometryBasisAnchor::SampleMass || !table.anchorQuantityValue.has_value()) {
                table.anchorQuantityValue.reset();
                r.unscaledEntryValue.reset();
                clearAllScaledQuantities(table, true);
            }
        } else {
            if (r.unscaledEntryKind == StoichiometryBasisAnchor::SampleMass) {
                r.unscaledEntryValue.reset();
            }
            if (table.limitingBasisMoles <= 0.0 && !r.unscaledEntryValue) {
                r.sampleMassG.reset();
                r.reactantMassG.reset();
                r.reactantMoles.reset();
                r.volumeMl.reset();
            }
        }
        recalculateStoichiometryTable(table);
        return;
    }

    r.unscaledEntryKind = StoichiometryBasisAnchor::SampleMass;
    r.unscaledEntryValue = *grams;
    if (r.isLimiting) {
        table.basisAnchor = StoichiometryBasisAnchor::SampleMass;
        table.anchorQuantityValue = *grams;
    }

    if (auto solved = solveMolesFromReactantEntry(r, StoichiometryBasisAnchor::SampleMass, *grams)) {
        if (tryCommitBasisFromReactantMoles(table, r, *solved, true)) {
            r.unscaledEntryValue.reset();
        }
    } else if (r.isLimiting) {
        // Underdetermined limiting entry: clear scaled amounts on other rows while preserving independent pending entries!
        r.unscaledEntryValue.reset();
        clearAllScaledQuantities(table, true);
        r.unscaledEntryKind = StoichiometryBasisAnchor::SampleMass;
        r.unscaledEntryValue = *grams;
        table.basisAnchor = StoichiometryBasisAnchor::SampleMass;
        table.anchorQuantityValue = *grams;
    }
    recalculateStoichiometryTable(table);
}

void editReactantWeightPercent(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!pct) {
        r.weightPercent.reset();
    } else if (std::isfinite(*pct) && *pct >= kMinPercentDomain && *pct <= 100.0) {
        r.weightPercent = pct; // Preserve explicit 100 wt% distinct from unspecified nullopt!
    } else {
        return; // Invalid domain: retain prior value!
    }

    if (r.isLimiting) {
        recomputeLimitingBasisFromAnchor(table);
    } else {
        tryResolvePendingNonLimitingEntry(table, r);
    }
    recalculateStoichiometryTable(table);
}

void editReactantMolarity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> molarityM) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!molarityM) {
        r.molarityM.reset();
        if (!r.densityGPerMl && !(r.isLimiting && table.basisAnchor == StoichiometryBasisAnchor::Volume)) {
            r.volumeMl.reset();
        }
    } else if (std::isfinite(*molarityM) && *molarityM > 0.0) {
        r.molarityM = *molarityM;
    } else {
        return;
    }

    if (r.isLimiting) {
        recomputeLimitingBasisFromAnchor(table);
    } else {
        tryResolvePendingNonLimitingEntry(table, r);
    }
    recalculateStoichiometryTable(table);
}

void editReactantDensity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> densityGPerMl) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!densityGPerMl) {
        r.densityGPerMl.reset();
        r.acceptedReferenceDensityGPerMl.reset();
        if (!r.molarityM && !(r.isLimiting && table.basisAnchor == StoichiometryBasisAnchor::Volume)) {
            r.volumeMl.reset();
        }
    } else if (std::isfinite(*densityGPerMl) && *densityGPerMl > 0.0) {
        r.densityGPerMl = *densityGPerMl;
        r.acceptedReferenceDensityGPerMl.reset(); // User manually entered density
    } else {
        return;
    }

    if (r.isLimiting) {
        recomputeLimitingBasisFromAnchor(table);
    } else {
        tryResolvePendingNonLimitingEntry(table, r);
    }
    recalculateStoichiometryTable(table);
}

void editReactantVolume(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> volumeMl) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!volumeMl || !std::isfinite(*volumeMl) || *volumeMl <= 0.0) {
        if (r.isLimiting) {
            if (table.basisAnchor == StoichiometryBasisAnchor::Volume || !table.anchorQuantityValue.has_value()) {
                table.anchorQuantityValue.reset();
                r.unscaledEntryValue.reset();
                clearAllScaledQuantities(table, true);
                r.volumeMl.reset();
            }
        } else {
            if (r.unscaledEntryKind == StoichiometryBasisAnchor::Volume) r.unscaledEntryValue.reset();
            if (table.limitingBasisMoles <= 0.0 && !r.unscaledEntryValue) {
                r.volumeMl.reset();
                r.sampleMassG.reset();
                r.reactantMassG.reset();
                r.reactantMoles.reset();
            }
        }
        recalculateStoichiometryTable(table);
        return;
    }

    r.volumeMl = *volumeMl;
    r.unscaledEntryKind = StoichiometryBasisAnchor::Volume;
    r.unscaledEntryValue = *volumeMl;
    if (r.isLimiting) {
        table.basisAnchor = StoichiometryBasisAnchor::Volume;
        table.anchorQuantityValue = *volumeMl;
    }

    if (auto solved = solveMolesFromReactantEntry(r, StoichiometryBasisAnchor::Volume, *volumeMl)) {
        if (tryCommitBasisFromReactantMoles(table, r, *solved, true)) {
            r.unscaledEntryValue.reset();
        }
    } else if (r.isLimiting) {
        r.unscaledEntryValue.reset();
        clearAllScaledQuantities(table, true);
        r.volumeMl = *volumeMl;
        r.unscaledEntryKind = StoichiometryBasisAnchor::Volume;
        r.unscaledEntryValue = *volumeMl;
        table.basisAnchor = StoichiometryBasisAnchor::Volume;
        table.anchorQuantityValue = *volumeMl;
    }
    recalculateStoichiometryTable(table);
}

void editReactantMoles(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> moles) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!moles || !std::isfinite(*moles) || *moles <= 0.0) {
        if (r.isLimiting) {
            if (table.basisAnchor == StoichiometryBasisAnchor::ActiveMoles || !table.anchorQuantityValue.has_value()) {
                table.anchorQuantityValue.reset();
                r.unscaledEntryValue.reset();
                clearAllScaledQuantities(table, true);
            }
        } else if (table.limitingBasisMoles <= 0.0) {
            r.reactantMoles.reset();
            if (r.unscaledEntryKind == StoichiometryBasisAnchor::ActiveMoles) r.unscaledEntryValue.reset();
        }
        recalculateStoichiometryTable(table);
        return;
    }
    if (!tryCommitBasisFromReactantMoles(table, r, *moles, true)) return;
    if (r.isLimiting) {
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMoles;
        table.anchorQuantityValue = *moles;
    }
    r.unscaledEntryValue.reset();
    recalculateStoichiometryTable(table);
}

void editReactantMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pureGrams) {
    if (idx >= table.reactants.size()) return;
    auto& r = table.reactants[idx];
    if (!pureGrams || !std::isfinite(*pureGrams) || *pureGrams <= 0.0) {
        if (r.isLimiting) {
            if (table.basisAnchor == StoichiometryBasisAnchor::ActiveMass || !table.anchorQuantityValue.has_value()) {
                table.anchorQuantityValue.reset();
                r.unscaledEntryValue.reset();
                clearAllScaledQuantities(table, true);
            }
        } else {
            if (r.unscaledEntryKind == StoichiometryBasisAnchor::ActiveMass) r.unscaledEntryValue.reset();
            if (table.limitingBasisMoles <= 0.0 && !r.unscaledEntryValue) {
                r.reactantMassG.reset();
                r.sampleMassG.reset();
                r.reactantMoles.reset();
                r.volumeMl.reset();
            }
        }
        recalculateStoichiometryTable(table);
        return;
    }

    r.unscaledEntryKind = StoichiometryBasisAnchor::ActiveMass;
    r.unscaledEntryValue = *pureGrams;
    if (r.isLimiting) {
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMass;
        table.anchorQuantityValue = *pureGrams;
    }

    if (auto solved = solveMolesFromReactantEntry(r, StoichiometryBasisAnchor::ActiveMass, *pureGrams)) {
        if (tryCommitBasisFromReactantMoles(table, r, *solved, true)) {
            r.unscaledEntryValue.reset();
        }
    } else if (r.isLimiting) {
        r.unscaledEntryValue.reset();
        clearAllScaledQuantities(table, true);
        r.unscaledEntryKind = StoichiometryBasisAnchor::ActiveMass;
        r.unscaledEntryValue = *pureGrams;
        table.basisAnchor = StoichiometryBasisAnchor::ActiveMass;
        table.anchorQuantityValue = *pureGrams;
    }
    recalculateStoichiometryTable(table);
}

void editProductFormula(StoichiometryTableAnnotation& table, size_t idx, std::string_view formulaOrAbbrev) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    std::string trimmed = trimStr(formulaOrAbbrev);
    if (trimmed.empty()) {
        p.formula.clear();
        p.resolvedFullName.clear();
        p.sourceAbbrev.clear();
        p.mw = 0.0;
        p.fromAbbreviation = false;
        p.wasAmbiguous = false;
        p.unresolved = true;
        recalculateStoichiometryTable(table);
        return;
    }

    DetectedReactionSpecies resolved = resolveTextSpeciesToken(trimmed, DetectedReactionRole::Product, {}, {});
    p.resolvedFullName.clear();
    p.sourceAbbrev.clear();
    p.fromAbbreviation = false;
    p.wasAmbiguous = false;

    if (resolved.source == DetectedSpeciesSource::ExplicitFormula ||
        resolved.source == DetectedSpeciesSource::IupacName) {
        p.formula = resolved.hillFormula;
        p.mw = resolved.mw;
        p.resolvedFullName = resolved.resolvedFullName;
        p.unresolved = false;
    } else if (resolved.source == DetectedSpeciesSource::ReagentAbbreviation ||
               resolved.source == DetectedSpeciesSource::AmbiguousAbbreviation) {
        p.formula = resolved.hillFormula;
        p.mw = resolved.mw;
        p.resolvedFullName = resolved.resolvedFullName;
        p.sourceAbbrev = resolved.rawText;
        p.fromAbbreviation = true;
        p.wasAmbiguous = (resolved.source == DetectedSpeciesSource::AmbiguousAbbreviation);
        p.unresolved = false;
    } else {
        p.formula = trimmed;
        p.sourceAbbrev = trimmed;
        p.mw = 0.0;
        p.unresolved = true;
    }
    recalculateStoichiometryTable(table);
}

void editProductMW(StoichiometryTableAnnotation& table, size_t idx, double mw) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    p.mw = (std::isfinite(mw) && mw > 0.0) ? mw : 0.0;
    if (p.mw > 0.0) p.unresolved = false;
    recalculateStoichiometryTable(table);
}

void editProductEquivalents(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> eq) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    if (!eq) {
        p.equivalents = 1.0;
        p.showEquivalents = false;
    } else if (std::isfinite(*eq) && *eq >= kMinEquivDomain) {
        p.equivalents = *eq;
        p.showEquivalents = (std::abs(*eq - 1.0) > 1e-4);
    } else {
        return; // Invalid: retain prior value!
    }
    recalculateStoichiometryTable(table);
}

void editProductCompletion(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    if (!pct) {
        p.completionPercent.reset();
    } else if (std::isfinite(*pct) && *pct >= kMinPercentDomain && *pct <= 100.0) {
        p.completionPercent = (*pct >= 99.9999) ? std::nullopt : pct;
    } else {
        return; // Out-of-range completion (>100% or <=0%): retain prior value!
    }
    recalculateStoichiometryTable(table);
}

void editProductMeasuredMass(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> grams) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    if (!grams) {
        p.measuredMassG.reset();
        p.yieldSource = ProductYieldSource::None;
    } else if (std::isfinite(*grams) && *grams >= 0.0) {
        p.measuredMassG = *grams;
        p.yieldSource = ProductYieldSource::MeasuredMass;
    } else {
        return;
    }
    recalculateStoichiometryTable(table);
}

void editProductPurity(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> pct) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    if (!pct) {
        p.purityPercent.reset();
    } else if (std::isfinite(*pct) && *pct >= kMinPercentDomain && *pct <= 100.0) {
        p.purityPercent = (*pct >= 99.9999) ? std::nullopt : pct;
    } else {
        return; // Out-of-range purity (>100% or <=0%): retain prior value!
    }
    recalculateStoichiometryTable(table);
}

void editProductYield(StoichiometryTableAnnotation& table, size_t idx, std::optional<double> yieldPct) {
    if (idx >= table.products.size()) return;
    auto& p = table.products[idx];
    if (!yieldPct) {
        p.yieldPercent.reset();
        // Only clear measuredMassG when it was inferred from target yield (NEVER wipe user-entered measured mass!)
        if (p.yieldSource == ProductYieldSource::TargetYield) {
            p.measuredMassG.reset();
            p.yieldSource = ProductYieldSource::None;
        }
        recalculateStoichiometryTable(table);
        return;
    }
    if (!std::isfinite(*yieldPct) || *yieldPct < 0.0) return;
    p.yieldPercent = *yieldPct;
    p.yieldSource = ProductYieldSource::TargetYield;
    recalculateStoichiometryTable(table);
}

// ============================================================================
// 5. Shared Publication Table Layout (Vulkan SDF GPU + QPainter + SVG + PDF)
// ============================================================================
namespace {

constexpr const char* kReactantRowLabels[kStoichRowCount] = {
    "Formula", "MW", "Limiting?", "Equivalents", "Sample Mass",
    "%Weight", "Molarity", "Density", "Volume", "Reactant Moles", "Reactant Mass"
};

constexpr const char* kProductRowLabels[kStoichRowCount] = {
    "Formula", "MW", "Equivalents", "%Completion", "Expected Mass",
    "Expected Moles", "Measured Mass", "Purity", "Product Mass", "Product Moles", "%Yield"
};

std::string reactantCellMarkup(const StoichiometryReactant& r, int row, bool showAbbrevTags) {
    switch (row) {
        case 0: {
            if (!r.formula.empty()) {
                std::string fm = "<b>" + formatFormulaRichMarkup(r.formula) + "</b>";
                if (showAbbrevTags) {
                    const std::string& tag = (!r.sourceAbbrev.empty()) ? r.sourceAbbrev : r.label;
                    if (!tag.empty() && tag != r.formula) fm += " (" + tag + ")";
                }
                return fm;
            }
            if (!r.sourceAbbrev.empty()) return "<b>" + r.sourceAbbrev + " (?)</b>";
            if (!r.label.empty()) return "<b>" + r.label + "</b>";
            return "<b>XXX</b>";
        }
        case 1: return formatMW(r.mw);
        case 2: return r.isLimiting ? "<b><i>Yes</i></b>" : "No";
        case 3: return (r.isLimiting && !r.showEquivalents) ? "" : formatEquivalents(r.equivalents);
        case 4: return r.sampleMassG ? ("<b><i>" + formatMassSmart(*r.sampleMassG) + "</i></b>") : "";
        case 5: return r.weightPercent ? formatPercent(*r.weightPercent) : "";
        case 6: return r.molarityM ? formatMolarity(*r.molarityM) : "";
        case 7: return r.densityGPerMl ? formatDensity(*r.densityGPerMl) : "";
        case 8: return r.volumeMl ? formatVolumeSmart(*r.volumeMl) : "";
        case 9: return r.reactantMoles ? formatMolesSmart(*r.reactantMoles) : "";
        case 10: return r.reactantMassG ? formatMassSmart(*r.reactantMassG) : "";
        default: return "";
    }
}

std::string productCellMarkup(const StoichiometryProduct& p, int row, bool showAbbrevTags) {
    switch (row) {
        case 0: {
            if (!p.formula.empty()) {
                std::string fm = "<b>" + formatFormulaRichMarkup(p.formula) + "</b>";
                if (showAbbrevTags) {
                    const std::string& tag = (!p.sourceAbbrev.empty()) ? p.sourceAbbrev : p.label;
                    if (!tag.empty() && tag != p.formula) fm += " (" + tag + ")";
                }
                return fm;
            }
            if (!p.sourceAbbrev.empty()) return "<b>" + p.sourceAbbrev + " (?)</b>";
            if (!p.label.empty()) return "<b>" + p.label + "</b>";
            return "<b>XXX</b>";
        }
        case 1: return formatMW(p.mw);
        case 2: return p.showEquivalents ? formatEquivalents(p.equivalents) : "";
        case 3: return p.completionPercent ? formatPercent(*p.completionPercent) : "";
        case 4: return p.expectedMassG ? formatMassSmart(*p.expectedMassG) : "";
        case 5: return p.expectedMoles ? formatMolesSmart(*p.expectedMoles) : "";
        case 6: return p.measuredMassG ? ("<b><i>" + formatMassSmart(*p.measuredMassG) + "</i></b>") : "";
        case 7: return p.purityPercent ? formatPercent(*p.purityPercent) : "";
        case 8: return p.productMassG ? formatMassSmart(*p.productMassG) : "";
        case 9: return p.productMoles ? formatMolesSmart(*p.productMoles) : "";
        case 10: return p.yieldPercent ? formatPercent(*p.yieldPercent) : "";
        default: return "";
    }
}

std::vector<float> computeNaturalColumnWidths(const StoichiometryTableAnnotation& table, float fs, float padX) {
    const size_t nR = std::max<size_t>(1, table.reactants.size());
    const size_t nP = std::max<size_t>(1, table.products.size());

    std::vector<float> widths;
    widths.reserve(2 + nR + nP);

    // Col 0: Reactants row labels
    float rLblW = 0.0f;
    for (int r = 0; r < kStoichRowCount; ++r) {
        rLblW = std::max(rLblW, estimateTextWidthPt(kReactantRowLabels[r], fs, false));
    }
    widths.push_back(std::max(fs * 8.2f, rLblW + padX * 2.4f));

    // Reactant value columns
    for (size_t c = 0; c < nR; ++c) {
        float w = fs * 5.8f;
        if (c < table.reactants.size()) {
            for (int r = 0; r < kStoichRowCount; ++r) {
                std::string mk = reactantCellMarkup(table.reactants[c], r, table.showAbbrevTags);
                std::string pl = stripChemMarkup(mk);
                w = std::max(w, estimateTextWidthPt(pl, fs, r == 0 || r == 4) + padX * 2.2f);
            }
        }
        widths.push_back(w);
    }

    // Products row labels
    float pLblW = 0.0f;
    for (int r = 0; r < kStoichRowCount; ++r) {
        pLblW = std::max(pLblW, estimateTextWidthPt(kProductRowLabels[r], fs, false));
    }
    widths.push_back(std::max(fs * 8.0f, pLblW + padX * 2.4f));

    // Product value columns
    for (size_t c = 0; c < nP; ++c) {
        float w = fs * 6.2f;
        if (c < table.products.size()) {
            for (int r = 0; r < kStoichRowCount; ++r) {
                std::string mk = productCellMarkup(table.products[c], r, table.showAbbrevTags);
                std::string pl = stripChemMarkup(mk);
                w = std::max(w, estimateTextWidthPt(pl, fs, r == 0 || r == 6) + padX * 2.2f);
            }
        }
        widths.push_back(w);
    }
    return widths;
}

} // namespace

void autoSizeStoichiometryTableRect(StoichiometryTableAnnotation& table,
                                    Vec2 topLeftPt,
                                    const std::string& /*fallbackFontFamily*/) {
    const float fs = std::clamp(table.fontSizePt, 6.0f, 18.0f);
    const float padX = std::max(3.5f, fs * 0.55f);
    const float rowH = fs * 1.54f;
    const float topPad = fs * 0.42f;
    const float botPad = fs * 0.48f;

    auto widths = computeNaturalColumnWidths(table, fs, padX);
    float totalW = 0.0f;
    for (float w : widths) totalW += w;
    float totalH = topPad + float(kStoichRowCount) * rowH + botPad;

    table.rect = {topLeftPt.x, topLeftPt.y, topLeftPt.x + totalW, topLeftPt.y + totalH};
}

StoichiometryTableLayout computeStoichiometryTableLayout(const StoichiometryTableAnnotation& table,
                                                         const std::string& /*fallbackFontFamily*/) {
    StoichiometryTableLayout lay;
    const float baseFs = std::clamp(table.fontSizePt, 6.0f, 18.0f);
    const float basePadX = std::max(3.5f, baseFs * 0.55f);
    const float baseRowH = baseFs * 1.54f;
    const float baseTopPad = baseFs * 0.42f;
    const float baseBotPad = baseFs * 0.48f;

    auto natWidths = computeNaturalColumnWidths(table, baseFs, basePadX);
    float natW = 0.0f;
    for (float w : natWidths) natW += w;
    float natH = baseTopPad + float(kStoichRowCount) * baseRowH + baseBotPad;

    Rect2D outer = table.rect;
    if (outer.width() <= 1.0f || outer.height() <= 1.0f) {
        outer = {outer.minX, outer.minY, outer.minX + natW, outer.minY + natH};
    } else {
        // Keep manual shrunk sizing stable instead of snapping back to natural dimensions below 20 pt!
        outer.maxX = std::max(outer.maxX, outer.minX + 10.0f);
        outer.maxY = std::max(outer.maxY, outer.minY + 10.0f);
    }

    const float scaleX = outer.width() / std::max(1.0f, natW);
    const float scaleY = outer.height() / std::max(1.0f, natH);
    const float textScale = std::min(scaleX, scaleY);

    lay.outerRect = outer;
    lay.fontSizePt = std::clamp(baseFs * textScale, 2.0f, 24.0f);
    lay.headerFontSizePt = lay.fontSizePt * 1.10f;
    lay.cellPadXPt = basePadX * scaleX;
    lay.rowHeightPt = baseRowH * scaleY;
    lay.headerBaselineY = outer.minY - lay.fontSizePt * 0.50f;

    const size_t nR = std::max<size_t>(1, table.reactants.size());
    const size_t nP = std::max<size_t>(1, table.products.size());
    lay.productsSplitColIdx = 1 + nR;

    lay.colX.clear();
    lay.colX.reserve(natWidths.size() + 1);
    float curX = outer.minX;
    lay.colX.push_back(curX);
    for (float nw : natWidths) {
        curX += nw * scaleX;
        lay.colX.push_back(curX);
    }
    lay.colX.back() = outer.maxX;

    lay.reactantsHeaderX = lay.colX[0] + lay.cellPadXPt;
    lay.productsHeaderX = lay.colX[lay.productsSplitColIdx] + lay.cellPadXPt;

    lay.rowBaselineY.resize(kStoichRowCount);
    const float topPad = baseTopPad * scaleY;
    for (int r = 0; r < kStoichRowCount; ++r) {
        lay.rowBaselineY[size_t(r)] = outer.minY + topPad + float(r) * lay.rowHeightPt + lay.fontSizePt * 0.96f;
    }

    lay.totalBoundsWithHeaders = {
        outer.minX,
        lay.headerBaselineY - lay.headerFontSizePt * 1.05f,
        outer.maxX,
        outer.maxY
    };

    // Populate cells (left label col, N_R reactant cols, right label col, N_P product cols)
    lay.cells.reserve(size_t(kStoichRowCount) * natWidths.size());
    for (int r = 0; r < kStoichRowCount; ++r) {
        float y0 = outer.minY + topPad + float(r) * lay.rowHeightPt;
        float y1 = y0 + lay.rowHeightPt;

        // Col 0: Reactants row label
        lay.cells.push_back({{lay.colX[0], y0, lay.colX[1], y1}, kReactantRowLabels[r], false});

        // Cols 1..nR: Reactant values
        for (size_t c = 0; c < nR; ++c) {
            std::string txt = (c < table.reactants.size())
                ? reactantCellMarkup(table.reactants[c], r, table.showAbbrevTags)
                : "";
            lay.cells.push_back({{lay.colX[1 + c], y0, lay.colX[2 + c], y1}, std::move(txt), false});
        }

        // Products row label col
        const size_t pLblCol = lay.productsSplitColIdx;
        lay.cells.push_back({{lay.colX[pLblCol], y0, lay.colX[pLblCol + 1], y1}, kProductRowLabels[r], false});

        // Product value cols
        for (size_t c = 0; c < nP; ++c) {
            std::string txt = (c < table.products.size())
                ? productCellMarkup(table.products[c], r, table.showAbbrevTags)
                : "";
            lay.cells.push_back({{lay.colX[pLblCol + 1 + c], y0, lay.colX[pLblCol + 2 + c], y1}, std::move(txt), false});
        }
    }

    return lay;
}

std::string exportStoichiometryTableHtml(const StoichiometryTableAnnotation& table, bool includeElnTemplate) {
    const size_t nR = std::max<size_t>(1, table.reactants.size());
    const size_t nP = std::max<size_t>(1, table.products.size());
    const std::string fam = table.fontFamily.empty() ? "Arial" : table.fontFamily;
    const float fsPt = std::clamp(table.fontSizePt, 6.0f, 18.0f);
    const float bwPt = std::clamp(table.borderWidthPt, 0.4f, 3.0f);

    auto cssHex = [](ColorRGBA c) -> std::string {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "#%06X", c.toHexRGB());
        return std::string(buf);
    };
    const std::string borderHex = cssHex(table.borderColor);
    const std::string textHex = cssHex(table.textColor);

    // Safe formula HTML builder: escapes every plain character BEFORE wrapping digits in <sub>
    auto safeFormulaHtml = [](std::string_view formula) -> std::string {
        std::string out;
        out.reserve(formula.size() + 24);
        for (size_t i = 0; i < formula.size(); ) {
            if (formula[i] >= '0' && formula[i] <= '9') {
                out += "<sub>";
                while (i < formula.size() && formula[i] >= '0' && formula[i] <= '9') out.push_back(formula[i++]);
                out += "</sub>";
            } else {
                out += htmlEscape(formula.substr(i, 1));
                ++i;
            }
        }
        return out;
    };

    auto safeReactantHtml = [&](const StoichiometryReactant& r, int row) -> std::string {
        switch (row) {
            case 0: {
                if (!r.formula.empty()) {
                    std::string fm = "<b>" + safeFormulaHtml(r.formula) + "</b>";
                    if (table.showAbbrevTags) {
                        const std::string& tag = (!r.sourceAbbrev.empty()) ? r.sourceAbbrev : r.label;
                        if (!tag.empty() && tag != r.formula) fm += " (" + htmlEscape(tag) + ")";
                    }
                    return fm;
                }
                if (!r.sourceAbbrev.empty()) return "<b>" + htmlEscape(r.sourceAbbrev) + " (?)</b>";
                if (!r.label.empty()) return "<b>" + htmlEscape(r.label) + "</b>";
                return "<b>XXX</b>";
            }
            case 1: return htmlEscape(formatMW(r.mw));
            case 2: return r.isLimiting ? "<b><i>Yes</i></b>" : "No";
            case 3: return (r.isLimiting && !r.showEquivalents) ? "" : htmlEscape(formatEquivalents(r.equivalents));
            case 4: return r.sampleMassG ? ("<b><i>" + htmlEscape(formatMassSmart(*r.sampleMassG)) + "</i></b>") : "";
            case 5: return r.weightPercent ? htmlEscape(formatPercent(*r.weightPercent)) : "";
            case 6: return r.molarityM ? htmlEscape(formatMolarity(*r.molarityM)) : "";
            case 7: return r.densityGPerMl ? htmlEscape(formatDensity(*r.densityGPerMl)) : "";
            case 8: return r.volumeMl ? htmlEscape(formatVolumeSmart(*r.volumeMl)) : "";
            case 9: return r.reactantMoles ? htmlEscape(formatMolesSmart(*r.reactantMoles)) : "";
            case 10: return r.reactantMassG ? htmlEscape(formatMassSmart(*r.reactantMassG)) : "";
            default: return "";
        }
    };

    auto safeProductHtml = [&](const StoichiometryProduct& p, int row) -> std::string {
        switch (row) {
            case 0: {
                if (!p.formula.empty()) {
                    std::string fm = "<b>" + safeFormulaHtml(p.formula) + "</b>";
                    if (table.showAbbrevTags) {
                        const std::string& tag = (!p.sourceAbbrev.empty()) ? p.sourceAbbrev : p.label;
                        if (!tag.empty() && tag != p.formula) fm += " (" + htmlEscape(tag) + ")";
                    }
                    return fm;
                }
                if (!p.sourceAbbrev.empty()) return "<b>" + htmlEscape(p.sourceAbbrev) + " (?)</b>";
                if (!p.label.empty()) return "<b>" + htmlEscape(p.label) + "</b>";
                return "<b>XXX</b>";
            }
            case 1: return htmlEscape(formatMW(p.mw));
            case 2: return p.showEquivalents ? htmlEscape(formatEquivalents(p.equivalents)) : "";
            case 3: return p.completionPercent ? htmlEscape(formatPercent(*p.completionPercent)) : "";
            case 4: return p.expectedMassG ? htmlEscape(formatMassSmart(*p.expectedMassG)) : "";
            case 5: return p.expectedMoles ? htmlEscape(formatMolesSmart(*p.expectedMoles)) : "";
            case 6: return p.measuredMassG ? ("<b><i>" + htmlEscape(formatMassSmart(*p.measuredMassG)) + "</i></b>") : "";
            case 7: return p.purityPercent ? htmlEscape(formatPercent(*p.purityPercent)) : "";
            case 8: return p.productMassG ? htmlEscape(formatMassSmart(*p.productMassG)) : "";
            case 9: return p.productMoles ? htmlEscape(formatMolesSmart(*p.productMoles)) : "";
            case 10: return p.yieldPercent ? htmlEscape(formatPercent(*p.yieldPercent)) : "";
            default: return "";
        }
    };

    std::ostringstream os;
    os << std::fixed << std::setprecision(1);
    os << "<div style=\"font-family:'" << htmlEscape(fam) << "',Helvetica,sans-serif;font-size:"
       << (fsPt + 1.0f) << "pt;color:" << textHex << ";\">";
    if (includeElnTemplate) {
        std::string expNo = table.experimentNumber.empty() ? "XXX" : table.experimentNumber;
        std::string dt = table.dateText.empty() ? "YYYY-MM-DD" : table.dateText;
        os << "<p style=\"margin:0 0 8px 0;\">Experiment Number: " << htmlEscape(expNo)
           << "&nbsp;&nbsp;&nbsp;&nbsp;<i>Time:</i> " << htmlEscape(dt) << "</p>";
    }

    const std::string borderSpec = std::to_string(bwPt).substr(0, 4) + "pt solid " + borderHex;
    os << "<table style=\"border-collapse:collapse;font-family:'" << htmlEscape(fam)
       << "',Helvetica,sans-serif;font-size:" << fsPt << "pt;color:" << textHex << ";\">";
    os << "<tr>"
       << "<td colspan=\"" << (1 + nR) << "\" style=\"border:none;padding:2px 6px;font-style:italic;letter-spacing:0.18em;\">Reactants</td>"
       << "<td colspan=\"" << (1 + nP) << "\" style=\"border:none;padding:2px 6px;font-style:italic;letter-spacing:0.18em;\">Products</td>"
       << "</tr>";

    for (int r = 0; r < kStoichRowCount; ++r) {
        std::string tb = (r == 0) ? ("border-top:" + borderSpec + ";") : "";
        std::string bb = (r == kStoichRowCount - 1) ? ("border-bottom:" + borderSpec + ";") : "";
        std::string baseTd = "padding:2px 7px;text-align:left;vertical-align:middle;" + tb + bb;

        os << "<tr>";
        os << "<td style=\"" << baseTd << "border-left:" << borderSpec << ";border-right:" << borderSpec << ";\">"
           << kReactantRowLabels[r] << "</td>";
        for (size_t c = 0; c < nR; ++c) {
            std::string h = (c < table.reactants.size()) ? safeReactantHtml(table.reactants[c], r) : "";
            os << "<td style=\"" << baseTd << "border-right:" << borderSpec << ";\">"
               << (h.empty() ? "&nbsp;" : h) << "</td>";
        }
        os << "<td style=\"" << baseTd << "border-right:" << borderSpec << ";\">"
           << kProductRowLabels[r] << "</td>";
        for (size_t c = 0; c < nP; ++c) {
            std::string h = (c < table.products.size()) ? safeProductHtml(table.products[c], r) : "";
            os << "<td style=\"" << baseTd << "border-right:" << borderSpec << ";\">"
               << (h.empty() ? "&nbsp;" : h) << "</td>";
        }
        os << "</tr>";
    }
    os << "</table>";

    if (includeElnTemplate) {
        os << "<p style=\"margin:8px 0 4px 0;\"><i><u>Protocol</u></i></p>"
           << "<p style=\"margin:0 0 8px 0;\">&nbsp;</p>"
           << "<p style=\"margin:8px 0 4px 0;\"><i><u>Result</u></i></p>"
           << "<p style=\"margin:0;\">TLC (PE/EA) = XXX<br>LC-MS: XXX<br>HNMR: XXX<br>CNMR: XXX</p>";
    }
    os << "</div>";
    return os.str();
}

std::string exportStoichiometryTableTsv(const StoichiometryTableAnnotation& table) {
    const size_t nR = std::max<size_t>(1, table.reactants.size());
    const size_t nP = std::max<size_t>(1, table.products.size());
    auto sanitizeTsvPlain = [](std::string s) -> std::string {
        for (char& c : s) {
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        }
        return s;
    };
    auto reactantPlain = [&](const StoichiometryReactant& r, int row) -> std::string {
        switch (row) {
            case 0: {
                if (!r.formula.empty()) {
                    std::string out = r.formula;
                    if (table.showAbbrevTags) {
                        const std::string& tag = (!r.sourceAbbrev.empty()) ? r.sourceAbbrev : r.label;
                        if (!tag.empty() && tag != r.formula) out += " (" + tag + ")";
                    }
                    return out;
                }
                if (!r.sourceAbbrev.empty()) return r.sourceAbbrev + " (?)";
                if (!r.label.empty()) return r.label;
                return "XXX";
            }
            case 1: return formatMW(r.mw);
            case 2: return r.isLimiting ? "Yes" : "No";
            case 3: return (r.isLimiting && !r.showEquivalents) ? "" : formatEquivalents(r.equivalents);
            case 4: return r.sampleMassG ? formatMassSmart(*r.sampleMassG) : "";
            case 5: return r.weightPercent ? formatPercent(*r.weightPercent) : "";
            case 6: return r.molarityM ? formatMolarity(*r.molarityM) : "";
            case 7: return r.densityGPerMl ? formatDensity(*r.densityGPerMl) : "";
            case 8: return r.volumeMl ? formatVolumeSmart(*r.volumeMl) : "";
            case 9: return r.reactantMoles ? formatMolesSmart(*r.reactantMoles) : "";
            case 10: return r.reactantMassG ? formatMassSmart(*r.reactantMassG) : "";
            default: return "";
        }
    };
    auto productPlain = [&](const StoichiometryProduct& p, int row) -> std::string {
        switch (row) {
            case 0: {
                if (!p.formula.empty()) {
                    std::string out = p.formula;
                    if (table.showAbbrevTags) {
                        const std::string& tag = (!p.sourceAbbrev.empty()) ? p.sourceAbbrev : p.label;
                        if (!tag.empty() && tag != p.formula) out += " (" + tag + ")";
                    }
                    return out;
                }
                if (!p.sourceAbbrev.empty()) return p.sourceAbbrev + " (?)";
                if (!p.label.empty()) return p.label;
                return "XXX";
            }
            case 1: return formatMW(p.mw);
            case 2: return p.showEquivalents ? formatEquivalents(p.equivalents) : "";
            case 3: return p.completionPercent ? formatPercent(*p.completionPercent) : "";
            case 4: return p.expectedMassG ? formatMassSmart(*p.expectedMassG) : "";
            case 5: return p.expectedMoles ? formatMolesSmart(*p.expectedMoles) : "";
            case 6: return p.measuredMassG ? formatMassSmart(*p.measuredMassG) : "";
            case 7: return p.purityPercent ? formatPercent(*p.purityPercent) : "";
            case 8: return p.productMassG ? formatMassSmart(*p.productMassG) : "";
            case 9: return p.productMoles ? formatMolesSmart(*p.productMoles) : "";
            case 10: return p.yieldPercent ? formatPercent(*p.yieldPercent) : "";
            default: return "";
        }
    };

    std::ostringstream os;
    os << "Reactants";
    for (size_t c = 0; c < nR; ++c) os << '\t';
    os << "\tProducts\n";

    for (int r = 0; r < kStoichRowCount; ++r) {
        os << kReactantRowLabels[r];
        for (size_t c = 0; c < nR; ++c) {
            std::string pl = (c < table.reactants.size()) ? reactantPlain(table.reactants[c], r) : "";
            os << '\t' << sanitizeTsvPlain(std::move(pl));
        }
        os << '\t' << kProductRowLabels[r];
        for (size_t c = 0; c < nP; ++c) {
            std::string pl = (c < table.products.size()) ? productPlain(table.products[c], r) : "";
            os << '\t' << sanitizeTsvPlain(std::move(pl));
        }
        os << '\n';
    }
    return os.str();
}

} // namespace xdc
