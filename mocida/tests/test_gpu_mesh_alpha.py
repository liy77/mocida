"""Exercise the upstream GPU mesh alpha pass against its compiled shaders.

Run from mocida/ with MOCIDA_TEST_LIBRARY pointing to mocida.dll and its SDL
DLLs discoverable. Requires a working SDL GPU device with SPIR-V support.
"""
import ctypes as c
import os
from pathlib import Path

library = Path(os.environ["MOCIDA_TEST_LIBRARY"]).resolve()
if os.name == "nt":
    os.add_dll_directory(str(library.parent))
    sdl = c.CDLL(str(library.parent / "SDL3.dll"))
else:
    sdl = c.CDLL("libSDL3.so")
sdl.SDL_Init.argtypes = [c.c_uint32]
sdl.SDL_Init.restype = c.c_bool
sdl.SDL_GetError.restype = c.c_char_p
assert sdl.SDL_Init(0x20)
mocida = c.CDLL(str(library))
mocida.UIGpuMesh_Ensure.restype = c.c_void_p
mocida.UIGpuMesh_IsReady.argtypes = [c.c_void_p]
mocida.UIGpuMesh_UsesMaterialPipeline.argtypes = [c.c_void_p]
mocida.UIGpuMesh_AtlasTile.argtypes = [c.c_void_p, c.c_int, c.POINTER(c.c_float)]
mocida.UIGpuMesh_RasterScreenTrisAlpha.argtypes = [
    c.c_void_p, c.POINTER(c.c_uint32), c.c_int, c.c_int,
    c.POINTER(c.c_float), c.c_int, c.c_int, c.c_float, c.POINTER(c.c_float),
]
mocida.UIGpuMesh_RasterScreenTrisAlpha.restype = c.c_int
gpu = mocida.UIGpuMesh_Ensure()
assert gpu and mocida.UIGpuMesh_IsReady(gpu)
assert mocida.UIGpuMesh_UsesMaterialPipeline(gpu), "material pipeline required"
tile = (c.c_float * 4)()
mocida.UIGpuMesh_AtlasTile(gpu, 0, tile)
width = height = 256
frame = (c.c_float * 12)(0, 0, 10, 1, 0, 0, 0, 0, 0, 0, 0, 0)


def triangle(rgb, z, left, top, opacity=None):
    result = []
    for dx, dy in ((4, 4), (124, 4), (64, 124)):
        x, y = left + dx, top + dy
        rough = 0.5 if opacity is None else -(1 + round(opacity * 255) + 0.25)
        result.extend([x, y, z, *rgb, .5, .5, *tile, 0, 0, 0, 0,
                       0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, rough])
    assert len(result) == 3 * 29
    return result


def render(vertices, opaque_vertices):
    out = (c.c_uint32 * (width * height))()
    data = (c.c_float * len(vertices))(*vertices)
    ok = mocida.UIGpuMesh_RasterScreenTrisAlpha(
        gpu, out, width, height, data, len(vertices) // 29,
        opaque_vertices, 1000., frame,
    )
    assert ok, sdl.SDL_GetError()
    data = bytes(memoryview(out).cast("B"))
    if not any(data):
        raise RuntimeError("GPU readback returned an empty image")
    return [data[4 * (y * width + x):][:4] for x, y in ((64, 50), (192, 50), (64, 178), (192, 178))]


red, blue, blend, occluded = render(
    triangle((1., 0., 0.), .3, 0, 0)
    + triangle((0., 0., 1.), .7, 128, 0)
    + triangle((1., 0., 0.), .3, 0, 128)
    + triangle((1., 0., 0.), .3, 128, 128)
    + triangle((0., 0., 1.), .7, 0, 128, .5)
    + triangle((0., 0., 1.), .1, 128, 128, .5), 12)
assert red != blue, (red, blue)
for actual, a, b in zip(blend[:3], red[:3], blue[:3]):
    assert abs(actual - (a + b) / 2) < 12, (red, blue, blend)
assert all(abs(a - b) < 3 for a, b in zip(occluded[:3], red[:3])), (red, occluded)
print("GPU alpha blending and opaque depth occlusion verified", tuple(red), tuple(blue), tuple(blend))
