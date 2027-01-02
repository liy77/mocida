# MocidaUI for browsers

The mui-web target uses the desktop native MUI parser, layout and signal
bindings in WebAssembly. It has no SDL dependency. Activate emsdk and install
CMake, Ninja, Rust, libclang and Python. Keep the Mikasa checkout next to
Mocida, as for the desktop runner.

```sh
rustup target add wasm32-unknown-emscripten
python build.py mui-web
python build.py serve
```

Open http://localhost:8765 or serve the directory over HTTPS. Serve .wasm
as application/wasm. Replace app.mui in the distribution with a self-contained
native form and place any relative media files beside it. Each build restores
[the sample](../../mui/examples/native_webgpu.mui). Its save action only
increments an in-memory counter. The other [settings sample](../../mui/examples/native_field_settings.mui)
exercises scrolling and tab selection.

## Share a build

`python build.py serve` runs `node mocida/tools/mui-serve.mjs`, which needs
Node.js 18 or later. It serves `build/mui-web/dist` on port 8765 to this
computer only. `--allow` admits other networks and `--tunnel` opens a
temporary HTTPS address through [cloudflared](https://developers.cloudflare.com/cloudflare-one/networks/connectors/cloudflare-tunnel/do-more-with-tunnels/trycloudflare/).

```sh
python build.py serve --allow lan
python build.py serve --allow 192.168.0.0/24 --deny 192.168.0.9
python build.py serve --tunnel
python build.py serve --tunnel-approve
python build.py serve --upstream http://127.0.0.1:3000 --tunnel
```

| Option | Effect |
| --- | --- |
| `--allow LIST` | `none` (default), `lan` (private ranges), `tailscale` (100.64.0.0/10), `any`, an IP address or a CIDR range. |
| `--deny LIST` | Refuses these addresses, including tunnel visitors. |
| `--allow-host LIST` | Extra host names accepted in the `Host` header. |
| `--port N` | Listening port. |
| `--tunnel` | Opens a Cloudflare quick tunnel. Visitors need the access key in the printed link. |
| `--tunnel-approve` | Replaces the key with approval per device. The visitor sees a code, and `/__mui/devices` on this computer approves or removes that device. |
| `--tunnel-email LIST` | Replaces the key with a Cloudflare email PIN. These sessions may expire after a few seconds ([cloudflared#1752](https://github.com/cloudflare/cloudflared/issues/1752)). |
| `--tunnel-open` | Opens the tunnel to anyone with the link. |
| `--tunnel-link FILE` | Writes the link to a file instead of printing it. |
| `--upstream URL` | Forwards to a server on this computer instead of serving files. |

Lists are comma-separated and options may be repeated. Scripts can send the
access key in the `x-mui-access` header. `CLOUDFLARED` names the cloudflared
executable when it is not on `PATH`. Cloudflare can take several minutes to
publish a new tunnel address; the server reports when it is reachable.

Plain HTTP on a network address is not a secure context, so browsers use the
CSS fallback there. The tunnel keeps WebGPU available. The firewall must let
Node.js accept connections for `--allow` to work from other devices.

The server refuses unknown `Host` values, cross-origin writes and requests
forwarded by outside proxies. For `--upstream` it rewrites `Host` and a
matching `Origin` to the upstream address. Another Node development server
can apply the same rules with `parseOptions`, `createGateway` and
`upstreamHeaders` from `mui-serve.mjs`.

## How it renders

The WGSL pipeline submits instanced quads for the root background, rectangles,
dividers, gradients, progress tracks, edit wells and button backgrounds.
It uses premultiplied blending, signed-distance rounded corners and inside
borders. Draws follow model changes and resizing. Browser elements provide
text, input, focus, keyboard, selection, media and scrolling. Nested controls
use browser styling. A CSS fallback handles a missing adapter, initialization
failure or device loss. Inspect the data-renderer attribute on .mui for
webgpu or css. Reload to retry WebGPU after a device loss, or pass
`onLost(reason)` to `mount` and mount again. WebGPU runs wherever the browser
offers it, including Safari on iOS and macOS 26 or later, and an adapter
refused once is requested again.

To embed the host, include mui.css, import mount from host.js and call
`const view = await mount(container, source)`. Use `view.resize(width, height)`
to lay out a particular size and `view.destroy()` before replacing the mount.
Each instance owns one document and one WebAssembly module. The sample shell
adapts to narrow windows down to the form's minimum width.

## Faster startup

`prepare` begins compiling the runtime and opening the WebGPU device while the
page still fetches its document. Hand the result to one mount:

```js
import {mount, prepare} from './host.js';
const prepared = prepare({scenes: true});
const source = await (await fetch('app.mui')).text();
const view = await mount(container, source, {prepared, viewport: true, awaitReply: 3000, deferScenes: true});
```

`prepared.gpu` resolves to whether WebGPU opened, so a page can choose a
document without 3D scenes. `prepared.release()` frees a preparation that will
not be used. `prepare` accepts `wasm` (a `Response`, bytes or a promise of
either that the page already requested), `gpu: false`, `scenes: true` to compile
the pipelines of lit embedded scenes ahead and `passes`, the sources of custom
`PostProcess` fragments. Every mount on the page reuses the compiled runtime,
and each device compiles a pipeline once. Declared fonts and the GPU device
load while the document mounts.

`mount` also accepts:

- `assets`: files the page already holds, as a `Map`, an object or an asset
  pack, directly or behind a promise. Files it lacks, or all of them when the
  pack fails, are fetched one by one. The usual size limits apply.
- `fetcher`: replaces `fetch` for bridge requests, for example to answer the
  first one with a reply requested earlier.
- `awaitReply`: milliseconds to hold the first frame until the first bridge
  reply arrives.
- `deferScenes`: shows the first frame before the pipelines of embedded scenes
  are ready. A failure there falls back as a lost device does.
- `gpu: false`: uses the fallback renderer without asking for a device.

An asset pack starts with the length of its index as a little-endian 32-bit
integer, followed by the JSON index `[["path", length], ...]` and the bytes of
each file in the same order. `readPack` in `startup.js` reads it.

`view.set(values, cmd)` writes signals as a bridge reply would and then sends
`cmd` when it is above zero. It returns `false` while a request is under way.
`view.scrollTo(y)` moves the page to an offset of `y` CSS pixels. Together they let a page show its own first screen and hand over what
the visitor did there.

## Scenes and Canvas

Open [the studio](http://localhost:8765/?studio) after starting the server.
Open [the gallery](http://localhost:8765/examples.html) to browse the packaged examples.
The studio [source](../../mui/examples/native_gpu_studio.mui) works with the
standalone Windows launcher too. Move the slider to rotate the camera
and move the indicator drawn by the custom painter.

```js
import {mount} from './host.js';

const painters = {
  studioMeter(p, {heading = 0}) {
    const x = p.width/2 + heading*(p.width-48)/60;
    p.fillRect(0, 0, p.width, p.height, 0x182638ff);
    p.line(24, 44, p.width-24, 44, 2, 0x68819cff);
    p.fillCircle(x, 44, 6, 0x4be2bdff);
    p.drawText('Azimuth', 'system-ui', 12, 20, 6, 0xffffffff);
  }
};
const source = await (await fetch('./studio.mui')).text();
const view = await mount(document.querySelector('#app'), source, {painters});
```

Register each Canvas ID explicitly. The callback runs synchronously on
mount, input and resize. Call `p.invalidate()` to schedule a new frame.
The second argument exposes numeric signals. Coordinates are logical
points from the upper left. Colors are 0xRRGGBBAA. Polygons accept an
array of [x,y] pairs. A simple path uses beginPath, moveTo, lineTo, arc,
quadraticCurveTo, bezierCurveTo, closePath, fill(color) and stroke(width,color).
Use save/restore, translate, rotate (radians), scale and resetTransform
for local transforms. clipRect accepts axis-aligned clips. drawPixels
accepts a Uint32Array of opaque 0xFFRRGGBB pixels, width, height and an
optional x,y destination. These pixels share the glyph atlas.
Paths support one contour with up to 2048 points. Self-intersections and
holes are unsupported. The GPU rasterizes triangles with premultiplied
blending and 4x MSAA. A 1024-square scratch atlas holds glyph masks.
TabBarCanvas replays geometry from the native tab painter.

Up to eight Scene3D or Scene25D surfaces share one WebGPU device. The
native loader in WASM prepares geometry, PNG texels, directional light
and planar shadows. WebGPU uploads immutable mesh buffers once. Camera
changes update projection uniforms. Each viewport owns a depth buffer
and a multisample target. See [native scene limits](NATIVE_SCENE3D_HOST.md)
and the [two-camera sample](../../mui/examples/native_multi_scene.mui).
Use explicit mode "3d" for perspective. For model files, use document-relative
same-origin paths. The host loads every listed path, totaling at most 32 MiB,
with 2 MiB per OBJ or PNG and 8 MiB per GLB. The PNG limit is 512 pixels per side.
There is no cap on the number of paths.

In composed layouts a Scene3D may sit inside either branch of an `if`. Its
assets are loaded with the document and the scene is prepared once. While
the branch is closed or the scene is scrolled out of view, the layer has no
size and is neither drawn nor animated.

## Interactive materials and animation

Open `?example=native_surface_lab` to test the four alloys and glass.
The metal uses the SDL material sampler, including on WebAssembly.
A contrast-sensitive filter softens high-contrast reflections. The Windows
host splits rows across workers and checks the actual pointer above a
lighting target when input events are missed. Stationary tiles are cached.

### Material controls and motion

Open `?example=native_liquid_controls` to try the Órbita studio. Select a
shape with the segment bar. Pick an alloy or select the glass radio button.
The movement slider starts at 54%. Set it to zero to stop the main
surface while keeping pointer feedback. Metal buttons have their own speed.
Enter or Space activates focused buttons. Use arrow keys, Home and End
to change the slider or segment.

```mui
Button("Gold", material: "liquid-metal", metalPreset: "gold",
       width: 150, height: 42, onClick: { alloy = "Gold" })
Slider(material: "liquid-glass", bind: polish, min: 0, max: 100, height: 36)
```

Controls in composed layouts use liquid glass by default. Use
`material: "liquid-metal"` to opt into metal. The Windows host uses
DirectWrite glyph metrics to align captions. The browser uses a centered
line in the same logical rectangle. Visible hit regions follow the clip
when scrolling. On Windows and the web, ordinary forms use glass on buttons,
slider and switch thumbs, checkboxes, radio indicators, progress, tabs,
segmented selections and editable fields. TextField, TextInput, Input and
TextArea keep native editing, selection and keyboard shortcuts. The host
also styles application-owned Popup, Menu and Dialog surfaces. System menus,
file pickers, window decorations, WebView content and video retain their
platform rendering. Composed views require stable input order and count
across state changes.

Use a signal to show a menu and close it from each action. For a complete
example with editable fields, see [native_menu.mui](../../mui/examples/native_menu.mui).

```mui
Menu(x: 198, y: 178, width: 318, height: 108, visible: open) {
  MenuItem("Gold", onSelect: { finish = "Gold"; open = 0 })
  MenuItem("Cancel", onSelect: { open = 0 })
}
```

Use the same literal `glassEffectID` for alternative contours in conditional
branches and set `transition` in milliseconds. Use `glassVisibility` from zero
to one for a contour that shrinks in place. Springs carry their velocity
through reversals. Set `reduceMotion: true` to snap to the target state.
On Glass, use `effect: "liquid-metal"` and a `metalPreset` of chrome, gold,
gunmetal or rose. The [Rune-derived reflection](LIQUID_METAL.md) shares
the refractive contour with glass. `metalness` (0–1) blends in the reflection,
`flow` (0–2) controls deformation, `flowSpeed` (−3 to 3) drives
the idle wave and `iridescence` (0–1) controls color separation. The
cache compares backing pixels in the blur halo, geometry and material values.
An animated backdrop therefore invalidates an otherwise still surface.

Metal flows without pointer input. Glass defaults to a speed of 0.48 and
material controls to 0.24. Use `flowSpeed: 0` for interaction alone or
`reduceMotion: true` to disable ambient waves and spring motion on a surface.
The compositor caches the refracted background and silhouette separately
from the moving reflection. It evolves crossed waves on a grid, adds up to
four expanding impulses from presses and movement, then interpolates the
displacement and lighting per pixel. The original platform region path
(`method`) and a whole-window backdrop use the portable sampler.

Composed Text supports explicit line breaks, `lineSpacing`, and the SDL
wrap names word, char, fit and ellipsis. Layout estimates glyph advances.
The Windows and browser font shapers can differ at wrap boundaries.

### Composed Liquid Glass

The compositor reads the backing pixels before painting each surface.
Three separable box kernels approximate Gaussian blur over the local patch.
A signed distance field drives refraction, dispersion, specular highlights,
shadow and subpixel contour coverage. Text and native controls are separate.

```mui
Glass(x: 24, y: 20, width: 164, height: 108, radius: 34,
      effect: "liquid-glass", glassStyle: "regular", interactive: true,
      glassGroup: "lens", glassSpacing: 22, transition: 165,
      blur: 7, refraction: 0.95, tint: #61bdf6, tintOpacity: 0.22,
      rimWidth: 1.2, specular: 1, bevel: 15) {}
Glass(x: 194, y: 31, width: 86, height: 86, effect: "liquid-glass",
      glassShape: "circle", glassGroup: "lens") {}
```

* `glassStyle` accepts `regular`, `clear` or `identity` (skip the effect).
  Clear uses 18% of the requested blur. `glassShape` accepts `rounded`,
  `capsule`, `circle` or `rectangle`. A signal can select either setting.
* `interactive` activates a light under the pointer and expands the surface
  while pressed. The example uses a separate MouseArea for dragging.
  `transition` smooths geometry changes in milliseconds outside a drag.
* `tintRed`, `tintGreen`, `tintBlue` take 0 to 255 and override the corresponding
  channels of `tint`. Set `tintOpacity` between zero and one. Numeric signals
  can also control `blur`, `refraction`, `radius`, `bevel`, `rimWidth`,
  `specular`, `lightStrength`, `dispersion`, `saturation` and `noise`.
* Up to 32 consecutive leaf Glass siblings sharing a literal `glassGroup`
  render as one optical surface. Set optics and `glassSpacing` on the first
  sibling. Set geometry per member. Spacing controls how close the shapes
  must be to merge.

#### Capsules, unions and transitions

Run `mui-native mui/examples/native_glass_capsules.mui` from the repository
root with the native runner on your path. The [sample](../../mui/examples/native_glass_capsules.mui)
uses two surfaces. The inner buttons and selected tab use flat fills so
they don't refract the same backdrop twice.

![Two dark glass capsules at three backing pixels per point](images/materials/glass-capsules.png)

```mui
Glass(width: 300, height: 52, glassShape: "capsule", glassStyle: "regular",
      glassAppearance: "auto", glassShadow: 1, interactive: true,
      glassTransition: "materialize", transition: 240) {}
Button("Cancel", width: 108, height: 40, variant: "glass")
Button("Save", width: 108, height: 40, variant: "glassProminent", tint: #007aff)
```

* `glassAppearance` selects a neutral veil for regular glass. The default
  `auto` follows local luminance. Use `light` or `dark` to hold a stronger
  fixed veil. Clear glass omits it. `glassShadow` scales the contact and
  drop shadows from 0 to 2 (default 1). Both accept signals.
* The two button variants default to a capsule, retain the button's hit
  region and choose label contrast from the painted surface. Set `radius`
  or `textColor` to override. Prominent uses `tint`, then `fillColor`,
  then the accent. Override its 0.86 tint strength with `tintOpacity`.
* `glassTransition` on Glass defaults to `matchedGeometry`. A shared literal
  `glassEffectID` connects alternate shapes within a `glassNamespace`.
  `identity` snaps geometry and visibility. `materialize` animates optical
  depth in place on insertion and when `glassVisibility` changes. Set a
  positive `transition` in ms and keep the node mounted during fade-out.
  `glassStyle: "identity"` instead removes the material, leaving children.
* Give adjacent leaf Glass nodes a shared literal `glassUnion` to span
  their bounding rectangle even across a gap. The first member supplies
  radius and optics. Up to 32 consecutive members can share a union.
  Changing the group, union or namespace starts a new surface. Names are
  case-insensitive and the default namespace is local to the composition.

These are portable compositor controls inspired by Apple's
[custom view guide](https://developer.apple.com/documentation/swiftui/applying-liquid-glass-to-custom-views)
and [transition API](https://developer.apple.com/documentation/swiftui/glasseffecttransition).
For the system material on supported Macs, see [AppKit](appkit-liquid-glass.md).

On an interactive Windows desktop, hold the pointer still near the center
of the display and run
`python mocida/tools/verify-win32-metal-hover.py build/rust/native/mui-native.exe`.
The test moves only its own window and compares the displayed metal.

Open `?example=native_prism` for the WebGPU and D3D12 effects demo.
The five controls adjust mesh opacity, point light position and intensity,
bloom and focus. The shaders use a separate material stream for opacity,
alpha test, roughness and metallic factors. The opaque pass writes depth.
The translucent pass splits crossing triangles and blends back to front
with read-only depth. Open `?example=native_nacre` to inspect overlapping
cubes, a two-target GLB with material maps and a three-pass color chain.
PostProcess samples the resolved color and multisampled depth textures.
See [scene effects](NATIVE_SCENE3D_HOST.md#dynamic-scene-effects) for the
property ranges, shadow limits and ordering rules.

Open `?example=native_composition` to pause the animated GLB, adjust blur
and move the glass above the scene. Register the lagoonGrid Canvas painter
from studio.js when embedding it in a custom host. A composed scene uses
an offscreen multisampled GPU texture. Completed readbacks supply the
material layer. Embedded custom Canvas painters use the same readback path.
Regular browser controls remain interactive during readback.

Use `?example=native_rig` to scrub a clip or `?example=native_shader` to
inspect a [custom stage pair](NATIVE_SCENE3D_HOST.md#animated-meshes-and-custom-stages).
The example WGSL uses vertex entry point vert and fragment entry point frag.
Supply same-origin shaders up to 64 KiB each. Mesh buffers update on pose changes.

### Transparent scene backgrounds

In the browser, the `background` of a `Scene3D` accepts an alpha channel.
`background: #00000000` leaves the area around the meshes transparent, so
the page behind the scene shows through. `PostProcess` keeps that
transparency, and bloom that spills past the meshes is drawn over the page.
Desktop scenes still require an opaque background.

## API bridge

A composed document can talk to its own server through a bridge declared
after its signals:

```
mut email = signal("")
mut api = bridge("/ui/sync", "email")
Button("Send", onClick: { api_cmd = 1 })
```

The declaration adds `api_cmd` (int), `api_busy` (int) and `api_error` (str).
The host sends command 0 when the document mounts and sends again whenever
`api_cmd` becomes nonzero. Each request is a same-origin POST of
`{"cmd": n, "state": {...}}` with the `x-mui-bridge: 1` header and same-origin
cookies. The server answers `{"state": {...}}` with new values for declared
signals. The reply is applied as a whole; an unknown signal rejects it and
sets `api_error`.

The path must be an absolute path on the same origin. Up to 96 input signals
of 64 KiB each are sent, replies are limited to 256 KiB and requests time out
after 30 seconds. A reply to a nonzero command may include `"redirect"` with
an HTTPS address, such as a hosted checkout, or an address on the same
origin, and the page navigates there.
Servers should still check the `Origin` header.

Pass `{viewport: true}` to `mount` to lay the document out at the size of the
browser window, so `Window.width` and `Window.height` follow it.

## Clicks on a composed group

A composed `HStack`, `VStack`, `ZStack`, `Stack`, `Text`, `Image` or `Rectangle` with `onClick` is one pointer target for its whole box. A control inside the group still receives its own click. The spoken name joins the `Text` labels inside the group, including labels behind `if`, `for` and `match`. An image path is not used as the name. A flat `Button` that sets `paddingLeft`, `paddingRight`, `paddingX` or `padding` is as wide as its label plus that padding.

```mui
HStack(gap: 6, alignment: center, onClick: { page = 0 }) {
  Image("brand/mark.png", width: 26, height: 26)
  Text("NexusLLM", size: 18, weight: bold)
}
```

A composed `Image` also accepts a PNG data URL, `data:image/png;base64,...`, up to 96 KiB. The picture is decoded from that text. Other `data:` sources and remote addresses are refused. A signal may hold the data URL, so a page can show a freshly drawn image without writing a file.

```mui
Image("${qr}", width: 196, height: 196)
```

## External links in composed views

A composed `Button` with a literal `href` opens that address when it is
activated by pointer or keyboard. Only HTTP(S) addresses without credentials
and plain `mailto:` addresses are accepted. The browser opens web addresses in
a new tab without access to the opener. An `onClick` action on the same button
still runs.

```mui
Button("Terms", variant: "flat", href: "https://example.org/terms")
```

## Least height of composed stacks

A composed stack without a fixed `height` honors `minHeight`. A column with
`minHeight` shares the remaining space among its `Spacer` children, which lets
a footer rest at the bottom of a short page and follow the content of a long one.

```mui
Scroll(width: Window.width, height: Window.height) {
  VStack(width: Window.width, minHeight: Window.height, gap: 0) {
    Text("Content")
    Spacer()
    Text("Footer")
  }
}
```

## Display density

The browser host reports `devicePixelRatio` to the composed renderer. Shapes,
images and embedded `Scene3D` layers are drawn at that density, up to 3x and
within a budget of about four million pixels per frame. Layout and input stay
in CSS pixels. On devices whose main pointer is a finger (`pointer: coarse`)
the backing stops at 2x; text stays in the DOM at the full density.

## Dimension functions

Sizes accept `min(a, b)`, `max(a, b)` and `floor(v)`, so a grid can count
the columns that fit: `floor(Window.width / 240)`. Window metrics, signals
and conditions may share one expression:
`height: Window.height - (open > 0 ? 60 : 0)`.

## Frame updates

Assets of a document are fetched in parallel, and the document parsed to list
them is the one that is mounted. After the first frame the runtime sends only
what changed: `changed` lists `[index, control]` pairs, a control that only
moved travels as `[x, y, w, h]`, and signals, labels and scenes the host
already holds are left out. A label is `[text, x, y, size, color, bold]` and,
when it is laid out, the box, alignment and clip; the family from `font` is
always the last field, empty when the control uses the host default. A runtime
that answers the mount with `"runs": true` accepts event 17 on control 0, and
from then on a row `[first, count, dy, clipped]` reuses `count` labels the host
holds from index `first`, moved down by `dy`, together with their clips when
`clipped` is 1, and a frame that shows the same labels sends `null`. Hosts
that do not ask keep receiving whole rows, so a `host.js` cached from an
earlier release still shows text. Give every file of the runtime the same
revision in its URL (`host.js?v=...`), because Safari reuses preloaded modules
whatever their cache headers say. Signals carry a stamp, so a frame whose signals
were not written skips comparing them. The
host redraws the backdrop and uploads the composed frame only when they
change, and an animated embedded scene advances without laying out the page
again. Embedded scenes advance at most 60 times a second, and less often on
machines where each pose is costly.

The GPU keeps the last composed frame, and only the areas painted since then
are uploaded; narrow areas are packed into contiguous rows first. An embedded `Scene3D` that nothing lies over is blended over
that frame by the GPU instead of being read back into the backing store.
Scenes that are covered keep the read-back path, and hidden scenes pause.
The 2D fallback keeps the last frame in the same way and converts only the
areas that changed.

## Scrolling

When a `Scroll` moves its content over a plain backdrop, the renderer shifts
the pixels it already has and paints only the uncovered strip and whatever
else changed. The GPU shifts its copy the same way, so only those areas are
uploaded. Those areas stay separate when joining them would repaint a much
larger box, such as a full-width strip meeting a tall card. The scroll step
is measured in backing pixels, so a fractional display scale still carries
the frame. Content outside the visible area is skipped at every depth, and the
styles of each element are resolved once per layout. The browser host gathers
the wheel steps of one refresh into a single event and moves the labels of a
scrolled area together on one layer. The targets of the outermost `Scroll`
travel the same way: `ride` gives the visible area and the origin of its
content, and those targets are placed relative to that origin, so scrolling
moves a single element. While a page
scrolls in the browser, hover effects hold still and `animateIn: slide`
content that scrolls into view appears in place; entrances still play when a
page opens. When only the frame at rest is missing, `settle` gives the
milliseconds until it is due, and the host waits instead of ticking on every
refresh. Clickable groups outside the view only keep their place among the
targets, and flat buttons whose caption color is fully transparent send no
label; the caption still names the button for assistive technology.

On touch screens a vertical swipe scrolls even when it starts on a button, a
hovering card, a clickable group or an unfocused text field, and that press
does not click. A flick keeps gliding, and touching the page stops the glide.
Sliders, segmented controls and `MouseArea` drags keep their own gesture.

A finger never triggers hover. A press shows after 90 ms or on release, so a
swipe that starts at once draws no pressed state. The host sends the wheel
event `"x,y,dy,2"`, which moves the content directly and clears the pointer.
Text fields follow the content by transform and keep their focus. Embedded
scenes hold their pose while a finger scrolls, and a press on a glide that is
nearly over still clicks.

```js
import {createTouchScroll} from './touch.js';
const touch = createTouchScroll({scroll: (x, y, dy) => move(x, y, dy)});
touch.down(1, 50, 400, 0);
touch.move(1, 50, 300, 16);
touch.up(1, 32);
```

### Native scrolling

On touch screens the browser can scroll the content of a `Scroll` by itself,
so a swipe or a flick needs no frame from the runtime. The runtime draws the
content about one and a quarter views beyond each edge of the visible area on
a sheet, and the host places that sheet in an element with `overflow-y: auto`,
cut into canvas tiles 256 pixels tall. Labels, targets and embedded scenes
travel in the same element. The runtime hears the new offset only when the
view nears an end of the sheet, when the scroll rests for 160 ms, or before
input. Content that scrolls into view shows in place, without an entrance.

`mount(root, source, {nativeScroll: true})` turns it on for any pointer and
`nativeScroll: false` turns it off. The default follows `(pointer: coarse)`.

A sheet is used when the page has exactly one `Scroll` over a plain backdrop,
at a whole display scale, holding stacks, `Text`, `Rectangle`, `Spacer`,
`Image`, `Divider`, `Ring`, flat buttons, text fields and uncovered embedded
scenes. Modals, glass, blurs, sliders, sticky content, automatic ink colors,
scrolls with `onReachEnd`, `focusTick` or `anchor`, more than one `Scroll` and
anything drawn over the scrolled area keep the scrolling described above, and
the host switches between the two as the page changes.

A runtime that answers the mount with `"sheets": true` accepts event 18 on
control 0 to turn sheets on and event 19 with the offset the browser reached.
Frames then carry `sheet`, whose `at` is `[number, x, y, w, h, offset, max,
top, height, margin]`, with pixels, `dirty` areas, `shift` and labels in the
coordinates of the content. Scene layers on the sheet have `"ride": true`.
Event 20 on a target presses, clicks and releases in one frame.

```js
import {createSheet, needsSheet} from './touch.js';
const sheet = createSheet({heap: () => memory, follow: (y) => report(y)});
root.append(sheet.box);
sheet.show(frame.sheet);
```

## Browser differences

With WebGPU disabled, ordinary forms use CSS and custom painters use a
2D fallback. A browser window may use a transparent `background`, and the
page behind the canvas then shows through. A desktop window still needs an
opaque background. A 3D document reports a missing adapter. A lost device
requires remounting to restore GPU surfaces; until then a composed view keeps
drawing its frame on a 2D canvas. The DOM handles text, forms,
keyboard input, media, gesture targets and sandboxed frames. FileDrop
exposes filenames only. The host never reads or uploads dropped files.
Local fonts use FontFace. Browser autoplay, codecs and embedding rules
apply. The portable backdrop and material tiles run the desktop C recipes
in WASM. No platform-specific desktop effects are requested.

Use a self-contained view with a vertical root. Literal entry defaults,
bounded static layouts, conditional Text pairs and simple signal writes
are supported. See [the inventory](PARITY.md) for differences from SDL.
The document limit is 512 KiB. Existing SDL builds keep their own renderer.

## Test

With playwright-core available to Node, run
`node mocida/tools/check-mui-web.cjs` after building the sample.
The test uses Edge on Windows or a Chromium executable at CHROMIUM_PATH.
It needs a WebGPU-capable adapter. `node --test mocida/tools/check-mui-bridge.mjs` checks the API bridge client and `node --test mocida/tools/check-mui-serve.mjs` checks the development server. `node --test mocida/tools/check-mui-touch.mjs` checks touch scrolling, label runs, adapter requests and the 2D presenter. `node --test mocida/tools/check-mui-startup.mjs` checks startup preparation, asset packs and shared pipelines. It checks rendered pixels, signal events,
responsive layout and a second run with WebGPU disabled. It mounts all 64 example documents and checks that the custom Canvas and the 3D frame respond to their shared signal.

The [composed layouts](PARITY.md#composed-layouts-on-windows-and-the-web)
share measurement, clipping and material sampling with the desktop host.
The runtime rasterizes the backing store in WASM. WebGPU displays it as a
BGRA texture using the Canvas pipeline. Labels and standard editors stay
in the DOM. Slider and switch targets expose ARIA values and keyboard input.
Arrow keys, Home and End adjust a focused slider. Space toggles the switch.

Open `?example=material_workbench` and drag the lens over the chart.
Use the wheel in `?example=glass` to reveal the grain controls. In
`?example=css_rest` wheel events first move the innermost list. Once the
list reaches its edge, remaining movement goes to the outer document.
