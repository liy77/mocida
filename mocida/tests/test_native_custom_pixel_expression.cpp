#include "../src/native/scene3d/custom_pixel_expression.hpp"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::fputs(message, stderr);
        std::fputc('\n', stderr);
        std::exit(1);
    }
}

bool accepts(std::string_view expression) {
    try {
        mocida3d::validateCustomPixelExpression(expression);
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
}
} // namespace

int main() {
    for (const auto expression : {"color.bgr", "saturate(float3(uv.xy, alpha))",
             "lerp(color, 1.0 - color, frac(uv.x * 4e+0))", "  float3(.5, 1.e-2, 0.1F)\r\n",
             "float3(color.r, color.g, dot(uv, uv))"})
        require(accepts(expression), expression);

    for (const auto expression : {"", " \r\n", "#include \"other.hlsl\"", "color /* test */",
             "color // hidden", "color; return 1", "color) + (color", "color = 1", "++color",
             "color--", "texture.Sample(sampler, uv).rgb", "while(true)", "input.shade",
             "color.garbage", "color.xg", "1e+q", "color \\\n# define color 0"})
        require(!accepts(expression), expression);

    require(!accepts(std::string_view("color\0hidden", 12)), "NUL accepted");
    require(!accepts(std::string(1025, '1')), "oversized source accepted");
    require(!accepts(std::string(25, '(') + "color" + std::string(25, ')')), "too-deep source accepted");
}
