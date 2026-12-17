export interface CanvasPoint { readonly x: number; readonly y: number }
export interface CanvasTextStyle extends CanvasPoint {
  readonly size: number;
  readonly family?: string;
  readonly color: number;
}
/** A short-lived painter. Colors are packed 0xRRGGBBAA, coordinates in logical pixels. */
export interface NativeCanvasPainter {
  readonly width: number;
  readonly height: number;
  fillRect(x: number, y: number, width: number, height: number, rgba: number): void;
  fillCircle(x: number, y: number, radius: number, rgba: number): void;
  fillPolygon(points: readonly CanvasPoint[], rgba: number): void;
  drawText(text: string, style: CanvasTextStyle): void;
}

export type Command =
  | [op: 0, x: number, y: number, w: number, h: number, color: number]
  | [op: 1, x: number, y: number, r: number, color: number]
  | [op: 2, points: Float32Array, color: number]
  | [op: 3, text: string, family: string, size: number, x: number, y: number, color: number];
export function numeric(n: number, min: number, max: number): number {
  if (typeof n !== "number" || !(n >= min && n <= max))
    throw new RangeError("Canvas coordinate, size, or extent outside its finite range");
  return n;
}
export function color(n: number): number {
  if (!Number.isInteger(n) || n < 0 || n > 0xffffffff)
    throw new RangeError("Canvas colors must be packed 0xRRGGBBAA integers");
  return n;
}
function text(s: string, limit: number): string {
  if (typeof s !== "string" || s.includes("\0") || /[\r\n]/.test(s) || Buffer.byteLength(s) > limit)
    throw new TypeError("Canvas text and font family must be bounded, single-line UTF-8 strings");
  return s;
}
function coord(n: number): number { return numeric(n, -32768, 32768); }
function size(n: number): number { return numeric(n, 0.001, 32768); }

export function recordCanvas(width: number, height: number, draw: (painter: NativeCanvasPainter) => void): Command[] {
  let commands: Command[] | null = [];
  let total = 0;
  const record = (command: Command, weight = 1) => {
    if (!commands) throw new Error("Canvas frame expired");
    total += weight;
    if (commands.length >= 4096 || total > 262144) throw new RangeError("Canvas command budget exceeded");
    commands.push(command);
  };
  const painter: NativeCanvasPainter = Object.freeze({
    width, height,
    fillRect: (x: number, y: number, w: number, h: number, c: number) =>
      record([0, coord(x), coord(y), size(w), size(h), color(c)]),
    fillCircle: (x: number, y: number, r: number, c: number) =>
      record([1, coord(x), coord(y), size(r), color(c)]),
    fillPolygon: (points: readonly CanvasPoint[], c: number) => {
      if (!Array.isArray(points) || points.length < 3 || points.length > 4096)
        throw new RangeError("Canvas polygon requires 3 to 4096 points");
      const packed = Float32Array.from(points.flatMap((p) => [coord(p.x), coord(p.y)]));
      record([2, packed, color(c)], packed.length);
    },
    drawText: (s: string, style: CanvasTextStyle) => {
      const content = text(s, 16384);
      record([3, content, text(style.family ?? "", 127), numeric(style.size, 1, 512),
        coord(style.x), coord(style.y), color(style.color)], Buffer.byteLength(content) + 1);
    },
  });
  try {
    const result: unknown = draw(painter);
    if (result && (typeof result === "object" || typeof result === "function") &&
        typeof (result as { then?: unknown }).then === "function") {
      void Promise.resolve(result).catch(() => {});
      throw new TypeError("NativeCanvas callbacks must be synchronous");
    }
    return commands;
  } finally {
    commands = null;
  }
}
