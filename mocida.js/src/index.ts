import { createRequire } from "node:module";

export type Appearance = "light" | "dark";
export type BackdropMaterial = "none" | "liquid-glass" | "liquid-metal" | "vibrancy";

/** Packed, opaque sRGB colors in 0xRRGGBB format. */
export interface AppearancePalette {
  readonly paper: number;
  readonly surface: number;
  readonly ink: number;
  readonly muted: number;
  readonly accent: number;
  readonly onAccent: number;
  readonly accentHover: number;
  readonly accentPressed: number;
  readonly border: number;
  readonly track: number;
  readonly knob: number;
  readonly focus: number;
  readonly materialTint: number;
  readonly switchOff: number;
  readonly disabledBackground: number;
  readonly disabledText: number;
}

export interface BackdropOptions {
  readonly material: BackdropMaterial;
  /** Packed 0xRRGGBB paper color. Defaults to the shared light palette. */
  readonly paper?: number;
  /** Paint the solid paper color instead of the effect. */
  readonly reducedTransparency?: boolean;
}

interface NativeAppearance {
  palette(dark: boolean): AppearancePalette;
  sample(paper: number, material: number, u: number, v: number, reduced: boolean): number;
  tile(paper: number, material: number, width: number, height: number, reduced: boolean): Uint8Array;
}

const require = createRequire(import.meta.url);
let native: NativeAppearance | undefined;
let lightPaper: number | undefined;

function binding(): NativeAppearance {
  if (!native) {
    try {
      native = require("../build/native/mocida_napi.node") as NativeAppearance;
    } catch (cause) {
      throw new Error("Cannot load Mocida's native addon. Build it for this Node platform and architecture.", { cause });
    }
  }
  return native;
}

/** Read the same default color palette that the desktop native and SDL hosts use. */
export function getAppearancePalette(appearance: Appearance = "light"): AppearancePalette {
  if (appearance !== "light" && appearance !== "dark") {
    throw new TypeError("Appearance must be 'light' or 'dark'");
  }
  return binding().palette(appearance === "dark");
}

function backdrop(options: BackdropOptions): [paper: number, material: number, reduced: boolean] {
  if (!options || typeof options !== "object") throw new TypeError("Backdrop options are required");
  const kind = options.material;
  let material: number;
  switch (kind) {
    case "none": material = 0; break;
    case "liquid-glass": material = 7; break;
    case "liquid-metal": material = 14; break;
    case "vibrancy": material = 15; break;
    default: throw new TypeError("Unknown backdrop material");
  }
  const paper = options.paper === undefined
    ? (lightPaper ??= getAppearancePalette().paper)
    : options.paper;
  const reduced = options.reducedTransparency === undefined ? false : options.reducedTransparency;
  return [paper, material, reduced];
}

/** Sample the portable desktop backdrop at normalized coordinates in [0, 1]. */
export function sampleBackdrop(u: number, v: number, options: BackdropOptions): number {
  const [paper, material, reduced] = backdrop(options);
  return binding().sample(paper, material, u, v, reduced);
}

/** Render packed RGBA8 pixels, top-left origin, with one owned byte array per call. */
export function renderBackdrop(width: number, height: number, options: BackdropOptions): Uint8Array {
  const [paper, material, reduced] = backdrop(options);
  return binding().tile(paper, material, width, height, reduced);
}
