#pragma once

#include <d3dcompiler.h>
#include <wrl/client.h>

#include "custom_pixel_expression.hpp"

namespace mocida3d {

// Keep vertex transforms, textures, alpha testing, depth and blending owned by
// the renderer. Only the straight RGB value is authored by this expression.
inline Microsoft::WRL::ComPtr<ID3DBlob> compileCustomPixelD3D12(
    std::string_view expression, std::string_view meshSource, const char* entry = "fragMain") {
    validateCustomPixelExpression(expression);
    std::string shader =
        "#define MOCIDA_CUSTOM_PIXEL 1\n"
        "#line 1 \"scene3d-pixel-expression.hlsl\"\n"
        "float3 mocidaCustomPixel(float3 color, float2 uv, float alpha) { return (\n";
    shader.append(expression);
    shader += "\n); }\n#line 1 \"mesh.hlsl\"\n";
    shader.append(meshSource);

    Microsoft::WRL::ComPtr<ID3DBlob> code, messages;
    const auto result = D3DCompile(shader.data(), shader.size(), "scene3d-pixel-expression.hlsl",
        nullptr, nullptr, entry, "ps_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
    if (FAILED(result)) {
        std::string detail = "D3D12 Scene3D pixel expression failed to compile";
        if (messages && messages->GetBufferSize()) {
            const auto message = static_cast<const char*>(messages->GetBufferPointer());
            // FXC diagnostics often include a trailing NUL; do not assume it.
            const std::string_view diagnostic(message, messages->GetBufferSize());
            detail += ": ";
            detail.append(diagnostic.substr(0, diagnostic.find('\0')).substr(0, 768));
        }
        throw std::invalid_argument(detail);
    }
    return code;
}

} // namespace mocida3d
