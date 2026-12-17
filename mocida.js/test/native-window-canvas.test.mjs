import assert from "node:assert/strict";
import { test } from "node:test";
import { NativeWindow } from "mocida.js/native-window";

const canvasBounds = { x: 20, y: 20, width: 230, height: 126 };
const create = () => new NativeWindow({ title: "Mocida owned Canvas fixture", width: 320, height: 185 });
const ready = process.env.MOCIDA_TEST_NODE_WINDOW_CANVAS === "1";

test("window Canvas requires a top-level synchronous paint callback", () => {
  const win = create();
  const viewport = win.add({ kind: "scroll", ...canvasBounds, contentHeight: 160 });
  assert.throws(() => win.add({ kind: "canvas", ...canvasBounds }), /callback/);
  assert.throws(() => win.add({ kind: "canvas", ...canvasBounds, parent: viewport, paint() {} }), /top-level/);
  const canvas = win.add({ kind: "canvas", ...canvasBounds, paint() {} });
  assert.equal(canvas.kind, "canvas");
  assert.deepEqual(canvas.bounds, canvasBounds);
});

test("the actual platform window draws a native Canvas from a JavaScript frame", {
  skip: !ready, timeout: 10000,
}, () => {
  const win = create();
  let count = 0, painter;
  win.add({ kind: "canvas", ...canvasBounds, paint: (frame) => {
    painter = frame;
    count++;
    assert.equal(frame.width, 230);
    assert.equal(frame.height, 126);
    frame.fillRect(-5, 0, 40, 40, 0xff2200ff);
    frame.fillCircle(75, 45, 16, 0x2277ffff);
    frame.fillPolygon([{ x: 150, y: 0 }, { x: 180, y: 20 }, { x: 130, y: 20 }], 0x000000ff);
    frame.drawText("Café", { x: 50, y: 80, size: 22, color: 0x000000ff });
    frame.drawText("", { x: 50, y: 105, size: 22, color: 0x000000ff });
  } });
  const deadline = Date.now() + 5000;
  win.on("poll", () => {
    if (count) {
      assert.throws(() => painter.fillRect(0, 0, 1, 1, 0xffffffff), /frame expired/);
      win.close();
    } else if (Date.now() > deadline) throw new Error("The real native Canvas never painted");
  });
  win.run();
  assert.ok(count > 0);
});

test("a native window Canvas failure returns the original JavaScript exception", {
  skip: !ready, timeout: 10000,
}, () => {
  const win = create();
  const problem = new Error("canvas painting failed");
  win.add({ kind: "canvas", ...canvasBounds, paint: () => { throw problem; } });
  const deadline = Date.now() + 5000;
  win.on("poll", () => { if (Date.now() > deadline) win.close(); });
  assert.throws(() => win.run(), (error) => error === problem);
});
