// window.h - Win32 window: creation, message pump, resize, fullscreen,
// DPI, raw mouse capture. The renderer gets an HWND + size; nothing else
// in the engine includes <windows.h> except through this header.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <functional>
#include <utility>
#include <string>

namespace ne::platform {

struct WindowDesc {
    std::wstring title = L"NewEngine";
    uint32_t width = 1600;
    uint32_t height = 900;
    bool fullscreen = false;
    bool resizable = true;
    bool vsync = true; // renderer hint, stored here for the swapchain
};

struct WindowEvents {
    std::function<void(uint32_t width, uint32_t height)> onResize;
    std::function<void(bool focused)> onFocus;
    std::function<void()> onClose;
    // Raw input sinks (input.h registers these).
    std::function<void(int vk, bool down)> onKey;
    std::function<void(int button, bool down, int x, int y)> onMouseButton;
    std::function<void(int dx, int dy)> onMouseMoveRaw;
    std::function<void(int wheelDelta)> onMouseWheel;
    std::function<void(wchar_t ch)> onChar;
};

class Window {
public:
    Window() = default;
    ~Window() { Destroy(); }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool Create(const WindowDesc& desc, WindowEvents events = {});
    void Destroy();

    // Pump OS messages. Returns false when the window asked to close.
    bool PumpMessages();

    void SetFullscreen(bool fullscreen);
    bool IsFullscreen() const { return m_fullscreen; }
    void SetTitle(const std::wstring& title);
    void ShowCursor(bool show);
    // Capture + hide cursor for FPS mouse-look (raw input deltas).
    void SetMouseCapture(bool capture);
    bool MouseCaptured() const { return m_mouseCapture; }

    HWND Handle() const { return m_hwnd; }
    HINSTANCE Instance() const { return m_hinstance; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }
    float Aspect() const {
        return m_height ? float(m_width) / float(m_height) : 1.0f;
    }
    bool Focused() const { return m_focused; }
    bool ShouldClose() const { return m_shouldClose; }
    float DpiScale() const { return m_dpiScale; }

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
    void RegisterRawMouse();
    void CenterCursor();

    HWND m_hwnd = nullptr;
    HINSTANCE m_hinstance = nullptr;
    WindowEvents m_events;
    uint32_t m_width = 0, m_height = 0;
    bool m_fullscreen = false;
    bool m_focused = true;
    bool m_shouldClose = false;
    bool m_mouseCapture = false;
    bool m_cursorShown = true;
    float m_dpiScale = 1.0f;
    WINDOWPLACEMENT m_windowedPlacement{sizeof(WINDOWPLACEMENT)};
    DWORD m_windowedStyle = 0;
};

// --- implementation ---------------------------------------------------------
inline bool Window::Create(const WindowDesc& desc, WindowEvents events) {
    m_events = std::move(events);
    m_hinstance = GetModuleHandleW(nullptr);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    static const wchar_t* kClass = L"NewEngineWindow";
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &Window::WndProc;
    wc.hInstance = m_hinstance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return false;

    m_windowedStyle = WS_OVERLAPPEDWINDOW;
    if (!desc.resizable)
        m_windowedStyle &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    RECT rect{0, 0, LONG(desc.width), LONG(desc.height)};
    AdjustWindowRect(&rect, m_windowedStyle, FALSE);
    m_hwnd = CreateWindowExW(0, kClass, desc.title.c_str(), m_windowedStyle,
        CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
        rect.bottom - rect.top, nullptr, nullptr, m_hinstance, this);
    if (!m_hwnd) return false;
    m_width = desc.width; m_height = desc.height;
    m_dpiScale = float(GetDpiForWindow(m_hwnd)) / 96.0f;
    RegisterRawMouse();
    ShowWindow(m_hwnd, SW_SHOW);
    if (desc.fullscreen) SetFullscreen(true);
    return true;
}

inline void Window::Destroy() {
    if (m_hwnd) { DestroyWindow(m_hwnd); m_hwnd = nullptr; }
}

inline bool Window::PumpMessages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) m_shouldClose = true;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (m_mouseCapture && m_focused) CenterCursor();
    return !m_shouldClose;
}

inline void Window::SetFullscreen(bool fullscreen) {
    if (!m_hwnd || fullscreen == m_fullscreen) return;
    m_fullscreen = fullscreen;
    if (fullscreen) {
        GetWindowPlacement(m_hwnd, &m_windowedPlacement);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(m_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(m_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left,
            mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_FRAMECHANGED | SWP_NOOWNERZORDER);
    } else {
        SetWindowLongW(m_hwnd, GWL_STYLE, LONG(m_windowedStyle));
        SetWindowPlacement(m_hwnd, &m_windowedPlacement);
        SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
}

inline void Window::SetTitle(const std::wstring& t) {
    if (m_hwnd) SetWindowTextW(m_hwnd, t.c_str());
}
inline void Window::ShowCursor(bool show) {
    m_cursorShown = show;
    ::ShowCursor(show ? TRUE : FALSE);
}
inline void Window::SetMouseCapture(bool capture) {
    m_mouseCapture = capture;
    ShowCursor(!capture);
    if (capture) CenterCursor();
}
inline void Window::CenterCursor() {
    RECT r; GetClientRect(m_hwnd, &r);
    POINT c{(r.right - r.left) / 2, (r.bottom - r.top) / 2};
    ClientToScreen(m_hwnd, &c);
    SetCursorPos(c.x, c.y);
}
inline void Window::RegisterRawMouse() {
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01; rid.usUsage = 0x02; // mouse
    rid.hwndTarget = m_hwnd;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
}

inline LRESULT CALLBACK Window::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<Window*>(
            reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(self));
    } else {
        self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (msg == WM_NCCREATE || msg == WM_CREATE)
        return DefWindowProcW(hwnd, msg, wp, lp); // must return TRUE
    if (self) {
        if (!self->m_hwnd) self->m_hwnd = hwnd;
        return self->HandleMessage(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

inline LRESULT Window::HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            m_width = LOWORD(lp); m_height = HIWORD(lp);
            if (m_events.onResize) m_events.onResize(m_width, m_height);
        }
        return 0;
    case WM_CLOSE:
        m_shouldClose = true;
        if (m_events.onClose) m_events.onClose();
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_SETFOCUS: m_focused = true;
        if (m_events.onFocus) m_events.onFocus(true); return 0;
    case WM_KILLFOCUS: m_focused = false;
        if (m_events.onFocus) m_events.onFocus(false); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (!(lp & (1 << 30)) && m_events.onKey) m_events.onKey(int(wp), true);
        return 0;
    case WM_KEYUP: case WM_SYSKEYUP:
        if (m_events.onKey) m_events.onKey(int(wp), false);
        return 0;
    case WM_CHAR:
        if (m_events.onChar) m_events.onChar(wchar_t(wp));
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        int button = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? 0
                   : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? 1 : 2;
        bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN ||
                    msg == WM_MBUTTONDOWN;
        if (m_events.onMouseButton)
            m_events.onMouseButton(button, down, short(LOWORD(lp)), short(HIWORD(lp)));
        return 0;
    }
    case WM_MOUSEWHEEL:
        if (m_events.onMouseWheel)
            m_events.onMouseWheel(GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    case WM_INPUT: {
        UINT size = 0;
        GetRawInputData(HRAWINPUT(lp), RID_INPUT, nullptr, &size,
                        sizeof(RAWINPUTHEADER));
        alignas(8) static thread_local uint8_t buffer[256];
        if (size <= sizeof(buffer) &&
            GetRawInputData(HRAWINPUT(lp), RID_INPUT, buffer, &size,
                            sizeof(RAWINPUTHEADER)) == size) {
            auto* raw = reinterpret_cast<RAWINPUT*>(buffer);
            if (raw->header.dwType == RIM_TYPEMOUSE &&
                !(raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) &&
                m_events.onMouseMoveRaw)
                m_events.onMouseMoveRaw(raw->data.mouse.lLastX,
                                        raw->data.mouse.lLastY);
        }
        return DefWindowProcW(m_hwnd, msg, wp, lp);
    }
    case WM_DPICHANGED:
        m_dpiScale = float(LOWORD(wp)) / 96.0f;
        return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wp, lp);
}

} // namespace ne::platform
