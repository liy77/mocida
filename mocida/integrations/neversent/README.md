# NeverSent rendering integration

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
