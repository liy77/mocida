#pragma once

#include <d3dcompiler.h>
#include <wrl/client.h>

#include "custom_pixel_expression.hpp"

namespace mocida3d {

enum class CustomShaderStage { Vertex, Pixel };
constexpr std::size_t customShaderProgramLimit = 16 * 1024;

namespace custom_shader_detail {

inline Microsoft::WRL::ComPtr<ID3DBlob> compile(std::string_view shader,
    const char* sourceName, const char* entry, const char* profile, const char* failure) {
    Microsoft::WRL::ComPtr<ID3DBlob> code, messages;
    // In particular, nullptr is not D3D_COMPILE_STANDARD_FILE_INCLUDE.
    // Never allow this compiler invocation to read additional files.
    const auto result = D3DCompile(shader.data(), shader.size(), sourceName,
        nullptr, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
    if (FAILED(result)) {
        std::string detail = failure;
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

inline void validateProgramSource(std::string_view program) {
    if (program.empty() || program.size() > customShaderProgramLimit)
        throw std::invalid_argument("Scene3D shader program must contain 1..16384 bytes");
    bool any = false;
    for (const unsigned char c : program) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        if (c < 32 || c > 126)
            throw std::invalid_argument("Scene3D shader program requires ASCII HLSL source");
        any = true;
    }
    if (!any) throw std::invalid_argument("Scene3D shader program cannot be blank");
}

} // namespace custom_shader_detail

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
    return custom_shader_detail::compile(shader, "scene3d-pixel-expression.hlsl",
        entry, "ps_5_1", "D3D12 Scene3D pixel expression failed to compile");
}

// Full HLSL for trusted local projects. The program defines one of the hooks
// below, and may declare its own functions/structs or use control flow. Keep
// the renderer's entry point and bindings, so asset and material passes retain
// their meaning. User macros cannot affect the earlier embedded shader.
inline Microsoft::WRL::ComPtr<ID3DBlob> compileCustomProgramD3D12(
    std::string_view program, std::string_view meshSource, CustomShaderStage stage) {
    custom_shader_detail::validateProgramSource(program);
    const bool vertex = stage == CustomShaderStage::Vertex;
    const char* sourceName = vertex ? "scene3d-vertex-program.hlsl" : "scene3d-pixel-program.hlsl";
    std::string shader = vertex
        ? "#define MOCIDA_CUSTOM_VERTEX_PROGRAM 1\n"
          "float4 mocidaCustomVertex(float4 clipPosition, float3 xyz, float3 rgb, float2 uv);\n"
        : "#define MOCIDA_CUSTOM_PIXEL_PROGRAM 1\n"
          "float3 mocidaCustomPixel(float3 color, float2 uv, float alpha);\n";
    shader.reserve(shader.size() + meshSource.size() + program.size() + 96);
    shader += "#line 1 \"mesh.hlsl\"\n";
    shader.append(meshSource);
    shader += "\n#line 1 \"";
    shader += sourceName;
    shader += "\"\n";
    shader.append(program);
    shader += '\n';
    return custom_shader_detail::compile(shader, sourceName,
        vertex ? "vertMain" : "fragMain", vertex ? "vs_5_1" : "ps_5_1",
        vertex ? "D3D12 Scene3D vertex program failed to compile"
               : "D3D12 Scene3D pixel program failed to compile");
}

} // namespace mocida3d
