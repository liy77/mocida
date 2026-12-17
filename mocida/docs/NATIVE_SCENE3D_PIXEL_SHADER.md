# Direct3D 12 Scene3D shaders

The SDL-free Win32 Scene3D host can load separate local HLSL vertex and
pixel programs through the literal `vertexProgram: "assets/vertex.hlsl"`
and `pixelProgram: "assets/pixel.hlsl"` properties. Either stage can be
omitted to use its built-in shader. A supplied file defines the appropriate
hook below and can have HLSL helper functions, structs, conditionals and
loops. See [the program example](../../mui/examples/native_scene3d_programs.mui)
and the associated
[vertex](../../mui/examples/assets/native_scene3d_vertex_program.hlsl) and
[pixel](../../mui/examples/assets/native_scene3d_pixel_program.hlsl) assets.

## Program hooks

Vertex programs run after the renderer projects the mesh or billboard into
Direct3D clip coordinates. Return a new clip-space position. `localPosition`
is the uploaded position (world coordinates for a mesh, local offsets for
a billboard). `color` is the uploaded vertex RGB and `uv` is the atlas UV.
For example, moving by a fixed fraction of the screen width in perspective
requires multiplying the offset by the homogeneous `w`:

```hlsl
float4 mocidaCustomVertex(float4 clipPosition, float3 localPosition, float3 color, float2 uv) {
    clipPosition.x += 0.16 * clipPosition.w;
    return clipPosition;
}
```

Pixel programs receive `color` (the renderer's default straight RGB),
`uv` (the atlas coordinates), and `alpha` (the resolved material alpha).
Return RGB; the renderer clamps it, preserves material alpha and owns the
blend/depth state. A full pixel program can use HLSL `clip` or `discard` to
remove additional fragments, but cannot restore any clipped by the material
or write a different output alpha. See the pixel asset above for an example
using a helper function and a loop.

```hlsl
float3 mocidaCustomPixel(float3 color, float2 uv, float alpha) {
    return lerp(color, color.bgr, alpha);
}
```

This is programmable vertex/pixel shading (Shader Model 5.1), not an
automatic GLSL translation or a replacement for the renderer's input
layout, render targets, samplers, root signature, or subsequent render
passes. New resource bindings do not fit the fixed root signature. A
vertex hook does not change the sort anchor used for blended objects:
large GPU-only offsets can invalidate the CPU's back-to-front ordering.

## Trust and errors

Use full programs only with **trusted local projects**. Shader code can be
expensive to compile or run, and arbitrary loops can hang rendering. Programs
must be ASCII and at most 16 KiB per stage. Paths must be document-relative
and resolve inside the document directory. The compiler has no include
resolver, so `#include` cannot read other files. Vulkan and Metal do not
compile these HLSL programs. Strict native mode surfaces an unsupported
backend, missing hook, compiler error, or incompatible pipeline instead of
silently replacing the authored stage with a stock shader.

The C API `UINative3D_SetShaderProgram` selects the vertex or pixel stage
independently; a successful null/zero call restores only that stage. A
failed replacement does not discard the previously active shaders.

## Bounded RGB expressions

For simpler effects, `pixelShader: "assets/expression.hlsl"` is the original,
more restrictive option. It cannot be combined with `pixelProgram`. The
file contains an ASCII RGB **expression**, not a function definition, and
receives the same `color`, `uv`, and `alpha` values:

```hlsl
lerp(color, color.bgr, saturate(uv.x * 2.0))
```

Expressions are limited to 1024 bytes and 24 levels of nesting. Accepted
tokens include decimals, arithmetic operators, parentheses, commas,
swizzles, float/vector constructors, and a small list of numeric intrinsics.
Statements, loops, directives, includes, comments and resource access are
not supported in this mode. See
[the expression example](../../mui/examples/native_scene3d_pixel.mui).
