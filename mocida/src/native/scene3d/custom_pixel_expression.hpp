#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mocida3d {

constexpr std::size_t customPixelExpressionLimit = 1024;

namespace custom_pixel_detail {
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

inline bool knownIdentifier(std::string_view name) {
    constexpr std::string_view allowed[] = {
        "color", "uv", "alpha", "float", "float2", "float3", "float4",
        "abs", "acos", "asin", "atan", "atan2", "ceil", "clamp", "cos", "cross",
        "degrees", "distance", "dot", "exp", "exp2", "floor", "fmod", "frac",
        "length", "lerp", "log", "log2", "max", "min", "normalize", "pow",
        "radians", "reflect", "rsqrt", "saturate", "sign", "sin", "smoothstep",
        "sqrt", "step", "tan", "trunc",
    };
    for (const auto item : allowed)
        if (name == item) return true;
    return false;
}

inline bool isSwizzle(std::string_view name) {
    if (name.empty() || name.size() > 4) return false;
    for (const auto alphabet : {std::string_view{"xyzw"}, std::string_view{"rgba"}}) {
        if (name.find_first_not_of(alphabet) == std::string_view::npos) return true;
    }
    return false;
}
} // namespace custom_pixel_detail

// The token allow list has no statement/declaration syntax, comments, macros,
// compilation includes, or resource names. The HLSL compiler still checks
// expression grammar, types, intrinsic overloads and numeric limits.
inline void validateCustomPixelExpression(std::string_view expression) {
    using namespace custom_pixel_detail;
    if (expression.empty() || expression.size() > customPixelExpressionLimit)
        throw std::invalid_argument("Scene3D pixel expression must contain 1..1024 bytes");
    unsigned depth = 0;
    bool any = false;
    bool afterDot = false;
    for (std::size_t i = 0; i < expression.size();) {
        const auto c = expression[i];
        if (space(c)) {
            ++i;
            continue;
        }
        any = true;
        const char next = i + 1 < expression.size() ? expression[i + 1] : '\0';
        if (letter(c)) {
            const auto start = i++;
            while (i < expression.size() && (letter(expression[i]) || digit(expression[i]))) ++i;
            const auto ident = expression.substr(start, i - start);
            if (!(afterDot ? isSwizzle(ident) : knownIdentifier(ident)))
                throw std::invalid_argument("Unsupported Scene3D pixel identifier: " + std::string(ident));
            afterDot = false;
            continue;
        }
        if (afterDot)
            throw std::invalid_argument("Scene3D pixel member access requires a vector swizzle");
        if (digit(c) || (c == '.' && digit(next))) {
            while (i < expression.size() && digit(expression[i])) ++i;
            if (i < expression.size() && expression[i] == '.') {
                ++i;
                while (i < expression.size() && digit(expression[i])) ++i;
            }
            if (i < expression.size() && (expression[i] == 'e' || expression[i] == 'E')) {
                ++i;
                if (i < expression.size() && (expression[i] == '+' || expression[i] == '-')) ++i;
                const auto start = i;
                while (i < expression.size() && digit(expression[i])) ++i;
                if (start == i) throw std::invalid_argument("Invalid Scene3D pixel decimal exponent");
            }
            if (i < expression.size() && (expression[i] == 'f' || expression[i] == 'F')) ++i;
            continue;
        }
        if (c == '(') {
            if (++depth > 24)
                throw std::invalid_argument("Scene3D pixel expression nesting exceeds 24 levels");
        } else if (c == ')') {
            if (depth == 0)
                throw std::invalid_argument("Unbalanced Scene3D pixel expression parentheses");
            --depth;
        } else if (c == '.') {
            afterDot = true;
        } else if ((c == '/' && (next == '/' || next == '*')) || (c == '*' && next == '/') ||
                   (c == '+' && next == '+') || (c == '-' && next == '-') ||
                   std::string_view{"+-*/,"}.find(c) == std::string_view::npos) {
            throw std::invalid_argument("Unsupported character or operator in Scene3D pixel expression");
        }
        ++i;
    }
    if (!any || depth || afterDot)
        throw std::invalid_argument("Incomplete Scene3D pixel expression");
}

} // namespace mocida3d
