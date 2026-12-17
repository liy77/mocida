import { createRequire } from "node:module";
import { isMainThread } from "node:worker_threads";
import { recordCanvas, type NativeCanvasPainter, type Command } from "./canvas-painter.js";

export interface NativeBounds {
  readonly x: number;
  readonly y: number;
  readonly width: number;
  readonly height: number;
}

export type NativeBackend = "win32" | "gtk3" | "appkit" | "none";
export type NativeBackdrop = "none" | "liquid-glass" | "liquid-metal" | "vibrancy";
export interface NativeWindowOptions {
  readonly title: string;
  readonly width: number;
  readonly height: number;
  readonly minWidth?: number;
  readonly minHeight?: number;
  readonly appearance?: "light" | "dark";
  readonly backdrop?: NativeBackdrop;
}

interface Caption { readonly text?: string }
interface Font {
  readonly fontSize?: number;
  readonly fontFamily?: string;
  readonly bold?: boolean;
  readonly italic?: boolean;
}
type ScrollOptions = { readonly kind: "scroll"; readonly contentHeight: number } & (
  | { readonly direction?: "vertical"; readonly contentWidth?: never }
  | { readonly direction: "horizontal" | "both"; readonly contentWidth: number }
);
export type NativeControl = NativeBounds & { readonly parent?: NativeControlHandle<"scroll"> } & (
  | ({ readonly kind: "text"; readonly color?: number } & Caption & Font)
  | ({ readonly kind: "button" | "input" } & Caption & Font)
  | ({ readonly kind: "toggle" | "checkbox"; readonly checked?: boolean } & Caption & Font)
  | { readonly kind: "slider" | "progress"; readonly min?: number; readonly max?: number; readonly value?: number }
  | ({ readonly kind: "textarea"; readonly wrap?: boolean } & Caption & Font)
  | { readonly kind: "canvas"; readonly paint: (painter: NativeCanvasPainter) => void }
  | ScrollOptions
  | { readonly kind: "tabs"; readonly items: readonly string[]; readonly selected?: number }
  | { readonly kind: "segmented"; readonly items: readonly string[]; readonly selected?: number; readonly material?: "system-liquid-glass" }
  | { readonly kind: "image"; readonly assetPath: string; readonly fit?: "contain" | "cover" | "stretch" | "intrinsic" | "center" }
);
type Kind = NativeControl["kind"];
type Numeric = "slider" | "progress";
type Checked = "checkbox" | "toggle";
type Selection = "tabs" | "segmented";
type Input = "input" | "textarea";
type Textual = "text" | "button" | Input | Checked;
type Callable = "button" | Input | Checked | "slider" | Selection;
type ControlMutator<K extends Kind> = (K extends Textual ? { readonly text: string; setText(text: string): void } : {})
  & (K extends Numeric ? { readonly value: number; setValue(value: number): void } : {})
  & (K extends Checked ? { readonly checked: boolean; setChecked(checked: boolean): void } : {})
  & (K extends Selection ? { readonly selected: number; setSelected(selected: number): void } : {})
  & (K extends Callable ? { onChange(handler: (value: ControlValue<K>) => void): () => void } : {});
type ControlValue<K extends Kind> = K extends Input ? string : K extends Checked ? boolean : K extends "slider" | Selection ? number : undefined;

/** A window-owned control, not a raw OS pointer. Mutation is rejected after the window closes. */
export type NativeControlHandle<K extends Kind = Kind> = {
  readonly kind: K;
  readonly bounds: NativeBounds;
  setBounds(bounds: NativeBounds): void;
} & ControlMutator<K>;

export type NativeWindowEvent =
  | { readonly kind: "button"; readonly control: NativeControlHandle<"button"> }
  | { readonly kind: Input; readonly control: NativeControlHandle<Input>; readonly value: string }
  | { readonly kind: "toggle" | "checkbox"; readonly control: NativeControlHandle<Checked>; readonly value: boolean }
  | { readonly kind: "slider"; readonly control: NativeControlHandle<"slider">; readonly value: number }
  | { readonly kind: Selection; readonly control: NativeControlHandle<Selection>; readonly value: number };

type WindowEvents = {
  layout: Readonly<{ width: number; height: number }>;
  change: NativeWindowEvent;
  poll: undefined;
};
type Listener<T> = (event: T) => void;

const kinds = ["text", "button", "toggle", "slider", "input", "image", "progress", "checkbox", "scroll", "tabs", "segmented"] as const;
const scrollAxes = ["horizontal", "vertical", "both"] as const;
// UINativeControl ABI: minimum is document width for horizontally scrolling views.
const GUTTER = 24, AXIS_X = 1, AXIS_Y = 2, UI_TEXTAREA = 32, UI_CANVAS = 72;
const materials = ["none", "liquid-glass", "liquid-metal", "vibrancy"] as const;
const fits = ["contain", "cover", "stretch", "intrinsic", "center"] as const;
type Row = [
  kind: number, text: string, x: number, y: number, width: number, height: number,
  value: number, min: number, max: number, size: number, bold: boolean,
  assetPath: string, family: string, fit: number, italic: boolean, color: number,
];
type Tree = [parent: number, contentHeight: number, items: readonly string[]];
type Edit = [index: number, text: string, value: number, x: number, y: number, w: number, h: number];
type NativeCall = (phase: number, index: number, value: number, input: string | null) => [boolean, Edit[]];
interface Binding {
  windowBackend(): NativeBackend;
  runWindow(title: string, w: number, h: number, minWidth: number, minHeight: number,
    flags: number, material: number, controls: Row[], tree: Tree[], call: NativeCall,
    draw: (index: number, width: number, height: number) => Command[]): number;
}

const require = createRequire(import.meta.url);
let binding: Binding | undefined;
function addon(): Binding {
  try { return binding ??= require("../build/native/mocida_napi.node") as Binding; }
  catch (cause) { throw new Error("Cannot load Mocida's native addon; build it for this Node platform.", { cause }); }
}
export function nativeWindowBackend(): NativeBackend { return addon().windowBackend(); }

function int(value: number, min: number, max: number, field: string): number {
  if (!Number.isInteger(value) || value < min || value > max) throw new RangeError(`${field} is outside its integer range`);
  return value;
}
function str(value: string, field: string): string {
  if (typeof value !== "string" || value.includes("\0")) throw new TypeError(`${field} must be a string without NUL`);
  if (Buffer.byteLength(value) > 65535) throw new RangeError(`${field} exceeds 65535 UTF-8 bytes`);
  return value;
}
function bool(value: boolean, field: string): boolean {
  if (typeof value !== "boolean") throw new TypeError(`${field} must be a boolean`);
  return value;
}
function bounds({ x, y, width, height }: NativeBounds): [number, number, number, number] {
  return [int(x, 0, 32767, "x"), int(y, 0, 32767, "y"), int(width, 1, 32767, "width"), int(height, 1, 32767, "height")];
}
function member<T>(values: readonly T[], value: T, field: string): number {
  const index = values.indexOf(value);
  if (index < 0) throw new TypeError(`Unknown ${field}`);
  return index;
}
function emit<T>(handlers: Set<Listener<T>>, value: T) {
  for (const handle of [...handlers]) {
    if (!handlers.has(handle)) continue;
    const result: unknown = handle(value);
    if (result && (typeof result === "object" || typeof result === "function") &&
        typeof (result as { then?: unknown }).then === "function") {
      // Do not wait for promises inside a synchronous native dispatch.
      void Promise.resolve(result).catch(() => {});
      throw new TypeError("NativeWindow listeners must be synchronous");
    }
  }
}
function subscribe<T>(handlers: Set<Listener<T>>, handler: Listener<T>): () => void {
  if (typeof handler !== "function") throw new TypeError("Expected a listener");
  // A subscription is a registration; subscribe twice, unsubscribe independently.
  const registration = (event: T) => handler(event);
  handlers.add(registration);
  return () => { handlers.delete(registration); };
}

/**
 * Imperative SDL-free window in the current Node process. Like mocida.rs's
 * native event loop, run() owns the UI thread until close. Node timers/promises
 * do not advance during the loop; use synchronous OS event callbacks.
 */
export class NativeWindow {
  #options: Required<NativeWindowOptions>;
  #rows: Row[] = [];
  #tree: Tree[] = [];
  #ids = new WeakMap<NativeControlHandle, number>();
  #handles: NativeControlHandle[] = [];
  #listeners: { [K in keyof WindowEvents]: Set<Listener<WindowEvents[K]>> } = {
    layout: new Set(), change: new Set(), poll: new Set(),
  };
  #painters = new Map<number, (painter: NativeCanvasPainter) => void>();
  #controlListeners: Array<Set<Listener<string | number | boolean | undefined>>> = [];
  #state: "ready" | "running" | "closed" = "ready";
  #phase = -1;
  #closeRequested = false;
  #dirty = new Set<number>();

  constructor(options: NativeWindowOptions) {
    this.#options = {
      title: str(options.title, "title"),
      width: int(options.width, 1, 32767, "window width"),
      height: int(options.height, 1, 32767, "window height"),
      minWidth: int(options.minWidth ?? 0, 0, options.width, "window minimum width"),
      minHeight: int(options.minHeight ?? 0, 0, options.height, "window minimum height"),
      backdrop: options.backdrop ?? "none",
      appearance: options.appearance ?? "light",
    };
    member(materials, this.#options.backdrop, "backdrop");
    member(["light", "dark"], this.#options.appearance, "appearance");
  }

  #mutable(layoutOnly = false) {
    if (this.#state === "closed") throw new Error("NativeWindow is closed");
    if (this.#state === "running" && this.#phase !== (layoutOnly ? 1 : 0))
      throw new Error(layoutOnly ? "Resize controls from a layout listener" : "Mutate controls from a change listener");
  }

  add<C extends NativeControl>(control: C): NativeControlHandle<C["kind"]> {
    if (this.#state !== "ready") throw new Error("Cannot add controls after NativeWindow starts");
    if (this.#rows.length >= 1024) throw new RangeError("NativeWindow supports at most 1024 controls");
    const kind = control.kind;
    const isNumeric = kind === "slider" || kind === "progress";
    const isChecked = kind === "checkbox" || kind === "toggle";
    if (kind === "canvas" && typeof control.paint !== "function")
      throw new TypeError("NativeWindow Canvas requires a paint callback");
    if (kind === "canvas" && control.parent !== undefined)
      throw new TypeError("NativeWindow Canvas must be top-level");
    const isSelection = kind === "tabs" || kind === "segmented";
    const isTextual = kind === "text" || kind === "button" || (kind === "input" || kind === "textarea") || isChecked;
    const parent = control.parent ? this.#ids.get(control.parent) : -1;
    if (parent === undefined) throw new TypeError("Scroll parent must be owned by this window");
    if (parent >= 0 && (this.#handles[parent].kind !== "scroll" || isSelection))
      throw new TypeError("Selection bars must be top-level; parent must be a scroll viewport");
    let items: readonly string[] = [];
    if (isSelection) {
      if (!Array.isArray(control.items) || control.items.length < 2 || control.items.length > 8)
        throw new RangeError("A native selection bar needs 2 to 8 items");
      items = Array.from(control.items, (item) => {
        if (!str(item, "selection item") || /[\r\n]/.test(item) || Buffer.byteLength(item) > 256)
          throw new TypeError("Selection items must be nonempty single-line UTF-8 (at most 256 bytes)");
        return item;
      });
    }
    const systemGlass = kind === "segmented" && control.material === "system-liquid-glass";
    if (kind === "segmented" && control.material !== undefined && !systemGlass)
      throw new TypeError("Unknown segmented material");
    if (systemGlass && control.height < 42) throw new RangeError("System Liquid Glass needs a 42-DIP box");
    const contentHeight = kind === "scroll" ? int(control.contentHeight, 1, 32767, "scroll content height") : 0;
    const axes = kind === "scroll" ? member(scrollAxes, control.direction ?? "vertical", "scroll direction") + 1 : 0;
    const documentWidth = kind === "scroll" && (axes & AXIS_X)
      ? int(control.contentWidth!, 1, 32767, "scroll content width") : 0;
    const checkScroll = (r: readonly number[]) => {
      if (((axes & AXIS_Y) !== 0 && r[2] <= GUTTER) || ((axes & AXIS_X) !== 0 && r[3] <= GUTTER))
        throw new RangeError("Scroll requires room for its 24-DIP gutter");
      if (axes === AXIS_X && contentHeight > r[3] - GUTTER)
        throw new RangeError("Horizontal scroll document exceeds the fixed vertical extent");
    };
    const box = bounds(control);
    if (kind === "scroll") checkScroll(box);
    const checkInside = (r: readonly number[], p: number, viewportWidth: number) => {
      const host = this.#rows[p];
      const width = (host[6] & AXIS_X) ? host[7] : viewportWidth - GUTTER;
      if (r[0] + r[2] > width || r[1] + r[3] > this.#tree[p][1])
        throw new RangeError("Control is outside its scroll document");
    };
    if (parent >= 0) checkInside(box, parent, this.#rows[parent][4]);
    const controlText = (text: string) => {
      const value = str(text, "text");
      return kind === "textarea" ? value.replace(/\r\n?/g, "\n") : value;
    };
    const data = control as NativeControl & Font & Caption & { checked?: boolean; color?: number };
    const min = isNumeric ? int(control.min ?? 0, -2147483648, 2147483647, "minimum") : documentWidth;
    // Bound the range span as well as its endpoints: some OS controls subtract
    // minimum from maximum in signed 32-bit arithmetic.
    const max = isNumeric
      ? int(control.max ?? 100, min + 1, Math.min(min + 2147483647, 2147483647), "maximum range")
      : isSelection ? items.length - 1 : kind === "scroll" ? documentWidth : isChecked || kind === "button" || kind === "textarea" ? 1 : 0;
    const row: Row = [
      systemGlass ? 12 : kind === "textarea" ? UI_TEXTAREA : kind === "canvas" ? UI_CANVAS : member(kinds, kind, "control kind") + 1,
      controlText(data.text ?? ""),
      ...box, isNumeric ? int(control.value ?? min, min, max, "value range")
        : isSelection ? int(control.selected ?? 0, 0, max, "selection range")
        : kind === "scroll" ? axes
        : kind === "textarea" ? (bool(control.wrap ?? true, "wrap") ? 0 : 1)
        : isChecked && bool(data.checked ?? false, "checked") ? 1 : 0,
      min, max, int(data.fontSize ?? 0, 0, 512, "font size"), bool(data.bold ?? false, "bold"),
      kind === "image" ? str(control.assetPath, "assetPath") : "", str(data.fontFamily ?? "", "fontFamily"),
      kind === "image" ? member(fits, control.fit ?? "contain", "image fit") : 0, bool(data.italic ?? false, "italic"),
      kind === "text" && data.color !== undefined ? int(data.color, 0, 0xffffff, "color") + 0xff000000 : 0,
    ];
    if (kind === "image" && !row[11]) throw new TypeError("Image requires a local asset path");
    const index = this.#rows.length;
    const dirty = () => { if (this.#state === "running") this.#dirty.add(index); };
    const handlers = new Set<Listener<string | number | boolean | undefined>>();
    const handle = Object.freeze({
      kind,
      get bounds() { return { x: row[2], y: row[3], width: row[4], height: row[5] }; },
      get text() { return row[1]; },
      get value() { return row[6]; },
      get checked() { return row[6] === 1; },
      get selected() { return row[6]; },
      setBounds: (box: NativeBounds) => {
        this.#mutable(true);
        const next = bounds(box);
        if (parent >= 0) checkInside(next, parent, this.#rows[parent][4]);
        if (kind === "scroll") {
          checkScroll(next);
          for (let i = index + 1; i < this.#rows.length; ++i)
            if (this.#tree[i][0] === index) checkInside(this.#rows[i].slice(2, 6) as number[], index, next[2]);
        }
        if (systemGlass && next[3] < 42) throw new RangeError("System Liquid Glass needs a 42-DIP box");
        [row[2], row[3], row[4], row[5]] = next;
        dirty();
      },
      setText: (text: string) => {
        this.#mutable();
        if (!isTextual) throw new TypeError("This is not a text control");
        row[1] = controlText(text);
        dirty();
      },
      setValue: (value: number) => {
        this.#mutable();
        if (!isNumeric) throw new TypeError("This is not a numeric control");
        row[6] = int(value, min, max, "value range");
        dirty();
      },
      setChecked: (checked: boolean) => {
        this.#mutable();
        if (!isChecked) throw new TypeError("This is not a checkable control");
        row[6] = bool(checked, "checked") ? 1 : 0;
        dirty();
      },
      setSelected: (selected: number) => {
        this.#mutable();
        if (!isSelection) throw new TypeError("This is not a selection control");
        row[6] = int(selected, 0, max, "selection range");
        dirty();
      },
      onChange: (handler: Listener<string | number | boolean | undefined>) => {
        if (this.#state === "closed") throw new Error("NativeWindow is closed");
        if (!isChecked && !isSelection && kind !== "button" && kind !== "slider" && kind !== "input" && kind !== "textarea")
          throw new TypeError("This control does not emit changes");
        return subscribe(handlers, handler);
      },
    }) as unknown as NativeControlHandle<C["kind"]>;
    if (kind === "canvas") this.#painters.set(index, control.paint);
    this.#rows.push(row);
    this.#tree.push([parent, contentHeight, items]);
    this.#ids.set(handle, index);
    this.#handles.push(handle);
    this.#controlListeners.push(handlers);
    return handle;
  }

  on<K extends keyof WindowEvents>(event: K, handler: Listener<WindowEvents[K]>): () => void {
    if (this.#state === "closed") throw new Error("NativeWindow is closed");
    if (!Object.hasOwn(this.#listeners, event)) throw new TypeError("Unknown NativeWindow event");
    return subscribe(this.#listeners[event], handler);
  }

  close(): void {
    if (this.#state === "ready") this.#state = "closed";
    this.#closeRequested = true;
  }

  #dispatch: NativeCall = (phase, index, value, input) => {
    this.#phase = phase;
    try {
      if (this.#closeRequested) return [true, []];
      if (phase === 2) emit(this.#listeners.poll, undefined);
      else if (phase === 1) emit(this.#listeners.layout, Object.freeze({ width: index, height: value }));
      else {
        const row = this.#rows[index], control = this.#handles[index];
        let event: NativeWindowEvent, changed: string | number | boolean | undefined;
        switch (control.kind) {
          case "button":
            event = { kind: "button", control: control as NativeControlHandle<"button"> };
            break;
          case "input":
          case "textarea":
            changed = row[1] = input ?? "";
            event = { kind: control.kind, control: control as NativeControlHandle<Input>, value: changed };
            break;
          case "toggle":
          case "checkbox":
            changed = (row[6] = value) === 1;
            event = { kind: control.kind, control: control as NativeControlHandle<Checked>, value: changed };
            break;
          case "tabs":
          case "segmented":
            changed = row[6] = value;
            event = { kind: control.kind, control: control as NativeControlHandle<Selection>, value };
            break;
          case "slider":
            changed = row[6] = value;
            event = { kind: "slider", control: control as NativeControlHandle<"slider">, value };
            break;
          default: return [false, []];
        }
        // Native hosts read UINativeControl back after delivery, even if no listener is registered.
        if (control.kind !== "button") this.#dirty.add(index);
        emit(this.#controlListeners[index], changed);
        emit(this.#listeners.change, Object.freeze(event));
      }
      const changes: Edit[] = [];
      for (const id of this.#dirty) {
        const r = this.#rows[id];
        changes.push([id, r[1], r[6], r[2], r[3], r[4], r[5]]);
      }
      return [this.#closeRequested, changes];
    } finally {
      this.#dirty.clear();
      this.#phase = -1;
    }
  };

  #draw = (index: number, width: number, height: number): Command[] => {
    if (this.#closeRequested) return [];
    const painter = this.#painters.get(index);
    if (!painter) throw new Error("Native Canvas has no owned callback");
    const phase = this.#phase;
    this.#phase = 3;
    try { return recordCanvas(width, height, painter); }
    finally { this.#phase = phase; }
  };

  run(options: { readonly hidden?: boolean } = {}): void {
    if (!isMainThread) throw new Error("NativeWindow must run on the Node main thread");
    if (this.#state !== "ready") throw new Error(`NativeWindow is ${this.#state}`);
    if (this.#rows.length === 0) throw new TypeError("NativeWindow needs at least one control");
    const { title, width, height, minWidth, minHeight, appearance, backdrop } = this.#options;
    const flags = (appearance === "dark" ? 2 : 0) | (bool(options.hidden ?? false, "hidden") ? 4 : 0);
    this.#state = "running";
    try {
      const status = addon().runWindow(title, width, height, minWidth, minHeight, flags,
        member(materials, backdrop, "backdrop"), this.#rows, this.#tree, this.#dispatch, this.#draw);
      if (status !== 1) throw new Error(status === 0 ? "Native desktop host or display is unavailable"
        : `Native desktop host failed (${status})`);
    } finally {
      this.#state = "closed";
      for (const set of Object.values(this.#listeners)) set.clear();
      for (const set of this.#controlListeners) set.clear();
      this.#painters.clear();
    }
  }
}
