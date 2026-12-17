import { test } from "node:test";
import assert from "node:assert/strict";
import { Worker } from "node:worker_threads";
import { NativeWindow, nativeWindowBackend } from "mocida.js";

const expected = process.env.MOCIDA_TEST_IN_PROCESS_UI;
const options = { title: "Mocida owned window", width: 320, height: 180 };
const rect = { x: 16, y: 16, width: 260, height: 30 };

test("owned native widgets validate data and distinguish control types", () => {
  const win = new NativeWindow(options);
  assert.throws(() => win.run(), /at least one control/);
  assert.throws(() => win.add({ kind: "text", ...rect, text: "wrong\0string" }), /NUL/);
  assert.throws(() => win.add({ kind: "slider", ...rect, min: 9, max: 2 }), /range/i);
  const label = win.add({ kind: "text", ...rect, text: "Café" });
  const input = win.add({ kind: "input", ...rect, y: 52, text: "東京都" });
  const slider = win.add({ kind: "slider", ...rect, y: 90, min: -100, max: 50 });
  assert.equal(label.text, "Café");
  assert.equal(input.text, "東京都");
  assert.equal(slider.value, -100);
  assert.throws(() => slider.setValue(51), /range/i);
  assert.throws(() => label.setValue(1), /not a numeric control/);
  slider.setValue(15);
  assert.equal(slider.value, 15);
  label.setText("New text");
  assert.equal(label.text, "New text");
});

test("the Node main thread owns native windows", async () => {
  const moduleUrl = new URL("../dist/index.js", import.meta.url).href;
  const worker = new Worker(`const { parentPort } = require("node:worker_threads");
    import(${JSON.stringify(moduleUrl)}).then(({ NativeWindow }) => {
      try { new NativeWindow(${JSON.stringify(options)}).run(); }
      catch (e) { parentPort.postMessage(String(e)); }
    });`, { eval: true });
  try {
    assert.match(await new Promise((resolve, reject) => {
      worker.once("message", resolve);
      worker.once("error", reject);
    }), /main thread/);
  } finally { await worker.terminate(); }
});

test("the actual native host calls JavaScript on layout and polls; returns owned values", {
  skip: !expected, timeout: 5000,
}, () => {
  assert.equal(nativeWindowBackend(), expected);
  const win = new NativeWindow(options);
  const label = win.add({ kind: "text", ...rect, text: "Café" });
  let layouts = 0;
  win.on("layout", ({ width, height }) => {
    assert.ok(width > 0 && height > 0);
    label.setBounds({ ...rect, width: width - 32 });
    layouts++;
  });
  let removedCalled = false;
  const unsubscribe = win.on("poll", () => { removedCalled = true; });
  unsubscribe();
  let polls = 0;
  win.on("poll", () => { polls++; win.close(); });
  win.run({ hidden: true });
  assert.ok(layouts > 0);
  assert.equal(polls, 1);
  assert.equal(removedCalled, false);
  assert.ok(label.bounds.width > 0);
  assert.throws(() => label.setText("stale"), /closed/);
});

test("exceptions leave the OS loop safely and keep the original exception", {
  skip: !expected, timeout: 5000,
}, () => {
  const win = new NativeWindow(options);
  win.add({ kind: "button", ...rect, text: "Apply" });
  const problem = Error("original callback error");
  win.on("layout", () => { throw problem; });
  assert.throws(() => win.run({ hidden: true }), (error) => error === problem);
  assert.throws(() => win.run({ hidden: true }), /closed/);
  const next = new NativeWindow(options);
  next.add({ kind: "button", ...rect, text: "Apply" });
  next.on("poll", () => next.close());
  next.run({ hidden: true });
});

test("Win32 delivers real control events, mutating the owned native window without a host process", {
  skip: expected !== "win32", timeout: 25000,
}, async () => {
  const { execFile } = await import("node:child_process");
  const { randomUUID } = await import("node:crypto");
  const { fileURLToPath } = await import("node:url");
  const title = `Mocida owned native fixture ${randomUUID()}`;
  const args = [fileURLToPath(new URL("./native-input-fixture.mjs", import.meta.url)), title];
  const probePath = fileURLToPath(new URL("../build/native/mocida_node_win32_probe.exe", import.meta.url));
  let fixture;
  let mounted;
  const ready = new Promise((resolve) => { mounted = resolve; });
  const reports = new Promise((resolve, reject) => {
    fixture = execFile(process.execPath, args, { timeout: 22000, windowsHide: true }, (error, stdout) => {
      if (error) reject(error); else resolve(stdout);
    });
  });
  let prefix = "";
  fixture.stdout.on("data", (chunk) => {
    prefix += chunk;
    if (prefix.startsWith("ready\n")) mounted();
  });
  try {
    await Promise.race([ready, reports.then(() => { throw new Error("Native fixture exited before ready"); })]);
    const drive = new Promise((resolve, reject) => {
      execFile(probePath, [title, String(fixture.pid)], { timeout: 14000, windowsHide: true }, (error) => {
        if (error) reject(error); else resolve(undefined);
      });
    });
    const [report] = await Promise.all([reports, drive]);
    const events = JSON.parse(report.slice("ready\n".length));
    // The multiline EDIT may emit a deletion before inserting the replacement.
    if (events.length === 5) assert.deepEqual(events.splice(1, 1), [["notes", ""]]);
    assert.deepEqual(events, [["input", "Café 東京都"], ["notes", "First\n東京都\nLast"], ["tab", 1], ["click"]]);
  } finally { if (fixture.exitCode === null) fixture.kill(); }
});

test("native-owned static tabs, segmented choices and scroll parents validate their lifetime", () => {
  const win = new NativeWindow(options);
  const tabs = win.add({ kind: "tabs", ...rect, items: ["Read", "Write"], selected: 1 });
  const segmented = win.add({ kind: "segmented", ...rect, y: 55, items: ["Draft", "Ship"] });
  const scroll = win.add({ kind: "scroll", ...rect, y: 95, contentHeight: 500 });
  win.add({ kind: "text", parent: scroll, ...rect, width: 200, y: 440, text: "Bottom of the list" });
  assert.equal(tabs.selected, 1);
  tabs.setSelected(0);
  assert.equal(tabs.selected, 0);
  assert.throws(() => segmented.setSelected(2), /range/i);
  assert.throws(() => win.add({ kind: "segmented", ...rect, items: ["One\nline", "Two"] }), /single-line/);
  assert.throws(() => win.add({ kind: "button", parent: scroll, ...rect, y: 480 }), /outside/);
  const foreign = new NativeWindow(options);
  assert.throws(() => foreign.add({ kind: "button", parent: scroll, ...rect }), /owned/);
});

test("strict native windows mount tabs, segmented and scroll children in-process", {
  skip: !expected, timeout: 5000,
}, () => {
  const win = new NativeWindow({ title: "Owned native controls", width: 360, height: 350 });
  // GTK notebooks and AppKit tabs need room for their system header and bezel.
  win.add({ kind: "tabs", ...rect, width: 300, height: 64, items: ["Queue", "Reports"] });
  win.add({ kind: "segmented", ...rect, y: 92, width: 300, height: 52,
    material: "system-liquid-glass", items: ["Light", "Dark"], selected: 1 });
  const scroll = win.add({ kind: "scroll", ...rect, y: 160, width: 300, height: 150,
    contentHeight: 500 });
  win.add({ kind: "text", parent: scroll, ...rect, width: 180, text: "First row" });
  win.add({ kind: "text", parent: scroll, ...rect, width: 180, y: 460, text: "Offscreen row" });
  let ticks = 0;
  win.on("poll", () => { ticks++; win.close(); });
  win.run({ hidden: true });
  assert.equal(ticks, 1);
});

test("two-axis scroll validates actual document coordinates and nested ownership", () => {
  const win = new NativeWindow(options);
  const outer = win.add({ kind: "scroll", ...rect, width: 280, height: 125, direction: "both",
    contentWidth: 640, contentHeight: 550 });
  const inner = win.add({ kind: "scroll", ...rect, parent: outer, x: 340, y: 340, width: 240,
    height: 126, direction: "horizontal", contentWidth: 413, contentHeight: 100 });
  const notes = win.add({ kind: "textarea", parent: inner, ...rect, y: 4, height: 92,
    text: "First\r\n東京都\rThird", wrap: false });
  assert.equal(notes.text, "First\n東京都\nThird");
  notes.setText("Updated\r\nlines");
  assert.equal(notes.text, "Updated\nlines");
  assert.throws(() => win.add({ kind: "scroll", ...rect, direction: "horizontal",
    contentWidth: 600, contentHeight: 80 }), /scroll document/);
  assert.throws(() => outer.setBounds({ ...rect, height: 24 }), /gutter/);
});

test("the native host mounts a multiline editor in nested two-axis scrollers", {
  skip: !expected, timeout: 5000,
}, () => {
  const win = new NativeWindow({ title: "Nested owned native scroll", width: 460, height: 290 });
  const outer = win.add({ kind: "scroll", ...rect, width: 420, height: 245, direction: "both",
    contentWidth: 820, contentHeight: 620 });
  const inner = win.add({ kind: "scroll", ...rect, parent: outer, x: 400, y: 350, width: 320,
    height: 220, direction: "both", contentWidth: 750, contentHeight: 470 });
  win.add({ kind: "textarea", parent: inner, ...rect, y: 270, height: 156,
    text: "Native notes\nLinha 2\n東京都" });
  let opened = false;
  win.on("poll", () => { opened = true; win.close(); });
  win.run({ hidden: true });
  assert.equal(opened, true);
});
