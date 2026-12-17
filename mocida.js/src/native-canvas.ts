import { createRequire } from "node:module";

import { color, numeric, recordCanvas, type Command, type NativeCanvasPainter } from "./canvas-painter.js";
export type { CanvasPoint, CanvasTextStyle, NativeCanvasPainter } from "./canvas-painter.js";

export interface NativeCanvasFrame {
  readonly width: number;
  readonly height: number;
  /** Packed 0xRRGGBBAA. The backing target is opaque; clear alpha must be 255. */
  readonly clear?: number;
}
interface Binding {
  readonly createCanvas?: () => unknown;
  readonly closeCanvas?: (owner: unknown) => void;
  readonly renderCanvas?: (owner: unknown, width: number, height: number, clear: number, commands: Command[]) => Uint8Array;
}

const require = createRequire(import.meta.url);
let binding: Binding | undefined;
function addon(): Binding {
  try { return binding ??= require("../build/native/mocida_napi.node") as Binding; }
  catch (cause) { throw new Error("Cannot load Mocida's native addon; build it for this Node platform.", { cause }); }
}

/** Reports the standalone offscreen capability, not the NativeWindow Canvas. */
export function nativeCanvasBackend(): "direct2d" | "none" {
  return addon().renderCanvas ? "direct2d" : "none";
}

/** Experimental Windows Direct2D/DirectWrite offscreen Canvas, independent of SDL. */
export class NativeCanvas {
  #owner: unknown;
  #free: NonNullable<Binding["closeCanvas"]>;
  #draw: NonNullable<Binding["renderCanvas"]>;
  #painting = false;

  constructor() {
    const { createCanvas, closeCanvas, renderCanvas } = addon();
    if (!createCanvas || !closeCanvas || !renderCanvas)
      throw new Error("NativeCanvas is not available on this platform");
    this.#owner = createCanvas();
    this.#free = closeCanvas;
    this.#draw = renderCanvas;
  }

  close(): void {
    if (this.#painting) throw new Error("NativeCanvas is already painting");
    if (!this.#owner) return;
    this.#free(this.#owner);
    this.#owner = undefined;
  }

  [Symbol.dispose](): void { this.close(); }

  render({ width, height, clear = 0x000000ff }: NativeCanvasFrame,
    draw: (painter: NativeCanvasPainter) => void): Uint8Array {
    if (this.#painting) throw new Error("NativeCanvas is already painting");
    if (!this.#owner) throw new Error("NativeCanvas is closed");
    if (!Number.isInteger(width) || !Number.isInteger(height) ||
        numeric(width, 1, 4096) * numeric(height, 1, 4096) > 4194304)
      throw new RangeError("Canvas extent must be integral, at most 4096 per side and 4194304 pixels");
    if (color(clear) % 256 !== 255) throw new TypeError("Canvas clear must be opaque");
    if (typeof draw !== "function") throw new TypeError("Expected a Canvas drawing callback");
    this.#painting = true;
    try {
      return this.#draw(this.#owner, width, height, clear, recordCanvas(width, height, draw));
    } finally {
      this.#painting = false;
    }
  }
}
