import assert from 'node:assert/strict';
import test from 'node:test';
import {createTouchScroll, keepsTouch, backingDensity} from '../../mocida-rs/mui-dev/web/touch.js';
import {createTilePresenter, shiftPixels} from '../../mocida-rs/mui-dev/web/graphics.js';

function rig(limit = Infinity) {
  const r = {at: 0, began: 0, queue: [], now: 0};
  r.touch = createTouchScroll({
    scroll: (x, y, dy) => { const was = r.at; r.at = Math.max(0, Math.min(limit, r.at + dy)); return r.at !== was; },
    begin: () => r.began++,
    frame: (f) => { r.queue.push(f); return r.queue.length; },
    cancel: () => { r.queue = []; },
  });
  r.run = (n = 1) => { for (let i = 0; i < n && r.queue.length; i++) { r.now += 16; r.queue.shift()(r.now); } };
  r.flick = () => {
    r.touch.down(1, 50, 500, r.now);
    for (let i = 1; i <= 6; i++) { r.touch.move(1, 50, 500 - i * 20, r.now); r.run(); }
    r.touch.up(1, r.now);
  };
  return r;
}

test('a tap stays a tap and a sideways move is left alone', () => {
  const r = rig();
  assert.equal(r.touch.down(1, 50, 300, 0), false);
  assert.equal(r.touch.move(1, 52, 303, 10), false);
  assert.equal(r.touch.up(1, 20), false);
  r.touch.down(1, 50, 300, 0);
  assert.equal(r.touch.move(1, 90, 302, 10), false);
  assert.deepEqual([r.at, r.began], [0, 0]);
});

test('content follows the finger and rests when held', () => {
  const r = rig();
  r.touch.down(1, 50, 400, 0);
  assert.ok(r.touch.move(1, 50, 390, 10));
  r.touch.move(1, 50, 290, 30);
  r.run();
  assert.deepEqual([r.at, r.began], [100, 1]);
  r.touch.up(1, 400);
  r.run(50);
  assert.equal(r.at, 100);
});

test('a flick glides, stops at the end and can be caught', () => {
  const r = rig();
  r.flick();
  const released = r.at;
  r.run(10);
  assert.ok(r.at > released + 50);
  assert.equal(r.touch.down(2, 50, 300, r.now), true);
  const caught = r.at;
  r.run(10);
  assert.equal(r.at, caught);
  r.touch.up(2, r.now);
  const end = rig(200);
  end.flick();
  end.run(500);
  assert.deepEqual([end.at, end.queue.length], [200, 0]);
});

test('only targets with their own drag keep the gesture', () => {
  const el = (action, label) => ({dataset: {action}, hasAttribute: () => !!label});
  for (const a of ['scroll', 'button', 'hover', 'toggle']) assert.equal(keepsTouch(el(a)), false);
  assert.equal(keepsTouch(el('drag', true)), false);
  assert.ok(keepsTouch(el('drag')) && keepsTouch(el('slider')));
  const input = {tagName: 'INPUT', type: 'text', dataset: {}};
  assert.equal(keepsTouch(input, null), false);
  assert.ok(keepsTouch(input, input));
});

test('a slow glide lets the next press click and a release waits for the next frame', () => {
  const r = rig();
  r.touch.down(1, 50, 500, 0);
  r.touch.move(1, 50, 480, 16);
  r.touch.move(1, 50, 440, 32);
  assert.equal(r.touch.active, true);
  r.touch.up(1, 32);
  assert.equal(r.at, 0);
  r.run();
  assert.ok(r.at > 40);
  r.run(80);
  assert.equal(r.touch.active, true);
  assert.equal(r.touch.down(2, 50, 300, r.now), false);
  assert.equal(r.touch.active, false);
});

test('touch screens draw the backing at up to 2x', () => {
  assert.equal(backingDensity(3, true), 2);
  assert.equal(backingDensity(1.5, true), 1.5);
  assert.equal(backingDensity(3, false), 3);
  assert.equal(backingDensity(0, true), 1);
});

test('shifted pixels move both ways inside their area', () => {
  const grid = () => Uint32Array.from({length: 12}, (_, i) => i);
  let a = grid();
  shiftPixels(a, 3, 1, 0, 2, 4, -1);
  assert.deepEqual([...a], [0, 4, 5, 3, 7, 8, 6, 10, 11, 9, 10, 11]);
  a = grid();
  shiftPixels(a, 3, 1, 0, 2, 4, 1);
  assert.deepEqual([...a], [0, 1, 2, 3, 1, 2, 6, 4, 5, 9, 7, 8]);
  a = grid();
  shiftPixels(a, 3, 0, 0, 3, 4, 2);
  assert.deepEqual([...a], [0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5]);
});

test('the 2D presenter converts only what changed', () => {
  const w = 4, h = 6, src = new Uint32Array(w * h), shown = new Uint32Array(w * h), puts = [];
  const el = {width: 0, height: 0, getContext: () => ({putImageData(img, _, __, x = 0, y = 0, u = w, v = h) {
    puts.push([x, y, u, v]);
    const px = new Uint32Array(img.data.buffer);
    for (let j = y; j < y + v; j++) for (let i = x; i < x + u; i++) shown[j * w + i] = px[j * w + i];
  }})};
  const p = createTilePresenter(() => src.buffer, el, (width, height) => ({width, height, data: new Uint8ClampedArray(width * height * 4)}));
  const draw = (tick, dirty, shift = null) => p.draw({canvas: {frame: {width: w, height: h, pixels: 0, tick, dirty, shift}}});
  const check = () => src.forEach((c, i) => assert.equal(shown[i], ((c & 0xff00ff00) | ((c & 0xff) << 16) | ((c >>> 16) & 0xff)) >>> 0));
  src.forEach((_, i) => { src[i] = 0xff102030 + i * 0x030201; });
  draw(1, null); check();
  draw(1, null);
  assert.equal(puts.length, 1);
  src[5] = 0x80ff0000;
  draw(2, [[1, 1, 1, 1]]); check();
  assert.deepEqual(puts[1], [1, 1, 1, 1]);
  shiftPixels(src, w, 0, 1, w, 5, -2);
  src.fill(0xff0000ff, 16);
  draw(3, [[0, 4, 4, 2]], [0, 1, 4, 5, -2]); check();
  src.fill(0xff00ff00);
  draw(9, []); check();
});
