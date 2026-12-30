// SPDX-FileCopyrightText: 2026 Jimmy Chen
// SPDX-License-Identifier: GPL-3.0-or-later

// Native zero-dependency C++20 Bidirectional IUPAC Nomenclature Engine
// Author: Jimmy

#include "IupacNomenclature.hpp"
#include "IoOpenBabel.hpp"
#include "../gpu/SdfGlyphAtlas.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <functional>
#include <iomanip>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xdc {
namespace {

// ============================================================================
// 1. Embedded Lexicon Loader (`:/iupac/builtin_iupac_lexicon.jclz`)
// ============================================================================

struct RingLexEntry {
    std::string smiles;
    std::string slashLabels;
};

struct SubstLexEntry {
    std::string smiles;
    std::string slashLabels;
    int attachIdx = 0;
    int bondOrder = 1;
};

struct AcidStemEntry {
    std::string esterTemplate;
    std::string slashLabels;
    int count = 1;
};

struct MappedRingVertex {
    uint8_t atomicNum = 6;
    bool aromaticOrUnsat = false;
    int locantNum = 0; // >0 mapped locant (1..N), 0 = unmapped fusion bridgehead
};

struct MappedRingTemplate {
    std::string smarts;
    std::string parentStem;
    std::string radicalStem;
    std::vector<MappedRingVertex> verts;
    std::vector<std::pair<int, int>> edges;
    int ringCount = 1;
};

struct IupacLexiconDB {
    std::unordered_map<std::string, std::string> molecules;
    std::unordered_map<std::string, RingLexEntry> rings;
    std::unordered_map<std::string, SubstLexEntry> substituents;
    std::unordered_map<std::string, AcidStemEntry> acidStems;
    std::unordered_map<std::string, std::string> substAliases;
    std::vector<MappedRingTemplate> mappedRings;
};

struct ParsedSmilesAtom {
    uint8_t atomicNum = 6;
    int8_t charge = 0;
    uint8_t isotope = 0;
    bool aromatic = false;
    int mapNum = 0;
};

struct ParsedSmilesBond {
    int u = 0;
    int v = 0;
    int order = 1; // 1, 2, 3, 4=aromatic
};

struct ParsedSmilesGraph {
    std::vector<ParsedSmilesAtom> atoms;
    std::vector<ParsedSmilesBond> bonds;
};

static bool parseSmilesTopology(const std::string& smi, ParsedSmilesGraph& out) {
    out = ParsedSmilesGraph{};
    if (smi.empty()) return false;

    std::vector<int> branchStack;
    struct RingOpen { int atomIdx = -1; int explicitOrder = 0; };
    std::unordered_map<int, RingOpen> openRings;
    int prevAtom = -1;
    int pendingOrder = 0; // 0=implicit, 1=single, 2=double, 3=triple, 4=aromatic

    auto addBondBetween = [&](int u, int v, int explicitOrd) {
        if (u < 0 || v < 0 || u == v) return;
        int ord = explicitOrd;
        if (ord == 0) {
            ord = (out.atoms[size_t(u)].aromatic && out.atoms[size_t(v)].aromatic) ? 4 : 1;
        }
        for (const auto& eb : out.bonds) {
            if ((eb.u == u && eb.v == v) || (eb.u == v && eb.v == u)) return;
        }
        out.bonds.push_back({u, v, ord});
    };

    const size_t n = smi.size();
    for (size_t i = 0; i < n;) {
        char c = smi[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') break;
        if (c == '.') { prevAtom = -1; pendingOrder = 0; ++i; continue; }
        if (c == '(') { branchStack.push_back(prevAtom); ++i; continue; }
        if (c == ')') {
            if (!branchStack.empty()) { prevAtom = branchStack.back(); branchStack.pop_back(); }
            pendingOrder = 0;
            ++i;
            continue;
        }
        if (c == '-' || c == '/' || c == '\\') { pendingOrder = 1; ++i; continue; }
        if (c == '=') { pendingOrder = 2; ++i; continue; }
        if (c == '#') { pendingOrder = 3; ++i; continue; }
        if (c == ':') { pendingOrder = 4; ++i; continue; }
        if (c == '$' || c == '~') { pendingOrder = 1; ++i; continue; }

        if (std::isdigit(static_cast<unsigned char>(c)) || (c == '%' && i + 2 < n &&
            std::isdigit(static_cast<unsigned char>(smi[i + 1])) && std::isdigit(static_cast<unsigned char>(smi[i + 2])))) {
            int rnum = 0;
            if (c == '%') {
                rnum = (smi[i + 1] - '0') * 10 + (smi[i + 2] - '0');
                i += 3;
            } else {
                rnum = c - '0';
                ++i;
            }
            if (prevAtom >= 0) {
                auto it = openRings.find(rnum);
                if (it == openRings.end()) {
                    openRings[rnum] = {prevAtom, pendingOrder};
                } else {
                    int ord = (pendingOrder != 0) ? pendingOrder : it->second.explicitOrder;
                    addBondBetween(it->second.atomIdx, prevAtom, ord);
                    openRings.erase(it);
                }
            }
            pendingOrder = 0;
            continue;
        }

        ParsedSmilesAtom pa;
        bool parsedAtom = false;
        if (c == '[') {
            size_t close = smi.find(']', i + 1);
            if (close == std::string::npos) return false;
            std::string tok = smi.substr(i + 1, close - i - 1);
            i = close + 1;
            size_t p = 0;
            // Optional isotope prefix
            int iso = 0;
            while (p < tok.size() && std::isdigit(static_cast<unsigned char>(tok[p]))) {
                iso = iso * 10 + (tok[p] - '0');
                ++p;
            }
            if (iso > 0 && iso <= 255) pa.isotope = static_cast<uint8_t>(iso);
            // Element symbol (1 or 2 chars)
            if (p >= tok.size()) return false;
            std::string sym;
            if (std::islower(static_cast<unsigned char>(tok[p]))) {
                pa.aromatic = true;
                sym.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(tok[p]))));
                ++p;
                if (p < tok.size() && std::islower(static_cast<unsigned char>(tok[p])) &&
                    (sym == "S" && tok[p] == 'e')) {
                    sym.push_back(tok[p]);
                    ++p;
                } else if (p < tok.size() && std::islower(static_cast<unsigned char>(tok[p])) &&
                           (sym == "A" && tok[p] == 's')) {
                    sym.push_back(tok[p]);
                    ++p;
                }
            } else if (std::isupper(static_cast<unsigned char>(tok[p]))) {
                sym.push_back(tok[p]);
                ++p;
                if (p < tok.size() && std::islower(static_cast<unsigned char>(tok[p]))) {
                    std::string two = sym + tok[p];
                    uint8_t tz = 6, tiso = 0;
                    if (parseElementOrHydrogenIsotope(two, tz, tiso)) {
                        sym = two;
                        ++p;
                    }
                }
            } else if (tok[p] == '*') {
                sym = "C";
                ++p;
            } else {
                return false;
            }
            uint8_t z = 6, elemIso = 0;
            parseElementOrHydrogenIsotope(sym, z, elemIso);
            pa.atomicNum = z;
            if (pa.isotope == 0 && elemIso > 0) pa.isotope = elemIso;

            // Scan remaining bracket tokens for charge (`+`, `-`, `+2`, `--`) and atom map (`:k`)
            while (p < tok.size()) {
                char tc = tok[p];
                if (tc == '@' || tc == 'H') {
                    ++p;
                    while (p < tok.size() && (tok[p] == '@' || std::isdigit(static_cast<unsigned char>(tok[p])))) ++p;
                } else if (tc == '+' || tc == '-') {
                    int sign = (tc == '+') ? 1 : -1;
                    ++p;
                    int mag = 0;
                    if (p < tok.size() && std::isdigit(static_cast<unsigned char>(tok[p]))) {
                        while (p < tok.size() && std::isdigit(static_cast<unsigned char>(tok[p]))) {
                            mag = mag * 10 + (tok[p] - '0');
                            ++p;
                        }
                    } else {
                        mag = 1;
                        while (p < tok.size() && tok[p] == tc) { ++mag; ++p; }
                    }
                    pa.charge = static_cast<int8_t>(std::clamp(sign * mag, -4, 4));
                } else if (tc == ':') {
                    ++p;
                    int mp = 0;
                    while (p < tok.size() && std::isdigit(static_cast<unsigned char>(tok[p]))) {
                        mp = mp * 10 + (tok[p] - '0');
                        ++p;
                    }
                    pa.mapNum = mp;
                } else {
                    ++p;
                }
            }
            parsedAtom = true;
        } else if (std::isupper(static_cast<unsigned char>(c))) {
            std::string sym(1, c);
            if (i + 1 < n && (smi.substr(i, 2) == "Cl" || smi.substr(i, 2) == "Br")) {
                sym = smi.substr(i, 2);
                i += 2;
            } else {
                ++i;
            }
            uint8_t z = 6, elemIso = 0;
            parseElementOrHydrogenIsotope(sym, z, elemIso);
            pa.atomicNum = z;
            pa.isotope = elemIso;
            parsedAtom = true;
        } else if (c == 'b' || c == 'c' || c == 'n' || c == 'o' || c == 'p' || c == 's') {
            pa.aromatic = true;
            char up = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            std::string sym(1, up);
            if (i + 1 < n && ((c == 's' && smi[i + 1] == 'e') || (c == 'a' && smi[i + 1] == 's'))) {
                sym.push_back(smi[i + 1]);
                i += 2;
            } else {
                ++i;
            }
            uint8_t z = 6, elemIso = 0;
            parseElementOrHydrogenIsotope(sym, z, elemIso);
            pa.atomicNum = z;
            parsedAtom = true;
        } else {
            ++i;
        }

        if (parsedAtom) {
            int curIdx = int(out.atoms.size());
            out.atoms.push_back(pa);
            if (prevAtom >= 0) {
                addBondBetween(prevAtom, curIdx, pendingOrder);
            }
            prevAtom = curIdx;
            pendingOrder = 0;
        }
    }
    return !out.atoms.empty();
}

static MappedRingTemplate compileMappedRingSmarts(const std::string& smarts,
                                                  const std::string& parentStem,
                                                  const std::string& radicalStem) {
    MappedRingTemplate tpl;
    tpl.smarts = smarts;
    tpl.parentStem = parentStem;
    tpl.radicalStem = radicalStem.empty() ? parentStem : radicalStem;

    ParsedSmilesGraph parsed;
    if (!parseSmilesTopology(smarts, parsed) || parsed.atoms.empty()) return tpl;

    const size_t nA = parsed.atoms.size();
    std::vector<std::vector<std::pair<int, int>>> adj(nA);
    for (const auto& bd : parsed.bonds) {
        adj[size_t(bd.u)].push_back({bd.v, bd.order});
        adj[size_t(bd.v)].push_back({bd.u, bd.order});
    }

    tpl.verts.resize(nA);
    for (size_t i = 0; i < nA; ++i) {
        const auto& a = parsed.atoms[i];
        MappedRingVertex mv;
        mv.atomicNum = a.atomicNum;
        bool hasMult = a.aromatic;
        for (const auto& [nb, ord] : adj[i]) {
            if (ord >= 2) hasMult = true;
        }
        // Pyrrole/indole/imidazole/furan/thiophene heteroatoms inside aromatic rings
        if (!hasMult && (mv.atomicNum == 7 || mv.atomicNum == 8 || mv.atomicNum == 16 || mv.atomicNum == 34)) {
            int unsatNbrs = 0;
            for (const auto& [nb, ord] : adj[i]) {
                if (parsed.atoms[size_t(nb)].aromatic) {
                    ++unsatNbrs;
                } else {
                    for (const auto& [nb2, ord2] : adj[size_t(nb)]) {
                        if (ord2 >= 2) { ++unsatNbrs; break; }
                    }
                }
            }
            if (unsatNbrs >= 2) hasMult = true;
        }
        mv.aromaticOrUnsat = hasMult;
        mv.locantNum = a.mapNum;
        tpl.verts[i] = mv;
    }

    for (const auto& bd : parsed.bonds) {
        int u = bd.u, v = bd.v;
        if (u >= 0 && v >= 0 && u != v) {
            if (u > v) std::swap(u, v);
            tpl.edges.push_back({u, v});
        }
    }
    std::sort(tpl.edges.begin(), tpl.edges.end());
    tpl.edges.erase(std::unique(tpl.edges.begin(), tpl.edges.end()), tpl.edges.end());
    tpl.ringCount = std::max(1, int(tpl.edges.size()) - int(tpl.verts.size()) + 1);
    return tpl;
}

static const IupacLexiconDB& lexiconDB() {
    static IupacLexiconDB db;
    static std::once_flag once;
    std::call_once(once, []() {
        SdfGlyphAtlas::ensureBundledFontsRegistered();
        QFile qf(QStringLiteral(":/iupac/builtin_iupac_lexicon.jclz"));
        if (!qf.open(QIODevice::ReadOnly)) return;
        const QByteArray comp = qf.readAll();
        if (comp.isEmpty()) return;

        uLongf outCap = static_cast<uLongf>(comp.size() * 14 + 65536);
        QByteArray raw;
        int zrc = Z_BUF_ERROR;
        for (int attempt = 0; attempt < 4 && zrc == Z_BUF_ERROR; ++attempt) {
            raw.resize(static_cast<qsizetype>(outCap));
            uLongf destLen = outCap;
            zrc = uncompress(reinterpret_cast<Bytef*>(raw.data()), &destLen,
                             reinterpret_cast<const Bytef*>(comp.constData()),
                             static_cast<uLong>(comp.size()));
            if (zrc == Z_OK) {
                raw.resize(static_cast<qsizetype>(destLen));
                break;
            }
            outCap *= 2;
        }
        if (zrc != Z_OK) return;

        const QJsonObject root = QJsonDocument::fromJson(raw).object();
        const QJsonObject mols = root.value(QStringLiteral("molecules")).toObject();
        db.molecules.reserve(size_t(mols.size()));
        for (auto it = mols.begin(); it != mols.end(); ++it) {
            db.molecules.emplace(it.key().toStdString(), it.value().toString().toStdString());
        }

        const QJsonObject rings = root.value(QStringLiteral("rings")).toObject();
        db.rings.reserve(size_t(rings.size()));
        for (auto it = rings.begin(); it != rings.end(); ++it) {
            QJsonArray arr = it.value().toArray();
            if (arr.size() >= 1) {
                db.rings.emplace(it.key().toStdString(),
                                 RingLexEntry{arr[0].toString().toStdString(),
                                              arr.size() >= 2 ? arr[1].toString().toStdString() : std::string{}});
            }
        }

        const QJsonObject subs = root.value(QStringLiteral("substituents")).toObject();
        db.substituents.reserve(size_t(subs.size()));
        for (auto it = subs.begin(); it != subs.end(); ++it) {
            QJsonArray arr = it.value().toArray();
            if (arr.size() >= 1) {
                SubstLexEntry se;
                se.smiles = arr[0].toString().toStdString();
                if (arr.size() >= 2) se.slashLabels = arr[1].toString().toStdString();
                if (arr.size() >= 3) se.attachIdx = arr[2].toInt(0);
                if (arr.size() >= 4) se.bondOrder = arr[3].toInt(1);
                db.substituents.emplace(it.key().toStdString(), std::move(se));
            }
        }

        const QJsonObject acids = root.value(QStringLiteral("acid_stems")).toObject();
        db.acidStems.reserve(size_t(acids.size()));
        for (auto it = acids.begin(); it != acids.end(); ++it) {
            QJsonArray arr = it.value().toArray();
            if (arr.size() >= 1) {
                AcidStemEntry ae;
                ae.esterTemplate = arr[0].toString().toStdString();
                if (arr.size() >= 2) ae.slashLabels = arr[1].toString().toStdString();
                if (arr.size() >= 3) ae.count = arr[2].toInt(1);
                db.acidStems.emplace(it.key().toStdString(), std::move(ae));
            }
        }

        const QJsonObject aliases = root.value(QStringLiteral("subst_aliases")).toObject();
        for (auto it = aliases.begin(); it != aliases.end(); ++it) {
            db.substAliases.emplace(it.key().toStdString(), it.value().toString().toStdString());
        }

        const QJsonArray mrings = root.value(QStringLiteral("mapped_rings")).toArray();
        db.mappedRings.reserve(size_t(mrings.size()));
        for (const QJsonValue& v : mrings) {
            QJsonArray arr = v.toArray();
            if (arr.size() >= 2) {
                auto tpl = compileMappedRingSmarts(arr[0].toString().toStdString(),
                                                   arr[1].toString().toStdString(),
                                                   arr.size() >= 3 ? arr[2].toString().toStdString() : std::string{});
                if (!tpl.verts.empty()) {
                    db.mappedRings.push_back(std::move(tpl));
                }
            }
        }
    });
    return db;
}

// ============================================================================
// 2. String & Alkane Stem Utilities
// ============================================================================

static std::string toLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

static std::string trimAscii(std::string_view sv) {
    size_t b = 0, e = sv.size();
    while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

static bool startsWith(std::string_view s, std::string_view pfx) {
    return s.size() >= pfx.size() && s.substr(0, pfx.size()) == pfx;
}

static bool endsWith(std::string_view s, std::string_view sfx) {
    return s.size() >= sfx.size() && s.substr(s.size() - sfx.size()) == sfx;
}

static std::vector<std::string> splitChar(std::string_view sv, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= sv.size(); ++i) {
        if (i == sv.size() || sv[i] == sep) {
            out.emplace_back(sv.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

static std::string normalizeChemicalInput(std::string_view raw) {
    std::string s = stripChemMarkup(raw);
    auto replaceAll = [&](std::string_view from, std::string_view to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replaceAll("\xE2\x80\x90", "-"); // ‐
    replaceAll("\xE2\x80\x91", "-"); // ‑
    replaceAll("\xE2\x80\x93", "-"); // –
    replaceAll("\xE2\x80\x94", "-"); // —
    replaceAll("\xE2\x88\x92", "-"); // −
    replaceAll("\xE2\x80\xB2", "'"); // ′
    replaceAll("\xCA\xB9", "'");     // ʹ
    replaceAll("\xCE\xB1", "alpha"); // α
    replaceAll("\xCE\xB2", "beta");  // β
    replaceAll("\xCE\xB3", "gamma"); // γ
    replaceAll("\xCE\xB4", "delta"); // δ
    replaceAll("\xCE\xB5", "epsilon");
    return trimAscii(s);
}

static const std::vector<std::pair<std::string, int>>& alkaneStemsTable() {
    static const std::vector<std::pair<std::string, int>> kStems = {
        {"triacont", 30}, {"nonacos", 29}, {"octacos", 28}, {"heptacos", 27}, {"hexacos", 26},
        {"pentacos", 25}, {"tetracos", 24}, {"tricos", 23}, {"docos", 22}, {"henicos", 21},
        {"heneicos", 21}, {"eicos", 20}, {"icos", 20}, {"nonadec", 19}, {"octadec", 18},
        {"heptadec", 17}, {"hexadec", 16}, {"pentadec", 15}, {"tetradec", 14}, {"tridec", 13},
        {"dodec", 12}, {"undec", 11}, {"dec", 10}, {"non", 9}, {"oct", 8},
        {"hept", 7}, {"hex", 6}, {"pent", 5}, {"but", 4}, {"prop", 3},
        {"eth", 2}, {"meth", 1}
    };
    return kStems;
}

static std::string alkaneStemForLength(int n) {
    static const char* const kNames[] = {
        "", "meth", "eth", "prop", "but", "pent", "hex", "hept", "oct", "non", "dec",
        "undec", "dodec", "tridec", "tetradec", "pentadec", "hexadec", "heptadec", "octadec", "nonadec", "icos",
        "henicos", "docos", "tricos", "tetracos", "pentacos", "hexacos", "heptacos", "octacos", "nonacos", "triacont"
    };
    if (n >= 1 && n <= 30) return kNames[n];
    return "alk";
}

static std::string simpleMultiplierPrefix(int count) {
    static const char* const kMult[] = {
        "", "", "di", "tri", "tetra", "penta", "hexa", "hepta", "octa", "nona", "deca", "undeca", "dodeca"
    };
    if (count >= 2 && count <= 12) return kMult[count];
    return std::to_string(count) + "-";
}

static std::string complexMultiplierPrefix(int count) {
    static const char* const kMult[] = {
        "", "", "bis", "tris", "tetrakis", "pentakis", "hexakis", "heptakis", "octakis", "nonakis", "decakis"
    };
    if (count >= 2 && count <= 10) return kMult[count];
    return simpleMultiplierPrefix(count);
}

static bool isVowelStart(std::string_view s) {
    if (s.empty()) return false;
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y';
}

// ============================================================================
// 3. Internal Molecular Fragment Builder (`FragBuilder`) for Name -> Structure
// ============================================================================

struct StereoSpecItem {
    std::string locant; // "" if implicit single center, else "1", "2", "4'", etc.
    char descriptor = 0; // 'R', 'S', 'E', 'Z'
};

struct FragAtom {
    uint8_t atomicNum = 6;
    int8_t charge = 0;
    uint8_t isotope = 0;
    bool aromatic = false;
    int explicitH = -1; // -1 = automatic valence
};

struct FragBond {
    int a = 0;
    int b = 0;
    int order = 1; // 1, 2, 3 (4 = aromatic)
};

struct FragBuilder {
    std::vector<FragAtom> atoms;
    std::vector<FragBond> bonds;
    std::unordered_map<std::string, std::vector<int>> locants; // locant label -> atom indices (0-based)
    int attachAtom = -1;
    int attachOrder = 1;
    std::vector<int> carboxylOhAtoms; // -OH oxygen atoms of principal carboxylic acids (for ester/halide conversion!)

    int addAtom(uint8_t z, int8_t ch = 0, bool arom = false) {
        int idx = int(atoms.size());
        FragAtom fa;
        fa.atomicNum = z;
        fa.charge = ch;
        fa.aromatic = arom;
        atoms.push_back(fa);
        return idx;
    }

    int findBondIdx(int u, int v) const {
        for (size_t i = 0; i < bonds.size(); ++i) {
            if ((bonds[i].a == u && bonds[i].b == v) || (bonds[i].a == v && bonds[i].b == u)) {
                return int(i);
            }
        }
        return -1;
    }

    void addOrSetBond(int u, int v, int order) {
        if (u < 0 || v < 0 || u == v) return;
        int bi = findBondIdx(u, v);
        if (bi >= 0) {
            bonds[size_t(bi)].order = order;
            if (order >= 2) {
                atoms[size_t(u)].aromatic = false;
                atoms[size_t(v)].aromatic = false;
            }
        } else {
            bonds.push_back({u, v, order});
        }
    }

    void mapLocant(const std::string& label, int atomIdx) {
        if (label.empty() || atomIdx < 0 || atomIdx >= int(atoms.size())) return;
        auto& vec = locants[label];
        if (std::find(vec.begin(), vec.end(), atomIdx) == vec.end()) vec.push_back(atomIdx);
        std::string low = toLowerAscii(label);
        if (low != label) {
            auto& lvec = locants[low];
            if (std::find(lvec.begin(), lvec.end(), atomIdx) == lvec.end()) lvec.push_back(atomIdx);
        }
    }

    int resolveLocant(const std::string& rawLoc, int occurrence = 0) const {
        std::string loc = trimAscii(rawLoc);
        if (loc == "o" || loc == "ortho") loc = "2";
        else if (loc == "m" || loc == "meta") loc = "3";
        else if (loc == "p" || loc == "para") loc = "4";

        for (const std::string& key : {loc, toLowerAscii(loc)}) {
            auto it = locants.find(key);
            if (it != locants.end() && !it->second.empty()) {
                size_t k = std::min(size_t(std::max(0, occurrence)), it->second.size() - 1);
                return it->second[k];
            }
        }
        // Numeric 1-based fallback if within atom count
        if (!loc.empty() && std::all_of(loc.begin(), loc.end(), [](unsigned char c) { return std::isdigit(c); })) {
            int idx1 = std::atoi(loc.c_str());
            if (idx1 >= 1 && idx1 <= int(atoms.size())) return idx1 - 1;
        }
        // Heteroatom symbol fallback ("N", "O", "S")
        if (loc == "N" || loc == "n") {
            for (int i = int(atoms.size()) - 1; i >= 0; --i) {
                if (atoms[size_t(i)].atomicNum == 7) return i;
            }
        } else if (loc == "O" || loc == "o") {
            for (int i = int(atoms.size()) - 1; i >= 0; --i) {
                if (atoms[size_t(i)].atomicNum == 8) return i;
            }
        } else if (loc == "S" || loc == "s") {
            for (int i = int(atoms.size()) - 1; i >= 0; --i) {
                if (atoms[size_t(i)].atomicNum == 16) return i;
            }
        }
        return atoms.empty() ? -1 : 0;
    }

    int attachChild(const FragBuilder& child, int hostAtom, int bondOrderOverride = 0) {
        if (hostAtom < 0 || hostAtom >= int(atoms.size()) || child.atoms.empty()) return -1;
        int offset = int(atoms.size());
        for (const auto& a : child.atoms) atoms.push_back(a);
        for (const auto& b : child.bonds) bonds.push_back({b.a + offset, b.b + offset, b.order});
        int childPort = (child.attachAtom >= 0 && child.attachAtom < int(child.atoms.size())) ? child.attachAtom : 0;
        int bord = (bondOrderOverride > 0) ? bondOrderOverride : std::max(1, child.attachOrder);
        addOrSetBond(hostAtom, childPort + offset, bord);
        if (bord >= 2) {
            atoms[size_t(hostAtom)].aromatic = false;
            atoms[size_t(childPort + offset)].aromatic = false;
        }
        return childPort + offset;
    }
};

static bool buildFragFromSmiles(const std::string& smiles,
                                const std::string& slashLabels,
                                FragBuilder& outFrag,
                                int attachIdx = -1,
                                int attachOrder = 1) {
    outFrag = FragBuilder{};
    ParsedSmilesGraph parsed;
    if (!parseSmilesTopology(smiles, parsed) || parsed.atoms.empty()) return false;

    for (const auto& a : parsed.atoms) {
        int idx = outFrag.addAtom(a.atomicNum, a.charge, a.aromatic);
        if (a.isotope > 0) outFrag.atoms[size_t(idx)].isotope = a.isotope;
        if (a.atomicNum == 7) outFrag.mapLocant("N", idx);
        else if (a.atomicNum == 8) outFrag.mapLocant("O", idx);
        else if (a.atomicNum == 16) outFrag.mapLocant("S", idx);
    }
    for (const auto& bd : parsed.bonds) {
        outFrag.bonds.push_back({bd.u, bd.v, bd.order});
    }

    if (slashLabels == "numeric") {
        for (size_t i = 0; i < outFrag.atoms.size(); ++i) {
            outFrag.mapLocant(std::to_string(i + 1), int(i));
        }
    } else if (!slashLabels.empty()) {
        auto labelSlots = splitChar(slashLabels, '/');
        for (size_t i = 0; i < labelSlots.size() && i < outFrag.atoms.size(); ++i) {
            if (labelSlots[i].empty()) continue;
            for (const auto& alias : splitChar(labelSlots[i], ',')) {
                outFrag.mapLocant(trimAscii(alias), int(i));
            }
        }
    } else {
        for (size_t i = 0; i < outFrag.atoms.size(); ++i) {
            outFrag.mapLocant(std::to_string(i + 1), int(i));
        }
    }

    // Identify principal carboxylic -OH oxygen atoms (`C(=O)O[H]`) if any
    for (size_t i = 0; i < outFrag.atoms.size(); ++i) {
        if (outFrag.atoms[i].atomicNum != 6) continue;
        bool hasDoubleO = false;
        int singleOh = -1;
        for (const auto& b : outFrag.bonds) {
            int nb = (b.a == int(i)) ? b.b : (b.b == int(i) ? b.a : -1);
            if (nb < 0) continue;
            if (outFrag.atoms[size_t(nb)].atomicNum == 8) {
                if (b.order == 2) hasDoubleO = true;
                else if (b.order == 1) {
                    int degO = 0;
                    for (const auto& b2 : outFrag.bonds) {
                        if (b2.a == nb || b2.b == nb) degO++;
                    }
                    if (degO == 1 && outFrag.atoms[size_t(nb)].charge == 0) singleOh = nb;
                }
            }
        }
        if (hasDoubleO && singleOh >= 0) outFrag.carboxylOhAtoms.push_back(singleOh);
    }

    outFrag.attachAtom = attachIdx;
    outFrag.attachOrder = attachOrder;
    return true;
}

static bool convertFragToChemGraph(const FragBuilder& frag,
                                   ChemGraph& outGraph,
                                   Vec2 targetCenterPt,
                                   float targetBondLengthPt,
                                   std::unordered_map<int, uint32_t>* outFragIdxToAtomId = nullptr,
                                   std::string* outError = nullptr) {
    if (frag.atoms.empty()) {
        if (outError) *outError = "Empty chemical fragment.";
        return false;
    }

    // 1. Resolve aromatic bonds to explicit Kekulé single/double orders directly on `frag`
    std::vector<int> resolvedOrders(frag.bonds.size(), 1);
    for (size_t bi = 0; bi < frag.bonds.size(); ++bi) {
        resolvedOrders[bi] = (frag.bonds[bi].order == 4) ? 1 : std::clamp(frag.bonds[bi].order, 1, 3);
    }
    {
        std::vector<int> aromAtoms;
        for (size_t i = 0; i < frag.atoms.size(); ++i) {
            if (frag.atoms[i].aromatic) aromAtoms.push_back(int(i));
        }
        if (!aromAtoms.empty()) {
            std::vector<bool> hasDbl(frag.atoms.size(), false);
            std::vector<int> covValence(frag.atoms.size(), 0);
            for (size_t bi = 0; bi < frag.bonds.size(); ++bi) {
                int u = frag.bonds[bi].a;
                int v = frag.bonds[bi].b;
                int bo = resolvedOrders[bi];
                if (frag.bonds[bi].order != 4 && bo >= 2) {
                    hasDbl[size_t(u)] = true;
                    hasDbl[size_t(v)] = true;
                }
                covValence[size_t(u)] += bo;
                covValence[size_t(v)] += bo;
            }

            std::vector<int> elig;
            for (int u : aromAtoms) {
                uint8_t z = frag.atoms[size_t(u)].atomicNum;
                int ch = frag.atoms[size_t(u)].charge;
                bool canTakePi = false;
                if (z == 6 && ch == 0 && covValence[size_t(u)] <= 3 && !hasDbl[size_t(u)]) canTakePi = true;
                else if (z == 7 && ch == 0 && covValence[size_t(u)] == 2 && !hasDbl[size_t(u)]) canTakePi = true;
                else if (z == 7 && ch == 1 && covValence[size_t(u)] <= 3 && !hasDbl[size_t(u)]) canTakePi = true;
                if (canTakePi) elig.push_back(u);
            }
            std::unordered_set<int> eligSet(elig.begin(), elig.end());
            std::unordered_set<int> matched;

            std::function<bool(size_t)> backtrackKekule = [&](size_t pos) -> bool {
                while (pos < elig.size() && matched.count(elig[pos])) ++pos;
                if (pos == elig.size()) return true;
                int u = elig[pos];
                for (size_t bi = 0; bi < frag.bonds.size(); ++bi) {
                    const auto& fb = frag.bonds[bi];
                    if (fb.order != 4) continue;
                    int v = (fb.a == u) ? fb.b : (fb.b == u ? fb.a : -1);
                    if (v < 0 || !eligSet.count(v) || matched.count(v)) continue;
                    matched.insert(u);
                    matched.insert(v);
                    resolvedOrders[bi] = 2;
                    if (backtrackKekule(pos + 1)) return true;
                    resolvedOrders[bi] = 1;
                    matched.erase(u);
                    matched.erase(v);
                }
                if (frag.atoms[size_t(u)].atomicNum == 7) {
                    matched.insert(u);
                    if (backtrackKekule(pos + 1)) return true;
                    matched.erase(u);
                }
                return false;
            };
            backtrackKekule(0);
        }
    }

    // 2. Serialize `frag` as a V2000 MOL block and lay out 2D coordinates via external `obabel --gen2d`
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "\n JChemDraftIUPAC\n\n";
    oss << std::setw(3) << frag.atoms.size()
        << std::setw(3) << frag.bonds.size()
        << "  0  0  0  0  0  0  0  0999 V2000\n";
    std::vector<std::pair<int, int>> chgEntries;
    std::vector<std::pair<int, int>> isoEntries;
    for (size_t i = 0; i < frag.atoms.size(); ++i) {
        const char* sym = elementInfo(frag.atoms[i].atomicNum).symbol;
        oss << "    0.0000    0.0000    0.0000 "
            << std::left << std::setw(3) << sym << std::right
            << " 0  0  0  0  0  0  0  0  0  0  0  0\n";
        if (frag.atoms[i].charge != 0) chgEntries.push_back({int(i + 1), int(frag.atoms[i].charge)});
        if (frag.atoms[i].isotope > 0) isoEntries.push_back({int(i + 1), int(frag.atoms[i].isotope)});
    }
    for (size_t bi = 0; bi < frag.bonds.size(); ++bi) {
        oss << std::setw(3) << (frag.bonds[bi].a + 1)
            << std::setw(3) << (frag.bonds[bi].b + 1)
            << std::setw(3) << resolvedOrders[bi]
            << "  0  0  0  0\n";
    }
    auto writeProps = [&](const char* tag, const std::vector<std::pair<int, int>>& entries) {
        for (size_t p = 0; p < entries.size(); p += 8) {
            size_t cnt = std::min<size_t>(8, entries.size() - p);
            oss << tag << std::setw(3) << cnt;
            for (size_t k = 0; k < cnt; ++k) oss << std::setw(4) << entries[p + k].first << std::setw(4) << entries[p + k].second;
            oss << '\n';
        }
    };
    writeProps("M  CHG", chgEntries);
    writeProps("M  ISO", isoEntries);
    oss << "M  END\n";

    std::vector<Vec2> rawCoords(frag.atoms.size(), {0.0f, 0.0f});
    bool gotLayout = false;
    std::string molOut;
    if (frag.atoms.size() > 1 && IoChemBridge::runObabelCli({"-imol", "-omol", "--gen2d"}, oss.str(), molOut)) {
        std::istringstream iss(molOut);
        std::string line;
        std::vector<std::string> lines;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
        int countsIdx = -1;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].find("V2000") != std::string::npos && lines[i].size() >= 6) { countsIdx = int(i); break; }
        }
        if (countsIdx >= 0 && countsIdx + 1 + int(frag.atoms.size()) <= int(lines.size())) {
            bool okCoords = true;
            for (size_t i = 0; i < frag.atoms.size(); ++i) {
                const std::string& al = lines[size_t(countsIdx + 1 + int(i))];
                if (al.size() < 20) { okCoords = false; break; }
                try {
                    float x = std::stof(al.substr(0, 10));
                    float y = std::stof(al.substr(10, 10));
                    rawCoords[i] = {x, -y}; // Flip Y for page coordinates
                } catch (...) { okCoords = false; break; }
            }
            gotLayout = okCoords;
        }
    }
    if (!gotLayout) {
        // Simple fallback circular/zig-zag coordinates if external `obabel` CLI is unavailable
        for (size_t i = 0; i < frag.atoms.size(); ++i) {
            rawCoords[i] = {float(i) * 1.3f, (i % 2 == 0) ? 0.0f : -0.75f};
        }
    }

    // Compute median bond length & center coordinates
    std::vector<float> blens;
    for (const auto& fb : frag.bonds) {
        float d = distance(rawCoords[size_t(fb.a)], rawCoords[size_t(fb.b)]);
        if (d > 1e-4f) blens.push_back(d);
    }
    float med = 1.5f;
    if (!blens.empty()) {
        std::sort(blens.begin(), blens.end());
        med = blens[blens.size() / 2];
    }
    const float scale = targetBondLengthPt / std::max(0.05f, med);

    Vec2 cent{0.0f, 0.0f};
    for (const auto& rc : rawCoords) cent += rc;
    cent = cent / float(rawCoords.size());

    ChemGraph local;
    std::unordered_map<int, uint32_t> idxToAid;
    for (size_t i = 0; i < frag.atoms.size(); ++i) {
        Vec2 p = (rawCoords[i] - cent) * scale + targetCenterPt;
        uint32_t aid = local.addAtom(p, frag.atoms[i].atomicNum);
        if (Atom* ma = local.findAtomMutable(aid)) {
            ma->charge = frag.atoms[i].charge;
            ma->isotope = frag.atoms[i].isotope;
        }
        idxToAid[int(i)] = aid;
    }

    for (size_t bi = 0; bi < frag.bonds.size(); ++bi) {
        int bo = resolvedOrders[bi];
        BondOrder ord = BondOrder::Single;
        if (bo == 2) ord = BondOrder::Double;
        else if (bo >= 3) ord = BondOrder::Triple;
        local.addBond(idxToAid[frag.bonds[bi].a], idxToAid[frag.bonds[bi].b], ord, BondStereo::Plain);
    }

    outGraph = std::move(local);
    if (outFragIdxToAtomId) *outFragIdxToAtomId = std::move(idxToAid);
    return true;
}

// Closed-loop CIP stereo enforcement on 2D `ChemGraph`!
static void enforceStereoSpecsOnGraph(ChemGraph& graph,
                                      const FragBuilder& frag,
                                      const std::unordered_map<int, uint32_t>& idxToAid,
                                      const std::vector<StereoSpecItem>& specs) {
    if (specs.empty() || graph.atoms().empty()) return;

    auto subtreeAtomsAcrossBond = [&](uint32_t keepSideAtom, uint32_t moveRootAtom) {
        std::vector<uint32_t> visited;
        std::unordered_set<uint32_t> seen;
        seen.insert(keepSideAtom);
        seen.insert(moveRootAtom);
        visited.push_back(moveRootAtom);
        for (size_t qi = 0; qi < visited.size(); ++qi) {
            uint32_t cur = visited[qi];
            for (uint32_t nb : graph.neighborAtoms(cur)) {
                if (!seen.count(nb)) {
                    seen.insert(nb);
                    visited.push_back(nb);
                }
            }
        }
        // If `keepSideAtom` was reachable via a cycle, do not reflect!
        for (uint32_t v : visited) {
            if (v != moveRootAtom) {
                for (uint32_t nb : graph.neighborAtoms(v)) {
                    if (nb == keepSideAtom) return std::vector<uint32_t>{};
                }
            }
        }
        return visited;
    };

    for (const auto& sp : specs) {
        const char want = static_cast<char>(std::toupper(static_cast<unsigned char>(sp.descriptor)));
        if (want == 'E' || want == 'Z') {
            uint32_t targetBondId = 0;
            if (!sp.locant.empty()) {
                int fIdx = frag.resolveLocant(sp.locant);
                auto itA = idxToAid.find(fIdx);
                if (itA != idxToAid.end()) {
                    for (uint32_t bid : graph.incidentBonds(itA->second)) {
                        const Bond* b = graph.findBond(bid);
                        if (b && b->order == BondOrder::Double) {
                            targetBondId = bid;
                            break;
                        }
                    }
                }
            }
            if (targetBondId == 0) {
                for (const auto& b : graph.bonds()) {
                    if (b.order == BondOrder::Double && !IoChemBridge::perceiveBondCIP(graph, b.id).empty()) {
                        targetBondId = b.id;
                        break;
                    }
                }
            }
            if (targetBondId == 0) continue;
            const std::string wantStr = (want == 'E') ? "(E)" : "(Z)";
            std::string cur = IoChemBridge::perceiveBondCIP(graph, targetBondId);
            if (cur == wantStr) continue;

            const Bond* dbl = graph.findBond(targetBondId);
            if (!dbl) continue;
            const Atom* aA = graph.findAtom(dbl->atomA);
            const Atom* aB = graph.findAtom(dbl->atomB);
            if (!aA || !aB) continue;

            // Reflect all exocyclic substituents attached to `atomB` across the line `aA->pos .. aB->pos`!
            std::vector<uint32_t> toReflect;
            bool cyclicBlocked = false;
            for (uint32_t nb : graph.neighborAtoms(dbl->atomB)) {
                if (nb == dbl->atomA) continue;
                auto sub = subtreeAtomsAcrossBond(dbl->atomB, nb);
                if (sub.empty()) { cyclicBlocked = true; break; }
                toReflect.insert(toReflect.end(), sub.begin(), sub.end());
            }
            if (!cyclicBlocked && !toReflect.empty()) {
                Vec2 p0 = aA->pos;
                Vec2 dir = (aB->pos - aA->pos).normalized();
                for (uint32_t aid : toReflect) {
                    if (Atom* ma = graph.findAtomMutable(aid)) {
                        Vec2 rel = ma->pos - p0;
                        float proj = rel.dot(dir);
                        Vec2 parallel = dir * proj;
                        Vec2 perp = rel - parallel;
                        ma->pos = p0 + parallel - perp;
                    }
                }
            }
        } else if (want == 'R' || want == 'S') {
            uint32_t targetAtomId = 0;
            if (!sp.locant.empty()) {
                int fIdx = frag.resolveLocant(sp.locant);
                auto itA = idxToAid.find(fIdx);
                if (itA != idxToAid.end()) targetAtomId = itA->second;
            }
            if (targetAtomId == 0) {
                for (const auto& a : graph.atoms()) {
                    if (a.atomicNumber == 6 && graph.neighborAtoms(a.id).size() >= 3 && graph.bondOrderSum(a.id) == int(graph.neighborAtoms(a.id).size())) {
                        // Candidate sp3 stereocenter
                        targetAtomId = a.id;
                        // Test if wedging makes it CIP-active
                        auto inc = graph.incidentBonds(a.id);
                        if (!inc.empty()) {
                            if (Bond* tb = graph.findBondMutable(inc[0])) {
                                BondStereo oldSt = tb->stereo;
                                uint32_t oldA = tb->atomA, oldB = tb->atomB;
                                tb->atomA = a.id;
                                tb->atomB = (oldA == a.id) ? oldB : oldA;
                                tb->stereo = BondStereo::SolidWedge;
                                std::string cip = IoChemBridge::perceiveAtomCIP(graph, a.id);
                                tb->atomA = oldA;
                                tb->atomB = oldB;
                                tb->stereo = oldSt;
                                if (!cip.empty()) break;
                            }
                        }
                        targetAtomId = 0;
                    }
                }
            }
            if (targetAtomId == 0) continue;

            // Choose best single bond incident to `targetAtomId` (prefer smallest non-ring terminal substituent!)
            uint32_t bestBondId = 0;
            size_t bestSubSize = ~size_t(0);
            for (uint32_t bid : graph.incidentBonds(targetAtomId)) {
                const Bond* b = graph.findBond(bid);
                if (!b || b->order != BondOrder::Single) continue;
                uint32_t nb = (b->atomA == targetAtomId) ? b->atomB : b->atomA;
                auto sub = subtreeAtomsAcrossBond(targetAtomId, nb);
                size_t score = sub.empty() ? 100000 : sub.size();
                if (score < bestSubSize) {
                    bestSubSize = score;
                    bestBondId = bid;
                }
            }
            if (bestBondId == 0) continue;

            Bond* wb = graph.findBondMutable(bestBondId);
            if (!wb) continue;
            uint32_t otherAtom = (wb->atomA == targetAtomId) ? wb->atomB : wb->atomA;
            wb->atomA = targetAtomId;
            wb->atomB = otherAtom;
            wb->stereo = BondStereo::SolidWedge;

            const std::string wantStr = (want == 'R') ? "(R)" : "(S)";
            std::string cip = IoChemBridge::perceiveAtomCIP(graph, targetAtomId);
            if (cip != wantStr) {
                wb->stereo = BondStereo::HashedWedge;
            }
        }
    }
}

// ============================================================================
// 4. Recursive Systematic & Functional-Class IUPAC Parser (`Name -> FragBuilder`)
// ============================================================================

static void extractLeadingStereoPrefix(std::string& name, std::vector<StereoSpecItem>& outSpecs) {
    std::string s = trimAscii(name);
    while (!s.empty() && s[0] == '(') {
        size_t close = s.find(')');
        if (close == std::string::npos || close + 1 >= s.size() || s[close + 1] != '-') break;
        std::string inside = s.substr(1, close - 1);
        // Check if every comma-separated token inside `(...)` is a stereodescriptor (`R`, `S`, `E`, `Z`, `2R`, `3'S`, `+`, `-`, `±`)
        auto parts = splitChar(inside, ',');
        bool allStereo = !parts.empty();
        std::vector<StereoSpecItem> parsed;
        for (const auto& rawP : parts) {
            std::string p = trimAscii(rawP);
            if (p == "+" || p == "-" || p == "\xC2\xB1" || p == "+/-") continue;
            if (p.empty()) { allStereo = false; break; }
            char last = p.back();
            char up = static_cast<char>(std::toupper(static_cast<unsigned char>(last)));
            if (up != 'R' && up != 'S' && up != 'E' && up != 'Z') {
                allStereo = false;
                break;
            }
            std::string loc = trimAscii(p.substr(0, p.size() - 1));
            for (char lc : loc) {
                if (!std::isalnum(static_cast<unsigned char>(lc)) && lc != '\'') {
                    allStereo = false;
                    break;
                }
            }
            if (!allStereo) break;
            parsed.push_back({loc, up});
        }
        if (!allStereo) break;
        outSpecs.insert(outSpecs.end(), parsed.begin(), parsed.end());
        s = trimAscii(s.substr(close + 2));
    }
    // Strip rac- / rel- / dl- prefixes if present
    std::string low = toLowerAscii(s);
    for (std::string_view pfx : {"rac-", "rel-", "dl-", "(+-)-"}) {
        if (startsWith(low, pfx)) {
            s = trimAscii(s.substr(pfx.size()));
            break;
        }
    }
    name = s;
}

// Forward declaration for mutual recursion
static bool parseSubstitutiveWord(const std::string& rawWord,
                                  bool asSubstituent,
                                  FragBuilder& outFrag,
                                  std::vector<StereoSpecItem>& ioStereoSpecs);

static bool peelMultiplierPrefix(std::string_view s, int& outMult, size_t& outConsumed, bool requireParenForGroup) {
    static const std::pair<std::string_view, int> kGroupMults[] = {
        {"decakis", 10}, {"nonakis", 9}, {"octakis", 8}, {"heptakis", 7}, {"hexakis", 6},
        {"pentakis", 5}, {"tetrakis", 4}, {"tris", 3}, {"bis", 2}
    };
    for (const auto& [gm, val] : kGroupMults) {
        if (startsWith(s, gm) && s.size() > gm.size()) {
            if (!requireParenForGroup || s[gm.size()] == '(' || s[gm.size()] == '[') {
                outMult = val;
                outConsumed = gm.size();
                return true;
            }
        }
    }
    static const std::pair<std::string_view, int> kBasicMults[] = {
        {"dodeca", 12}, {"undeca", 11}, {"deca", 10}, {"dec", 10},
        {"nona", 9}, {"non", 9}, {"octa", 8}, {"oct", 8},
        {"hepta", 7}, {"hept", 7}, {"hexa", 6}, {"hex", 6},
        {"penta", 5}, {"pent", 5}, {"tetra", 4}, {"tetr", 4},
        {"tri", 3}, {"di", 2}
    };
    for (const auto& [bm, val] : kBasicMults) {
        if (startsWith(s, bm) && s.size() > bm.size()) {
            outMult = val;
            outConsumed = bm.size();
            return true;
        }
    }
    return false;
}

static size_t findMatchingBracket(std::string_view s, size_t openPos) {
    if (openPos >= s.size()) return std::string_view::npos;
    char openCh = s[openPos];
    char closeCh = (openCh == '(') ? ')' : (openCh == '[' ? ']' : '}');
    int depth = 0;
    for (size_t i = openPos; i < s.size(); ++i) {
        if (s[i] == openCh) depth++;
        else if (s[i] == closeCh) {
            depth--;
            if (depth == 0) return i;
        }
    }
    return std::string_view::npos;
}

// Builds a root parent skeleton (`FragBuilder`) from a parent stem string (`but`, `cyclohex`, `benzen`, `1,1'-biphenyl`, `bicyclo[2.2.1]hept`, `spiro[4.5]dec`, etc.)
static bool instantiateParentSkeleton(const std::string& rawStem, FragBuilder& outFrag, bool& outIsCyclic) {
    outIsCyclic = false;
    std::string stem = toLowerAscii(trimAscii(rawStem));
    if (stem.empty()) return false;

    // Strip optional indicated hydrogen prefix (`1h-`, `2h-`, `9h-`) and record it
    std::string indicatedHLoc;
    if (stem.size() > 3 && std::isdigit(static_cast<unsigned char>(stem[0]))) {
        size_t hp = 0;
        while (hp < stem.size() && (std::isdigit(static_cast<unsigned char>(stem[hp])) || stem[hp] == 'a' || stem[hp] == 'b')) ++hp;
        if (hp + 1 < stem.size() && stem[hp] == 'h' && stem[hp + 1] == '-') {
            indicatedHLoc = stem.substr(0, hp);
            stem = stem.substr(hp + 2);
        }
    }

    // Strip surrounding brackets on `[1,1'-biphenyl]`
    if (stem.size() > 2 && stem.front() == '[' && stem.back() == ']') {
        stem = stem.substr(1, stem.size() - 2);
    }

    // 1. Ring assembly: `1,1'-biphenyl` / `biphenyl`
    if (stem == "1,1'-biphenyl" || stem == "biphenyl" || stem == "1,1'-biphen" || stem == "biphen") {
        outIsCyclic = true;
        buildFragFromSmiles("c1(-c2ccccc2)ccccc1", "1/1'/2'/3'/4'/5'/6'/2/3/4/5/6", outFrag);
        return true;
    }

    // 2. Von Baeyer bridged system: `bicyclo[a.b.c]<alkaneStem>`
    if (startsWith(stem, "bicyclo[")) {
        size_t close = stem.find(']', 8);
        if (close != std::string::npos) {
            auto nums = splitChar(stem.substr(8, close - 8), '.');
            std::string tailStem = stem.substr(close + 1);
            int totalC = 0;
            for (const auto& [ak, len] : alkaneStemsTable()) {
                if (tailStem == ak) { totalC = len; break; }
            }
            if (nums.size() == 3) {
                int a = std::atoi(nums[0].c_str());
                int b = std::atoi(nums[1].c_str());
                int c = std::atoi(nums[2].c_str());
                int n = a + b + c + 2;
                if (a >= 0 && b >= 0 && c >= 0 && n >= 4 && (totalC == 0 || totalC == n)) {
                    outIsCyclic = true;
                    outFrag = FragBuilder{};
                    for (int i = 0; i < n; ++i) {
                        outFrag.addAtom(6);
                        outFrag.mapLocant(std::to_string(i + 1), i);
                    }
                    const int bh1 = 0;
                    const int bh2 = a + 1;
                    // Bridge a: 1 - 2 - ... - (a+1) - (a+2)
                    int prev = bh1;
                    for (int k = 1; k <= a; ++k) {
                        outFrag.addOrSetBond(prev, k, 1);
                        prev = k;
                    }
                    outFrag.addOrSetBond(prev, bh2, 1);
                    // Bridge b: (a+2) - (a+3) - ... - (a+b+1) - 1
                    prev = bh2;
                    for (int k = 1; k <= b; ++k) {
                        int v = bh2 + k;
                        outFrag.addOrSetBond(prev, v, 1);
                        prev = v;
                    }
                    outFrag.addOrSetBond(prev, bh1, 1);
                    // Bridge c: IUPAC P-23.2.3 numbers from bridgehead 1 -> (a+b+3) -> ... -> (a+2)
                    if (c > 0) {
                        prev = bh1;
                        for (int k = 1; k <= c; ++k) {
                            int v = a + b + 1 + k;
                            outFrag.addOrSetBond(prev, v, 1);
                            prev = v;
                        }
                        outFrag.addOrSetBond(prev, bh2, 1);
                    }
                    return true;
                }
            }
        }
    }

    // 3. Monospiro system: `spiro[a.b]<alkaneStem>`
    if (startsWith(stem, "spiro[")) {
        size_t close = stem.find(']', 6);
        if (close != std::string::npos) {
            auto nums = splitChar(stem.substr(6, close - 6), '.');
            if (nums.size() == 2) {
                int a = std::atoi(nums[0].c_str());
                int b = std::atoi(nums[1].c_str());
                int n = a + b + 1;
                if (a >= 2 && b >= 2 && n <= 40) {
                    outIsCyclic = true;
                    outFrag = FragBuilder{};
                    for (int i = 0; i < n; ++i) {
                        outFrag.addAtom(6);
                        outFrag.mapLocant(std::to_string(i + 1), i);
                    }
                    int spiroIdx = a; // 1-based locant `a+1`
                    // Ring A: spiroIdx - 0 - 1 - ... - (a-1) - spiroIdx
                    outFrag.addOrSetBond(spiroIdx, 0, 1);
                    for (int i = 0; i + 1 < a; ++i) outFrag.addOrSetBond(i, i + 1, 1);
                    outFrag.addOrSetBond(a - 1, spiroIdx, 1);
                    // Ring B: spiroIdx - (a+1) - ... - (a+b) - spiroIdx
                    outFrag.addOrSetBond(spiroIdx, a + 1, 1);
                    for (int i = a + 1; i + 1 < n; ++i) outFrag.addOrSetBond(i, i + 1, 1);
                    outFrag.addOrSetBond(n - 1, spiroIdx, 1);
                    return true;
                }
            }
        }
    }

    // 4. `cyclo<alkaneStem>` monocycle (`cycloprop`..`cyclotriacont`)
    if (startsWith(stem, "cyclo")) {
        std::string sub = stem.substr(5);
        for (const auto& [ak, len] : alkaneStemsTable()) {
            if (sub == ak && len >= 3) {
                outIsCyclic = true;
                outFrag = FragBuilder{};
                for (int i = 0; i < len; ++i) {
                    outFrag.addAtom(6);
                    outFrag.mapLocant(std::to_string(i + 1), i);
                }
                for (int i = 0; i < len; ++i) {
                    outFrag.addOrSetBond(i, (i + 1) % len, 1);
                }
                return true;
            }
        }
    }

    // 5. Acyclic alkane stems (`meth`..`triacont`) — evaluated ahead of lexicon ring stems so
    // `pent`/`hex` never collide with `pente`/`hexe` monosaccharide ring entries!
    for (const auto& [ak, len] : alkaneStemsTable()) {
        if (stem == ak || (len >= 4 && stem == ak + "a")) {
            outIsCyclic = false;
            outFrag = FragBuilder{};
            for (int i = 0; i < len; ++i) {
                outFrag.addAtom(6);
                outFrag.mapLocant(std::to_string(i + 1), i);
            }
            for (int i = 0; i + 1 < len; ++i) {
                outFrag.addOrSetBond(i, i + 1, 1);
            }
            return true;
        }
    }

    // 6. Lexicon ring stems (`benzen`, `pyridin`, `naphthalen`, `benzo[b]thiophen`, `1,4-dioxan`, `oxolan`, etc.)
    const auto& db = lexiconDB();
    for (const std::string& cand : {stem,
                                    endsWith(stem, "e") ? stem.substr(0, stem.size() - 1) : (stem + "e")}) {
        auto rit = db.rings.find(cand);
        if (rit != db.rings.end()) {
            outIsCyclic = true;
            return buildFragFromSmiles(rit->second.smiles, rit->second.slashLabels, outFrag);
        }
    }

    return false;
}

struct SuffixRuleSpec {
    std::string suffix;
    int kind = 0; // see switch below
    int defaultCount = 1;
};

static bool applyUnsaturationAndSuffix(FragBuilder& frag,
                                       bool isCyclic,
                                       bool asSubstituent,
                                       std::string_view tailRaw) {
    std::string tail = toLowerAscii(trimAscii(tailRaw));
    while (!tail.empty() && tail.front() == '-') tail.erase(tail.begin());
    if (tail.empty()) {
        if (asSubstituent && !frag.atoms.empty()) frag.attachAtom = 0;
        return true;
    }

    auto parseLeadingLocantsAndMult = [](std::string& s, std::vector<std::string>& locs, int& mult) {
        locs.clear();
        mult = 1;
        while (!s.empty() && s.front() == '-') s.erase(s.begin());
        size_t hy = s.find('-');
        if (hy != std::string::npos) {
            std::string head = s.substr(0, hy);
            bool looksLoc = !head.empty();
            for (char c : head) {
                if (!std::isdigit(static_cast<unsigned char>(c)) && c != ',' && c != '\'' && c != 'n' && c != 'a' && c != 'b') {
                    looksLoc = false;
                    break;
                }
            }
            if (looksLoc && std::any_of(head.begin(), head.end(), [](unsigned char c) { return std::isdigit(c) || c == 'n'; })) {
                locs = splitChar(head, ',');
                s = s.substr(hy + 1);
            }
        }
        int pm = 1;
        size_t consumed = 0;
        if (peelMultiplierPrefix(s, pm, consumed, false)) {
            // Only peel if followed by a known unsaturation or suffix keyword!
            std::string rem = s.substr(consumed);
            static const char* const kKnownAfterMult[] = {
                "en", "yn", "oic acid", "carboxylic acid", "sulfonic acid", "boronic acid",
                "amide", "carboxamide", "nitrile", "carbonitrile", "al", "carbaldehyde",
                "one", "thione", "ol", "thiol", "amine", "yl"
            };
            for (const char* kw : kKnownAfterMult) {
                if (startsWith(rem, kw)) {
                    mult = pm;
                    s = rem;
                    break;
                }
            }
        }
    };

    // Step 1: Consume chain/ring saturation or unsaturation infixes (`an`, `ane`, `[loc-]en`, `[loc-]yn`)
    if (startsWith(tail, "ane") && tail.size() == 3) {
        return !asSubstituent;
    }
    if (startsWith(tail, "an") && (tail.size() == 2 || tail[2] == '-' || tail.substr(2) == "oic acid" ||
                                   tail.substr(2) == "oate" || tail.substr(2) == "amide" ||
                                   tail.substr(2) == "nitrile" || tail.substr(2) == "al" ||
                                   tail.substr(2) == "ol" || tail.substr(2) == "one" ||
                                   tail.substr(2) == "amine" || tail.substr(2) == "thiol" ||
                                   tail.substr(2) == "oyl chloride" || tail.substr(2) == "yl")) {
        tail = tail.substr(2);
    } else {
        // Consume zero, one, or two unsaturation blocks (`en` then `yn`)
        for (int pass = 0; pass < 2; ++pass) {
            std::string probe = tail;
            std::vector<std::string> uLocs;
            int uMult = 1;
            parseLeadingLocantsAndMult(probe, uLocs, uMult);
            int bondOrd = 0;
            size_t kwLen = 0;
            if (startsWith(probe, "ene") && probe.size() == 3) { bondOrd = 2; kwLen = 3; }
            else if (startsWith(probe, "en")) { bondOrd = 2; kwLen = 2; }
            else if (startsWith(probe, "yne") && probe.size() == 3) { bondOrd = 3; kwLen = 3; }
            else if (startsWith(probe, "yn")) { bondOrd = 3; kwLen = 2; }

            if (bondOrd == 0) break;
            std::string after = probe.substr(kwLen);
            if (!after.empty() && after[0] == 'e' && after.size() == 1) after.clear();
            // Verify `after` is valid continuation (empty, `-...`, `oic`, `al`, `ol`, `one`, `amide`, `nitrile`, `yl`, `amine`)
            if (!after.empty() && after[0] != '-' && !startsWith(after, "oic") && !startsWith(after, "oate") &&
                !startsWith(after, "al") && !startsWith(after, "ol") && !startsWith(after, "one") &&
                !startsWith(after, "amide") && !startsWith(after, "nitrile") && !startsWith(after, "yl") &&
                !startsWith(after, "amine") && !startsWith(after, "oyl")) {
                break;
            }
            if (uLocs.empty()) uLocs.push_back("1");
            for (const auto& ls : uLocs) {
                int u = frag.resolveLocant(ls);
                int n = int(frag.atoms.size());
                int v = (isCyclic && u == n - 1) ? 0 : (u + 1);
                if (u >= 0 && v >= 0 && v < n) frag.addOrSetBond(u, v, bondOrd);
            }
            tail = after;
        }
    }

    while (!tail.empty() && tail.front() == '-') tail.erase(tail.begin());
    if (tail.empty() || tail == "e") return !asSubstituent;

    std::vector<std::string> sLocs;
    int sMult = 1;
    parseLeadingLocantsAndMult(tail, sLocs, sMult);

    auto getTargetAtoms = [&](bool preferTermini) {
        std::vector<int> res;
        if (!sLocs.empty()) {
            for (const auto& l : sLocs) res.push_back(frag.resolveLocant(l));
        } else if (preferTermini && sMult == 2 && !frag.atoms.empty()) {
            res.push_back(0);
            res.push_back(int(frag.atoms.size()) - 1);
        } else {
            for (int k = 0; k < sMult; ++k) {
                res.push_back((k == 0 || frag.atoms.empty()) ? 0 : std::min(k, int(frag.atoms.size()) - 1));
            }
        }
        return res;
    };

    if (asSubstituent) {
        if (tail == "yl") {
            auto pts = getTargetAtoms(false);
            frag.attachAtom = pts.empty() ? 0 : pts[0];
            frag.attachOrder = 1;
            return true;
        }
        if (tail == "ylidene") {
            auto pts = getTargetAtoms(false);
            frag.attachAtom = pts.empty() ? 0 : pts[0];
            frag.attachOrder = 2;
            return true;
        }
        if (tail == "ylidyne") {
            auto pts = getTargetAtoms(false);
            frag.attachAtom = pts.empty() ? 0 : pts[0];
            frag.attachOrder = 3;
            return true;
        }
        if (tail == "yloxy" || tail == "oxy") {
            auto pts = getTargetAtoms(false);
            int cIdx = pts.empty() ? 0 : pts[0];
            int oIdx = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oIdx, 1);
            frag.attachAtom = oIdx;
            frag.attachOrder = 1;
            return true;
        }
        if (tail == "ylamino") {
            auto pts = getTargetAtoms(false);
            int cIdx = pts.empty() ? 0 : pts[0];
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(cIdx, nIdx, 1);
            frag.mapLocant("N", nIdx);
            frag.attachAtom = nIdx;
            frag.attachOrder = 1;
            return true;
        }
        if (tail == "oyl") {
            int cIdx = 0;
            int oIdx = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oIdx, 2);
            frag.attachAtom = cIdx;
            frag.attachOrder = 1;
            return true;
        }
        return false;
    }

    // Molecule principal suffixes
    if (tail == "oic acid") {
        for (int cIdx : getTargetAtoms(true)) {
            int oDbl = frag.addAtom(8);
            int oOh = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, oOh, 1);
            frag.carboxylOhAtoms.push_back(oOh);
        }
        return true;
    }
    if (tail == "carboxylic acid") {
        for (int rIdx : getTargetAtoms(false)) {
            int cIdx = frag.addAtom(6);
            int oDbl = frag.addAtom(8);
            int oOh = frag.addAtom(8);
            frag.addOrSetBond(rIdx, cIdx, 1);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, oOh, 1);
            frag.carboxylOhAtoms.push_back(oOh);
        }
        return true;
    }
    if (tail == "oate") {
        for (int cIdx : getTargetAtoms(true)) {
            int oDbl = frag.addAtom(8);
            int oNeg = frag.addAtom(8, -1);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, oNeg, 1);
            frag.carboxylOhAtoms.push_back(oNeg);
        }
        return true;
    }
    if (tail == "carboxylate") {
        for (int rIdx : getTargetAtoms(false)) {
            int cIdx = frag.addAtom(6);
            int oDbl = frag.addAtom(8);
            int oNeg = frag.addAtom(8, -1);
            frag.addOrSetBond(rIdx, cIdx, 1);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, oNeg, 1);
            frag.carboxylOhAtoms.push_back(oNeg);
        }
        return true;
    }
    if (tail == "sulfonic acid") {
        for (int rIdx : getTargetAtoms(false)) {
            int sIdx = frag.addAtom(16);
            int o1 = frag.addAtom(8), o2 = frag.addAtom(8), o3 = frag.addAtom(8);
            frag.addOrSetBond(rIdx, sIdx, 1);
            frag.addOrSetBond(sIdx, o1, 2);
            frag.addOrSetBond(sIdx, o2, 2);
            frag.addOrSetBond(sIdx, o3, 1);
        }
        return true;
    }
    if (tail == "boronic acid") {
        for (int rIdx : getTargetAtoms(false)) {
            int bIdx = frag.addAtom(5);
            int o1 = frag.addAtom(8), o2 = frag.addAtom(8);
            frag.addOrSetBond(rIdx, bIdx, 1);
            frag.addOrSetBond(bIdx, o1, 1);
            frag.addOrSetBond(bIdx, o2, 1);
        }
        return true;
    }
    if (tail == "amide") {
        for (int cIdx : getTargetAtoms(true)) {
            int oDbl = frag.addAtom(8);
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, nIdx, 1);
            frag.mapLocant("N", nIdx);
        }
        return true;
    }
    if (tail == "carboxamide") {
        for (int rIdx : getTargetAtoms(false)) {
            int cIdx = frag.addAtom(6);
            int oDbl = frag.addAtom(8);
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(rIdx, cIdx, 1);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.addOrSetBond(cIdx, nIdx, 1);
            frag.mapLocant("N", nIdx);
        }
        return true;
    }
    if (tail == "nitrile") {
        for (int cIdx : getTargetAtoms(true)) {
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(cIdx, nIdx, 3);
        }
        return true;
    }
    if (tail == "carbonitrile") {
        for (int rIdx : getTargetAtoms(false)) {
            int cIdx = frag.addAtom(6);
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(rIdx, cIdx, 1);
            frag.addOrSetBond(cIdx, nIdx, 3);
        }
        return true;
    }
    if (tail == "al") {
        for (int cIdx : getTargetAtoms(true)) {
            int oDbl = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oDbl, 2);
        }
        return true;
    }
    if (tail == "carbaldehyde" || tail == "carboxaldehyde") {
        for (int rIdx : getTargetAtoms(false)) {
            int cIdx = frag.addAtom(6);
            int oDbl = frag.addAtom(8);
            frag.addOrSetBond(rIdx, cIdx, 1);
            frag.addOrSetBond(cIdx, oDbl, 2);
        }
        return true;
    }
    if (tail == "one") {
        for (int cIdx : getTargetAtoms(false)) {
            int oDbl = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oDbl, 2);
            frag.atoms[size_t(cIdx)].aromatic = false;
        }
        return true;
    }
    if (tail == "thione") {
        for (int cIdx : getTargetAtoms(false)) {
            int sDbl = frag.addAtom(16);
            frag.addOrSetBond(cIdx, sDbl, 2);
            frag.atoms[size_t(cIdx)].aromatic = false;
        }
        return true;
    }
    if (tail == "ol") {
        for (int cIdx : getTargetAtoms(false)) {
            int oIdx = frag.addAtom(8);
            frag.addOrSetBond(cIdx, oIdx, 1);
        }
        return true;
    }
    if (tail == "thiol") {
        for (int cIdx : getTargetAtoms(false)) {
            int sIdx = frag.addAtom(16);
            frag.addOrSetBond(cIdx, sIdx, 1);
        }
        return true;
    }
    if (tail == "amine") {
        for (int cIdx : getTargetAtoms(false)) {
            int nIdx = frag.addAtom(7);
            frag.addOrSetBond(cIdx, nIdx, 1);
            frag.mapLocant("N", nIdx);
        }
        return true;
    }
    for (const auto& [halWord, zHal] : std::array<std::pair<std::string_view, uint8_t>, 4>{
             {{"oyl fluoride", 9}, {"oyl chloride", 17}, {"oyl bromide", 35}, {"oyl iodide", 53}}}) {
        if (tail == halWord) {
            for (int cIdx : getTargetAtoms(true)) {
                int oDbl = frag.addAtom(8);
                int xIdx = frag.addAtom(zHal);
                frag.addOrSetBond(cIdx, oDbl, 2);
                frag.addOrSetBond(cIdx, xIdx, 1);
            }
            return true;
        }
    }
    for (const auto& [halWord, zHal] : std::array<std::pair<std::string_view, uint8_t>, 4>{
             {{"carbonyl fluoride", 9}, {"carbonyl chloride", 17}, {"carbonyl bromide", 35}, {"carbonyl iodide", 53}}}) {
        if (tail == halWord) {
            for (int rIdx : getTargetAtoms(false)) {
                int cIdx = frag.addAtom(6);
                int oDbl = frag.addAtom(8);
                int xIdx = frag.addAtom(zHal);
                frag.addOrSetBond(rIdx, cIdx, 1);
                frag.addOrSetBond(cIdx, oDbl, 2);
                frag.addOrSetBond(cIdx, xIdx, 1);
            }
            return true;
        }
    }
    return false;
}

// Lookup or recursively parse a single substituent unit (`chloro`, `methyl`, `4-methoxyphenyl`, `2-chloroethyl`, `4'-methoxy-[1,1'-biphenyl]-4-yl`)
static bool parseSingleSubstituentUnit(const std::string& rawSub, FragBuilder& outSub) {
    std::string s = trimAscii(rawSub);
    while (s.size() >= 2 && ((s.front() == '(' && s.back() == ')' && findMatchingBracket(s, 0) == s.size() - 1) ||
                             (s.front() == '[' && s.back() == ']' && findMatchingBracket(s, 0) == s.size() - 1 &&
                              toLowerAscii(s) != "[1,1'-biphenyl]"))) {
        s = trimAscii(s.substr(1, s.size() - 2));
    }
    std::vector<StereoSpecItem> dummyStereo;
    extractLeadingStereoPrefix(s, dummyStereo);

    std::string low = toLowerAscii(s);
    const auto& db = lexiconDB();
    auto sit = db.substituents.find(low);
    if (sit != db.substituents.end()) {
        return buildFragFromSmiles(sit->second.smiles, sit->second.slashLabels, outSub, sit->second.attachIdx, sit->second.bondOrder);
    }
    auto ait = db.substAliases.find(low);
    if (ait != db.substAliases.end()) {
        auto sit2 = db.substituents.find(ait->second);
        if (sit2 != db.substituents.end()) {
            return buildFragFromSmiles(sit2->second.smiles, sit2->second.slashLabels, outSub, sit2->second.attachIdx, sit2->second.bondOrder);
        }
        return parseSubstitutiveWord(ait->second, true, outSub, dummyStereo);
    }
    // `<alkyl>oxy` / `<alkyl>amino` / `<alkyl>carbonyl`
    if (endsWith(low, "oxy") && low.size() > 4) {
        FragBuilder inner;
        if (parseSingleSubstituentUnit(low.substr(0, low.size() - 3) + "yl", inner)) {
            int oIdx = inner.addAtom(8);
            inner.addOrSetBond(inner.attachAtom >= 0 ? inner.attachAtom : 0, oIdx, 1);
            inner.attachAtom = oIdx;
            inner.attachOrder = 1;
            outSub = std::move(inner);
            return true;
        }
    }
    return parseSubstitutiveWord(s, true, outSub, dummyStereo);
}

// Parse and attach all prefixes in `prefixStr` (`"1,4-bis(2-chloroethyl)"`, `"4-chloro-4'-methyl"`, `"N,N-dimethyl"`) onto `hostFrag`
static bool applyPrefixSubstituents(const std::string& rawPrefix, FragBuilder& hostFrag) {
    std::string s = trimAscii(rawPrefix);
    size_t pos = 0;
    const auto& db = lexiconDB();

    while (pos < s.size()) {
        while (pos < s.size() && (s[pos] == '-' || s[pos] == ' ')) ++pos;
        if (pos >= s.size()) break;

        // 1. Optional locant list `<loc1>,<loc2>-` (only at bracket depth 0!)
        std::vector<std::string> locs;
        {
            size_t scan = pos;
            int depth = 0;
            size_t hyPos = std::string::npos;
            while (scan < s.size()) {
                char c = s[scan];
                if (c == '(' || c == '[' || c == '{') depth++;
                else if (c == ')' || c == ']' || c == '}') depth--;
                else if (c == '-' && depth == 0) {
                    hyPos = scan;
                    break;
                }
                scan++;
            }
            if (hyPos != std::string::npos) {
                std::string head = s.substr(pos, hyPos - pos);
                std::string hlow = toLowerAscii(head);
                if (hlow == "sec" || hlow == "tert" || hlow == "t" || (hlow == "n" && startsWith(toLowerAscii(s.substr(hyPos + 1)), "butyl"))) {
                    // Part of `tert-butyl` / `sec-butyl`, NOT a locant!
                } else {
                    auto candLocs = splitChar(head, ',');
                    bool validLocs = !candLocs.empty();
                    for (const auto& cl : candLocs) {
                        std::string tl = trimAscii(cl);
                        if (tl.empty()) { validLocs = false; break; }
                        std::string tlow = toLowerAscii(tl);
                        if (tlow == "o" || tlow == "m" || tlow == "p" || tlow == "ortho" || tlow == "meta" ||
                            tlow == "para" || tlow == "n" || tlow == "n'" || tlow == "s" || tlow == "alpha" || tlow == "beta") {
                            continue;
                        }
                        for (char ch : tl) {
                            if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != '\'' && ch != 'a' && ch != 'b') {
                                validLocs = false;
                                break;
                            }
                        }
                        if (!validLocs) break;
                    }
                    if (validLocs) {
                        locs = std::move(candLocs);
                        pos = hyPos + 1;
                    }
                }
            }
        }
        if (pos >= s.size()) break;

        // 2. Optional multiplier (`di`, `tri`, `tetra`, `bis`, `tris`, `tetrakis`)
        int mult = 1;
        std::string remLow = toLowerAscii(s.substr(pos));

        // Handle `hydro` saturation prefix (`1,2,3,4-tetrahydro`, `dihydro`)
        {
            int hMult = 1;
            size_t hCons = 0;
            if (startsWith(remLow, "hydro")) {
                hCons = 5;
            } else if (peelMultiplierPrefix(remLow, hMult, hCons, false) && startsWith(remLow.substr(hCons), "hydro")) {
                hCons += 5;
            } else {
                hCons = 0;
            }
            if (hCons > 0) {
                std::unordered_set<int> satSet;
                for (const auto& l : locs) satSet.insert(hostFrag.resolveLocant(l));
                for (auto& b : hostFrag.bonds) {
                    if (satSet.count(b.a) && satSet.count(b.b)) {
                        b.order = 1;
                        hostFrag.atoms[size_t(b.a)].aromatic = false;
                        hostFrag.atoms[size_t(b.b)].aromatic = false;
                    }
                }
                pos += hCons;
                continue;
            }
        }

        // Case A: Parenthesized complex substituent `bis(...)` or `(...)`
        int pMult = 1;
        size_t pCons = 0;
        if (peelMultiplierPrefix(remLow, pMult, pCons, true) && pos + pCons < s.size() &&
            (s[pos + pCons] == '(' || s[pos + pCons] == '[')) {
            mult = pMult;
            pos += pCons;
        }
        if (pos < s.size() && (s[pos] == '(' || (s[pos] == '[' && !startsWith(toLowerAscii(s.substr(pos)), "[1,1'-biphenyl]")))) {
            size_t close = findMatchingBracket(s, pos);
            if (close == std::string_view::npos) return false;
            std::string inner = s.substr(pos + 1, close - pos - 1);
            pos = close + 1;
            // Check if followed immediately by `oxy` or `amino` (e.g. `(4-methoxyphenyl)oxy`)
            FragBuilder child;
            if (!parseSingleSubstituentUnit(inner, child)) return false;
            int count = std::max(mult, int(locs.size()));
            for (int k = 0; k < count; ++k) {
                int target = (k < int(locs.size())) ? hostFrag.resolveLocant(locs[size_t(k)], k) : hostFrag.resolveLocant("1", k);
                hostFrag.attachChild(child, target);
            }
            continue;
        }

        // Case B: Longest matching simple substituent from `db.substituents` (with optional `di/tri/tetra` multiplier)
        auto matchKnownSimpleAt = [&](std::string_view lowView, std::string& matchedKey, size_t& lenOut) -> bool {
            size_t bestLen = 0;
            std::string bestKey;
            // Check curated & lexicon substituents at `lowView`
            for (size_t l = std::min<size_t>(lowView.size(), 32); l >= 3; --l) {
                std::string sub(lowView.substr(0, l));
                if (db.substituents.count(sub) || db.substAliases.count(sub)) {
                    // Must end at end-of-prefix, `-`, or start of another substituent / locant
                    bestLen = l;
                    bestKey = std::move(sub);
                    break;
                }
            }
            if (bestLen > 0) {
                matchedKey = std::move(bestKey);
                lenOut = bestLen;
                return true;
            }
            return false;
        };

        std::string subKey;
        size_t subLen = 0;
        bool foundSimple = false;

        // If `locs.size() >= 2`, try peeling multiplier FIRST (`dimethyl` -> `di` + `methyl`, not `dimethyl`!)
        if (peelMultiplierPrefix(remLow, pMult, pCons, false)) {
            if (matchKnownSimpleAt(std::string_view(remLow).substr(pCons), subKey, subLen)) {
                if (locs.empty() || int(locs.size()) == pMult) {
                    mult = pMult;
                    pos += pCons + subLen;
                    foundSimple = true;
                }
            }
        }
        if (!foundSimple && matchKnownSimpleAt(remLow, subKey, subLen)) {
            pos += subLen;
            foundSimple = true;
        }
        if (!foundSimple) return false;

        FragBuilder child;
        if (!parseSingleSubstituentUnit(subKey, child)) return false;
        int count = std::max(mult, int(locs.size()));
        for (int k = 0; k < count; ++k) {
            int target = (k < int(locs.size())) ? hostFrag.resolveLocant(locs[size_t(k)], k) : hostFrag.resolveLocant("1", k);
            hostFrag.attachChild(child, target);
        }
    }
    return true;
}

static bool parseSubstitutiveWord(const std::string& rawWord,
                                  bool asSubstituent,
                                  FragBuilder& outFrag,
                                  std::vector<StereoSpecItem>& ioStereoSpecs) {
    std::string word = trimAscii(rawWord);
    extractLeadingStereoPrefix(word, ioStereoSpecs);
    if (word.empty()) return false;

    const std::string low = toLowerAscii(word);
    const auto& db = lexiconDB();

    if (!asSubstituent) {
        auto mit = db.molecules.find(low);
        if (mit != db.molecules.end()) {
            return buildFragFromSmiles(mit->second, "", outFrag);
        }
    } else {
        auto sit = db.substituents.find(low);
        if (sit != db.substituents.end()) {
            return buildFragFromSmiles(sit->second.smiles, sit->second.slashLabels, outFrag, sit->second.attachIdx, sit->second.bondOrder);
        }
    }

    // Rewrite retained aromatic parent endings (`benzoic acid`, `phenol`, `aniline`, `benzaldehyde`, `benzamide`, `benzonitrile`, `anisole`, `toluene`, `styrene`)
    // into canonical `benzene-...` so substituted retained parents like `4-aminobenzoic acid` or `3,5-dinitrophenol` work uniformly!
    if (!asSubstituent) {
        static const std::pair<std::string_view, std::string_view> kRetainedRewrites[] = {
            {"benzoic acid", "benzene-1-carboxylic acid"},
            {"benzoate", "benzene-1-carboxylate"},
            {"benzoyl chloride", "benzene-1-carbonyl chloride"},
            {"benzoyl bromide", "benzene-1-carbonyl bromide"},
            {"benzaldehyde", "benzene-1-carbaldehyde"},
            {"benzamide", "benzene-1-carboxamide"},
            {"benzonitrile", "benzene-1-carbonitrile"},
            {"benzenesulfonic acid", "benzene-1-sulfonic acid"},
            {"phenol", "benzene-1-ol"},
            {"thiophenol", "benzene-1-thiol"},
            {"aniline", "benzene-1-amine"},
            {"anisole", "1-methoxybenzene"},
            {"toluene", "1-methylbenzene"},
            {"styrene", "1-ethenylbenzene"},
            {"acetophenone", "1-phenylethan-1-one"},
        };
        for (const auto& [retEnd, sysEnd] : kRetainedRewrites) {
            if (endsWith(low, retEnd)) {
                std::string pfx = word.substr(0, word.size() - retEnd.size());
                // Check bracket balance in `pfx`
                int depth = 0;
                for (char c : pfx) {
                    if (c == '(' || c == '[') depth++;
                    else if (c == ')' || c == ']') depth--;
                }
                if (depth == 0) {
                    if (retEnd == "anisole" || retEnd == "toluene" || retEnd == "styrene") {
                        std::string rewritten = pfx + (pfx.empty() || pfx.back() == '-' ? "" : "-") + std::string(sysEnd);
                        return parseSubstitutiveWord(rewritten, false, outFrag, ioStereoSpecs);
                    }
                    std::string rewritten = pfx + std::string(sysEnd);
                    return parseSubstitutiveWord(rewritten, false, outFrag, ioStereoSpecs);
                }
            }
        }
    }

    // Scan all depth-0 split positions `splitPos` from left to right (preferring earliest valid root if no prefix, or exact prefix + root parse!)
    std::vector<size_t> candidateSplits;
    int depth = 0;
    for (size_t i = 0; i < word.size(); ++i) {
        if (depth == 0) candidateSplits.push_back(i);
        char c = word[i];
        if (c == '(' || c == '[' || c == '{') depth++;
        else if (c == ')' || c == ']' || c == '}') depth--;
    }

    auto tryRootAt = [&](const std::string& rootPart, FragBuilder& rootFrag) -> bool {
        std::string rlow = toLowerAscii(trimAscii(rootPart));
        while (!rlow.empty() && rlow.front() == '-') rlow.erase(rlow.begin());
        if (rlow.empty()) return false;

        // Check indicated H (`1h-imidazol...`, `9h-fluoren...`)
        size_t stemStart = 0;
        if (rlow.size() > 3 && std::isdigit(static_cast<unsigned char>(rlow[0]))) {
            size_t hp = 0;
            while (hp < rlow.size() && (std::isdigit(static_cast<unsigned char>(rlow[hp])) || rlow[hp] == 'a' || rlow[hp] == 'b')) ++hp;
            if (hp + 1 < rlow.size() && rlow[hp] == 'h' && rlow[hp + 1] == '-') {
                stemStart = hp + 2;
            }
        }

        // Gather candidate stem lengths at `rlow`
        std::vector<size_t> stemEnds;
        // 1. Bracketed `[1,1'-biphenyl]` or `1,1'-biphenyl`
        for (std::string_view bp : {"[1,1'-biphenyl]", "1,1'-biphenyl", "biphenyl"}) {
            if (startsWith(std::string_view(rlow).substr(stemStart), bp)) {
                stemEnds.push_back(stemStart + bp.size());
            }
        }
        // 2. `bicyclo[...]<alkane>` or `spiro[...]<alkane>`
        if (startsWith(std::string_view(rlow).substr(stemStart), "bicyclo[") ||
            startsWith(std::string_view(rlow).substr(stemStart), "spiro[")) {
            size_t close = rlow.find(']', stemStart);
            if (close != std::string::npos) {
                for (const auto& [ak, _] : alkaneStemsTable()) {
                    if (startsWith(std::string_view(rlow).substr(close + 1), ak)) {
                        stemEnds.push_back(close + 1 + ak.size());
                    }
                }
            }
        }
        // 3. `cyclo<alkane>`
        if (startsWith(std::string_view(rlow).substr(stemStart), "cyclo")) {
            for (const auto& [ak, len] : alkaneStemsTable()) {
                if (len >= 3 && startsWith(std::string_view(rlow).substr(stemStart + 5), ak)) {
                    stemEnds.push_back(stemStart + 5 + ak.size());
                    if (startsWith(std::string_view(rlow).substr(stemStart + 5), ak + "a")) {
                        stemEnds.push_back(stemStart + 6 + ak.size());
                    }
                }
            }
        }
        // 4. Ring stems from lexicon (check longest first)
        for (size_t len = std::min<size_t>(rlow.size() - stemStart, 28); len >= 4; --len) {
            std::string sub = rlow.substr(stemStart, len);
            if (db.rings.count(sub)) {
                stemEnds.push_back(stemStart + len);
            }
        }
        // 5. Acyclic alkane stems (`meth`..`triacont`, plus `buta`/`penta`/`hexa` before `-1,3-diene`)
        for (const auto& [ak, _] : alkaneStemsTable()) {
            if (startsWith(std::string_view(rlow).substr(stemStart), ak + "a") &&
                stemStart + ak.size() + 1 < rlow.size() && rlow[stemStart + ak.size() + 1] == '-') {
                stemEnds.push_back(stemStart + ak.size() + 1);
            }
            if (startsWith(std::string_view(rlow).substr(stemStart), ak)) {
                stemEnds.push_back(stemStart + ak.size());
            }
        }

        for (size_t se : stemEnds) {
            std::string stemStr = rlow.substr(0, se);
            std::string tailStr = rlow.substr(se);
            FragBuilder cand;
            bool isCyclic = false;
            if (!instantiateParentSkeleton(stemStr, cand, isCyclic)) continue;
            if (applyUnsaturationAndSuffix(cand, isCyclic, asSubstituent, tailStr)) {
                rootFrag = std::move(cand);
                return true;
            }
        }
        return false;
    };

    for (size_t sp : candidateSplits) {
        std::string prefixPart = word.substr(0, sp);
        std::string rootPart = word.substr(sp);
        FragBuilder candRoot;
        if (!tryRootAt(rootPart, candRoot)) continue;
        if (prefixPart.empty() || applyPrefixSubstituents(prefixPart, candRoot)) {
            outFrag = std::move(candRoot);
            return true;
        }
    }
    return false;
}

// Top-level multi-word & substitutive dispatcher (`Name -> FragBuilder`)
static bool parseChemicalNameMaster(const std::string& rawInput,
                                    FragBuilder& outFrag,
                                    std::vector<StereoSpecItem>& outStereoSpecs,
                                    std::string* outError) {
    outStereoSpecs.clear();
    std::string cleaned = normalizeChemicalInput(rawInput);
    if (cleaned.empty()) {
        if (outError) *outError = "Chemical name is empty.";
        return false;
    }

    const auto& db = lexiconDB();
    // 1. Direct full-string lexicon lookup
    {
        auto mit = db.molecules.find(toLowerAscii(cleaned));
        if (mit != db.molecules.end()) {
            return buildFragFromSmiles(mit->second, "", outFrag);
        }
    }

    // 2. Peel leading `(2R)-` / `(E)-` stereodescriptors and check lexicon or grammar
    std::string body = cleaned;
    extractLeadingStereoPrefix(body, outStereoSpecs);
    const std::string lowBody = toLowerAscii(body);
    {
        auto mit = db.molecules.find(lowBody);
        if (mit != db.molecules.end()) {
            return buildFragFromSmiles(mit->second, "", outFrag);
        }
    }

    // 3. Boronic acids: `<substituent>boronic acid` (e.g. `phenylboronic acid`, `(4-methoxyphenyl)boronic acid`)
    if (endsWith(lowBody, "boronic acid") && lowBody.size() > 12) {
        std::string subPart = trimAscii(body.substr(0, body.size() - 12));
        if (!subPart.empty() && subPart.back() == '-') subPart.pop_back();
        FragBuilder subFrag;
        if (parseSingleSubstituentUnit(subPart, subFrag)) {
            int rIdx = subFrag.attachAtom >= 0 ? subFrag.attachAtom : 0;
            int bIdx = subFrag.addAtom(5);
            int o1 = subFrag.addAtom(8), o2 = subFrag.addAtom(8);
            subFrag.addOrSetBond(rIdx, bIdx, 1);
            subFrag.addOrSetBond(bIdx, o1, 1);
            subFrag.addOrSetBond(bIdx, o2, 1);
            subFrag.attachAtom = -1;
            outFrag = std::move(subFrag);
            return true;
        }
    }

    // 4. Functional-class two-word constructions (esters, salts, functional-class alcohols/halides/ethers/anhydrides)
    {
        // Find first space at bracket depth 0
        size_t firstSpace = std::string::npos;
        int depth = 0;
        for (size_t i = 0; i < body.size(); ++i) {
            char c = body[i];
            if (c == '(' || c == '[') depth++;
            else if (c == ')' || c == ']') depth--;
            else if (c == ' ' && depth == 0) {
                firstSpace = i;
                break;
            }
        }
        if (firstSpace != std::string::npos) {
            std::string w1 = trimAscii(body.substr(0, firstSpace));
            std::string w2 = trimAscii(body.substr(firstSpace + 1));
            std::string lw1 = toLowerAscii(w1);
            std::string lw2 = toLowerAscii(w2);

            // 4a. Functional-class alcohols, halides, cyanides, azides (`isopropyl alcohol`, `benzyl bromide`, `benzoyl chloride`)
            static const std::pair<std::string_view, std::pair<uint8_t, int>> kFuncClasses[] = {
                {"alcohol", {8, 1}}, {"mercaptan", {16, 1}},
                {"fluoride", {9, 1}}, {"chloride", {17, 1}}, {"bromide", {35, 1}}, {"iodide", {53, 1}}
            };
            for (const auto& [clsWord, zInfo] : kFuncClasses) {
                if (lw2 == clsWord) {
                    FragBuilder subFrag;
                    if (parseSingleSubstituentUnit(w1, subFrag)) {
                        int port = subFrag.attachAtom >= 0 ? subFrag.attachAtom : 0;
                        int xIdx = subFrag.addAtom(zInfo.first);
                        subFrag.addOrSetBond(port, xIdx, zInfo.second);
                        subFrag.attachAtom = -1;
                        outFrag = std::move(subFrag);
                        return true;
                    }
                }
            }
            if (lw2 == "cyanide") {
                FragBuilder subFrag;
                if (parseSingleSubstituentUnit(w1, subFrag)) {
                    int port = subFrag.attachAtom >= 0 ? subFrag.attachAtom : 0;
                    int cIdx = subFrag.addAtom(6), nIdx = subFrag.addAtom(7);
                    subFrag.addOrSetBond(port, cIdx, 1);
                    subFrag.addOrSetBond(cIdx, nIdx, 3);
                    subFrag.attachAtom = -1;
                    outFrag = std::move(subFrag);
                    return true;
                }
            }

            // 4b. Symmetrical ethers (`diethyl ether`) or unsymmetrical `<sub1> <sub2> ether`
            if (endsWith(lw2, " ether") || lw2 == "ether") {
                if (lw2 == "ether" && startsWith(lw1, "di") && lw1.size() > 4) {
                    FragBuilder s1;
                    if (parseSingleSubstituentUnit(w1.substr(2), s1)) {
                        FragBuilder root;
                        int oIdx = root.addAtom(8);
                        root.attachChild(s1, oIdx);
                        root.attachChild(s1, oIdx);
                        outFrag = std::move(root);
                        return true;
                    }
                } else if (endsWith(lw2, " ether")) {
                    std::string wMid = trimAscii(w2.substr(0, w2.size() - 6));
                    FragBuilder s1, s2;
                    if (parseSingleSubstituentUnit(w1, s1) && parseSingleSubstituentUnit(wMid, s2)) {
                        FragBuilder root;
                        int oIdx = root.addAtom(8);
                        root.attachChild(s1, oIdx);
                        root.attachChild(s2, oIdx);
                        outFrag = std::move(root);
                        return true;
                    }
                }
            }

            // 4c. Esters & Alkali Carboxylate Salts (`ethyl ethanoate`, `methyl 4-aminobenzoate`, `diethyl propanedioate`, `sodium benzoate`)
            if (endsWith(lw2, "ate") && lw2.find(' ') == std::string::npos) {
                static const std::unordered_map<std::string, uint8_t> kCations = {
                    {"lithium", 3}, {"sodium", 11}, {"potassium", 19}, {"cesium", 55}, {"caesium", 55}
                };
                // Convert `<ate_word>` -> `<ic acid_word>` (`ethanoate` -> `ethanoic acid`, `benzoate` -> `benzoic acid`, `carboxylate` -> `carboxylic acid`)
                std::string acidWord;
                if (endsWith(lw2, "carboxylate")) {
                    acidWord = w2.substr(0, w2.size() - 11) + "carboxylic acid";
                } else if (endsWith(lw2, "oate")) {
                    acidWord = w2.substr(0, w2.size() - 4) + "oic acid";
                } else {
                    acidWord = w2.substr(0, w2.size() - 3) + "ic acid";
                }

                FragBuilder acidFrag;
                std::vector<StereoSpecItem> acidStereo;
                if (parseSubstitutiveWord(acidWord, false, acidFrag, acidStereo) && !acidFrag.carboxylOhAtoms.empty()) {
                    auto cit = kCations.find(lw1);
                    if (cit != kCations.end()) {
                        for (int ohIdx : acidFrag.carboxylOhAtoms) {
                            acidFrag.atoms[size_t(ohIdx)].charge = -1;
                            acidFrag.addAtom(cit->second, +1);
                        }
                        outStereoSpecs.insert(outStereoSpecs.end(), acidStereo.begin(), acidStereo.end());
                        outFrag = std::move(acidFrag);
                        return true;
                    }

                    std::string subWord = w1;
                    if (acidFrag.carboxylOhAtoms.size() == 2 && startsWith(lw1, "di") && lw1.size() > 4) {
                        subWord = w1.substr(2);
                    }
                    FragBuilder esterR;
                    if (parseSingleSubstituentUnit(subWord, esterR)) {
                        for (int ohIdx : acidFrag.carboxylOhAtoms) {
                            acidFrag.attachChild(esterR, ohIdx, 1);
                        }
                        outStereoSpecs.insert(outStereoSpecs.end(), acidStereo.begin(), acidStereo.end());
                        outFrag = std::move(acidFrag);
                        return true;
                    }
                }
            }
        }
    }

    // 5. General Substitutive IUPAC Word (`(2R)-butan-2-ol`, `1,4-bis(2-chloroethyl)benzene`, `N,N-dimethylethanamide`, etc.)
    if (parseSubstitutiveWord(body, false, outFrag, outStereoSpecs)) {
        return true;
    }

    if (outError) *outError = "Could not parse IUPAC chemical name: " + cleaned;
    return false;
}

// ============================================================================
// 5. Structure -> IUPAC Name Engine (`MolView` + Seniority + Parent Selection)
// ============================================================================

enum class FgRank : int {
    CarboxylateAnion = 1, // -C(=O)[O-]
    CarboxylicAcid   = 2, // -C(=O)OH
    SulfonicAcid     = 3, // -S(=O)(=O)OH
    Ester            = 4, // -C(=O)O-R
    AcylHalide       = 5, // -C(=O)X
    Amide            = 6, // -C(=O)NR2
    Nitrile          = 7, // -C#N
    Aldehyde         = 8, // -CH=O
    Ketone           = 9, // >C=O
    Alcohol          = 10,// -OH
    Thiol            = 11,// -SH
    BoronicAcid      = 12,// -B(OH)2
    Amine            = 13,// -NR2
    None             = 99
};

struct FgInstance {
    FgRank rank = FgRank::None;
    int anchorAtom = -1;     // Ring or chain atom to which suffix attaches (or carbonyl C if chain-mergeable)
    int charCarbon = -1;     // Characteristic carbon (for -COOH, -COOR, -COX, -CONR2, -CN, -CHO; -1 for -OH/-NH2/=O/-SO3H/-B(OH)2)
    int heteroAtom = -1;     // Main heteroatom (N of amide/amine, ester O of -COOR, halogen of -COX, O of -OH/=O)
    int esterRAtom = -1;     // First carbon/atom of ester R group bonded to `heteroAtom`
    uint8_t halideZ = 0;     // 9/17/35/53 for AcylHalide
    std::vector<int> claimedAtoms; // Functional group internal atoms (excluded from substituent branch scan)
};

struct MolView {
    struct VAtom {
        uint32_t origId = 0;
        uint8_t z = 6;
        uint8_t isotope = 0;
        int8_t charge = 0;
        int radical = 0;
        int implicitH = 0;
        std::string cip; // "R", "S", or ""
        uint64_t wlHash = 0;
    };
    struct VEdge {
        int to = 0;
        int order = 1; // 1, 2, 3
        uint32_t origBondId = 0;
        std::string cip; // "E", "Z", or ""
    };

    std::vector<VAtom> atoms;
    std::vector<std::vector<VEdge>> adj;
    std::vector<bool> inRingVertex;
    std::vector<std::vector<int>> ringBlocks; // Connected sets of ring vertices

    int bondOrder(int u, int v) const {
        if (u < 0 || v < 0 || u >= int(adj.size())) return 0;
        for (const auto& e : adj[size_t(u)]) if (e.to == v) return e.order;
        return 0;
    }

    std::string bondCip(int u, int v) const {
        if (u < 0 || v < 0 || u >= int(adj.size())) return {};
        for (const auto& e : adj[size_t(u)]) if (e.to == v) return e.cip;
        return {};
    }

    bool hasDoubleOrTripleIncident(int u) const {
        for (const auto& e : adj[size_t(u)]) if (e.order >= 2) return true;
        return false;
    }

    bool isUnsaturatedRingAtom(int u) const {
        if (!inRingVertex[size_t(u)]) return false;
        for (const auto& e : adj[size_t(u)]) {
            if (inRingVertex[size_t(e.to)] && e.order >= 2) return true;
        }
        uint8_t z = atoms[size_t(u)].z;
        if (z == 7 || z == 8 || z == 16 || z == 34) {
            int unsatRingNbrs = 0;
            for (const auto& e : adj[size_t(u)]) {
                if (!inRingVertex[size_t(e.to)]) continue;
                for (const auto& e2 : adj[size_t(e.to)]) {
                    if (inRingVertex[size_t(e2.to)] && e2.order >= 2) { unsatRingNbrs++; break; }
                }
            }
            if (unsatRingNbrs >= 2) return true;
        }
        return false;
    }
};

static MolView buildMolViewComponent(const ChemGraph& g, const std::vector<uint32_t>& compAtomIds) {
    MolView mv;
    std::unordered_map<uint32_t, int> idMap;
    mv.atoms.reserve(compAtomIds.size());
    for (uint32_t aid : compAtomIds) {
        const Atom* a = g.findAtom(aid);
        if (!a || a->nodeKind != SpecialNodeKind::StandardAtom) continue;
        int idx = int(mv.atoms.size());
        idMap[aid] = idx;
        MolView::VAtom va;
        va.origId = aid;
        va.z = a->atomicNumber;
        va.isotope = a->isotope;
        va.charge = static_cast<int8_t>(std::clamp(g.effectiveAtomCharge(aid), -4, 4));
        va.radical = g.effectiveAtomRadicalElectrons(aid);
        va.implicitH = g.implicitHydrogens(aid);
        std::string cip = IoChemBridge::perceiveAtomCIP(g, aid);
        if (cip == "(R)") va.cip = "R";
        else if (cip == "(S)") va.cip = "S";
        mv.atoms.push_back(std::move(va));
    }
    mv.adj.resize(mv.atoms.size());
    for (const auto& b : g.bonds()) {
        auto itA = idMap.find(b.atomA);
        auto itB = idMap.find(b.atomB);
        if (itA == idMap.end() || itB == idMap.end()) continue;
        int ord = 1;
        if (b.order == BondOrder::Double) ord = 2;
        else if (b.order == BondOrder::Triple) ord = 3;
        std::string bcip;
        if (ord == 2 && b.stereo != BondStereo::Wavy && b.stereo != BondStereo::CrossedDouble) {
            std::string rawCip = IoChemBridge::perceiveBondCIP(g, b.id);
            if (rawCip == "(E)") bcip = "E";
            else if (rawCip == "(Z)") bcip = "Z";
        }
        mv.adj[size_t(itA->second)].push_back({itB->second, ord, b.id, bcip});
        mv.adj[size_t(itB->second)].push_back({itA->second, ord, b.id, bcip});
    }

    // 6-round Weisfeiler-Lehman symmetry hash (100% independent of Atom::id / Bond::id!)
    const size_t n = mv.atoms.size();
    std::vector<uint64_t> h(n, 0);
    auto mix64 = [](uint64_t x) {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return x;
    };
    for (size_t i = 0; i < n; ++i) {
        const auto& a = mv.atoms[i];
        uint64_t seed = uint64_t(a.z) * 1000003ULL + uint64_t(a.isotope) * 9176ULL +
                        uint64_t(int(a.charge) + 16) * 313ULL + uint64_t(a.implicitH + 1) * 37ULL +
                        uint64_t(a.radical) * 131ULL + uint64_t(mv.adj[i].size()) * 7ULL +
                        (a.cip == "R" ? 1ULL : (a.cip == "S" ? 2ULL : 0ULL));
        h[i] = mix64(seed);
    }
    for (int iter = 0; iter < 6; ++iter) {
        std::vector<uint64_t> nextH(n, 0);
        for (size_t i = 0; i < n; ++i) {
            std::vector<uint64_t> nbrKeys;
            nbrKeys.reserve(mv.adj[i].size());
            for (const auto& e : mv.adj[i]) {
                uint64_t c = (e.cip == "E") ? 1ULL : (e.cip == "Z" ? 2ULL : 0ULL);
                nbrKeys.push_back(mix64(h[size_t(e.to)] ^ (uint64_t(e.order) * 0x9e3779b97f4a7c15ULL + c)));
            }
            std::sort(nbrKeys.begin(), nbrKeys.end());
            uint64_t acc = mix64(h[i] + 0x517cc1b727220a95ULL);
            for (uint64_t nk : nbrKeys) acc = mix64(acc ^ nk);
            nextH[i] = acc;
        }
        h = std::move(nextH);
    }
    for (size_t i = 0; i < n; ++i) {
        mv.atoms[i].wlHash = h[i];
        std::sort(mv.adj[i].begin(), mv.adj[i].end(), [&](const MolView::VEdge& a, const MolView::VEdge& b) {
            if (mv.atoms[size_t(a.to)].wlHash != mv.atoms[size_t(b.to)].wlHash) {
                return mv.atoms[size_t(a.to)].wlHash < mv.atoms[size_t(b.to)].wlHash;
            }
            return a.order > b.order;
        });
    }

    // Identify cycle edges (`inRingEdge`) by testing if `u` can still reach `v` when edge `(u,v)` is removed!
    mv.inRingVertex.assign(n, false);
    std::vector<std::vector<int>> ringOnlyAdj(n);
    for (size_t u = 0; u < n; ++u) {
        for (const auto& e : mv.adj[u]) {
            if (int(u) >= e.to) continue;
            int v = e.to;
            // BFS from u to v skipping direct (u,v)
            std::vector<char> vis(n, 0);
            std::vector<int> q = {int(u)};
            vis[u] = 1;
            bool cyclic = false;
            for (size_t qi = 0; qi < q.size(); ++qi) {
                int cur = q[qi];
                if (cur == v) { cyclic = true; break; }
                for (const auto& ne : mv.adj[size_t(cur)]) {
                    if ((cur == int(u) && ne.to == v) || (cur == v && ne.to == int(u))) continue;
                    if (!vis[size_t(ne.to)]) {
                        vis[size_t(ne.to)] = 1;
                        q.push_back(ne.to);
                    }
                }
            }
            if (cyclic) {
                mv.inRingVertex[u] = true;
                mv.inRingVertex[size_t(v)] = true;
                ringOnlyAdj[u].push_back(v);
                ringOnlyAdj[size_t(v)].push_back(int(u));
            }
        }
    }

    // Group ring vertices connected via ring edges (`ringOnlyAdj`) so biphenyl's two benzene rings stay 2 distinct blocks
    // while fused/bridged/spiro systems stay 1 ring block!
    std::vector<char> seenR(n, 0);
    for (size_t i = 0; i < n; ++i) {
        if (!mv.inRingVertex[i] || seenR[i]) continue;
        std::vector<int> block = {int(i)};
        seenR[i] = 1;
        for (size_t qi = 0; qi < block.size(); ++qi) {
            int cur = block[qi];
            for (int nb : ringOnlyAdj[size_t(cur)]) {
                if (!seenR[size_t(nb)]) {
                    seenR[size_t(nb)] = 1;
                    block.push_back(nb);
                }
            }
        }
        mv.ringBlocks.push_back(std::move(block));
    }

    return mv;
}

// Strip locants, italics, and non-alphabetized prefixes (`sec-`, `tert-`, `o-`, `m-`, `p-`, `N-`) for IUPAC alphabetical comparison
static std::string iupacCitationSortKey(std::string_view styledSub) {
    std::string s = toLowerAscii(stripChemMarkup(styledSub));
    while (!s.empty() && (s.front() == '(' || s.front() == '[')) s.erase(s.begin());
    // Strip leading stereodescriptors or locants if any (`(1r)-1-...` -> `...`)
    for (;;) {
        if (startsWith(s, "sec-")) { s = s.substr(4); continue; }
        if (startsWith(s, "tert-")) { s = s.substr(5); continue; }
        if (startsWith(s, "o-") || startsWith(s, "m-") || startsWith(s, "p-") || startsWith(s, "n-")) {
            s = s.substr(2);
            continue;
        }
        size_t hy = s.find('-');
        if (hy != std::string::npos && hy > 0) {
            std::string head = s.substr(0, hy);
            bool isLocOrStereo = true;
            for (char c : head) {
                if (!std::isdigit(static_cast<unsigned char>(c)) && c != ',' && c != '\'' &&
                    c != '(' && c != ')' && c != 'r' && c != 's' && c != 'e' && c != 'z' && c != 'h') {
                    isLocOrStereo = false;
                    break;
                }
            }
            if (isLocOrStereo) {
                s = s.substr(hy + 1);
                continue;
            }
        }
        break;
    }
    std::string alphaOnly;
    alphaOnly.reserve(s.size());
    for (char c : s) {
        if (c >= 'a' && c <= 'z') alphaOnly.push_back(c);
    }
    return alphaOnly.empty() ? s : alphaOnly;
}

static bool isComplexSubstituentSpelling(std::string_view styledSub) {
    std::string plain = stripChemMarkup(styledSub);
    if (plain == "tert-butyl" || plain == "sec-butyl") return false;
    for (char c : plain) {
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '(' || c == ')' || c == '[' || c == ']' || c == '-' || c == ' ') {
            return true;
        }
    }
    std::string low = toLowerAscii(plain);
    for (std::string_view pfx : {"di", "tri", "tetra", "bis", "tris"}) {
        if (startsWith(low, pfx) && low.size() > pfx.size() + 2) return true;
    }
    return false;
}

struct LocantVal {
    bool isHeteroLetter = false; // `N` comes before numeric or at start per IUPAC (`N,N-dimethyl...` or sorted)
    int num = 0;
    std::string subLetter; // `a`, `b`
    int primes = 0;        // 0 for `4`, 1 for `4'`
    std::string display;   // e.g. `"4"`, `"4'"`, `"<i>N</i>"`

    bool operator==(const LocantVal& o) const = default;

    bool operator<(const LocantVal& o) const {
        if (isHeteroLetter != o.isHeteroLetter) return isHeteroLetter > o.isHeteroLetter; // N before numbers in prefix citation
        if (num != o.num) return num < o.num;
        if (primes != o.primes) return primes < o.primes;
        if (subLetter != o.subLetter) return subLetter < o.subLetter;
        return display < o.display;
    }
};

static LocantVal parseDisplayLocant(const std::string& disp) {
    LocantVal lv;
    lv.display = disp;
    std::string plain = stripChemMarkup(disp);
    if (plain == "N" || plain == "N'" || plain == "O" || plain == "S") {
        lv.isHeteroLetter = true;
        lv.primes = int(std::count(plain.begin(), plain.end(), '\''));
        lv.subLetter = plain;
        return lv;
    }
    size_t i = 0;
    while (i < plain.size() && std::isdigit(static_cast<unsigned char>(plain[i]))) {
        lv.num = lv.num * 10 + (plain[i] - '0');
        ++i;
    }
    while (i < plain.size() && std::isalpha(static_cast<unsigned char>(plain[i]))) {
        lv.subLetter.push_back(plain[i]);
        ++i;
    }
    while (i < plain.size() && plain[i] == '\'') {
        lv.primes++;
        ++i;
    }
    return lv;
}

static std::string assembleGroupedPrefixes(const std::vector<std::pair<std::string, std::string>>& locAndSubList,
                                           bool omitSingleLocantOne = false) {
    if (locAndSubList.empty()) return {};
    struct Group {
        std::string subName;
        std::string sortKey;
        std::vector<LocantVal> locs;
    };
    std::map<std::string, Group> bySub;
    for (const auto& [locStr, subStr] : locAndSubList) {
        auto& g = bySub[subStr];
        if (g.subName.empty()) {
            g.subName = subStr;
            g.sortKey = iupacCitationSortKey(subStr);
        }
        if (!locStr.empty()) g.locs.push_back(parseDisplayLocant(locStr));
    }

    std::vector<Group> groups;
    groups.reserve(bySub.size());
    for (auto& [_, g] : bySub) {
        std::sort(g.locs.begin(), g.locs.end());
        groups.push_back(std::move(g));
    }
    std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) {
        if (a.sortKey != b.sortKey) return a.sortKey < b.sortKey;
        if (a.locs != b.locs) {
            size_t m = std::min(a.locs.size(), b.locs.size());
            for (size_t i = 0; i < m; ++i) {
                if (a.locs[i] < b.locs[i]) return true;
                if (b.locs[i] < a.locs[i]) return false;
            }
            return a.locs.size() < b.locs.size();
        }
        return a.subName < b.subName;
    });

    std::string out;
    for (size_t gi = 0; gi < groups.size(); ++gi) {
        const auto& g = groups[gi];
        const int cnt = std::max(1, int(g.locs.size()));
        const bool complex = isComplexSubstituentSpelling(g.subName);

        bool emitLocs = !g.locs.empty();
        if (omitSingleLocantOne && groups.size() == 1 && g.locs.size() == 1 && g.locs[0].display == "1") {
            emitLocs = false;
        }

        if (!out.empty() && out.back() != '-') out.push_back('-');
        if (emitLocs) {
            for (size_t li = 0; li < g.locs.size(); ++li) {
                if (li > 0) out.push_back(',');
                out += g.locs[li].display;
            }
            out.push_back('-');
        }

        if (cnt == 1) {
            std::string plain = stripChemMarkup(g.subName);
            bool needParens = complex && (plain.find('-') != std::string::npos || plain.find(' ') != std::string::npos) &&
                              plain != "tert-butyl" && plain != "sec-butyl";
            if (needParens) out += "(" + g.subName + ")";
            else out += g.subName;
        } else {
            if (complex) {
                out += complexMultiplierPrefix(cnt) + "(" + g.subName + ")";
            } else {
                out += simpleMultiplierPrefix(cnt) + g.subName;
            }
        }
    }
    return out;
}

// Forward declaration for recursive branch naming
static std::string nameSubtreeAsSubstituent(const MolView& mv,
                                            int attachAtom,
                                            const std::unordered_set<int>& blockedAtoms,
                                            int attachBondOrder);

// Detect all functional groups in the allowed atom set `allowedAtoms`
static std::vector<FgInstance> detectFunctionalGroups(const MolView& mv,
                                                      const std::unordered_set<int>& allowedAtoms) {
    std::vector<FgInstance> fgs;
    std::unordered_set<int> claimed;

    auto isAllowed = [&](int v) { return v >= 0 && allowedAtoms.count(v) > 0 && !claimed.count(v); };
    auto degInView = [&](int v) { return int(mv.adj[size_t(v)].size()); };

    // Pass 1: Carbonyl-based multi-atom groups (`-C(=O)O-`, `-C(=O)OH`, `-C(=O)OR`, `-C(=O)X`, `-C(=O)NR2`, `-CH=O`)
    for (int c : allowedAtoms) {
        if (claimed.count(c) || mv.atoms[size_t(c)].z != 6 || mv.atoms[size_t(c)].charge != 0) continue;
        int dblO = -1;
        for (const auto& e : mv.adj[size_t(c)]) {
            if (isAllowed(e.to) && e.order == 2 && mv.atoms[size_t(e.to)].z == 8 &&
                mv.atoms[size_t(e.to)].charge == 0 && degInView(e.to) == 1) {
                dblO = e.to;
                break;
            }
        }
        if (dblO < 0) continue;

        // Check single-bonded functional heteroatoms attached to carbonyl carbon `c`
        int oNeg = -1, oOh = -1, oEster = -1, esterR = -1, halAtom = -1, amideN = -1, carbBackbone = -1;
        for (const auto& e : mv.adj[size_t(c)]) {
            if (e.to == dblO || !allowedAtoms.count(e.to)) continue;
            if (e.order != 1) continue;
            const auto& nb = mv.atoms[size_t(e.to)];
            if (nb.z == 8 && nb.charge == -1 && degInView(e.to) == 1 && !claimed.count(e.to)) {
                oNeg = e.to;
            } else if (nb.z == 8 && nb.charge == 0 && degInView(e.to) == 1 && nb.implicitH >= 1 && !claimed.count(e.to)) {
                oOh = e.to;
            } else if (nb.z == 8 && nb.charge == 0 && degInView(e.to) == 2 && !mv.inRingVertex[size_t(c)] && !mv.inRingVertex[size_t(e.to)] && !claimed.count(e.to)) {
                int other = -1;
                for (const auto& oe : mv.adj[size_t(e.to)]) if (oe.to != c) other = oe.to;
                // Exclude anhydrides `C(=O)-O-C(=O)` from simple ester if `other` is also carbonyl
                if (other >= 0 && allowedAtoms.count(other)) {
                    oEster = e.to;
                    esterR = other;
                }
            } else if ((nb.z == 9 || nb.z == 17 || nb.z == 35 || nb.z == 53) && degInView(e.to) == 1 && !claimed.count(e.to)) {
                halAtom = e.to;
            } else if (nb.z == 7 && nb.charge == 0 && !mv.inRingVertex[size_t(c)] && !mv.inRingVertex[size_t(e.to)] && !claimed.count(e.to)) {
                amideN = e.to;
            } else {
                carbBackbone = e.to;
            }
        }

        if (oNeg >= 0) {
            FgInstance fg;
            fg.rank = FgRank::CarboxylateAnion;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = oNeg;
            fg.claimedAtoms = {dblO, oNeg};
            claimed.insert(dblO); claimed.insert(oNeg);
            fgs.push_back(std::move(fg));
        } else if (oOh >= 0) {
            FgInstance fg;
            fg.rank = FgRank::CarboxylicAcid;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = oOh;
            fg.claimedAtoms = {dblO, oOh};
            claimed.insert(dblO); claimed.insert(oOh);
            fgs.push_back(std::move(fg));
        } else if (oEster >= 0 && esterR >= 0) {
            FgInstance fg;
            fg.rank = FgRank::Ester;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = oEster;
            fg.esterRAtom = esterR;
            fg.claimedAtoms = {dblO, oEster};
            claimed.insert(dblO); claimed.insert(oEster);
            fgs.push_back(std::move(fg));
        } else if (halAtom >= 0) {
            FgInstance fg;
            fg.rank = FgRank::AcylHalide;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = halAtom;
            fg.halideZ = mv.atoms[size_t(halAtom)].z;
            fg.claimedAtoms = {dblO, halAtom};
            claimed.insert(dblO); claimed.insert(halAtom);
            fgs.push_back(std::move(fg));
        } else if (amideN >= 0) {
            FgInstance fg;
            fg.rank = FgRank::Amide;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = amideN;
            fg.claimedAtoms = {dblO, amideN};
            claimed.insert(dblO); claimed.insert(amideN);
            fgs.push_back(std::move(fg));
        } else if (mv.atoms[size_t(c)].implicitH >= 1 && !mv.inRingVertex[size_t(c)]) {
            FgInstance fg;
            fg.rank = FgRank::Aldehyde;
            fg.charCarbon = c;
            fg.anchorAtom = (carbBackbone >= 0) ? carbBackbone : c;
            fg.heteroAtom = dblO;
            fg.claimedAtoms = {dblO};
            claimed.insert(dblO);
            fgs.push_back(std::move(fg));
        } else {
            FgInstance fg;
            fg.rank = FgRank::Ketone;
            fg.anchorAtom = c;
            fg.heteroAtom = dblO;
            fg.claimedAtoms = {dblO};
            claimed.insert(dblO);
            fgs.push_back(std::move(fg));
        }
    }

    // Pass 2: Sulfonic acid `-S(=O)(=O)OH`, Nitrile `-C#N`, Boronic acid `-B(OH)2`, Alcohol `-OH`, Thiol `-SH`, Amine `-NR2`
    for (int v : allowedAtoms) {
        if (claimed.count(v)) continue;
        const auto& av = mv.atoms[size_t(v)];
        if (av.z == 16 && av.charge == 0) {
            std::vector<int> dblOs;
            int singleOh = -1, carbonNbr = -1;
            for (const auto& e : mv.adj[size_t(v)]) {
                if (!allowedAtoms.count(e.to)) continue;
                const auto& nb = mv.atoms[size_t(e.to)];
                if (e.order == 2 && nb.z == 8 && degInView(e.to) == 1) dblOs.push_back(e.to);
                else if (e.order == 1 && nb.z == 8 && nb.charge == 0 && degInView(e.to) == 1) singleOh = e.to;
                else if (e.order == 1) carbonNbr = e.to;
            }
            if (dblOs.size() == 2 && singleOh >= 0 && carbonNbr >= 0) {
                FgInstance fg;
                fg.rank = FgRank::SulfonicAcid;
                fg.anchorAtom = carbonNbr;
                fg.heteroAtom = v;
                fg.claimedAtoms = {v, dblOs[0], dblOs[1], singleOh};
                for (int x : fg.claimedAtoms) claimed.insert(x);
                fgs.push_back(std::move(fg));
                continue;
            }
        }
        if (av.z == 6 && av.charge == 0) {
            int triN = -1, backNbr = -1;
            for (const auto& e : mv.adj[size_t(v)]) {
                if (!allowedAtoms.count(e.to)) continue;
                if (e.order == 3 && mv.atoms[size_t(e.to)].z == 7 && degInView(e.to) == 1 && !claimed.count(e.to)) triN = e.to;
                else if (e.order == 1) backNbr = e.to;
            }
            if (triN >= 0) {
                FgInstance fg;
                fg.rank = FgRank::Nitrile;
                fg.charCarbon = v;
                fg.anchorAtom = (backNbr >= 0) ? backNbr : v;
                fg.heteroAtom = triN;
                fg.claimedAtoms = {triN};
                claimed.insert(triN);
                fgs.push_back(std::move(fg));
                continue;
            }
        }
        if (av.z == 5 && av.charge == 0) {
            std::vector<int> ohs;
            int backNbr = -1;
            for (const auto& e : mv.adj[size_t(v)]) {
                if (!allowedAtoms.count(e.to)) continue;
                if (e.order == 1 && mv.atoms[size_t(e.to)].z == 8 && degInView(e.to) == 1) ohs.push_back(e.to);
                else if (e.order == 1) backNbr = e.to;
            }
            if (ohs.size() == 2 && backNbr >= 0) {
                FgInstance fg;
                fg.rank = FgRank::BoronicAcid;
                fg.anchorAtom = backNbr;
                fg.heteroAtom = v;
                fg.claimedAtoms = {v, ohs[0], ohs[1]};
                for (int x : fg.claimedAtoms) claimed.insert(x);
                fgs.push_back(std::move(fg));
                continue;
            }
        }
    }

    for (int v : allowedAtoms) {
        if (claimed.count(v)) continue;
        const auto& av = mv.atoms[size_t(v)];
        if (av.z == 8 && av.charge == 0 && degInView(v) == 1 && av.implicitH >= 1) {
            int nbr = mv.adj[size_t(v)][0].to;
            if (allowedAtoms.count(nbr) && mv.adj[size_t(v)][0].order == 1 && mv.atoms[size_t(nbr)].z == 6) {
                FgInstance fg;
                fg.rank = FgRank::Alcohol;
                fg.anchorAtom = nbr;
                fg.heteroAtom = v;
                fg.claimedAtoms = {v};
                claimed.insert(v);
                fgs.push_back(std::move(fg));
            }
        } else if (av.z == 16 && av.charge == 0 && degInView(v) == 1 && av.implicitH >= 1) {
            int nbr = mv.adj[size_t(v)][0].to;
            if (allowedAtoms.count(nbr) && mv.adj[size_t(v)][0].order == 1 && mv.atoms[size_t(nbr)].z == 6) {
                FgInstance fg;
                fg.rank = FgRank::Thiol;
                fg.anchorAtom = nbr;
                fg.heteroAtom = v;
                fg.claimedAtoms = {v};
                claimed.insert(v);
                fgs.push_back(std::move(fg));
            }
        } else if (av.z == 7 && av.charge == 0 && !mv.inRingVertex[size_t(v)]) {
            // Exclude nitro, nitroso, azido, cyano, imine!
            bool nonAmine = false;
            std::vector<int> cNbrs;
            for (const auto& e : mv.adj[size_t(v)]) {
                if (e.order != 1 || mv.atoms[size_t(e.to)].z != 6) nonAmine = true;
                else if (allowedAtoms.count(e.to)) cNbrs.push_back(e.to);
            }
            if (!nonAmine && !cNbrs.empty()) {
                // Pick largest connected carbon side as anchor (`N,N-dimethylaniline` -> benzene anchor!)
                int bestAnchor = cNbrs[0];
                for (int cn : cNbrs) {
                    if (mv.inRingVertex[size_t(cn)] && !mv.inRingVertex[size_t(bestAnchor)]) bestAnchor = cn;
                }
                FgInstance fg;
                fg.rank = FgRank::Amine;
                fg.anchorAtom = bestAnchor;
                fg.heteroAtom = v;
                fg.claimedAtoms = {v};
                claimed.insert(v);
                fgs.push_back(std::move(fg));
            }
        }
    }

    return fgs;
}

// Match mapped ring templates (`ix.java` + fused heterocycles) against a ring block!
struct RingMatchCandidate {
    std::string parentStem;
    std::string radicalStem;
    std::unordered_map<int, std::string> atomToLocant;
    std::string indicatedH; // e.g. `"1<i>H</i>-"`
    int priorityScore = 0;  // Heteroatoms & ring count score
};

static std::vector<RingMatchCandidate> matchRingTemplatesOnBlock(const MolView& mv,
                                                                 const std::vector<int>& block) {
    std::vector<RingMatchCandidate> results;
    const std::unordered_set<int> blockSet(block.begin(), block.end());
    const size_t nB = block.size();

    // Count ring-block internal edges
    int blockEdges = 0;
    for (int u : block) {
        for (const auto& e : mv.adj[size_t(u)]) {
            if (e.to > u && blockSet.count(e.to)) blockEdges++;
        }
    }

    const auto& db = lexiconDB();
    for (const auto& tpl : db.mappedRings) {
        if (tpl.verts.size() != nB || int(tpl.edges.size()) != blockEdges) continue;

        // Quick element histogram check
        std::array<int, 119> histA{}, histB{};
        for (const auto& tv : tpl.verts) if (tv.atomicNum < 119) histA[tv.atomicNum]++;
        for (int u : block) if (mv.atoms[size_t(u)].z < 119) histB[mv.atoms[size_t(u)].z]++;
        if (histA != histB) continue;

        // Backtrack all valid template-to-block graph isomorphisms
        std::vector<int> mapT2M(nB, -1);
        std::unordered_set<int> usedM;

        std::vector<std::vector<int>> tplAdj(nB);
        for (const auto& [u, v] : tpl.edges) {
            tplAdj[size_t(u)].push_back(v);
            tplAdj[size_t(v)].push_back(u);
        }

        std::function<void(size_t)> dfsIso = [&](size_t ti) {
            if (ti == nB) {
                RingMatchCandidate rmc;
                rmc.parentStem = tpl.parentStem;
                rmc.radicalStem = tpl.radicalStem;
                int lowIndHLoc = 9999;
                for (size_t k = 0; k < nB; ++k) {
                    int mAtom = mapT2M[k];
                    if (tpl.verts[k].locantNum > 0) {
                        rmc.atomToLocant[mAtom] = std::to_string(tpl.verts[k].locantNum);
                    }
                    // Check pyrrole/imidazole/indole/carbazole/purine indicated H on sp3/pyrrolic ring N (or CH2 in fluorene/indene)
                    uint8_t z = mv.atoms[size_t(mAtom)].z;
                    if (tpl.verts[k].locantNum > 0 && tpl.verts[k].aromaticOrUnsat && z == 7) {
                        bool hasRingDbl = false;
                        for (const auto& e : mv.adj[size_t(mAtom)]) {
                            if (blockSet.count(e.to) && e.order >= 2) hasRingDbl = true;
                        }
                        if (!hasRingDbl) {
                            lowIndHLoc = std::min(lowIndHLoc, tpl.verts[k].locantNum);
                        }
                    }
                }
                if (lowIndHLoc < 9999 &&
                    (rmc.parentStem == "imidazol" || rmc.parentStem == "pyrazol" || rmc.parentStem == "pyrrol" ||
                     rmc.parentStem == "indol" || rmc.parentStem == "isoindol" || rmc.parentStem == "indazol" ||
                     rmc.parentStem == "carbazol" || rmc.parentStem == "purin")) {
                    rmc.indicatedH = std::to_string(lowIndHLoc) + "<i>H</i>-";
                }
                results.push_back(std::move(rmc));
                return;
            }

            const auto& tv = tpl.verts[ti];
            for (int mAtom : block) {
                if (usedM.count(mAtom)) continue;
                if (mv.atoms[size_t(mAtom)].z != tv.atomicNum) continue;
                if (mv.adj[size_t(mAtom)].size() < tplAdj[ti].size()) continue;
                // Hybridization / aromaticity match (distinguishes benzene vs cyclohexane, indole vs indoline, furan vs oxolane!)
                bool mUnsat = mv.isUnsaturatedRingAtom(mAtom);
                // Allow ring carbonyl carbon (`>C=O` ketone on ring) to match saturated ring template carbon
                if (tv.aromaticOrUnsat != mUnsat) continue;

                bool ok = true;
                for (int prevT : tplAdj[ti]) {
                    if (prevT >= int(ti)) continue;
                    int prevM = mapT2M[size_t(prevT)];
                    if (mv.bondOrder(mAtom, prevM) == 0) { ok = false; break; }
                }
                if (!ok) continue;

                mapT2M[ti] = mAtom;
                usedM.insert(mAtom);
                dfsIso(ti + 1);
                usedM.erase(mAtom);
                mapT2M[ti] = -1;
            }
        };
        dfsIso(0);
        if (!results.empty()) break; // First matching mapped template wins (`extra_mapped` + `ix.java` priority!)
    }

    // Fallback 1: Von Baeyer Bridged Bicyclic Hydrocarbon (`bicyclo[a.b.c]alkane`)
    if (results.empty() && int(blockEdges) - int(nB) + 1 == 2) {
        std::vector<int> bridgeheads;
        bool allCarbon = true;
        for (int u : block) {
            if (mv.atoms[size_t(u)].z != 6) allCarbon = false;
            int rDeg = 0;
            for (const auto& e : mv.adj[size_t(u)]) if (blockSet.count(e.to)) rDeg++;
            if (rDeg == 3) bridgeheads.push_back(u);
        }
        if (allCarbon && bridgeheads.size() == 2) {
            int bhA = bridgeheads[0], bhB = bridgeheads[1];
            // Trace the 3 interior simple paths from `bhA` to `bhB`
            std::vector<std::vector<int>> bridges;
            for (const auto& e : mv.adj[size_t(bhA)]) {
                if (!blockSet.count(e.to)) continue;
                std::vector<int> interior;
                int prev = bhA, cur = e.to;
                while (cur != bhB) {
                    interior.push_back(cur);
                    int nxt = -1;
                    for (const auto& ce : mv.adj[size_t(cur)]) {
                        if (blockSet.count(ce.to) && ce.to != prev) { nxt = ce.to; break; }
                    }
                    if (nxt < 0) break;
                    prev = cur;
                    cur = nxt;
                }
                if (cur == bhB) bridges.push_back(std::move(interior));
            }
            if (bridges.size() == 3) {
                std::sort(bridges.begin(), bridges.end(), [](const auto& x, const auto& y) { return x.size() > y.size(); });
                int a = int(bridges[0].size()), b = int(bridges[1].size()), c = int(bridges[2].size());
                std::string stem = "bicyclo[" + std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c) + "]" +
                                   alkaneStemForLength(int(nB));
                // Enumerate both bridgehead choices (`1 = bhA` vs `1 = bhB`) and tied-length bridge swaps!
                for (int swapBh = 0; swapBh < 2; ++swapBh) {
                    int b1 = (swapBh == 0) ? bhA : bhB;
                    int b2 = (swapBh == 0) ? bhB : bhA;
                    std::vector<int> perm = {0, 1, 2};
                    do {
                        if (bridges[size_t(perm[0])].size() < bridges[size_t(perm[1])].size() ||
                            bridges[size_t(perm[1])].size() < bridges[size_t(perm[2])].size()) {
                            continue;
                        }
                        auto orientFrom = [&](const std::vector<int>& br, int startBh) {
                            if (br.empty()) return br;
                            if (mv.bondOrder(startBh, br.front()) > 0) return br;
                            auto rev = br;
                            std::reverse(rev.begin(), rev.end());
                            return rev;
                        };
                        auto pA = orientFrom(bridges[size_t(perm[0])], b1);
                        auto pB = orientFrom(bridges[size_t(perm[1])], b2);
                        auto pC = orientFrom(bridges[size_t(perm[2])], b1);
                        RingMatchCandidate rmc;
                        rmc.parentStem = stem;
                        rmc.radicalStem = stem;
                        int loc = 1;
                        rmc.atomToLocant[b1] = std::to_string(loc++);
                        for (int v : pA) rmc.atomToLocant[v] = std::to_string(loc++);
                        rmc.atomToLocant[b2] = std::to_string(loc++);
                        for (int v : pB) rmc.atomToLocant[v] = std::to_string(loc++);
                        for (int v : pC) rmc.atomToLocant[v] = std::to_string(loc++);
                        results.push_back(std::move(rmc));
                    } while (std::next_permutation(perm.begin(), perm.end()));
                }
            }
        }
    }

    // Fallback 2: Monospiro Hydrocarbon (`spiro[a.b]alkane`)
    if (results.empty() && int(blockEdges) - int(nB) + 1 == 2) {
        int spiroV = -1;
        bool allCarbon = true;
        for (int u : block) {
            if (mv.atoms[size_t(u)].z != 6) allCarbon = false;
            int rDeg = 0;
            for (const auto& e : mv.adj[size_t(u)]) if (blockSet.count(e.to)) rDeg++;
            if (rDeg == 4) spiroV = u;
        }
        if (allCarbon && spiroV >= 0) {
            std::vector<std::vector<int>> loops;
            std::unordered_set<int> vis;
            vis.insert(spiroV);
            for (const auto& e : mv.adj[size_t(spiroV)]) {
                if (!blockSet.count(e.to) || vis.count(e.to)) continue;
                std::vector<int> lp;
                int prev = spiroV, cur = e.to;
                while (cur != spiroV) {
                    vis.insert(cur);
                    lp.push_back(cur);
                    int nxt = -1;
                    for (const auto& ce : mv.adj[size_t(cur)]) {
                        if (blockSet.count(ce.to) && ce.to != prev) { nxt = ce.to; break; }
                    }
                    if (nxt < 0) break;
                    prev = cur;
                    cur = nxt;
                }
                if (cur == spiroV) loops.push_back(std::move(lp));
            }
            if (loops.size() == 2) {
                if (loops[0].size() > loops[1].size()) std::swap(loops[0], loops[1]);
                int a = int(loops[0].size()), b = int(loops[1].size());
                std::string stem = "spiro[" + std::to_string(a) + "." + std::to_string(b) + "]" + alkaneStemForLength(int(nB));
                for (int swapEq = 0; swapEq < (a == b ? 2 : 1); ++swapEq) {
                    const auto& base0 = loops[swapEq == 0 ? 0 : 1];
                    const auto& base1 = loops[swapEq == 0 ? 1 : 0];
                    for (int rev0 = 0; rev0 < 2; ++rev0) {
                        for (int rev1 = 0; rev1 < 2; ++rev1) {
                            auto l0 = base0, l1 = base1;
                            if (rev0) std::reverse(l0.begin(), l0.end());
                            if (rev1) std::reverse(l1.begin(), l1.end());
                            RingMatchCandidate rmc;
                            rmc.parentStem = stem;
                            rmc.radicalStem = stem;
                            int loc = 1;
                            for (int v : l0) rmc.atomToLocant[v] = std::to_string(loc++);
                            rmc.atomToLocant[spiroV] = std::to_string(loc++);
                            for (int v : l1) rmc.atomToLocant[v] = std::to_string(loc++);
                            results.push_back(std::move(rmc));
                        }
                    }
                }
            }
        }
    }

    // Fallback 3: General Carbon Monocycle (`cycloalkane` / `cycloalkene`, N = 3..30)
    if (results.empty() && int(blockEdges) == int(nB) && nB >= 3 && nB <= 30) {
        bool allCarbon = true;
        for (int u : block) if (mv.atoms[size_t(u)].z != 6) allCarbon = false;
        if (allCarbon) {
            // Order cycle vertices `cyc[0..nB-1]`
            std::vector<int> cyc = {block[0]};
            int prev = -1;
            while (cyc.size() < nB) {
                int cur = cyc.back();
                int nxt = -1;
                for (const auto& e : mv.adj[size_t(cur)]) {
                    if (blockSet.count(e.to) && e.to != prev) { nxt = e.to; break; }
                }
                if (nxt < 0) break;
                prev = cur;
                cyc.push_back(nxt);
            }
            if (cyc.size() == nB) {
                std::string stem = "cyclo" + alkaneStemForLength(int(nB));
                for (size_t start = 0; start < nB; ++start) {
                    for (int dir : {1, -1}) {
                        RingMatchCandidate rmc;
                        rmc.parentStem = stem;
                        rmc.radicalStem = stem;
                        for (size_t step = 0; step < nB; ++step) {
                            size_t idx = (start + nB + size_t(int(step) * dir) % nB) % nB;
                            if (dir < 0) idx = (start + nB - step) % nB;
                            else idx = (start + step) % nB;
                            rmc.atomToLocant[cyc[idx]] = std::to_string(step + 1);
                        }
                        results.push_back(std::move(rmc));
                    }
                }
            }
        }
    }

    return results;
}

// Check if two ring blocks in `mv` form a `1,1'-biphenyl` ring assembly!
static bool checkBiphenylAssembly(const MolView& mv,
                                  const std::unordered_set<int>& allowedAtoms,
                                  std::vector<RingMatchCandidate>& outCandidates) {
    outCandidates.clear();
    std::vector<std::vector<int>> sixBenzenes;
    for (const auto& rb : mv.ringBlocks) {
        if (rb.size() != 6) continue;
        bool inAllowed = true, allCarom = true;
        for (int u : rb) {
            if (!allowedAtoms.count(u)) inAllowed = false;
            if (mv.atoms[size_t(u)].z != 6 || !mv.isUnsaturatedRingAtom(u)) allCarom = false;
        }
        if (inAllowed && allCarom) sixBenzenes.push_back(rb);
    }
    if (sixBenzenes.size() < 2) return false;

    for (size_t i = 0; i < sixBenzenes.size(); ++i) {
        for (size_t j = i + 1; j < sixBenzenes.size(); ++j) {
            std::unordered_set<int> setA(sixBenzenes[i].begin(), sixBenzenes[i].end());
            std::unordered_set<int> setB(sixBenzenes[j].begin(), sixBenzenes[j].end());
            int linkA = -1, linkB = -1;
            for (int u : sixBenzenes[i]) {
                for (const auto& e : mv.adj[size_t(u)]) {
                    if (setB.count(e.to) && e.order == 1) { linkA = u; linkB = e.to; }
                }
            }
            if (linkA < 0 || linkB < 0) continue;

            auto orderSixFrom = [&](const std::unordered_set<int>& rset, int startV) {
                std::vector<int> cyc = {startV};
                int prev = -1;
                while (cyc.size() < 6) {
                    int cur = cyc.back();
                    for (const auto& e : mv.adj[size_t(cur)]) {
                        if (rset.count(e.to) && e.to != prev && e.to != startV) {
                            prev = cur;
                            cyc.push_back(e.to);
                            break;
                        }
                    }
                }
                return cyc;
            };

            auto cycA = orderSixFrom(setA, linkA);
            auto cycB = orderSixFrom(setB, linkB);
            if (cycA.size() != 6 || cycB.size() != 6) continue;

            for (int swapRings = 0; swapRings < 2; ++swapRings) {
                const auto& r1 = (swapRings == 0) ? cycA : cycB;
                const auto& r2 = (swapRings == 0) ? cycB : cycA;
                for (int dir1 : {1, -1}) {
                    for (int dir2 : {1, -1}) {
                        RingMatchCandidate rmc;
                        rmc.parentStem = "1,1'-biphenyl";
                        rmc.radicalStem = "[1,1'-biphenyl]";
                        rmc.atomToLocant[r1[0]] = "1";
                        rmc.atomToLocant[r2[0]] = "1'";
                        for (int k = 1; k < 6; ++k) {
                            int idx1 = (dir1 > 0) ? k : (6 - k);
                            int idx2 = (dir2 > 0) ? k : (6 - k);
                            rmc.atomToLocant[r1[size_t(idx1)]] = std::to_string(k + 1);
                            rmc.atomToLocant[r2[size_t(idx2)]] = std::to_string(k + 1) + "'";
                        }
                        outCandidates.push_back(std::move(rmc));
                    }
                }
            }
            return true;
        }
    }
    return false;
}

// Name an arbitrary branch rooted at `attachAtom` (excluding `blockedAtoms`)!
static std::string nameSubtreeAsSubstituent(const MolView& mv,
                                            int attachAtom,
                                            const std::unordered_set<int>& blockedAtoms,
                                            int attachBondOrder) {
    // Collect reachable branch atoms
    std::vector<int> branchVec = {attachAtom};
    std::unordered_set<int> branchSet;
    branchSet.insert(attachAtom);
    for (size_t qi = 0; qi < branchVec.size(); ++qi) {
        int cur = branchVec[qi];
        for (const auto& e : mv.adj[size_t(cur)]) {
            if (!blockedAtoms.count(e.to) && !branchSet.count(e.to)) {
                branchSet.insert(e.to);
                branchVec.push_back(e.to);
            }
        }
    }

    const auto& rootA = mv.atoms[size_t(attachAtom)];
    const size_t nBr = branchVec.size();

    // 1. Single-atom substituents (`fluoro`, `chloro`, `bromo`, `iodo`, `hydroxy`, `oxo`, `amino`, `methyl`, `methylene`)
    if (nBr == 1) {
        if (attachBondOrder == 2) {
            if (rootA.z == 8) return "oxo";
            if (rootA.z == 16) return "thioxo";
            if (rootA.z == 7) return "imino";
            if (rootA.z == 6) return "methylene";
        }
        switch (rootA.z) {
            case 9:  return "fluoro";
            case 17: return "chloro";
            case 35: return "bromo";
            case 53: return "iodo";
            case 8:  return (rootA.charge == -1) ? "oxidanyl" : "hydroxy";
            case 16: return "sulfanyl";
            case 7:  return "amino";
            case 6:  return (attachBondOrder == 3) ? "methylidyne" : "methyl";
            default: break;
        }
    }

    // 2. Direct characteristic functional prefix groups (`nitro`, `azido`, `cyano`, `formyl`, `carboxy`, `carbamoyl`, `borono`, `sulfo`, `alkoxy`, `acetyl`, `acetoxy`, `trifluoromethyl`)
    if (rootA.z == 7 && rootA.charge == +1 && nBr == 3) {
        int oDbl = 0, oNeg = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            if (mv.atoms[size_t(e.to)].z == 8 && e.order == 2) oDbl++;
            if (mv.atoms[size_t(e.to)].z == 8 && e.order == 1 && mv.atoms[size_t(e.to)].charge == -1) oNeg++;
        }
        if (oDbl == 1 && oNeg == 1) return "nitro";
    }
    if (rootA.z == 7 && nBr == 3) {
        // Azido `-N=[N+]=[N-]`
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (branchSet.count(e.to) && mv.atoms[size_t(e.to)].z == 7 && mv.atoms[size_t(e.to)].charge == +1) return "azido";
        }
    }
    if (rootA.z == 6 && nBr == 2) {
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            if (mv.atoms[size_t(e.to)].z == 7 && e.order == 3) return "cyano";
            if (mv.atoms[size_t(e.to)].z == 8 && e.order == 2) return "formyl";
        }
    }
    if (rootA.z == 6 && nBr == 4) {
        int fCnt = 0, clCnt = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            if (mv.atoms[size_t(e.to)].z == 9) fCnt++;
            if (mv.atoms[size_t(e.to)].z == 17) clCnt++;
        }
        if (fCnt == 3) return "trifluoromethyl";
        if (clCnt == 3) return "trichloromethyl";
        // `tert-butyl` (`-C(CH3)3`)!
        int ch3Cnt = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            int nb = e.to;
            if (mv.atoms[size_t(nb)].z == 6 && e.order == 1 && mv.atoms[size_t(nb)].implicitH == 3) ch3Cnt++;
        }
        if (ch3Cnt == 3) return "<i>tert</i>-butyl";
    }
    if (rootA.z == 5 && nBr == 3) {
        int ohCnt = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (branchSet.count(e.to) && mv.atoms[size_t(e.to)].z == 8) ohCnt++;
        }
        if (ohCnt == 2) return "borono";
    }
    if (rootA.z == 16 && nBr == 4) {
        int oCnt = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (branchSet.count(e.to) && mv.atoms[size_t(e.to)].z == 8) oCnt++;
        }
        if (oCnt == 3) return "sulfo";
    }
    // Oxygen-linked (`-O-R` -> `methoxy`, `ethoxy`, `propoxy`, `butoxy`, `phenoxy`, `acetoxy`, or `(<R>)oxy`)
    if (rootA.z == 8 && rootA.charge == 0) {
        int nextR = -1;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (branchSet.count(e.to) && e.order == 1) nextR = e.to;
        }
        if (nextR >= 0) {
            std::unordered_set<int> blk2 = blockedAtoms;
            blk2.insert(attachAtom);
            std::string inner = nameSubtreeAsSubstituent(mv, nextR, blk2, 1);
            if (inner == "methyl") return "methoxy";
            if (inner == "ethyl") return "ethoxy";
            if (inner == "propyl") return "propoxy";
            if (inner == "butyl") return "butoxy";
            if (inner == "<i>tert</i>-butyl") return "<i>tert</i>-butoxy";
            if (inner == "phenyl") return "phenoxy";
            if (inner == "acetyl" || inner == "1-oxoethyl") return "acetoxy";
            return isComplexSubstituentSpelling(inner) ? ("(" + inner + ")oxy") : (inner + "oxy");
        }
    }
    // Nitrogen-linked (`-NH-R` / `-NR1R2` -> `methylamino`, `dimethylamino`, `acetamido`)
    if (rootA.z == 7 && rootA.charge == 0 && !mv.inRingVertex[size_t(attachAtom)]) {
        std::vector<std::pair<std::string, std::string>> subs;
        std::unordered_set<int> blk2 = blockedAtoms;
        blk2.insert(attachAtom);
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (branchSet.count(e.to)) {
                subs.push_back({"", nameSubtreeAsSubstituent(mv, e.to, blk2, e.order)});
            }
        }
        if (subs.size() == 1 && (subs[0].second == "acetyl" || subs[0].second == "1-oxoethyl")) return "acetamido";
        return assembleGroupedPrefixes(subs, true) + "amino";
    }
    // Carbonyl-linked (`-C(=O)OH` = `carboxy`, `-C(=O)NH2` = `carbamoyl`, `-C(=O)CH3` = `acetyl`, `-C(=O)OR` = `<R>oxycarbonyl`)
    if (rootA.z == 6) {
        int oDbl = -1, other = -1;
        int degBr = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            degBr++;
            if (e.order == 2 && mv.atoms[size_t(e.to)].z == 8) oDbl = e.to;
            else other = e.to;
        }
        if (oDbl >= 0 && degBr == 2 && other >= 0) {
            if (mv.atoms[size_t(other)].z == 8 && nBr == 3) return "carboxy";
            if (mv.atoms[size_t(other)].z == 7 && nBr == 3) return "carbamoyl";
            if (mv.atoms[size_t(other)].z == 6 && nBr == 3 && mv.atoms[size_t(other)].implicitH == 3) return "acetyl";
            if (mv.atoms[size_t(other)].z == 8 && nBr > 3) {
                std::unordered_set<int> blk2 = blockedAtoms;
                blk2.insert(attachAtom);
                std::string oxy = nameSubtreeAsSubstituent(mv, other, blk2, 1);
                return oxy + "carbonyl";
            }
        }
    }

    // 3. Ring or Biphenyl Assembly Substituent (`phenyl`, `4-methoxyphenyl`, `pyridin-2-yl`, `4'-methoxy-[1,1'-biphenyl]-4-yl`)
    if (mv.inRingVertex[size_t(attachAtom)]) {
        std::vector<RingMatchCandidate> ringCands;
        checkBiphenylAssembly(mv, branchSet, ringCands);
        if (ringCands.empty()) {
            for (const auto& rb : mv.ringBlocks) {
                if (std::find(rb.begin(), rb.end(), attachAtom) != rb.end()) {
                    ringCands = matchRingTemplatesOnBlock(mv, rb);
                    break;
                }
            }
        }
        if (!ringCands.empty()) {
            struct ScoredSubRing {
                int attachHasPrime = 1;
                int attachNum = 999;
                std::vector<LocantVal> subLocs;
                std::string formatted;
                bool operator<(const ScoredSubRing& o) const {
                    if (attachHasPrime != o.attachHasPrime) return attachHasPrime < o.attachHasPrime;
                    if (attachNum != o.attachNum) return attachNum < o.attachNum;
                    if (subLocs != o.subLocs) {
                        size_t m = std::min(subLocs.size(), o.subLocs.size());
                        for (size_t i = 0; i < m; ++i) {
                            if (subLocs[i] < o.subLocs[i]) return true;
                            if (o.subLocs[i] < subLocs[i]) return false;
                        }
                        return subLocs.size() < o.subLocs.size();
                    }
                    return formatted < o.formatted;
                }
            };
            std::vector<ScoredSubRing> bestList;
            for (const auto& rc : ringCands) {
                auto itAtt = rc.atomToLocant.find(attachAtom);
                if (itAtt == rc.atomToLocant.end()) continue;
                std::string attLoc = itAtt->second;

                std::unordered_set<int> ringAtoms;
                for (const auto& [ra, _] : rc.atomToLocant) ringAtoms.insert(ra);
                std::unordered_set<int> subBlocked = blockedAtoms;
                subBlocked.insert(ringAtoms.begin(), ringAtoms.end());

                std::vector<std::pair<std::string, std::string>> childSubs;
                std::vector<LocantVal> childLocVals;
                for (const auto& [ra, locLabel] : rc.atomToLocant) {
                    for (const auto& e : mv.adj[size_t(ra)]) {
                        if (blockedAtoms.count(e.to) || ringAtoms.count(e.to) || !branchSet.count(e.to)) continue;
                        std::string cs = nameSubtreeAsSubstituent(mv, e.to, subBlocked, e.order);
                        childSubs.push_back({locLabel, cs});
                        childLocVals.push_back(parseDisplayLocant(locLabel));
                    }
                }
                std::sort(childLocVals.begin(), childLocVals.end());
                std::string pfx = assembleGroupedPrefixes(childSubs, false);

                std::string radicalCore;
                if (rc.parentStem == "benzen") {
                    if (attLoc != "1") continue; // Benzene substituent MUST have attachment at C-1 (`4-methoxyphenyl`, `phenyl`)!
                    radicalCore = "phenyl";
                } else if (rc.parentStem == "1,1'-biphenyl") {
                    radicalCore = "[1,1'-biphenyl]-" + attLoc + "-yl";
                } else {
                    std::string base = rc.indicatedH + rc.parentStem;
                    // `pyridin` + `-2-yl` -> `pyridin-2-yl`, `cyclohex` + `yl` -> `cyclohexyl` (when unsubstituted at C1)
                    if (startsWith(rc.parentStem, "cyclo") && attLoc == "1" && childSubs.empty()) {
                        radicalCore = rc.parentStem + "yl";
                    } else {
                        radicalCore = base + "-" + attLoc + "-yl";
                    }
                }

                ScoredSubRing ssr;
                LocantVal alv = parseDisplayLocant(attLoc);
                ssr.attachHasPrime = alv.primes;
                ssr.attachNum = alv.num;
                ssr.subLocs = std::move(childLocVals);
                ssr.formatted = pfx.empty() ? radicalCore : (pfx + (radicalCore.front() == '[' || std::isdigit(static_cast<unsigned char>(radicalCore.front())) ? "-" : "") + radicalCore);
                bestList.push_back(std::move(ssr));
            }
            if (!bestList.empty()) {
                return std::min_element(bestList.begin(), bestList.end())->formatted;
            }
        }
    }

    // 4. Acyclic Carbon Chain Substituent rooted at `attachAtom` (`ethyl`, `2-chloroethyl`, `propan-2-yl`, `ethenyl`, `benzyl`)!
    // Check `benzyl` (`-CH2-Ph`) shortcut when unsubstituted on CH2 and unsubstituted phenyl
    if (rootA.z == 6 && nBr == 7 && attachBondOrder == 1) {
        int ringNb = -1;
        int degBr = 0;
        for (const auto& e : mv.adj[size_t(attachAtom)]) {
            if (!branchSet.count(e.to)) continue;
            degBr++;
            if (mv.inRingVertex[size_t(e.to)]) ringNb = e.to;
        }
        if (degBr == 1 && ringNb >= 0) {
            std::unordered_set<int> blk2 = blockedAtoms;
            blk2.insert(attachAtom);
            if (nameSubtreeAsSubstituent(mv, ringNb, blk2, 1) == "phenyl") return "benzyl";
        }
    }

    // Find longest carbon chain starting AT `attachAtom` (`C1 = attachAtom`, e.g. `2-chloroethyl`, `propyl`, `ethenyl`)
    std::vector<int> bestChain = {attachAtom};
    {
        std::vector<int> cur = {attachAtom};
        std::unordered_set<int> inCur = {attachAtom};
        std::function<void(int)> dfsChain = [&](int u) {
            bool extended = false;
            for (const auto& e : mv.adj[size_t(u)]) {
                int v = e.to;
                if (!branchSet.count(v) || inCur.count(v) || mv.inRingVertex[size_t(v)] || mv.atoms[size_t(v)].z != 6) continue;
                extended = true;
                cur.push_back(v);
                inCur.insert(v);
                dfsChain(v);
                inCur.erase(v);
                cur.pop_back();
            }
            if (!extended && cur.size() > bestChain.size()) {
                bestChain = cur;
            }
        };
        dfsChain(attachAtom);
    }

    std::unordered_set<int> chainSet(bestChain.begin(), bestChain.end());
    std::unordered_set<int> subBlocked = blockedAtoms;
    subBlocked.insert(chainSet.begin(), chainSet.end());

    std::vector<std::pair<std::string, std::string>> childSubs;
    std::vector<int> dblLocs, triLocs;
    for (size_t i = 0; i < bestChain.size(); ++i) {
        int u = bestChain[i];
        if (i + 1 < bestChain.size()) {
            int bo = mv.bondOrder(u, bestChain[i + 1]);
            if (bo == 2) dblLocs.push_back(int(i + 1));
            else if (bo == 3) triLocs.push_back(int(i + 1));
        }
        for (const auto& e : mv.adj[size_t(u)]) {
            if (blockedAtoms.count(e.to) || chainSet.count(e.to) || !branchSet.count(e.to)) continue;
            childSubs.push_back({std::to_string(i + 1), nameSubtreeAsSubstituent(mv, e.to, subBlocked, e.order)});
        }
    }

    // Omit `"1-"` when single substituent on `methyl` (`chloromethyl`, `phenylmethyl`, `trifluoromethyl`)
    const bool omitOne = (bestChain.size() == 1);
    std::string pfx = assembleGroupedPrefixes(childSubs, omitOne);
    std::string stem = alkaneStemForLength(int(bestChain.size()));
    std::string unsat;
    if (dblLocs.empty() && triLocs.empty()) {
        unsat = ""; // `ethyl`, `2-chloroethyl`, `methyl`
    } else if (!dblLocs.empty() && triLocs.empty()) {
        if (bestChain.size() <= 2) unsat = "en";
        else unsat = "-" + std::to_string(dblLocs[0]) + "-en-1-";
    } else if (dblLocs.empty() && !triLocs.empty()) {
        if (bestChain.size() <= 2) unsat = "yn";
        else unsat = "-" + std::to_string(triLocs[0]) + "-yn-1-";
    }
    std::string tail = (attachBondOrder == 2) ? "ylidene" : ((attachBondOrder == 3) ? "ylidyne" : "yl");
    if (!unsat.empty() && unsat.back() == '-') return pfx + stem + unsat + tail;
    return pfx + stem + unsat + tail;
}

// Name a complete connected molecular component (`MolView`)!
static std::string nameComponentMaster(const MolView& mv) {
    if (mv.atoms.empty()) return {};

    // Monoatomic ions / hydrides / simple radicals
    if (mv.atoms.size() == 1) {
        const auto& a = mv.atoms[0];
        if (a.radical == 0) {
            if (a.z == 11 && a.charge == +1) return "sodium";
            if (a.z == 19 && a.charge == +1) return "potassium";
            if (a.z == 3 && a.charge == +1) return "lithium";
            if (a.z == 9 && a.charge == -1) return "fluoride";
            if (a.z == 17 && a.charge == -1) return "chloride";
            if (a.z == 35 && a.charge == -1) return "bromide";
            if (a.z == 53 && a.charge == -1) return "iodide";
            if (a.z == 8 && a.charge == 0 && a.implicitH == 2) return "water";
            if (a.z == 8 && a.charge == -1 && a.implicitH == 1) return "hydroxide";
            if (a.z == 8 && a.charge == +1 && a.implicitH == 3) return "oxidanium";
            if (a.z == 7 && a.charge == 0 && a.implicitH == 3) return "ammonia";
            if (a.z == 7 && a.charge == +1 && a.implicitH == 4) return "ammonium";
            if (a.z == 6 && a.charge == 0 && a.implicitH == 4) return "methane";
            if (a.z == 6 && a.charge == +1 && a.implicitH == 3) return "methylium";
            if (a.z == 6 && a.charge == -1 && a.implicitH == 3) return "methanide";
        } else if (a.z == 6 && a.charge == 0 && a.radical == 1 && a.implicitH == 3) {
            return "methyl";
        }
        return {};
    }

    for (const auto& a : mv.atoms) {
        if (a.radical != 0 || (a.z == 6 && a.charge != 0)) {
            return {};
        }
    }

    std::unordered_set<int> allAtoms;
    for (size_t i = 0; i < mv.atoms.size(); ++i) allAtoms.insert(int(i));

    auto allFgs = detectFunctionalGroups(mv, allAtoms);
    FgRank seniorRank = FgRank::None;
    for (const auto& fg : allFgs) {
        if (int(fg.rank) < int(seniorRank)) seniorRank = fg.rank;
    }

    std::vector<FgInstance> seniorFgs;
    for (const auto& fg : allFgs) {
        if (fg.rank == seniorRank) seniorFgs.push_back(fg);
    }

    // Special Case 1: Ester (`<esterR-yl> <acyl-oate / -carboxylate>`)!
    if (seniorRank == FgRank::Ester && !seniorFgs.empty()) {
        // Name the O-alkyl/aryl group of the first ester, then build a modified `MolView` replacing `-O-R` with `-O⁻` (`CarboxylateAnion`)!
        const auto& efg = seniorFgs[0];
        std::unordered_set<int> blkO = {efg.heteroAtom, efg.charCarbon};
        std::string rGroupName = nameSubtreeAsSubstituent(mv, efg.esterRAtom, blkO, 1);
        if (seniorFgs.size() >= 2) {
            rGroupName = isComplexSubstituentSpelling(rGroupName)
                ? (complexMultiplierPrefix(int(seniorFgs.size())) + "(" + rGroupName + ")")
                : (simpleMultiplierPrefix(int(seniorFgs.size())) + rGroupName);
        }

        // Prune all ester R subtrees from `mv` and turn `heteroAtom` into `[O-]` (`charge = -1`)
        MolView acylMv = mv;
        std::unordered_set<int> removedR;
        for (const auto& fg : seniorFgs) {
            std::vector<int> q = {fg.esterRAtom};
            removedR.insert(fg.esterRAtom);
            for (size_t qi = 0; qi < q.size(); ++qi) {
                int cur = q[qi];
                for (const auto& e : mv.adj[size_t(cur)]) {
                    if (e.to != fg.heteroAtom && !removedR.count(e.to)) {
                        removedR.insert(e.to);
                        q.push_back(e.to);
                    }
                }
            }
            acylMv.atoms[size_t(fg.heteroAtom)].charge = -1;
        }
        // Rebuild filtered `MolView` on remaining acyl atoms
        std::unordered_map<int, int> remap;
        MolView cleanAcyl;
        for (size_t i = 0; i < acylMv.atoms.size(); ++i) {
            if (removedR.count(int(i))) continue;
            int ni = int(cleanAcyl.atoms.size());
            remap[int(i)] = ni;
            cleanAcyl.atoms.push_back(acylMv.atoms[i]);
            cleanAcyl.inRingVertex.push_back(acylMv.inRingVertex[i]);
        }
        cleanAcyl.adj.resize(cleanAcyl.atoms.size());
        for (size_t i = 0; i < acylMv.atoms.size(); ++i) {
            if (!remap.count(int(i))) continue;
            int u = remap[int(i)];
            for (const auto& e : acylMv.adj[i]) {
                if (remap.count(e.to)) {
                    cleanAcyl.adj[size_t(u)].push_back({remap[e.to], e.order, e.origBondId, e.cip});
                }
            }
        }
        for (const auto& rb : acylMv.ringBlocks) {
            std::vector<int> nrb;
            for (int v : rb) if (remap.count(v)) nrb.push_back(remap[v]);
            if (nrb.size() == rb.size()) cleanAcyl.ringBlocks.push_back(std::move(nrb));
        }
        std::string atePart = nameComponentMaster(cleanAcyl);
        return rGroupName + " " + atePart;
    }

    // Special Case 2: Boronic Acid (`phenylboronic acid`, `(4-methoxyphenyl)boronic acid`, `butylboronic acid`)
    if (seniorRank == FgRank::BoronicAcid && seniorFgs.size() == 1) {
        const auto& bfg = seniorFgs[0];
        std::unordered_set<int> blk(bfg.claimedAtoms.begin(), bfg.claimedAtoms.end());
        std::string rad = nameSubtreeAsSubstituent(mv, bfg.anchorAtom, blk, 1);
        if (isComplexSubstituentSpelling(rad)) return "(" + rad + ")boronic acid";
        return rad + "boronic acid";
    }

    // Determine whether a Ring Parent or an Acyclic Chain Parent wins!
    // Count how many senior functional groups attach directly to each ring system vs acyclic component.
    struct ParentScoring {
        int seniorFgCount = 0;
        bool isRing = false;
        int parentSize = 0;
        int multBonds = 0;
        int dblBonds = 0;
        std::vector<int> fgLocs;
        std::vector<int> multLocs;
        std::vector<int> dblLocs;
        int substCount = 0;
        std::vector<LocantVal> substLocs;
        std::vector<LocantVal> alphaOrderedLocs;
        std::string formattedName;

        bool betterThan(const ParentScoring& o) const {
            if (seniorFgCount != o.seniorFgCount) return seniorFgCount > o.seniorFgCount;
            if (isRing != o.isRing) return isRing > o.isRing; // Ring beats chain when senior group count is tied (`iu.a`)!
            if (parentSize != o.parentSize) return parentSize > o.parentSize;
            if (multBonds != o.multBonds) return multBonds > o.multBonds;
            if (dblBonds != o.dblBonds) return dblBonds > o.dblBonds;
            if (fgLocs != o.fgLocs) return fgLocs < o.fgLocs;
            if (multLocs != o.multLocs) return multLocs < o.multLocs;
            if (dblLocs != o.dblLocs) return dblLocs < o.dblLocs;
            if (substCount != o.substCount) return substCount > o.substCount;
            if (substLocs != o.substLocs) {
                size_t m = std::min(substLocs.size(), o.substLocs.size());
                for (size_t i = 0; i < m; ++i) {
                    if (substLocs[i] < o.substLocs[i]) return true;
                    if (o.substLocs[i] < substLocs[i]) return false;
                }
                return substLocs.size() < o.substLocs.size();
            }
            if (alphaOrderedLocs != o.alphaOrderedLocs) {
                size_t m = std::min(alphaOrderedLocs.size(), o.alphaOrderedLocs.size());
                for (size_t i = 0; i < m; ++i) {
                    if (alphaOrderedLocs[i] < o.alphaOrderedLocs[i]) return true;
                    if (o.alphaOrderedLocs[i] < alphaOrderedLocs[i]) return false;
                }
                return alphaOrderedLocs.size() < o.alphaOrderedLocs.size();
            }
            return formattedName < o.formattedName;
        }
    };

    auto buildAlphaOrderedLocs = [](const std::vector<std::pair<std::string, std::string>>& subs) {
        std::vector<std::pair<std::string, LocantVal>> items;
        items.reserve(subs.size());
        for (const auto& [ls, ss] : subs) {
            items.push_back({iupacCitationSortKey(ss), parseDisplayLocant(ls)});
        }
        std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            return a.second < b.second;
        });
        std::vector<LocantVal> out;
        out.reserve(items.size());
        for (auto& it : items) out.push_back(std::move(it.second));
        return out;
    };

    std::vector<ParentScoring> candidates;

    auto halideWordFor = [](uint8_t z) -> std::string {
        if (z == 9) return "fluoride";
        if (z == 17) return "chloride";
        if (z == 35) return "bromide";
        return "iodide";
    };

    // Helper: format `(2<i>R</i>,3<i>S</i>)-` stereodescriptors for a parent atom-to-locant map!
    auto buildStereoPrefix = [&](const std::unordered_map<int, std::string>& atomLocMap,
                                 const std::vector<std::pair<int, int>>& parentDblEdges) -> std::string {
        struct SItem {
            int num = 0;
            int primes = 0;
            std::string rawLoc;
            std::string code;
            bool operator<(const SItem& o) const {
                if (num != o.num) return num < o.num;
                if (primes != o.primes) return primes < o.primes;
                return code < o.code;
            }
        };
        std::vector<SItem> items;
        for (const auto& [v, locStr] : atomLocMap) {
            if (!mv.atoms[size_t(v)].cip.empty()) {
                LocantVal lv = parseDisplayLocant(locStr);
                items.push_back({lv.num, lv.primes, locStr, mv.atoms[size_t(v)].cip});
            }
        }
        for (const auto& [u, v] : parentDblEdges) {
            std::string bc = mv.bondCip(u, v);
            if (!bc.empty() && atomLocMap.count(u) && atomLocMap.count(v)) {
                LocantVal lu = parseDisplayLocant(atomLocMap.at(u));
                LocantVal lv = parseDisplayLocant(atomLocMap.at(v));
                const LocantVal& low = (lu < lv) ? lu : lv;
                items.push_back({low.num, low.primes, low.display, bc});
            }
        }
        if (items.empty()) return {};
        std::sort(items.begin(), items.end());
        std::string out = "(";
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out += ",";
            out += items[i].rawLoc + "<i>" + items[i].code + "</i>";
        }
        out += ")-";
        return out;
    };

    // ---- Candidate Family A: Ring Assemblies (`1,1'-biphenyl`) & Ring Systems ----
    auto evaluateRingCandidateSet = [&](const std::vector<RingMatchCandidate>& rcList) {
        for (const auto& rc : rcList) {
            std::unordered_set<int> ringSet;
            for (const auto& [ra, _] : rc.atomToLocant) ringSet.insert(ra);

            std::vector<FgInstance> ringSeniorFgs;
            std::unordered_set<int> fgClaimedOnRing;
            for (const auto& fg : seniorFgs) {
                if (ringSet.count(fg.anchorAtom)) {
                    ringSeniorFgs.push_back(fg);
                    if (fg.charCarbon >= 0 && !ringSet.count(fg.charCarbon)) fgClaimedOnRing.insert(fg.charCarbon);
                    for (int ca : fg.claimedAtoms) fgClaimedOnRing.insert(ca);
                }
            }
            if (!seniorFgs.empty() && ringSeniorFgs.empty()) continue; // A chain or another ring bears the senior group!

            std::unordered_set<int> blocked = ringSet;
            blocked.insert(fgClaimedOnRing.begin(), fgClaimedOnRing.end());

            std::vector<std::pair<std::string, std::string>> subs;
            std::vector<LocantVal> subLocs;

            // N-substituents on principal ring carboxamide / amine!
            for (const auto& fg : ringSeniorFgs) {
                if ((fg.rank == FgRank::Amide || fg.rank == FgRank::Amine) && fg.heteroAtom >= 0) {
                    std::string nLabel = (ringSeniorFgs.size() == 1) ? "<i>N</i>" : (rc.atomToLocant.at(fg.anchorAtom) + "-<i>N</i>");
                    std::unordered_set<int> blkN = blocked;
                    blkN.insert(fg.heteroAtom);
                    for (const auto& e : mv.adj[size_t(fg.heteroAtom)]) {
                        if (e.to == fg.charCarbon || e.to == fg.anchorAtom) continue;
                        subs.push_back({nLabel, nameSubtreeAsSubstituent(mv, e.to, blkN, e.order)});
                        subLocs.push_back(parseDisplayLocant(nLabel));
                    }
                }
            }

            // Substituents on ring vertices
            for (const auto& [ra, locStr] : rc.atomToLocant) {
                for (const auto& e : mv.adj[size_t(ra)]) {
                    if (ringSet.count(e.to) || fgClaimedOnRing.count(e.to)) continue;
                    subs.push_back({locStr, nameSubtreeAsSubstituent(mv, e.to, blocked, e.order)});
                    subLocs.push_back(parseDisplayLocant(locStr));
                }
            }
            std::sort(subLocs.begin(), subLocs.end());

            std::vector<int> fgLocNums;
            std::vector<std::string> fgLocStrs;
            for (const auto& fg : ringSeniorFgs) {
                std::string ls = rc.atomToLocant.at(fg.anchorAtom);
                fgLocStrs.push_back(ls);
                fgLocNums.push_back(parseDisplayLocant(ls).num);
            }
            std::sort(fgLocNums.begin(), fgLocNums.end());
            std::sort(fgLocStrs.begin(), fgLocStrs.end(), [](const std::string& a, const std::string& b) {
                return parseDisplayLocant(a) < parseDisplayLocant(b);
            });

            // Double/triple bonds for non-aromatic `cyclo...` / `bicyclo...` / `spiro...` rings
            std::vector<int> dblLocs;
            std::vector<std::pair<int, int>> ringDblEdges;
            const bool isSatHydroRing = startsWith(rc.parentStem, "cyclo") ||
                                        startsWith(rc.parentStem, "bicyclo[") ||
                                        startsWith(rc.parentStem, "spiro[");
            if (isSatHydroRing) {
                for (const auto& [u, lu] : rc.atomToLocant) {
                    int nu = parseDisplayLocant(lu).num;
                    for (const auto& e : mv.adj[size_t(u)]) {
                        if (!ringSet.count(e.to) || u >= e.to || e.order < 2) continue;
                        int nv = parseDisplayLocant(rc.atomToLocant.at(e.to)).num;
                        if (std::abs(nu - nv) == 1 || (nu == 1 && nv == int(ringSet.size())) || (nv == 1 && nu == int(ringSet.size()))) {
                            int lowL = (std::abs(nu - nv) == 1) ? std::min(nu, nv) : int(ringSet.size());
                            dblLocs.push_back(lowL);
                            ringDblEdges.push_back({u, e.to});
                        }
                    }
                }
                std::sort(dblLocs.begin(), dblLocs.end());
            }

            const bool omitSingleLoc = (ringSeniorFgs.empty() && subs.size() == 1 &&
                                        (rc.parentStem == "benzen" || startsWith(rc.parentStem, "cyclo")));
            std::string pfx = assembleGroupedPrefixes(subs, omitSingleLoc);

            // Build parent + suffix string (including IUPAC retained benzene names!)
            std::string parentWord;
            if (rc.parentStem == "benzen" && ringSeniorFgs.size() == 1 && fgLocStrs[0] == "1") {
                switch (seniorRank) {
                    case FgRank::CarboxylicAcid:   parentWord = "benzoic acid"; break;
                    case FgRank::CarboxylateAnion: parentWord = "benzoate"; break;
                    case FgRank::AcylHalide:       parentWord = "benzoyl " + halideWordFor(ringSeniorFgs[0].halideZ); break;
                    case FgRank::Amide:            parentWord = "benzamide"; break;
                    case FgRank::Nitrile:          parentWord = "benzonitrile"; break;
                    case FgRank::Aldehyde:         parentWord = "benzaldehyde"; break;
                    case FgRank::SulfonicAcid:     parentWord = "benzenesulfonic acid"; break;
                    case FgRank::Alcohol:          parentWord = "phenol"; break;
                    case FgRank::Amine:            parentWord = "aniline"; break;
                    default: break;
                }
            }
            if (parentWord.empty() && rc.parentStem == "benzen" && ringSeniorFgs.empty() && subs.size() == 1 && subs[0].first == "1") {
                if (subs[0].second == "methyl") { pfx.clear(); parentWord = "toluene"; }
                else if (subs[0].second == "methoxy") { pfx.clear(); parentWord = "anisole"; }
                else if (subs[0].second == "ethenyl") { pfx.clear(); parentWord = "styrene"; }
            }

            if (parentWord.empty()) {
                std::string base = rc.indicatedH + rc.parentStem;
                if (isSatHydroRing) {
                    if (dblLocs.empty()) base += "an";
                    else if (dblLocs.size() == 1) {
                        base += (ringSeniorFgs.empty() && dblLocs[0] == 1) ? "en" : ("-" + std::to_string(dblLocs[0]) + "-en");
                    } else {
                        base += "a-";
                        for (size_t i = 0; i < dblLocs.size(); ++i) {
                            if (i > 0) base += ",";
                            base += std::to_string(dblLocs[i]);
                        }
                        base += "-" + simpleMultiplierPrefix(int(dblLocs.size())) + "en";
                    }
                }
                if (ringSeniorFgs.empty()) {
                    if (rc.parentStem != "1,1'-biphenyl" && !endsWith(base, "e")) base += "e";
                    parentWord = base;
                } else {
                    std::string sufName;
                    switch (seniorRank) {
                        case FgRank::CarboxylicAcid:   sufName = "carboxylic acid"; break;
                        case FgRank::CarboxylateAnion: sufName = "carboxylate"; break;
                        case FgRank::SulfonicAcid:     sufName = "sulfonic acid"; break;
                        case FgRank::AcylHalide:       sufName = "carbonyl " + halideWordFor(ringSeniorFgs[0].halideZ); break;
                        case FgRank::Amide:            sufName = "carboxamide"; break;
                        case FgRank::Nitrile:          sufName = "carbonitrile"; break;
                        case FgRank::Aldehyde:         sufName = "carbaldehyde"; break;
                        case FgRank::Ketone:           sufName = "one"; break;
                        case FgRank::Alcohol:          sufName = "ol"; break;
                        case FgRank::Thiol:            sufName = "thiol"; break;
                        case FgRank::Amine:            sufName = "amine"; break;
                        default: break;
                    }
                    int fCnt = int(ringSeniorFgs.size());
                    std::string fullSuf = (fCnt > 1 ? simpleMultiplierPrefix(fCnt) : std::string{}) + sufName;
                    if (!isVowelStart(fullSuf) && !endsWith(base, "e") && rc.parentStem != "1,1'-biphenyl") {
                        base += "e"; // Retain 'e' before consonant (`benzene-1,4-dicarboxylic acid`, `cyclohexanecarboxylic acid`)!
                    }
                    bool omitFgLoc = (fCnt == 1 && fgLocStrs[0] == "1" && startsWith(rc.parentStem, "cyclo") && subs.empty() && dblLocs.empty());
                    if (omitFgLoc) {
                        parentWord = base + fullSuf;
                    } else {
                        std::string locJoin;
                        for (size_t i = 0; i < fgLocStrs.size(); ++i) {
                            if (i > 0) locJoin += ",";
                            locJoin += fgLocStrs[i];
                        }
                        parentWord = base + "-" + locJoin + "-" + fullSuf;
                    }
                }
            }

            std::string joiner;
            if (!pfx.empty() && !parentWord.empty() &&
                (std::isdigit(static_cast<unsigned char>(parentWord[0])) || startsWith(parentWord, "1<i>H</i>") ||
                 startsWith(parentWord, "2<i>H</i>") || startsWith(parentWord, "9<i>H</i>"))) {
                joiner = "-";
            }
            std::string stereoPfx = buildStereoPrefix(rc.atomToLocant, ringDblEdges);

            ParentScoring ps;
            ps.seniorFgCount = int(ringSeniorFgs.size());
            ps.isRing = true;
            ps.parentSize = int(ringSet.size());
            ps.multBonds = int(dblLocs.size());
            ps.dblBonds = int(dblLocs.size());
            ps.fgLocs = std::move(fgLocNums);
            ps.multLocs = dblLocs;
            ps.dblLocs = dblLocs;
            ps.substCount = int(subs.size());
            ps.substLocs = std::move(subLocs);
            ps.alphaOrderedLocs = buildAlphaOrderedLocs(subs);
            ps.formattedName = stereoPfx + pfx + joiner + parentWord;
            candidates.push_back(std::move(ps));
        }
    };

    {
        std::vector<RingMatchCandidate> biphCands;
        if (checkBiphenylAssembly(mv, allAtoms, biphCands)) {
            evaluateRingCandidateSet(biphCands);
        }
        for (const auto& rb : mv.ringBlocks) {
            auto rcs = matchRingTemplatesOnBlock(mv, rb);
            evaluateRingCandidateSet(rcs);
        }
    }

    // ---- Candidate Family B: Acyclic Principal Carbon Chains ----
    // Enumerate all maximal simple paths of non-ring carbon atoms!
    {
        std::vector<int> nonRingCarbons;
        for (size_t i = 0; i < mv.atoms.size(); ++i) {
            if (!mv.inRingVertex[i] && mv.atoms[i].z == 6) nonRingCarbons.push_back(int(i));
        }

        std::vector<std::vector<int>> maximalChains;
        if (nonRingCarbons.size() == 1) {
            maximalChains.push_back({nonRingCarbons[0]});
        } else {
            // Find chain endpoints (degree <= 1 in non-ring-carbon subgraph)
            std::vector<int> endpoints;
            for (int u : nonRingCarbons) {
                int cDeg = 0;
                for (const auto& e : mv.adj[size_t(u)]) {
                    if (!mv.inRingVertex[size_t(e.to)] && mv.atoms[size_t(e.to)].z == 6) cDeg++;
                }
                if (cDeg <= 1) endpoints.push_back(u);
            }
            for (size_t si = 0; si < endpoints.size(); ++si) {
                int startU = endpoints[si];
                std::vector<int> path = {startU};
                std::unordered_set<int> vis = {startU};
                std::function<void(int)> dfs = [&](int u) {
                    bool ext = false;
                    for (const auto& e : mv.adj[size_t(u)]) {
                        int v = e.to;
                        if (vis.count(v) || mv.inRingVertex[size_t(v)] || mv.atoms[size_t(v)].z != 6) continue;
                        ext = true;
                        vis.insert(v);
                        path.push_back(v);
                        dfs(v);
                        path.pop_back();
                        vis.erase(v);
                    }
                    if (!ext) {
                        if (path.size() == 1) {
                            maximalChains.push_back(path);
                        } else if (path.back() > startU) {
                            maximalChains.push_back(path);
                            auto rev = path;
                            std::reverse(rev.begin(), rev.end());
                            maximalChains.push_back(std::move(rev));
                        }
                    }
                };
                dfs(startU);
            }
        }

        for (const auto& chain : maximalChains) {
            const int L = int(chain.size());
            std::unordered_set<int> chainSet(chain.begin(), chain.end());
            std::unordered_map<int, int> posOnChain;
            std::unordered_map<int, std::string> atomLocMap;
            for (int i = 0; i < L; ++i) {
                posOnChain[chain[size_t(i)]] = i + 1;
                atomLocMap[chain[size_t(i)]] = std::to_string(i + 1);
            }

            // Identify which senior FGs are incorporated into `chain`!
            // Terminal carbon-bearing FGs (`-COOH`, `-COO-`, `-COX`, `-CONR2`, `-CN`, `-CHO`) merge when `charCarbon` IS `chain[0]` or `chain[L-1]` (if <= 2)!
            std::vector<FgInstance> chainFgs;
            std::unordered_set<int> fgClaimed;
            bool terminalMerged = false;

            for (const auto& fg : seniorFgs) {
                if (fg.charCarbon >= 0) {
                    if (fg.charCarbon == chain.front() || fg.charCarbon == chain.back()) {
                        chainFgs.push_back(fg);
                        terminalMerged = true;
                        for (int ca : fg.claimedAtoms) fgClaimed.insert(ca);
                    }
                } else if (chainSet.count(fg.anchorAtom)) {
                    chainFgs.push_back(fg);
                    for (int ca : fg.claimedAtoms) fgClaimed.insert(ca);
                }
            }
            if (!seniorFgs.empty() && chainFgs.empty()) continue;

            std::vector<int> fgLocs;
            for (const auto& fg : chainFgs) {
                int cAtom = (fg.charCarbon >= 0) ? fg.charCarbon : fg.anchorAtom;
                fgLocs.push_back(posOnChain[cAtom]);
            }
            std::sort(fgLocs.begin(), fgLocs.end());

            // Unsaturation along `chain`
            std::vector<int> multLocs, dblLocs, triLocs;
            std::vector<std::pair<int, int>> chainDblEdges;
            for (int i = 0; i + 1 < L; ++i) {
                int bo = mv.bondOrder(chain[size_t(i)], chain[size_t(i + 1)]);
                if (bo == 2) {
                    multLocs.push_back(i + 1);
                    dblLocs.push_back(i + 1);
                    chainDblEdges.push_back({chain[size_t(i)], chain[size_t(i + 1)]});
                } else if (bo == 3) {
                    multLocs.push_back(i + 1);
                    triLocs.push_back(i + 1);
                }
            }

            // Substituents off `chain` (plus `N`-substituents on amide/amine!)
            std::unordered_set<int> blocked = chainSet;
            blocked.insert(fgClaimed.begin(), fgClaimed.end());
            std::vector<std::pair<std::string, std::string>> subs;
            std::vector<LocantVal> subLocs;

            for (const auto& fg : chainFgs) {
                if ((fg.rank == FgRank::Amide || fg.rank == FgRank::Amine) && fg.heteroAtom >= 0) {
                    std::unordered_set<int> blkN = blocked;
                    blkN.insert(fg.heteroAtom);
                    int hostC = (fg.charCarbon >= 0) ? fg.charCarbon : fg.anchorAtom;
                    for (const auto& e : mv.adj[size_t(fg.heteroAtom)]) {
                        if (e.to == hostC) continue;
                        subs.push_back({"<i>N</i>", nameSubtreeAsSubstituent(mv, e.to, blkN, e.order)});
                        subLocs.push_back(parseDisplayLocant("<i>N</i>"));
                    }
                }
            }
            for (int i = 0; i < L; ++i) {
                int u = chain[size_t(i)];
                for (const auto& e : mv.adj[size_t(u)]) {
                    if (chainSet.count(e.to) || fgClaimed.count(e.to)) continue;
                    std::string ls = std::to_string(i + 1);
                    subs.push_back({ls, nameSubtreeAsSubstituent(mv, e.to, blocked, e.order)});
                    subLocs.push_back(parseDisplayLocant(ls));
                }
            }
            std::sort(subLocs.begin(), subLocs.end());

            const bool omitSingleOne = (L <= 2 && chainFgs.empty() && multLocs.empty() && subs.size() == 1 &&
                                        subs[0].first == "1" && !isComplexSubstituentSpelling(subs[0].second));
            std::string pfx = assembleGroupedPrefixes(subs, omitSingleOne);

            // Build stem + unsaturation + principal suffix!
            std::string stem = alkaneStemForLength(L);
            std::string unsat;
            if (dblLocs.empty() && triLocs.empty()) {
                if (L >= 4 && chainFgs.size() >= 2) unsat = "ane";
                else unsat = "an";
            } else {
                if ((dblLocs.size() >= 2 || triLocs.size() >= 2) && L >= 4) stem += "a";
                if (!dblLocs.empty()) {
                    if (L <= 3 && triLocs.empty() && chainFgs.empty() && dblLocs.size() == 1) {
                        unsat += "en";
                    } else {
                        unsat += "-";
                        for (size_t i = 0; i < dblLocs.size(); ++i) {
                            if (i > 0) unsat += ",";
                            unsat += std::to_string(dblLocs[i]);
                        }
                        unsat += "-" + (dblLocs.size() > 1 ? simpleMultiplierPrefix(int(dblLocs.size())) : std::string{}) + "en";
                    }
                }
                if (!triLocs.empty()) {
                    if (!dblLocs.empty() && !endsWith(unsat, "e")) {
                        // `-3-en-1-yne` elides 'e' before `-1-yn`!
                    }
                    if (L <= 2 && dblLocs.empty() && chainFgs.empty() && triLocs.size() == 1) {
                        unsat += "yn";
                    } else {
                        unsat += "-";
                        for (size_t i = 0; i < triLocs.size(); ++i) {
                            if (i > 0) unsat += ",";
                            unsat += std::to_string(triLocs[i]);
                        }
                        unsat += "-" + (triLocs.size() > 1 ? simpleMultiplierPrefix(int(triLocs.size())) : std::string{}) + "yn";
                    }
                }
            }

            std::string parentWord;
            if (chainFgs.empty()) {
                parentWord = stem + unsat + (endsWith(unsat, "e") ? "" : "e");
            } else {
                std::string sufBase;
                switch (seniorRank) {
                    case FgRank::CarboxylicAcid:   sufBase = "oic acid"; break;
                    case FgRank::CarboxylateAnion: sufBase = "oate"; break;
                    case FgRank::SulfonicAcid:     sufBase = "sulfonic acid"; break;
                    case FgRank::AcylHalide:       sufBase = "oyl " + halideWordFor(chainFgs[0].halideZ); break;
                    case FgRank::Amide:            sufBase = "amide"; break;
                    case FgRank::Nitrile:          sufBase = "nitrile"; break;
                    case FgRank::Aldehyde:         sufBase = "al"; break;
                    case FgRank::Ketone:           sufBase = "one"; break;
                    case FgRank::Alcohol:          sufBase = "ol"; break;
                    case FgRank::Thiol:            sufBase = "thiol"; break;
                    case FgRank::Amine:            sufBase = "amine"; break;
                    default: break;
                }
                int fCnt = int(chainFgs.size());
                std::string fullSuf = (fCnt > 1 ? simpleMultiplierPrefix(fCnt) : std::string{}) + sufBase;
                if (!isVowelStart(fullSuf) && !endsWith(unsat, "e")) {
                    unsat += "e"; // `ethane-1,2-diol`, `hexanedioic acid`, `propanesulfonic acid`!
                }
                if (terminalMerged) {
                    // Terminal merged groups (`ethanoic acid`, `butan-2-enoic acid` -> `but-2-enoic acid`, `hexanedioic acid`, `N,N-dimethylethanamide`) omit `1` / `1,N`!
                    parentWord = stem + unsat + fullSuf;
                } else if (L <= 2 && fCnt == 1 && subs.empty() && multLocs.empty()) {
                    // `methanol`, `ethanol`, `ethanamine` (or explicit `ethan-1-ol` when substituted like `1-(...biphenyl...)ethan-1-ol`!)
                    parentWord = stem + unsat + fullSuf;
                } else {
                    std::string locJoin;
                    for (size_t i = 0; i < fgLocs.size(); ++i) {
                        if (i > 0) locJoin += ",";
                        locJoin += std::to_string(fgLocs[i]);
                    }
                    parentWord = stem + unsat + "-" + locJoin + "-" + fullSuf;
                }
            }

            std::string stereoPfx = buildStereoPrefix(atomLocMap, chainDblEdges);

            ParentScoring ps;
            ps.seniorFgCount = int(chainFgs.size());
            ps.isRing = false;
            ps.parentSize = L;
            ps.multBonds = int(multLocs.size());
            ps.dblBonds = int(dblLocs.size());
            ps.fgLocs = std::move(fgLocs);
            ps.multLocs = std::move(multLocs);
            ps.dblLocs = std::move(dblLocs);
            ps.substCount = int(subs.size());
            ps.substLocs = std::move(subLocs);
            ps.alphaOrderedLocs = buildAlphaOrderedLocs(subs);
            ps.formattedName = stereoPfx + pfx + parentWord;
            candidates.push_back(std::move(ps));
        }
    }

    if (candidates.empty()) return {};
    size_t bestIdx = 0;
    for (size_t i = 1; i < candidates.size(); ++i) {
        if (candidates[i].betterThan(candidates[bestIdx])) bestIdx = i;
    }
    return candidates[bestIdx].formattedName;
}

} // namespace

// ============================================================================
// 5b. Bundled Zero-JVM OPSIN 2.9.0 Helper Subprocess (`jchemdraft-opsin`)
// ============================================================================
std::string IupacNomenclature::locateOpsinExecutable() {
    const QProcessEnvironment sysEnv = QProcessEnvironment::systemEnvironment();
    const QString disableFlag = sysEnv.value(QStringLiteral("JCHEMDRAFT_DISABLE_OPSIN_HELPER")).trimmed().toLower();
    if (disableFlag == QStringLiteral("1") || disableFlag == QStringLiteral("true")) {
        return {};
    }

    const QString envBin = sysEnv.value(QStringLiteral("JCHEMDRAFT_OPSIN_BIN")).trimmed();
    if (!envBin.isEmpty()) {
        const QString low = envBin.toLower();
        if (low == QStringLiteral("none") || low == QStringLiteral("off") || low == QStringLiteral("0")) {
            return {};
        }
        QFileInfo efi(envBin);
        if (efi.exists() && efi.isFile()) {
            return efi.absoluteFilePath().toUtf8().toStdString();
        }
        return {};
    }

#if defined(_WIN32)
    const QString binName = QStringLiteral("jchemdraft-opsin.exe");
    const QString cachePlat = QStringLiteral("windows-x86_64");
#elif defined(__APPLE__)
    const QString binName = QStringLiteral("jchemdraft-opsin");
    const QString cachePlat = QStringLiteral("macos-arm64");
#else
    const QString binName = QStringLiteral("jchemdraft-opsin");
    const QString cachePlat = QStringLiteral("linux-x86_64");
#endif

    const QString appDir = QCoreApplication::instance()
        ? QCoreApplication::applicationDirPath()
        : QDir::currentPath();

    const QStringList nativeCandidates = {
        appDir + QStringLiteral("/tools/opsin/") + binName,
        appDir + QStringLiteral("/tools/") + binName,
        appDir + QLatin1Char('/') + binName,
        appDir + QStringLiteral("/../MacOS/") + binName,
        appDir + QStringLiteral("/../Resources/tools/opsin/") + binName,
        appDir + QStringLiteral("/../build-opsin-cache/") + cachePlat + QLatin1Char('/') + binName,
        appDir + QStringLiteral("/../../../../build-opsin-cache/") + cachePlat + QLatin1Char('/') + binName,
    };

    for (const QString& cand : nativeCandidates) {
        QFileInfo fi(cand);
        if (fi.exists() && fi.isFile() && fi.isExecutable()) {
            return fi.absoluteFilePath().toUtf8().toStdString();
        }
    }

    const QString pathBin = QStandardPaths::findExecutable(QStringLiteral("jchemdraft-opsin"));
    if (!pathBin.isEmpty()) {
        return pathBin.toUtf8().toStdString();
    }
    return {};
}

namespace {

static bool runStdinCaptureSmiles(const QString& program,
                                  const QStringList& args,
                                  const std::string& normalizedName,
                                  std::string& outSmiles,
                                  std::string* outError) {
    QProcess proc;
#if defined(_WIN32)
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* cpArgs) {
        cpArgs->flags |= CREATE_NO_WINDOW;
    });
#endif
    proc.start(program, args, QIODevice::ReadWrite);
    if (!proc.waitForStarted(3000)) {
        if (outError) *outError = "Failed to start jchemdraft-opsin helper.";
        return false;
    }
    const std::string payload = normalizedName + "\n";
    proc.write(payload.data(), static_cast<qint64>(payload.size()));
    proc.closeWriteChannel();

    if (!proc.waitForFinished(3000)) {
        proc.kill();
        proc.waitForFinished(500);
        if (outError) *outError = "jchemdraft-opsin helper timed out.";
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (outError) {
            const QByteArray errBytes = proc.readAllStandardError().trimmed();
            if (!errBytes.isEmpty()) {
                *outError = std::string(errBytes.constData(), static_cast<size_t>(errBytes.size()));
            }
        }
        return false;
    }
    const QByteArray outBytes = proc.readAllStandardOutput().trimmed();
    if (outBytes.isEmpty()) {
        if (outError) {
            const QByteArray errBytes = proc.readAllStandardError().trimmed();
            if (!errBytes.isEmpty()) {
                *outError = std::string(errBytes.constData(), static_cast<size_t>(errBytes.size()));
            }
        }
        return false;
    }
    QByteArray firstLine = outBytes.split('\n').front().trimmed();
    if (firstLine.isEmpty()) return false;
    int spaceIdx = firstLine.indexOf(' ');
    if (spaceIdx > 0) firstLine = firstLine.left(spaceIdx);
    outSmiles.assign(firstLine.constData(), static_cast<size_t>(firstLine.size()));
    return !outSmiles.empty();
}

static bool tryResolveViaOpsinHelper(const std::string& rawName,
                                     std::string& outSmiles,
                                     std::string* outError) {
    outSmiles.clear();
    const std::string normalized = normalizeChemicalInput(rawName);
    if (normalized.empty()) return false;

    const std::string binPath = IupacNomenclature::locateOpsinExecutable();
    if (!binPath.empty()) {
        const QString qBin = QString::fromUtf8(binPath.data(), static_cast<qsizetype>(binPath.size()));
        return runStdinCaptureSmiles(
            qBin,
            {QStringLiteral("-osmi"), QStringLiteral("-v")},
            normalized,
            outSmiles,
            outError);
    }
    return false;
}

static bool parseNameToGraphFallbackOnly(ChemGraph& outGraph,
                                         const std::string& chemicalName,
                                         Vec2 targetCenterPt,
                                         float targetBondLengthPt,
                                         std::string* outError) {
    FragBuilder frag;
    std::vector<StereoSpecItem> stereoSpecs;
    if (!parseChemicalNameMaster(chemicalName, frag, stereoSpecs, outError)) {
        return false;
    }

    // If `stereoSpecs` is empty AND `chemicalName` matched a lexicon molecule directly whose SMILES already contains `@` or `/` stereo,
    // use `IoChemBridge::importSmiles` directly so natural-product / amino-acid / sugar stereocenters from OPSIN's SMILES are preserved!
    if (stereoSpecs.empty()) {
        const auto& db = lexiconDB();
        std::string key = toLowerAscii(normalizeChemicalInput(chemicalName));
        auto mit = db.molecules.find(key);
        if (mit != db.molecules.end()) {
            if (IoChemBridge::importSmiles(outGraph, mit->second, targetCenterPt, targetBondLengthPt, nullptr)) {
                return true;
            }
        }
    }

    ChemGraph built;
    std::unordered_map<int, uint32_t> idxToAid;
    if (!convertFragToChemGraph(frag, built, targetCenterPt, targetBondLengthPt, &idxToAid, outError)) {
        return false;
    }
    if (!stereoSpecs.empty()) {
        enforceStereoSpecsOnGraph(built, frag, idxToAid, stereoSpecs);
    }
    outGraph = std::move(built);
    return true;
}

} // namespace

// ============================================================================
// 6. Public Entry Points (`IupacNomenclature`)
// ============================================================================

bool IupacNomenclature::parseNameToGraph(ChemGraph& outGraph,
                                         const std::string& chemicalName,
                                         Vec2 targetCenterPt,
                                         float targetBondLengthPt,
                                         std::string* outError) {
    // 1. Primary high-accuracy path: zero-JVM GraalVM CE OPSIN 2.9.0 native helper subprocess
    std::string opsinSmiles;
    std::string opsinErr;
    if (tryResolveViaOpsinHelper(chemicalName, opsinSmiles, &opsinErr) && !opsinSmiles.empty()) {
        std::string obErr;
        if (IoChemBridge::importSmiles(outGraph, opsinSmiles, targetCenterPt, targetBondLengthPt, &obErr)) {
            return true;
        }
    }

    // 2. Built-in zero-dependency C++20 OPSIN-lexicon fallback when helper or obabel is absent,
    //    or for informal benchtop abbreviations (`DMF`, `THF`, `DIPEA`, `Boc2O`, `DMAP`, etc.)
    if (parseNameToGraphFallbackOnly(outGraph, chemicalName, targetCenterPt, targetBondLengthPt, outError)) {
        return true;
    }
    if (outError && !opsinErr.empty()) *outError = opsinErr;
    return false;
}

bool IupacNomenclature::resolveNameToSmiles(const std::string& chemicalName,
                                            std::string& outIsomericSmiles,
                                            std::string* outError) {
    outIsomericSmiles.clear();

    // 1. Primary high-accuracy path: zero-JVM GraalVM CE OPSIN 2.9.0 native helper subprocess
    std::string opsinErr;
    if (tryResolveViaOpsinHelper(chemicalName, outIsomericSmiles, &opsinErr) && !outIsomericSmiles.empty()) {
        return true;
    }

    // 2. Built-in lexicon & C++20 parser fallback (without re-spawning jchemdraft-opsin)
    const auto& db = lexiconDB();
    std::string cleaned = normalizeChemicalInput(chemicalName);
    auto mit = db.molecules.find(toLowerAscii(cleaned));
    if (mit != db.molecules.end()) {
        outIsomericSmiles = mit->second;
        return true;
    }

    ChemGraph g;
    if (!parseNameToGraphFallbackOnly(g, chemicalName, {0.0f, 0.0f}, 14.4f, outError)) {
        if (outError && !opsinErr.empty()) *outError = opsinErr;
        return false;
    }
    outIsomericSmiles = IoChemBridge::exportSmiles(g);
    if (outIsomericSmiles.empty()) {
        if (outError) *outError = "Failed to serialize SMILES for parsed IUPAC graph.";
        return false;
    }
    return true;
}

std::string IupacNomenclature::generateNameFromGraph(const ChemGraph& srcGraph,
                                                     const std::unordered_set<uint32_t>& subset,
                                                     bool richItalicMarkup) {
    if (srcGraph.atoms().empty()) return {};

    ChemGraph work;
    if (subset.empty()) {
        work = srcGraph;
    } else {
        std::vector<uint32_t> selVec(subset.begin(), subset.end());
        work = srcGraph.extractSubgraph(selVec);
    }
    if (work.atoms().empty()) return {};

    // Expand nicknames (`Ph`, `Boc`, `CF3`, `OAc`, `CO2Et`, `OMe`, etc.) on the temporary copy!
    work.expandAllNicknames(14.4f);

    auto comps = work.allConnectedComponents();
    if (comps.empty()) return {};

    std::vector<std::string> compNames;
    std::vector<std::string> cations, anions;

    for (const auto& comp : comps) {
        int netCharge = 0;
        bool hasSpecial = false;
        for (uint32_t aid : comp.atomIds) {
            const Atom* a = work.findAtom(aid);
            if (!a) continue;
            if (a->nodeKind != SpecialNodeKind::StandardAtom) hasSpecial = true;
            netCharge += work.effectiveAtomCharge(aid);
        }
        if (hasSpecial) continue;

        MolView mv = buildMolViewComponent(work, comp.atomIds);
        std::string nm = nameComponentMaster(mv);
        if (nm.empty()) return {};

        if (netCharge > 0) cations.push_back(nm);
        else if (netCharge < 0) anions.push_back(nm);
        else compNames.push_back(nm);
    }

    std::string combined;
    if (!cations.empty() && !anions.empty() && compNames.empty()) {
        // Ionic salt formatting (`sodium benzoate`)!
        std::sort(cations.begin(), cations.end());
        cations.erase(std::unique(cations.begin(), cations.end()), cations.end());
        std::sort(anions.begin(), anions.end());
        anions.erase(std::unique(anions.begin(), anions.end()), anions.end());
        for (size_t i = 0; i < cations.size(); ++i) {
            if (i > 0) combined += " ";
            combined += cations[i];
        }
        for (const auto& an : anions) combined += " " + an;
    } else {
        for (const auto& c : cations) compNames.push_back(c);
        for (const auto& a : anions) compNames.push_back(a);
        for (size_t i = 0; i < compNames.size(); ++i) {
            if (i > 0) combined += "; ";
            combined += compNames[i];
        }
    }

    if (!richItalicMarkup) {
        return stripChemMarkup(combined);
    }
    return combined;
}

} // namespace xdc
