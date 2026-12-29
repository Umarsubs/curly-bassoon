// font.cpp - see font.h. Own TTF parser/rasterizer/SDF atlas/layout
// and Arabic-script shaping. No third-party code.
#include "font.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ne::font {
namespace {

bool In(Codepoint cp, Codepoint lo, Codepoint hi) { return cp >= lo && cp <= hi; }

} // namespace

// ---- UTF-8 -----------------------------------------------------------
std::vector<Codepoint> DecodeUtf8(std::string_view s) {
    std::vector<Codepoint> out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        const auto c = uint8_t(s[i]);
        if (c < 0x80) { out.push_back(c); ++i; continue; }
        int len = 0;
        Codepoint cp = 0, minCp = 0;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; minCp = 0x80; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; minCp = 0x800; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; minCp = 0x10000; }
        bool ok = len > 0 && i + size_t(len) <= s.size();
        if (ok) {
            for (int k = 1; k < len; ++k) {
                const auto cc = uint8_t(s[i + k]);
                if ((cc & 0xC0) != 0x80) { ok = false; break; }
                cp = (cp << 6) | (cc & 0x3F);
            }
        }
        if (!ok || cp < minCp || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.push_back(kReplacement);
            ++i; // resync on the next byte
            continue;
        }
        out.push_back(cp);
        i += size_t(len);
    }
    return out;
}

void AppendUtf8(std::string& out, Codepoint cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = kReplacement;
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

std::string EncodeUtf8(const std::vector<Codepoint>& cps) {
    std::string out;
    for (Codepoint cp : cps) AppendUtf8(out, cp);
    return out;
}

// ---- Arabic joining --------------------------------------------------
bool IsArabicScript(Codepoint cp) {
    return In(cp, 0x0600, 0x06FF) || In(cp, 0x0750, 0x077F) ||
           In(cp, 0x08A0, 0x08FF) || In(cp, 0xFB50, 0xFDFF) ||
           In(cp, 0xFE70, 0xFEFF);
}
bool IsTransparentMark(Codepoint cp) {
    return In(cp, 0x064B, 0x065F) || cp == 0x0670 || cp == 0x0674 ||
           In(cp, 0x06D6, 0x06DC) || In(cp, 0x06DF, 0x06E4) ||
           cp == 0x06E7 || cp == 0x06E8 || In(cp, 0x06EA, 0x06ED) ||
           In(cp, 0x0610, 0x061A) || In(cp, 0x08D3, 0x08E1) ||
           In(cp, 0x08E3, 0x0902) || In(cp, 0x064B, 0x0652);
}
bool IsRtlStrong(Codepoint cp) {
    if (In(cp, 0x0590, 0x05FF)) return cp >= 0x05D0; // Hebrew letters
    if (!IsArabicScript(cp)) return false;
    // Digits/punctuation inside the Arabic blocks are not strong.
    if (In(cp, 0x0600, 0x0605) || cp == 0x060C || cp == 0x061B ||
        cp == 0x061F || In(cp, 0x0660, 0x0669) || In(cp, 0x06F0, 0x06F9) ||
        cp == 0x06DD || cp == 0x06DE)
        return false;
    return true;
}

JoiningType GetJoiningType(Codepoint cp) {
    using J = JoiningType;
    if (cp == 0x200D || cp == 0x0640) return J::JoinCausing; // ZWJ, tatweel
    if (cp == 0x200C) return J::NonJoining;                  // ZWNJ breaks
    if (IsTransparentMark(cp)) return J::Transparent;
    if (!In(cp, 0x0620, 0x06FF)) {
        // Already-shaped presentation forms: treat by form suffix so
        // pre-shaped text still joins sanely if re-shaped.
        if (In(cp, 0xFE80, 0xFEFC) || In(cp, 0xFB50, 0xFBB1))
            return J::DualJoining;
        return J::NonJoining;
    }
    // Right-joining: alef family, dal/reh/zain family, waw family,
    // teh marbuta, alef maksura, Urdu ٹ-like retroflexes are dual but
    // ڈ ڑ ژ are right-joining like their base letters.
    switch (cp) {
        case 0x0622: case 0x0623: case 0x0624: case 0x0625:
        case 0x0627: case 0x0629: case 0x062F: case 0x0630:
        case 0x0631: case 0x0632: case 0x0648: case 0x0649:
        case 0x0671: case 0x0672: case 0x0673: case 0x0675:
        case 0x0676: case 0x0677: case 0x0688: case 0x0689:
        case 0x068A: case 0x068B: case 0x068C: case 0x068D:
        case 0x068E: case 0x068F: case 0x0690: case 0x0691:
        case 0x0692: case 0x0693: case 0x0694: case 0x0695:
        case 0x0696: case 0x0697: case 0x0698: case 0x0699:
        case 0x06C0: case 0x06C3: case 0x06C4: case 0x06C5:
        case 0x06C6: case 0x06C7: case 0x06C8: case 0x06C9:
        case 0x06CA: case 0x06CB: case 0x06CD: case 0x06CF:
        case 0x06D2: case 0x06D3: case 0x06D5: case 0x06BA:
        case 0x06EE: case 0x06EF:
            return J::RightJoining;
        case 0x0621: // hamza alone never joins
            return J::NonJoining;
        default:
            break;
    }
    if (In(cp, 0x0626, 0x064A) || In(cp, 0x066E, 0x066F) ||
        In(cp, 0x0678, 0x0687) || In(cp, 0x069A, 0x06BF) ||
        cp == 0x06C1 || cp == 0x06CC || cp == 0x06CE || cp == 0x06D0 ||
        In(cp, 0x06FA, 0x06FC) || cp == 0x06FF)
        return J::DualJoining;
    return J::NonJoining; // digits, punctuation, symbols
}

bool GetPresentationForms(Codepoint cp, PresentationForms& out) {
    // {base, isolated, final, initial, medial}; 0 = form does not
    // exist (right-joining letters have no initial/medial).
    static const struct { Codepoint base, iso, fin, ini, med; } kForms[] = {
        {0x0621, 0xFE80, 0, 0, 0},
        {0x0622, 0xFE81, 0xFE82, 0, 0},
        {0x0623, 0xFE83, 0xFE84, 0, 0},
        {0x0624, 0xFE85, 0xFE86, 0, 0},
        {0x0625, 0xFE87, 0xFE88, 0, 0},
        {0x0626, 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C},
        {0x0627, 0xFE8D, 0xFE8E, 0, 0},
        {0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92},
        {0x0629, 0xFE93, 0xFE94, 0, 0},
        {0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98},
        {0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C},
        {0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0},
        {0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4},
        {0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8},
        {0x062F, 0xFEA9, 0xFEAA, 0, 0},
        {0x0630, 0xFEAB, 0xFEAC, 0, 0},
        {0x0631, 0xFEAD, 0xFEAE, 0, 0},
        {0x0632, 0xFEAF, 0xFEB0, 0, 0},
        {0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4},
        {0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8},
        {0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC},
        {0x0636, 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0},
        {0x0637, 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4},
        {0x0638, 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8},
        {0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC},
        {0x063A, 0xFECD, 0xFECE, 0xFECF, 0xFED0},
        {0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4},
        {0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8},
        {0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC},
        {0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0},
        {0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4},
        {0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8},
        {0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC},
        {0x0648, 0xFEED, 0xFEEE, 0, 0},
        {0x0649, 0xFEEF, 0xFEF0, 0, 0},
        {0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4},
        // Urdu / Persian / extended letters (Forms-A).
        {0x0671, 0xFB50, 0xFB51, 0, 0},          // alef wasla
        {0x067B, 0xFB52, 0xFB53, 0xFB54, 0xFB55}, // ٻ beeh
        {0x067E, 0xFB56, 0xFB57, 0xFB58, 0xFB59}, // پ peh
        {0x0680, 0xFB5A, 0xFB5B, 0xFB5C, 0xFB5D}, // ڀ beheh
        {0x0679, 0xFB66, 0xFB67, 0xFB68, 0xFB69}, // ٹ tteh
        {0x0683, 0xFB76, 0xFB77, 0xFB78, 0xFB79}, // ڃ nyeh
        {0x0686, 0xFB7A, 0xFB7B, 0xFB7C, 0xFB7D}, // چ tcheh
        {0x0687, 0xFB7E, 0xFB7F, 0xFB80, 0xFB81}, // ڇ tcheheh
        {0x068D, 0xFB82, 0xFB83, 0, 0},           // ڍ ddahal
        {0x068C, 0xFB84, 0xFB85, 0, 0},           // ڌ dahal
        {0x068E, 0xFB86, 0xFB87, 0, 0},           // ڎ dul
        {0x0688, 0xFB88, 0xFB89, 0, 0},           // ڈ ddal
        {0x0698, 0xFB8A, 0xFB8B, 0, 0},           // ژ jeh
        {0x0691, 0xFB8C, 0xFB8D, 0, 0},           // ڑ rreh
        {0x06A9, 0xFB8E, 0xFB8F, 0xFB90, 0xFB91}, // ک keheh
        {0x06AF, 0xFB92, 0xFB93, 0xFB94, 0xFB95}, // گ gaf
        {0x06B3, 0xFB96, 0xFB97, 0xFB98, 0xFB99}, // ڳ gueh
        {0x06BA, 0xFB9E, 0xFB9F, 0, 0},           // ں noon ghunna
        {0x06C3, 0xFBA4, 0xFBA5, 0, 0},           // ؃ heh+yeh above
        {0x06C1, 0xFBA6, 0xFBA7, 0xFBA8, 0xFBA9}, // ہ heh goal
        {0x06BE, 0xFBAA, 0xFBAB, 0xFBAC, 0xFBAD}, // ھ heh doachashmee
        {0x06D2, 0xFBAE, 0xFBAF, 0, 0},           // ے yeh barree
        {0x06D3, 0xFBB0, 0xFBB1, 0, 0},           // ۓ yeh barree+hamza
        {0x06CC, 0xFBFC, 0xFBFD, 0xFBFE, 0xFBFF}, // ی farsi yeh
    };
    for (const auto& f : kForms) {
        if (f.base == cp) {
            out = {f.iso, f.fin, f.ini, f.med};
            return true;
        }
    }
    return false;
}

namespace {
// Does `a` connect forward to `b` (a is logically before b)?
bool JoinsForward(Codepoint a, Codepoint b) {
    const JoiningType ja = GetJoiningType(a), jb = GetJoiningType(b);
    const bool aCan = ja == JoiningType::DualJoining ||
                      ja == JoiningType::JoinCausing;
    const bool bCan = jb == JoiningType::DualJoining ||
                      jb == JoiningType::RightJoining ||
                      jb == JoiningType::JoinCausing;
    return aCan && bCan;
}
// Neighbour index skipping transparent marks; -1 when none.
int PrevSolid(const std::vector<Codepoint>& cps, int i) {
    for (int k = i - 1; k >= 0; --k)
        if (GetJoiningType(cps[k]) != JoiningType::Transparent) return k;
    return -1;
}
int NextSolid(const std::vector<Codepoint>& cps, int i) {
    for (int k = i + 1; k < int(cps.size()); ++k)
        if (GetJoiningType(cps[k]) != JoiningType::Transparent) return k;
    return -1;
}
Codepoint LamAlefForm(Codepoint alef, bool joinsPrev) {
    // لا لآ لأ لإ isolated/final ligatures.
    switch (alef) {
        case 0x0627: return joinsPrev ? 0xFEFC : 0xFEFB;
        case 0x0622: return joinsPrev ? 0xFEF6 : 0xFEF5;
        case 0x0623: return joinsPrev ? 0xFEF8 : 0xFEF7;
        case 0x0625: return joinsPrev ? 0xFEFA : 0xFEF9;
        default: return 0;
    }
}
} // namespace

std::vector<ShapedChar> ShapeArabic(const std::vector<Codepoint>& logical) {
    std::vector<ShapedChar> out;
    out.reserve(logical.size());
    const int n = int(logical.size());
    for (int i = 0; i < n; ++i) {
        const Codepoint cp = logical[i];
        ShapedChar sc;
        sc.original = cp;
        sc.cluster = i;
        sc.rtl = IsRtlStrong(cp) || IsTransparentMark(cp);
        if (cp == 0x200C || cp == 0x200D) { // ZWNJ/ZWJ: effect only
            sc.shaped = 0;
            out.push_back(sc);
            continue;
        }
        // Lam-alef ligature (marks between them block the merge).
        if (cp == 0x0644 && i + 1 < n) {
            if (const Codepoint lig = LamAlefForm(logical[i + 1], false)) {
                const int prev = PrevSolid(logical, i);
                const bool joinsPrev =
                    prev >= 0 && JoinsForward(logical[prev], cp);
                sc.shaped = LamAlefForm(logical[i + 1], joinsPrev);
                (void)lig;
                sc.form = joinsPrev ? JoiningForm::Final
                                    : JoiningForm::Isolated;
                sc.rtl = true;
                out.push_back(sc);
                ++i; // alef consumed into the ligature
                continue;
            }
        }
        PresentationForms forms;
        if (GetPresentationForms(cp, forms)) {
            const int prev = PrevSolid(logical, i);
            const int next = NextSolid(logical, i);
            const bool joinsPrev =
                prev >= 0 && JoinsForward(logical[prev], cp);
            const bool joinsNext =
                next >= 0 && JoinsForward(cp, logical[next]);
            if (joinsPrev && joinsNext && forms.medial) {
                sc.shaped = forms.medial; sc.form = JoiningForm::Medial;
            } else if (joinsPrev && forms.final) {
                sc.shaped = forms.final; sc.form = JoiningForm::Final;
            } else if (joinsNext && forms.initial) {
                sc.shaped = forms.initial; sc.form = JoiningForm::Initial;
            } else {
                sc.shaped = forms.isolated; sc.form = JoiningForm::Isolated;
            }
            sc.rtl = true;
        } else {
            sc.shaped = cp;
        }
        out.push_back(sc);
    }
    return out;
}

// ---- Simplified bidi -------------------------------------------------
namespace {
enum class DirClass { Ltr, Rtl, Number, Neutral };
DirClass Classify(const ShapedChar& sc) {
    const Codepoint cp = sc.original;
    if (sc.rtl || IsRtlStrong(cp)) return DirClass::Rtl;
    if ((cp >= '0' && cp <= '9') || In(cp, 0x0660, 0x0669) ||
        In(cp, 0x06F0, 0x06F9))
        return DirClass::Number;
    if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
        In(cp, 0x00C0, 0x024F) || In(cp, 0x0370, 0x04FF) ||
        In(cp, 0x4E00, 0x9FFF) || In(cp, 0x3040, 0x30FF) ||
        In(cp, 0xAC00, 0xD7AF))
        return DirClass::Ltr;
    return DirClass::Neutral;
}
Codepoint MirrorBracket(Codepoint cp) {
    switch (cp) {
        case '(': return ')'; case ')': return '(';
        case '[': return ']'; case ']': return '[';
        case '{': return '}'; case '}': return '{';
        case '<': return '>'; case '>': return '<';
        default: return cp;
    }
}
} // namespace

std::vector<ShapedChar> ToVisualOrder(std::vector<ShapedChar> shaped,
                                      BaseDirection base) {
    if (shaped.empty()) return shaped;
    bool paragraphRtl = base == BaseDirection::Rtl;
    if (base == BaseDirection::Auto) {
        for (const auto& sc : shaped) {
            const DirClass d = Classify(sc);
            if (d == DirClass::Rtl) { paragraphRtl = true; break; }
            if (d == DirClass::Ltr) break;
        }
    }
    // Resolve each char to a run direction: numbers are an LTR island
    // (in an RTL paragraph they still read left-to-right); neutrals
    // take the surrounding direction when both sides agree, else the
    // paragraph direction.
    const int n = int(shaped.size());
    std::vector<DirClass> cls(n);
    for (int i = 0; i < n; ++i) cls[i] = Classify(shaped[i]);
    std::vector<bool> rtlRun(n, paragraphRtl);
    for (int i = 0; i < n; ++i) {
        if (cls[i] == DirClass::Rtl) rtlRun[i] = true;
        else if (cls[i] == DirClass::Ltr || cls[i] == DirClass::Number)
            rtlRun[i] = false;
    }
    for (int i = 0; i < n;) {
        if (cls[i] != DirClass::Neutral) { ++i; continue; }
        int j = i;
        while (j < n && cls[j] == DirClass::Neutral) ++j;
        const bool before = i > 0 ? rtlRun[i - 1] : paragraphRtl;
        const bool after = j < n ? rtlRun[j] : paragraphRtl;
        const bool resolved = (before == after) ? before : paragraphRtl;
        for (int k = i; k < j; ++k) rtlRun[k] = resolved;
        i = j;
    }
    // Split into runs, reverse run order for RTL paragraphs, reverse
    // the chars inside RTL runs.
    struct Run { int begin, end; bool rtl; };
    std::vector<Run> runs;
    for (int i = 0; i < n;) {
        int j = i + 1;
        while (j < n && rtlRun[j] == rtlRun[i]) ++j;
        runs.push_back({i, j, rtlRun[i]});
        i = j;
    }
    if (paragraphRtl) std::reverse(runs.begin(), runs.end());
    std::vector<ShapedChar> out;
    out.reserve(n);
    for (const Run& r : runs) {
        if (r.rtl) {
            for (int i = r.end - 1; i >= r.begin; --i) {
                ShapedChar sc = shaped[i];
                if (sc.shaped == sc.original)
                    sc.shaped = MirrorBracket(sc.shaped);
                out.push_back(sc);
            }
        } else {
            for (int i = r.begin; i < r.end; ++i) out.push_back(shaped[i]);
        }
    }
    return out;
}

std::vector<ShapedChar> ShapeTextUtf8(std::string_view utf8,
                                      BaseDirection base) {
    return ToVisualOrder(ShapeArabic(DecodeUtf8(utf8)), base);
}

std::string ShapeToVisualUtf8(std::string_view utf8, BaseDirection base) {
    std::string out;
    for (const auto& sc : ShapeTextUtf8(utf8, base))
        if (sc.shaped) AppendUtf8(out, sc.shaped);
    return out;
}

// ---- TrueType parser -------------------------------------------------
namespace {
// Bounds-checked big-endian readers over the whole file.
struct Reader {
    const uint8_t* p = nullptr;
    size_t size = 0;
    bool Ok(size_t off, size_t len) const {
        return off <= size && len <= size - off;
    }
    uint16_t U16(size_t off) const {
        return Ok(off, 2) ? uint16_t((p[off] << 8) | p[off + 1]) : 0;
    }
    int16_t I16(size_t off) const { return int16_t(U16(off)); }
    uint32_t U32(size_t off) const {
        return Ok(off, 4) ? (uint32_t(p[off]) << 24) |
                                (uint32_t(p[off + 1]) << 16) |
                                (uint32_t(p[off + 2]) << 8) | p[off + 3]
                          : 0;
    }
    uint8_t U8(size_t off) const { return Ok(off, 1) ? p[off] : 0; }
    int8_t I8(size_t off) const { return int8_t(U8(off)); }
};
uint32_t Tag(const char* t) {
    return (uint32_t(uint8_t(t[0])) << 24) | (uint32_t(uint8_t(t[1])) << 16) |
           (uint32_t(uint8_t(t[2])) << 8) | uint32_t(uint8_t(t[3]));
}
void SetError(std::string* error, const std::string& msg) {
    if (error) *error = msg;
}
} // namespace

const uint8_t* Font::TableData(const char* tag, uint32_t* length) const {
    auto it = tables_.find(Tag(tag));
    if (it == tables_.end()) return nullptr;
    if (length) *length = it->second.length;
    return data_.data() + it->second.offset;
}

bool Font::LoadFromFile(const std::string& path, std::string* error,
                        int ttcIndex) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) { SetError(error, "cannot open font file: " + path); return false; }
    const std::streamoff len = in.tellg();
    if (len <= 0 || len > (std::streamoff(64) << 20)) {
        SetError(error, "bad font file size: " + path);
        return false;
    }
    std::vector<uint8_t> bytes;
    bytes.resize(size_t(len));
    in.seekg(0);
    if (!in.read(reinterpret_cast<char*>(bytes.data()), len)) {
        SetError(error, "cannot read font file: " + path);
        return false;
    }
    path_ = path;
    return LoadFromMemory(std::move(bytes), error, ttcIndex);
}

bool Font::LoadFromMemory(std::vector<uint8_t> bytes, std::string* error,
                          int ttcIndex) {
    valid_ = false;
    tables_.clear();
    kern_.clear();
    family_.clear();
    data_ = std::move(bytes);
    Reader r{data_.data(), data_.size()};
    if (r.size < 12) { SetError(error, "font too small"); return false; }
    size_t base = 0;
    const uint32_t flavor = r.U32(0);
    if (flavor == Tag("ttcf")) { // TrueType Collection
        const uint32_t count = r.U32(8);
        if (ttcIndex < 0 || uint32_t(ttcIndex) >= count) {
            SetError(error, "TTC index out of range");
            return false;
        }
        base = r.U32(12 + size_t(ttcIndex) * 4);
        if (!r.Ok(base, 12)) { SetError(error, "bad TTC offset"); return false; }
    }
    const uint32_t sfnt = r.U32(base);
    if (sfnt == Tag("OTTO")) {
        SetError(error, "CFF OpenType (.otf) not supported; use glyf TTF");
        return false;
    }
    if (sfnt == Tag("wOFF") || sfnt == Tag("wOF2")) {
        SetError(error, "WOFF fonts not supported; use TTF");
        return false;
    }
    if (sfnt != 0x00010000 && sfnt != Tag("true") && sfnt != Tag("typ1")) {
        SetError(error, "not a TrueType font");
        return false;
    }
    const int numTables = r.U16(base + 4);
    for (int i = 0; i < numTables; ++i) {
        const size_t rec = base + 12 + size_t(i) * 16;
        if (!r.Ok(rec, 16)) { SetError(error, "truncated table directory"); return false; }
        Table t{r.U32(rec + 8), r.U32(rec + 12)};
        if (!r.Ok(t.offset, t.length)) continue; // skip broken table
        tables_[r.U32(rec)] = t;
    }
    for (const char* need : {"head", "maxp", "hhea", "hmtx", "loca", "glyf", "cmap"}) {
        if (!TableData(need)) {
            SetError(error, std::string("missing table: ") + need);
            return false;
        }
    }
    auto off = [&](const char* tag) {
        return size_t(tables_[Tag(tag)].offset);
    };
    unitsPerEm_ = r.U16(off("head") + 18);
    indexToLocFormat_ = r.I16(off("head") + 50);
    if (unitsPerEm_ <= 0) { SetError(error, "bad unitsPerEm"); return false; }
    numGlyphs_ = r.U16(off("maxp") + 4);
    ascent_ = r.I16(off("hhea") + 4);
    descent_ = r.I16(off("hhea") + 6);
    lineGap_ = r.I16(off("hhea") + 8);
    numHMetrics_ = r.U16(off("hhea") + 34);
    if (numGlyphs_ <= 0 || numHMetrics_ <= 0) {
        SetError(error, "bad glyph/metric counts");
        return false;
    }
    if (const uint8_t* os2 = TableData("OS/2")) {
        const size_t o = size_t(os2 - data_.data());
        const uint16_t version = r.U16(o);
        if (version >= 2 && tables_[Tag("OS/2")].length >= 90)
            capHeight_ = r.I16(o + 88);
    }
    // cmap: prefer (3,10) fmt12, then any fmt12, (3,1)/(0,*) fmt4, fmt6.
    {
        const size_t cmap = off("cmap");
        const int count = r.U16(cmap + 2);
        int bestScore = -1;
        for (int i = 0; i < count; ++i) {
            const size_t rec = cmap + 4 + size_t(i) * 8;
            if (!r.Ok(rec, 8)) break;
            const int platform = r.U16(rec), encoding = r.U16(rec + 2);
            const uint32_t sub = r.U32(rec + 4);
            if (!r.Ok(cmap + sub, 2)) continue;
            const int format = r.U16(cmap + sub);
            if (format != 4 && format != 6 && format != 12) continue;
            int score = format == 12 ? 40 : format == 4 ? 30 : 10;
            if (platform == 3 && encoding == 10) score += 5;
            else if (platform == 0) score += 4;
            else if (platform == 3 && encoding == 1) score += 3;
            if (score > bestScore) {
                bestScore = score;
                cmapOffset_ = uint32_t(cmap + sub);
                cmapFormat_ = format;
            }
        }
        if (cmapFormat_ < 0) { SetError(error, "no usable cmap subtable"); return false; }
    }
    // kern format 0 (Microsoft). GPOS kerning is not parsed.
    if (TableData("kern")) {
        const size_t k = off("kern");
        if (r.U16(k) == 0) { // version 0
            const int nTables = r.U16(k + 2);
            size_t sub = k + 4;
            for (int t = 0; t < nTables && r.Ok(sub, 6); ++t) {
                const uint32_t length = r.U16(sub + 2);
                const int format = r.U8(sub + 4);
                if (format == 0 && r.Ok(sub, 14)) {
                    const int pairs = r.U16(sub + 6);
                    for (int i = 0; i < pairs; ++i) {
                        const size_t rec = sub + 14 + size_t(i) * 6;
                        if (!r.Ok(rec, 6)) break;
                        kern_[(uint32_t(r.U16(rec)) << 16) | r.U16(rec + 2)] =
                            r.I16(rec + 4);
                    }
                }
                if (length == 0) break;
                sub += length;
            }
        }
    }
    // Family name (nameID 16 preferred, else 1; UTF-16BE or ASCII).
    if (TableData("name")) {
        const size_t nm = off("name");
        const int count = r.U16(nm + 2);
        const size_t storage = nm + r.U16(nm + 4);
        int bestScore = -1;
        for (int i = 0; i < count; ++i) {
            const size_t rec = nm + 6 + size_t(i) * 12;
            if (!r.Ok(rec, 12)) break;
            const int platform = r.U16(rec), nameId = r.U16(rec + 6);
            const int len = r.U16(rec + 8);
            const size_t strOff = storage + r.U16(rec + 10);
            if ((nameId != 1 && nameId != 16) || !r.Ok(strOff, len)) continue;
            int score = (nameId == 16 ? 2 : 0) + (platform == 3 ? 1 : 0);
            if (score <= bestScore) continue;
            std::string name;
            if (platform == 3 || platform == 0) {
                for (int k = 0; k + 1 < len; k += 2) {
                    const uint16_t ch = r.U16(strOff + k);
                    if (ch >= 0x20 && ch < 0x7F) name += char(ch);
                }
            } else {
                for (int k = 0; k < len; ++k) {
                    const uint8_t ch = r.U8(strOff + k);
                    if (ch >= 0x20 && ch < 0x7F) name += char(ch);
                }
            }
            if (!name.empty()) { family_ = name; bestScore = score; }
        }
    }
    valid_ = true;
    return true;
}

uint16_t Font::GlyphId(Codepoint cp) const {
    if (!valid_) return 0;
    Reader r{data_.data(), data_.size()};
    const size_t sub = cmapOffset_;
    uint16_t gid = 0;
    if (cmapFormat_ == 4) {
        if (cp > 0xFFFF) return 0;
        const int segCount = r.U16(sub + 6) / 2;
        const size_t endCodes = sub + 14;
        const size_t startCodes = endCodes + size_t(segCount) * 2 + 2;
        const size_t deltas = startCodes + size_t(segCount) * 2;
        const size_t rangeOffs = deltas + size_t(segCount) * 2;
        for (int i = 0; i < segCount; ++i) {
            if (cp > r.U16(endCodes + size_t(i) * 2)) continue;
            if (cp < r.U16(startCodes + size_t(i) * 2)) return 0;
            const int16_t delta = r.I16(deltas + size_t(i) * 2);
            const uint16_t rangeOff = r.U16(rangeOffs + size_t(i) * 2);
            if (rangeOff == 0) {
                gid = uint16_t((cp + delta) & 0xFFFF);
            } else {
                const size_t glyphIndexOff = rangeOffs + size_t(i) * 2 +
                    rangeOff + (cp - r.U16(startCodes + size_t(i) * 2)) * 2;
                gid = r.U16(glyphIndexOff);
                if (gid) gid = uint16_t((gid + delta) & 0xFFFF);
            }
            break;
        }
    } else if (cmapFormat_ == 12) {
        const uint32_t groups = r.U32(sub + 12);
        uint32_t lo = 0, hi = groups;
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2;
            const size_t rec = sub + 16 + size_t(mid) * 12;
            if (!r.Ok(rec, 12)) break;
            const uint32_t start = r.U32(rec), end = r.U32(rec + 4);
            if (cp < start) hi = mid;
            else if (cp > end) lo = mid + 1;
            else { gid = uint16_t(r.U32(rec + 8) + (cp - start)); break; }
        }
    } else if (cmapFormat_ == 6) {
        const uint32_t first = r.U16(sub + 6), count = r.U16(sub + 8);
        if (cp >= first && cp < first + count)
            gid = r.U16(sub + 10 + (cp - first) * 2);
    }
    return gid < numGlyphs_ ? gid : 0;
}

float Font::Advance(uint16_t gid) const {
    if (!valid_ || gid >= numGlyphs_) return 0;
    Reader r{data_.data(), data_.size()};
    const size_t hmtx = tables_.at(Tag("hmtx")).offset;
    const int idx = std::min<int>(gid, numHMetrics_ - 1);
    return r.U16(hmtx + size_t(idx) * 4);
}
float Font::LeftSideBearing(uint16_t gid) const {
    if (!valid_ || gid >= numGlyphs_) return 0;
    Reader r{data_.data(), data_.size()};
    const size_t hmtx = tables_.at(Tag("hmtx")).offset;
    if (gid < numHMetrics_) return r.I16(hmtx + size_t(gid) * 4 + 2);
    const size_t lsbArray = hmtx + size_t(numHMetrics_) * 4;
    return r.I16(lsbArray + size_t(gid - numHMetrics_) * 2);
}
float Font::Kerning(uint16_t left, uint16_t right) const {
    auto it = kern_.find((uint32_t(left) << 16) | right);
    return it == kern_.end() ? 0.0f : float(it->second);
}

uint32_t Font::GlyphOffset(uint16_t gid) const {
    if (!valid_ || gid >= numGlyphs_) return 0;
    Reader r{data_.data(), data_.size()};
    const size_t loca = tables_.at(Tag("loca")).offset;
    uint32_t begin = 0, end = 0;
    if (indexToLocFormat_ == 0) {
        begin = uint32_t(r.U16(loca + size_t(gid) * 2)) * 2;
        end = uint32_t(r.U16(loca + size_t(gid + 1) * 2)) * 2;
    } else {
        begin = r.U32(loca + size_t(gid) * 4);
        end = r.U32(loca + size_t(gid + 1) * 4);
    }
    if (begin >= end) return 0; // empty glyph (space etc.)
    const uint32_t glyf = tables_.at(Tag("glyf")).offset;
    const uint32_t glyfLen = tables_.at(Tag("glyf")).length;
    if (end > glyfLen || !r.Ok(glyf + begin, 10)) return 0;
    return glyf + begin;
}

Font::BBox Font::GlyphBBox(uint16_t gid) const {
    BBox box;
    const uint32_t off = GlyphOffset(gid);
    if (!off) return box;
    Reader r{data_.data(), data_.size()};
    box.xMin = r.I16(off + 2);
    box.yMin = r.I16(off + 4);
    box.xMax = r.I16(off + 6);
    box.yMax = r.I16(off + 8);
    box.empty = box.xMax <= box.xMin || box.yMax <= box.yMin;
    return box;
}

bool Font::AppendOutline(uint16_t gid, float m00, float m01, float m10,
                         float m11, float dx, float dy, int depth,
                         std::vector<Contour>& out) const {
    if (depth > 8) return false;
    const uint32_t off = GlyphOffset(gid);
    if (!off) return true; // empty component contributes nothing
    Reader r{data_.data(), data_.size()};
    const int numContours = r.I16(off);
    auto xform = [&](float x, float y, bool on) {
        return OutlinePoint{m00 * x + m01 * y + dx,
                            m10 * x + m11 * y + dy, on};
    };
    if (numContours >= 0) {
        // Simple glyph.
        size_t p = off + 10;
        std::vector<int> endPts(numContours);
        for (int i = 0; i < numContours; ++i) endPts[i] = r.U16(p + size_t(i) * 2);
        p += size_t(numContours) * 2;
        const int instructionLen = r.U16(p);
        p += 2 + instructionLen;
        const int totalPoints = numContours ? endPts.back() + 1 : 0;
        if (totalPoints <= 0 || totalPoints > 100000) return totalPoints == 0;
        std::vector<uint8_t> flags;
        flags.reserve(totalPoints);
        while (int(flags.size()) < totalPoints && r.Ok(p, 1)) {
            const uint8_t flag = r.U8(p++);
            flags.push_back(flag);
            if (flag & 0x08) { // repeat
                const int repeat = r.U8(p++);
                for (int i = 0; i < repeat; ++i) flags.push_back(flag);
            }
        }
        if (int(flags.size()) < totalPoints) return false;
        std::vector<float> xs(totalPoints), ys(totalPoints);
        float x = 0;
        for (int i = 0; i < totalPoints; ++i) {
            const uint8_t f = flags[i];
            if (f & 0x02) { // x-short
                const int d = r.U8(p++);
                x += (f & 0x10) ? d : -d;
            } else if (!(f & 0x10)) {
                x += r.I16(p); p += 2;
            }
            xs[i] = x;
        }
        float y = 0;
        for (int i = 0; i < totalPoints; ++i) {
            const uint8_t f = flags[i];
            if (f & 0x04) { // y-short
                const int d = r.U8(p++);
                y += (f & 0x20) ? d : -d;
            } else if (!(f & 0x20)) {
                y += r.I16(p); p += 2;
            }
            ys[i] = y;
        }
        int start = 0;
        for (int c = 0; c < numContours; ++c) {
            Contour contour;
            for (int i = start; i <= endPts[c] && i < totalPoints; ++i)
                contour.push_back(xform(xs[i], ys[i], flags[i] & 0x01));
            if (contour.size() >= 2) out.push_back(std::move(contour));
            start = endPts[c] + 1;
        }
        return true;
    }
    // Composite glyph: transformed component glyphs.
    size_t p = off + 10;
    bool more = true;
    while (more) {
        if (!r.Ok(p, 4)) return false;
        const uint16_t flags = r.U16(p);
        const uint16_t component = r.U16(p + 2);
        p += 4;
        int arg1 = 0, arg2 = 0;
        if (flags & 0x0001) { arg1 = r.I16(p); arg2 = r.I16(p + 2); p += 4; }
        else { arg1 = r.I8(p); arg2 = r.I8(p + 1); p += 2; }
        float a = 1, b = 0, c = 0, d = 1;
        auto f2dot14 = [&](size_t at) { return r.I16(at) / 16384.0f; };
        if (flags & 0x0008) { a = d = f2dot14(p); p += 2; }
        else if (flags & 0x0040) { a = f2dot14(p); d = f2dot14(p + 2); p += 4; }
        else if (flags & 0x0080) {
            a = f2dot14(p); b = f2dot14(p + 2);
            c = f2dot14(p + 4); d = f2dot14(p + 6); p += 8;
        }
        // Component transform composed with the parent transform.
        const float cm00 = m00 * a + m01 * c, cm01 = m00 * b + m01 * d;
        const float cm10 = m10 * a + m11 * c, cm11 = m10 * b + m11 * d;
        float cdx = dx, cdy = dy;
        std::vector<Contour> sub;
        if (!AppendOutline(component, cm00, cm01, cm10, cm11, 0, 0,
                           depth + 1, sub))
            return false;
        if (flags & 0x0002) { // args are xy offsets (component space)
            cdx += m00 * arg1 + m01 * arg2;
            cdy += m10 * arg1 + m11 * arg2;
        } else {
            // Point matching: align component point arg2 onto the
            // already-placed parent point arg1.
            std::vector<OutlinePoint> placed;
            for (const auto& contour : out)
                placed.insert(placed.end(), contour.begin(), contour.end());
            std::vector<OutlinePoint> mine;
            for (const auto& contour : sub)
                mine.insert(mine.end(), contour.begin(), contour.end());
            if (arg1 >= 0 && arg1 < int(placed.size()) && arg2 >= 0 &&
                arg2 < int(mine.size())) {
                cdx = placed[arg1].x - mine[arg2].x;
                cdy = placed[arg1].y - mine[arg2].y;
            }
        }
        for (auto& contour : sub) {
            for (auto& pt : contour) { pt.x += cdx; pt.y += cdy; }
            out.push_back(std::move(contour));
        }
        more = (flags & 0x0020) != 0;
    }
    return true;
}

bool Font::GetOutline(uint16_t gid, std::vector<Contour>& out) const {
    out.clear();
    if (!valid_) return false;
    return AppendOutline(gid, 1, 0, 0, 1, 0, 0, 0, out);
}

namespace {
void FlattenQuad(Point p0, Point p1, Point p2, float tol, int depth,
                 std::vector<Point>& out) {
    // Flatness: distance of control point from the chord.
    const float mx = (p0.x + p2.x) * 0.5f, my = (p0.y + p2.y) * 0.5f;
    const float dx = p1.x - mx, dy = p1.y - my;
    if (depth >= 10 || dx * dx + dy * dy <= tol * tol) {
        out.push_back(p2);
        return;
    }
    const Point q0{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
    const Point q1{(p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f};
    const Point mid{(q0.x + q1.x) * 0.5f, (q0.y + q1.y) * 0.5f};
    FlattenQuad(p0, q0, mid, tol, depth + 1, out);
    FlattenQuad(mid, q1, p2, tol, depth + 1, out);
}
} // namespace

bool Font::GetPolygons(uint16_t gid, float toleranceUnits,
                       std::vector<std::vector<Point>>& out) const {
    out.clear();
    std::vector<Contour> contours;
    if (!GetOutline(gid, contours)) return false;
    const float tol = std::max(1.0f, toleranceUnits);
    for (const Contour& contour : contours) {
        if (contour.size() < 2) continue;
        // Resolve implied on-curve points between off-curve pairs and
        // pick a starting on-curve point (TrueType contour rules).
        std::vector<Point> poly;
        const int n = int(contour.size());
        Point start;
        int first = 0;
        if (contour[0].onCurve) {
            start = {contour[0].x, contour[0].y};
            first = 1;
        } else if (contour[n - 1].onCurve) {
            start = {contour[n - 1].x, contour[n - 1].y};
            first = 0;
        } else {
            start = {(contour[0].x + contour[n - 1].x) * 0.5f,
                     (contour[0].y + contour[n - 1].y) * 0.5f};
            first = 0;
        }
        poly.push_back(start);
        Point cur = start;
        Point control{0, 0};
        bool haveControl = false;
        const int count = contour[0].onCurve ? n - 1 : n;
        for (int k = 0; k < count; ++k) {
            const OutlinePoint& pt = contour[(first + k) % n];
            if (pt.onCurve) {
                if (haveControl) {
                    FlattenQuad(cur, control, {pt.x, pt.y}, tol, 0, poly);
                    haveControl = false;
                } else {
                    poly.push_back({pt.x, pt.y});
                }
                cur = {pt.x, pt.y};
            } else {
                if (haveControl) {
                    const Point implied{(control.x + pt.x) * 0.5f,
                                        (control.y + pt.y) * 0.5f};
                    FlattenQuad(cur, control, implied, tol, 0, poly);
                    cur = implied;
                }
                control = {pt.x, pt.y};
                haveControl = true;
            }
        }
        if (haveControl) FlattenQuad(cur, control, start, tol, 0, poly);
        if (poly.size() >= 3) out.push_back(std::move(poly));
    }
    return true;
}

// ---- Rasterizer ------------------------------------------------------
namespace {
// Glyph polygons mapped to pixel space (y down), plus bitmap bounds.
struct PixelGlyph {
    std::vector<std::vector<Point>> polys;
    int offsetX = 0, offsetY = 0, w = 0, h = 0;
    float advancePx = 0;
    bool empty = true;
};
PixelGlyph PrepareGlyph(const Font& font, uint16_t gid, float emPx, int padPx) {
    PixelGlyph g;
    const float scale = emPx / float(font.unitsPerEm());
    g.advancePx = font.Advance(gid) * scale;
    std::vector<std::vector<Point>> polys;
    // Flatten to ~1/4 pixel at the bake size.
    if (!font.GetPolygons(gid, font.unitsPerEm() / std::max(1.0f, emPx) * 0.25f,
                          polys) ||
        polys.empty())
        return g;
    float xMin = 1e30f, yMin = 1e30f, xMax = -1e30f, yMax = -1e30f;
    for (const auto& poly : polys)
        for (const Point& p : poly) {
            xMin = std::min(xMin, p.x * scale);
            xMax = std::max(xMax, p.x * scale);
            yMin = std::min(yMin, -p.y * scale); // y down
            yMax = std::max(yMax, -p.y * scale);
        }
    const int ix0 = int(std::floor(xMin)) - padPx;
    const int iy0 = int(std::floor(yMin)) - padPx;
    const int ix1 = int(std::ceil(xMax)) + padPx;
    const int iy1 = int(std::ceil(yMax)) + padPx;
    if (ix1 - ix0 <= 0 || iy1 - iy0 <= 0 || ix1 - ix0 > 4096 ||
        iy1 - iy0 > 4096)
        return g;
    g.offsetX = ix0;
    g.offsetY = iy0;
    g.w = ix1 - ix0;
    g.h = iy1 - iy0;
    g.empty = false;
    g.polys.reserve(polys.size());
    for (const auto& poly : polys) {
        std::vector<Point> mapped;
        mapped.reserve(poly.size());
        for (const Point& p : poly)
            mapped.push_back({p.x * scale - float(ix0),
                              -p.y * scale - float(iy0)});
        g.polys.push_back(std::move(mapped));
    }
    return g;
}
struct Edge { float x0, y0, x1, y1; };
std::vector<Edge> EdgesOf(const PixelGlyph& g) {
    std::vector<Edge> edges;
    for (const auto& poly : g.polys) {
        const int n = int(poly.size());
        for (int i = 0; i < n; ++i) {
            const Point a = poly[i], b = poly[(i + 1) % n];
            if (a.x == b.x && a.y == b.y) continue;
            edges.push_back({a.x, a.y, b.x, b.y});
        }
    }
    return edges;
}
// Nonzero winding number of point (x,y); >0 or <0 means inside.
int WindingAt(const std::vector<Edge>& edges, float x, float y) {
    int winding = 0;
    for (const Edge& e : edges) {
        if (e.y0 <= y) {
            if (e.y1 > y) {
                const float isLeft =
                    (e.x1 - e.x0) * (y - e.y0) - (x - e.x0) * (e.y1 - e.y0);
                if (isLeft > 0) ++winding;
            }
        } else if (e.y1 <= y) {
            const float isLeft =
                (e.x1 - e.x0) * (y - e.y0) - (x - e.x0) * (e.y1 - e.y0);
            if (isLeft < 0) --winding;
        }
    }
    return winding;
}
float DistToSegment(float px, float py, const Edge& e) {
    const float dx = e.x1 - e.x0, dy = e.y1 - e.y0;
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? ((px - e.x0) * dx + (py - e.y0) * dy) / len2 : 0;
    t = std::clamp(t, 0.0f, 1.0f);
    const float ex = e.x0 + dx * t - px, ey = e.y0 + dy * t - py;
    return std::sqrt(ex * ex + ey * ey);
}
} // namespace

GlyphBitmap RasterizeCoverage(const Font& font, uint16_t gid, float emPx,
                              int padPx) {
    GlyphBitmap bmp;
    const PixelGlyph g = PrepareGlyph(font, gid, emPx, padPx);
    bmp.advancePx = g.advancePx;
    if (g.empty) return bmp;
    bmp.w = g.w; bmp.h = g.h;
    bmp.offsetX = g.offsetX; bmp.offsetY = g.offsetY;
    bmp.pixels.assign(size_t(g.w) * g.h, 0);
    const std::vector<Edge> edges = EdgesOf(g);
    // Analytic coverage in x, supersampled in y (8 subrows): for each
    // subrow, sweep edge crossings left-to-right tracking winding.
    constexpr int kSubRows = 8;
    std::vector<float> cover(size_t(g.w) * g.h, 0.0f);
    std::vector<std::pair<float, int>> crossings;
    for (int sy = 0; sy < g.h * kSubRows; ++sy) {
        const float y = (sy + 0.5f) / kSubRows;
        crossings.clear();
        for (const Edge& e : edges) {
            if ((e.y0 <= y && e.y1 > y) || (e.y1 <= y && e.y0 > y)) {
                const float t = (y - e.y0) / (e.y1 - e.y0);
                crossings.push_back({e.x0 + (e.x1 - e.x0) * t,
                                     e.y1 > e.y0 ? 1 : -1});
            }
        }
        if (crossings.size() < 2) continue;
        std::sort(crossings.begin(), crossings.end());
        const int row = sy / kSubRows;
        int winding = 0;
        for (size_t i = 0; i + 1 < crossings.size(); ++i) {
            winding += crossings[i].second;
            if (winding == 0) continue;
            const float x0 = std::max(0.0f, crossings[i].first);
            const float x1 = std::min(float(g.w), crossings[i + 1].first);
            if (x1 <= x0) continue;
            const int px0 = int(std::floor(x0)), px1 = int(std::ceil(x1));
            for (int px = px0; px < px1 && px < g.w; ++px) {
                const float overlap =
                    std::min(x1, px + 1.0f) - std::max(x0, float(px));
                if (overlap > 0)
                    cover[size_t(row) * g.w + px] += overlap / kSubRows;
            }
        }
    }
    for (size_t i = 0; i < cover.size(); ++i)
        bmp.pixels[i] = uint8_t(std::clamp(cover[i], 0.0f, 1.0f) * 255.0f + 0.5f);
    return bmp;
}

GlyphBitmap RasterizeSdf(const Font& font, uint16_t gid, float emPx,
                         int spreadPx) {
    GlyphBitmap bmp;
    const int spread = std::max(1, spreadPx);
    const PixelGlyph g = PrepareGlyph(font, gid, emPx, spread);
    bmp.advancePx = g.advancePx;
    if (g.empty) return bmp;
    bmp.w = g.w; bmp.h = g.h;
    bmp.offsetX = g.offsetX; bmp.offsetY = g.offsetY;
    bmp.pixels.assign(size_t(g.w) * g.h, 0);
    const std::vector<Edge> edges = EdgesOf(g);
    // Uniform grid so each texel only measures nearby segments;
    // segments farther than `spread` cannot change the clamped value.
    constexpr int kCell = 16;
    const int gridW = (g.w + kCell - 1) / kCell;
    const int gridH = (g.h + kCell - 1) / kCell;
    std::vector<std::vector<int>> grid(size_t(gridW) * gridH);
    for (int ei = 0; ei < int(edges.size()); ++ei) {
        const Edge& e = edges[ei];
        const int cx0 = std::max(0, int(std::floor(
            (std::min(e.x0, e.x1) - spread) / kCell)));
        const int cx1 = std::min(gridW - 1, int(std::floor(
            (std::max(e.x0, e.x1) + spread) / kCell)));
        const int cy0 = std::max(0, int(std::floor(
            (std::min(e.y0, e.y1) - spread) / kCell)));
        const int cy1 = std::min(gridH - 1, int(std::floor(
            (std::max(e.y0, e.y1) + spread) / kCell)));
        for (int cy = cy0; cy <= cy1; ++cy)
            for (int cx = cx0; cx <= cx1; ++cx)
                grid[size_t(cy) * gridW + cx].push_back(ei);
    }
    for (int y = 0; y < g.h; ++y) {
        for (int x = 0; x < g.w; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            float best = float(spread); // clamp distance
            const auto& cell = grid[size_t(y / kCell) * gridW + (x / kCell)];
            for (int ei : cell) {
                const float d = DistToSegment(px, py, edges[ei]);
                if (d < best) best = d;
                if (best <= 0.01f) break;
            }
            const bool inside = WindingAt(edges, px, py) != 0;
            const float signedDist = inside ? best : -best;
            const float v = 0.5f + signedDist / (2.0f * spread);
            bmp.pixels[size_t(y) * g.w + x] =
                uint8_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    return bmp;
}

float SdfAlpha(uint8_t sdfValue, float smoothing) {
    const float d = sdfValue / 255.0f;
    const float w = std::max(1e-4f, smoothing);
    float t = std::clamp((d - (kSdfEdge - w)) / (2.0f * w), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t); // smoothstep
}

// ---- Glyph atlas -----------------------------------------------------
GlyphAtlas::GlyphAtlas(int width, int height, int emPx, int spreadPx)
    : width_(std::max(64, width)), height_(std::max(64, height)),
      emPx_(std::max(8, emPx)), spreadPx_(std::max(1, spreadPx)),
      pixels_(size_t(width_) * height_, 0) {}

void GlyphAtlas::Clear() {
    std::fill(pixels_.begin(), pixels_.end(), 0);
    cache_.clear();
    cursorX_ = 1; cursorY_ = 1; rowH_ = 0;
    ++version_;
}

bool GlyphAtlas::Pack(int w, int h, int& outX, int& outY) {
    if (w + 2 > width_ || h + 2 > height_) return false;
    if (cursorX_ + w + 1 > width_) { // next shelf
        cursorX_ = 1;
        cursorY_ += rowH_ + 1;
        rowH_ = 0;
    }
    if (cursorY_ + h + 1 > height_) return false;
    outX = cursorX_;
    outY = cursorY_;
    cursorX_ += w + 1;
    rowH_ = std::max(rowH_, h);
    return true;
}

bool GlyphAtlas::Grow() {
    if (width_ >= 4096 && height_ >= 4096) return false;
    const int newW = std::min(4096, width_ * 2);
    const int newH = std::min(4096, height_ * 2);
    std::vector<uint8_t> next(size_t(newW) * newH, 0);
    for (int y = 0; y < height_; ++y)
        std::memcpy(&next[size_t(y) * newW], &pixels_[size_t(y) * width_],
                    width_);
    pixels_ = std::move(next);
    width_ = newW;
    height_ = newH;
    ++version_;
    return true;
}

const GlyphAtlas::Entry* GlyphAtlas::Get(const Font& font, int fontIndex,
                                         uint16_t gid) {
    const uint64_t key = (uint64_t(uint32_t(fontIndex)) << 32) | gid;
    auto it = cache_.find(key);
    if (it != cache_.end()) return &it->second;
    GlyphBitmap bmp = RasterizeSdf(font, gid, float(emPx_), spreadPx_);
    Entry entry;
    entry.advanceEm = font.Advance(gid) / float(font.unitsPerEm());
    if (!bmp.empty()) {
        int px = 0, py = 0;
        // Grow until it fits; at max size, evict everything and retry
        // once (rare: >4096x4096 of distinct glyphs in one session).
        bool cleared = false;
        while (!Pack(bmp.w, bmp.h, px, py)) {
            if (Grow()) continue;
            if (cleared) return nullptr;
            Clear();
            cleared = true;
        }
        for (int y = 0; y < bmp.h; ++y)
            std::memcpy(&pixels_[size_t(py + y) * width_ + px],
                        &bmp.pixels[size_t(y) * bmp.w], bmp.w);
        entry.x = px; entry.y = py; entry.w = bmp.w; entry.h = bmp.h;
        entry.offsetXEm = bmp.offsetX / float(emPx_);
        entry.offsetYEm = bmp.offsetY / float(emPx_);
        entry.empty = false;
        ++version_;
    }
    return &cache_.emplace(key, entry).first->second;
}

void GlyphAtlas::Prebake(const Font& font, int fontIndex,
                         const std::vector<Codepoint>& cps) {
    for (Codepoint cp : cps) {
        const uint16_t gid = font.GlyphId(cp);
        if (gid) Get(font, fontIndex, gid);
    }
}

// ---- Font stack ------------------------------------------------------
int FontStack::AddFont(Font font) {
    if (!font.valid()) return -1;
    fonts_.push_back(std::move(font));
    return int(fonts_.size()) - 1;
}
int FontStack::LoadFontFile(const std::string& path, std::string* error) {
    Font font;
    if (!font.LoadFromFile(path, error)) return -1;
    return AddFont(std::move(font));
}
bool FontStack::Resolve(Codepoint shaped, Codepoint original,
                        int& fontIndex, uint16_t& gid) const {
    for (size_t i = 0; i < fonts_.size(); ++i) {
        gid = fonts_[i].GlyphId(shaped);
        if (gid) { fontIndex = int(i); return true; }
    }
    if (original != shaped) {
        for (size_t i = 0; i < fonts_.size(); ++i) {
            gid = fonts_[i].GlyphId(original);
            if (gid) { fontIndex = int(i); return true; }
        }
    }
    if (!fonts_.empty()) { fontIndex = 0; gid = 0; return true; }
    return false;
}

int FontStack::LoadSystemFonts(std::string* log) {
    // Order matters: Latin UI font first, Arabic-capable fallback
    // second. A ./fonts/*.ttf drop-in (shipping our own font with the
    // game) beats system fonts, so it is tried first of all.
    std::vector<std::string> candidates;
    std::error_code ec;
    if (std::filesystem::is_directory("fonts", ec)) {
        for (const auto& entry :
             std::filesystem::directory_iterator("fonts", ec)) {
            const std::string p = entry.path().string();
            if (p.size() > 4 &&
                (p.substr(p.size() - 4) == ".ttf" ||
                 p.substr(p.size() - 4) == ".TTF"))
                candidates.push_back(p);
        }
        std::sort(candidates.begin(), candidates.end());
    }
#if defined(_WIN32)
    const char* system[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",  // Latin UI
        "C:\\Windows\\Fonts\\tahoma.ttf",   // Arabic presentation forms
        "C:\\Windows\\Fonts\\arial.ttf",
        "C:\\Windows\\Fonts\\arialuni.ttf",
    };
#elif defined(__APPLE__)
    const char* system[] = {
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/Library/Fonts/Arial.ttf",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
    };
#else
    const char* system[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoNaskhArabic-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansArabic-Regular.ttf",
    };
#endif
    for (const char* p : system) candidates.push_back(p);
    int loaded = 0;
    for (const std::string& path : candidates) {
        if (loaded >= 4) break;
        if (!std::filesystem::exists(path, ec)) continue;
        std::string error;
        const int idx = LoadFontFile(path, &error);
        if (idx >= 0) {
            ++loaded;
            if (log) {
                *log += "font: " + fonts_[idx].familyName() + " (" + path +
                        ")\n";
            }
        } else if (log) {
            *log += "font skipped: " + path + ": " + error + "\n";
        }
    }
    return loaded;
}

// ---- Layout ----------------------------------------------------------
namespace {
// Advance of one shaped char in px; combining marks never advance
// the pen (their bearing positions them over the base letter).
float CharAdvancePx(const FontStack& fonts, const ShapedChar& sc,
                    float fontSize, int& fontIndex, uint16_t& gid) {
    fontIndex = -1;
    gid = 0;
    if (!sc.shaped) return 0;
    if (!fonts.Resolve(sc.shaped, sc.original, fontIndex, gid)) return 0;
    if (IsTransparentMark(sc.original)) return 0;
    const Font& font = fonts[fontIndex];
    return font.Advance(gid) / float(font.unitsPerEm()) * fontSize;
}
bool IsSpaceCp(Codepoint cp) { return cp == ' ' || cp == '\t' || cp == 0x00A0; }
} // namespace

float TextRenderer::LineHeightPx(float fontSize) const {
    const Font* primary = fonts.Primary();
    if (!primary) return fontSize * 1.25f;
    const float units = primary->ascent() - primary->descent() +
                        primary->lineGap();
    const float px = units / float(primary->unitsPerEm()) * fontSize;
    // Some fonts report huge line gaps (Nastaliq); clamp to sane UI.
    return std::clamp(px, fontSize * 1.1f, fontSize * 1.6f);
}

float TextRenderer::ShapedAdvancePx(const std::vector<ShapedChar>& visual,
                                    float fontSize) {
    float width = 0;
    int prevFont = -1;
    uint16_t prevGid = 0;
    for (const ShapedChar& sc : visual) {
        int fontIndex;
        uint16_t gid;
        width += CharAdvancePx(fonts, sc, fontSize, fontIndex, gid);
        if (fontIndex >= 0 && fontIndex == prevFont && prevGid && gid) {
            const Font& font = fonts[fontIndex];
            width += font.Kerning(prevGid, gid) /
                     float(font.unitsPerEm()) * fontSize;
        }
        if (fontIndex >= 0) { prevFont = fontIndex; prevGid = gid; }
    }
    return width;
}

float TextRenderer::MeasureWidth(std::string_view utf8, float fontSize) {
    if (!Ready() || fontSize <= 0) return 0;
    float best = 0;
    size_t start = 0;
    while (start <= utf8.size()) {
        const size_t eol = utf8.find('\n', start);
        const std::string_view line =
            utf8.substr(start, eol == std::string_view::npos
                                   ? std::string_view::npos
                                   : eol - start);
        best = std::max(best, ShapedAdvancePx(ShapeTextUtf8(line), fontSize));
        if (eol == std::string_view::npos) break;
        start = eol + 1;
    }
    return best;
}

std::string TextRenderer::FitText(std::string_view utf8, float maxWidth,
                                  float fontSize) {
    if (!Ready() || MeasureWidth(utf8, fontSize) <= maxWidth)
        return std::string(utf8);
    const std::vector<Codepoint> cps = DecodeUtf8(utf8);
    size_t keep = 0;
    for (size_t n = 1; n <= cps.size(); ++n) {
        std::string candidate =
            EncodeUtf8(std::vector<Codepoint>(cps.begin(), cps.begin() + n));
        AppendUtf8(candidate, 0x2026); // …
        if (MeasureWidth(candidate, fontSize) <= maxWidth) keep = n;
        else break;
    }
    std::string out =
        EncodeUtf8(std::vector<Codepoint>(cps.begin(), cps.begin() + keep));
    AppendUtf8(out, 0x2026);
    return out;
}

TextLayout TextRenderer::Layout(std::string_view utf8, const TextStyle& style,
                                float originX, float originY) {
    TextLayout out;
    if (!Ready() || style.fontSize <= 0) return out;
    const float fontSize = style.fontSize;
    const float lineHeight =
        style.lineHeight > 0 ? style.lineHeight : LineHeightPx(fontSize);
    const Font* primary = fonts.Primary();
    const float ascentPx =
        primary->ascent() / float(primary->unitsPerEm()) * fontSize;
    out.baseline = std::min(ascentPx, lineHeight * 0.85f);

    // Split into display lines: paragraphs on '\n', then greedy word
    // wrap (logical words; shaping happens per finished line, which
    // is safe because spaces break Arabic joins anyway).
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= utf8.size()) {
        const size_t eol = utf8.find('\n', start);
        std::string paragraph(utf8.substr(
            start, eol == std::string_view::npos ? std::string_view::npos
                                                 : eol - start));
        if (!paragraph.empty() && paragraph.back() == '\r')
            paragraph.pop_back();
        if (!style.wrap || style.maxWidth <= 0 ||
            MeasureWidth(paragraph, fontSize) <= style.maxWidth) {
            lines.push_back(paragraph);
        } else {
            const std::vector<Codepoint> cps = DecodeUtf8(paragraph);
            std::string line;
            size_t i = 0;
            while (i < cps.size()) {
                size_t j = i;
                while (j < cps.size() && !IsSpaceCp(cps[j])) ++j;
                const std::string word = EncodeUtf8(std::vector<Codepoint>(
                    cps.begin() + i, cps.begin() + j));
                const std::string candidate =
                    line.empty() ? word : line + " " + word;
                if (!line.empty() &&
                    MeasureWidth(candidate, fontSize) > style.maxWidth) {
                    lines.push_back(line);
                    line = word;
                } else {
                    line = candidate;
                }
                i = j;
                while (i < cps.size() && IsSpaceCp(cps[i])) ++i;
            }
            lines.push_back(line);
        }
        if (eol == std::string_view::npos) break;
        start = eol + 1;
    }

    for (size_t li = 0; li < lines.size(); ++li) {
        const std::vector<ShapedChar> visual =
            ShapeTextUtf8(lines[li], style.direction);
        const float lineWidth = ShapedAdvancePx(visual, fontSize) +
            style.letterSpacing *
                float(std::count_if(visual.begin(), visual.end(),
                                    [](const ShapedChar& s) { return s.shaped; }));
        out.width = std::max(out.width, lineWidth);
        float penX = originX;
        const float blockW = style.maxWidth > 0 ? style.maxWidth : lineWidth;
        if (style.align == engine::ui::TextAlign::Center)
            penX += std::max(0.0f, (blockW - lineWidth) * 0.5f);
        else if (style.align == engine::ui::TextAlign::Right)
            penX += std::max(0.0f, blockW - lineWidth);
        const float baselineY = originY + out.baseline + li * lineHeight;
        int prevFont = -1;
        uint16_t prevGid = 0;
        for (const ShapedChar& sc : visual) {
            if (!sc.shaped) continue;
            int fontIndex;
            uint16_t gid;
            const float advance =
                CharAdvancePx(fonts, sc, fontSize, fontIndex, gid);
            if (fontIndex < 0) continue;
            if (fontIndex == prevFont && prevGid && gid) {
                const Font& font = fonts[fontIndex];
                penX += font.Kerning(prevGid, gid) /
                        float(font.unitsPerEm()) * fontSize;
            }
            const GlyphAtlas::Entry* entry =
                atlas.Get(fonts[fontIndex], fontIndex, gid);
            if (entry && !entry->empty) {
                TextQuad quad;
                quad.x = penX + entry->offsetXEm * fontSize;
                quad.y = baselineY + entry->offsetYEm * fontSize;
                quad.w = entry->w / float(atlas.emPx()) * fontSize;
                quad.h = entry->h / float(atlas.emPx()) * fontSize;
                quad.u0 = entry->x / float(atlas.width());
                quad.v0 = entry->y / float(atlas.height());
                quad.u1 = (entry->x + entry->w) / float(atlas.width());
                quad.v1 = (entry->y + entry->h) / float(atlas.height());
                quad.codepoint = sc.shaped;
                quad.glyph = gid;
                quad.fontIndex = fontIndex;
                out.quads.push_back(quad);
            }
            penX += advance + style.letterSpacing;
            prevFont = fontIndex;
            prevGid = gid;
        }
    }
    out.lineCount = int(lines.size());
    out.height = lineHeight * float(lines.size());
    return out;
}

void TextRenderer::PrebakeCommon() {
    std::vector<Codepoint> cps;
    for (Codepoint cp = 0x20; cp < 0x7F; ++cp) cps.push_back(cp);
    for (Codepoint cp = 0xA0; cp < 0x100; ++cp) cps.push_back(cp);
    cps.push_back(0x2026);
    // Arabic letters + every presentation form the shaper can emit.
    for (Codepoint cp = 0x0620; cp <= 0x064A; ++cp) {
        cps.push_back(cp);
        PresentationForms forms;
        if (GetPresentationForms(cp, forms)) {
            for (Codepoint f : {forms.isolated, forms.final, forms.initial,
                                forms.medial})
                if (f) cps.push_back(f);
        }
    }
    for (Codepoint cp : {0x0679u, 0x0688u, 0x0691u, 0x06BEu, 0x06C1u,
                         0x06CCu, 0x06D2u, 0x067Eu, 0x0686u, 0x0698u,
                         0x06AFu, 0x06A9u, 0x06BAu}) {
        cps.push_back(cp);
        PresentationForms forms;
        if (GetPresentationForms(cp, forms)) {
            for (Codepoint f : {forms.isolated, forms.final, forms.initial,
                                forms.medial})
                if (f) cps.push_back(f);
        }
    }
    for (Codepoint cp = 0xFEF5; cp <= 0xFEFC; ++cp) cps.push_back(cp);
    // Bake only the font the resolver would actually pick per
    // codepoint, not every font's copy of the same glyph.
    for (Codepoint cp : cps) {
        int fontIndex;
        uint16_t gid;
        if (fonts.Resolve(cp, cp, fontIndex, gid) && gid)
            atlas.Get(fonts[fontIndex], fontIndex, gid);
    }
}

GrayBitmap RenderTextGray(TextRenderer& renderer, std::string_view utf8,
                          float fontSize, int padPx) {
    GrayBitmap out;
    TextStyle style;
    style.fontSize = fontSize;
    const TextLayout layout = renderer.Layout(utf8, style, float(padPx),
                                              float(padPx));
    out.w = int(std::ceil(layout.width)) + padPx * 2;
    out.h = int(std::ceil(layout.height)) + padPx * 2;
    if (out.w <= 0 || out.h <= 0) return out;
    out.pixels.assign(size_t(out.w) * out.h, 0);
    const GlyphAtlas& atlas = renderer.atlas;
    // Smoothing matched to scale: one output pixel of distance.
    const float smoothing =
        std::clamp(0.5f * atlas.emPx() / std::max(1.0f, fontSize) /
                       float(atlas.spreadPx()) * 0.5f,
                   0.02f, 0.25f);
    for (const TextQuad& q : layout.quads) {
        const int x0 = int(std::floor(q.x)), x1 = int(std::ceil(q.x + q.w));
        const int y0 = int(std::floor(q.y)), y1 = int(std::ceil(q.y + q.h));
        for (int y = std::max(0, y0); y < std::min(out.h, y1); ++y) {
            for (int x = std::max(0, x0); x < std::min(out.w, x1); ++x) {
                const float u = q.u0 + (x + 0.5f - q.x) / q.w * (q.u1 - q.u0);
                const float v = q.v0 + (y + 0.5f - q.y) / q.h * (q.v1 - q.v0);
                const int tx = std::clamp(int(u * atlas.width()), 0,
                                          atlas.width() - 1);
                const int ty = std::clamp(int(v * atlas.height()), 0,
                                          atlas.height() - 1);
                const float alpha = SdfAlpha(
                    atlas.pixels()[size_t(ty) * atlas.width() + tx], smoothing);
                uint8_t& dst = out.pixels[size_t(y) * out.w + x];
                dst = std::max(dst, uint8_t(alpha * 255.0f + 0.5f));
            }
        }
    }
    return out;
}

} // namespace ne::font
