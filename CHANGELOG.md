# Changelog

All notable changes to this monorepo.

## [Unreleased] — visual & layout polish

### Added
- A composed `Image` draws a PNG data URL (`data:image/png;base64,...`, up to 96 KiB), including one held in a signal. Other data URLs stay refused.
- Faster startup for the browser host: `prepare` compiles the runtime and opens WebGPU before the
  document arrives, later mounts reuse the compiled runtime, and `mount` accepts packed `assets`,
  a custom bridge `fetcher`, `awaitReply`, `deferScenes` and `gpu: false`. GPU pipelines compile in
  parallel and once per device. A mounted view offers `set(values, cmd)` and `scrollTo(y)`.
- `python build.py serve` (`mocida/tools/mui-serve.mjs`): development server for browser builds,
  limited to this computer unless `--allow` admits networks or `--tunnel` opens a Cloudflare quick tunnel.
  `--tunnel-approve` admits tunnel devices one by one from the host computer.
- Native browser scrolling for composed views on touch screens: the content of a plain `Scroll` is
  drawn ahead on a sheet that the browser scrolls by itself, with embedded scenes riding along.
  `mount` accepts `nativeScroll` to force it on or off; other layouts keep the previous path.
- Touch scrolling in composed browser views works over buttons, cards and text fields, with momentum.
- **CSS-parity visual APIs** on `UIWidget` / Stack / Rectangle / Grid / Text:
  multi-stop + radial + conic gradients; separable Gaussian `filterBlur`;
  `backdropBlur`; sheen / reflection; inset + dual shadows; dashed/dotted
  borders; per-corner radii; scale/translate/origin; hover/focus styles;
  flex wrap/grow/shrink/stretch; min/max/aspect; position fixed/sticky;
  grid `fr` weights + col/row span; Stack rounded overflow mask.
- **MUI props** mirroring the above (`STYLE.md`); units `%` / `vw` / `vh` /
  `rem`; `srcset` (`Nx`); `animateIn` presets (`fadeIn` / `popIn` / `slideUp`);
  multi-prop `transition`.
- Native views on iOS 16 or later (`mocida/src/native/uikit.mm`): UIKit controls, scrolls, dialogs,
  safe area, keyboard, and Liquid Glass on iOS 26 with lists that scroll under it. `cmake -S mocida/src/native -DCMAKE_SYSTEM_NAME=iOS`
  builds `libmocida_native.a`. Canvas, surface, gesture, file drop, video and web views are refused.
- `uikit/native_app.h`: the same native views for a program with its own thread and only numbers
  and text to pass, such as Mikasa compiled to an object. Works on every native host.
- Demos: `mui/examples/visual_fx.mui`, `css_polish.mui`, `css_rest.mui`.
- Docs: `mui/STYLE.md`, `mocida/docs/VISUAL.md`; MUI README/SPEC brought current.

- Composed native views: `pickMany` for the file picker; `filesSignal` and
  `onFiles` for files dropped on the window and files or pictures pasted into a
  text field (Win32); a clock state (4) for `Ticks`.
- `mui-native` jobs: `SWAP name old new` sets a signal only while it still is
  `old`. What a job prints wakes the window at once.
- `Scroll` in composed views: `runUnder: true` goes on under what follows it in its column, so
  rows pass behind a glass bar and rest above it; `onReachStart` and `onReachEnd` tell that an end
  is near; `holdItem`, `holdFrom` and `holdTick` keep the row being read in place while others come.
- `Image` plays a short MP4 without sound, as it does an animated WebP (Win32).
- `mui-native` can carry an app inside itself, made by `mikasa build --backend native`; its tray
  icon is drawn at the size the taskbar asks for.
- `borderStyle: "dashed"` in composed views follows the whole border, round corners too:
  `borderDash` and `borderGap` give the lengths, `borderFlow` makes the dashes walk (pixels a second).
- `dragSignal` of a `TextField` holds how many files are being dragged over the window, 0 when
  none are, to show where they can be dropped (Win32).
- `Ticks`: the hands of the clock (4) turn, and state 5 is a warning mark.
- `Image` takes `onClick` in composed views.
- `onEscape` on any element of a composed view: the key goes to the one on top. Escape no longer closes
  a window (Win32).
- `Video` with `controls` takes `onClose` in composed views: a close button over the picture (Win32).
- `focusItem: -1` of a `Scroll` glides to the end of its content on each `focusTick`.

### Changed
- Lighter scrolling in composed browser views: touch screens draw the backing at up to 2x, moved labels
  travel as runs, a resting scroll waits for one settling frame, and offscreen clickable groups are skipped.
- The 2D fallback of composed views shifts scrolled pixels and converts only the changed areas.
- Composed native views repaint only the areas that changed since the last
  frame. `MOCIDA_FULL_REPAINT=1` draws every frame whole, to compare.
  Still panels under what moves are kept, not drawn again on each frame. A frame
  that comes out the same as the last one is not painted again (Win32).
- The mouse wheel glides to its place in composed views; touchpads and other small
  steps still move directly. Moving frames follow the screen refresh instead of a
  16 ms timer (Win32).
- Composed native views present through a flip-model swap chain drawn on the GPU
  (Win32), without a trip through GDI. Without one the old way still works.
- Scrolling a composed view repaints less: a change behind glass spreads only as far
  as light travels in it, glass over still pixels keeps its own, and the layout is
  used again. Large panels, pictures and blurs are painted on all cores.
- Pictures of a composed view are read and decoded beside the drawing, kept only as large as they
  are shown, and given back one a frame. Animated ones are decoded as they play.
- A glass with `occlude` also cuts a video that reaches under it.
- `filterBlur` no longer draws a frost veil — real blur of painted pixels.

### Fixed
- Embedded 3D scenes in the browser no longer draw at twice the display density. On touch screens
  they move at up to 30 poses a second and wait while scrolled out of view.
- A quick tap in a composed browser view draws the page once, and a tap draws no focus ring.
- Text no longer goes missing when a browser pairs a cached older `host.js` with a newer runtime:
  runs of labels are sent only to hosts that ask for them.
- A composed view that loses its WebGPU device keeps drawing on a 2D canvas, and `mount` accepts
  `onLost` so a page can mount again. An adapter refused once is requested again.
- Touch scrolling no longer leaves hover effects animating or hides text fields while they move.
- Sizes that mix window metrics with conditions on signals, such as `Window.height - (open > 0 ? 60 : 0)`.
- Text fields in a composed `Scroll` no longer turn white while it moves (Win32): their text is part of
  the frame until they rest, and their windows come back together, already painted. Scrolling past
  many fields now moves on every refresh of the screen.
- A gliding `Scroll` ends its way at an even pace, not one point every few frames.
- A text field without a material is cut by the `Scroll` around it.
- Moving pictures keep the round corners of what holds them and the pill behind their `note` (Win32),
  and a clip is decoded at the size it is shown, up to 400 pixels. An `Image` with one side given takes
  the other from an MP4 too.
- Text under a glass, a shade or a picture of a composed view is blurred and dimmed with the rest;
  it used to stay sharp above it unless the glass had `occlude: true`.
- `color: auto` on a composed `Text` follows the pinned ink and the desktop
  behind the window, like buttons and pictures.
- A thread that printed text behind glass no longer hangs when it ends (Win32).
- `color: auto` outside the painted area no longer repaints the whole view on each
  frame.
- Turning the wheel again with the pointer at rest scrolls again.
- The windows of the pointer areas no longer move on each frame of a scroll, which took
  20 ms or more: they wait until the content stops or the pointer is used (Win32).
- A frame a little longer than the refresh no longer waits for a whole extra one (Win32).
- An opaque picture hides the text under it, as a filled shape does.
- A click on a view that repaints under a pointer at rest is no longer taken for a drag (Win32).
- A text with `flexGrow` in a row is cut, with its ellipsis, at the width the row gives it.
- A background command that ran for a while and stopped starts again at once, and the log
  says how it ended.

### Known limits
- Sticky: top in Scroll first. Grid: no `minmax()` yet. SVG remains raster.
- Huge blur regions may use mip dual-filter instead of Gaussian.

## [v0.5.0] - 2026-06-03

This release introduces **MUI**, a declarative UI layer over mocida — write a
`.mui`/`.crm` file and render it as a live mocida window — plus media
components (Video, WebView) and a round of text-rendering quality fixes.

### Added
- **MUI runtime + `mui-dev` host**: render declarative `.mui`/`.crm` documents
  as real mocida UIs (`cforge run x.mui`). Reactive `signal()` state with live
  text/structural updates, hot-reload on save, components with params +
  cross-file `import`, styling + anchors, and an `app { … }` window/bundle
  block. Widget parity for the visible widget set.
- **`onKeyInput` keyboard handlers** on any widget (`{ |event| … }`), keyed off
  SDL key names; supports signal mutations and `println!` debugging.
- **MUI `Video` component** wrapping `UIVideo` — `source`, `width`/`height`,
  `fillMode`, `autoplay`, `repeat` (looping; `loop` is a reserved word),
  `muted`, `volume`.
- **MUI `WebView` component** wrapping `UIWebView` (WebView2 / WKWebView /
  WebKitGTK) — initial `url`, `radius`, `border`.
- **Cross-platform `Video` corner radius** (`UIVideo_SetRadius` /
  `UIVideo_GetRadius` across the Windows / Linux / macOS / fallback backends);
  the rounded composite runs in the shared SDL render path, so it looks the
  same on every platform.
- Expanded Rust bindings for the new C surface (stack justify, margins, key
  callbacks, min/max size, renderer selection).

### Changed
- **Text rendering quality**: glyph textures are snapped to the integer pixel
  grid and carry a transparent border, so a fractional or scaled (HiDPI/SSAA)
  blit no longer shaves descenders or edge AA rows; centered text now stays
  centered when a reactive label grows past its estimated width box; default
  font hinting is `LIGHT` (rounder glyph apexes, still crisp).
- Split the 5063-line `window.c` into focused include units.
- Registered the vendored SDL/SDL_image/SDL_ttf trees as git submodules.

### Fixed
- **macOS**: disabled mimalloc's `MI_OVERRIDE` (process-wide malloc-zone
  interpose) which was hijacking the Rust side's allocations and aborting every
  `.mui` with "pointer being freed was not allocated" (SIGABRT). mimalloc stays
  enabled for the C library on all platforms.
- Rust bindings: use inferred casts for bindgen newtype enums.

## [v0.4.1] - 2026-05-30

Mocida agora é verdadeiramente multiplataforma: além do Windows, esta release
traz backends nativos completos para macOS, Linux e iOS, um instalador e um
fluxo de release que cobrem os três desktops, e a reorganização do projeto em
monorepo (toolkit C + bindings Rust).

### Added
- **macOS**: backend de webview (WKWebView), backend de vídeo (AVFoundation) e
  seleção explícita do render driver Metal com dicas de baixo consumo de GPU.
- **Linux**: backend de webview WebKitGTK completo (navegação, scripts,
  cookies, callbacks) com fallback gracioso quando nenhum backend foi compilado;
  vídeo via GStreamer; enumeração de fontes do sistema; `UIApp_SetMinSize` /
  `SetMaxSize`.
- **iOS**: build de `.ipa` (não assinado) do demo, backend WKWebView via UIKit
  com toque funcionando no simulador, ícone do app, componente `Screen`,
  layouts móveis responsivos, fontes customizadas empacotadas, trava de
  orientação e barra de status opcional.
- **Safe-area insets** (notch) cross-platform, com relayout em rotação.
- **Sistema de bundle/assets** (`mocida://`), manifesto `app.bundle`, nome do
  app, background e ícone de tray.
- **Instalador GUI single-file** e empacotador de release cross-platform
  (Windows / Linux / macOS), com SDK + instalador por plataforma.
- **Workflow de CI de release** (GitHub Actions): build nativo em
  windows/linux/macos anexando todos os assets a uma única tag.
- **Apps de exemplo** standalone e paridade de features nos bindings Rust
  (binding de safe-area, color setters, font styles, helpers de widget, etc.).

### Changed
- **Reestruturação em monorepo**: toolkit C em `mocida/`, bindings Rust em
  `mocida-rs/`, com tooling na raiz (`.clang-format`, `rustfmt.toml`,
  pre-commit).
- **Tooling portado para Python** cross-platform (`build.py`, `setup.py`,
  `release.py`, `docs.py`); orquestrador de build em estilo task-runner;
  scripts `.bat`/`.ps1`/`.sh` antigos removidos.
- Debug overlay agora é opt-in em runtime (`UIDebugOverlay_SetEnabled`) e
  funciona em qualquer build.
- Otimizações de render: TAA/FXAA residentes na GPU, batching de
  RenderGeometry, cache de texturas de labels de abas e de imagens com cantos
  arredondados.

### Fixed
- **macOS**: texto não renderizava (fontes resolvidas contra caminhos mortos);
  vazamento de `CGColor` por frame na borda do WKWebView.
- **iOS**: app preenche a tela inteira (layouts proporcionais); relayout
  correto quando a safe-area se estabiliza um frame depois.
- **Linux**: segfault do GStreamer no init do vídeo; vazamentos de memória em
  destroy de containers (grid/scroll) e na enumeração de fontes no shutdown.
- Auto-recuperação de diretórios vazios de SDL/SDL_image/SDL_ttf/mimalloc em
  clone novo.
