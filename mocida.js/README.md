# mocida.js

TypeScript authoring for Mocida, with the same `App`, `Widget`, layout,
component and event vocabulary as mocida.rs. It builds real MUI documents
and runs them through your installed MUI host. The separate Node-API addon
uses Mocida's shared C palette, backdrop and optional desktop host code
directly, without SDL.

## Build

Use Node.js 22+, CMake 3.16+, the platform C11 toolchain (C++17 on Windows, Objective-C++ on macOS) and the matching
[Node SDK headers](https://nodejs.org/download/release/). Windows also needs
the SDK's `node.lib` for the architecture used by Node and your compiler.
The build searches common Node SDK installations and node-gyp caches, and
does not fetch SDKs or install global packages. To select another SDK,
set `MOCIDA_NODE_INCLUDE_DIR` to its `include/node` path and, on Windows,
`MOCIDA_NODE_IMPORT_LIBRARY` to its `node.lib` path.

```sh
cd mocida.js
npm ci --ignore-scripts
npm run build
npm test
```

Use `npm run build:ts` to compile the document and runtime APIs without
building the appearance addon. `npm pack` packages a locally built addon
for the current platform, with the upstream Rune MIT notice where applicable.
The package is private and is not published on npm. Windows x64 and Ubuntu
x64 under WSL have run the appearance addon; macOS has a build path but
has not run that addon here.

## Author a document

```ts
import {
  App, Window, VStack, Scroll, SegmentedControl, Segment,
  Text, Button, ref, template, set,
} from "mocida.js";

const mode = ref("mode");
const app = new App("Export queue", 480, 380).signal("mode", 0).setChildren(
  VStack({ width: Window.width, height: Window.height, padding: 24, alignment: "stretch" }, [
    Text("Export queue", { size: 24, weight: "bold" }),
    SegmentedControl({ selected: mode }, [Segment("Draft"), Segment("Review")]),
    Text(template`Mode: ${mode}`),
    Scroll({ width: 432, height: 132, dragScroll: false }, [
      Button("Reset", { width: 296, height: 36, onClick: set("mode", 0) }),
    ]),
  ]),
);
```

Use `app.toMUI()` for the source, or `await app.writeTo("export.mui")` to
write a **new** file beside its assets. Keep a generated document with
relative images or fonts beside those assets, then launch by file path;
an in-memory `App` is materialized in a private temporary directory.
Plain strings are literals, including dollar signs, quotes, and UTF-8.
Use `template` with `ref()` for intentional interpolation and
`set`, `add`, or `fromEvent` for MUI signal actions. JavaScript closures
are not shipped into the other process.

Import from the root or use Rust-style subpaths such as `mocida.js/app`,
`mocida.js/window`, `mocida.js/widget`, `mocida.js/stack`,
`mocida.js/container`, `mocida.js/chrome`, `mocida.js/text`,
`mocida.js/controls`, and `mocida.js/event`. First-class factories provide typed options for everyday controls and layout.
The checked `components` catalog exposes component-specific property types for
all dispatched widget names and aliases, for example
`components.Video({ props: { src: "clip.mp4", loop: true } })`. Import
`ComponentProps<"Video">` to reuse those types in your own helper. These are the
known properties, not every MUI extension. For advanced or custom options and
parent-specific children use `node(name, props, children, positional)`.
Catalog membership does not certify
all properties or drivers. To update it after editing the MUI dispatcher,
update and check [the inventory](../mocida/docs/mui-parity.json), then run
`npm run gen:catalog`.

## Run the same document on a real host

```ts
import { MuiRuntime } from "mocida.js";

// Use the actual executable names and absolute paths on your computer.
const native = new MuiRuntime({ host: "mui-native", executable: "/path/to/mui-native" });
const probe = await native.probeNative(app); // OS UI; rejects unsupported forms.
console.log(probe.backend, probe.nativeEvents);

const compatibility = new MuiRuntime({
  host: "mui-dev", executable: "/path/to/mui-dev", backend: "sdl",
});
await compatibility.script(app, [
  { kind: "wait", ms: 350 },
  { kind: "expect", selector: "Mode: 0" },
  { kind: "click", target: "Reset" },
  { kind: "expect", selector: "Mode: 0" },
]);
```

On Windows, supply `mui-native.exe` or `mui-dev.exe`. The no-SDL executable
uses the real OS event loop and has no fallback. With `mui-dev`, choose
`"auto"`, `"native"`, or `"sdl"` explicitly; choosing native there does not
remove the executable's SDL imports. Use `open()` for a long-lived session
and await `session.done`, or use `run()` to await normal window closure.
`session.close()` terminates **only that session's child**; it is not a
simulated close button and can interrupt application work. Timeouts and
AbortSignals are available.

The SDL-only test method accepts a bounded list of structured steps such
as click, scroll, hover, drag, text, key, expect, and resize. The engine's
own script API dispatches the events; the wrapper appends quit, checks real
assertions, bounds captured output, and cleans its private files. It does
not invoke a shell or bind a public automation socket. The executable must resolve its
libraries from its installation, bundled DLLs, or embedded runtime search path;
the launcher strips inherited loader overrides. Native probing runs
the host's existing one-shot test, not the SDL automation sequence. Run
only documents and executables you trust: the asset loader is **not a
sandbox**, despite the private working directory and bounded environment.

To exercise real hosts as part of `npm test`, set
`MOCIDA_TEST_MUI_NATIVE` and `MOCIDA_TEST_MUI_DEV` to their absolute paths
(use `$env:` in PowerShell). Unavailable integration hosts are reported
as skipped tests; the in-process appearance and authoring tests still run.
On Linux, use an existing display or run tests under Xvfb.

## Own a native window in-process

```ts
import { NativeWindow } from "mocida.js/native-window";

const window = new NativeWindow({ title: "Export queue", width: 360, height: 155 });
const rect = { x: 16, y: 12, width: 328, height: 32 };
const status = window.add({ kind: "text", ...rect, text: "Waiting for a name" });
const name = window.add({ kind: "input", ...rect, y: 52, text: "" });
const close = window.add({ kind: "button", ...rect, y: 92, text: "Done" });

const unsubscribe = name.onChange((value) => {
  status.setText(value.trim() ? `Ready: ${value}` : "Waiting for a name");
});
close.onChange(() => window.close());
window.run();
unsubscribe();
```

No MUI source, subprocess, or SDL library is involved. The addon uses the
same Win32, GTK3, and AppKit host code as the native toolkit. Query the
compiled host with `nativeWindowBackend()`; `"none"` means the build lacks a
desktop backend. Use `kind: "tabs"` or `"segmented"` with 2 to 8 fixed items
and an owned selection handle. Allow room for the system tab header and bezel
(the portable test uses 64 DIPs); exact minimums depend on the host theme.
The `"scroll"` control owns a fixed-height
document. Nest scrolls or mount controls using `parent` with document
coordinates. The default is vertical; with `direction: "horizontal"` or
`"both"`, supply `contentWidth` too. Keep 24 DIPs on fixed axes for a
perpendicular scrollbar. The owned `"textarea"` control supports plain
multiline text and an optional `wrap: false`; reads and events use LF line endings.
Dynamic tab insertion is not exposed here. Linux needs GTK3, Pango/Fontconfig development libraries at
build time and a working graphical session at runtime.

The host owns one window during a synchronous `run()` on the Node main
thread (no timers or promises while the window loop is active). Configure the
control tree before running; change text or values from synchronous change
listeners and geometry from layout listeners. The opaque JS handles remain
readable snapshots after close, but mutations are rejected. A thrown listener
exception closes the host first, then propagates to the caller. Input events
deliver native text changes, not key/IME composition stages. Use
`MuiRuntime.open()` instead if a separate async subprocess is preferable.

Set `MOCIDA_TEST_IN_PROCESS_UI=win32|gtk3|appkit` to run the desktop tests for
the expected backend. On Windows, set `MOCIDA_NODE_TEST_HELPERS=1` before building
to compile the private Win32 test driver (not included in npm packs). The test sends actual input and keyboard messages to controls in
a dedicated test process, verifies the displayed label and checks the
delivered UTF-8 text. This is not an IME preedit test.

## Use the shared appearance addon

```ts
import { getAppearancePalette, renderBackdrop, sampleBackdrop } from "mocida.js/theme";

const surface = {
  material: "liquid-glass",
  paper: getAppearancePalette("dark").paper,
} as const;
const rgb = sampleBackdrop(0.5, 0.5, surface);
const rgba = renderBackdrop(640, 360, surface);
```

The materials are `"none"`, `"liquid-glass"`, `"liquid-metal"`, and
`"vibrancy"`. Samples are packed `0xRRGGBB`; tiles are owned row-major
`Uint8Array` RGBA8 values with opaque alpha. Coordinates are normalized
from top-left; a one-pixel axis samples its center. Each side is 1 to 4096
pixels with at most 4,194,304 total pixels. Reduced transparency returns
the solid paper color. Rendering is synchronous; use a worker for large
tiles in a responsive Node program. The addon neither captures the desktop
nor creates real OS translucency.

## Paint inside a native window

```ts
import { NativeWindow } from "mocida.js/native-window";

const win = new NativeWindow({ title: "Native drawing", width: 330, height: 200 });
win.add({ kind: "canvas", x: 18, y: 16, width: 294, height: 168, paint: (frame) => {
  frame.fillRect(0, 0, frame.width, frame.height, 0x172637ff);
  frame.fillCircle(45, 64, 22, 0xffca76ff);
  frame.drawText("Native window Canvas", { x: 82, y: 51, size: 18, color: 0xffffffff });
} });
win.run();
```

Paint callbacks run on the window UI thread. The native host clips to the
Canvas and paints the shared paper before invoking the callback. Rectangles,
circles, simple polygons, and single-line text use the same bounded painter
as the offscreen API. The frame object expires when its synchronous callback
returns. An exception closes the native host and is rethrown from `run()`.
The Canvas is top-level only; don't mutate other controls from paint. This
doesn't add arbitrary shaders, animations, or the MUI `TabBarCanvas` widget.

## Draw a native offscreen Canvas (experimental, Windows)

```ts
import { NativeCanvas } from "mocida.js/canvas";

const canvas = new NativeCanvas();
try {
  const rgba = canvas.render({ width: 320, height: 200, clear: 0x172637ff }, (painter) => {
    painter.fillRect(20, 20, 280, 160, 0x245fbaff);
    painter.fillCircle(80, 80, 30, 0xffca76cc);
    painter.drawText("Native Canvas", { x: 130, y: 70, size: 22, color: 0xffffffff });
  });
  console.log(rgba.length);
} finally {
  canvas.close();
}
```

This uses the toolkit's native Direct2D and DirectWrite painter. The callback
records bounded commands, then the addon paints them in order and returns fresh
top-left RGBA8 bytes. The target is opaque; fills may blend with it. The painter
expires when the callback returns. You can reuse the Canvas across renders, but
you cannot re-enter it or close it mid-frame. `nativeCanvasBackend()` returns
`"none"` where the adapter is not available. This is not the MUI Canvas widget
or chart/tab composition and does not create a desktop window.

## Render an indexed 3D mesh in-process (experimental)

The normal build does not load a 3D driver. Set `MOCIDA_NODE_SCENE` before
`npm run build` to one backend: `d3d12` on Windows, `vulkan` on Windows or
Linux (SDK including `glslc`), or `metal` on macOS. Call
`nativeScene3DBackend()` to check what was compiled. There is no SDL/software
fallback in this API: the selected GPU API finds its own adapter and device.

```ts
import { NativeScene3D } from "mocida.js/scene3d";

const scene = new NativeScene3D();
try {
  scene.upload({
    // x, y, z, linear r, g, b, u, v
    vertices: Float32Array.of(-1, 1, -3, 1, 0, 0, 0, 1, 1, 1, -3, 1, 0, 0, 1, 1, 0, -1, -3, 1, 0, 0, 0.5, 0),
    indices: Uint32Array.of(0, 1, 2),
  });
  if (scene.supportsSamples(4)) scene.setSamples(4);
  const rgba = scene.render({
    width: 320, height: 200,
    camera: { x: 0, y: 0, z: 0, yaw: 0, pitch: 0, verticalFov: 60, nearZ: 0.2, farZ: 30 },
  });
  console.log(scene.adapter, rgba.length);
} finally {
  scene.close();
}
```

Changes to the source arrays after upload don't change the stored mesh.
`render()` waits for synchronous readback and returns new, tightly packed
RGBA8 bytes. This is the experimental opaque indexed mesh API, not
`Scene3D` presentation in a window, the full material renderer, or a
frame-pacing benchmark. Set `MOCIDA_TEST_IN_PROCESS_3D` to the selected
backend to enable the GPU pixel test.

## What is and isn't at Rust parity

| Surface | Available in TypeScript | Still separate in mocida.rs / the engine |
| --- | --- | --- |
| Document components | Typed property signatures by catalog name; typed common controls, layout, colors, input bindings, and signal actions | Full per-property typed wrappers, imported/custom view runtimes, arbitrary reactive callbacks, arena/children ownership |
| App and window | Real host selection, typed SDL event replay, and in-process `NativeWindow` with typed window-owned controls and subscriptions | Full Rust `UIApp`/widget ownership, per-key input and IME composition stages, async UI integration, reactive signals |
| Canvas and Scene3D | Real MUI graphics nodes; top-level native window Canvas and Direct2D offscreen Canvas; opt-in mesh upload/MSAA/readback | Full painter and TabBarCanvas semantics, shader libraries, picking and native swapchain integration |
| Desktop APIs | Shared palettes and backdrop tiles; existing host's component behavior | Clipboard, menus/dialog handles, sound, window services, GPU-specific controls and Rust system bindings |
| Strict SDL-free UI | Whatever the OS host accepts, such as supported scroll, tab and segmented forms | Full renderer on native hosts. Unsupported nodes or properties are rejected by strict native, not silently omitted. |

The TypeScript package does not make all engine APIs or all native renderer
features available. It distinguishes authoring a node, exercising the
existing renderer, and using an in-process Rust ABI binding.

### Gates for an in-process Rust replacement

- Match the ownership contract of Rust's App::set_children, Children and
  control into_widget flows. Test that destroying parents, children,
  subscriptions, and windows in either allowed order frees them once.
- Match Widget::on_key_down and Signal::subscribe, including unsubscribe,
  event-loop thread ownership, IME, queued input, and exceptions.
- Match Canvas::on_frame and CanvasDraw::fill_rect with real drawing,
  clipping, paths, text, transforms, and a callback limited to its frame.
- Match Scene3D::add_mesh plus device, texture, shader, indexed-buffer,
  resize, present and readback lifetimes. Test depth, MSAA and device loss
  on each actual backend; a generated Scene3D node is not this proof.
- Match the direct platform and asset interfaces (file dialogs, clipboard,
  sound, scoped resources and teardown), then compare the public exports
  against the Rust modules and run the same client fixtures on both.
