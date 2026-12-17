# mocida.js

The first TypeScript binding for Mocida. This Node.js package calls
the **same portable C appearance code** as the native desktop and SDL
renderers; it does not duplicate the recipes in JavaScript. It needs
neither SDL, a display server, nor the Rust toolkit.

This first slice covers default light/dark palettes and CPU-generated
Liquid Glass, Liquid Metal, and Vibrancy backdrops. It is **not** a browser library, a UI or 3D
renderer, a MUI launcher, or a complete port of the mocida.rs API. It does
not capture the desktop or create real OS translucency.

## Build and test

Use Node.js 22+, CMake 3.16+, a C11 compiler and matching
[Node SDK headers](https://nodejs.org/download/release/). Windows also needs
the SDK's `node.lib` for the architecture used by Node and your compiler.
The build looks in common Node installations and node-gyp SDK caches; it
does not download an SDK or run a global installation. To use another SDK,
set `MOCIDA_NODE_INCLUDE_DIR` to its `include/node` path and, on Windows,
`MOCIDA_NODE_IMPORT_LIBRARY` to its `node.lib` path.

From a Mocida checkout:

```sh
cd mocida.js
npm ci --ignore-scripts
npm run build
npm test
```

`npm run build` compiles the Node-API addon and emits ESM and TypeScript
declarations in `dist/`. The only npm dependencies are pinned build-time
tools. Use a clean build directory for a different platform or architecture.
There are no registry releases or automatic platform downloads in this
slice. To use a built package from another project on the same platform and
architecture, run `npm pack` locally and install the resulting tarball.

## Use from TypeScript

```ts
import { getAppearancePalette, renderBackdrop, sampleBackdrop } from "mocida.js";

const palette = getAppearancePalette("dark");
const surface = {
  material: "liquid-glass",
  paper: palette.paper,
} as const;
const center = sampleBackdrop(0.5, 0.5, surface);
const pixels = renderBackdrop(640, 360, surface);
```

- Palette and sample colors are packed `0xRRGGBB` numbers. Choose
  `"none"`, `"liquid-glass"`, `"liquid-metal"`, or `"vibrancy"` as the material.
- Coordinates are in `[0, 1]` with a top-left origin. Set
  `reducedTransparency: true` to use the solid paper color. Omit `paper`
  to use the shared light palette's paper.
- Tiles are owned `Uint8Array`s, in row-major RGBA8 (alpha 255). Each edge
  includes its normalized endpoints; a one-pixel axis samples its center.
  Each dimension is an integer from 1 to 4096, with at most 4,194,304 pixels
  per call. Rendering is synchronous. For large tiles in responsive Node
  programs, use a worker rather than rendering inside a request loop.

The tests check the real native binding, reduced transparency, coordinate
and color validation, output layout, and the TypeScript declarations. The
native tests passed on Windows x64 and Ubuntu x64 under WSL with Node
22.18.0; neither addon imports SDL. The macOS build path is provided but
has not been run. This package does not ship prebuilt addons.
