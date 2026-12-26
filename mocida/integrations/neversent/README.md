# NeverSent rendering integration

## Mesh storage

The perspective renderer accepts 8,192 mesh handles per scene. Pages of
128 descriptors keep pointers stable when a scene grows. Frame scratch
belongs to the scene and grows to its high-water mark. Geometry, textures,
visible triangles and draw submission still have their own costs.

The game's pinned QHD source uses `large_scene.patch` after the other
renderer and weld cache changes. The game CMake hook applies its copy to
a build-local pair of files, then compiles that version of scene3d.c.
The QHD renderer builds one ordered list of visible and prefetch meshes.
The six subsequent passes use this list, preserving the original mesh IDs,
glass order and prefetch rules. See `tests/test_scene3d_mesh_capacity.c`
for the handle lifetime and boundary test.

The generic renderer includes conservative pose culling and an optional opaque
depth pass. Set MOCIDA_DEPTH_PREPASS=1 to test the built-in opaque material.
Leave this off for custom fragment programs that discard pixels or change depth
unless the coverage shader implements the same rules.

The game uses a separate pinned QHD source tree with a different camera layout,
skin data, ray scene and render targets. Apply renderer.patch only to that QHD
base with the scene antialiasing changes. This is the same patch as
scripts/mocida_ray_scene.patch in NeverSent. Use the game's
scripts/rebuild_reflections.ps1 for an existing installation. It recognizes
both a clean base and the previous wet reflections revision.

The two fog sources here mirror the game shaders. Compile the volume and both
material passes together with the game script scripts/build_visibility.ps1.
The host, DLL and compiled shaders must use matching layouts. Test the generic
build with tests/test_scene_aa.c and the game with scripts/bench_visibility.cjs.

## Geometry and materials

The combined renderer.patch now includes the changes from NeverSent's
mocida_paving.patch. The incremental patch applies to the visibility revision.
Both paths keep original triangle order. Static opaque meshes use indices
only when exact matches save at least 20% of vertex records. Glass keeps
its triangle identity for sorting. Set MOCIDA_INDEX_STATIC=0 before loading
a scene to compare with the non-indexed path.

MOCIDA_FRAME_PHASES=1 samples batches of 120 frames in the generic and QHD
renderers. Render and present durations are CPU wall-clock intervals.
The present interval can include queue backpressure and compositor work.
For the QHD variant the log also counts submitted corners and stored vertices.
The material shaders need paving.glsl from the matching game revision.
