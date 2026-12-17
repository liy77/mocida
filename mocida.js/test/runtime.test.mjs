import { test } from "node:test";
import assert from "node:assert/strict";
import { copyFile, mkdtemp, readFile, readdir, rmdir, unlink } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { fileURLToPath } from "node:url";
import {
  App, Button, Color, Glass, Image, MuiRuntime, Rectangle, RuntimeError, Scroll, Segment,
  SegmentedControl, Stack, TabBar, TabItem, Text, VStack, Window, add, fromEvent, ref, set, template,
} from "mocida.js";

const nativeExe = process.env.MOCIDA_TEST_MUI_NATIVE;
const devExe = process.env.MOCIDA_TEST_MUI_DEV;
const examples = fileURLToPath(new URL("../../mui/examples/", import.meta.url));
const native = () => new MuiRuntime({ host: "mui-native", executable: nativeExe });
const sdl = () => new MuiRuntime({ host: "mui-dev", backend: "sdl", executable: devExe });
const wait = (ms) => ({ kind: "wait", ms });
const click = (target) => ({ kind: "click", target });
const expect = (selector) => ({ kind: "expect", selector });
const not = (selector) => ({ kind: "expect-not", selector });
const resize = (width, height) => ({ kind: "resize", width, height });
const stretch = (children) => VStack({
  width: Window.width, height: Window.height, alignment: "stretch", padding: 24, spacing: 12,
}, children);

function activity() {
  return new App({ title: "TS Activity log", width: 480, height: 380, minWidth: 480, minHeight: 380 })
    .signal("channel", 0).signal("opened", 0)
    .setChildren(stretch([
      Text("Activity log", { size: 24, weight: "bold" }),
      TabBar({ selected: ref("channel"), onChange: fromEvent("channel") },
        [TabItem("Overview"), TabItem("History")]),
      Text(template`Channel: ${ref("channel")}`),
      Scroll({ width: 432, height: 132, gap: 8, dragScroll: false }, [
        Button("Open first entry", { width: 296, height: 36, onClick: add("opened", 1) }),
        ...["Package checked", "Manifest verified", "Archive prepared", "Report completed"]
          .map((caption) => Text(caption, { width: 296, height: 40 })),
        Button("Open last entry", { width: 296, height: 36, onClick: add("opened", 1) }),
      ]),
      Text(template`Opened: ${ref("opened")}`),
    ]));
}
function segmented() {
  return new App({ title: "TS Preview mode", width: 480, height: 280, minWidth: 400, minHeight: 260 })
    .signal("mode", 1)
    .setChildren(stretch([
      Text("Preview mode", { size: 24, weight: "bold" }),
      SegmentedControl({ selected: ref("mode") }, [Segment("Draft"), Segment("Review"), Segment("Delivery")]),
      Text(template`Mode: ${ref("mode")}`),
      Button("Reset mode", { onClick: set("mode", 0) }),
    ]));
}

function materials() {
  return new App({
    title: "TS Materials", width: 480, height: 320, msaa: 4,
    background: Color.rgb(15, 23, 35), backdrop: "portable-vibrancy",
  }).setChildren(Stack({ width: 480, height: 320, freeLayout: true }, [
    Text("Material test", { x: 32, y: 20, size: 24 }),
    Rectangle({ props: { x: 24, y: 58, width: 432, height: 200, radius: 27, color: Color.rgb(54, 76, 116) } }),
    Glass({ props: { id: ref("liquidMetal"), x: 48, y: 86, width: 172, height: 144, radius: 22,
      effect: "liquid-metal", pointerLight: true } }),
    Glass({ props: { id: ref("liquidGlass"), x: 248, y: 86, width: 172, height: 144, radius: 22,
      effect: "liquid-glass", blur: 8, refraction: 0.7, pointerLight: true } }),
  ]));
}

test("runtime validates executable, scope and script arguments before launching", async () => {
  assert.throws(() => new MuiRuntime({ host: "mui-dev", executable: "mui-dev" }), TypeError);
  const absent = join(tmpdir(), process.platform === "win32" ? "mui-dev.exe" : "mui-dev");
  const strict = new MuiRuntime({ host: "mui-dev", executable: absent, backend: "native" });
  const compat = new MuiRuntime({ host: "mui-dev", executable: absent, backend: "sdl" });
  await assert.rejects(strict.script(activity(), [wait(1)]), /explicit mui-dev SDL runtime/);
  await assert.rejects(compat.probeNative(activity()), /cannot use an SDL runtime/);
  await assert.rejects(compat.script(activity(), [click("hello\nquit")]), /Invalid automation selector/);
  await assert.rejects(compat.script(activity(), [click('Bad " selector')]), /Invalid automation selector/);
  await assert.rejects(compat.script(activity(), [wait(-1)]), /Invalid automation wait time/);
  const cancelled = AbortSignal.abort(new Error("pre-cancelled"));
  await assert.rejects(strict.probeNative(activity(), { signal: cancelled }), /pre-cancelled/);
});

test("standalone native host mounts generated scroll+tabs and segmented MUI", { skip: !nativeExe }, async () => {
  for (const document of [activity(), segmented()]) {
    const found = await native().probeNative(document);
    assert.notEqual(found.backend, "sdl");
    assert.equal(found.nativeEvents, 1);
  }
  await assert.rejects(native().probeNative(materials()), (error) =>
    error instanceof RuntimeError && /native UI unavailable:/.test(error.stderr) && error.status !== 0);
});

test("SDL executes real scroll clipping, tab selection and resize from TypeScript", { skip: !devExe }, async () => {
  const found = await sdl().script(activity(), [
    wait(350), expect("Activity log"), expect("Channel: 0"), expect("Opened: 0"),
    expect("Open first entry"), not("Open last entry"), click({ x: 170, y: 290 }), expect("Opened: 0"),
    click({ x: 360, y: 100 }), wait(160), expect("Channel: 1"),
    click("Open first entry"), wait(150), expect("Opened: 1"),
    { kind: "scroll", target: { field: "type", value: "scroll" }, delta: -10 },
    wait(180), not("Open first entry"), expect("Open last entry"), resize(600, 420),
    wait(250), expect("Channel: 1"), expect("Open last entry"),
    click("Open last entry"), wait(150), expect("Opened: 2"),
  ]);
  assert.equal(found.backend, "sdl");
  assert.match(found.stderr, /\[mocida\.script\] bye/);
});

test("SDL executes all segment actions, and JS sees engine assertion failures", { skip: !devExe }, async () => {
  const found = await sdl().script(segmented(), [
    wait(350), expect("Mode: 1"), click({x: 356, y: 91}), wait(160), expect("Mode: 2"),
    resize(640, 360), wait(240), expect("Mode: 2"), click({ x: 100, y: 91 }), wait(160), expect("Mode: 0"),
    click({ x: 314, y: 91 }), wait(160), expect("Mode: 1"), click("Reset mode"), wait(160), expect("Mode: 0"),
  ]);
  assert.equal(found.backend, "sdl");
  await assert.rejects(sdl().script(segmented(), [wait(350), expect("Missing proof marker")]),
    (error) => error instanceof RuntimeError && /FAIL expect/.test(error.stderr) && error.status === 0);
});

test("SDL real material widgets mount, render and accept pointer hover under AA settings", { skip: !devExe }, async () => {
  const found = await sdl().script(materials(), [
    wait(350), expect("Material test"), expect({ field: "type", value: "glass", index: 2 }),
    { kind: "hover", target: { x: 120, y: 145 } }, wait(200),
    { kind: "hover", target: { x: 320, y: 140 } }, wait(200),
  ], { sceneMSAA: 4 });
  assert.equal(found.backend, "sdl");
  assert.match(found.stderr, /\[mocida\.script\] bye/);
});

test("generated adjacent assets and plain escaped labels use the real parser", {
  skip: !nativeExe || !devExe,
}, async () => {
  const folder = await mkdtemp(join(tmpdir(), "mocida-js-assets-"));
  const file = join(folder, "Resource proof.mui");
  const localImage = join(folder, 'Image with spaces.png');
  try {
    const studio = await readdir(join(examples, "assets/native-studio"));
    const actual = studio.find((name) => name.endsWith(".png"));
    assert.ok(actual, "expected repository's procedural PNG fixture");
    await copyFile(join(examples, "assets/native-studio", actual), localImage);
    const app = new App({ title: 'Escapes "proof"', width: 480, height: 330 }).signal("count", 0)
      .setChildren(stretch([
        Text('Literal ${not-a-signal} and "quotes" café\tline'),
        Image({ src: "Image with spaces.png", height: 100, fillMode: "fit" }),
        Button("Advance", { onClick: add("count", 1) }),
        Text(template`Count: ${ref("count")}`),
      ]));
    await app.writeTo(file);
    await assert.rejects(app.writeTo(file), { code: "EEXIST" });
    assert.match(await readFile(file, "utf8"), /Image with spaces\.png/);
    const model = await native().probeNative(file);
    assert.equal(model.nativeEvents, 1);
    const compat = await sdl().script(file, [
      wait(350), expect({ field: "img", value: "Image with spaces.png", contains: true }),
      expect({ value: 'Literal ${not-a-signal} and', contains: true }),
      { kind: "find", selector: { field: "text", contains: true, value: "Literal " + [ "$", "{not-a-signal}" ].join("") } },
      click("Advance"), expect("Count: 1"),
    ]);
    assert.equal(compat.backend, "sdl");
    assert.match(compat.stderr, /Literal \$\{not-a-signal\} and "quotes" café\tline/);
  } finally {
    for (const path of [file, localImage]) {
      try { await unlink(path); }
      catch (error) { if (error.code !== "ENOENT") throw error; }
    }
    await rmdir(folder);
  }
});

test("a hidden interactive host can be stopped without controlling another window", { skip: !nativeExe }, async () => {
  const session = await native().open(segmented(), { hidden: true });
  const result = assert.rejects(session.done, /MUI session closed/);
  await session.close();
  await result;
});
