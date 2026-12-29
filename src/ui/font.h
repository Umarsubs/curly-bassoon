// font.h - real text rendering: own TrueType parser + rasterizer,
// signed-distance-field glyph atlas, text layout, and Arabic-script
// shaping (presentation forms + joining) so Urdu/Arabic render as
// connected script instead of disconnected letters or '?'.
//
// Pipeline (all own code, stb_truetype-style, no third-party deps):
//   TTF bytes -> Font (cmap/glyf/hmtx/kern, simple+composite glyphs,
//   quadratic outlines) -> flattened polygons -> SDF bitmap per glyph
//   -> packed into one R8 GlyphAtlas -> TextRenderer::Layout emits
//   textured quads (uv into the atlas) that the UI/HUD draw with the
//   SDF pixel shader (render/shaders.h uiSdfHlsl): coverage =
//   smoothstep(0.5-w, 0.5+w, dist), w = fwidth(dist). One atlas bake
//   at ~48px/em therefore stays crisp from HUD-small to lobby-title
//   sizes, and outline/glow are a threshold shift away.
//
// Shaping scope (honest basics, not HarfBuzz): joining-type analysis
// (dual/right/non-joining, transparent vowel marks, ZWJ/ZWNJ,
// tatweel), isolated/final/initial/medial presentation-form
// substitution for the Arabic block + Urdu letters (ٹ ڈ ڑ ھ ہ ی ے پ چ
// ژ گ ک ں ...), lam-alef ligatures, and simplified bidi run
// reordering (strong LTR/RTL runs, embedded numbers, bracket
// mirroring). That covers the lobby/HUD string tables. It does NOT
// do GSUB/GPOS: a font must carry the presentation-form codepoints
// in its cmap (DejaVu, Noto Naskh Arabic, Tahoma, Segoe UI do; Noto
// Nastaliq Urdu does not - its glyphs then fall back to the base
// codepoints, readable but disconnected). Per glyph the resolver
// tries shaped form in every font of the stack, then the original
// codepoint in every font, then .notdef - so a Latin primary plus an
// Arabic fallback font is the intended setup (LoadSystemFonts).
//
// CFF-flavoured OpenType ('OTTO', .otf) and WOFF are rejected with a
// clear error; glyf TrueType (incl. .ttc collections) is supported.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ui.h" // Rect / Color / TextAlign

namespace ne::font {

using Codepoint = uint32_t;
inline constexpr Codepoint kReplacement = 0xFFFD;

// ---- UTF-8 -----------------------------------------------------------
// Invalid sequences decode to U+FFFD (one per bad byte), never crash.
std::vector<Codepoint> DecodeUtf8(std::string_view s);
void AppendUtf8(std::string& out, Codepoint cp);
std::string EncodeUtf8(const std::vector<Codepoint>& cps);

// ---- Arabic shaping --------------------------------------------------
enum class JoiningType : uint8_t {
    NonJoining,   // hamza, digits, punctuation: breaks the join
    RightJoining, // alef/dal/reh/waw...: joins to previous, not next
    DualJoining,  // beh/seen/meem...: joins both sides
    JoinCausing,  // ZWJ, tatweel (kashida)
    Transparent,  // vowel marks: joining looks through them
};
JoiningType GetJoiningType(Codepoint cp);
bool IsArabicScript(Codepoint cp);   // Arabic blocks + presentation forms
bool IsRtlStrong(Codepoint cp);      // Arabic/Hebrew letters
bool IsTransparentMark(Codepoint cp);

enum class JoiningForm : uint8_t { None, Isolated, Final, Initial, Medial };
struct PresentationForms {
    Codepoint isolated = 0, final = 0, initial = 0, medial = 0;
};
// False when the letter has no presentation forms (caller keeps cp).
bool GetPresentationForms(Codepoint cp, PresentationForms& out);

struct ShapedChar {
    Codepoint shaped = 0;   // codepoint to look up in the font (0 = skip)
    Codepoint original = 0; // logical codepoint (fallback lookup)
    int cluster = 0;        // index into the logical input
    JoiningForm form = JoiningForm::None;
    bool rtl = false;
};

enum class BaseDirection : uint8_t { Auto, Ltr, Rtl };

// Joining + presentation forms, output still in LOGICAL order.
// ZWJ/ZWNJ are consumed (shaped == 0). Lam-alef merges into one
// ShapedChar whose cluster spans both input codepoints.
std::vector<ShapedChar> ShapeArabic(const std::vector<Codepoint>& logical);
// Simplified bidi: reorder shaped chars into VISUAL order (the order
// they are drawn left-to-right). See header note for scope.
std::vector<ShapedChar> ToVisualOrder(std::vector<ShapedChar> shaped,
                                      BaseDirection base = BaseDirection::Auto);
// Decode + shape + visual order: ready to lay out left-to-right.
std::vector<ShapedChar> ShapeTextUtf8(std::string_view utf8,
                                      BaseDirection base = BaseDirection::Auto);
// Visual-order shaped codepoints re-encoded (tests/debug/logging).
std::string ShapeToVisualUtf8(std::string_view utf8,
                              BaseDirection base = BaseDirection::Auto);

// ---- TrueType font ---------------------------------------------------
struct OutlinePoint {
    float x = 0, y = 0; // font units, y up
    bool onCurve = true;
};
using Contour = std::vector<OutlinePoint>;
struct Point {
    float x = 0, y = 0;
};

class Font {
public:
    bool LoadFromMemory(std::vector<uint8_t> bytes,
                        std::string* error = nullptr, int ttcIndex = 0);
    bool LoadFromFile(const std::string& path, std::string* error = nullptr,
                      int ttcIndex = 0);
    bool valid() const { return valid_; }
    const std::string& familyName() const { return family_; }
    const std::string& sourcePath() const { return path_; }
    int unitsPerEm() const { return unitsPerEm_; }
    int numGlyphs() const { return numGlyphs_; }
    // Font units; descent is negative. lineHeight = asc-desc+gap.
    float ascent() const { return ascent_; }
    float descent() const { return descent_; }
    float lineGap() const { return lineGap_; }
    float capHeight() const { return capHeight_; } // 0 when unknown

    uint16_t GlyphId(Codepoint cp) const; // 0 = .notdef / missing
    bool HasGlyph(Codepoint cp) const { return GlyphId(cp) != 0; }
    float Advance(uint16_t gid) const;    // font units
    float LeftSideBearing(uint16_t gid) const;
    float Kerning(uint16_t left, uint16_t right) const; // font units, kern table
    struct BBox { float xMin = 0, yMin = 0, xMax = 0, yMax = 0; bool empty = true; };
    BBox GlyphBBox(uint16_t gid) const;
    // Raw contours (on/off-curve points, y up, font units).
    bool GetOutline(uint16_t gid, std::vector<Contour>& out) const;
    // Flattened polygons (quadratic curves subdivided to tolerance).
    bool GetPolygons(uint16_t gid, float toleranceUnits,
                     std::vector<std::vector<Point>>& out) const;

private:
    struct Table { uint32_t offset = 0, length = 0; };
    const uint8_t* TableData(const char* tag, uint32_t* length = nullptr) const;
    uint32_t GlyphOffset(uint16_t gid) const; // 0 when empty/invalid
    bool AppendOutline(uint16_t gid, float m00, float m01, float m10,
                       float m11, float dx, float dy, int depth,
                       std::vector<Contour>& out) const;

    std::vector<uint8_t> data_;
    std::unordered_map<uint32_t, Table> tables_;
    std::string family_, path_;
    bool valid_ = false;
    int unitsPerEm_ = 1000;
    int numGlyphs_ = 0;
    float ascent_ = 0, descent_ = 0, lineGap_ = 0, capHeight_ = 0;
    int indexToLocFormat_ = 0;
    int numHMetrics_ = 0;
    uint32_t cmapOffset_ = 0; // chosen subtable, absolute in data_
    int cmapFormat_ = -1;
    std::unordered_map<uint32_t, int16_t> kern_; // (left<<16)|right
};

// ---- Rasterizer ------------------------------------------------------
// Bitmap in pixel space, y down. offsetX/offsetY = position of the
// bitmap's top-left relative to the pen origin on the baseline
// (offsetY negative above the baseline). advancePx at the same size.
struct GlyphBitmap {
    int w = 0, h = 0;
    int offsetX = 0, offsetY = 0;
    float advancePx = 0;
    std::vector<uint8_t> pixels; // row-major, w*h
    bool empty() const { return w <= 0 || h <= 0; }
};
// Anti-aliased coverage (nonzero winding, analytic x, supersampled y).
GlyphBitmap RasterizeCoverage(const Font& font, uint16_t gid, float emPx,
                              int padPx = 1);
// Signed distance field: 128 ~= on the edge, 255 = spreadPx or more
// inside, 0 = spreadPx or more outside. value = 0.5 + dist/(2*spread).
GlyphBitmap RasterizeSdf(const Font& font, uint16_t gid, float emPx,
                         int spreadPx);
inline constexpr float kSdfEdge = 0.5f;
// CPU twin of the shader curve (software rendering / tests).
float SdfAlpha(uint8_t sdfValue, float smoothing = 0.08f);

// ---- Glyph atlas -----------------------------------------------------
// One R8 SDF texture, shelf-packed, glyphs rasterized on demand.
// Grows (doubling, up to 4096) when full; version() bumps whenever
// pixels change so the renderer knows to re-upload. Entries store
// offsets in em fractions, so layout scales to any font size.
class GlyphAtlas {
public:
    explicit GlyphAtlas(int width = 1024, int height = 1024, int emPx = 48,
                        int spreadPx = 6);
    struct Entry {
        int x = 0, y = 0, w = 0, h = 0;       // texel rect in the atlas
        float offsetXEm = 0, offsetYEm = 0;   // top-left rel. pen/baseline
        float advanceEm = 0;
        bool empty = true;                    // e.g. space: advance only
    };
    // fontIndex must stably identify `font` for the atlas lifetime
    // (FontStack indices do). Null only if the glyph cannot fit even
    // after growing/clearing (absurdly large glyph).
    const Entry* Get(const Font& font, int fontIndex, uint16_t gid);
    void Prebake(const Font& font, int fontIndex,
                 const std::vector<Codepoint>& cps);
    void Clear();
    const std::vector<uint8_t>& pixels() const { return pixels_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int emPx() const { return emPx_; }
    int spreadPx() const { return spreadPx_; }
    uint64_t version() const { return version_; }
    size_t glyphCount() const { return cache_.size(); }

private:
    bool Pack(int w, int h, int& outX, int& outY);
    bool Grow();
    int width_, height_, emPx_, spreadPx_;
    std::vector<uint8_t> pixels_;
    int cursorX_ = 1, cursorY_ = 1, rowH_ = 0;
    uint64_t version_ = 1;
    std::unordered_map<uint64_t, Entry> cache_; // (fontIndex<<32)|gid
};

// ---- Font stack (fallback chain) -------------------------------------
class FontStack {
public:
    // Takes ownership; returns index or -1 (font invalid).
    int AddFont(Font font);
    int LoadFontFile(const std::string& path, std::string* error = nullptr);
    // Best-effort platform fonts: a Latin UI font plus an Arabic-
    // capable fallback, plus any .ttf dropped in ./fonts. Returns
    // how many loaded. Search order is documented in font.cpp.
    int LoadSystemFonts(std::string* log = nullptr);
    bool empty() const { return fonts_.empty(); }
    size_t size() const { return fonts_.size(); }
    const Font& operator[](size_t i) const { return fonts_[i]; }
    // Shaped form in any font, else original in any font, else
    // .notdef of the first font. False only when the stack is empty.
    bool Resolve(Codepoint shaped, Codepoint original, int& fontIndex,
                 uint16_t& gid) const;
    const Font* Primary() const { return fonts_.empty() ? nullptr : &fonts_[0]; }

private:
    std::vector<Font> fonts_;
};

// ---- Layout ----------------------------------------------------------
struct TextStyle {
    float fontSize = 18.0f;      // px (em size)
    float letterSpacing = 0.0f;  // extra px per glyph (breaks Arabic
                                 // joins visually - leave 0 for ur/ar)
    float lineHeight = 0.0f;     // px; 0 = font metrics * fontSize
    float maxWidth = 0.0f;       // px; 0 = no wrap
    bool wrap = true;
    engine::ui::TextAlign align = engine::ui::TextAlign::Left;
    BaseDirection direction = BaseDirection::Auto;
};
struct TextQuad {
    float x = 0, y = 0, w = 0, h = 0;         // px, top-left origin
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;     // atlas uv
    Codepoint codepoint = 0;                  // shaped cp drawn
    uint16_t glyph = 0;
    int fontIndex = -1;
};
struct TextLayout {
    std::vector<TextQuad> quads;
    float width = 0, height = 0;  // px block size
    float baseline = 0;           // first baseline, rel. block top
    int lineCount = 0;
};

class TextRenderer {
public:
    FontStack fonts;
    GlyphAtlas atlas;
    TextRenderer() = default;
    explicit TextRenderer(int atlasEmPx) : atlas(1024, 1024, atlasEmPx) {}

    bool Ready() const { return !fonts.empty(); }
    // Lay out UTF-8 (logical order) with origin at the block's
    // top-left. Word wrap at spaces when style.maxWidth > 0.
    TextLayout Layout(std::string_view utf8, const TextStyle& style,
                      float originX = 0, float originY = 0);
    // Single-line advance width in px (shaping + kerning included).
    float MeasureWidth(std::string_view utf8, float fontSize);
    float LineHeightPx(float fontSize) const;
    // Truncate with U+2026 so the result fits maxWidth (HUD names).
    std::string FitText(std::string_view utf8, float maxWidth, float fontSize);
    // Bake ASCII + Latin-1 + Arabic presentation forms up front so
    // the first lobby frame does not hitch on rasterization.
    void PrebakeCommon();

private:
    float ShapedAdvancePx(const std::vector<ShapedChar>& visual, float fontSize);
};

// Software-render one line/block to a grayscale coverage bitmap using
// the SDF atlas (tests, thumbnails, debug dumps). 255 = ink.
struct GrayBitmap {
    int w = 0, h = 0;
    std::vector<uint8_t> pixels;
};
GrayBitmap RenderTextGray(TextRenderer& renderer, std::string_view utf8,
                          float fontSize, int padPx = 2);

} // namespace ne::font
