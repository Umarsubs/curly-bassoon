// input.h - keyboard/mouse/gamepad state + named action mapping.
// Game code asks for actions ("fire", "jump", "move_forward"), never
// raw keys. Bindings are data (rebindable, saved to config).
#pragma once

#include "window.h"

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ne::platform {

enum class Key : uint16_t {
    Unknown = 0,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    Escape, Tab, CapsLock, Shift, Ctrl, Alt, Space, Enter, Backspace,
    Left, Right, Up, Down, Home, End, PageUp, PageDown, Insert, Delete,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    MouseLeft, MouseRight, MouseMiddle, Mouse4, Mouse5,
    Count
};

enum class PadButton : uint8_t {
    A, B, X, Y, LB, RB, Back, Start, LStick, RStick,
    DUp, DDown, DLeft, DRight, Count
};

struct GamepadState {
    bool connected = false;
    float leftX = 0, leftY = 0, rightX = 0, rightY = 0; // -1..1, deadzoned
    float leftTrigger = 0, rightTrigger = 0;            // 0..1
    std::array<bool, size_t(PadButton::Count)> buttons{};
    std::array<bool, size_t(PadButton::Count)> pressed{};
};

struct Binding {
    Key key = Key::Unknown;                 // keyboard/mouse source
    PadButton pad = PadButton::Count;       // or gamepad button
    int padAxis = -1;                       // or axis: 0 LX 1 LY 2 RX 3 RY 4 LT 5 RT
    float axisSign = 1.0f;
};

class Input {
public:
    // Hook into a window's event sinks (call before Window::Create events
    // are consumed, or chain manually).
    void Attach(WindowEvents& events);
    // Call once per frame after PumpMessages: latches pressed/released,
    // polls gamepads, clears per-frame deltas at the END via EndFrame.
    void BeginFrame();
    void EndFrame();

    bool Down(Key k) const { return m_keys[size_t(k)]; }
    bool Pressed(Key k) const { return m_pressed[size_t(k)]; }
    bool Released(Key k) const { return m_released[size_t(k)]; }

    int MouseX() const { return m_mouseX; }
    int MouseY() const { return m_mouseY; }
    float MouseDX() const { return m_mouseDX; } // raw counts this frame
    float MouseDY() const { return m_mouseDY; }
    int Wheel() const { return m_wheel; }
    const std::wstring& TextInput() const { return m_text; }
    const GamepadState& Pad(int index = 0) const { return m_pads[index & 3]; }

    // --- actions -----------------------------------------------------------
    void Bind(const std::string& action, Binding binding);
    void BindKey(const std::string& action, Key key) { Bind(action, {key}); }
    void ClearBindings(const std::string& action);
    bool ActionDown(const std::string& action) const;
    bool ActionPressed(const std::string& action) const;
    float ActionAxis(const std::string& action) const; // -1..1
    // Default FPS/lobby bindings (WASD, space, shift, mouse, pad).
    void BindDefaults();

    float mouseSensitivity = 0.0022f; // radians per raw count

private:
    static Key FromVk(int vk);
    void PollGamepads();

    std::array<bool, size_t(Key::Count)> m_keys{}, m_pressed{}, m_released{};
    int m_mouseX = 0, m_mouseY = 0, m_wheel = 0;
    float m_mouseDX = 0, m_mouseDY = 0;
    std::wstring m_text;
    std::array<GamepadState, 4> m_pads{};
    std::unordered_map<std::string, std::vector<Binding>> m_bindings;
};

// --- implementation ---------------------------------------------------------
inline Key Input::FromVk(int vk) {
    if (vk >= 'A' && vk <= 'Z') return Key(int(Key::A) + vk - 'A');
    if (vk >= '0' && vk <= '9') return Key(int(Key::Num0) + vk - '0');
    if (vk >= VK_F1 && vk <= VK_F12) return Key(int(Key::F1) + vk - VK_F1);
    switch (vk) {
    case VK_ESCAPE: return Key::Escape; case VK_TAB: return Key::Tab;
    case VK_CAPITAL: return Key::CapsLock;
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return Key::Shift;
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return Key::Ctrl;
    case VK_MENU: case VK_LMENU: case VK_RMENU: return Key::Alt;
    case VK_SPACE: return Key::Space; case VK_RETURN: return Key::Enter;
    case VK_BACK: return Key::Backspace;
    case VK_LEFT: return Key::Left; case VK_RIGHT: return Key::Right;
    case VK_UP: return Key::Up; case VK_DOWN: return Key::Down;
    case VK_HOME: return Key::Home; case VK_END: return Key::End;
    case VK_PRIOR: return Key::PageUp; case VK_NEXT: return Key::PageDown;
    case VK_INSERT: return Key::Insert; case VK_DELETE: return Key::Delete;
    default: return Key::Unknown;
    }
}

inline void Input::Attach(WindowEvents& e) {
    e.onKey = [this](int vk, bool down) {
        Key k = FromVk(vk);
        if (k == Key::Unknown) return;
        if (down && !m_keys[size_t(k)]) m_pressed[size_t(k)] = true;
        if (!down && m_keys[size_t(k)]) m_released[size_t(k)] = true;
        m_keys[size_t(k)] = down;
    };
    e.onMouseButton = [this](int button, bool down, int x, int y) {
        m_mouseX = x; m_mouseY = y;
        Key k = Key(int(Key::MouseLeft) + button);
        if (down && !m_keys[size_t(k)]) m_pressed[size_t(k)] = true;
        if (!down && m_keys[size_t(k)]) m_released[size_t(k)] = true;
        m_keys[size_t(k)] = down;
    };
    e.onMouseMoveRaw = [this](int dx, int dy) {
        m_mouseDX += float(dx); m_mouseDY += float(dy);
    };
    e.onMouseWheel = [this](int d) { m_wheel += d; };
    e.onChar = [this](wchar_t ch) { if (ch >= 32) m_text += ch; };
    e.onFocus = [this](bool focused) {
        if (!focused) { m_keys.fill(false); }
    };
}

inline void Input::BeginFrame() { PollGamepads(); }
inline void Input::EndFrame() {
    m_pressed.fill(false); m_released.fill(false);
    m_mouseDX = m_mouseDY = 0; m_wheel = 0; m_text.clear();
    for (auto& p : m_pads) p.pressed.fill(false);
}

inline void Input::PollGamepads() {
    // XInput via dynamic load so the engine runs without the DLL present.
    struct XInputGamepad { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; };
    struct XInputState { DWORD packet; XInputGamepad pad; };
    using Fn = DWORD(WINAPI*)(DWORD, XInputState*);
    static Fn getState = []() -> Fn {
        HMODULE m = LoadLibraryW(L"xinput1_4.dll");
        if (!m) m = LoadLibraryW(L"xinput9_1_0.dll");
        return m ? reinterpret_cast<Fn>(
                       GetProcAddress(m, "XInputGetState"))
                 : nullptr;
    }();
    auto dead = [](SHORT v, SHORT dz) {
        float f = v / 32767.0f;
        float d = dz / 32767.0f;
        if (f > d) return (f - d) / (1 - d);
        if (f < -d) return (f + d) / (1 - d);
        return 0.0f;
    };
    for (int i = 0; i < 4; ++i) {
        GamepadState& p = m_pads[i];
        XInputState s{};
        p.connected = getState && getState(DWORD(i), &s) == ERROR_SUCCESS;
        if (!p.connected) { p = GamepadState{}; continue; }
        p.leftX = dead(s.pad.lx, 7849); p.leftY = dead(s.pad.ly, 7849);
        p.rightX = dead(s.pad.rx, 8689); p.rightY = dead(s.pad.ry, 8689);
        p.leftTrigger = s.pad.lt / 255.0f;
        p.rightTrigger = s.pad.rt / 255.0f;
        const WORD bits[size_t(PadButton::Count)] = {
            0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0x0020, 0x0010,
            0x0040, 0x0080, 0x0001, 0x0002, 0x0004, 0x0008};
        for (size_t b = 0; b < size_t(PadButton::Count); ++b) {
            bool down = (s.pad.buttons & bits[b]) != 0;
            p.pressed[b] = down && !p.buttons[b];
            p.buttons[b] = down;
        }
    }
}

inline void Input::Bind(const std::string& action, Binding b) {
    m_bindings[action].push_back(b);
}
inline void Input::ClearBindings(const std::string& a) { m_bindings.erase(a); }

inline bool Input::ActionDown(const std::string& action) const {
    auto it = m_bindings.find(action);
    if (it == m_bindings.end()) return false;
    for (const Binding& b : it->second) {
        if (b.key != Key::Unknown && Down(b.key)) return true;
        if (b.pad != PadButton::Count && m_pads[0].buttons[size_t(b.pad)])
            return true;
        if (b.padAxis >= 0 && ActionAxis(action) * b.axisSign > 0.5f)
            return true;
    }
    return false;
}
inline bool Input::ActionPressed(const std::string& action) const {
    auto it = m_bindings.find(action);
    if (it == m_bindings.end()) return false;
    for (const Binding& b : it->second) {
        if (b.key != Key::Unknown && Pressed(b.key)) return true;
        if (b.pad != PadButton::Count && m_pads[0].pressed[size_t(b.pad)])
            return true;
    }
    return false;
}
inline float Input::ActionAxis(const std::string& action) const {
    auto it = m_bindings.find(action);
    if (it == m_bindings.end()) return 0.0f;
    float v = 0.0f;
    const GamepadState& p = m_pads[0];
    const float axes[6] = {p.leftX, p.leftY, p.rightX, p.rightY,
                           p.leftTrigger, p.rightTrigger};
    for (const Binding& b : it->second) {
        if (b.key != Key::Unknown && Down(b.key)) v += b.axisSign;
        if (b.padAxis >= 0 && b.padAxis < 6) v += axes[b.padAxis] * b.axisSign;
    }
    return v < -1 ? -1 : v > 1 ? 1 : v;
}

inline void Input::BindDefaults() {
    BindKey("move_forward", Key::W); BindKey("move_back", Key::S);
    BindKey("move_left", Key::A);    BindKey("move_right", Key::D);
    Bind("move_forward", {Key::Unknown, PadButton::Count, 1, 1});
    Bind("move_back",    {Key::Unknown, PadButton::Count, 1, -1});
    Bind("move_right",   {Key::Unknown, PadButton::Count, 0, 1});
    Bind("move_left",    {Key::Unknown, PadButton::Count, 0, -1});
    BindKey("jump", Key::Space);
    Bind("jump", {Key::Unknown, PadButton::A});
    BindKey("sprint", Key::Shift);
    Bind("sprint", {Key::Unknown, PadButton::LStick});
    BindKey("crouch", Key::Ctrl);
    Bind("crouch", {Key::Unknown, PadButton::B});
    BindKey("fire", Key::MouseLeft);
    Bind("fire", {Key::Unknown, PadButton::Count, 5, 1});
    BindKey("aim", Key::MouseRight);
    Bind("aim", {Key::Unknown, PadButton::Count, 4, 1});
    BindKey("reload", Key::R);
    Bind("reload", {Key::Unknown, PadButton::X});
    BindKey("weapon_1", Key::Num1);
    BindKey("weapon_2", Key::Num2);
    BindKey("weapon_3", Key::Num3);
    Bind("weapon_1", {Key::Unknown, PadButton::DLeft});
    Bind("weapon_2", {Key::Unknown, PadButton::DUp});
    Bind("weapon_3", {Key::Unknown, PadButton::DRight});
    BindKey("throwable", Key::Num4); // key 4: throwable mode/cycle
    BindKey("heal", Key::Num5);      // key 5: bandage/medkit
    BindKey("drink", Key::Num6);     // key 6: energy drink
    BindKey("repair", Key::Num7);    // key 7: repair kit at a vehicle
    BindKey("fire_mode", Key::B);
    Bind("fire_mode", {Key::Unknown, PadButton::DDown});
    BindKey("interact", Key::E); // tap E = loot pickup (hold = lean)
    Bind("interact", {Key::Unknown, PadButton::X});
    BindKey("vehicle", Key::F); // enter/exit ride, bail/jump/deploy
    Bind("vehicle", {Key::Unknown, PadButton::Y});
    BindKey("menu", Key::Escape);
    Bind("menu", {Key::Unknown, PadButton::Start});
    BindKey("ping", Key::MouseMiddle); // squad context ping
    Bind("ping", {Key::Unknown, PadButton::RB});
    BindKey("voice_ptt", Key::V); // squad voice push-to-talk
    Bind("voice_ptt", {Key::Unknown, PadButton::LB});
}

} // namespace ne::platform
