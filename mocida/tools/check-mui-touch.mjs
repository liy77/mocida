import assert from 'node:assert/strict';
import test from 'node:test';
import {createTouchScroll, keepsTouch} from '../../mocida-rs/mui-dev/web/touch.js';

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
