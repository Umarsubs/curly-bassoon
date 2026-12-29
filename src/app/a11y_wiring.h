// a11y_wiring.h - host glue between localization/accessibility
// (core/localization.h, app/accessibility.h) and the running apps
// (lobby_app / map_app). Portable/header-only: everything here is
// testable headless, the Win32 halves only translate the plain
// specs below into platform::Input bindings / post constants.
//
// What lives here:
//   * A11yHost: settings + localizer + remap + subtitle queue,
//     Config load/store, accessibility-screen row cycling.
//   * LocalizeLobbyTree: apply the language to the lobby's retained
//     UI tree (node-id + exact-English-text mapping, dynamic counts
//     preserved, RTL anchor mirroring toggled idempotently). The
//     lobby rebuilds its tree in English; the host re-localizes
//     after every buildUi(), before layout.
//   * FoldForBitmapFont: the UI/HUD rasteriser is a 5x7 ASCII font,
//     so localized text is folded for display (Spanish accents ->
//     base letters, punctuation normalised, scripts the font cannot
//     draw -> '?' per codepoint, never blank). The strings in the
//     tree / subtitle queue stay full UTF-8 for a shaping renderer.
//   * Remap translation: key codes ("W", "Pad:RT", "Pad:LY+") ->
//     BindingSpec ordinals mirroring platform/input.h enums, and
//     capture-from-snapshot (pressed keys/pad buttons, trigger and
//     stick crossings) for the remap screen.
//   * ColorblindCorrectionMatrix: daltonize as a linear matrix for
//     the post pass (accessibility.h CorrectColorblind, linearised),
//     plus palette/correction helpers for HUD quads drawn after post.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "accessibility.h"

namespace ne::app {

namespace a11y = ne::accessibility;
using loc::Language;
using loc::Localizer;
using loc::StringId;

// =====================================================================
// Bitmap-font folding
// =====================================================================
// Decode UTF-8, fold Latin accents to their base letter, normalise
// punctuation the font has, and emit one '?' per codepoint it cannot
// draw (Arabic/Urdu script until a shaping text renderer lands).
// ASCII passes through unchanged, so English rendering is identical.
inline std::string FoldForBitmapFont(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const auto c = uint8_t(s[i]);
        if (c < 0x80) {
            out += char(c);
            ++i;
            continue;
        }
        uint32_t cp = 0;
        size_t len = 0;
        if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) |
                 (uint8_t(s[i + 2]) & 0x3F);
            len = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((uint8_t(s[i + 1]) & 0x3F) << 12) |
                 ((uint8_t(s[i + 2]) & 0x3F) << 6) |
                 (uint8_t(s[i + 3]) & 0x3F);
            len = 4;
        } else { // invalid byte: one placeholder, resync next byte
            out += '?';
            ++i;
            continue;
        }
        i += len;
        // Latin-1 letters -> base letter, case preserved.
        const bool lower = cp >= 0xE0 && cp <= 0xFE && cp != 0xF7;
        auto emit = [&](const char* upper) {
            for (const char* p = upper; *p; ++p)
                out += lower ? char(*p - 'A' + 'a') : *p;
        };
        if ((cp >= 0xC0 && cp <= 0xC5) || (cp >= 0xE0 && cp <= 0xE5))
            emit("A");
        else if (cp == 0xC6 || cp == 0xE6) emit("AE");
        else if (cp == 0xC7 || cp == 0xE7) emit("C");
        else if ((cp >= 0xC8 && cp <= 0xCB) || (cp >= 0xE8 && cp <= 0xEB))
            emit("E");
        else if ((cp >= 0xCC && cp <= 0xCF) || (cp >= 0xEC && cp <= 0xEF))
            emit("I");
        else if (cp == 0xD0 || cp == 0xF0) emit("D");
        else if (cp == 0xD1 || cp == 0xF1) emit("N"); // n-tilde
        else if ((cp >= 0xD2 && cp <= 0xD6) || cp == 0xD8 ||
                 (cp >= 0xF2 && cp <= 0xF6) || cp == 0xF8)
            emit("O");
        else if ((cp >= 0xD9 && cp <= 0xDC) || (cp >= 0xF9 && cp <= 0xFC))
            emit("U");
        else if (cp == 0xDD || cp == 0xFD || cp == 0xFF) emit("Y");
        else if (cp == 0xDE || cp == 0xFE) emit("TH");
        else if (cp == 0xDF) out += "ss";
        else if (cp == 0xA1) out += '!'; // inverted bang
        else if (cp == 0xBF) out += '?'; // inverted question
        else if (cp == 0xB7 || cp == 0x2022) out += '-'; // middle dot
        else if (cp == 0x2013 || cp == 0x2014) out += '-'; // dashes
        else if (cp == 0x2018 || cp == 0x2019) out += '\'';
        else if (cp == 0x201C || cp == 0x201D) out += '"';
        else if (cp == 0x2026) out += "...";
        else if (cp == 0x0152 || cp == 0x0153) out += "OE";
        else if (cp == 0x20AC) out += 'E'; // euro, roughly
        else out += '?';
    }
    return out;
}

// =====================================================================
// Colorblind post matrix (daltonize, linearised)
// =====================================================================
// accessibility::CorrectColorblind is out = c + E*(c - S*c) with S
// the simulation matrix and E the error-redistribution coefficients,
// i.e. out = (I + E - E*S) * c before clamping. That matrix goes to
// the post pass (after tonemap, before gamma); strength blends in
// the shader. Off mode / zero strength = identity, a true no-op.
inline a11y::Mat3 ColorblindCorrectionMatrix(a11y::ColorblindMode mode) {
    if (mode == a11y::ColorblindMode::Off)
        return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    const a11y::Mat3 s = a11y::ColorblindMatrix(mode);
    const float e[3][3] = {{0.0f, 0.7f, 0.7f},
                           {0.7f, 1.0f, 0.0f},
                           {0.7f, 0.0f, 1.0f}};
    a11y::Mat3 out{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            float es = 0.0f;
            for (int k = 0; k < 3; ++k) es += e[i][k] * s.m[k][j];
            out.m[i][j] = (i == j ? 1.0f : 0.0f) + e[i][j] - es;
        }
    return out;
}

// Rows for the post cbuffer: xyz = matrix row, w unused (strength
// travels separately). Identity when the mode is off.
struct PostColorblind {
    float rows[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    float strength = 0.0f;
};
inline PostColorblind MakePostColorblind(
    const a11y::AccessibilitySettings& s) {
    PostColorblind out;
    if (s.colorblind == a11y::ColorblindMode::Off ||
        s.colorblindStrength <= 0.0f)
        return out;
    const a11y::Mat3 m = ColorblindCorrectionMatrix(s.colorblind);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) out.rows[i][j] = m.m[i][j];
    out.strength = Clamp(s.colorblindStrength, 0.0f, 1.0f);
    return out;
}
// CPU twin of the post shader step (tests + UI quad correction).
inline engine::ui::Color ApplyPostColorblind(
    const PostColorblind& p, engine::ui::Color c) {
    if (p.strength <= 0.0f) return c;
    const float in[3] = {c.r, c.g, c.b};
    float rgb[3];
    for (int i = 0; i < 3; ++i)
        rgb[i] = Clamp(p.rows[i][0] * in[0] + p.rows[i][1] * in[1] +
                           p.rows[i][2] * in[2],
                       0.0f, 1.0f);
    return {Lerp(c.r, rgb[0], p.strength),
            Lerp(c.g, rgb[1], p.strength),
            Lerp(c.b, rgb[2], p.strength), c.a};
}

// =====================================================================
// Remap code -> platform binding spec
// =====================================================================
// Ordinals mirror platform/input.h (Key / PadButton / axis index);
// lobby_app static_asserts the mirror under _WIN32. Keeping the
// translation portable lets tests verify every default + remapped
// code lands on the right device control.
enum class BindingKind : uint8_t { None, Key, PadButton, PadAxis };
struct BindingSpec {
    BindingKind kind = BindingKind::None;
    int code = 0;      // Key ordinal / PadButton ordinal / axis 0..5
    float sign = 1.0f; // axis direction (keys/buttons: +1)
    bool valid() const { return kind != BindingKind::None; }
};
// platform::Key ordinals: A..Z, Num0..9, then named keys, mouse.
inline constexpr int kSpecKeyCount = 73; // == int(platform::Key::Count)
inline constexpr int kSpecPadButtonCount = 14;

inline bool KeyCodeToSpec(const std::string& code, BindingSpec& out) {
    out = BindingSpec{};
    if (code.empty()) return false;
    if (code.size() == 1 && code[0] >= 'A' && code[0] <= 'Z') {
        out = {BindingKind::Key, 1 + (code[0] - 'A'), 1.0f};
        return true;
    }
    if (code.rfind("Pad:", 0) == 0) {
        const std::string pad = code.substr(4);
        static const char* kButtons[kSpecPadButtonCount] = {
            "A", "B", "X", "Y", "LB", "RB", "Back", "Start",
            "LStick", "RStick", "DUp", "DDown", "DLeft", "DRight"};
        for (int i = 0; i < kSpecPadButtonCount; ++i)
            if (pad == kButtons[i]) {
                out = {BindingKind::PadButton, i, 1.0f};
                return true;
            }
        // Triggers and stick directions are axes in input.h:
        // 0 LX, 1 LY, 2 RX, 3 RY, 4 LT, 5 RT.
        struct AxisCode { const char* name; int axis; float sign; };
        static const AxisCode kAxes[] = {
            {"LT", 4, 1.0f}, {"RT", 5, 1.0f},
            {"LX+", 0, 1.0f}, {"LX-", 0, -1.0f},
            {"LY+", 1, 1.0f}, {"LY-", 1, -1.0f},
            {"RX+", 2, 1.0f}, {"RX-", 2, -1.0f},
            {"RY+", 3, 1.0f}, {"RY-", 3, -1.0f}};
        for (const AxisCode& a : kAxes)
            if (pad == a.name) {
                out = {BindingKind::PadAxis, a.axis, a.sign};
                return true;
            }
        return false;
    }
    struct KeyCode { const char* name; int ordinal; };
    // Ordinals follow platform::Key declaration order exactly.
    static const KeyCode kKeys[] = {
        {"Num0", 27}, {"Num1", 28}, {"Num2", 29}, {"Num3", 30},
        {"Num4", 31}, {"Num5", 32}, {"Num6", 33}, {"Num7", 34},
        {"Num8", 35}, {"Num9", 36}, {"Escape", 37}, {"Tab", 38},
        {"CapsLock", 39}, {"Shift", 40}, {"Ctrl", 41}, {"Alt", 42},
        {"Space", 43}, {"Enter", 44}, {"Backspace", 45},
        {"Left", 46}, {"Right", 47}, {"Up", 48}, {"Down", 49},
        {"Home", 50}, {"End", 51}, {"PageUp", 52}, {"PageDown", 53},
        {"Insert", 54}, {"Delete", 55},
        {"F1", 56}, {"F2", 57}, {"F3", 58}, {"F4", 59}, {"F5", 60},
        {"F6", 61}, {"F7", 62}, {"F8", 63}, {"F9", 64}, {"F10", 65},
        {"F11", 66}, {"F12", 67},
        {"MouseLeft", 68}, {"MouseRight", 69}, {"MouseMiddle", 70},
        {"Mouse4", 71}, {"Mouse5", 72}};
    // Ordinals count Unknown=0, A=1..Z=26, so Num0=27, Count=73.
    for (const KeyCode& k : kKeys)
        if (code == k.name) {
            out = {BindingKind::Key, k.ordinal, 1.0f};
            return true;
        }
    return false;
}
// Inverse: spec -> code text (capture display / round-trip tests).
inline std::string SpecToKeyCode(const BindingSpec& spec) {
    switch (spec.kind) {
        case BindingKind::Key: {
            if (spec.code >= 1 && spec.code <= 26)
                return std::string(1, char('A' + spec.code - 1));
            static const char* kNames[] = {
                "Num0", "Num1", "Num2", "Num3", "Num4", "Num5", "Num6",
                "Num7", "Num8", "Num9", "Escape", "Tab", "CapsLock",
                "Shift", "Ctrl", "Alt", "Space", "Enter", "Backspace",
                "Left", "Right", "Up", "Down", "Home", "End", "PageUp",
                "PageDown", "Insert", "Delete", "F1", "F2", "F3", "F4",
                "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
                "MouseLeft", "MouseRight", "MouseMiddle", "Mouse4",
                "Mouse5"};
            const int i = spec.code - 27;
            if (i >= 0 && i < int(sizeof(kNames) / sizeof(kNames[0])))
                return kNames[i];
            return "";
        }
        case BindingKind::PadButton: {
            static const char* kButtons[kSpecPadButtonCount] = {
                "A", "B", "X", "Y", "LB", "RB", "Back", "Start",
                "LStick", "RStick", "DUp", "DDown", "DLeft", "DRight"};
            if (spec.code >= 0 && spec.code < kSpecPadButtonCount)
                return std::string("Pad:") + kButtons[spec.code];
            return "";
        }
        case BindingKind::PadAxis: {
            static const char* kAxes[6] = {"LX", "LY", "RX",
                                           "RY", "LT", "RT"};
            if (spec.code < 0 || spec.code > 5) return "";
            std::string out = std::string("Pad:") + kAxes[spec.code];
            if (spec.code < 4) out += spec.sign < 0.0f ? '-' : '+';
            return out;
        }
        default: return "";
    }
}

// Every (action, spec) pair a RemapState implies, primary then
// secondary. The host clears each action and binds these, so an
// unbound slot really unbinds and a swap/steal lands exactly.
inline std::vector<std::pair<std::string, BindingSpec>> RemapSpecs(
    const a11y::RemapState& remap) {
    std::vector<std::pair<std::string, BindingSpec>> out;
    for (const auto& b : remap.bindings)
        for (const std::string& code : {b.primary, b.secondary}) {
            BindingSpec spec;
            if (KeyCodeToSpec(code, spec)) out.emplace_back(b.action, spec);
        }
    return out;
}

// One frame of raw device state for remap capture. The host fills
// pressed edges (keys incl. mouse, pad buttons) and axis values +
// last frame's, so triggers/sticks capture on the crossing frame
// only, not every frame they are held.
struct CaptureSnapshot {
    std::array<bool, kSpecKeyCount> keyPressed{};
    std::array<bool, kSpecPadButtonCount> padPressed{};
    float axes[6] = {};     // LX LY RX RY LT RT
    float prevAxes[6] = {};
};
inline std::string CaptureCodeFromSnapshot(const CaptureSnapshot& s) {
    // Escape first: it is the cancel gesture (RemapState decides).
    BindingSpec esc;
    if (KeyCodeToSpec("Escape", esc) && s.keyPressed[size_t(esc.code)])
        return "Escape";
    for (int i = 1; i < kSpecKeyCount; ++i)
        if (s.keyPressed[size_t(i)]) {
            const std::string code =
                SpecToKeyCode({BindingKind::Key, i, 1.0f});
            if (!code.empty()) return code;
        }
    for (int i = 0; i < kSpecPadButtonCount; ++i)
        if (s.padPressed[size_t(i)])
            return SpecToKeyCode({BindingKind::PadButton, i, 1.0f});
    for (int axis = 4; axis <= 5; ++axis) // triggers
        if (s.axes[axis] > 0.5f && s.prevAxes[axis] <= 0.5f)
            return SpecToKeyCode({BindingKind::PadAxis, axis, 1.0f});
    // Sticks: strongest fresh deflection past the capture gate.
    std::string best;
    float bestMag = 0.7f;
    for (int axis = 0; axis < 4; ++axis) {
        const float v = s.axes[axis], prev = s.prevAxes[axis];
        if (std::fabs(v) > bestMag && std::fabs(prev) <= 0.7f) {
            bestMag = std::fabs(v);
            best = SpecToKeyCode(
                {BindingKind::PadAxis, axis, v < 0.0f ? -1.0f : 1.0f});
        }
    }
    return best;
}

// =====================================================================
// Lobby tree localization
// =====================================================================
namespace detail {
// First run of digits in the text (counts survive localization).
inline std::string FirstNumber(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && !std::isdigit(uint8_t(s[i]))) ++i;
    size_t j = i;
    while (j < s.size() && std::isdigit(uint8_t(s[j]))) ++j;
    return s.substr(i, j - i);
}
inline bool HasSuffix(const std::string& s, const char* suffix) {
    const size_t n = std::string(suffix).size();
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}
// Node-id mapping. Returns false when the id has no localized form
// (exact-text mapping below may still apply).
inline bool LocalizeNodeById(engine::ui::Node& node,
                             const Localizer& loc) {
    const std::string& id = node.id;
    auto set = [&](StringId sid) { node.text = loc.Get(sid); return true; };
    // Dynamic-count menu rows: rebuild from the localized label +
    // the count already in the text, so re-applying (language
    // switch on a cached tree) keeps the numbers.
    if (id == "play") {
        // "PLAY" or "SEARCHING 0:03" while matchmaking.
        const size_t colon = node.text.find(':');
        if (colon != std::string::npos && colon > 0 &&
            std::isdigit(uint8_t(node.text[colon - 1]))) {
            size_t begin = colon;
            while (begin > 0 &&
                   (std::isdigit(uint8_t(node.text[begin - 1])) ||
                    node.text[begin - 1] == ':'))
                --begin;
            node.text = loc.Get(StringId::Searching) + " " +
                        node.text.substr(begin);
            return true;
        }
        return set(StringId::Play);
    }
    if (id == "inventory" || id == "missions" || id == "servers" ||
        id == "theater") {
        const StringId sid = id == "inventory" ? StringId::Inventory
                             : id == "missions" ? StringId::Missions
                             : id == "servers" ? StringId::ServerBrowser
                                               : StringId::Theater;
        const std::string n = FirstNumber(node.text);
        node.text = loc.Get(sid);
        if (!n.empty() && n != "0")
            node.text += " (" + n + (id == "servers" ? " LAN)" : ")");
        return true;
    }
    if (id == "season_pass") {
        const std::string n = FirstNumber(node.text);
        node.text = loc.Get(StringId::SeasonPass);
        if (!n.empty()) node.text += "  " + loc.Format(StringId::Level, n);
        return true;
    }
    if (id == "party") {
        // "Party 1/4": keep the fraction.
        std::string frac;
        const size_t slash = node.text.find('/');
        if (slash != std::string::npos) {
            size_t begin = slash;
            while (begin > 0 &&
                   std::isdigit(uint8_t(node.text[begin - 1])))
                --begin;
            size_t end = slash + 1;
            while (end < node.text.size() &&
                   std::isdigit(uint8_t(node.text[end])))
                ++end;
            frac = node.text.substr(begin, end - begin);
        }
        node.text = loc.Get(StringId::Party);
        if (!frac.empty()) node.text += " " + frac;
        return true;
    }
    if (id == "ranked_menu") {
        // "Ranked  Bronze": league label after the double space.
        std::string league;
        const size_t gap = node.text.find("  ");
        if (gap != std::string::npos) league = node.text.substr(gap + 2);
        node.text = loc.Get(StringId::Ranked);
        if (!league.empty()) node.text += "  " + league;
        return true;
    }
    if (id == "player_name") {
        // "PLAYER   Lv. 42 [| title]": name + localized level.
        const size_t gap = node.text.find("   ");
        if (gap == std::string::npos) return false;
        const std::string name = node.text.substr(0, gap);
        const std::string n = FirstNumber(node.text.substr(gap));
        if (n.empty()) return false;
        node.text = name + "   " + loc.Format(StringId::Level, n);
        return true;
    }
    if (id.rfind("mode_", 0) == 0) {
        const std::string mode = id.substr(5);
        if (mode == "Solo") return set(StringId::Solo);
        if (mode == "Duo") return set(StringId::Duo);
        if (mode == "Squad") return set(StringId::Squad);
        if (mode == "Training") return set(StringId::Training);
        if (mode == "Custom") return set(StringId::Custom);
        if (mode == "Team Deathmatch")
            return set(StringId::TeamDeathmatch);
        if (mode == "Domination") return set(StringId::Domination);
        if (mode == "Gun Game") return set(StringId::GunGame);
        if (mode == "Infection") return set(StringId::Infection);
        return false;
    }
    if (HasSuffix(id, "_back")) return set(StringId::Back);
    struct IdRow { const char* id; StringId sid; };
    static const IdRow kIds[] = {
        {"customize", StringId::Customize}, {"shop", StringId::Shop},
        {"settings", StringId::Settings}, {"quit", StringId::Quit},
        {"inv_title", StringId::Inventory},
        {"customize_title", StringId::Customize},
        {"shop_title", StringId::Shop}, {"party_title", StringId::Party},
        {"play_title", StringId::Play},
        {"settings_title", StringId::Settings},
        {"servers_title", StringId::ServerBrowser},
        {"theater_title", StringId::Theater},
        {"missions_title", StringId::Missions},
        {"custom_title", StringId::Custom},
        {"training_title", StringId::Training},
        {"queue_cancel", StringId::Cancel},
        {"servers_host", StringId::HostGame},
        {"servers_join", StringId::Join},
        {"results_again", StringId::PlayAgain},
        {"results_lobby", StringId::BackToLobby},
        {"seed_apply", StringId::Apply},
        {"inv_shop", StringId::Shop}, {"shop_customize", StringId::Customize},
        {"customize_shop", StringId::Shop},
        {"missions_pass", StringId::SeasonPass},
        {"pass_missions", StringId::Missions},
        {"item_equipped", StringId::Equipped},
        {"citem_equipped", StringId::Equipped},
    };
    for (const IdRow& row : kIds)
        if (id == row.id) return set(row.sid);
    return false;
}
// Exact-English-text mapping for labels whose ids are generic
// (member rows, claim buttons, section headers...). Only matches
// the English source, so it is naturally idempotent; a language
// switch on a cached tree is covered by the id mapping above for
// the main menu, and screen rebuilds re-emit English here.
inline bool LocalizeNodeByText(engine::ui::Node& node,
                               const Localizer& loc) {
    struct TextRow { const char* en; StringId sid; };
    static const TextRow kTexts[] = {
        {"PLAY", StringId::Play}, {"INVENTORY", StringId::Inventory},
        {"CUSTOMIZE", StringId::Customize}, {"SHOP", StringId::Shop},
        {"PARTY", StringId::Party}, {"SETTINGS", StringId::Settings},
        {"QUIT", StringId::Quit}, {"Back", StringId::Back},
        {"READY", StringId::Ready}, {"Not ready", StringId::NotReady},
        {"NOT READY", StringId::NotReady}, {"CANCEL", StringId::Cancel},
        {"MATCHMAKING", StringId::Matchmaking},
        {"MATCH FOUND", StringId::MatchFound},
        {"MATCH RESULTS", StringId::Results},
        {"MISSIONS", StringId::Missions},
        {"SEASON PASS", StringId::SeasonPass},
        {"Season Pass", StringId::SeasonPass},
        {"RANKED", StringId::Ranked}, {"Ranked", StringId::Ranked},
        {"LAN SERVERS", StringId::ServerBrowser},
        {"REPLAY THEATER", StringId::Theater},
        {"HOST GAME", StringId::HostGame}, {"JOIN", StringId::Join},
        {"Solo", StringId::Solo}, {"Duo", StringId::Duo},
        {"Squad", StringId::Squad}, {"SQUAD", StringId::Squad},
        {"Training", StringId::Training}, {"Custom", StringId::Custom},
        {"Team Deathmatch", StringId::TeamDeathmatch},
        {"Domination", StringId::Domination},
        {"Gun Game", StringId::GunGame},
        {"Infection", StringId::Infection},
        {"PLAYERS", StringId::Players}, {"MAP", StringId::Map},
        {"MODE", StringId::Mode}, {"PERSPECTIVE", StringId::Perspective},
        {"First Person", StringId::FirstPerson},
        {"Third Person", StringId::ThirdPerson},
        {"PLAY AGAIN", StringId::PlayAgain},
        {"BACK TO LOBBY", StringId::BackToLobby},
        {"EQUIPPED", StringId::Equipped}, {"Claim", StringId::Claim},
        {"Claimed", StringId::Claimed}, {"DAILY", StringId::Daily},
        {"WEEKLY", StringId::Weekly}, {"Close", StringId::Close},
        {"Yes", StringId::Yes}, {"No", StringId::No},
        {"ACCESSIBILITY", StringId::Accessibility},
        {"REMAP KEYS", StringId::RemapKeys},
        {"Inventory", StringId::Inventory},
        {"Customize", StringId::Customize}, {"Shop", StringId::Shop},
        {"Settings", StringId::Settings}, {"Quit", StringId::Quit},
        {"Missions", StringId::Missions}, {"Party", StringId::Party},
        {"Servers", StringId::ServerBrowser},
        {"Theater", StringId::Theater},
    };
    for (const TextRow& row : kTexts)
        if (node.text == row.en) {
            node.text = loc.Get(row.sid);
            return true;
        }
    return false;
}
inline void LocalizeTreeRec(engine::ui::Node& node,
                            const Localizer& loc, int& changed) {
    if (!node.text.empty() &&
        (LocalizeNodeById(node, loc) || LocalizeNodeByText(node, loc)))
        ++changed;
    for (auto& child : node.children())
        LocalizeTreeRec(*child, loc, changed);
}
// Flip the authored-LTR anchors/offsets of the main lobby clusters.
// Toggling (not setting) keeps it reversible on a cached tree when
// the language switches RTL <-> LTR; `mirrored` tracks the state.
inline void ToggleRtlMirror(engine::ui::Node& node) {
    static const char* kMirrorIds[] = {
        "menu_column", "top_bar", "logo", "inventory_sheet",
        "customize_sheet", "shop_sheet", "party_sheet",
        "play_sheet", "settings_sheet"};
    for (const char* id : kMirrorIds)
        if (node.id == id) {
            node.anchor = loc::MirrorAnchor(node.anchor);
            node.offset.x = -node.offset.x;
        }
    for (auto& child : node.children()) ToggleRtlMirror(*child);
}
} // namespace detail

// Apply the localizer's language to a lobby UI tree in place.
// Returns how many node texts were (re)localized. `mirrored` is
// caller state for this tree instance: reset it to false whenever
// buildUi() hands back a different root.
inline int LocalizeLobbyTree(engine::ui::Node& root,
                             const Localizer& loc, bool& mirrored) {
    int changed = 0;
    detail::LocalizeTreeRec(root, loc, changed);
    if (loc.Rtl() != mirrored) {
        detail::ToggleRtlMirror(root);
        mirrored = loc.Rtl();
    }
    return changed;
}

// =====================================================================
// A11yHost: the one object lobby_app owns and map_app mirrors
// =====================================================================
struct A11yHost {
    a11y::AccessibilitySettings settings;
    Localizer loc;
    a11y::RemapState remap;
    a11y::SubtitleQueue subtitles;
    double subtitleClock = 0.0; // seconds, advanced by the host tick

    // Sync derived state after settings change (language, subtitle
    // options). Call after Load and after every Cycle/edit.
    void ApplySettings() {
        settings.ClampAll();
        loc.SetLanguage(settings.language);
        subtitles.settings = settings.subtitles;
    }
    void Load(const Config& cfg) {
        settings.Load(cfg);
        remap.Load(cfg);
        ApplySettings();
    }
    void Store(Config& cfg) const {
        settings.Store(cfg);
        remap.Store(cfg);
    }
    a11y::HudPalette Palette() const {
        return a11y::HudPaletteFor(settings.colorblind);
    }
    PostColorblind Post() const { return MakePostColorblind(settings); }

    // Accessibility-screen row edit (BuildAccessibilityScreen ids).
    // dir -1/+1; language/colorblind cycle with wrap, toggles flip
    // either way, sizes/strength step and clamp. "remap" is the
    // host's screen switch, not a value: returns false for it.
    bool Cycle(const std::string& row, int dir) {
        const int step = dir < 0 ? -1 : 1;
        if (row == "language") {
            int next = (int(settings.language) + step) %
                       int(Language::Count);
            if (next < 0) next += int(Language::Count);
            settings.language = Language(next);
        } else if (row == "colorblind") {
            int next = (int(settings.colorblind) + step) %
                       int(a11y::ColorblindMode::Count);
            if (next < 0) next += int(a11y::ColorblindMode::Count);
            settings.colorblind = a11y::ColorblindMode(next);
        } else if (row == "subtitles") {
            settings.subtitles.enabled = !settings.subtitles.enabled;
        } else if (row == "sound_captions") {
            settings.subtitles.soundCaptions =
                !settings.subtitles.soundCaptions;
        } else if (row == "subtitle_size") {
            settings.subtitles.scale += 0.25f * float(step);
        } else if (row == "aim_assist") {
            settings.aimAssist.enabled = !settings.aimAssist.enabled;
        } else if (row == "aim_strength") {
            settings.aimAssist.strength += 0.1f * float(step);
        } else {
            return false;
        }
        ApplySettings();
        return true;
    }

    // Feed one drained batch of simulation sound events into the
    // caption queue. Templated on the event type (map_app's
    // SoundEvent: type/position/local/volume) so this header does
    // not include map_app.h; cue order mirrors SoundEventType.
    template <typename Event>
    int CaptionEvents(const std::vector<Event>& events, Vec3 listenerPos,
                      float listenerYawDeg) {
        int shown = 0;
        for (const Event& e : events)
            if (subtitles.Push(a11y::SoundCue(int(e.type)), listenerPos,
                               listenerYawDeg, e.position, e.local,
                               e.volume, subtitleClock))
                ++shown;
        return shown;
    }
    void TickSubtitles(double dt) {
        subtitleClock += dt;
        subtitles.Tick(subtitleClock);
    }
    std::vector<std::string> SubtitleLines() const {
        return subtitles.Render(loc);
    }
    // Display label for an action's primary binding (HUD prompts:
    // "Press R to reload" follows the remap, pad shows button name).
    std::string ActionKeyLabel(const std::string& action) const {
        const a11y::KeyBinding* b = remap.Find(action);
        if (!b) return "?";
        const std::string& code =
            !b->primary.empty() ? b->primary : b->secondary;
        return code.empty() ? std::string("-")
                            : a11y::KeyCodeLabel(code);
    }
};

} // namespace ne::app
