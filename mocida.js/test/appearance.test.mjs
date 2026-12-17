import { test } from "node:test";
import assert from "node:assert/strict";

import { getAppearancePalette, renderBackdrop, sampleBackdrop } from "mocida.js";

const rgb = (c) => [(c >>> 16) & 255, (c >>> 8) & 255, c & 255, 255];

test("the shipped light and dark palettes come from the desktop core", () => {
  const light = getAppearancePalette();
  const dark = getAppearancePalette("dark");
  assert.equal(light.paper, 0xf5f7fa);
  assert.equal(light.ink, 0x182436);
  assert.equal(light.accent, 0x2d56be);
  assert.equal(dark.paper, 0x0f1723);
  assert.equal(dark.ink, 0xf1f5fb);
  assert.equal(dark.accent, 0x8aaaff);
  assert.equal(Object.keys(light).length, 16);
  assert.throws(() => getAppearancePalette("unknown"), TypeError);
});

test("native glass and metal samples vary, while reduced transparency is exact", () => {
  const paper = getAppearancePalette("dark").paper;
  const values = [];
  for (const material of ["liquid-glass", "liquid-metal"]) {
    const opts = { material, paper };
    const sample = sampleBackdrop(0.1, 0.2, opts);
    assert.notEqual(sample, sampleBackdrop(0.5, 0.7, opts));
    assert.notEqual(sample, paper);
    values.push(sample);
    assert.equal(sampleBackdrop(0.1, 0.2, { ...opts, reducedTransparency: true }), paper);
  }
  assert.notEqual(...values);
  assert.equal(sampleBackdrop(0.5, 0.5, { material: "none", paper }), paper);
});

test("native tiles return tightly packed RGBA in the caller's array", () => {
  const options = { material: "liquid-metal" };
  const tile = renderBackdrop(5, 3, options);
  assert.ok(tile instanceof Uint8Array);
  assert.equal(tile.byteLength, 5 * 3 * 4);
  for (let y = 0; y < 3; y++) {
    for (let x = 0; x < 5; x++) {
      const i = (y * 5 + x) * 4;
      assert.deepEqual(Array.from(tile.subarray(i, i + 4)), rgb(sampleBackdrop(x / 4, y / 2, options)));
    }
  }
  assert.deepEqual(Array.from(renderBackdrop(1, 1, options)), rgb(sampleBackdrop(0.5, 0.5, options)));
  tile[0] ^= 255;
  assert.notEqual(tile[0], renderBackdrop(5, 3, options)[0]);
});

test("untrusted numeric inputs and oversized tiles fail before allocating", () => {
  const options = { material: "liquid-glass" };
  for (const x of [NaN, Infinity, -0.1, 1.1]) {
    assert.throws(() => sampleBackdrop(x, 0.5, options), RangeError);
  }
  for (const paper of [-1, 0x1000000, 3.5]) {
    assert.throws(() => sampleBackdrop(0.5, 0.5, { ...options, paper }), RangeError);
  }
  assert.throws(() => sampleBackdrop("0", 0.5, options), TypeError);
  assert.throws(() => sampleBackdrop(0.5, 0.5, { material: "constructor" }), TypeError);
  assert.throws(() => sampleBackdrop(0.5, 0.5, { ...options, reducedTransparency: "false" }), TypeError);
  for (const [w, h] of [[0, 16], [16.1, 16], [4096, 1025], [4097, 1]]) {
    assert.throws(() => renderBackdrop(w, h, options), RangeError);
  }
});

test("vibrancy matches the core light pool and solid accessibility fallback", () => {
  const paper = getAppearancePalette("dark").paper;
  const options = { material: "vibrancy", paper };
  assert.equal(sampleBackdrop(0.31, 0.22, options), 0x273349);
  assert.equal(sampleBackdrop(1, 1, options), 0x1e293d);
  const rgba = renderBackdrop(2, 2, options);
  assert.deepEqual(Array.from(rgba.subarray(12)), rgb(0x1e293d));
  assert.equal(sampleBackdrop(0.31, 0.22, { ...options, reducedTransparency: true }), paper);
});
