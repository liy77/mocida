import { test } from "node:test";
import assert from "node:assert/strict";
import {
  App, Button, Color, Scroll, Segment, SegmentedControl, TabBar, TabItem, Text, VStack,
  componentNames, components, nativeSubsetNames, ref, set, template, Window,
} from "mocida.js";

test("Rust-shaped factory serializes a real MUI document without changing host defaults", () => {
  const app = new App({ title: 'Preview "test"', width: 480, height: 380, background: Color.rgb(15, 23, 35) })
    .signal("mode", 1)
    .setChildren(VStack({ width: Window.width, height: Window.height, alignment: "stretch" }, [
      Text(template`Mode: ${ref("mode")}`),
      SegmentedControl({ selected: ref("mode") }, [Segment("Draft"), Segment("Review")]),
      TabBar({ selected: ref("mode") }, [TabItem("Summary"), TabItem("History")]),
      Scroll({ width: 432, height: 132, dragScroll: false }, [
        Button("Reset", { width: 296, height: 36, onClick: set("mode", 0) }),
      ]),
    ]));
  const source = app.toMUI();
  assert.match(source, /title: "Preview \\"test\\""/);
  assert.match(source, /background: #0f1723/);
  assert.match(source, /mut mode = signal\(1\)/);
  assert.match(source, /VStack\(width: Window\.width, height: Window\.height, alignment: stretch\)/);
  assert.ok(source.includes('Text("Mode: ${mode}")'));
  assert.match(source, /Button\("Reset", width: 296, height: 36, onClick: \{ mode = 0 \}\)/);
  assert.doesNotMatch(source, /fontSize:|padding:|spacing:/);
});

test("all checked dispatcher names have a corresponding constructor without claiming backend eligibility", () => {
  assert.equal(new Set(componentNames).size, 56);
  assert.equal(componentNames.length, 56);
  assert.equal(nativeSubsetNames.length, 15);
  for (const name of componentNames) assert.equal(components[name]().toMUI(), name + "()");
  assert.ok(!nativeSubsetNames.includes("Canvas"));
  assert.ok(!nativeSubsetNames.includes("Scene3D"));
});

test("identifiers, literals and numeric bounds cannot accidentally turn into MUI syntax", () => {
  const quoted = Text('Literal ${untrusted} "quote" \\ path').toMUI();
  assert.ok(quoted.includes(String.raw`\x24{untrusted}`));
  assert.ok(quoted.includes(String.raw`\"quote\"`));
  assert.throws(() => ref("Window.width) { Button()"), TypeError);
  assert.throws(() => set("state = 2", 0), TypeError);
  assert.throws(() => set("mode", 1.5), RangeError);
  assert.throws(() => set("mode", set("other", 1)), TypeError);
  assert.throws(() => Text("Title", { width: Infinity }).toMUI(), RangeError);
  assert.throws(() => Color.rgb(-1, 0, 0), RangeError);
  assert.throws(() => Text("unsafe\0text"), TypeError);
  const app = new App({ title: "ok", width: 480, height: 380 }).signal("count", 0);
  assert.throws(() => app.signal("count", 3), TypeError);
});
