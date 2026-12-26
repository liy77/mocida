# Scene3D reflection rays

Register the static scene on the render thread with UIGpuMesh_SetRayScene(items, count).
Each primitive has eight floats in world space. Supply min XYZ, max XYZ, a positive
material ID and shape 0 (box) or 1 (inscribed ellipsoid). The stock shader uses an
RGB888 value for the ID. Zero primitives release the scene. Invalid bounds, a
non-finite value, or more than 240 primitives return 0 without replacing the scene.

Call UIGpuMesh_SetRayTracing(1) after registration. The MUI runtime also accepts
setSceneRayTracing(true) and setSceneRayTracing(false) as app commands.
The setting starts off. The current scene is shared by the renderer. Re-register
when the world changes and clear with UIGpuMesh_SetRayScene(NULL, 0) on unload.

The fragment shader traces one reflected ray through a stackless BVH on glossy
materials. It uses the existing reflection probe on a miss. Low-roughness,
nonmetallic floors receive waves from up to four recent steps and landings.
World units for waves are centimetres. The shader uses no hardware DXR calls.

Ship the DLL and matching mesh_material and mesh_material_revz binaries together.
The existing fragment block has a count/time/floor header followed by 958 vec4s
and four impact records. The game-specific renderer has a different frame prefix.
Test ray_scene.inc by compiling tests/test_ray_scene.c as C11 and running it.
