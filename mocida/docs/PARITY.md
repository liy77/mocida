# Native renderer parity: coverage and release gates

The desktop SDK ships only native hosts. Both `native` and `auto` use the platform backend and reject unsupported views. References to the retired SDL dispatcher below describe historical comparisons. Component coverage does not imply every property works on every platform.

All 56 recognized component names, including aliases, have at least one
bounded native route. The opt-in GPU feature and platform dependencies still
apply. See [artwork](../../mui/examples/native_artwork.mui),
[links](../../mui/examples/native_links.mui), [Switch](../../mui/examples/native_switch.mui),
[Popup and Spinner](../../mui/examples/native_popup.mui) and
[2.5D parallax](../../mui/examples/native_scene25d.mui) for runnable examples.

The native and web form hosts additionally accept a controlled
[Menu with MenuItem actions](../../mui/examples/native_menu.mui) as a popup.
These names are outside the SDL dispatcher inventory.

The [web host](MUI_WEBGPU.md) uses this same form model. Its browser test
mounts every .mui example in the repository and checks rendered WebGPU surfaces. Run
the [studio](../../mui/examples/native_gpu_studio.mui) for a signal-driven
custom Canvas alongside an illuminated scene. The native and browser hosts
also handle the parameter defaults and conditional labels in the original
hello and counter examples.

## Composed layouts on Windows and the web

The gallery contains 64 documents. The eight styled examples use a shared
layout and backing store with platform text, buttons and editors.
The desktop host presents it through the Canvas painter. WebAssembly sends
the pixel buffer to a WebGPU texture and exposes the labels in the DOM.

| Documents | Behavior to check |
| --- | --- |
| `css_polish`, `css_rest` | Hover a scaled box, tab into the editor, scroll the nested list and the outer document separately, inspect sticky headers, wrapped chips and fractional grid spans |
| `visual_fx` | Gradients, reflection, sheen and timed fades |
| `glass`, `materials` | Change material, blur and grain, move the slider and toggle the warm finish |
| `material_interaction`, `material_workbench` | Tilt highlights with the pointer, change alloy and drag the lens over the chart |
| `native_nacre` | Scrub two GLB morph weights, change the opacity of the crossing cubes and adjust the custom pass between two built-in effects |
| `native_prism` | Move the light and change opacity, power, bloom and focus over the 3D scene |
| `native_liquid_controls` | Check autonomous metal motion, press to stir, morph grouped shapes and test keyboard, pointer and bound text input |
| `native_surface_lab` | Switch alloys, drag and merge glass, change shape, interaction, RGB tint, rim lighting and blur with the twelve sliders and material controls |
| `native_composition` | Pause a skinned GLB under a glass lens and a custom Canvas |
| `native_rig`, `native_shader` | Scrub the Glide clip and inspect the custom shader pipeline |
| `swift_stacks` | Resize nested stacks, change the light level and switch the conditional grid label |

The composition pass expands bounded integer ranges and conditional subtrees.
It keeps the number and order of interactive targets fixed. Text can wrap by word or character, shrink or display an ellipsis.
Text measurement is approximate. Native controls and labels are separate
from the sampled color layer.
A glass panel samples earlier shapes, material regions and offscreen scene
pixels. Desktop Canvas geometry and completed WebGPU Canvas readbacks
also contribute pixels. Labels and editors are separate.
Timers, wheel routing and keyboard focus for the composed layer are integrated
on Win32 and the browser. Other desktop hosts need independent validation.

`variant: "flat"` on Button and text inputs keeps the authored background and
border without the glass material. Conditions may compare `Window.width` and
`Window.height`, and the browser host loads PNG images used in composed
layouts. The browser host also supports the [API bridge](MUI_WEBGPU.md#api-bridge).

## What the inventory measures

[`mui-parity.json`](mui-parity.json) inventories the concrete widget branches
in [`build_element`](../../mocida-rs/mui-runtime/src/lib.rs), including aliases.
It records the native component **subsets**, property families with remaining
gaps, and standalone graphics experiments. It is a source inventory and test
plan, not an assertion that every listed SDL feature works on every OS.

```sh
python3 mocida/tools/check-mui-parity.py --json
```

To test actual startup, pass the path to a standalone executable built
with the scene and WebView features. This optional gate reports each
rejected form and returns a failure until all examples pass.

```sh
python3 mocida/tools/check-mui-parity.py --probe build/rust/native/mui-native --json
```

This probe covers startup and native button dispatch. The browser suite
also checks pixels, interaction and resize. Neither test exhausts every
property combination or checks visual identity with SDL.

The checker fails if an explicit SDL widget route is missing or stale in the
catalog. A routed name can still have unsupported props, missing OS
dependencies or a different keyboard/visual contract. Win32, AppKit and GTK
use the same strict MUI eligibility rules; each OS needs independent runtime
evidence. Native standalone graphics experiments are not counted as MUI
widgets.

| Layer | Native now or staged | Still missing for parity |
| --- | --- | --- |
| Forms | Stock controls, [radio groups](NATIVE_NAVIGATION.md), [plain multiline TextArea](native-textarea.md), [fixed collections](native-collections.md) and [owned modal Dialog](native-dialog.md) | Style/handler breadth, rich editing, adaptive/virtual collections and arbitrary modal layout |
| Scrolling and navigation | [Bounded nested and two-axis Scroll](native-scroll.md), [conditional tabs](native-tabbar.md), segmented controls and [actionable NavBar](NATIVE_NAVIGATION.md) | Drag/scripted offsets, styled bars, dynamic pages/Canvas tabs, navigation icons and advanced routing |
| Styling, composition, input | Shared appearance, [static ZStack, rounded shapes and captured MouseArea drags](NATIVE_COMPOSITION.md), [portable regions over flat layers](native-material-regions.md), [primary-pointer gestures](native-gestures.md) | Arbitrary hit regions and transforms, touch, nested gesture arbitration, sampling Canvas/3D/native widgets, rich text wrapping |
| Custom 2D | [SDL-free Canvas and decorative TabBarCanvas](NATIVE_COMPOSITION.md), using Direct2D/DirectWrite, Cairo/Pango or Core Graphics | General draw/clip/input and interactive tab parity, rich painter and complex nested composition |
| 2.5D/3D | [Opt-in Scene3D](NATIVE_SCENE3D_HOST.md) with perspective or 2.5D parallax, bounded OBJ/PNG, skinned GLB clips, up to eight cameras, planar shadows, ShaderPass, composed glass and [D3D12/WebGPU scene effects](NATIVE_SCENE3D_HOST.md#dynamic-scene-effects) including dynamic lights, shadow rays, BSP-split alpha, GLB position morphs, material maps and ordered custom post passes | Full PBR, sprites, normal and tangent morphs, branched post graphs, editor picking and arbitrary overlapping UI |
| Media/platform | Local still images, scoped fonts, [local file drops](native-file-drop.md), [local video](NATIVE_VIDEO.md) and [opt-in WebView](native-webview.md) | Responsive/network images, video transport controls, richer web features, optional OS services and accessible interaction |

See [native controls](NATIVE_UI.md) for the supported form grammar and tests,
or [graphics routing](EXPERIMENTAL_GRAPHICS.md) for the differences between
rendering experiments and the SDL production path.

## Game-settings acceptance fixture

[`native_field_settings.mui`](../../mui/examples/native_field_settings.mui)
is a self-contained settings form with tabs, a scroll viewport, sliders, a
toggle and an apply action. It uses only authored demo data. Use this same
file for the native/SDL comparison; it does not change audio, write a save
file, or imply a downstream game has been migrated.

The desktop workflow stages the standalone binary in an empty directory,
checks for the expected platform linkage and rejects SDL or the hybrid
Mocida library. It probes a real control event in several forms, including
this fixture, and requires strict mode to reject an unknown control before
mounting a window. To rerun with an already-built executable:

```sh
xvfb-run -a python3 mocida/tools/check-native-artifact.py \
  build/mui-native/native/mui-native --backend gtk3
```

On macOS, use `--backend appkit` without Xvfb; on Windows, pass the
`.exe` with `--backend win32` and provide LLVM's `llvm-readobj` on
`PATH` or with `--pe-inspector`. The hidden probe is not a keyboard,
pixel, GPU, performance or interactive gameplay test.

## A feature is done when the same app passes

The [Range Lab action verifier](DOWNSTREAM_ACCEPTANCE.md) checks equal
menu and camera state across SDL and strict Win32, including assets and
Unicode editing. It does not establish equal renderer pixels or save/audio
support.

1. **Choose a feature and one reusable fixture.** Keep the exact source,
   resources, initial state and actions fixed. Check state, focus order,
   keyboard and pointer behavior, hit testing, overflow/clipping, DPI,
   resize/anchors and accessibility. Include at least one unsupported case
   that must fail in strict native mode rather than disappear or start SDL.
2. **Prove real runtime coverage.** Run on Windows, Linux and macOS, using
   each platform's physical display and GPU where relevant. Distinguish
   compile-only, missing device, software GPU emulation, and hardware pixels.
   Keep the SDL compatibility test running. Record tolerances and inspect
   same-frame captures rather than requiring glyph rasters to be identical.
3. **Prove the SDL-free artifact.** Check runtime imports and launch
   representative forms, Canvas and a real Scene3D view on clean systems
   without SDL libraries. Compare state, output pixels, startup/memory and
   frame-time distributions. Report CPU submit/readback and GPU performance
   separately. A portable mesh or painter probe is not sufficient.
4. **Gate downstream ports on their actual requirements.** Audit the
   target application's UI, resources, input and graphics dependencies
   read-only first. Confirm all required features in strict mode on the
   targeted OSs before modifying the application. Do not hide missing engine
   behavior with a silent SDL fallback.

## Remaining release work

- [ ] Pair strict-native and SDL screenshots and actions for a representative
  menu and 3D scene, with keyboard, pointer capture, nested scrolling,
  clipping, focus order, resize and DPI checked independently. Report
  startup, CPU, RAM and frame time with the exact runner and fixture.
- [ ] Finish production scene materials, textures, lighting and shadows;
  verify ordering and blending, custom shaders, asset handling and
  Scene3D/Canvas/overlay composition. Test presentation on actual displays
  independently of offscreen pixels or submission counts.
- [ ] Extend native control properties and event handling. Cover reactive
  pages, collection virtualization, dialog styles, media playback, web
  content and file drop, not just constructor names.
- [ ] Validate interactive regional Glass, Metal and Vibrancy with real
  authored content under the effect, drag/hover, resize, DPI and reduced
  transparency. Distinguish portable optics from Apple compositor output.
- [ ] Finish equivalent TypeScript window lifecycle, callbacks and IME,
  backend-neutral drawing, windowed GPU resources and tests on all desktop
  hosts, while keeping unsupported combinations explicit.
- [ ] Run the no-SDL packaging and launch gate with representative input,
  audio, resource loading, save/load and performance on target hardware.
  Validate physical macOS Metal/Glass and a physical Linux Vulkan driver
  separately from hosted or software-rendered tests.
