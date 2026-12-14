# Directional virtual shadows in Scene3D

Set `MOCIDA_VSM` before initializing the GPU mesh pass. The Vulkan material
renderer loads the SPIR-V files from `assets/shaders`. On Windows, set
`MOCIDA_REQUIRE_RENDERER=vulkan` if SDL selects a different driver.

| MOCIDA_VSM | Physical atlas | Detail tile | Root |
| --- | --- | --- | --- |
| unset or 0 | Existing baked shadows | — | — |
| 1 | 2560 × 2560 | 512 × 512 | 1536 × 1536 |
| 2 | 3840 × 3840 | 768 × 768 | 2304 × 2304 |

Each frame uses one R16F atlas and a matching depth target. With D32 depth
these occupy about 38 MiB and 84 MiB for modes 1 and 2 respectively, before
driver overhead and geometry buffers. Missing sun shaders or allocation
failures leave the baked path available. Software rendering is unchanged.

## Integration

The page planner in `src/uikit/mocida_vsm.h` and the lookup and filtering
code in `assets/shaders/virtual_shadow.glsl` come from NeverSent. Keep these
two files synchronized with the game. The physical atlas reserves its upper
left 3 × 3 tiles for a continuous root. A packed table maps selected cells of
16 × 16 and 8 × 8 virtual grids into the remaining 16 tiles. Each detail tile
has an eight-texel guard band. The shader blends down to coarser pages near
edges and falls back to the root when a cell is absent.

Scene3D supplies the camera, projection and daylight hour to the planner.
The adapter uses centimetres and positive Y down. FPS views use the outdoor
volume. Other cameras use the shorter indoor volume. Level-specific room
coordinates stay in the game. The toolkit streams world positions once per
frame before drawing the camera pass, including off-camera meshes. Visible
meshes with `castsShadow` set cast opaque triangle silhouettes. Set this flag
to zero for transparent cards that should not cast solid shadows. The adapter
culls mesh bounds per page and draws consecutive ranges together. It
rebuilds the atlas on each frame without reading shadow data back to the CPU.

## Build and verify

Keep the compiled material and sun shaders together. Rebuild from the
`mocida/assets/shaders` directory using the Vulkan SDK tools in PowerShell.

```powershell
foreach ($shader in 'sun_vsm.vert','sun_vsm.frag','mesh_material.vert','mesh_material_revz.vert','mesh_material.frag','mesh_material_revz.frag') {
    glslc -O -I . $shader -o "$shader.spv"
    if ($LASTEXITCODE) { throw $shader }
    spirv-val "$shader.spv"
    if ($LASTEXITCODE) { throw $shader }
}
```

Configure with `MOCIDA_BUILD_TESTS=ON`, build `test_virtual_shadows` and run
it from the `mocida` directory. Pass `--plan-only` for CPU-only checks of
page packing, overlap culling and camera rotation. The full test also renders
an off-camera caster on Vulkan, checks receiver pixels with all three modes
and verifies root fallback and shadow removal. A Scene3D check measures the
projected shadow on a large receiver without authored normals.
