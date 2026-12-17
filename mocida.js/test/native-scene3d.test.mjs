import { test } from "node:test";
import assert from "node:assert/strict";
import { NativeScene3D, nativeScene3DBackend } from "mocida.js/scene3d";

const expected = process.env.MOCIDA_TEST_IN_PROCESS_3D;
const clear = [16, 25, 41, 255];
const view = { x: 0, y: 0, z: 0, yaw: 0, pitch: 0, verticalFov: 60, nearZ: 0.2, farZ: 30 };
const tri = new Float32Array([
  -1, 1, -3, 1, 0, 0, 0, 1,
   1, 1, -3, 1, 0, 0, 1, 1,
   0,-1, -3, 1, 0, 0, 0.5, 0,
]);

test("an appearance-only addon never silently substitutes a GPU", { skip: !!expected }, () => {
  if (nativeScene3DBackend() === "none") assert.throws(() => new NativeScene3D(), /not built/);
});

test("native GPU triangle, texture, camera, MSAA and owned readback", { skip: !expected }, () => {
  assert.equal(nativeScene3DBackend(), expected);
  const scene = new NativeScene3D();
  try {
    assert.ok(scene.adapter.length > 0);
    assert.throws(() => scene.render({ width: 160, height: 100, camera: view, clear }), /Missing mesh/);
    assert.throws(() => scene.upload({ vertices: tri, indices: Uint32Array.of(0, 1, 8) }), /Index outside mesh/);
    scene.upload({ vertices: tri, indices: Uint32Array.of(0, 1, 2) });
    const w = 160, h = 100;
    const frame = (camera = view) => scene.render({ width: w, height: h, camera, clear });
    const first = frame();
    const offset = (Math.floor(h / 2) * w + Math.floor(w / 2)) * 4;
    assert.equal(first.length, w * h * 4);
    assert.deepEqual([...first.subarray(offset, offset + 4)], [255, 0, 0, 255]);
    assert.deepEqual([...first.subarray(0, 4)], clear);
    const moving = frame({ ...view, x: 1.5 });
    assert.notDeepEqual(moving, first);
    first[offset] = 0;
    assert.equal(frame()[offset], 255, "output owns its bytes, not the renderer's cache");

    if (scene.supportsSamples(4)) {
      scene.setSamples(4);
      const resolved = frame();
      assert.notDeepEqual(resolved, frame({ ...view, x: 1.5 }));
      assert.ok(resolved.some((value, index) => index % 4 === 0 && value > clear[0] && value < 255));
    }
    scene.upload({ vertices: tri, indices: Uint32Array.of(0, 1, 2),
      texture: { width: 1, height: 1, rgba: Uint8Array.of(128, 255, 255, 255) } });
    const red = frame()[offset];
    // The production shader applies contrast/desaturation to non-white atlas texels.
    assert.ok(red >= 117 && red <= 121, `textured red channel was ${red}`);
    assert.throws(() => scene.render({ width: 8192, height: 8192, camera: view, clear }), /extent/);
    const shared = new Uint32Array(new SharedArrayBuffer(12));
    assert.throws(() => scene.upload({ vertices: tri, indices: shared }), /non-shared/);
  } finally { scene.close(); }
  scene.close();
  assert.throws(() => scene.render({ width: 160, height: 100, camera: view, clear }), /closed/);
});
