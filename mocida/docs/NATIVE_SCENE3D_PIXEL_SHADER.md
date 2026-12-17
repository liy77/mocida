# Direct3D 12 Scene3D pixel expressions

The SDL-free Win32 Scene3D host accepts an optional, literal
`pixelShader: "assets/effect.hlsl"` property. The file is an ASCII HLSL
**expression**, not a complete HLSL shader program. Strict native mode does
not silently replace it with the built-in shader on errors or on other
graphics backends. See [the native MUI fixture](../../mui/examples/native_scene3d_pixel.mui).

An expression receives `color` (the scene renderer's default straight RGB),
`uv` (the normalized texture-atlas coordinates used by the GPU), and
`alpha` (the resolved material alpha). Return an RGB value, for example:

```hlsl
lerp(color, color.bgr, saturate(uv.x * 2.0))
```

The clear color, vertex transform, depth, alpha testing and blending stay
under the renderer's control. The same expression applies to each fragment
that survives the scene's material rules. Use this path for effects such as
swizzles, tinting, gradients or procedural RGB masks. It is not a port of
arbitrary SDL GLSL shaders, custom uniforms, additional textures, lighting
passes or vertex shaders.

Shader assets must be document-relative and resolve inside the document
directory. Maximum size is 1024 bytes and nesting is limited to 24 levels.
The accepted tokens are decimal literals, operators `+ - * /`, parentheses,
commas, vector swizzles, float/vector constructors and a bounded allow list
of numeric HLSL intrinsics. Statements, loops, directives, includes, comments
and resource access are not supported. A shader compiler error is an error,
not a fallback. The built-in shader remains the default without this property.
