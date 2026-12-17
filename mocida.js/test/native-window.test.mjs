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
  skip: expected !== "win32", timeout: 20000,
}, async () => {
  const { execFile } = await import("node:child_process");
  const { randomUUID } = await import("node:crypto");
  const { fileURLToPath } = await import("node:url");
  const title = `Mocida owned native fixture ${randomUUID()}`;
  const args = [fileURLToPath(new URL("./native-input-fixture.mjs", import.meta.url)), title];
  let fixture;
  const reports = new Promise((resolve, reject) => {
    fixture = execFile(process.execPath, args, { timeout: 15000, windowsHide: true }, (error, stdout) => {
      if (error) reject(error); else resolve(stdout);
    });
  });
  // Install the rejection handler before waiting for the UI helper.
  const drive = new Promise((resolve, reject) => {
    execFile("powershell.exe", ["-NoProfile", "-File",
      fileURLToPath(new URL("./native-input-win32.ps1", import.meta.url)), "-Title", title,
      "-TestProcessId", String(fixture.pid)], { timeout: 12000, windowsHide: true }, (error) => {
      if (error) reject(error); else resolve(undefined);
    });
  });
  try {
    const [report] = await Promise.all([reports, drive]);
    assert.deepEqual(JSON.parse(report), [["input", "Café 東京都"], ["click"]]);
  } finally { if (fixture.exitCode === null) fixture.kill(); }
});
