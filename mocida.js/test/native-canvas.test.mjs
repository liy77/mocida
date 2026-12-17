import { test } from "node:test";
import assert from "node:assert/strict";
import { NativeCanvas, nativeCanvasBackend } from "mocida.js/canvas";

const win = process.platform === "win32" && process.env.MOCIDA_TEST_IN_PROCESS_UI === "win32";
test("the Direct2D painter draws real clipped geometry, text and alpha into owned bytes", {
  skip: !win,
}, () => {
  assert.equal(nativeCanvasBackend(), "direct2d");
  const canvas = new NativeCanvas();
  try {
    let stale;
    const w = 160, h = 100;
    const pixels = canvas.render({ width: w, height: h, clear: 0x000080ff }, (painter) => {
      assert.equal(painter.width, w);
      stale = painter;
      painter.fillRect(-5, 3, 20, 15, 0xff0000ff);
      painter.fillCircle(50, 40, 12, 0x00ff00ff);
      painter.fillPolygon([{ x: 86, y: 12 }, { x: 126, y: 12 }, { x: 120, y: 48 }, { x: 108, y: 22 }, { x: 86, y: 48 }], 0xffff00ff);
      painter.drawText("Café", { x: 5, y: 60, size: 22, family: "Arial", color: 0xffffffff });
      painter.fillRect(135, 5, 15, 15, 0xff000080);
      assert.throws(() => canvas.render({ width: 10, height: 10 }, () => {}), /already painting/);
      assert.throws(() => painter.fillPolygon([{ x: 0, y: 0 }], 0), /points/);
    });
    const pixel = (x, y) => [...pixels.subarray((y * w + x) * 4, (y * w + x) * 4 + 4)];
    assert.equal(pixels.length, w * h * 4);
    assert.deepEqual(pixel(0, 6), [255, 0, 0, 255]);
    assert.deepEqual(pixel(50, 40), [0, 255, 0, 255]);
    assert.deepEqual(pixel(111, 17), [255, 255, 0, 255]);
    assert.deepEqual(pixel(25, 5), [0, 0, 128, 255]);
    assert.ok(pixel(140, 10)[0] >= 127 && pixel(140, 10)[0] <= 129);
    let white = 0;
    for (let y = 60; y < 89; ++y) for (let x = 5; x < 90; ++x)
      if (pixel(x, y).join() === "255,255,255,255") white++;
    assert.ok(white > 15, "DirectWrite should produce actual text pixels");
    assert.throws(() => stale.fillRect(0, 0, 2, 2, 0), /frame expired/);
    const resized = canvas.render({ width: 42, height: 23, clear: 0x000000ff }, () => {});
    assert.equal(resized.length, 42 * 23 * 4);
    assert.deepEqual(pixel(50, 40), [0, 255, 0, 255], "next render cannot alias prior RGBA");
    const problem = new Error("frame callback");
    assert.throws(() => canvas.render({ width: 10, height: 10 }, () => { throw problem; }), (error) => error === problem);
    assert.throws(() => canvas.render({ width: 10, height: 10 }, async () => {}), /synchronous/);
  } finally { canvas.close(); }
  assert.throws(() => canvas.render({ width: 10, height: 10 }, () => {}), /closed/);
});

test("a platform without the painter does not pretend to render offscreen native pixels", {
  skip: process.platform === "win32",
}, () => {
  assert.equal(nativeCanvasBackend(), "none");
  assert.throws(() => new NativeCanvas(), /not available/);
});
