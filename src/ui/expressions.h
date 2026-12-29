#pragma once

// Menu expression language: numbers, strings, variables, operators and
// UI helper functions (lerp/smoothstep/clamp/getFPS/...). Evaluated
// against a Context the game fills in each frame. Header-only.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace engine::ui {

struct Value {
    std::variant<double, std::string, bool> data = 0.0;

    Value() = default;
    Value(double v) : data(v) {}
    Value(int v) : data((double)v) {}
    Value(bool v) : data(v) {}
    Value(std::string v) : data(std::move(v)) {}
    Value(const char* v) : data(std::string(v)) {}

    bool isNumber() const { return std::holds_alternative<double>(data); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isBool() const { return std::holds_alternative<bool>(data); }

    double number() const {
        if (auto* d = std::get_if<double>(&data)) return *d;
        if (auto* b = std::get_if<bool>(&data)) return *b ? 1.0 : 0.0;
        try { return std::stod(std::get<std::string>(data)); } catch (...) { return 0.0; }
    }
    bool boolean() const {
        if (auto* b = std::get_if<bool>(&data)) return *b;
        if (auto* d = std::get_if<double>(&data)) return *d != 0.0;
        const auto& s = std::get<std::string>(data);
        return !s.empty() && s != "0" && s != "false";
    }
    std::string string() const {
        if (auto* s = std::get_if<std::string>(&data)) return *s;
        if (auto* b = std::get_if<bool>(&data)) return *b ? "1" : "0";
        double d = std::get<double>(data);
        if (d == std::floor(d) && std::abs(d) < 1e15)
            return std::to_string((long long)d);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.6g", d);
        return buf;
    }
};

// Frame state expressions can read. Fill what you have; rest stays 0.
struct ExpressionContext {
    double timeMs = 0.0;
    double fps = 0.0;
    double ping = 0.0;
    double velocity = 0.0;      // local player speed, units/sec
    double health = 0.0;
    double armor = 0.0;
    double virtualWidth = 640.0;
    double virtualHeight = 480.0;
    bool inGame = false;
    bool intermission = false;
    std::map<std::string, Value> variables;
    std::map<std::string, std::function<Value(const std::vector<Value>&)>> functions;
};

inline double clampd(double v, double lo, double hi) {
    if (lo > hi) std::swap(lo, hi);
    return std::clamp(v, lo, hi);
}
inline double lerpd(double a, double b, double t) { return a + (b - a) * t; }
inline double smoothstepd(double edge0, double edge1, double x) {
    if (edge0 == edge1) return x < edge0 ? 0.0 : 1.0;
    double t = clampd((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Milliseconds -> "m:ss" / "h:mm:ss"; negatives read as 0:00.
inline std::string formatTime(double ms) {
    long long total = ms <= 0 ? 0 : (long long)(ms / 1000.0);
    long long s = total % 60, m = (total / 60) % 60, h = total / 3600;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", h, m, s);
    else std::snprintf(buf, sizeof(buf), "%lld:%02lld", m, s);
    return buf;
}

// Negative start counts from the end; negative length runs to the end.
inline std::string substr(const std::string& s, double start, double len) {
    long long n = (long long)s.size();
    long long begin = start < 0 ? n + (long long)start : (long long)start;
    begin = std::clamp(begin, 0LL, n);
    long long count = len < 0 ? n - begin : (long long)len;
    count = std::clamp(count, 0LL, n - begin);
    return s.substr((size_t)begin, (size_t)count);
}

class Expression {
public:
    Expression() = default;
    explicit Expression(std::string source) : source_(std::move(source)) {}

    const std::string& source() const { return source_; }
    const std::string& error() const { return error_; }

    // nullopt on parse/eval error; error() says why.
    std::optional<Value> eval(const ExpressionContext& ctx) const {
        Parser p{source_, ctx};
        auto v = p.parseTernary();
        p.skipSpace();
        if (!v || !p.atEnd()) {
            error_ = p.error.empty() ? "trailing characters" : p.error;
            return std::nullopt;
        }
        error_.clear();
        return v;
    }

    double evalNumber(const ExpressionContext& ctx, double fallback = 0.0) const {
        auto v = eval(ctx);
        return v ? v->number() : fallback;
    }
    bool evalBool(const ExpressionContext& ctx, bool fallback = false) const {
        auto v = eval(ctx);
        return v ? v->boolean() : fallback;
    }
    std::string evalString(const ExpressionContext& ctx,
                           std::string fallback = {}) const {
        auto v = eval(ctx);
        return v ? v->string() : fallback;
    }

private:
    std::string source_;
    mutable std::string error_;

    struct Parser {
        const std::string& src;
        const ExpressionContext& ctx;
        size_t pos = 0;
        std::string error;

        bool atEnd() const { return pos >= src.size(); }
        void skipSpace() {
            while (!atEnd() && std::isspace((unsigned char)src[pos])) ++pos;
        }
        bool eat(const char* token) {
            skipSpace();
            size_t len = std::string(token).size();
            if (src.compare(pos, len, token) == 0) { pos += len; return true; }
            return false;
        }
        bool expect(char c) {
            skipSpace();
            if (!atEnd() && src[pos] == c) { ++pos; return true; }
            error = std::string("expected '") + c + "'";
            return false;
        }

        std::optional<Value> parseTernary() {
            auto cond = parseOr();
            if (!cond) return std::nullopt;
            if (!eat("?")) return cond;
            auto a = parseTernary();
            if (!a || !expect(':')) return std::nullopt;
            auto b = parseTernary();
            if (!b) return std::nullopt;
            return cond->boolean() ? a : b;
        }
        std::optional<Value> parseOr() {
            auto lhs = parseAnd();
            while (lhs && eat("||")) {
                auto rhs = parseAnd();
                if (!rhs) return std::nullopt;
                lhs = Value(lhs->boolean() || rhs->boolean());
            }
            return lhs;
        }
        std::optional<Value> parseAnd() {
            auto lhs = parseCompare();
            while (lhs && eat("&&")) {
                auto rhs = parseCompare();
                if (!rhs) return std::nullopt;
                lhs = Value(lhs->boolean() && rhs->boolean());
            }
            return lhs;
        }
        std::optional<Value> parseCompare() {
            auto lhs = parseAdd();
            if (!lhs) return std::nullopt;
            for (const char* op : {"==", "!=", "<=", ">=", "<", ">"}) {
                if (!eat(op)) continue;
                auto rhs = parseAdd();
                if (!rhs) return std::nullopt;
                std::string o = op;
                if (lhs->isString() || rhs->isString()) {
                    std::string a = lhs->string(), b = rhs->string();
                    if (o == "==") return Value(a == b);
                    if (o == "!=") return Value(a != b);
                    if (o == "<") return Value(a < b);
                    if (o == ">") return Value(a > b);
                    if (o == "<=") return Value(a <= b);
                    return Value(a >= b);
                }
                double a = lhs->number(), b = rhs->number();
                if (o == "==") return Value(a == b);
                if (o == "!=") return Value(a != b);
                if (o == "<") return Value(a < b);
                if (o == ">") return Value(a > b);
                if (o == "<=") return Value(a <= b);
                return Value(a >= b);
            }
            return lhs;
        }
        std::optional<Value> parseAdd() {
            auto lhs = parseMul();
            while (lhs) {
                if (eat("+")) {
                    auto rhs = parseMul();
                    if (!rhs) return std::nullopt;
                    lhs = (lhs->isString() || rhs->isString())
                              ? Value(lhs->string() + rhs->string())
                              : Value(lhs->number() + rhs->number());
                } else if (eat("-")) {
                    auto rhs = parseMul();
                    if (!rhs) return std::nullopt;
                    lhs = Value(lhs->number() - rhs->number());
                } else break;
            }
            return lhs;
        }
        std::optional<Value> parseMul() {
            auto lhs = parseUnary();
            while (lhs) {
                if (eat("*")) {
                    auto rhs = parseUnary();
                    if (!rhs) return std::nullopt;
                    lhs = Value(lhs->number() * rhs->number());
                } else if (eat("/")) {
                    auto rhs = parseUnary();
                    if (!rhs) return std::nullopt;
                    lhs = Value(rhs->number() == 0.0 ? 0.0
                                                     : lhs->number() / rhs->number());
                } else if (eat("%")) {
                    auto rhs = parseUnary();
                    if (!rhs) return std::nullopt;
                    lhs = Value(rhs->number() == 0.0
                                    ? 0.0
                                    : std::fmod(lhs->number(), rhs->number()));
                } else break;
            }
            return lhs;
        }
        std::optional<Value> parseUnary() {
            if (eat("!")) {
                auto v = parseUnary();
                return v ? std::optional<Value>(Value(!v->boolean())) : std::nullopt;
            }
            if (eat("-")) {
                auto v = parseUnary();
                return v ? std::optional<Value>(Value(-v->number())) : std::nullopt;
            }
            if (eat("+")) return parseUnary();
            return parsePrimary();
        }

        std::optional<Value> parsePrimary() {
            skipSpace();
            if (atEnd()) { error = "unexpected end"; return std::nullopt; }
            char c = src[pos];
            if (c == '(') {
                ++pos;
                auto v = parseTernary();
                if (!v || !expect(')')) return std::nullopt;
                return v;
            }
            if (c == '"' || c == '\'') {
                char quote = c;
                ++pos;
                std::string out;
                while (!atEnd() && src[pos] != quote) {
                    if (src[pos] == '\\' && pos + 1 < src.size()) ++pos;
                    out += src[pos++];
                }
                if (!expect(quote)) return std::nullopt;
                return Value(out);
            }
            if (std::isdigit((unsigned char)c) || c == '.') {
                size_t start = pos;
                bool dot = false;
                while (!atEnd() && (std::isdigit((unsigned char)src[pos]) ||
                                    (src[pos] == '.' && !dot))) {
                    if (src[pos] == '.') dot = true;
                    ++pos;
                }
                try { return Value(std::stod(src.substr(start, pos - start))); }
                catch (...) { error = "bad number"; return std::nullopt; }
            }
            if (std::isalpha((unsigned char)c) || c == '_') {
                size_t start = pos;
                while (!atEnd() && (std::isalnum((unsigned char)src[pos]) ||
                                    src[pos] == '_' || src[pos] == '.'))
                    ++pos;
                std::string name = src.substr(start, pos - start);
                skipSpace();
                if (!atEnd() && src[pos] == '(') {
                    ++pos;
                    std::vector<Value> args;
                    skipSpace();
                    if (!(!atEnd() && src[pos] == ')')) {
                        while (true) {
                            auto arg = parseTernary();
                            if (!arg) return std::nullopt;
                            args.push_back(*arg);
                            if (!eat(",")) break;
                        }
                    }
                    if (!expect(')')) return std::nullopt;
                    return call(name, args);
                }
                if (name == "true") return Value(true);
                if (name == "false") return Value(false);
                auto it = ctx.variables.find(name);
                if (it != ctx.variables.end()) return it->second;
                error = "unknown variable '" + name + "'";
                return std::nullopt;
            }
            error = std::string("unexpected '") + c + "'";
            return std::nullopt;
        }

        std::optional<Value> call(const std::string& name,
                                  const std::vector<Value>& a) {
            auto num = [&](size_t i, double fallback = 0.0) {
                return i < a.size() ? a[i].number() : fallback;
            };
            auto str = [&](size_t i) {
                return i < a.size() ? a[i].string() : std::string{};
            };

            // Frame / game state.
            if (name == "getFPS") return Value(ctx.fps);
            if (name == "getPing") return Value(ctx.ping);
            if (name == "getVelocity") return Value(ctx.velocity);
            if (name == "getHealth") return Value(ctx.health);
            if (name == "getArmor") return Value(ctx.armor);
            if (name == "getTime") return Value(ctx.timeMs);
            if (name == "virtualWidth") return Value(ctx.virtualWidth);
            if (name == "virtualHeight") return Value(ctx.virtualHeight);
            if (name == "screenAspect")
                return Value(ctx.virtualHeight == 0 ? 0.0
                                                    : ctx.virtualWidth / ctx.virtualHeight);
            if (name == "inGame") return Value(ctx.inGame);
            if (name == "isIntermission") return Value(ctx.intermission);

            // Math.
            if (name == "lerp") return Value(lerpd(num(0), num(1), num(2)));
            if (name == "smoothstep")
                return Value(smoothstepd(num(0), num(1), num(2)));
            if (name == "clamp") return Value(clampd(num(0), num(1), num(2)));
            if (name == "min") return Value(std::min(num(0), num(1)));
            if (name == "max") return Value(std::max(num(0), num(1)));
            if (name == "abs") return Value(std::abs(num(0)));
            if (name == "floor") return Value(std::floor(num(0)));
            if (name == "ceil") return Value(std::ceil(num(0)));
            if (name == "round") return Value(std::round(num(0)));
            if (name == "sqrt") return Value(std::sqrt(std::max(0.0, num(0))));
            if (name == "pow") return Value(std::pow(num(0), num(1)));
            if (name == "sin") return Value(std::sin(num(0)));
            if (name == "cos") return Value(std::cos(num(0)));
            if (name == "fract") return Value(num(0) - std::floor(num(0)));

            // Strings.
            if (name == "formatTime") return Value(formatTime(num(0)));
            if (name == "substr") return Value(substr(str(0), num(1), num(2, -1)));
            if (name == "strcat") {
                std::string out;
                for (auto& v : a) out += v.string();
                if (out.size() > 255) out.resize(255);
                return Value(out);
            }
            if (name == "strlen") return Value((double)str(0).size());
            if (name == "toupper" || name == "tolower") {
                std::string s = str(0);
                for (char& ch : s)
                    ch = (char)(name == "toupper"
                                    ? std::toupper((unsigned char)ch)
                                    : std::tolower((unsigned char)ch));
                return Value(s);
            }

            auto it = ctx.functions.find(name);
            if (it != ctx.functions.end()) return it->second(a);
            error = "unknown function '" + name + "'";
            return std::nullopt;
        }
    };
};

inline std::optional<Value> evalExpression(const std::string& source,
                                           const ExpressionContext& ctx) {
    return Expression(source).eval(ctx);
}

} // namespace engine::ui
