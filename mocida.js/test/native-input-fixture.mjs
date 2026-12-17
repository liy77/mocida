import { NativeWindow } from "mocida.js";
import assert from "node:assert/strict";
import { writeSync } from "node:fs";

const win = new NativeWindow({ title: process.argv[2], width: 360, height: 365 });
const bounds = { x: 12, y: 12, width: 260, height: 32 };
const label = win.add({ kind: "text", ...bounds, text: "Initial label" });
const input = win.add({ kind: "input", ...bounds, y: 48, text: "Initial edit" });
const button = win.add({ kind: "button", ...bounds, y: 96, text: "Apply" });
const tabs = win.add({ kind: "tabs", ...bounds, y: 140, height: 64, items: ["Queue", "Report"] });
const notes = win.add({ kind: "textarea", ...bounds, y: 218, height: 115, text: "Initial notes", wrap: false });
const trace = [];
notes.onChange((text) => { trace.push(["notes", text]); });
tabs.onChange((selection) => { trace.push(["tab", selection]); });
input.onChange((text) => {
  trace.push(["input", text]);
  label.setText("Echo " + text);
});
button.onChange(() => { trace.push(["click"]); win.close(); });
const fallback = Date.now() + 20000;
let mounted = false;
win.on("poll", () => {
  if (!mounted) {
    mounted = true;
    writeSync(1, "ready\n");
  }
  if (Date.now() > fallback) throw new Error("Input fixture timed out");
});
win.run({ hidden: true });
assert.equal(tabs.selected, 1);
assert.equal(notes.text, "First\n東京都\nLast");
assert.equal(input.text, "Café 東京都");
assert.equal(label.text, "Echo Café 東京都");
process.stdout.write(JSON.stringify(trace));
