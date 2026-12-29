#pragma once

// Retained-mode UI: build a node tree once, mutate state, re-layout when
// dirty, and emit a flat draw list each frame. No renderer dependency.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace engine::ui {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2() = default;
    constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}

    constexpr Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
};

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    constexpr float left() const { return x; }
    constexpr float top() const { return y; }
    constexpr float right() const { return x + w; }
    constexpr float bottom() const { return y + h; }
    constexpr Vec2 center() const { return {x + w * 0.5f, y + h * 0.5f}; }
    constexpr bool contains(Vec2 p) const {
        return p.x >= x && p.y >= y && p.x < right() && p.y < bottom();
    }
    constexpr Rect inset(float l, float t, float r, float b) const {
        return {x + l, y + t, std::max(0.0f, w - l - r), std::max(0.0f, h - t - b)};
    }
};

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    static constexpr Color rgba(float r_, float g_, float b_, float a_ = 1.0f) {
        return {r_, g_, b_, a_};
    }
    static constexpr Color hex(std::uint32_t rgb, float a_ = 1.0f) {
        return {((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f,
                (rgb & 0xff) / 255.0f, a_};
    }
    Color withAlpha(float a_) const { return {r, g, b, a_}; }
    Color lerp(Color o, float t) const {
        t = std::clamp(t, 0.0f, 1.0f);
        return {r + (o.r - r) * t, g + (o.g - g) * t, b + (o.b - b) * t,
                a + (o.a - a) * t};
    }
};

inline constexpr Color kTransparent{0, 0, 0, 0};
inline constexpr Color kWhite{1, 1, 1, 1};
inline constexpr Color kBlack{0, 0, 0, 1};

// Where a node pins itself inside its parent / the viewport.
enum class Anchor {
    TopLeft, TopCenter, TopRight,
    CenterLeft, Center, CenterRight,
    BottomLeft, BottomCenter, BottomRight,
    Fill,       // stretch to parent (minus margins)
    Fullscreen, // stretch to viewport, ignoring parent
};

enum class Layout { None, Row, Column };
enum class Justify { Start, Center, End, SpaceBetween, SpaceAround };
enum class Align { Start, Center, End, Stretch };
enum class TextAlign { Left, Center, Right };

struct Edges {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    constexpr Edges() = default;
    constexpr Edges(float all) : left(all), top(all), right(all), bottom(all) {}
    constexpr Edges(float x, float y) : left(x), top(y), right(x), bottom(y) {}
    constexpr Edges(float l, float t, float r, float b)
        : left(l), top(t), right(r), bottom(b) {}
    constexpr float horizontal() const { return left + right; }
    constexpr float vertical() const { return top + bottom; }
};

struct Style {
    Color background = kTransparent;
    Color hoverBackground = kTransparent;
    Color pressedBackground = kTransparent;
    Color borderColor = kTransparent;
    Color textColor = kWhite;
    Color disabledTextColor = Color::hex(0x8a8f98);
    float borderWidth = 0.0f;
    float cornerRadius = 0.0f;
    float fontSize = 18.0f;
    float opacity = 1.0f;
    TextAlign textAlign = TextAlign::Left;
    std::string font = "default";
    std::string image; // material/texture name; empty = plain rect
};

// Optional real-font text measurement (ui/font.h TextRenderer).
// When set, Node::measure uses true glyph advances instead of the
// 0.55em/char estimate. Set once at startup; not thread-safe.
using TextMeasureFn = std::function<float(const std::string&, float)>;
inline TextMeasureFn& textMeasurer() {
    static TextMeasureFn fn;
    return fn;
}
inline void setTextMeasurer(TextMeasureFn fn) { textMeasurer() = std::move(fn); }

struct DrawCommand {
    enum class Kind { Rect, Text, Image, ModelViewport, ClipPush, ClipPop };
    Kind kind = Kind::Rect;
    Rect rect{};
    Color color = kWhite;
    float cornerRadius = 0.0f;
    float borderWidth = 0.0f;
    Color borderColor = kTransparent;
    std::string text;
    std::string resource; // image name or model id for ModelViewport
    float fontSize = 18.0f;
    TextAlign textAlign = TextAlign::Left;
    std::string font = "default";
    int zOrder = 0;
};

using DrawList = std::vector<DrawCommand>;

struct PointerEvent {
    Vec2 position{};
    int button = 0; // 0 left, 1 right, 2 middle
    bool pressed = false;
    bool released = false;
    float wheel = 0.0f;
};

enum class Key { None, Up, Down, Left, Right, Enter, Escape, Tab, Backspace };

struct KeyEvent {
    Key key = Key::None;
    bool pressed = true;
    bool shift = false;
};

class Node : public std::enable_shared_from_this<Node> {
public:
    using Ptr = std::shared_ptr<Node>;
    using Callback = std::function<void(Node&)>;

    std::string id;
    std::string text;
    std::string tooltip;
    std::string modelId; // non-empty: emits a ModelViewport draw command

    // Authored geometry (virtual units; layout writes `rect`).
    Vec2 size{0, 0};          // 0 on an axis = auto / stretch
    Vec2 minSize{0, 0};
    Vec2 maxSize{1e6f, 1e6f};
    Vec2 offset{0, 0};        // anchor offset, or absolute pos if no layout
    Edges margin{};
    Edges padding{};
    Anchor anchor = Anchor::TopLeft;
    float flexGrow = 0.0f;    // share of leftover main-axis space

    Layout layout = Layout::None;
    Justify justify = Justify::Start;
    Align align = Align::Start;
    float spacing = 0.0f;
    bool wrap = false;        // row/column wraps into extra lines
    bool clipChildren = false;

    Style style{};
    bool visible = true;
    bool enabled = true;
    bool focusable = false;
    bool hovered = false;
    bool pressed = false;
    bool focused = false;
    int zOrder = 0;
    float scrollOffset = 0.0f; // for layout containers acting as viewports

    Callback onClick;
    Callback onHover;
    Callback onFocus;
    Callback onScroll; // wheel delta available via lastWheel()

    explicit Node(std::string id_ = {}) : id(std::move(id_)) {}
    virtual ~Node() = default;

    static Ptr make(std::string id = {}) { return std::make_shared<Node>(std::move(id)); }

    Ptr add(Ptr child) {
        child->parent_ = weak_from_this();
        children_.push_back(child);
        markDirty();
        return child;
    }
    Ptr add(std::string childId) { return add(make(std::move(childId))); }

    bool remove(const Ptr& child) {
        auto it = std::find(children_.begin(), children_.end(), child);
        if (it == children_.end()) return false;
        (*it)->parent_.reset();
        children_.erase(it);
        markDirty();
        return true;
    }
    void clear() {
        for (auto& c : children_) c->parent_.reset();
        children_.clear();
        markDirty();
    }

    const std::vector<Ptr>& children() const { return children_; }
    Node* parent() const { return parent_.lock().get(); }
    Rect rect() const { return rect_; }
    float lastWheel() const { return lastWheel_; }

    Ptr find(const std::string& wanted) {
        if (id == wanted) return shared_from_this();
        for (auto& c : children_)
            if (auto hit = c->find(wanted)) return hit;
        return nullptr;
    }

    void markDirty() {
        dirty_ = true;
        if (auto p = parent_.lock()) p->markDirty();
    }
    bool dirty() const { return dirty_; }

    // Fluent authoring helpers.
    Node& setText(std::string t) { text = std::move(t); markDirty(); return *this; }
    Node& setSize(float w, float h) { size = {w, h}; markDirty(); return *this; }
    Node& setAnchor(Anchor a, Vec2 off = {}) { anchor = a; offset = off; markDirty(); return *this; }
    Node& setLayout(Layout l, float spacing_ = 0.0f) {
        layout = l; spacing = spacing_; markDirty(); return *this;
    }
    Node& setVisible(bool v) { visible = v; markDirty(); return *this; }

    // ---- Layout -------------------------------------------------------
    // viewport is the virtual screen rect (e.g. 0,0,1920,1080 or 640x480).
    void layoutTree(Rect viewport) {
        layoutNode(viewport, viewport);
        dirty_ = false;
    }

    // ---- Rendering ----------------------------------------------------
    void emit(DrawList& out) const {
        if (!visible) return;
        const float alpha = style.opacity;
        if (style.background.a > 0.0f || !style.image.empty()) {
            Color bg = style.background;
            if (!enabled) bg = bg.withAlpha(bg.a * 0.5f);
            else if (pressed && style.pressedBackground.a > 0.0f) bg = style.pressedBackground;
            else if (hovered && style.hoverBackground.a > 0.0f) bg = style.hoverBackground;
            DrawCommand cmd;
            cmd.kind = style.image.empty() ? DrawCommand::Kind::Rect
                                           : DrawCommand::Kind::Image;
            cmd.rect = rect_;
            cmd.color = bg.withAlpha(bg.a * alpha);
            cmd.cornerRadius = style.cornerRadius;
            cmd.borderWidth = style.borderWidth;
            cmd.borderColor = style.borderColor;
            cmd.resource = style.image;
            cmd.zOrder = zOrder;
            out.push_back(std::move(cmd));
        }
        if (!modelId.empty()) {
            DrawCommand cmd;
            cmd.kind = DrawCommand::Kind::ModelViewport;
            cmd.rect = rect_;
            cmd.resource = modelId;
            cmd.zOrder = zOrder;
            out.push_back(std::move(cmd));
        }
        if (!text.empty()) {
            DrawCommand cmd;
            cmd.kind = DrawCommand::Kind::Text;
            cmd.rect = rect_.inset(padding.left, padding.top, padding.right, padding.bottom);
            cmd.color = (enabled ? style.textColor : style.disabledTextColor)
                            .withAlpha(alpha);
            cmd.text = text;
            cmd.font = style.font;
            cmd.fontSize = style.fontSize;
            cmd.textAlign = style.textAlign;
            cmd.zOrder = zOrder;
            out.push_back(std::move(cmd));
        }
        if (clipChildren) {
            DrawCommand clip;
            clip.kind = DrawCommand::Kind::ClipPush;
            clip.rect = rect_;
            out.push_back(clip);
        }
        // Stable paint order: zOrder, then tree order.
        std::vector<const Node*> ordered;
        ordered.reserve(children_.size());
        for (auto& c : children_) ordered.push_back(c.get());
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const Node* a, const Node* b) { return a->zOrder < b->zOrder; });
        for (const Node* c : ordered) c->emit(out);
        if (clipChildren) {
            DrawCommand clip;
            clip.kind = DrawCommand::Kind::ClipPop;
            out.push_back(clip);
        }
    }

    DrawList drawList() const {
        DrawList out;
        emit(out);
        return out;
    }

    // ---- Input --------------------------------------------------------
    // Returns true if the event was consumed.
    bool pointer(const PointerEvent& ev) {
        if (!visible) return false;
        // Children first, topmost last-painted first.
        for (auto it = children_.rbegin(); it != children_.rend(); ++it)
            if ((*it)->pointer(ev)) return true;

        const bool inside = rect_.contains(ev.position);
        const bool wasHovered = hovered;
        hovered = inside && enabled;
        if (hovered && !wasHovered && onHover) onHover(*this);

        if (!inside || !enabled) {
            if (ev.released) pressed = false;
            return false;
        }
        if (ev.wheel != 0.0f && onScroll) {
            lastWheel_ = ev.wheel;
            onScroll(*this);
            return true;
        }
        if (ev.pressed) {
            pressed = true;
            if (focusable) setFocus(true);
            return true;
        }
        if (ev.released) {
            const bool wasPressed = pressed;
            pressed = false;
            if (wasPressed && onClick) {
                onClick(*this);
                return true;
            }
        }
        return hovered;
    }

    bool key(const KeyEvent& ev) {
        if (!visible || !ev.pressed) return false;
        for (auto& c : children_)
            if (c->key(ev)) return true;
        if (!focused || !enabled) return false;
        if (ev.key == Key::Enter && onClick) {
            onClick(*this);
            return true;
        }
        return false;
    }

    void setFocus(bool f) {
        if (focused == f) return;
        focused = f;
        if (f && onFocus) onFocus(*this);
    }

    // All focusable, visible, enabled nodes in tree order.
    void collectFocusable(std::vector<Node*>& out) {
        if (!visible) return;
        if (focusable && enabled) out.push_back(this);
        for (auto& c : children_) c->collectFocusable(out);
    }

    // Tab / arrow navigation across the focusable set.
    Node* moveFocus(int delta) {
        std::vector<Node*> items;
        collectFocusable(items);
        if (items.empty()) return nullptr;
        int index = -1;
        for (int i = 0; i < (int)items.size(); ++i)
            if (items[i]->focused) index = i;
        for (Node* n : items) n->setFocus(false);
        int next = index < 0 ? 0
                             : (index + delta % (int)items.size() + (int)items.size())
                                   % (int)items.size();
        items[next]->setFocus(true);
        return items[next];
    }

private:
    std::vector<Ptr> children_;
    std::weak_ptr<Node> parent_;
    Rect rect_{};
    bool dirty_ = true;
    float lastWheel_ = 0.0f;

    Vec2 measure() const {
        Vec2 m = size;
        if (layout != Layout::None && (m.x == 0.0f || m.y == 0.0f)) {
            // Auto-size from visible children.
            float main = 0.0f, cross = 0.0f;
            int count = 0;
            for (auto& c : children_) {
                if (!c->visible) continue;
                Vec2 cm = c->measure();
                cm.x += c->margin.horizontal();
                cm.y += c->margin.vertical();
                const float cMain = layout == Layout::Row ? cm.x : cm.y;
                const float cCross = layout == Layout::Row ? cm.y : cm.x;
                main += cMain + (count ? spacing : 0.0f);
                cross = std::max(cross, cCross);
                ++count;
            }
            if (layout == Layout::Row) {
                if (m.x == 0.0f) m.x = main + padding.horizontal();
                if (m.y == 0.0f) m.y = cross + padding.vertical();
            } else {
                if (m.y == 0.0f) m.y = main + padding.vertical();
                if (m.x == 0.0f) m.x = cross + padding.horizontal();
            }
        }
        if (m.x == 0.0f && !text.empty()) {
            if (textMeasurer()) {
                // Real advances (shaped Arabic included).
                m.x = textMeasurer()(text, style.fontSize) +
                      padding.horizontal();
            } else {
                // Fallback estimate: count UTF-8 codepoints, not
                // bytes, so localized labels measure like English.
                size_t glyphs = 0;
                for (char ch : text)
                    if ((uint8_t(ch) & 0xC0) != 0x80) ++glyphs;
                m.x = (float)glyphs * style.fontSize * 0.55f +
                      padding.horizontal();
            }
        }
        if (m.y == 0.0f && !text.empty())
            m.y = style.fontSize * 1.3f + padding.vertical();
        m.x = std::clamp(m.x, minSize.x, maxSize.x);
        m.y = std::clamp(m.y, minSize.y, maxSize.y);
        return m;
    }

    Rect anchoredRect(Rect parent, Rect viewport, Vec2 sz) const {
        if (anchor == Anchor::Fullscreen)
            return viewport.inset(margin.left, margin.top, margin.right, margin.bottom);
        if (anchor == Anchor::Fill)
            return parent.inset(margin.left, margin.top, margin.right, margin.bottom);
        float x = parent.x + margin.left + offset.x;
        float y = parent.y + margin.top + offset.y;
        switch (anchor) {
            case Anchor::TopCenter: case Anchor::Center: case Anchor::BottomCenter:
                x = parent.center().x - sz.x * 0.5f + offset.x; break;
            case Anchor::TopRight: case Anchor::CenterRight: case Anchor::BottomRight:
                x = parent.right() - margin.right - sz.x + offset.x; break;
            default: break;
        }
        switch (anchor) {
            case Anchor::CenterLeft: case Anchor::Center: case Anchor::CenterRight:
                y = parent.center().y - sz.y * 0.5f + offset.y; break;
            case Anchor::BottomLeft: case Anchor::BottomCenter: case Anchor::BottomRight:
                y = parent.bottom() - margin.bottom - sz.y + offset.y; break;
            default: break;
        }
        return {x, y, sz.x, sz.y};
    }

    void layoutNode(Rect parent, Rect viewport) {
        rect_ = anchoredRect(parent, viewport, measure());
        layoutChildren(viewport);
    }

    void layoutChildren(Rect viewport) {
        Rect content = rect_.inset(padding.left, padding.top, padding.right, padding.bottom);
        if (layout == Layout::None) {
            for (auto& c : children_)
                if (c->visible) c->layoutNode(content, viewport);
            return;
        }
        const bool row = layout == Layout::Row;
        struct Item { Node* node; Vec2 sz; };
        std::vector<Item> items;
        float totalMain = 0.0f, totalFlex = 0.0f;
        for (auto& c : children_) {
            if (!c->visible) continue;
            Vec2 sz = c->measure();
            items.push_back({c.get(), sz});
            totalMain += (row ? sz.x + c->margin.horizontal()
                              : sz.y + c->margin.vertical());
            totalFlex += c->flexGrow;
        }
        if (items.empty()) return;
        const float contentMain = row ? content.w : content.h;
        const float contentCross = row ? content.h : content.w;
        const float gaps = spacing * (float)(items.size() - 1);
        float leftover = std::max(0.0f, contentMain - totalMain - gaps);

        // Grow flex items into leftover space.
        if (totalFlex > 0.0f) {
            for (auto& it : items) {
                if (it.node->flexGrow <= 0.0f) continue;
                const float extra = leftover * it.node->flexGrow / totalFlex;
                if (row) it.sz.x += extra; else it.sz.y += extra;
            }
            leftover = 0.0f;
        }

        float cursor = 0.0f;
        float gap = spacing;
        switch (justify) {
            case Justify::Center: cursor = leftover * 0.5f; break;
            case Justify::End: cursor = leftover; break;
            case Justify::SpaceBetween:
                if (items.size() > 1) gap += leftover / (float)(items.size() - 1);
                break;
            case Justify::SpaceAround:
                gap += leftover / (float)items.size();
                cursor = gap * 0.5f - spacing * 0.5f;
                break;
            case Justify::Start: break;
        }
        cursor -= scrollOffset;

        float lineCross = 0.0f; // wrap bookkeeping
        float crossCursor = 0.0f;
        for (auto& it : items) {
            Node* c = it.node;
            Vec2 sz = it.sz;
            const float itemMain = row ? sz.x + c->margin.horizontal()
                                       : sz.y + c->margin.vertical();
            if (wrap && cursor > 0.0f && cursor + itemMain > contentMain) {
                crossCursor += lineCross + spacing;
                lineCross = 0.0f;
                cursor = 0.0f;
            }
            if (align == Align::Stretch) {
                if (row) sz.y = std::max(0.0f, contentCross - c->margin.vertical());
                else sz.x = std::max(0.0f, contentCross - c->margin.horizontal());
            }
            const float itemCross = row ? sz.y + c->margin.vertical()
                                        : sz.x + c->margin.horizontal();
            lineCross = std::max(lineCross, itemCross);
            float crossPos = crossCursor;
            switch (align) {
                case Align::Center: crossPos += (contentCross - itemCross) * 0.5f; break;
                case Align::End: crossPos += contentCross - itemCross; break;
                default: break;
            }
            Rect childRect;
            if (row) {
                childRect = {content.x + cursor + c->margin.left,
                             content.y + crossPos + c->margin.top, sz.x, sz.y};
            } else {
                childRect = {content.x + crossPos + c->margin.left,
                             content.y + cursor + c->margin.top, sz.x, sz.y};
            }
            c->rect_ = childRect;
            c->layoutChildren(viewport);
            cursor += itemMain + gap;
        }
    }
};

// ---- Small builders ----------------------------------------------------

inline Node::Ptr panel(std::string id, Color bg, float radius = 0.0f) {
    auto n = Node::make(std::move(id));
    n->style.background = bg;
    n->style.cornerRadius = radius;
    return n;
}

inline Node::Ptr label(std::string id, std::string text, float fontSize = 18.0f,
                       Color color = kWhite, TextAlign align = TextAlign::Left) {
    auto n = Node::make(std::move(id));
    n->text = std::move(text);
    n->style.fontSize = fontSize;
    n->style.textColor = color;
    n->style.textAlign = align;
    return n;
}

inline Node::Ptr button(std::string id, std::string text, Node::Callback onClick) {
    auto n = Node::make(std::move(id));
    n->text = std::move(text);
    n->focusable = true;
    n->style.background = Color::hex(0x2b2f36, 0.92f);
    n->style.hoverBackground = Color::hex(0x3d434d, 0.95f);
    n->style.pressedBackground = Color::hex(0x1d2026, 0.95f);
    n->style.cornerRadius = 4.0f;
    n->style.textAlign = TextAlign::Center;
    n->padding = Edges(14.0f, 8.0f);
    n->onClick = std::move(onClick);
    return n;
}

inline Node::Ptr row(std::string id, float spacing = 0.0f) {
    auto n = Node::make(std::move(id));
    n->layout = Layout::Row;
    n->spacing = spacing;
    return n;
}

inline Node::Ptr column(std::string id, float spacing = 0.0f) {
    auto n = Node::make(std::move(id));
    n->layout = Layout::Column;
    n->spacing = spacing;
    return n;
}

} // namespace engine::ui
