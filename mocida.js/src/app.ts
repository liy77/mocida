import { writeFile } from "node:fs/promises";
import { identifier, valueToMUI, type Expression, type Value } from "./syntax.js";
import { Widget } from "./widget.js";

export type WindowBackdrop = "liquid-glass" | "liquid-metal" | "portable-vibrancy";
export interface AppOptions {
  readonly title: string;
  readonly width: number;
  readonly height: number;
  readonly minWidth?: number;
  readonly minHeight?: number;
  readonly entry?: string;
  readonly background?: Expression<"color">;
  readonly backdrop?: WindowBackdrop;
  readonly msaa?: 0 | 1 | 2 | 4 | 8 | 16;
  readonly fonts?: readonly Expression<"call">[];
}

/** A single-view document builder. Defaults not specified here are left to MUI. */
export class App {
  #options: AppOptions;
  #children: readonly Widget[] = [];
  #signals = new Map<string, number | string | boolean>();

  constructor(options: AppOptions);
  constructor(title: string, width: number, height: number);
  constructor(titleOrOptions: string | AppOptions, width?: number, height?: number) {
    const options: AppOptions = typeof titleOrOptions === "string"
      ? { title: titleOrOptions, width: width!, height: height! }
      : { ...titleOrOptions };
    for (const [name, value] of [["width", options.width], ["height", options.height],
      ["minWidth", options.minWidth], ["minHeight", options.minHeight]] as const) {
      if (value === undefined && name.startsWith("min")) continue;
      if (!Number.isInteger(value) || value! < 1 || value! > 32767)
        throw new RangeError(`App ${name} must be an integer in [1, 32767]`);
    }
    if ((options.minWidth ?? 0) > options.width || (options.minHeight ?? 0) > options.height)
      throw new RangeError("App minimum size exceeds its initial size");
    valueToMUI(options.title);
    if (options.entry !== undefined) identifier(options.entry);
    this.#options = { ...options, fonts: options.fonts && [...options.fonts] };
  }

  signal(name: string, initial: number | string | boolean): this {
    identifier(name);
    if (this.#signals.has(name)) throw new TypeError(`Duplicate signal: ${name}`);
    if (typeof initial === "number" && (!Number.isInteger(initial) || initial < -2147483648 || initial > 2147483647))
      throw new RangeError("Signal values must fit a signed 32-bit integer");
    if (typeof initial !== "number" && typeof initial !== "string" && typeof initial !== "boolean")
      throw new TypeError("Expected a primitive MUI signal initializer");
    valueToMUI(initial);
    this.#signals.set(name, initial);
    return this;
  }

  setChildren(...children: Widget[]): this {
    if (!children.every((widget) => widget instanceof Widget)) throw new TypeError("Expected MUI nodes");
    this.#children = [...children];
    return this;
  }

  toMUI(): string {
    if (!this.#children.length) throw new TypeError("App needs at least one widget");
    const { entry = "Main", ...configuration } = this.#options;
    const options: Record<string, Value | undefined> = {
      title: configuration.title, width: configuration.width, height: configuration.height,
      minWidth: configuration.minWidth, minHeight: configuration.minHeight,
      background: configuration.background, backdrop: configuration.backdrop,
      msaa: configuration.msaa, fonts: configuration.fonts,
    };
    const settings = Object.entries(options)
      .filter((pair): pair is [string, Value] => pair[1] !== undefined)
      .map(([name, value]) => `  ${name}: ${valueToMUI(value)}`);
    const declarations = Array.from(this.#signals, ([name, value]) =>
      `  mut ${name} = signal(${valueToMUI(value)})`);
    return [
      "App() {", ...settings, `  entry: ${entry}`, "}", "",
      `view ${entry}() {`, ...declarations,
      ...this.#children.map((child) => child.toMUI(1)), "}", "",
    ].join("\n");
  }

  /** Write a new file beside its assets. Never overwrites an existing document. */
  async writeTo(path: string): Promise<void> {
    if (typeof path !== "string" || !path.toLowerCase().endsWith(".mui"))
      throw new TypeError("Expected an explicit .mui destination");
    await writeFile(path, this.toMUI(), { flag: "wx", encoding: "utf8", mode: 0o600 });
  }
}
